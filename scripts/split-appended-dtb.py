#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Split an Image.gz-dtb style kernel into the gzip stream and appended DTB(s).

Usage: split-appended-dtb.py <kernel> <outdir>
Writes <outdir>/Image (decompressed), <outdir>/dtb.N and prints a summary.
"""
import os
import struct
import sys
import zlib

FDT_MAGIC = b"\xd0\x0d\xfe\xed"


def main(path, outdir):
    data = open(path, "rb").read()
    os.makedirs(outdir, exist_ok=True)
    if data[:2] != b"\x1f\x8b":
        sys.exit(f"{path}: not gzip (starts {data[:4].hex()})")
    d = zlib.decompressobj(16 + zlib.MAX_WBITS)
    image = d.decompress(data) + d.flush()
    gz_end = len(data) - len(d.unused_data)
    open(os.path.join(outdir, "Image"), "wb").write(image)
    print(f"gzip stream: {gz_end} bytes -> Image {len(image)} bytes")
    if image[56:60] == b"ARM\x64":
        text_offset, image_size, flags = struct.unpack("<QQQ", image[8:32])
        print(f"arm64 Image header: text_offset={text_offset:#x} image_size={image_size:#x} "
              f"flags={flags:#x}")
    banner = image.find(b"Linux version ")
    if banner >= 0:
        print(image[banner:image.index(b"\n", banner)].decode(errors="replace"))
    rest, off, n = data[gz_end:], 0, 0
    while True:
        i = rest.find(FDT_MAGIC, off)
        if i < 0:
            break
        size = struct.unpack(">I", rest[i + 4:i + 8])[0]
        open(os.path.join(outdir, f"dtb.{n}"), "wb").write(rest[i:i + size])
        print(f"dtb.{n}: offset +{gz_end + i} size {size}")
        n, off = n + 1, i + size
    tail = len(rest) - off
    print(f"{n} DTB(s) appended; {tail} trailing bytes after last DTB")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
