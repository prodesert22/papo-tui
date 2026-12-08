#!/usr/bin/env python3
"""Merge identical common assets, rejecting collisions between build jobs."""

import gzip
from pathlib import Path
import shutil
import sys
from bootstrap import sha256


def same_source(path, target):
    """Every distribution writes the source archive from the same commit, compressed by its own
    zlib: the archive is the same when the tar inside is."""
    if not path.name.endswith("-source.tar.gz"):
        return False
    with gzip.open(path, "rb") as ours, gzip.open(target, "rb") as theirs:
        while True:
            a, b = ours.read(1 << 20), theirs.read(1 << 20)
            if a != b:
                return False
            if not a:
                return True


def assemble(source, destination):
    destination.mkdir(parents=True, exist_ok=True)
    for path in sorted(source.rglob("*")):
        if not path.is_file():
            continue
        target = destination / path.name
        if target.exists():
            if sha256(path) != sha256(target) and not same_source(path, target):
                raise RuntimeError(f"Nonidentical duplicate release asset: {path.name}")
        else:
            shutil.copy2(path, target)


if __name__ == "__main__":
    assemble(Path(sys.argv[1]), Path(sys.argv[2]))
