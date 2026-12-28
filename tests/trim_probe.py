"""Exercise boot trim read on ARM with synthetic, write-checked MMIO."""
import sys
from pathlib import Path
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_PC, UC_ARM_REG_LR
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from arm import Vita

v = Vita(build=sys.argv[1] if len(sys.argv)>1 else 'build-trim')
cpu = v.cpu
cpu.mem_map(0x82000000, 0x3000)
cpu.mem_map(0x8b000000, 0x3000)
v.put(0x82000004, 1 << 21)
gate = 0x8b0000a8
timer = v.addr['sys_timer_ms']
ticks = 0


def clock(cpu, pc, size, user):
    global ticks
    ticks += 1
    cpu.reg_write(UC_ARM_REG_R0, ticks)
    cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))


def mmio(cpu, access, addr, size, value, user):
    assert size == 4
    if addr == 0x82000008:
        assert value == 0x4c4
        v.put(0x8200000c, 0x4c40000 | rail)
    elif addr in (gate + 0x1000, gate + 0x2000):
        assert value == 1 << 27
        v.put(gate, value if addr == gate + 0x1000 else 0)
    elif addr in (0x8b001068, 0x8b002068):
        assert value == 1 << 22
    elif addr == 0x82002010:
        assert value in (0, 0x10000000, 0x20000000, 0x30000000, 0xb0000000, 0xa0000000)
    elif addr == 0x82002008:
        assert value == 0x30003
    elif addr == 0x8200200c:
        assert value == 2 and rail == 0x4000
        v.put(0x82002000, words.pop(0))
        v.put(0x82002014, busy)
    else:
        raise AssertionError(hex(addr))


try:
    cpu.hook_add(UC_HOOK_CODE, clock, None, timer, timer)
    cpu.hook_add(UC_HOOK_MEM_WRITE, mmio, None, 0x82000000, 0x8b002fff)
    for rail,busy,words,expected in [
        (0,0,[],-1), (0x4000,0,[0x125,37],37), (0x4000,0,[23,24],-9),
        (0x4000,0,[0],-6), (0x4000,0,[0xffffffff],-6), (0x4000,2,[37],-5)
    ]:
        assert v.call('charger_trim_probe',0x65620001)==expected & 0xffffffff
        assert not words and not any(cpu.mem_read(gate,4)+cpu.mem_read(0x82002010,4))
    busy=0x20
    v.put(0x82002014,busy)
    words=[37,37]
    assert v.call('charger_trim_probe',0x65620001)==37 and not words
    v.put(0x82002014,1)
    assert v.call('charger_trim_probe',0x65620001)==(-10 & 0xffffffff)
    v.put(0x82002014,0)
    v.put(0x82002010,0x40000000)
    assert v.call('charger_trim_probe',0x65620001)==(-3 & 0xffffffff)
    v.put(0x82002010,0x10000000)
    busy=0
    words=[0x125,37]
    for _ in range(3):
        assert v.call('charger_trim_init',0x65620001)==37
        assert not words
        assert int.from_bytes(cpu.mem_read(0x82002010,4),'little')==0x10000000
    print('ARM trim: read-only command, block 3, gate cleanup, rail, mismatch and timeout passed')
finally:
    v.close()
