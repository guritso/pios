from pathlib import Path
import importlib.util, struct, subprocess, sys, zlib
from unicorn import *
from unicorn.arm_const import *
root=Path(__file__).resolve().parents[1]
base=Path(sys.argv[1] if len(sys.argv)>1 else 'build-recovery').resolve()
sys.path.insert(0,str(root/'tools'))
spec=importlib.util.spec_from_file_location('arm_board_tests',root/'tests/vita_nor.py')
t=importlib.util.module_from_spec(spec);spec.loader.exec_module(t)
code=(base/'recovery.bin').read_bytes()
sym={z[2]:int(z[0],16) for line in subprocess.check_output(['llvm-nm',base/'recovery.elf'],text=True).splitlines() if len(z:=line.split())==3}
assert not set(sym)&{'nor_program','nor_erase','ab_install','ab_confirm','sd_update_boot'}
flash=bytes(range(256))*(0x400000//256)
RETURN=0x143ff000
def setup():
    board=t.Board(flash,panel_id=0x7c89f0)
    board.cpu.mem_write(t.RAM,code)
    board.cpu.reg_write(UC_ARM_REG_SP,0x143c0000)
    return board
def call(cpu,name,*args):
    for reg,val in zip((UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3),args):cpu.reg_write(reg,val)
    cpu.reg_write(UC_ARM_REG_LR,RETURN)
    cpu.emu_start(sym[name],RETURN,timeout=20000000,count=50000000)
    assert cpu.reg_read(UC_ARM_REG_PC)==RETURN,(name,hex(cpu.reg_read(UC_ARM_REG_PC)))
    return cpu.reg_read(UC_ARM_REG_R0)
def png(path,pixels,scale=3):
    rgb=[]
    for y in range(128):
        row=bytearray()
        for x in range(160):
            p=struct.unpack_from('<H',pixels,(y*160+x)*2)[0]
            color=bytes([((p>>11)*255+15)//31,(((p>>5)&63)*255+31)//63,((p&31)*255+15)//31])
            row+=color*scale
        for _ in range(scale):rgb.append(b'\0'+row)
    def chunk(k,d):return struct.pack('>I',len(d))+k+d+struct.pack('>I',zlib.crc32(k+d))
    path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>2I5B',160*scale,128*scale,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(b''.join(rgb)))+chunk(b'IEND',b''))
board=setup();cpu=board.cpu
assert call(cpu,'recovery_lcd_init')==0
detail=0x14200000
labels=[(0,0,b'NOR  |  4 MiB','waiting'),(1,0x180000,b'Pass 1 of 2','read-progress'),
        (2,0x300000,b'Pass 2 of 2','verify-progress'),(3,0x400000,b'2 READS RECEIVED','host-verification'),
        (4,0x400000,b'HOST SHA256 MATCH','verified'),(5,0x100000,b'HOST ACK / CRC FAILED','failed')]
for state,count,txt,name in labels:
    cpu.mem_write(detail,txt+b'\0')
    addr=call(cpu,'recovery_frame',state,count,detail)
    pixels=bytes(cpu.mem_read(addr,160*128*2))
    png(base/(name+'.png'),pixels)
    assert len(set(struct.unpack('<20480H',pixels)))>5
    if name=='read-progress':
        assert call(cpu,'recovery_lcd_present',addr)==0
        expected=bytearray()
        for y in range(160):
            for x in range(128):
                value=struct.unpack_from('<H',pixels,((127-x)*160+y)*2)[0]
                expected+=struct.pack('>H',value)
        assert bytes(board.panel_bytes)==expected
        assert board.word(0x8200153c)&1==0
        assert board.write_requests==0
print('ARM LCD: six true-framebuffer previews; exact 40,960-byte native pixel stream, backlight on, zero SFC writes')
# Emulate real ARM protocol with a synthetic NOR and a host that ACKs only
# correct framed CRC/data. LCD transfer stubbed here (tested separately).
for fail in (False,True):
    board=setup();cpu=board.cpu
    present=[];last=[None];total=[0,0];terminal=[None];header=[None];ack=[None]
    def result(cpu,val):
        cpu.reg_write(UC_ARM_REG_R0,val&0xffffffff)
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    def hook(name,fn):
        cpu.hook_add(UC_HOOK_CODE,lambda c,pc,size,u:fn(c),begin=sym[name],end=sym[name])
    hook('usb_init',lambda c:result(c,0))
    hook('usb_getchar',lambda c:result(c,0))
    hook('recovery_lcd_init',lambda c:result(c,0))
    hook('recovery_lcd_present',lambda c:result(c,0))
    def draw(c):
        state=c.reg_read(UC_ARM_REG_R0);count=c.reg_read(UC_ARM_REG_R1)
        present.append((state,count))
        if state==5:terminal[0]='error';c.emu_stop()
    hook('recovery_frame',draw)
    def write(c):
        addr=c.reg_read(UC_ARM_REG_R0);n=c.reg_read(UC_ARM_REG_R1)
        data=bytes(c.mem_read(addr,n))
        if n==8:
            assert data==bytes([0x7e,0,0x80,0,0,0xff,0x7f,0x7e])
        elif n==16:
            magic,p,off,crc=struct.unpack('<4I',data)
            assert magic==0x31525650
            header[0]=(p,off,crc)
            if p in (0,3):
                assert off==len(flash)
                if p==3:assert total==[len(flash),len(flash)]
                ack[0]=struct.pack('<3I',0x4b434150,p,off)
            elif p==4:
                assert present[-1]==(4,len(flash));terminal[0]='done';c.emu_stop()
            else:assert p in (1,2) and off==total[p-1]
        else:
            p,off,crc=header[0]
            assert n==4096 and data==flash[off:off+n] and zlib.crc32(data)==crc
            total[p-1]+=n
            ack[0]=struct.pack('<3I',0 if fail else 0x4b434150,p,off+n)
        result(c,n)
    hook('usb_write',write)
    def read(c):
        addr=c.reg_read(UC_ARM_REG_R0);n=c.reg_read(UC_ARM_REG_R1)
        assert n==12 and ack[0]
        c.mem_write(addr,ack[0]);ack[0]=None;result(c,n)
    hook('usb_read',read)
    def guard(c,access,addr,size,value,ctx):
        assert t.RAM<=addr and addr+size<=t.RAM+0x400000,hex(addr)
    cpu.hook_add(UC_HOOK_MEM_WRITE,guard)
    cpu.emu_start(sym['probe_main'],RETURN,timeout=90000000,count=500000000)
    if fail:
        assert terminal[0]=='error' and total==[4096,0] and present[-1]==(5,0)
    else:
        assert terminal[0]=='done' and total==[0x400000,0x400000]
        for state in (1,2):
            values=[count for typ,count in present if typ==state]
            assert values==list(range(0,0x400001,262144)),values
print('ARM protocol: exact synthetic 8 MiB; 2 passes, progress only after ACK, invalid ACK immediate fail; no writes outside RAM.')

# Exercise the terminal state separately, including an invalid ADI sample,
# short dropout, reconnect and three consecutive samples without USB power.
board=setup()
cpu=board.cpu
samples=[4,0,0,0xffff,0,0,4]+[0]*3
def power(c,access,addr,size,value,ctx):
    if addr==t.ADI+8 and value==0x55c:
        assert samples
        c.mem_write(t.ADI+12,t.pack((value<<16)|samples.pop(0)))
    if addr==t.ADI+8 and value==0x588:
        c.mem_write(t.ADI+12,t.pack((value<<16)|0x8000))
    if addr>=t.ADI+4096:
        assert not samples
        if addr==0x82001418:
            assert value&31==31
            c.emu_stop()
cpu.hook_add(UC_HOOK_MEM_WRITE,power,begin=t.ADI,end=t.ADI+8191)
cpu.emu_start(sym['recovery_wait_unplug'],RETURN,timeout=5000000,count=2000000)
assert not samples and board.writes[-1]==(0x82001418,31) and board.write_requests==0
print('ARM unplug: connected, invalid and brief losses ignored; stable removal triggers PMU shutdown')
