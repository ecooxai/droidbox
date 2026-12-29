#!/usr/bin/env python3
"""Two changes of Android's programs: shared memory on ordinary Linux kernels, and Downloads shared with the host.

Shared memory (libcutils' ashmem API) is to use memfd.

Android 16 uses memfd only if the kernel also answers ashmem's ioctls on it, which only Google's kernels do. With
neither that nor /dev/ashmem, which left Linux in 5.18, nothing starts. libcutils itself does not need those ioctls
for a memfd, so the function that checks for them is replaced by "return true".

MediaProvider, which serves /sdcard, lets the kernel hold back writes and believe its own idea of a file's size. If
the host changes a file in Downloads, the guest then sees the old size and loses what it writes. MediaProvider leaves
that off on ChromeOS, which it knows by ro.boot.container; it is made to ask for ro.dbx.hostwriter instead, since
the former changes much more in Android.
The new name has the old one's length and last letter: the compiler put that letter into the code.

usage: patch_memfd.py ROOT OUT    copies what has to change from ROOT to OUT, patched
"""
import io
import pathlib
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

SYMBOL = b"_Z17has_memfd_supportv"
RETURN_TRUE = {62: bytes.fromhex("b801000000c3"),          # mov eax, 1; ret
               183: bytes.fromhex("20008052c0035fd6")}     # mov w0, #1; ret

ARC, NO_WRITEBACK = b"\0ro.boot.container\0", b"\0ro.dbx.hostwriter\0"


class Unsupported(Exception):
    pass


def inner_check(elf):
    """File offset of the uncached check, which has_memfd_support() and everything inlined from it call."""
    if elf[:5] != b"\x7fELF\x02":
        raise Unsupported("not a 64-bit ELF file")
    machine = struct.unpack_from("<H", elf, 18)[0]
    if machine not in RETURN_TRUE:
        raise Unsupported(f"machine {machine}")
    shoff, = struct.unpack_from("<Q", elf, 40)
    shentsize, shnum = struct.unpack_from("<HH", elf, 58)
    sections = [struct.unpack_from("<IIQQQQIIQQ", elf, shoff + i * shentsize) for i in range(shnum)]

    def offset(address):
        for _, kind, flags, addr, off, size, *_ in sections:
            if kind == 1 and flags & 4 and addr <= address < addr + size:
                return off + address - addr
        raise Unsupported(f"{address:#x} is not code")

    for s in sections:
        if s[1] != 11:  # SHT_DYNSYM
            continue
        strings = sections[s[6]][4]
        for at in range(s[4], s[4] + s[5], 24):
            name, _, _, shndx, value, size = struct.unpack_from("<IBBHQQ", elf, at)
            start = strings + name
            if shndx and elf[start:elf.index(b"\0", start)] == SYMBOL:
                break
        else:
            continue
        break
    else:
        raise Unsupported("no has_memfd_support()")

    code = elf[offset(value):offset(value) + size]
    targets = []
    if machine == 62:
        for i in range(len(code) - 4):
            if code[i] == 0xE8:
                targets.append(value + i + 5 + struct.unpack_from("<i", code, i + 1)[0])
    else:
        for i in range(0, len(code) - 3, 4):
            word, = struct.unpack_from("<I", code, i)
            if word >> 26 == 0x25:  # BL
                delta = word & 0x3FFFFFF
                targets.append(value + i + ((delta ^ 0x2000000) - 0x2000000) * 4)
    # The compiler puts the check right behind its only file-local user; the other calls are to the PLT.
    near = [t for t in targets if value + size <= t < value + size + 64]
    if len(near) != 1:
        raise Unsupported(f"calls {[hex(t) for t in targets]} from {value:#x}")
    return offset(near[0]), RETURN_TRUE[machine]


def patch_library(elf):
    at, code = inner_check(elf)
    return elf[:at] + code + elf[at + len(code):]


def patch_payload(payload):
    """The payload is an ext4 image: what changes is changed where it lies. None if there is nothing to do."""
    if ARC in payload:  # in the native library in MediaProvider.apk, which is stored there
        return payload.replace(ARC, NO_WRITEBACK)
    with tempfile.TemporaryDirectory() as d:
        image, lib = pathlib.Path(d, "image"), pathlib.Path(d, "lib")
        image.write_bytes(payload)
        subprocess.run(["debugfs", "-R", f"dump /lib64/libcutils.so {lib}", image], check=True, capture_output=True)
        if not lib.exists() or not lib.stat().st_size:
            return None
        elf = lib.read_bytes()
    at, code = inner_check(elf)
    # A file's block is contiguous in the image; the function's surroundings in it tell where it is.
    block = at & ~4095
    where = payload.find(elf[block:block + 4096])
    if where < 0 or payload.find(elf[block:block + 4096], where + 1) >= 0:
        raise Unsupported("libcutils is not once in the image")
    where += at - block
    return payload[:where] + code + payload[where + len(code):]


def patch_apex(data):
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        info = z.getinfo("apex_payload.img")
        if info.compress_type != zipfile.ZIP_STORED:
            raise Unsupported("compressed payload")
        payload = z.read(info)
    patched = patch_payload(payload)
    if patched is None:
        return None

    out = bytearray(data)
    name_len, extra_len = struct.unpack_from("<HH", data, info.header_offset + 26)
    start = info.header_offset + 30 + name_len + extra_len
    out[start:start + len(patched)] = patched
    old, new = struct.pack("<I", info.CRC), struct.pack("<I", zlib.crc32(patched))
    if out[info.header_offset + 14:info.header_offset + 18] == old:
        out[info.header_offset + 14:info.header_offset + 18] = new
    entry = data.index(b"PK\x01\x02", start + len(patched))
    while data[entry + 46:entry + 46 + len("apex_payload.img")] != b"apex_payload.img":
        entry = data.index(b"PK\x01\x02", entry + 4)
    out[entry + 16:entry + 20] = new
    with zipfile.ZipFile(io.BytesIO(bytes(out))) as z:
        if z.testzip():
            raise Unsupported("the result is not a sound zip file")
    return bytes(out)


def main():
    root, out = map(pathlib.Path, sys.argv[1:])
    jobs = [(p, patch_library) for p in (root / "system/lib64/libcutils.so", root / "vendor/lib64/libcutils.so")]
    jobs += [(p, patch_apex) for p in sorted((root / "system/apex").glob("*.apex"))]
    done, media = 0, False
    for path, patch in jobs:
        try:
            result = patch(path.read_bytes())
        except Unsupported as e:
            sys.exit(f"{path}: {e}")
        if result is None:
            continue
        target = out / path.relative_to(root)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(result)
        done += 1
        media |= ARC not in result and NO_WRITEBACK in result
        print("patched", path.relative_to(root))
    if not media:
        sys.exit("MediaProvider's setting was not found")
    print(done, "files")


main()
