#!/usr/bin/env python3
"""Ghidra-free listings: a function table plus the player's own executable.

    listings.py generate --table TABLE --exe EXE --out DIR
        Write DIR/functions.tsv and DIR/functions/<entry>.asm, as Ghidra's
        ExportProgram.java does, from the table and the player's own file.
    listings.py export --listings DIR --exe EXE --out TABLE [--note TEXT]
        Developer step, once per supported executable: record the function
        bodies of existing Ghidra listings as a table.
    listings.py check --listings DIR --exe EXE
        Decode every listed instruction and compare it with Ghidra's line.

A table holds only addresses: each function's entry and the address ranges of
its instructions, under the SHA-256 of the executable they describe. It holds
no bytes, names or strings of the program, so it can be tracked in a game's
profile. The instructions are decoded with capstone and spelled in the
listing grammar of Ghidra 12.1, so translate.py reads the same lines whichever
way they were made.
"""

import argparse
import hashlib
import multiprocessing
import os
import sys

import capstone
import capstone.x86_const as X

# ----------------------------------------------------------------- spelling --

#: Capstone's condition names that Ghidra spells otherwise.
COND = {"E": "Z", "NE": "NZ", "B": "C", "AE": "NC"}
REP = {"rep": "REP", "repe": "REPE", "repz": "REPE", "repne": "REPNE", "repnz": "REPNE"}
#: MOVS, STOS and the other string opcodes: Ghidra writes their implicit registers.
STRING_OPCODES = {0x6C, 0x6D, 0x6E, 0x6F, 0xA4, 0xA5, 0xA6, 0xA7, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF}
STRING_OPS = {"MOVS": ["ES:EDI", "ESI"], "STOS": ["ES:EDI"], "LODS": ["ESI"],
              "SCAS": ["ES:EDI"], "CMPS": ["ES:EDI", "ESI"]}
BRANCH_GROUPS = (X.X86_GRP_JUMP, X.X86_GRP_CALL)
#: x87 memory operands that are integers or state blocks, not float/double.
X87_INT = ("FI", "FNST", "FSTCW", "FSTSW", "FSTENV", "FLDCW", "FLDENV", "FNSAVE", "FSAVE",
           "FRSTOR", "FBLD", "FBSTP", "FXSAVE", "FXRSTOR")
#: Memory operands Ghidra writes without a size word.
UNSIZED = {"LEA", "FNSTENV", "FSTENV", "FLDENV", "FNSAVE", "FSAVE", "FRSTOR"}
BIT_TESTS = {"BT", "BTS", "BTR", "BTC"}
#: A WAIT before one of these is one instruction for Ghidra, spelled without the N.
WAIT_FORMS = {"FNSTSW": "FSTSW", "FNSTCW": "FSTCW", "FNSAVE": "FSAVE",
              "FNSTENV": "FSTENV", "FNCLEX": "FCLEX", "FNINIT": "FINIT"}

# x87 register forms by opcode byte and ModRM reg field: (mnemonic, form).
# Forms: "i" ST(i); "0i" ST0,ST(i); "i0" ST(i),ST0; "p" a pop form, bare for
# ST1 and ST(i),ST0 otherwise; "b" bare for ST1 and ST(i) otherwise.
_D8 = ["FADD", "FMUL", "FCOM", "FCOMP", "FSUB", "FSUBR", "FDIV", "FDIVR"]
X87_REG = {
    0xD8: [(m, "b" if m in ("FCOM", "FCOMP") else "i" if m == "FMUL" else "0i") for m in _D8],
    0xDC: [(m, "i" if m == "FMUL" else "i0")
           for m in ["FADD", "FMUL", "FCOM", "FCOMP", "FSUBR", "FSUB", "FDIVR", "FDIV"]],
    0xDE: [("FADDP", "p"), ("FMULP", "b"), None, None,
           ("FSUBRP", "p"), ("FSUBP", "p"), ("FDIVRP", "p"), ("FDIVP", "p")],
    0xD9: [("FLD", "i"), ("FXCH", "b")] + [None] * 6,
    0xDD: [("FFREE", "i"), None, ("FST", "i"), ("FSTP", "i"), ("FUCOM", "b"), ("FUCOMP", "b"),
           None, None],
    0xDA: [("FCMOVB", "0i"), ("FCMOVE", "0i"), ("FCMOVBE", "0i"), ("FCMOVU", "0i")] + [None] * 4,
    0xDB: [("FCMOVNB", "0i"), ("FCMOVNE", "0i"), ("FCMOVNBE", "0i"), ("FCMOVNU", "0i"),
           None, ("FUCOMI", "0i"), ("FCOMI", "0i"), None],
    0xDF: [None] * 5 + [("FUCOMIP", "0i"), ("FCOMIP", "0i"), None],
}


def _mnemonic(m):
    for prefix in ("J", "SET", "CMOV"):
        if m.startswith(prefix) and m[len(prefix):] in COND:
            return prefix + COND[m[len(prefix):]]
    return m


def _size_word(nbytes, m):
    if m.startswith("F") and not m.startswith(X87_INT):
        return {4: "float", 8: "double", 10: "extended double"}[nbytes]
    return {1: "byte", 2: "word", 4: "dword", 6: "fword", 8: "qword", 10: "tword",
            16: "xmmword"}[nbytes]


def _hex(value, pad=False):
    if value < 0:
        return "-0x%x" % -value
    return "0x%08x" % value if pad else "0x%x" % value


def _operand(ci, op, m, branch, sized):
    if op.type == X.X86_OP_REG:
        reg = ci.reg_name(op.reg).upper()
        return "ST" + reg[3:-1] if reg.startswith("ST(") else reg
    if op.type == X.X86_OP_IMM:
        if branch:
            return _hex(op.imm & 0xFFFFFFFF, pad=True)
        if m == "IMUL":           # the three-operand form's immediate is signed
            return _hex(op.imm - (1 << 32) if op.imm >= 1 << 31 else op.imm)
        return _hex(op.imm)
    parts = []
    if op.mem.base:
        parts.append(ci.reg_name(op.mem.base).upper())
    if op.mem.index:
        parts.append("%s*0x%x" % (ci.reg_name(op.mem.index).upper(), op.mem.scale))
    seg = ci.reg_name(op.mem.segment).upper() + ":" if op.mem.segment else ""
    if op.mem.disp or not parts or (op.mem.index and not op.mem.base):
        absolute = not parts
        # An 8-bit displacement reads signed; a 32-bit one as its unsigned dword.
        disp8 = op.mem.base and ci.modrm >> 6 == 1
        disp = op.mem.disp if disp8 else op.mem.disp & 0xFFFFFFFF
        parts.append(_hex(disp, pad=absolute and not seg and m != "LEA"))
    inner = "%s[%s]" % (seg, " + ".join(parts))
    return "%s ptr %s" % (_size_word(op.size, m), inner) if sized else inner


def _x87_register_form(ci):
    """Ghidra's spelling of an x87 instruction on stack registers, or None."""
    b = bytes(ci.bytes)
    if len(b) != 2 or b[0] not in X87_REG or b[1] < 0xC0:
        return None
    if b == b"\xde\xd9":
        return "FCOMPP"
    entry = X87_REG[b[0]][(b[1] >> 3) & 7]
    if entry is None:
        return None
    m, form = entry
    st = "ST%d" % (b[1] & 7)
    ops = {"i": st, "0i": "ST0," + st, "i0": st + ",ST0",
           "p": "" if st == "ST1" else st + ",ST0", "b": "" if st == "ST1" else st}[form]
    return m + (" " + ops if ops else "")


def spell(ci, rename=None):
    """One capstone instruction (detail on) as a Ghidra listing line."""
    x87 = _x87_register_form(ci)
    if x87:
        return "%08x  %s" % (ci.address, x87)
    words = ci.mnemonic.split()
    rep = None
    if words[0] == "lock" and len(words) > 1:
        rep, words = "LOCK", words[1:]
    elif words[0] in REP:
        rep, words = REP[words[0]], words[1:]
    m = rename or _mnemonic(words[-1].upper())
    if m.startswith("PREFETCH") and ci.opcode[:2] == [0x0F, 0x18]:
        # Ghidra decodes 0F 18 as the hint NOP, with a dword memory operand.
        mem = ci.operands[0]
        mem.size = 4
        return "%08x  NOP %s" % (ci.address, _operand(ci, mem, "NOP", False, True))
    branch = any(g in BRANCH_GROUPS for g in ci.groups)
    moffs = ci.opcode[0] in (0xA0, 0xA1, 0xA2, 0xA3)     # MOV with a bare address
    sized = (m not in UNSIZED and not moffs
             and not (m in BIT_TESTS and ci.operands[-1].type == X.X86_OP_REG))
    ops = [_operand(ci, o, m, branch, sized) for o in ci.operands]
    if ci.opcode[0] in STRING_OPCODES:
        ops = STRING_OPS.get(m[:4], ops)
    elif rep and rep != "LOCK":
        rep = None                                       # rep ret and other stray prefixes
    if m == "XCHG" and 0x91 <= ci.opcode[0] <= 0x97:
        ops = ["EAX", ops[0] if ops[0] != "EAX" else ops[1]]
    if m == "XLATB":
        m, ops = "XLAT", ["EBX"]
    return "%08x  %s%s%s" % (ci.address, m, "." + rep if rep else "",
                             " " + ",".join(ops) if ops else "")


class Image(object):
    """A PE file mapped at its preferred base, as Ghidra and the translator see it."""

    def __init__(self, path):
        import pefile
        raw = open(path, "rb").read()
        self.sha256 = hashlib.sha256(raw).hexdigest()
        pe = pefile.PE(data=raw, fast_load=True)
        self.base, size = pe.OPTIONAL_HEADER.ImageBase, pe.OPTIONAL_HEADER.SizeOfImage
        data = pe.get_memory_mapped_image()
        self.data = (data + bytes(max(0, size - len(data))))[:size]
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True

    def decode(self, va):
        """(line, length) of the instruction at va; (None, 0) if it does not decode."""
        off = va - self.base
        ci = next(self.md.disasm(self.data[off:off + 16], va, 1), None)
        if ci is None:
            return None, 0
        if ci.mnemonic == "wait":
            nxt = next(self.md.disasm(self.data[off + 1:off + 17], va + 1, 1), None)
            if nxt is not None and nxt.mnemonic.upper() in WAIT_FORMS:
                text = spell(nxt, WAIT_FORMS[nxt.mnemonic.upper()])
                return "%08x" % va + text[8:], 1 + nxt.size
        return spell(ci), ci.size


# -------------------------------------------------------------------- table --

def read_table(path):
    """(sha256, [(entry hex, [(start, length)])]) from a function table."""
    sha, rows = None, []
    with open(path) as fh:
        for line in fh:
            line = line.rstrip("\n")
            if line.startswith("# sha256 "):
                sha = line.split()[2]
            if not line or line.startswith("#"):
                continue
            entry, spec = line.split("\t")
            rows.append((entry, [tuple(int(x, 16) for x in r.split("+")) for r in spec.split(",") if r]))
    if sha is None:
        raise ValueError("%s has no '# sha256' line" % path)
    return sha, rows


_image = None


def _init(exe):
    global _image
    _image = Image(exe)


def _listing(row):
    """Decode one function's ranges; every range must end on an instruction boundary."""
    entry, ranges = row
    lines = []
    for start, length in ranges:
        va, end = start, start + length
        while va < end:
            text, size = _image.decode(va)
            if text is None:
                raise ValueError("no instruction at %08x in function %s" % (va, entry))
            lines.append(text)
            va += size
        if va != end:
            raise ValueError("range %x+%x of function %s ends inside an instruction" % (start, length, entry))
    return entry, sum(n for _, n in ranges), "".join(l + "\n" for l in lines)


def generate(table, exe, out, jobs=None):
    """Write Ghidra-format listings for exe into out. Returns the function count."""
    sha, rows = read_table(table)
    actual = Image(exe).sha256
    if actual != sha:
        raise ValueError("%s has SHA-256 %s; %s describes %s" % (exe, actual, table, sha))
    functions = os.path.join(out, "functions")
    os.makedirs(functions, exist_ok=True)
    with multiprocessing.Pool(jobs, initializer=_init, initargs=(exe,)) as pool, \
            open(os.path.join(out, "functions.tsv"), "w") as index:
        index.write("address\tname\tbytes\tstatus\tmessage\n")
        for entry, nbytes, text in pool.imap(_listing, rows, chunksize=500):
            with open(os.path.join(functions, entry + ".asm"), "w") as fh:
                fh.write(text)
            index.write("%s\tFUN_%s\t%d\tlisting\t\n" % (entry, entry, nbytes))
    return len(rows)


def _ranges(path):
    """Contiguous instruction runs of one Ghidra listing, and mismatched lines."""
    ranges, bad, end = [], [], None
    with open(path) as fh:
        for line in fh:
            line = line.rstrip("\n")
            if not line.strip():
                continue
            va = int(line[:8], 16)
            text, size = _image.decode(va)
            if text != line:
                bad.append((line, text))
            if end == va:
                ranges[-1][1] += size
            else:
                ranges.append([va, size])
            end = va + size
    return ranges, bad


def _read_ghidra(listings, exe, jobs=None):
    with open(os.path.join(listings, "functions.tsv")) as fh:
        rows = [l.rstrip("\n").split("\t") for l in fh][1:]
    paths = [os.path.join(listings, "functions", r[0] + ".asm") for r in rows]
    with multiprocessing.Pool(jobs, initializer=_init, initargs=(exe,)) as pool:
        return rows, pool.map(_ranges, paths, chunksize=500)


def export(listings, exe, out, note=None):
    """Record Ghidra's function bodies as a table, refusing any listing capstone cannot reproduce."""
    rows, results = _read_ghidra(listings, exe)
    bad = [b for _, bs in results for b in bs]
    sizes = [r for r, (ranges, _) in zip(rows, results) if sum(n for _, n in ranges) != int(r[2])]
    if bad or sizes:
        raise ValueError("%d lines and %d function sizes differ from the Ghidra listings; run 'check'"
                         % (len(bad), len(sizes)))
    with open(out, "w") as fh:
        fh.write("# Function table for tools/recomp/listings.py: entry, then start+length ranges (hex).\n")
        fh.write("# sha256 %s\n" % Image(exe).sha256)
        if note:
            fh.write("# %s\n" % note)
        for r, (ranges, _) in zip(rows, results):
            fh.write("%s\t%s\n" % (r[0], ",".join("%x+%x" % (a, n) for a, n in ranges)))
    return len(rows)


def check(listings, exe, show=20):
    """Print listing lines that capstone spells differently. Returns the count."""
    _, results = _read_ghidra(listings, exe)
    bad = [b for _, bs in results for b in bs]
    for ghidra, ours in bad[:show]:
        print("ghidra   %s\ncapstone %s" % (ghidra, ours))
    print("%d functions, %d differing lines" % (len(results), len(bad)))
    return len(bad)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    g = sub.add_parser("generate")
    g.add_argument("--table", required=True)
    g.add_argument("--exe", required=True)
    g.add_argument("--out", required=True)
    e = sub.add_parser("export")
    e.add_argument("--listings", required=True)
    e.add_argument("--exe", required=True)
    e.add_argument("--out", required=True)
    e.add_argument("--note")
    c = sub.add_parser("check")
    c.add_argument("--listings", required=True)
    c.add_argument("--exe", required=True)
    args = ap.parse_args(argv)
    try:
        if args.command == "generate":
            print("wrote %d listings" % generate(args.table, args.exe, args.out))
        elif args.command == "export":
            print("recorded %d functions" % export(args.listings, args.exe, args.out, args.note))
        else:
            return 1 if check(args.listings, args.exe) else 0
    except (ValueError, OSError) as error:
        ap.exit(1, "listings: %s\n" % error)
    return 0


if __name__ == "__main__":
    sys.exit(main())
