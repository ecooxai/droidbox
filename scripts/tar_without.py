#!/usr/bin/env python3
"""Copies a tar from stdin to stdout without the paths listed in a file. Fails if one of them was not found."""
import sys
import tarfile

drop = {l.strip().strip("/") for l in open(sys.argv[1]) if l.strip() and not l.startswith("#")}
seen = set()
with tarfile.open(fileobj=sys.stdin.buffer, mode="r|") as src, \
        tarfile.open(fileobj=sys.stdout.buffer, mode="w|", format=tarfile.PAX_FORMAT) as dst:
    for m in src:
        parts = m.name.strip("/").split("/")
        hit = next((p for i in range(len(parts)) if (p := "/".join(parts[:i + 1])) in drop), None)
        if hit:
            seen.add(hit)
        elif m.name != ".dockerenv":
            dst.addfile(m, src.extractfile(m) if m.isreg() else None)
if drop - seen:
    sys.exit("not in the image: " + ", ".join(sorted(drop - seen)))
