"""Verify the compiled kernel's conservative keep-splash policy."""
from pathlib import Path
import struct
import sys
import subprocess
from unicorn import Uc,UC_ARCH_ARM,UC_MODE_ARM,UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0,UC_ARM_REG_PC,UC_ARM_REG_LR,UC_ARM_REG_SP
root=Path(sys.argv[1] if len(sys.argv)>1 else 'build-vita')
elf=root/'arm/pios.elf'
symbols={z[2]:int(z[0],16) for s in subprocess.check_output(['llvm-nm',elf],text=True).splitlines() if len(z:=s.split())==3}
image=(root/'pios.bin').read_bytes()
def run(*,token=0x56414231,magic=0x5654494d,version=1,status=0,slot=1,release=5,clock=1500,panel=0x7c89f0,chip=0x65620001,spi=0,mac=0,w=128,h=160,light=True):
    cpu=Uc(UC_ARCH_ARM,UC_MODE_ARM)
    cpu.mem_map(0x14000000,0x400000)
    cpu.mem_write(0x14000000,image)
    def w32(a,v):cpu.mem_write(a,struct.pack('<I',v&0xffffffff))
    def w16(a,v):cpu.mem_write(a,struct.pack('<H',v))
    w32(0x143b0000,token);w32(0x143b0004,5)
    for i,v in enumerate((magic,version,100,200,300,400,500,600,700,1000,status,1,slot,release)):
        w32(0x143b0030+4*i,v)
    data=symbols['sys_data']
    w32(data+4,chip);w16(data+8,w);w16(data+10,h)
    w16(data+286,mac);w32(data+288,spi);w32(data+292,panel)
    cpu.reg_write(UC_ARM_REG_SP,0x143c0000);cpu.reg_write(UC_ARM_REG_LR,0x14300001)
    def hook(cpu,pc,size,val):
        cpu.reg_write(UC_ARM_REG_R0,val);cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    for name,val in (('sys_timer_ms',clock),('is_whtled_on',int(light))):
        cpu.hook_add(UC_HOOK_CODE,hook,val,begin=symbols[name],end=symbols[name])
    cpu.emu_start(symbols['vita_keep_splash']|1,0x14300000,count=10000)
    assert cpu.reg_read(UC_ARM_REG_PC)==0x14300000
    return cpu.reg_read(UC_ARM_REG_R0)
assert run()==1
for k,v in (('token',0),('magic',0),('version',2),('status',-1),('slot',0),('release',4),('clock',7000),('panel',0),('chip',0),('spi',1),('mac',0x60),('w',160),('h',128),('light',False)):
    assert run(**{k:v})==0,k
print('PASS valid handoff retains logo; 14 invalid/stale/unknown cases use full SDK reset/refresh fallback')
