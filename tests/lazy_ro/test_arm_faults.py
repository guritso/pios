"""Fail-closed CP15 reconstruction tests independent of firmware."""
import sys
from pathlib import Path
from unittest import TestCase, main

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from arm_faults import REG, translation_address


class CPU:
    def __init__(self):
        self.words = {}
        self.regs = {}
        self.cp = {1: 1, 2: 0x14000000, 3: 1, 13: 0}
        self.pc = 0x400000
        self.words[0x14000010] = 0x14004001
        self.pte(self.pc, 0x14008000 | 0xaa2)
        self.op(0x6801)  # Thumb LDR r1,[r0,#0]
        self.regs[REG[0]] = 0x401000

    def pte(self, va, value):
        self.words[0x14004000 + ((va >> 12) & 255) * 4] = value

    def op(self, value):
        self.words[0x14008000] = value

    def cpr_read(self, cp, op1, rn, crm, op2, el, secure):
        return self.cp[rn]

    def reg_read(self, reg):
        return self.regs.get(reg, 0)

    def mem_read(self, addr, size):
        return self.words.get(addr, 0).to_bytes(size, "little")


class FaultTests(TestCase):
    def setUp(self):
        self.cpu = CPU()

    def fault(self, kind=4, cpsr=0x30):
        return translation_address(self.cpu, kind, self.cpu.pc, cpsr)

    def test_missing(self):
        self.assertEqual(self.fault(), 0x401000)
        self.cpu.pte(self.cpu.pc, 0)
        self.assertEqual(self.fault(3), self.cpu.pc)

    def test_mapped_and_permission(self):
        self.cpu.pte(0x401000, 0x14009000 | 0xaa2)
        self.assertIsNone(self.fault())
        self.cpu.op(0x6001)  # STR to read-only page
        self.assertIsNone(self.fault())
        self.cpu.op(0xc006)  # STMIA r0!,{r1,r2}: earlier RO, next missing
        self.cpu.regs[REG[0]] = 0x401ffc
        self.assertIsNone(self.fault())
        self.cpu.pte(0x401000, 0x14009000 | 0xff2)
        self.assertEqual(self.fault(), 0x402000)

    def test_unaligned_and_bad_domain(self):
        self.cpu.regs[REG[0]] = 0x401001
        self.assertIsNone(self.fault())
        self.cpu.regs[REG[0]] = 0x401000
        for domain in (0, 2, 3):
            self.cpu.cp[3] = domain
            self.assertIsNone(self.fault())
        self.cpu.cp[3] = 1
        self.cpu.words[0x14000010] = 0
        self.assertIsNone(self.fault())

    def test_unsupported_and_privileged(self):
        self.cpu.op(0xdf00)
        self.assertIsNone(self.fault())
        self.cpu.op(0x6801)
        self.assertIsNone(self.fault(cpsr=0x33))
        self.cpu.op(0x05901000)  # LDREQ r1,[r0]; Z clear
        self.assertIsNone(self.fault(cpsr=0x10))
        self.assertEqual(self.fault(cpsr=0x40000010), 0x401000)


if __name__ == "__main__":
    main()
