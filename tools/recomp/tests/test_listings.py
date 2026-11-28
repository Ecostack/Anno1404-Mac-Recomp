"""Ghidra listing spelling from capstone, on hand-assembled bytes (no game files)."""
import os
import sys

import capstone
import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import listings  # noqa: E402

BASE = 0x00400000


def image(code):
    """An Image over raw code at BASE, without a PE file."""
    img = object.__new__(listings.Image)
    img.base, img.data = BASE, bytes(code) + bytes(16)
    img.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    img.md.detail = True
    return img


# Each line is what Ghidra 12.1's ExportProgram.java wrote for these bytes.
CASES = [
    ("7505", "JNZ 0x00400007"),
    ("e800000000", "CALL 0x00400005"),
    ("64a100000000", "MOV EAX,FS:[0x0]"),
    ("648925" "00000000", "MOV dword ptr FS:[0x0],ESP"),
    ("8405" "707b1801", "TEST byte ptr [0x01187b70],AL"),
    ("8d7efc", "LEA EDI,[ESI + -0x4]"),
    ("8b8574ffffff", "MOV EAX,dword ptr [EBP + 0xffffff74]"),
    ("8d0cc500000000", "LEA ECX,[EAX*0x8 + 0x0]"),
    ("8d0d" "d0bd1501", "LEA ECX,[0x115bdd0]"),
    ("6aff", "PUSH -0x1"),
    ("69d218fcffff", "IMUL EDX,EDX,-0x3e8"),
    ("f3a5", "MOVSD.REP ES:EDI,ESI"),
    ("f3a6", "CMPSB.REPE ES:EDI,ESI"),
    ("f3c3", "RET"),
    ("f30f11442410", "MOVSS dword ptr [ESP + 0x10],XMM0"),
    ("d95c2414", "FSTP float ptr [ESP + 0x14]"),
    ("dd05" "c8a6ff00", "FLD double ptr [0x00ffa6c8]"),
    ("d9c9", "FXCH"),
    ("d9ca", "FXCH ST2"),
    ("dec9", "FMULP"),
    ("deca", "FMULP ST2"),
    ("dec2", "FADDP ST2,ST0"),
    ("d8c9", "FMUL ST1"),
    ("d8e9", "FSUBR ST0,ST1"),
    ("dce9", "FSUB ST1,ST0"),
    ("d8d1", "FCOM"),
    ("dff1", "FCOMIP ST0,ST1"),
    ("ded9", "FCOMPP"),
    ("9bdd7dfc", "FSTSW word ptr [EBP + -0x4]"),
    ("9bd93c24", "FSTCW word ptr [ESP]"),
    ("d93424", "FNSTENV [ESP]"),
    ("0fab0424", "BTS [ESP],EAX"),
    ("91", "XCHG EAX,ECX"),
    ("d7", "XLAT EBX"),
    ("0f184678", "NOP dword ptr [ESI + 0x78]"),
]


@pytest.mark.parametrize("hexcode,expected", CASES)
def test_spelling(hexcode, expected):
    code = bytes.fromhex(hexcode)
    text, size = image(code).decode(BASE)
    assert text == "%08x  %s" % (BASE, expected)
    assert size == len(code)


def test_listing_follows_ranges_and_refuses_split_instructions():
    listings._image = image(bytes.fromhex("55" "8bec" "5d" "c3"))
    entry, nbytes, text = listings._listing(("00400000", [(BASE, 3), (BASE + 4, 1)]))
    assert nbytes == 4
    assert text == "00400000  PUSH EBP\n00400001  MOV EBP,ESP\n00400004  RET\n"
    with pytest.raises(ValueError, match="inside an instruction"):
        listings._listing(("00400000", [(BASE, 2)]))


def test_table_needs_its_hash(tmp_path):
    table = tmp_path / "x.tsv"
    table.write_text("# entry ranges\n00400000\t400000+4\n")
    with pytest.raises(ValueError, match="sha256"):
        listings.read_table(str(table))
    table.write_text("# sha256 %s\n00400000\t400000+3,400004+1\n" % ("0" * 64))
    sha, rows = listings.read_table(str(table))
    assert sha == "0" * 64 and rows == [("00400000", [(BASE, 3), (BASE + 4, 1)])]
