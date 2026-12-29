#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The ramdisk of a base image: the loader behind its header, and which boot partition it
serves (GlassineOS/boot docs/boot-partition.md, "A FAT area behind a base layer").

pack-loader.py LOADER.EFI BOOT_PART BOOT_OFFSET OUT"""
import struct
import sys
import zlib


def pack(loader, part, offset):
    assert 1 <= len(loader) <= (3 << 20) - 4096 and loader[:2] == b"MZ"
    assert 1 <= part <= 128 and offset >= 1 << 20 and offset % 4096 == 0
    h = struct.pack("<8sIIQI", b"GLLOADER", 1, 0, len(loader), zlib.crc32(loader))
    h += struct.pack("<I", zlib.crc32(h))
    text = f"boot_part={part}\nboot_offset={offset}\n".encode()
    return h.ljust(2048, b"\0") + text.ljust(2048, b"\0") + loader


if __name__ == "__main__":
    f, part, offset, out = sys.argv[1:]
    with open(out, "wb") as o:
        o.write(pack(open(f, "rb").read(), int(part), int(offset)))
