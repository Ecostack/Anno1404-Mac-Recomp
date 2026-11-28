#!/usr/bin/env python3
"""Pair Anno4.exe functions with their Addon.exe copies and map addresses across.

    tools/match_functions.py <base listings> <addon listings> [--map ADDR ...]

Two functions pair when their instructions match once the addresses in the
image are hidden. A shape seen once on each side pairs at once; repeated shapes
pair by the order of the paired functions around them. Addresses inside a
function map by instruction index.
"""
import argparse
import bisect
import collections
import hashlib
import json
import re
from pathlib import Path

IMAGE = re.compile(r"0x[0-9a-f]+")
LOW, HIGH = 0x400000, 0x1400000


def hide(match):
    return "@" if LOW <= int(match.group(0), 16) < HIGH else match.group(0)


def load(listings):
    functions = {}
    for path in sorted((listings / "functions").glob("*.asm")):
        lines = [line.split("  ", 1) for line in path.read_text().splitlines()]
        lines = [line for line in lines if len(line) == 2]
        if not lines:
            continue
        shape = hashlib.sha1("\n".join(IMAGE.sub(hide, text) for _, text in lines).encode()).digest()
        functions[int(path.stem, 16)] = (shape, [int(address, 16) for address, _ in lines])
    return functions


def match(base, addon):
    by_shape = collections.defaultdict(lambda: ([], []))
    for side, functions in enumerate((base, addon)):
        for address in sorted(functions):
            by_shape[functions[address][0]][side].append(address)
    pairs = {}
    for left, right in by_shape.values():
        if len(left) == 1 and len(right) == 1:
            pairs[left[0]] = right[0]
    # Each pass places a repeated shape between its nearest paired neighbours.
    for _ in range(4):
        keys = sorted(pairs)
        added = 0
        for left, right in by_shape.values():
            if len(left) == 1 and len(right) == 1:
                continue
            taken = set(pairs.values())
            free = [a for a in right if a not in taken]
            for address in left:
                if address in pairs:
                    continue
                i = bisect.bisect_left(keys, address)
                low = pairs[keys[i - 1]] if i else 0
                high = pairs[keys[i]] if i < len(keys) else 1 << 32
                inside = [a for a in free if low < a < high]
                if len(inside) == 1:
                    pairs[address] = inside[0]
                    free.remove(inside[0])
                    added += 1
        if not added:
            break
    return pairs


def map_address(address, base, addon, pairs, starts):
    i = bisect.bisect_right(starts, address) - 1
    start = starts[i]
    if start not in pairs:
        return None, start
    source = base[start][1]
    if address not in source:
        return None, start
    return addon[pairs[start]][1][source.index(address)], start


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base", type=Path)
    parser.add_argument("addon", type=Path)
    parser.add_argument("--map", nargs="*", default=[], help="Base-game addresses to map, in hex")
    parser.add_argument("--out", type=Path, help="Write the pairs here as JSON")
    args = parser.parse_args()
    base, addon = load(args.base), load(args.addon)
    pairs = match(base, addon)
    print("base %d, addon %d, paired %d (%.1f%% of base, %.1f%% of addon)" % (
        len(base), len(addon), len(pairs), 100 * len(pairs) / len(base), 100 * len(pairs) / len(addon)))
    print("instructions paired: %.1f%% of base" % (
        100 * sum(len(base[a][1]) for a in pairs) / sum(len(f[1]) for f in base.values())))
    starts = sorted(base)
    for text in args.map:
        address = int(text, 16)
        mapped, start = map_address(address, base, addon, pairs, starts)
        print("%08x -> %s (in %08x)" % (address, "%08x" % mapped if mapped else "unmapped", start))
    if args.out:
        args.out.write_text(json.dumps({"%08x" % a: "%08x" % b for a, b in sorted(pairs.items())}, indent=0) + "\n")


if __name__ == "__main__":
    main()
