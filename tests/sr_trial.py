"""Run the USB image's ARM trial and reject any non-status mutation."""
from pathlib import Path
import subprocess
import os
import unittest
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP,
                               UC_ARM_REG_PC, UC_ARM_REG_LR)
import runpy
model = runpy.run_path("tests/vita_nor.py")
Board, RAM, SFC, pack = (model[k] for k in ("Board","RAM","SFC","pack"))

sector = os.getenv("PIOS_SR_SECTOR_TEST") == "1"
target = 0x64 if sector else 0x34
root = Path('build-sr-v2' if sector else 'build-sr-trial')
image = (root/'pios.bin').read_bytes()
symbols = subprocess.check_output(['llvm-nm',root/'arm/pios.elf'], text=True)
assert 'nor_program' not in symbols and 'nor_erase' not in symbols
assert b'PROBE SR before=' in image


def addr(name):
    return int(next(row.split()[0] for row in symbols.splitlines()
                    if row.endswith(' '+name)),16) | 1


class TrialBoard(Board):
    def __init__(self):
        super().__init__((Path(os.getenv('VITA_BACKUP','backup'))/'leitura1.bin').read_bytes())
        if sector:
            self.cpu.mem_write(model['BASE']+36,pack(0x381000))
            self.parameters[0]=pack(0xffffffff)
        self.sr1 = 0x38
        self.volatile = False
        self.values = []
        self.ignore = None

    def sfc(self,cpu,access,address,size,value,ctx):
        if address != SFC+4:
            return super().sfc(cpu,access,address,size,value,ctx)
        op = self.word(SFC+64)
        if op in (5,0x35,0x9f,0x5a):
            return super().sfc(cpu,access,address,size,value,ctx)
        assert op in (0x50,1,4)
        assert self.word(SFC+116) == self.word(SFC+120) == 0
        if op == 1:
            assert self.volatile and self.word(SFC+112) == 0x10101
            assert self.word(SFC+72) == 2
            target = self.word(SFC+68)
            self.values.append(target)
            if target != self.ignore:
                self.sr1 = target
        else:
            assert self.word(SFC+112) == 1
        self.volatile = op == 0x50
        cpu.mem_write(SFC+16,pack(1))

    def trial(self):
        cpu = self.cpu
        cpu.mem_write(RAM,image)
        cpu.reg_write(UC_ARM_REG_R0,addr('query'))
        cpu.reg_write(UC_ARM_REG_R1,RAM+0x200000)
        cpu.reg_write(UC_ARM_REG_SP,RAM+0x300000)
        cpu.reg_write(UC_ARM_REG_LR,RAM+0x280000)
        cpu.emu_start(addr('sr_trial'),RAM+0x280000,count=2000000)
        assert cpu.reg_read(UC_ARM_REG_PC)==RAM+0x280000
        assert not self.wel and not self.volatile and self.write_requests==0
        return cpu.reg_read(UC_ARM_REG_R0)


class TestTrial(unittest.TestCase):
    def test_transition(self):
        for ignore,rc,values in [(None,0,[target,56]),(target,-3,[target]),(56,-2,[target,56])]:
            board = TrialBoard()
            board.ignore = ignore
            self.assertEqual(board.trial(),rc & 0xffffffff)
            self.assertEqual(board.values,values)
            self.assertEqual(board.sr1,target if ignore==56 else 56)

    @unittest.skipUnless(sector, "installed layout only")
    def test_wrong_layout_or_sfdp(self):
        for vector,params in [(0x869cc,pack(0xffffffff)),(0x381000,b"SFDP")]:
            board=TrialBoard()
            board.cpu.mem_write(model["BASE"]+36,pack(vector))
            board.parameters[0]=params
            self.assertEqual(board.trial(),0xffffffff)
            self.assertEqual(board.values,[])

    def test_reject(self):
        for field,value in [('sr1',0),('sr1',58),('sr2',0),('jedec',0xef4015)]:
            board = TrialBoard()
            setattr(board,field,value)
            self.assertEqual(board.trial(),0xffffffff)
            self.assertEqual(board.values,[])


if __name__=='__main__':
    unittest.main()
