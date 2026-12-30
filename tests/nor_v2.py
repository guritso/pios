"""Offline v2 boot from reset through signed extraction and board access."""
from pathlib import Path
import os, random, shutil, tempfile, sys
import struct
import subprocess
import unittest
import runpy
model=runpy.run_path("tests/vita_nor.py")
Board,RAM,BASE,HANDOFF,pack,ab=(model[k] for k in ("Board","RAM","BASE","HANDOFF","pack","ab"))
from unicorn.arm_const import (UC_ARM_REG_PC, UC_ARM_REG_SP, UC_ARM_REG_LR,
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)
import nor_v2 as layout

ROOT=Path('build-reclaim')
def symbols(name):
    rows=subprocess.check_output(['llvm-nm',ROOT/name],text=True)
    return {r[2]:int(r[0],16) for line in rows.splitlines() if len(r:=line.split())==3}

class Model(Board):
    first=layout.BASE
    second=layout.BASE+layout.BANK
    stop=layout.STAGE
    write_sr=(0x64,0x34)

    def __init__(self,image,baseline=0x38):
        super().__init__(image)
        self.sr1=baseline
        self.parameters[0]=b'\xff'*4

class Layout(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.seed=bytes(range(32))
        cls.public=ab.keys(cls.seed)[1]
        cls.stock=(Path(os.getenv('VITA_BACKUP','backup'))/'leitura1.bin').read_bytes()
        current=bytearray(cls.stock)
        struct.pack_into('<I',current,36,layout.STAGE)
        if directory:=os.getenv("PIOS_V2_READS"):
            current=(Path(directory)/"nor-read1.bin").read_bytes()
            if current!=(Path(directory)/"nor-read2.bin").read_bytes():
                raise ValueError("NOR reads disagree")
        cls.current=bytes(current)
        cls.loader=(ROOT/'test/loader.bin').read_bytes()
        cls.kernel=(ROOT/'pios.bin').read_bytes()
        cls.packed=(ROOT/'zImage').read_bytes()
        cls.stable=layout.sign(cls.packed,1,cls.seed)
        cls.trial=layout.sign(cls.packed,2,cls.seed)
        cls.sym=symbols('arm/pios.elf')
        cls.stub=symbols('packed.elf')

    def fixture(self,trial=None):
        return layout.compose(self.stock,self.current,self.current,self.loader,
                              self.public,self.stable,trial)

    def enter(self,board):
        self.board=board
        cpu=board.cpu
        handoff=cpu.mem_read(HANDOFF,128)
        cpu.ctl_remove_cache(RAM,RAM+layout.BANK)
        pc=self.stub['relocated']
        cpu.emu_start(RAM,pc,count=3000000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),pc)
        cpu.emu_start(pc,RAM,count=100000000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),RAM)
        self.assertTrue(cpu.mem_read(RAM,len(self.kernel))==self.kernel)
        self.assertEqual(cpu.mem_read(HANDOFF,128),handoff)
        cpu.ctl_remove_cache(RAM,RAM+len(self.kernel))
        cpu.mem_write(self.sym['__bss_start'],bytes(self.sym['__bss_end']-self.sym['__bss_start']))

    def call(self,name,*args,arm=False):
        cpu=self.board.cpu
        done=RAM+0x310000
        cpu.reg_write(UC_ARM_REG_LR,done)
        cpu.reg_write(UC_ARM_REG_SP,RAM+0x350000)
        for reg,val in zip((UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3),args):
            cpu.reg_write(reg,val)
        cpu.emu_start(self.sym[name]|int(not arm),done,count=30000000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),done,name)
        return cpu.reg_read(UC_ARM_REG_R0)

    def test_early_power_and_splash(self):
        stage=symbols("test/loader.elf")["stage"]
        image=self.fixture()
        for flags in (1, 3, 0, 0x10, 0x20, 0x40, 0x80, 0x8001):
            with self.subTest(flags=flags):
                board=Model(image)
                board.cpu.mem_write(0x82001574,pack(flags))
                if flags==1:
                    board.panel_id=0x7c89f0
                    self.assertEqual(board.boot(),(0x56414230,1))
                else:
                    # Source selection is complete before the stage runs.
                    board.cpu.emu_start(0,stage,count=2000000)
                    self.assertEqual(board.cpu.reg_read(UC_ARM_REG_PC),stage)
                writes=[v for reg,v in board.writes if reg==0x82001574]
                self.assertEqual(writes,[0x8000] if flags==1 else [])
                if flags==1:
                    self.assertEqual(board.writes[0],(0x82001574,0x8000))
                    self.assertEqual(board.display_on,[40960])
                    self.assertEqual(board.splash_at_first_sfc,(40960,0))

    def test_profile(self):
        image=self.fixture()
        self.assertEqual(len(image),layout.TOTAL)
        self.assertTrue(image[layout.NV:]==self.current[layout.NV:])
        board=Model(image)
        self.assertEqual(board.boot(),(0x56414230,1))
        self.enter(board)
        cpu=board.cpu
        self.assertEqual(self.call('vita_profile_matches',BASE),1)
        self.call('scan_firmware',BASE)
        sys=self.sym['sys_data']
        self.assertEqual(cpu.mem_read(board.word(sys),80),self.stock[0x905fc:0x9064c])
        self.assertEqual(cpu.mem_read(sys+274,2),bytes([5,8]))
        self.assertTrue(cpu.mem_read(board.word(self.sym['pinmap_addr']),856)==self.stock[0x8c9bc:0x8cd14])
        self.assertEqual(self.call('nv_map'),0)
        cpu.mem_write(sys+4,pack(0x65620001))
        self.assertEqual(self.call('nv_map'),BASE)
        self.assertEqual(self.call('nv_open'),154)
        self.assertEqual(self.call('supported_board'),1)
        self.assertEqual(self.call('battery_calibration',BASE,RAM+0x320000),1)
        for off in (36,layout.STAGE+4,layout.NV+64):
            saved=cpu.mem_read(BASE+off,1)[0]
            cpu.mem_write(BASE+off,bytes([saved^1]))
            self.assertEqual(self.call('vita_profile_matches',BASE),0)
            cpu.mem_write(BASE+off,bytes([saved]))

    def test_large_image(self):
        from pack_nor import build
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)
            (root/'arm').mkdir()
            for name in ('arm/pios.elf','board.bin'):
                shutil.copyfile(ROOT/name,root/name)
            self.kernel+=random.Random(777).randbytes(layout.BANK-len(self.kernel))
            (root/'pios.bin').write_bytes(self.kernel)
            build(root,True)
            self.packed=(root/'zImage').read_bytes()
            self.stub=symbols(root/'packed.elf')
            self.assertGreater(len(self.packed),ab.SIZE)
            b=Model(self.fixture(layout.sign(self.packed,2,self.seed)))
            self.assertEqual(b.boot(),(0x56414233,2))
            self.enter(b)

    def test_offline_tools(self):
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)
            tool=[sys.executable, "-B", "tools/nor_v2.py"]
            (root/"seed").write_bytes(self.seed)
            (root/"original").write_bytes(self.stock)
            for name in ("first", "second"):
                (root/name).write_bytes(self.current)
            subprocess.run(tool+["sign",root/"seed","1.0.0",ROOT/"zImage",root/"stable"],check=True)
            command=tool+["compose",root/"original",root/"first",root/"second",
                          ROOT/"test/loader.bin",ROOT/"test/pub",root/"stable",root/"nor"]
            subprocess.run(command,check=True)
            stable=layout.sign(self.packed,0xc0010000,self.seed)
            self.assertEqual((root/"stable").read_bytes(),stable)
            expected=layout.compose(self.stock,self.current,self.current,self.loader,self.public,stable)
            self.assertTrue((root/"nor").read_bytes()==expected)
            self.assertNotEqual(subprocess.run(command,capture_output=True).returncode,0)

    def test_formats(self):
        full=self.packed.ljust(layout.CAP,b'\xff')
        self.assertEqual(len(layout.slot(layout.sign(full,1,self.seed),self.public,True)),layout.BANK)
        with self.assertRaises(ValueError): layout.sign(full+b'x',1,self.seed)
        with self.assertRaises(ValueError): ab.sign(self.packed,1,self.seed)
        self.assertFalse(ab.library().ab_verify(self.stable,len(self.stable),self.public))
        with self.assertRaises(ValueError): layout.slot(ab.sign(b'legacy',1,self.seed),self.public,True)
        changed=bytearray(self.current)
        changed[-1]^=1
        with self.assertRaises(ValueError):
            layout.compose(self.stock,self.current,changed,self.loader,self.public,self.stable)
        self.assertTrue(layout.compose(self.stock,changed,changed,self.loader,self.public,self.stable)[layout.NV:]==changed[layout.NV:])

    def test_trial_each_bank(self):
        for baseline in (0,0x38):
            with self.subTest(baseline=baseline):
                self.check_banks(baseline)

    def check_banks(self,baseline):
        for target in (1,0):
            img=self.fixture(self.trial)
            lo,mid,end=Model.first,Model.second,Model.stop
            if not target: img=img[:lo]+img[mid:end]+img[lo:mid]+img[end:]
            b=Model(img,baseline)
            self.assertEqual(b.boot(),(0x56414232|target,2))
            self.assertEqual(b.sr1,baseline)
            self.assertEqual(b.transitions,[b.write_sr[target],baseline] if baseline else [])
            self.assertEqual(Model(b.flash,baseline).boot(),(0x56414230|(1-target),1))
            self.enter(b)
            self.assertEqual(self.call('confirm_masked',target,arm=True),0)
            self.assertEqual(b.sr1,baseline)
            self.assertEqual(Model(b.flash,baseline).boot(),(0x56414230|target,2))
            self.assertEqual(self.call('flash_masked',target,0,0,0,arm=True),0)
            self.assertNotEqual(self.call('flash_masked',target,layout.BANK,0,4096,arm=True),0)
            off=ab.SIZE
            self.assertEqual(self.call('flash_masked',target,off,0,4096,arm=True),0)
            b.cpu.mem_write(RAM+0x320000,b'Z'*512)
            self.assertEqual(self.call('flash_masked',target,off,RAM+0x320000,512,arm=True),0)
            pos=lo+target*layout.BANK+off
            self.assertEqual(b.flash[pos:pos+512],b'Z'*512)
            self.assertEqual(b.sr1,baseline)
            self.assertTrue(b.flash[:lo]==img[:lo] and b.flash[end:]==img[end:])
            if not baseline: self.assertEqual(b.transitions,[])
            other=lo+(1-target)*layout.BANK
            self.assertTrue(b.flash[other:other+layout.BANK]==img[other:other+layout.BANK])

if __name__=='__main__': unittest.main(verbosity=2)
