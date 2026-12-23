"""MMX integer instructions, computed by recomp/runtime/x86_mmx.h.

DieselPowerImplementation.dll runs these without a cpuid check. The registers
are kept apart from the x87 stack they alias: code must run emms between the
two, which empties the stack. 3DNow! and the SSE extensions of MMX stay
unsupported; the runtime's cpuid does not report them.
"""
import re

from capstone import CS_OP_IMM, CS_OP_MEM, CS_OP_REG
from lift import Unsupported

BINARY = set("""paddb paddw paddd psubb psubw psubd paddsb paddsw psubsb psubsw paddusb paddusw
psubusb psubusw pmullw pmulhw pmaddwd pcmpeqb pcmpeqw pcmpeqd pcmpgtb pcmpgtw pcmpgtd punpcklbw
punpckhbw punpcklwd punpckhwd punpckldq punpckhdq packsswb packuswb packssdw psllw pslld psllq
psrlw psrld psrlq psraw psrad pand pandn por pxor""".split())


class MmxMixin:
    def _mm_index(self, insn, op):
        if op.type != CS_OP_REG:
            return None
        match = re.fullmatch(r"mm([0-7])", insn.reg_name(op.reg).lower())
        return int(match[1]) if match else None

    def _uses_mmx(self, insn, ops) -> bool:
        return insn.mnemonic == "emms" or any(self._mm_index(insn, op) is not None for op in ops)

    def _mmx(self, insn, ops):
        m = insn.mnemonic
        if m == "emms":
            return ["cpu->st_top = 0;"]
        d = self._mm_index(insn, ops[0])
        s = self._mm_index(insn, ops[1]) if len(ops) > 1 else None
        if m == "movq":
            if d is None:
                return [f"recomp_write64({self.mem_address(insn, ops[0])}, cpu->mm[{s}]);"]
            if s is None and ops[1].type != CS_OP_MEM:
                raise Unsupported("movq between register files")
            return [f"cpu->mm[{d}] = {self._mm_source(insn, ops[1], 64)};"]
        if m == "movd":
            if d is None:
                return self.assign(self.operand(insn, ops[0]), f"(uint32_t)cpu->mm[{s}]")
            return [f"cpu->mm[{d}] = {self.operand(insn, ops[1]).read};"]
        if m in BINARY and d is not None and len(ops) == 2:
            # punpckl* reads only 32 bits from memory.
            bits = 32 if m.startswith("punpckl") else 64
            return [f"cpu->mm[{d}] = mmx_{m}(cpu->mm[{d}], {self._mm_source(insn, ops[1], bits)});"]
        raise Unsupported(f"mmx {m}")

    def _mm_source(self, insn, op, bits):
        index = self._mm_index(insn, op)
        if index is not None:
            return f"cpu->mm[{index}]"
        if op.type == CS_OP_IMM:
            return f"{op.imm & 0xff}u"
        if op.type == CS_OP_MEM:
            return f"recomp_read{bits}({self.mem_address(insn, op)})"
        raise Unsupported("mmx source operand")
