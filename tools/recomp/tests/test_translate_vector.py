"""AVX is a trap in place, as the rest of the unmodelled vector set is.

Delphi's Move has an AVX path beside its SSE one, chosen by a CPUID test this
kit's recomp_cpuid never passes, so it is never run. The translator could not
parse a YMM operand, though, and refused the whole function over it; Move is
called from everywhere, so Siege of Avalon's build reported 404 undeliverable
calls, all but one of them to that single function.
"""
from test_translate_insns import Case, T, translate_case

BASE = 0x0D02F400


def test_an_avx_instruction_becomes_a_trap_rather_than_losing_its_function():
    case = Case("avx_in_move", BASE,
                [(0, "VMOVUPS YMM1,ymmword ptr [EAX]"), (4, "RET")],
                "c5 fc 10 08 c3")
    text = translate_case(case)  # no TranslateError
    assert "recomp_unmodelled(c, %s)" % T.hexlit(BASE) in text


def test_the_vector_rule_names_ymm_registers_and_ymmword_operands():
    assert T.is_vector_insn("VMOVUPS", ["YMM1", "ymmword ptr [EAX]"])
    assert T.is_vector_insn("VPXOR", ["YMM0", "YMM0", "YMM0"])
    assert not T.is_vector_insn("MOV", ["EAX", "dword ptr [EBX]"])


def test_recovery_spells_a_sixteen_byte_operand_as_xmmword():
    """A block recovered from the PE, outside the listing, is decoded by
    capstone and spelled in the listing grammar. Granny's SSE routine (its
    CPU dispatch stores the address, nothing calls it directly) starts with
    MOVUPS from memory; with no spelling for 16 bytes the whole function was
    abandoned, and the jump through the dispatch slot found no block."""
    from capstone import Cs, CS_ARCH_X86, CS_MODE_32
    image = object.__new__(T.Image)
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = True
    code = bytes.fromhex("0f 10 00 0f 28 f0 0f 18 01".replace(" ", ""))
    insns = [T.Image.to_insn(image, ci) for ci in md.disasm(code, 0x50019eff)]
    assert [(i.mnem, i.ops) for i in insns] == [
        ("MOVUPS", ["XMM0", "xmmword ptr [EAX]"]),
        ("MOVAPS", ["XMM6", "XMM0"]),
        ("PREFETCHNTA", ["byte ptr [ECX]"]),
    ]
