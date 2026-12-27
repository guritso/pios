"""Run the linked diagnostic against a disposable stock image, without USB."""
import hashlib
from pathlib import Path
import runpy
import subprocess
import unittest
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC

model=runpy.run_path("tests/vita_nor.py")
Board,RAM,SFC,BASE,pack=(model[k] for k in ("Board","RAM","SFC","BASE","pack"))
root=Path('build-sector-trial')
symbols=subprocess.check_output(['llvm-nm',root/'arm/pios.elf'],text=True)
entry=int(next(s.split()[0] for s in symbols.splitlines() if s.endswith(' sector_masked')),16)
image=(root/'pios.bin').read_bytes()
assert b'PROBE scratch rc=' in image
assert 'nor_erase' not in symbols and 'nor_program' not in symbols
stock=Path('backup/leitura1.bin').read_bytes()
pattern=bytes.fromhex('564954415aa500ff1020408001020408f00f33cc55aa817e1234567887654321')
target=0x393000


class Scratch(Board):
    def __init__(self,data=stock):
        super().__init__(data)
        self.sr1=0x38
        self.ops=[]
        self.fail=None

    def sfc(self,cpu,access,addr,size,val,ctx):
        if addr!=SFC+4:
            return super().sfc(cpu,access,addr,size,val,ctx)
        op=self.word(SFC+64)
        assert op in (3,4,5,6,0x35,0x9f,2,0x20)
        if op not in (2,0x20):
            return super().sfc(cpu,access,addr,size,val,ctx)
        assert self.wel and self.word(SFC+68)==target and self.sr1==0x38
        self.ops.append(op)
        self.wel=False
        if op==2:
            assert self.word(SFC+112)==0x19199101
            assert self.word(SFC+116)==0x19191919 and self.word(SFC+120)==0x1919
            data=bytes(cpu.mem_read(SFC+72,32))
            assert data==pattern
        else:
            assert self.ops==[2,32] and self.word(SFC+112)==0x9101
            data=b'\xff'*4096
        if op!=self.fail:
            self.flash[target:target+len(data)]=data
            cpu.mem_write(BASE+target,data)
        cpu.mem_write(SFC+16,pack(1))

    def run_trial(self):
        cpu=self.cpu
        cpu.mem_write(RAM,image)
        mapping=bytes(range(60))
        cpu.mem_write(SFC+64,mapping)
        cpu.mem_write(SFC,pack(1))
        cpu.reg_write(UC_ARM_REG_R0,RAM+0x200000)
        cpu.reg_write(UC_ARM_REG_SP,RAM+0x300000)
        cpu.reg_write(UC_ARM_REG_LR,RAM+0x280000)
        cpu.emu_start(entry,RAM+0x280000,timeout=120000000)
        assert cpu.reg_read(UC_ARM_REG_PC)==RAM+0x280000
        assert cpu.mem_read(SFC+64,60)==mapping and self.word(SFC)==1
        assert not self.wel and not self.volatile
        return cpu.reg_read(UC_ARM_REG_R0)


class TestSector(unittest.TestCase):
    def test_roundtrip(self):
        b=Scratch()
        self.assertEqual(b.run_trial(),0)
        self.assertEqual(b.ops,[2,32])
        self.assertEqual(b.flash,stock)
        self.assertEqual(b.cpu.mem_read(RAM+0x200000,64),
                         hashlib.blake2b(stock,digest_size=32).digest()*2)

    def test_refuse(self):
        for addr in (target,target+4095,0x390000,0x39ffff,36):
            data=bytearray(stock)
            data[addr]^=1
            b=Scratch(data)
            self.assertNotEqual(b.run_trial(),0)
            self.assertEqual(b.write_requests,0)
        b=Scratch()
        b.sr1=0
        self.assertNotEqual(b.run_trial(),0)
        self.assertEqual(b.write_requests,0)

    def test_failed_transfer(self):
        for op,code,ops in [(2,-5,[2]),(32,-7,[2,32])]:
            b=Scratch()
            b.fail=op
            self.assertEqual(b.run_trial(),code & 0xffffffff)
            self.assertEqual(b.ops,ops)


if __name__=='__main__':
    unittest.main()
