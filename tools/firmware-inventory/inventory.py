"""Hash regular files of a local, offline firmware sample. Never execute them."""
import argparse
import hashlib
import json
import os
import stat
import struct
from pathlib import Path


def regular_mode(path):
    info = path.lstat()
    if getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        return 0
    return info.st_mode


def classify(header):
    if header.startswith(b"\x7fELF") and len(header) >= 20:
        if header[4] in (1, 2) and header[5] in (1, 2):
            order = "<" if header[5] == 1 else ">"
            return {"format": "ELF", "bits": header[4] * 32,
                    "e_machine": struct.unpack_from(order + "H", header, 18)[0]}
    if header.startswith(b"MZ"):
        return {"format": "MZ signature"}
    if header.startswith(b"PK\x03\x04"):
        return {"format": "ZIP local header"}
    return {"format": "unidentified"}


def inventory(root):
    if not stat.S_ISDIR(regular_mode(root)):
        raise ValueError("Supply a local directory containing offline samples.")
    def raise_error(error):
        raise error

    for directory, subdirs, names in os.walk(root, followlinks=False, onerror=raise_error):
        base = Path(directory)
        subdirs[:] = sorted(name for name in subdirs if stat.S_ISDIR(regular_mode(base / name)))
        for name in sorted(names):
            path = base / name
            if not stat.S_ISREG(regular_mode(path)):
                continue
            with path.open("rb") as stream:
                header = stream.read(64)
                digest = hashlib.sha256(header)
                size = len(header)
                for block in iter(lambda: stream.read(1024 * 1024), b""):
                    digest.update(block)
                    size += len(block)
            yield {"path": path.relative_to(root).as_posix(), "bytes": size,
                   "sha256": digest.hexdigest(), **classify(header)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    print(json.dumps({"schema": 1, "files": list(inventory(args.directory))}, indent=2))
