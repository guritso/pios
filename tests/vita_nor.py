"""Execute the ARM reset vector and both RAM stages with modeled SFC and ADI."""
import os
import struct
import subprocess
import sys
import unittest
from pathlib import Path
from unicorn import UC_HOOK_CODE, Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_READ
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_SP, UC_CPU_ARM_926
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import boot_ab as ab
from vita_nor import compose

BASE=0x10000000
RAM=0x14000000
SFC=0x20a00000
ADI=0x82000000
HANDOFF=0x143b0000
ROOT=Path(os.environ.get('VITA_OUT','build-vita'))
pack=lambda value: struct.pack('<I',value)


class Board:
    # Layout-specific limits for the modeled flash chip.
    first,second,stop=ab.SIZE,2*ab.SIZE,3*ab.SIZE
    write_sr=(0x34,0x38)
    def __init__(self, image, chip=6, panel_id=0):
        self.flash=bytearray(image)
        self.panel_id=panel_id
        self.panel_bytes=[]
        self.lcm_cmds=[]
        self.display_on=[]
        self.windows=[]
        self.row_addr=[]
        self.in_window=False
        self.timer_reads=0
        self.panel_read=0
        self.splash_at_first_sfc=None
        self.writes=[]
        self.volatile=False
        self.transitions=[]
        self.reject=None
        self.fail_program=False
        self.sr1=0
        self.sr2=2
        self.jedec=0xef4016
        self.write_requests=0
        self.wel=False
        self.parameters={0:b'SFDP',8:bytes([0,6,1,16]),12:bytes([32,0,0,255]),
                         32:pack(0x2001),36:pack(0x1ffffff),72:pack(128)}
        cpu=self.cpu=Uc(UC_ARCH_ARM,UC_MODE_ARM)
        cpu.ctl_set_cpu_model(UC_CPU_ARM_926)
        for start,size in [(0,0x400000),(BASE,0x400000),(RAM,0x400000),
                           (0x40000000,0x10000),(0x20000000,0x1000),
                           (0x20500000,0x1000),(0x8b000000,0x3000),
                           (0x8d200000,0x1000),(SFC,4096),(ADI,8192),
                           (0x20501000,0x1000),(0x8c000000,0x1000),(0x20800000,0x1000),
                           (0x81003000,0x1000),(0x60000000,0x1000),(0x60020000,0x1000)]:
            cpu.mem_map(start,size)
        for base in (0,BASE):
            cpu.mem_write(base,bytes(image))
        cpu.mem_write(RAM+1,bytes([chip]))
        cpu.mem_write(0x8b00035c,struct.pack('<III',0x36320000,0x53433635,1))
        cpu.mem_write(ADI+4,pack(1<<21))
        cpu.mem_write(0x8200153c,pack(1)) # dark panel at reset
        cpu.hook_add(UC_HOOK_MEM_READ,self.clock,begin=0x8100300c,end=0x8100300c)
        cpu.hook_add(UC_HOOK_MEM_WRITE,self.lcm,begin=0x60000000,end=0x60000000)
        cpu.hook_add(UC_HOOK_MEM_WRITE,self.lcm,begin=0x60020000,end=0x60020000)
        cpu.hook_add(UC_HOOK_MEM_READ,self.panel,begin=0x60020000,end=0x60020000)
        cpu.hook_add(UC_HOOK_MEM_WRITE,self.adi,begin=ADI,end=ADI+8191)
        cpu.hook_add(UC_HOOK_MEM_WRITE,self.sfc,begin=SFC,end=SFC+255)

    def word(self,addr):
        return int.from_bytes(self.cpu.mem_read(addr,4),'little')

    def clock(self,cpu,access,addr,size,val,ctx):
        cpu.mem_write(addr,pack(self.timer_reads//2))
        self.timer_reads+=1

    def lcm(self,cpu,access,addr,size,val,ctx):
        if addr==0x60000000:
            self.lcm_cmds.append(val)
            if val==0x29:self.display_on.append(len(self.panel_bytes))
            if val==0x2b:self.row_addr=[]
            if val==0x2c:self.windows.append((bytes(self.row_addr),len(self.panel_bytes)))
            if val==0x04:self.panel_read=0
            self.in_window=val==0x2c
        elif self.in_window:
            self.panel_bytes.append(val&255)
        elif self.lcm_cmds[-1:]==[0x2b]:
            self.row_addr.append(val&255)

    def panel(self,cpu,access,addr,size,val,ctx):
        response=self.panel_id.to_bytes(4,"big")
        cpu.mem_write(addr,bytes([response[self.panel_read%4],0]))
        self.panel_read+=1

    def adi(self,cpu,access,addr,size,val,ctx):
        if addr==ADI+8:
            cpu.mem_write(ADI+12,pack(val<<16 | self.word(ADI+4096+val)))
        elif addr>=ADI+4096:
            self.writes.append((addr,val))

    def sfc(self,cpu,access,addr,size,val,ctx):
        if addr==SFC+12:
            cpu.mem_write(SFC+16,pack(0))
        if addr!=SFC+4:
            return
        if self.splash_at_first_sfc is None:
            self.splash_at_first_sfc=(len(self.panel_bytes),self.word(0x8200153c)&1)
        op=self.word(SFC+64)
        offset=self.word(SFC+68)
        reply=0
        if op in (6,2,32): self.write_requests+=1
        if op==5: reply=(self.sr1 | int(self.wel)<<1)<<24
        elif op==4:
            self.wel=self.volatile=False
        elif op==0x50:
            assert not self.wel
            self.volatile=True
        elif op==1:
            assert self.volatile and not self.wel
            assert self.word(SFC+112)==0x10101 and self.word(SFC+72)==2
            assert offset in (*self.write_sr,0x38)
            self.transitions.append(offset)
            self.volatile=False
            if offset!=self.reject:
                self.sr1=offset
        elif op==6:
            assert not self.volatile
            self.wel=True
        elif op==0x9f: reply=self.jedec<<8
        elif op==0x35: reply=self.sr2<<24
        elif op in (3,11,0x5a):
            types=self.word(SFC+112)
            if types==0x9901:
                assert op!=3
                offset >>= 8
            else:
                assert types==(0x9101 if op==3 else 0x19101),hex(types)
            data=self.parameters[offset] if op==0x5a else self.flash[offset:offset+4]
            reply=int.from_bytes(data,'big')
        elif op in (2,32):
            assert self.wel and self.first<=offset<self.stop
            assert self.sr1==0 or self.sr1==self.write_sr[offset>=self.second]
            if self.fail_program:
                return  # completion timeout with WEL still set
            self.wel=False
            if op==32:
                assert offset%4096==0
                data=bytes([255])*4096
            else:
                data=b''
                for k in range(2,12):
                    info=cpu.mem_read(SFC+112+k,1)[0]
                    if not info&1: break
                    data+=bytes(cpu.mem_read(SFC+64+4*k,1+((info>>3)&3)))
                assert 0<len(data)<=32 and offset%256+len(data)<=256
                assert all((x&y)==y for x,y in zip(self.flash[offset:offset+len(data)],data))
            self.flash[offset:offset+len(data)]=data
            cpu.mem_write(BASE+offset,data)
        else: raise AssertionError(hex(op))
        cpu.mem_write(SFC+92,pack(reply))
        cpu.mem_write(SFC+16,pack(self.word(SFC+0x204)&1))

    def boot(self):
        self.cpu.emu_start(0,RAM,timeout=90000000,count=1500000000)
        pc=self.cpu.reg_read(UC_ARM_REG_PC)
        if pc!=RAM: raise AssertionError(f'stopped at {pc:#x}')
        return self.word(HANDOFF),self.word(HANDOFF+4)


class Reset(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.seed=bytes(range(32))
        cls.loader=(ROOT/'test/loader.bin').read_bytes()
        assert ab.keys(cls.seed)[1] in cls.loader
        cls.stock=(Path(os.getenv('VITA_BACKUP','backup'))/'leitura1.bin').read_bytes()
        cls.kernel=(ROOT/'pios.bin').read_bytes()
        cls.packed=(ROOT/'zImage').read_bytes()
        syms=subprocess.check_output(['llvm-nm',ROOT/'packed.elf'],text=True)
        cls.stub={row[2]:int(row[0],16) for line in syms.splitlines()
                  if len(row:=line.split())==3}

    def fixture(self,full=False):
        stable=ab.sign(b'stable',1,self.seed).ljust(ab.END,b'\xff')+ab.ZERO*3
        trial=ab.sign(self.packed if full else b'trial',2,self.seed)
        b=trial.ljust(ab.END,b'\xff')+ab.ZERO+b'\xff'*1024
        return compose(self.stock,self.loader,stable,b)

    def test_cold_execution_environment(self):
        board=Board(self.fixture())
        observed=[]
        def iram_write(cpu,access,address,size,value,user):
            if board.word(0x8b0001a0)&(7<<19)!=7<<19:
                self.fail("upper IRAM written before enable")
        def enter_stage(cpu,address,size,user):
            ctl=cpu.cpr_read(15,0,1,0,0,0,0)
            observed.append(ctl & 0x1005)
        board.cpu.hook_add(UC_HOOK_MEM_WRITE,iram_write,begin=0x40004000,end=0x40008fff)
        board.cpu.hook_add(UC_HOOK_CODE,enter_stage,begin=0x14280000,end=0x14280000)
        self.assertEqual(board.boot(),(0x56414233,2))
        self.assertEqual(observed,[0x1000])  # I-cache on, D-cache and MMU off
        # Unicorn accepts the prefetch operation that stopped the real VITA.
        self.assertNotIn(pack(0xee070f95),board.cpu.mem_read(0x14280000,20))

    def test_early_splash_matches_kernel_and_precedes_nor(self):
        import re
        board=Board(self.fixture(),panel_id=0x7c89f0)
        self.assertEqual(board.boot(),(0x56414233,2))
        self.assertEqual(board.splash_at_first_sfc,(128*160*2,0))
        self.assertEqual(board.word(HANDOFF+0x30),0x5654494d)
        self.assertEqual(board.word(HANDOFF+0x30+10*4),0) # splash rc
        self.assertEqual(board.word(0x8200153c)&0x1f,16)
        # Same alpha asset, same rotation and RGB565 values as kernel.
        alpha=[int(x) for x in re.findall(r"\d+",Path("drivers/video/boot-logo.h").read_text().split("= {",1)[1])]
        self.assertEqual(len(alpha),2160)
        expected=bytearray(128*160*2)
        for y in range(72):
            for x in range(60):
                pair=alpha[y*30+x//2];a=(pair&15) if x&1 else pair>>4
                r=(6 if y<48 else 31)*a;g=(55 if y<48 else 63)*a;b=(25 if y<48 else 31)*a
                pixel=((r+7)//15<<11)|((g+7)//15<<5)|((b+7)//15)
                pos=((x+50)*128+127-(y+28))*2
                expected[pos:pos+2]=pixel.to_bytes(2,"big")
        self.assertEqual(bytes(board.panel_bytes),expected)
        self.assertIn(0x11,board.lcm_cmds)
        self.assertEqual(board.display_on,[len(expected)])
        self.assertEqual(board.windows,[(struct.pack(">HH",y,y),256*y) for y in range(160)]
                         +[(struct.pack(">HH",0,159),len(expected))])

    def test_failed_banks_show_recovery_without_flash_writes(self):
        image=compose(self.stock,self.loader,ab.EMPTY,ab.EMPTY)
        board=Board(image,panel_id=0x7c89f0)
        # Bounded execution includes the final halt loop.
        board.cpu.emu_start(0,RAM,count=16000000)
        self.assertNotEqual(board.cpu.reg_read(UC_ARM_REG_PC),RAM)
        self.assertEqual(board.write_requests,0)
        self.assertEqual(board.flash,image)
        self.assertEqual(board.word(HANDOFF+0x30),0)
        self.assertEqual(len(board.panel_bytes),2*128*160*2)
        error=board.panel_bytes[128*160*2:]
        # Red title, white reason and USB recovery instructions.
        for line in range(1,6):
            pixels=[int.from_bytes(error[i:i+2],'big') for x in range(160)
                    for y in range(line*16,line*16+12)
                    for i in [2*(128*x+127-y)]]
            self.assertGreater(sum(bool(v) for v in pixels),100)
            self.assertEqual(any(v&0x7ff for v in pixels),line!=1)

    def test_unknown_panel_fails_open(self):
        board=Board(self.fixture(),panel_id=0x111111)
        self.assertEqual(board.boot(),(0x56414233,2))
        self.assertEqual(board.splash_at_first_sfc,(0,1))
        self.assertEqual(board.word(HANDOFF+0x30+10*4),0xfffffffb)
        self.assertEqual(board.word(0x8200153c)&1,1)
        self.assertNotIn(0x29,board.lcm_cmds)

    def test_trial_reset(self):
        image=self.fixture()
        board=Board(image)
        self.assertEqual(board.boot(),(0x56414233,2))
        self.assertEqual(board.cpu.mem_read(RAM,5),b'trial')
        self.assertEqual(board.word(ADI+0x1048),14)
        self.assertLess(board.writes.index((ADI+0x1044,30)),board.writes.index((ADI+0x1040,0)))
        self.assertEqual(Board(board.flash,13).boot(),(0x56414230,1))
        self.assertEqual(board.flash[:2*ab.SIZE],image[:2*ab.SIZE])
        self.assertEqual(board.flash[3*ab.SIZE:],image[3*ab.SIZE:])

    def test_physical_status_and_missing_sfdp(self):
        image=self.fixture()
        for sr1,missing in ((0x34,True),(0x38,False),(0x3a,True)):
            with self.subTest(sr1=sr1,missing=missing):
                board=Board(image)
                board.sr1=sr1
                if missing:
                    board.parameters[0]=bytes.fromhex('ffffffff')
                self.assertEqual(board.boot(),(0x56414230,1))
                self.assertEqual(board.write_requests,0)
                self.assertEqual(board.word(SFC+0x204),0)
                self.assertEqual(board.flash,image)

    def test_volatile_trial_and_rollback(self):
        image=self.fixture()
        a,b=image[ab.SIZE:2*ab.SIZE],image[2*ab.SIZE:3*ab.SIZE]
        for target in (0,1):
            data=image if target else image[:ab.SIZE]+b+a+image[3*ab.SIZE:]
            board=Board(data)
            board.sr1=0x38
            board.parameters[0]=b'\xff'*4
            self.assertEqual(board.boot(),(0x56414232|target,2))
            self.assertEqual(board.transitions,[] if target else [0x34,0x38])
            self.assertEqual(board.sr1,0x38)
            retry=Board(board.flash)
            retry.sr1=0x38
            retry.parameters[0]=b'\xff'*4
            self.assertEqual(retry.boot(),(0x56414230|(1-target),1))
            self.assertEqual(retry.transitions,[])

    def test_protection_faults(self):
        image=self.fixture()
        data=image[:ab.SIZE]+image[2*ab.SIZE:3*ab.SIZE]+image[ab.SIZE:2*ab.SIZE]+image[3*ab.SIZE:]
        for reject in (0x34,0x38,None):
            board=Board(data)
            board.sr1=0x38
            board.parameters[0]=b'\xff'*4
            board.reject=reject
            board.fail_program=reject is None
            self.assertEqual(board.boot(),(0x56414231,1))
            self.assertEqual(board.flash[2*ab.SIZE:],data[2*ab.SIZE:])
            self.assertFalse(board.wel or board.volatile)
            self.assertEqual(board.sr1,0x34 if reject==0x38 else 0x38)
            if reject==0x34:
                self.assertEqual(board.write_requests,0)

    def test_legacy_profile(self):
        image=self.fixture()
        for id,sr2,expected in ((0xef4016,2,2),(0xef4015,2,1),(0xef4016,0x42,1)):
            board=Board(image)
            board.parameters[0]=b'\xff'*4
            board.jedec=id
            board.sr2=sr2
            self.assertEqual(board.boot()[1],expected)
            if expected==1:
                self.assertEqual(board.write_requests,0)
            else:
                retry=Board(board.flash)
                retry.parameters[0]=b'\xff'*4
                self.assertEqual(retry.boot()[1],1)

    def test_no_write_unsupported_geometry(self):
        image=self.fixture()
        board=Board(image)
        board.parameters[36]=pack(0x3ffffff)
        self.assertEqual(board.boot(),(0x56414230,1))
        self.assertEqual(board.flash,image)

    def test_sfc_install(self):
        self.install(False)

    def test_live_transactions(self):
        symbols=subprocess.check_output(['llvm-nm',ROOT/'arm/pios.elf'],text=True)
        entry=int(next(l.split()[0] for l in symbols.splitlines() if l.endswith(' flash_masked')),16)
        for target in (0,1):
            board=Board(self.fixture())
            board.sr1=0x38
            board.parameters[0]=b'\xff'*4
            cpu=board.cpu
            cpu.mem_write(RAM,self.kernel)
            buf=RAM+0x220000
            cpu.mem_write(buf,b'x'*512)

            def call(offset,data,length):
                cpu.reg_write(UC_ARM_REG_SP,RAM+0x230000)
                cpu.reg_write(UC_ARM_REG_LR,RAM+0x240000)
                for reg,value in zip((UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3),
                                     (target,offset,data,length)):
                    cpu.reg_write(reg,value)
                cpu.emu_start(entry,RAM+0x240000,count=5000000)
                self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),RAM+0x240000)
                self.assertEqual(board.sr1,0x38)
                self.assertFalse(board.wel)
                return cpu.reg_read(UC_ARM_REG_R0)

            self.assertEqual(call(0,0,0),0)
            self.assertNotEqual(call(1,0,4096),0)
            self.assertNotEqual(call(ab.SIZE,0,4096),0)
            self.assertEqual(call(0,0,4096),0)
            self.assertEqual(call(0,buf,512),0)
            start=(target+1)*ab.SIZE
            self.assertEqual(board.flash[start:start+4096],b'x'*512+b'\xff'*3584)

    def test_kernel_update(self):
        self.install(True)

    def test_kernel_update_protected_a(self):
        self.install(True,0)

    def install(self,kernel,target=1):
        # Only emulate storage for the source callback. The ARM code does
        # signature checks, SFC command packing, erase, program and readback.
        image=bytearray(self.fixture())
        if not target:
            image[2*ab.SIZE:3*ab.SIZE]=image[ab.SIZE:2*ab.SIZE]
        start=(target+1)*ab.SIZE
        end=start+ab.SIZE
        image[start:end]=ab.EMPTY
        board=Board(image)
        if kernel:
            board.sr1=0x38
            board.parameters[0]=b'\xff'*4
        self.assertEqual(board.boot(),(0x56414230|(1-target),1))
        cpu=board.cpu
        symbols=subprocess.check_output(['llvm-nm',ROOT/'test/loader.elf'],text=True)
        entry=int(next(l.split()[0] for l in symbols.splitlines() if l.endswith(' vita_install')),16)
        if kernel:
            symbols=subprocess.check_output(['llvm-nm',ROOT/'arm/pios.elf'],text=True)
            entry=int(next(l.split()[0] for l in symbols.splitlines() if l.endswith(' install_masked')),16)
            cpu.mem_write(RAM,self.kernel)
            cpu.ctl_remove_cache(RAM,RAM+len(self.kernel))
            cpu.reg_write(UC_ARM_REG_SP,RAM+0x230000)
            self.assertEqual(cpu.mem_read(HANDOFF+8,32),ab.keys(self.seed)[1])
        source=ab.sign(bytes(range(251))*5,3,self.seed)
        callback=RAM+0x220000
        cpu.mem_write(callback,pack(0xe12fff1e))  # bx lr

        def read(cpu,pc,size,user):
            offset=cpu.reg_read(UC_ARM_REG_R1)
            buf=cpu.reg_read(UC_ARM_REG_R2)
            count=cpu.reg_read(UC_ARM_REG_R3)
            self.assertLessEqual(offset+count,len(source))
            cpu.mem_write(buf,source[offset:offset+count])
            cpu.reg_write(UC_ARM_REG_R0,0)

        cpu.hook_add(UC_HOOK_CODE,read,begin=callback,end=callback)
        cpu.reg_write(UC_ARM_REG_LR,RAM+0x240000)
        cpu.reg_write(UC_ARM_REG_R0,callback)
        cpu.reg_write(UC_ARM_REG_R1,0)
        cpu.reg_write(UC_ARM_REG_R2,len(source))
        cpu.emu_start(entry,RAM+0x240000,count=120000000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),RAM+0x240000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_R0),target)
        self.assertEqual(board.flash[:start],image[:start])
        self.assertEqual(board.flash[end:],image[end:])
        if kernel:
            self.assertEqual(board.sr1,0x38)
            self.assertEqual(board.transitions,[] if target else [0x34,0x38]*5)
        trial=Board(board.flash)
        trial.sr1=board.sr1
        trial.parameters=board.parameters
        self.assertEqual(trial.boot(),(0x56414232|target,3))

    def test_packed_rejection_and_rollback(self):
        # A damaged transport never enters the decoder.
        image=bytearray(self.fixture(True))
        image[2*ab.SIZE+ab.START+2048]^=1
        self.assertEqual(Board(image).boot(),(0x56414230,1))
        # Model a signing/build error using a valid test signature over
        # an invalid block length. The unconfirmed attempt must roll back.
        broken=bytearray(self.packed)
        off=self.stub['__blocks']-self.stub['packed_entry']
        struct.pack_into('<I',broken,off,0xffffffff)
        image[2*ab.SIZE:3*ab.SIZE]=ab.sign(bytes(broken),2,self.seed).ljust(ab.END,b'\xff')+ab.ZERO+b'\xff'*1024
        board=Board(image)
        self.assertEqual(board.boot(),(0x56414233,2))
        board.cpu.ctl_remove_cache(RAM,RAM+len(broken))
        board.cpu.emu_start(RAM,self.stub['packed_failure'],count=3000000)
        self.assertEqual(board.cpu.reg_read(UC_ARM_REG_PC),self.stub['packed_failure'])
        self.assertEqual(Board(board.flash).boot(),(0x56414230,1))

    def test_kernel_confirmation(self):
        board=Board(self.fixture(True))
        self.assertEqual(board.boot(),(0x56414233,2))
        cpu=board.cpu
        self.assertEqual(cpu.mem_read(RAM,len(self.packed)),self.packed)
        handoff=cpu.mem_read(HANDOFF,128)
        # Stop once in the relocated stub before returning to the same PC.
        cpu.ctl_remove_cache(RAM,RAM+len(self.packed))
        cpu.emu_start(RAM,self.stub['relocated'],count=2000000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),self.stub['relocated'])
        cpu.emu_start(self.stub['relocated'],RAM,count=80000000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),RAM)
        self.assertEqual(cpu.mem_read(HANDOFF,128),handoff)
        self.assertTrue(cpu.mem_read(RAM,len(self.kernel))==self.kernel)

        symbols=subprocess.check_output(['llvm-nm',ROOT/'arm/pios.elf'],text=True)
        def addr(name):
            return int(next(l.split()[0] for l in symbols.splitlines() if l.endswith(' '+name)),16)
        self.assertFalse(any(line.endswith((' usb_init',' usb_read',' usb_write'))
                             for line in symbols.splitlines()))
        # Drop Unicorn's previous translation block at the stop address.
        cpu.ctl_remove_cache(RAM,RAM+len(self.kernel))
        cpu.emu_start(RAM,addr('entry_main'),count=1000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),addr('entry_main'))
        self.assertEqual(cpu.reg_read(UC_ARM_REG_R0),RAM)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_SP),RAM+0x3c0000)
        # Call the linked kernel confirmation function separately. This is
        # not a simulation of PMU, LCD, SDIO, firmware or scheduler health.
        cpu.mem_write(addr('__bss_start'),bytes(addr('__bss_end')-addr('__bss_start')))
        cpu.reg_write(UC_ARM_REG_LR,RAM+0x240000)
        cpu.reg_write(UC_ARM_REG_SP,RAM+0x230000)
        # Capture the trial slot release before confirmation consumes the token.
        def skip_device(cpu, pc, size, data):
            cpu.reg_write(UC_ARM_REG_R0,0)
            cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
        for fn in ('sys_timer_ms','console_boot_row'):
            cpu.hook_add(UC_HOOK_CODE,skip_device,begin=addr(fn),end=addr(fn))
        cpu.emu_start(addr('console_boot_begin')|1,RAM+0x240000,count=100000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),RAM+0x240000)
        cpu.reg_write(UC_ARM_REG_LR,RAM+0x240000)
        cpu.reg_write(UC_ARM_REG_R0,1)
        cpu.emu_start(addr('confirm_masked'),RAM+0x240000,count=5000000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),RAM+0x240000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_R0),0)
        self.assertEqual(board.word(ADI+0x1048),0)
        self.assertEqual(board.flash[3*ab.SIZE-512:3*ab.SIZE],bytes(512))
        cpu.mem_write(HANDOFF,bytes(8))
        cpu.reg_write(UC_ARM_REG_LR,RAM+0x240000)
        cpu.reg_write(UC_ARM_REG_R0,1) # INFO_VERSION
        cpu.reg_write(UC_ARM_REG_R1,RAM+0x220000)
        cpu.reg_write(UC_ARM_REG_R2,128)
        cpu.emu_start(addr('proc_info_text')|1,RAM+0x240000,count=100000)
        self.assertEqual(cpu.reg_read(UC_ARM_REG_PC),RAM+0x240000)
        self.assertTrue(cpu.mem_read(RAM+0x220000,128).startswith(b'PiOS 2.0.0 '))


if __name__=='__main__':
    unittest.main()
