#!/usr/bin/env python3
"""Makes the guest's root for Android hosts out of the image made for Docker, as a tar.

Kernels of Android phones have no pid namespaces, so the guest's init is not process 1 there, and it may not change
the host's /sys or attach cgroup programs.

usage: docker export CONTAINER | android_root.py FOLDER_OF_HELPERS > root.tar
"""
import io
import pathlib
import re
import sys
import tarfile

X86, ARM = 62, 183
NOT_EXPECTED = "expected one place to patch, found"


def patch(elf, by_machine):
    """Replaces the one match of the machine's pattern; the pattern's first group is what gets replaced."""
    pattern, new = by_machine[int.from_bytes(elf[18:20], "little")]
    found = list(re.finditer(pattern, elf, re.S))
    if len(found) != 1:
        sys.exit(f"{NOT_EXPECTED} {len(found)}")
    at = found[0].start(1)
    return elf[:at] + new + elf[at + len(new):]


def cgroup_setup(elf):
    """CgroupSetup() refuses to run unless getpid() == 1: the call becomes the number 1."""
    return patch(elf, {X86: (rb"(\xe8....)\x83\xf8\x01", bytes.fromhex("b801000000")),
                       ARM: (rb"(...[\x94-\x97])\x1f\x04\x00\x71", bytes.fromhex("20008052"))})


def init(elf):
    """Setting selinux.restorecon_recursive starts a relabelling thread, which sets it again when done; that is only
    stored if it comes from process 1. Here it would go on for ever, and storage never be unlocked. SELinux is off in
    the guest, so there is nothing to relabel: always store it."""
    return patch(elf, {X86: (rb"\x66\x0f\x38\x17\xc0\x0f\x85....\x41\x83\x3e\x01(\x0f\x84)....", b"\x90\xe9"),
                       # orr, cbnz, ldr, [cmp w8, #1 -> cmp wzr, wzr], b.eq
                       ARM: (rb"\x28\x01\x08\xaa...\xb5\xc8\x02\x40\xb9(\x1f\x05\x00\x71)...\x54",
                             bytes.fromhex("ff031f6b"))})


def init_rc(text):
    line = b"    mount sysfs sysfs /sys remount rw nodev\n"  # /sys is the host's
    if text.count(line) != 1:
        sys.exit("init.rc: the remount of /sys is not there")
    return text.replace(line, b"")


def netd_rc(text):
    first = b"    class main\n"
    if text.count(first) != 1:
        sys.exit("netd.rc: not as expected")
    return text.replace(first, first + b"    setenv LD_PRELOAD libdroidbox_netd.so\n"
                                       b"    socket droidbox_inet seqpacket 0666 root root\n")


def zygote_rc(text):
    first = b"    class main\n"
    if first not in text:
        sys.exit("zygote.rc: not as expected")
    return text.replace(first, first + b"    setenv LD_PRELOAD libdroidbox_inet.so\n")


CHANGES = {"system/lib64/libprocessgroup_setup.so": cgroup_setup, "system/bin/init": init,
           "system/etc/init/hw/init.rc": init_rc, "system/etc/init/netd.rc": netd_rc,
           "system/etc/init/hw/init.zygote64.rc": zygote_rc}
HELPERS = "libdroidbox_netd.so", "libdroidbox_inet.so"


def main():
    helpers = pathlib.Path(sys.argv[1])
    left = dict(CHANGES)
    with tarfile.open(fileobj=sys.stdin.buffer, mode="r|") as src, \
            tarfile.open(fileobj=sys.stdout.buffer, mode="w|", format=tarfile.PAX_FORMAT) as dst:
        for m in src:
            if m.name == ".dockerenv" or m.name == "etc" or m.name.startswith("etc/"):
                continue  # Docker puts its own files in /etc
            data = src.extractfile(m) if m.isreg() else None
            change = left.pop(m.name, None)
            if change:
                new = change(data.read())
                m.size, data = len(new), io.BytesIO(new)
            dst.addfile(m, data)
        if left:
            sys.exit(f"not in the image: {', '.join(left)}")
        link = tarfile.TarInfo("etc")
        link.type, link.linkname, link.mode = tarfile.SYMTYPE, "/system/etc", 0o777
        dst.addfile(link)
        ipc = tarfile.TarInfo("ipc")  # init makes it, but here the root is read-only
        ipc.type, ipc.mode = tarfile.DIRTYPE, 0o777
        dst.addfile(ipc)
        for name in HELPERS:
            helper = (helpers / name).read_bytes()
            so = tarfile.TarInfo(f"system/lib64/{name}")
            so.size, so.mode = len(helper), 0o644
            dst.addfile(so, io.BytesIO(helper))


main()
