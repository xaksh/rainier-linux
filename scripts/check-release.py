#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Look for things that must not be in a release: check-release.py WORDS ZIP...

WORDS is a text file of your own, never committed: one name, address, network
or serial number per line. Zips, app packages, tarballs and compressed kernels are
opened; a card image is read file by file with debugfs, its
FAT part as plain bytes. Ends with 1 if anything is found.
"""
import bz2, hashlib, io, lzma, pathlib, re, subprocess, sys, tarfile, tempfile, zipfile, zlib

VENDOR = {   # BB10's own files, by SHA-256 prefix
    "88b54495": "Wi-Fi firmware", "645d4856": "Wi-Fi settings", "99856a92": "Bluetooth firmware",
}
RULES = {
    "private key": rb"-----BEGIN [A-Z ]*PRIVATE KEY-----\s+[A-Za-z0-9+/=]{20}",
    "SSH public key": rb"ssh-(?:rsa|ed25519) AAAA[A-Za-z0-9+/]{60}",
    "home folder": rb"/home/(?!user\b|runner\b|buildd?\b|linuxbrew\b|USER\b)[a-z][\w.-]*/",
    "Windows user folder": rb"[A-Z]:\\Users\\[A-Za-z]\w+",
    "Wi-Fi password": rb"\n\s*psk=(?:\"|[0-9a-f]{64})",
}
hits, files = {}, 0

def note(kind, where, what):
    hits.setdefault((kind, what), []).append(where)

def scan(data, where):
    global files
    files += 1
    kind = VENDOR.get(hashlib.sha256(data).hexdigest()[:8])
    if kind:
        note("BB10 file", where, kind)
    low = data.lower()
    for w in WORDS:
        for form in (w, w.decode().encode("utf-16-le")):
            i = low.find(form)
            if i >= 0:
                note("word", where, repr(data[max(0, i - 24):i + len(form) + 24]))
    for name, rx in RULES.items():
        for m in list(re.finditer(rx, data))[:3]:
            note(name, where, repr(m.group()[:70]))

def walk(data, where, depth=0):
    scan(data, where)
    if depth > 6:
        return
    if data[:4] == b"PK\3\4":
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for n in z.namelist():
                if not n.endswith("/"):
                    walk(z.read(n), f"{where}!{n}", depth + 1)
        return
    if data[257:262] == b"ustar":
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            for m in t:
                scan(m.uname.encode() + b" " + m.gname.encode(), f"{where}!{m.name} (owner)")
                if m.isfile():
                    walk(t.extractfile(m).read(), f"{where}!{m.name}", depth + 1)
        return
    # compressed data at any place: kernels, their configuration, archives
    for magic, new in ((b"\x1f\x8b\x08", lambda: zlib.decompressobj(31)), (b"\xfd7zXZ\0", lambda: lzma.LZMADecompressor()),
                       (b"BZh91AY&SY", lambda: bz2.BZ2Decompressor())):
        i = data.find(magic)
        while i >= 0 and "linux-7.3.8.tar" not in where:
            try:
                out = new().decompress(data[i:])
            except (zlib.error, lzma.LZMAError, OSError, EOFError):
                out = b""
            if len(out) > 256:
                walk(out, f"{where}@{i:x}", depth + 1)
            i = data.find(magic, i + 1)

def image(path, where):
    with open(path, "rb") as f, tempfile.TemporaryDirectory(dir=path.parent) as d:
        fat = f.read(257 << 20)
        walk(fat, where + " (first partition)")
        ext = pathlib.Path(d, "ext4")
        with open(ext, "wb") as o:
            while b := f.read(1 << 24):
                o.write(b)
        # bytes of files that were deleted again count too
        with open(ext, "rb") as g:
            tail = b""
            while b := g.read(1 << 26):
                scan(tail + b, where + " (raw)"); tail = b[-256:]
        root = pathlib.Path(d, "root"); root.mkdir()
        subprocess.run(["debugfs", "-R", f"rdump / {root}", str(ext)], check=True, capture_output=True)
        for p in root.rglob("*"):
            if p.is_symlink():
                scan(str(p.readlink()).encode(), f"{where}:/{p.relative_to(root)} (link)")
            elif p.is_file():
                try:
                    walk(p.read_bytes(), f"{where}:/{p.relative_to(root)}")
                except PermissionError:
                    subprocess.run(["chmod", "u+r", str(p)], check=True)
                    walk(p.read_bytes(), f"{where}:/{p.relative_to(root)}")

WORDS = [w.strip().lower().encode() for w in open(sys.argv[1], encoding="utf-8") if w.strip()]
for z in map(pathlib.Path, sys.argv[2:]):
    with zipfile.ZipFile(z) as f, tempfile.TemporaryDirectory(dir=z.parent) as d:
        for n in f.namelist():
            scan(n.encode(), f"{z.name}!{n} (name)")
            if n.endswith(".img"):
                image(pathlib.Path(f.extract(n, d)), f"{z.name}!{n}")
            elif not n.endswith("/"):
                walk(f.read(n), f"{z.name}!{n}")
print(f"{files} pieces read")
for (kind, what), where in sorted(hits.items()):
    print(f"{kind}: {what}\n    {len(where)}x, first in {where[0]}")
sys.exit(bool(hits))
