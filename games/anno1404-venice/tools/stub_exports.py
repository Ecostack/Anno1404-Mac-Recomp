#!/usr/bin/env python3
"""Print [imports.stubs] for Addon.exe's NetComEngine3.dll imports.

The stack argument count comes from each MSVC decorated name; a by-value
struct return adds its hidden pointer. Every export is thiscall, so the count
leaves out `this`.
"""
import re
import struct
from pathlib import Path


def parse_name(text, i):
    while text[i] != "@":
        if text[i].isdigit():
            i += 1
        else:
            i = text.index("@", i) + 1
    return i + 1


def parse_type(text, i):
    """Index after the type at i, and its size in stack slots."""
    c = text[i]
    if c in "XHIGDFEJKMNC":
        return i + 1, 0 if c == "X" else 2 if c == "N" else 1
    if c == "_":
        return i + 2, 2 if text[i + 1] in "JK" else 1
    if c in "PA":
        if text[i + 2] in "UV":
            return parse_name(text, i + 3), 1
        return parse_type(text, i + 2)[0], 1
    if c == "W":
        return parse_name(text, i + 2), 1
    if c in "UV":
        raise ValueError("by-value class argument in " + text)
    raise ValueError("unknown type at %d in %s" % (i, text))


def stack_args(name):
    match = re.search(r"@@([QU][AB])E", name)
    if not match:
        raise ValueError("not a thiscall member: " + name)
    i = match.end()
    hidden = 0
    if name[i] == "@":  # constructors and destructors return nothing
        i += 1
    elif name.startswith("?A", i):
        hidden = name[i + 2] in "UV"
        i = parse_name(name, i + 3) if name[i + 2] in "UV" else parse_type(name, i + 2)[0]
    else:
        i = parse_type(name, i)[0]
    count, seen = hidden, []
    while name[i] not in "@Z":
        if name[i] == "X":
            break
        if name[i].isdigit():
            slots = seen[int(name[i])]
            i += 1
        else:
            i, slots = parse_type(name, i)
            seen.append(slots)
        count += slots
    return count


def delay_imports(path):
    data = Path(path).read_bytes()
    pe = struct.unpack_from("<I", data, 0x3c)[0]
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    size = struct.unpack_from("<H", data, pe + 20)[0]
    table = [struct.unpack_from("<IIII", data, pe + 24 + size + 40 * i + 8) for i in range(sections)]

    def offset(rva):
        for virtual, va, raw_size, raw in table:
            if va <= rva < va + max(virtual, raw_size):
                return rva - va + raw

    def text(at):
        return data[at:data.index(b"\0", at)].decode()

    at = offset(struct.unpack_from("<I", data, pe + 24 + 96 + 13 * 8)[0])
    while True:
        _, name, _, _, names = struct.unpack_from("<IIIII", data, at)
        at += 32
        if not name:
            return
        if text(offset(name)).lower() == "netcomengine3.dll":
            slot = offset(names)
            while True:
                value = struct.unpack_from("<I", data, slot)[0]
                slot += 4
                if not value:
                    break
                yield text(offset(value) + 2)


print('[imports.stubs."NetComEngine3.dll"]')
for export in sorted(set(delay_imports("original/Addon.exe"))):
    print('"%s" = %d' % (export, stack_args(export)))
