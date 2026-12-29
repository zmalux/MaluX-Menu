"""Packs a folder of menu pictures into one file for the installer (CHIEV_IMAGES_DIR).

Format: b"CHIVIMG1", u32 count, then per file: u16 name length, the name (UTF-8, '/' separated, relative to the
folder), u32 size, the bytes. Little endian. Only .png, .jpg, .jpeg, .webp and .svg files are taken,
and CREDITS.txt (whose photos they are)."""
import os
import struct
import sys

def main():
    src, out = sys.argv[1], sys.argv[2]
    files = []
    for root, _, names in os.walk(src):
        for n in sorted(names):
            if n != "CREDITS.txt" and os.path.splitext(n)[1].lower() not in (".png", ".jpg", ".jpeg", ".webp", ".svg"):
                continue
            full = os.path.join(root, n)
            rel = os.path.relpath(full, src).replace(os.sep, "/")
            if ".." in rel:
                continue
            files.append((rel, full))
    files.sort()
    with open(out + ".tmp", "wb") as f:
        f.write(b"CHIVIMG1")
        f.write(struct.pack("<I", len(files)))
        for rel, full in files:
            name = rel.encode("utf-8")
            data = open(full, "rb").read()
            f.write(struct.pack("<H", len(name)))
            f.write(name)
            f.write(struct.pack("<I", len(data)))
            f.write(data)
    os.replace(out + ".tmp", out)
    print(f"Chiev VI setup: {len(files)} pictures packed")

if __name__ == "__main__":
    main()
