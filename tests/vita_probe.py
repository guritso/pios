"""Check the exact FDL diagnostic command whitelist against the SFC model."""
import runpy
model=runpy.run_path("tests/vita_nor.py")
Board, RAM=model["Board"],model["RAM"]
from pathlib import Path
import subprocess
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC

symbols=subprocess.check_output(['llvm-nm','build-probe/arm/probe.elf'],text=True)
assert 'nor_program' not in symbols and 'nor_erase' not in symbols
entry=int(next(s.split()[0] for s in symbols.splitlines() if s.endswith(' query')),16)
board=Board(bytes(4<<20))
cpu=board.cpu
cpu.mem_write(RAM,Path('build-probe/probe.bin').read_bytes())
for op in range(256):
    for reg,value in ((UC_ARM_REG_R0,op),(UC_ARM_REG_R1,0),(UC_ARM_REG_R2,RAM+0x10000),
                      (UC_ARM_REG_SP,RAM+0x30000),(UC_ARM_REG_LR,RAM+0x20000)):
        cpu.reg_write(reg,value)
    cpu.emu_start(entry|1,RAM+0x20000,count=10000)
    assert cpu.reg_read(UC_ARM_REG_PC)==RAM+0x20000
    assert (cpu.reg_read(UC_ARM_REG_R0)==0)==(op in (5,0x9f,0x5a))
    assert not board.wel
    assert board.word(model["SFC"]+0x204)==0
    assert board.word(model["SFC"]+16)==0
print('ARM probe permits only 05, 9f and 5a')
