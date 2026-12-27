"""Run the preview kernel's initial frame and approval path without SD or NOR."""
from pathlib import Path
import struct
import subprocess
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC

root = Path('build-preview-nor')
symbols = subprocess.check_output(['llvm-nm',root/'arm/pios.elf'],text=True)
sym = {s[2]:int(s[0],16) for line in symbols.splitlines() if len(s:=line.split())==3}
image = (root/'pios.bin').read_bytes()


def run(trial, keys, reject):
    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    cpu.mem_map(0x14000000,0x400000)
    cpu.mem_map(0x87000000,4096)
    cpu.mem_write(0x14000000,image)
    cpu.mem_write(sym['sys_data']+16,struct.pack('<HH',13,42))
    cpu.reg_write(UC_ARM_REG_SP,0x143c0000)
    cpu.reg_write(UC_ARM_REG_LR,0x14300001)
    cpu.reg_write(UC_ARM_REG_R0,trial)
    captured = []
    seen = []

    def callback(cpu,pc,size,name):
        seen.append(name)
        if name=='sys_exit':
            cpu.emu_stop()
            return
        if name=='present':
            captured.append(bytes(cpu.mem_read(sym['pixels'],40960)))
        if name=='sys_timer_ms':
            cpu.reg_write(UC_ARM_REG_R0,seen.count(name)*1000)
        if name=='sys_wait_ms':
            cpu.mem_write(0x8700002c,struct.pack('<I',keys.pop(0) if keys else 0))
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))

    for name in ('present','sys_exit','sys_timer_ms','sys_wait_ms'):
        cpu.hook_add(UC_HOOK_CODE,callback,name,begin=sym[name],end=sym[name])
    cpu.emu_start(sym['console_boot_logo']|1,0x14300000,count=2000000)
    assert cpu.reg_read(UC_ARM_REG_PC)==(sym['sys_exit'] if reject else 0x14300000),seen
    assert len(captured)==1 and any(captured[0])
    if not trial:
        assert seen==['present']
    return captured[0]


normal=run(0,[],False)
assert run(1,[128,0],False)!=normal
run(1,[129],True)
run(1,[],True)
print('PASS normal without wait, trial OK, rejection, timeout')
