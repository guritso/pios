"""Execute the actual ARMv5TE driver against a strict SC6531E MMIO model.

Adapted from pi-os/tests/sd_ro_arm.py and sd_write_arm.py. No physical card,
external image, USB/BT transport, private data or SDK SD code used.
"""

import struct
import sys
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_ARM, Uc
from unicorn.arm_const import (
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_SP,
    UC_CPU_ARM_926,
)

BASE, STOP, DST = 0x14000000, 0x14070000, 0x14040001
SD, GATE, RESET, SLOT = 0x20700000, 0x20500080, 0x20500040, 0x205000B0
CLK, D0, PAD, ADI, TIMER = 0x8D200044, 0x8C00009C, 0x8C0000B0, 0x82000000, 0x8100300C
ORIGINAL = {GATE: 0x1040, RESET: 0x10, SLOT: 0xAC, CLK: 0xF9, PAD: 0x2001}
CMDS = {0: 0, 8: 26, 55: 26, 41: 2, 2: 9, 3: 26, 9: 9, 7: 27, 16: 26}
BLOB = Path(sys.argv[1]).read_bytes()


def word(v):
    return struct.pack("<I", v & 0xFFFFFFFF)


class Host:
    def __init__(self, fault="", mode="hc", pd=1):
        self.u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.u.ctl_set_cpu_model(UC_CPU_ARM_926)
        self.u.mem_map(BASE, 0x80000)
        self.u.mem_write(BASE, BLOB)
        self.u.mem_write(DST - 1, b"!" * 514)
        for page, size in (
            (SD, 1),
            (GATE, 3),
            (CLK, 1),
            (PAD, 1),
            (TIMER, 1),
            (ADI, 2),
        ):
            self.u.mem_map(page & ~4095, size * 4096)
        self.u.hook_add(UC_HOOK_MEM_READ, self.read, begin=0x20000000, end=0xFFFFFFFF)
        self.u.hook_add(UC_HOOK_MEM_WRITE, self.write, begin=0x20000000, end=0xFFFFFFFF)
        self.reg = ORIGINAL.copy()
        self.reg.update({D0 + i * 4: 0x3084 for i in range(5)})
        self.analog = {0x45C: 180, 0x460: pd}
        self.start_pd = pd
        self.ms = 0xFFFFFF40  # settlement includes the 32-bit wrap
        self.mode, self.fault = mode, fault
        self.commands, self.power, self.writes = [], [], []
        self.timer_reads = self.op_count = 0

    def read(self, cpu, access, a, size, val, _):
        assert size == 4 and (
            a in self.reg
            or a in {TIMER, ADI + 4, SD + 0x24, SD + 0x28, SD + 0x2C, SD + 0x30}
        ), hex(a)
        v = self.reg.get(a, 0)
        if a == TIMER:
            v = self.ms
            self.timer_reads += 1
            if self.fault != "freeze" and self.timer_reads % 8 == 0:
                self.ms += 1
        elif a == ADI + 4:
            v = 0 if self.fault == "adi_busy" else 1 << 21
        elif SD <= a < SD + 256:
            assert self.reg[GATE] & 0x200 and not (self.reg[RESET] & 0x100)
            if a == SD + 0x24 and self.fault == "inhibit":
                v = 3
        cpu.mem_write(a, word(v))

    def write(self, cpu, access, a, size, v, _):
        assert size == 4
        self.writes.append((a, v))
        if a == ADI + 8:
            assert v in self.analog
            echo = v + (self.fault == "echo")
            self.reg[ADI + 12] = echo << 16 | self.analog[v]
        elif a == ADI + 0x1460:
            assert v in (0, 1)
            self.power.append(v)
            if not (v and self.fault == "rail_restore"):
                self.analog[0x460] = v
        elif a in (GATE + 4096, GATE + 8192, RESET + 4096, RESET + 8192):
            base = a & ~0x3000
            assert v == (0x200 if base == GATE else 0x100)
            if self.fault == "gate" and a == GATE + 4096:
                return
            if a & 0x1000:
                self.reg[base] |= v
            else:
                self.reg[base] &= ~v
            if a == RESET + 4096:
                for offset in range(0, 0x40, 4):
                    self.reg[SD + offset] = 0
        elif a in (SLOT, CLK, PAD):
            mask = {SLOT: 3, CLK: 7, PAD: 0xC0}[a]
            assert not ((v ^ self.reg[a]) & ~mask)
            self.reg[a] = v
        else:
            o = a - SD
            assert o in (4, 8, 12, 0x28, 0x2C, 0x30, 0x34, 0x38), hex(a)
            assert self.reg[GATE] & 0x200 and not (self.reg[RESET] & 0x100)
            if o == 0x2C:
                assert v & 0xFF00 in (0, 0x4000, 0x200)
                if v & 0x7000000 and self.fault != "reset":
                    v &= ~0x7000000
                if v & 1 and self.fault != "clock":
                    v |= 2
            if o == 0x30:
                v = self.reg[a] & ~v
                if not (v >> 16):
                    v &= ~0x8000  # aggregate read-only error bit
            if o == 0x38:
                assert v == 0  # interrupt signals disabled
            self.reg[a] = v
            if o == 12:
                self.send(v, self.reg[SD + 8])

    def send(self, v, arg):
        n = v >> 24
        # Initialization commands never initiate data transfers.
        assert n in CMDS and v == (n << 24 | CMDS[n] << 16)
        assert self.analog[0x460] == 0 and self.reg[PAD] == 0x2081
        assert self.reg[CLK] & 7 == 2 and not self.reg[SLOT] & 3
        assert self.reg[SD + 0x2C] & 0xFF07 == (0x207 if n in (7, 16, 17) else 0x4007)
        assert self.reg[SD + 0x30] == 0
        self.commands.append((n, arg))
        response, status = 0, 1
        if n == 8:
            assert arg == 0x1AA
            response = arg ^ (self.fault == "bad_echo")
            if self.mode == "old" or self.fault == "absent":
                status = 0x18000
        if n == 55:
            response = 32
            if self.fault == "absent":
                status = 0x18000
        if n == 41:
            assert self.commands[-2] == (55, 0)
            assert arg == (0xFF8000 if self.mode == "old" else 0x40FF8000)
            self.op_count += 1
            response = 0xFF8000
            if self.op_count >= 2 and self.fault != "not_ready":
                response |= 1 << 31 | (self.mode == "hc") << 30
        if n == 3:
            response = 0x12340000
        if n in (7, 9):
            assert arg == 0x12340000
        if n == 9:
            if self.mode == "hc":
                # Express CSD in the original 128-bit bit numbering.
                csd = (1 << 126) | (9 << 80) | (0x21345 << 48)
            else:
                csd = (10 << 80) | (0xE01 << 62) | (6 << 47)
            if self.fault == "csd":
                csd ^= 1 << 126
            for j in range(4):
                self.reg[SD + 0x10 + 4 * j] = (csd >> (8 + 32 * j)) & 0xFFFFFFFF
            response = self.reg[SD + 0x10]
        if n == 16:
            assert arg == 512 and self.mode != "hc"
        self.reg[SD + 0x10] = response
        self.reg[SD + 0x30] = status

    def call(self, op, arg=0, ptr=DST):
        for reg, v in (
            (UC_ARM_REG_SP, STOP - 128),
            (UC_ARM_REG_LR, STOP),
            (UC_ARM_REG_R0, op),
            (UC_ARM_REG_R1, arg),
            (UC_ARM_REG_R2, ptr),
        ):
            self.u.reg_write(reg, v)
        self.u.emu_start(BASE | 1, STOP, count=5000000)
        assert self.u.reg_read(UC_ARM_REG_PC) == STOP, (self.fault, op)
        return struct.unpack("<i", word(self.u.reg_read(UC_ARM_REG_R0)))[0]

    def released(self):
        assert self.call(3) == 0
        assert self.analog[0x460] == self.start_pd
        assert all(self.reg[k] == v for k, v in ORIGINAL.items())
        assert self.power == [] or self.power == [0, 1]


LBA = 19
DATA = bytes((i * 47 + 7) & 255 for i in range(512))


class WriteHost(Host):
    def __init__(self, fault="", mode="hc"):
        super().__init__(mode=mode)
        self.issue = fault
        self.reg[SD + 0x40] = 0 if fault == "no_sdma" else 1 << 22
        self.address = 0
        self.written = []
        self.state_reads = 0

    def read(self, cpu, access, a, size, value, _):
        if a == SD + 0x24 and self.written:
            self.state_reads += 1
            if self.state_reads == 4 and self.issue != "busy":
                self.reg[a] = 0
        super().read(cpu, access, a, size, value, _)

    def write(self, cpu, access, a, size, value, _):
        if a == SD:
            assert self.reg[GATE] & 0x200 and size == 4
            assert (
                value % 512 == 0 and 0x14000000 <= value < 0x14080000 and value != DST
            )
            self.address = value
            return
        super().write(cpu, access, a, size, value, _)

    def send(self, value, arg):
        n = value >> 24
        if n == 17:
            assert arg == (LBA if self.mode == "hc" else LBA * 512)
            assert value == (17 << 24 | 58 << 16 | 17)
            assert self.address and self.reg[SD + 4] == 0x17200
            self.commands.append((17, arg))
            payload = (
                DATA if self.issue != "corrupt" else DATA[:-1] + bytes([DATA[-1] ^ 1])
            )
            self.u.mem_write(self.address, payload)
            self.reg[SD + 0x10] = 0
            self.reg[SD + 0x24] = 0
            self.reg[SD + 0x30] = 0x208001 if self.issue == "read_crc" else 3
            return
        if n not in (13, 24):
            return super().send(value, arg)
        assert self.reg[SD + 0x30] == 0
        self.commands.append((n, arg))
        if n == 13:
            assert arg == 0x12340000 and value == (13 << 24 | 26 << 16)
            assert self.state_reads >= 4 and not self.reg[SD + 0x24]
            if self.issue == "status_error":
                response = 1 << 19
            elif self.issue == "programming":
                response = 7 << 9
            else:
                response = (
                    7 << 9 if sum(k == 13 for k, _ in self.commands) == 1 else 0x900
                )
            self.reg[SD + 0x10] = response
            self.reg[SD + 0x30] = 1
            return
        assert arg == (LBA if self.mode == "hc" else LBA * 512)
        assert value == (24 << 24 | 58 << 16 | 1)
        assert self.address and self.reg[SD + 4] == 0x17200
        assert self.reg[SD + 0x34] & 8 and not self.reg[SD + 0x28] & 0x18
        assert bytes(self.u.mem_read(self.address, 512)) == DATA
        self.written.append(arg)
        self.reg[SD + 0x24] = 2
        self.reg[SD + 0x10] = (1 << 26) if self.issue == "r1" else 0
        self.reg[SD + 0x30] = {
            "no_complete": 1,
            "boundary": 9,
            "irq": 0x208001,
        }.get(self.issue, 3)


for fault in ("freeze", "absent", "bad_echo", "adi_busy", "gate", "csd", "not_ready"):
    host = WriteHost()
    host.fault = fault
    assert host.call(0) == 0, fault
    host.released()

for mode in ("hc", "sc"):
    for issue in (
        "",
        "boundary",
        "irq",
        "r1",
        "no_complete",
        "busy",
        "programming",
        "no_sdma",
        "status_error",
        "corrupt",
        "read_crc",
    ):
        h = WriteHost(issue, mode)
        assert h.call(8, LBA) < 0 and not h.commands
        capacity = h.call(0)
        assert capacity == (0x21346 * 1024 if mode == "hc" else 0xE02 * 512)
        assert h.call(8, capacity) < 0 and h.call(8, LBA, 0) < 0
        h.u.mem_write(DST, DATA)
        status = h.call(8, LBA)
        assert h.u.mem_read(DST - 1, 514) == b"!" + DATA + b"!"
        assert len(h.written) == int(issue != "no_sdma")
        if issue:
            assert sum(n == 17 for n, _ in h.commands) == int(
                issue in ("corrupt", "read_crc")
            )
            assert status < 0 and h.call(3) == 0, (issue, status)
            issued = len(h.commands)
            assert h.call(8, LBA) < 0 and len(h.commands) == issued
        else:
            assert status == 0 and [n for n, _ in h.commands[-4:]] == [24, 13, 13, 17]
            h.u.mem_write(DST, bytes(512))
            assert h.call(1, LBA) == 0 and bytes(h.u.mem_read(DST, 512)) == DATA
        assert h.call(2) == 0
        h.released()
print(
    "ARM926 SDMA: bounded open, SDHC/SDSC, CMD24+13+17 readback, fault isolation and close OK"
)

class BatchHost(WriteHost):
    def send(self, value, arg):
        n = value >> 24
        if n not in (18, 25):
            return super().send(value, arg)
        assert arg == (LBA if self.mode == "hc" else LBA * 512)
        assert value == (n << 24 | 58 << 16 | (0x27 if n == 25 else 0x37))
        assert self.reg[SD + 4] == 0x87200 and self.address % 4096 == 0
        self.commands.append((n, arg))
        self.reg[SD + 0x10] = 0
        self.reg[SD + 0x30] = 3
        if n == 25:
            assert bytes(self.u.mem_read(self.address,4096)) == DATA * 8
            self.written.append(arg)
            self.reg[SD + 0x24] = 2
            self.reg[SD + 0x30] = {"auto":0x1008001, "timeout":1,
                                   "dma":9}.get(self.issue,3)
        else:
            self.u.mem_write(self.address, DATA * 7 + (bytes(512) if self.issue=="corrupt" else DATA))
            self.reg[SD + 0x24] = 0
            if self.issue=="crc": self.reg[SD + 0x30] = 0x208001

for mode in ("hc","sc"):
    for issue in ("","auto","timeout","dma","status_error","corrupt","crc"):
        h=BatchHost(issue,mode)
        cap=h.call(0)
        assert cap>0 and h.call(9,cap-7)<0
        h.u.mem_write(DST,DATA*8)
        assert h.call(9,LBA)==1
        assert h.call(10,LBA)<0
        rc=h.call(12)
        assert len(h.written)==1
        if issue:
            assert rc<0 and h.call(3)==0, issue
        else:
            assert rc==0 and [n for n,_ in h.commands[-4:]]==[25,13,13,18]
            h.u.mem_write(DST,bytes(4096))
            assert h.call(10,LBA)==1 and h.call(11)==0
            assert bytes(h.u.mem_read(DST,4096))==DATA*8
        h.call(2)
        h.released()
print("ARM926 multiblock SDMA, async completion, bounds, readback and faults PASS")
