#!/usr/bin/env python3
"""Find base-game code addresses in Addon.exe by the bytes at and before them.

    tools/map_bytes.py ADDR...

For addresses inside a function the listings do not cover, such as a code
pointer into a CRT routine. Prints each hit with the window that made it unique.
"""
import struct
import sys
from pathlib import Path


def image(path):
    data = Path(path).read_bytes()
    pe = struct.unpack_from("<I", data, 0x3c)[0]
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    optional = struct.unpack_from("<H", data, pe + 20)[0]
    base = struct.unpack_from("<I", data, pe + 24 + 28)[0]
    size, rva, _, raw = struct.unpack_from("<IIII", data, pe + 24 + optional + 8)
    assert sections
    return base + rva, data[raw:raw + size]


def main():
    base_va, base = image("original/Anno4.exe")
    addon_va, addon = image("original/Addon.exe")
    for text in sys.argv[1:]:
        address = int(text, 16)
        offset = address - base_va
        hit = None
        for before, after in ((16, 48), (0, 48), (16, 24), (0, 24), (0, 16), (8, 8), (0, 12)):
            needle = base[offset - before:offset + after]
            first = addon.find(needle)
            if first >= 0 and addon.find(needle, first + 1) < 0:
                hit = (addon_va + first + before, before + after)
                break
        print("%08x -> %s" % (address, "%08x (%d bytes)" % hit if hit else "not found"))


if __name__ == "__main__":
    main()
