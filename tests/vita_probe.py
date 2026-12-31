"""Check the exact FDL diagnostic command whitelist against the SFC model."""
import runpy, sys
model=runpy.run_path("tests/vita_nor.py")
Board, RAM=model["Board"],model["RAM"]
from pathlib import Path
import subprocess
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC

build=Path(sys.argv[1] if len(sys.argv)>1 else 'build-probe')
symbols=subprocess.check_output(['llvm-nm',build/'arm/probe.elf'],text=True)
assert 'nor_program' not in symbols and 'nor_erase' not in symbols
entry=int(next(s.split()[0] for s in symbols.splitlines() if s.endswith(' query')),16)
board=Board(bytes(range(256))*16384)
cpu=board.cpu
cpu.mem_write(RAM,(build/'probe.bin').read_bytes())
for i in range(512):
    op=i%256
    cpu.reg_write(UC_ARM_REG_R3,i//256)
    for reg,value in ((UC_ARM_REG_R0,op),(UC_ARM_REG_R1,8),(UC_ARM_REG_R2,RAM+0x10000),
                      (UC_ARM_REG_SP,RAM+0x30000),(UC_ARM_REG_LR,RAM+0x20000)):
        cpu.reg_write(reg,value)
    cpu.emu_start(entry|1,RAM+0x20000,count=10000)
    assert cpu.reg_read(UC_ARM_REG_PC)==RAM+0x20000
    assert (cpu.reg_read(UC_ARM_REG_R0)==0)==(op in (3,5,11,0x35,0x9f,0x5a))
    if op in (3,11,0x5a):
        expected=board.parameters[8] if op==0x5a else bytes(range(8,12))
        assert board.word(RAM+0x10000)==int.from_bytes(expected,"big")
    assert not board.wel
    assert board.word(model["SFC"]+0x204)==0
    assert board.word(model["SFC"]+16)==0
print('ARM probe permits only 03, 05, 0b, 35, 9f and 5a')
