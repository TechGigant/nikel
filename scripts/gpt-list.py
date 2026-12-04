#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""List the GPT partitions of a raw disk image. Opens the image read-only."""
import struct
import sys
import uuid
import zlib

SECTOR = 512


def main(path):
    with open(path, "rb") as f:
        f.seek(SECTOR)
        hdr = f.read(92)
        if hdr[:8] != b"EFI PART":
            sys.exit("no GPT header at LBA 1")
        (rev, hsize, hcrc, _, cur, backup, first, last, guid, ent_lba, n_ent,
         ent_size, ent_crc) = struct.unpack("<8xIIIIQQQQ16sQIII", hdr)
        chk = bytearray(hdr[:hsize])
        chk[16:20] = b"\0\0\0\0"
        print(f"# GPT rev {rev >> 16}.{rev & 0xffff}, disk GUID {uuid.UUID(bytes_le=guid)}")
        print(f"# header CRC {'ok' if zlib.crc32(chk) == hcrc else 'BAD'}; "
              f"usable LBA {first}..{last}; backup hdr @ {backup}")
        f.seek(ent_lba * SECTOR)
        ents = f.read(n_ent * ent_size)
        print(f"# entries CRC {'ok' if zlib.crc32(ents) == ent_crc else 'BAD'}")
        print(f"{'#':>3} {'start':>10} {'end':>10} {'sectors':>10} {'size':>12}  name")
        for i in range(n_ent):
            e = ents[i * ent_size:(i + 1) * ent_size]
            if e[:16] == b"\0" * 16:
                continue
            s, en = struct.unpack("<QQ", e[32:48])
            name = e[56:128].decode("utf-16-le").rstrip("\0")
            n = en - s + 1
            print(f"{i + 1:>3} {s:>10} {en:>10} {n:>10} {n * SECTOR:>12}  {name}")


if __name__ == "__main__":
    main(sys.argv[1])
