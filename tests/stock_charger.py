"""Offline replay of VITA stock Thumb charger routines with synthetic ADI and ADC."""
import sys
from pathlib import Path
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_PC, UC_ARM_REG_LR
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from compare_battery import setup, call

G, B = 0x042b38d0, 0x042ff444
C0, C1, C2, STATUS = range(0x82001550, 0x82001560, 4)


class Stock:
    def __init__(self, root):
        self.cpu = setup(root)
        self.adi = {C0: 0x400, C1: 14, C2: 0, STATUS: 12}
        self.adc = {2: 3182, 4: 1000}
        self.events = []
        # Simulate the peripheral boundary, RTOS locks, notifications and timers.
        for addr in (0x8d04, 0x8d84, 0x1103e, 0x15bf6, 0x15c30, 0x2b126,
                     0x16e8a, 0x16b36, 0x16ce8, 0x16e08):
            self.cpu.hook_add(UC_HOOK_CODE, self.stub, None, addr, addr)
        self.put(B+4, 4066)
        self.put(B+24, 3)
        self.run(0x3f998)
        self.run(0x3fa0a, self.get(G+20))
        self.run(0x3fa32, self.get(G+0xb2, 2))
        self.run(0x3fa70, self.get(G+0xb4, 2))

    def stub(self, cpu, pc, size, user):
        a, b = cpu.reg_read(UC_ARM_REG_R0), cpu.reg_read(UC_ARM_REG_R1)
        out = 0
        if pc == 0x8d04:
            out = self.adi[a]
        elif pc == 0x8d84:
            assert a in (C0, C1, C2)
            self.adi[a] = b
        elif pc == 0x1103e:
            assert b == 0
            out = self.adc[a]
        elif pc == 0x2b126:
            self.events.append(a)
        cpu.reg_write(UC_ARM_REG_R0, out)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def put(self, addr, num, n=4):
        self.cpu.mem_write(addr, num.to_bytes(n, 'little'))

    def get(self, addr, n=4):
        return int.from_bytes(self.cpu.mem_read(addr, n), 'little')

    def run(self, addr, value=0):
        return call(self.cpu, addr, value)

    def tick(self, flags=0):
        self.adi[STATUS] = 12 | flags
        self.run(0x2b47c)


def check(root):
    m = Stock(root)
    assert (m.adi[C0] >> 6) & 63 == 37 and m.adi[C2] & 2
    m.run(0x2b298, 1)
    assert m.get(B) == 2 and m.get(G+6, 2) == 18000
    assert m.adi[C1] >> 10 == 3 and not m.adi[C0] & 1
    assert (m.adi[C2] >> 2) & 3 == 2
    # Every ninth tick samples ADC4 and pauses, the tenth samples VBAT.
    for i in range(1, 11):
        m.tick()
        assert bool(m.adi[C0] & 1) == (i == 9)
    for i in range(19):
        m.tick(16 if i % 2 == 0 else 0)
        assert m.get(B) == (2 if i < 18 else 0)
    assert m.get(B+28) == 4 and m.adi[C0] & 1 and m.events[-1] == 6
    m.put(B+4, 4161)
    m.tick()
    assert m.get(B) == 0
    m.put(B+4, 4160)
    m.tick()
    assert m.get(B) == 2 and not m.adi[C0] & 1
    for fault in (1, 2):
        m.tick(fault)
        assert m.get(B+28) == 5 and m.adi[C0] & 1
        m.tick()
        assert m.get(B) == 2 and not m.adi[C0] & 1
    m.put(G+6, 1, 2)
    m.tick()
    assert m.get(B+28) == 2 and m.adi[C0] & 1
    print('Stock ARM: CC configuration, sample pause, CV, restart, both OV flags and timeout OK')
    for typ, factor in enumerate((450, 600, 450, 450, 300)):
        m.put(B+24, typ)
        for raw in (1, 100, 512, 1000, 2048, 3072, 4094):
            m.adc[4] = raw
            expected = m.run(0x2b204, raw)*factor*241//576000
            assert m.run(0x2b226) == expected
    m.run(0x2ba90, 120)
    for i in range(1, 10):
        m.run(0x2ba62, 200)
        assert m.get(B+16) == 120 + 10*min(8, i)
    print('Stock ARM: 35 ADC4 conversions and eight-entry smoothing OK')


if __name__ == '__main__':
    check(Path(sys.argv[1]))
