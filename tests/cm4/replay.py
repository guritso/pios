"""Two ARM machines, stock controller reset, modeled MMIO and manually invoked IRQs."""

import ctypes
import subprocess
import sys
from hashlib import sha256
from pathlib import Path
from struct import pack, unpack

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_MODE_MCLASS, UC_MODE_THUMB, UC_HOOK_CODE
from unicorn.arm_const import (
    UC_ARM_REG_BASEPRI, UC_ARM_REG_FAULTMASK, UC_ARM_REG_IPSR, UC_ARM_REG_LR,
    UC_ARM_REG_PC, UC_ARM_REG_PRIMASK, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
    UC_ARM_REG_R3, UC_ARM_REG_SP,
)

if not __debug__:
    raise SystemExit("Assertions are required for the controller replay")

OUT = Path(sys.argv[1])
STOCK = Path.home() / "Documentos/vita/firmware/bluetooth"
IMAGES = [
    (0, STOCK / "iram.bin", "525cd2c31023c6aa863021214db6dd817d6481c033efe7ffe47ffc0fcc0e2866"),
    (0x10000000, STOCK / "psram.bin", "0466fd373a4bc3ccc2bc95462f6d9edf2b2fc8aad52044e25f14d8e418eb5d3e"),
    (0x1F000000, Path(sys.argv[2]), "28a549e6d984a000298e582c7722e4d013e96c0e025f72505bbf056207a3a095"),
]
IDLE, SLOT, STOCK_IDLE = 0x11000000, 0xA04, 0x10027138
PAGE, RETURN = IDLE + 0x80000, IDLE + 0x81000
SLEEP, AWAKE = 0x37A4, 0x10027190
RX, TX = 1, 2
WAIT, FRAME, HOST, INVALID, EXPIRED = range(5)
LOCAL, PEER, OTHER = b"local!", b"remote", b"other!"
VERSION = bytes.fromhex("040e0c010110000680130600008013")
BUFFERS = bytes.fromhex("040e0b01051000fd03b405000500")
ARGS = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3]


def symbols(name):
    lines = subprocess.check_output(["llvm-nm", OUT / (name + ".elf")], text=True)
    return {s: int(a, 16) for a, _, s in (line.split() for line in lines.splitlines())}


def word(u, addr):
    return unpack("<I", u.mem_read(addr, 4))[0]


def run(u, pc, end, count=500000):
    u.emu_start(pc | 1, end, count=count)
    assert u.reg_read(UC_ARM_REG_PC) == end, hex(u.reg_read(UC_ARM_REG_PC))


class Lab:
    def __init__(self, enabled, image="cm4", observe=None):
        self.page = ctypes.create_string_buffer(4096)
        self.host = h = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.cm = c = Uc(UC_ARCH_ARM, UC_MODE_MCLASS | UC_MODE_THUMB)
        self.host_symbols = symbols("host")
        self.calls = self.steps = self.irq_count = 0
        self.peak = self.extra_wakes = self.host_steps = self.depth = 0
        h.hook_add(UC_HOOK_CODE, self.count_host)
        self.interrupt = None
        self.interrupt_at = None
        self.saved = None
        h.mem_map(0x14000000, 0x40000)
        h.mem_write(0x14000000, (OUT / "host.bin").read_bytes())
        for addr, size in [
            (0, 0x8000), (0x10000000, 0x40000), (0x1F000000, 32768),
            (0xE0000000, 0x100000), (0x50000000, 0x700000),
            (0x52000000, 0x1000000), (0x30100000, 4096),
            (0x8B000000, 65536), (0x20500000, 65536),
            (0x8D200000, 65536), (0x82000000, 65536),
        ]:
            c.mem_map(addr, size)
        for addr, path, digest in IMAGES:
            data = path.read_bytes()
            if sha256(data).hexdigest() != digest:
                raise ValueError(f"Unsupported controller image: {path}")
            c.mem_write(addr, data)
        # Synthetic completion flags and radio-ready bit. No RF model.
        for addr in (0x50600064, 0x50300064, 0x5250602C):
            c.mem_write(addr, b"\1")
        for cpu in (h, c):
            cpu.mem_map(RETURN, 4096)
        assert word(c, SLOT) == STOCK_IDLE | 1
        if enabled:
            for cpu in (h, c):
                cpu.mem_map_ptr(PAGE, 4096, 3, ctypes.addressof(self.page))
            code = (OUT / (image + ".bin")).read_bytes()
            self.functions = symbols(image)
            assert len(code) <= PAGE - IDLE and self.functions["idle"] == IDLE
            c.mem_map(IDLE, PAGE - IDLE)
            c.mem_write(IDLE, code)
            c.mem_write(SLOT, pack("<I", IDLE | 1))
            c.hook_add(UC_HOOK_CODE, self.trace, begin=IDLE, end=IDLE + len(code) - 1)
        self.waking = False
        c.hook_add(UC_HOOK_CODE, self.awake, begin=AWAKE, end=AWAKE)
        c.hook_add(UC_HOOK_CODE, self.original, begin=STOCK_IDLE, end=STOCK_IDLE)
        if observe is not None:
            observe(c)
        c.reg_write(UC_ARM_REG_SP, word(c, 0))
        c.emu_start(word(c, 4), 0xFFFFFFFF, count=3000000)
        self.sleeping()
        assert c.mem_read(0x50000322, 8) == b"17.47.4\0"
        assert self.calls == int(enabled)

    def sleeping(self):
        assert self.cm.reg_read(UC_ARM_REG_PC) == SLEEP
        assert self.cm.reg_read(UC_ARM_REG_PRIMASK) == 1
        assert self.cm.mem_read(0x50000320, 1) == b"\1"
        assert self.saved is None

    def trace(self, cpu, pc, size, _):
        if pc == IDLE:
            assert self.saved is None
            self.saved = cpu.reg_read(UC_ARM_REG_SP), cpu.reg_read(UC_ARM_REG_LR)
            self.calls += 1
            self.steps = 0
        self.steps += 1
        self.depth = max(self.depth, self.saved[0] - cpu.reg_read(UC_ARM_REG_SP))
        inject = pc == self.interrupt_at if self.interrupt_at else self.steps == 64
        if self.interrupt and inject:
            assert all(cpu.reg_read(reg) == 0 for reg in (
                UC_ARM_REG_PRIMASK, UC_ARM_REG_BASEPRI, UC_ARM_REG_FAULTMASK, UC_ARM_REG_IPSR
            ))
            cpu.emu_stop()

    def original(self, cpu, pc, size, _):
        if self.saved is not None:
            assert self.saved == (cpu.reg_read(UC_ARM_REG_SP), cpu.reg_read(UC_ARM_REG_LR))
            self.saved = None
            self.peak = max(self.steps, self.peak)

    def irq(self, channel):
        # Call the actual ROM vector. Model the stack reservation and exception
        # return, not NVIC priorities, hardware stacking or register side effects.
        c = self.cm
        assert c.reg_read(UC_ARM_REG_PRIMASK) == 0
        saved = c.context_save()
        sp = (c.reg_read(UC_ARM_REG_SP) - 32) & ~7
        c.reg_write(UC_ARM_REG_SP, sp)
        c.reg_write(UC_ARM_REG_LR, RETURN | 1)
        run(c, word(c, 64 + 4 * channel), RETURN, 100000)
        assert c.reg_read(UC_ARM_REG_SP) == sp
        c.context_restore(saved)

    def command(self, expected):
        # Read Local Version Information or Read Buffer Size, no parameters.
        self.cm.mem_write(0x30100400, b"\x01" + expected[4:6] + b"\0")
        self.cm.mem_write(0x301003FC, pack("<I", 4))
        self.irq(9)

    def awake(self, cpu, pc, size, _):
        if self.waking:
            cpu.emu_stop()

    def resume(self):
        self.waking = True
        self.cm.emu_start(SLEEP | 1, 0xFFFFFFFF, count=100000)
        self.waking = False
        assert self.cm.reg_read(UC_ARM_REG_PC) == AWAKE

    def wake(self, expected=None, during=False):
        c = self.cm
        self.resume()
        if word(c, 0x301003F8):
            c.mem_write(0x301003F8, bytes(8))
            self.irq(8)
        if during:
            self.interrupt = expected
        elif expected:
            self.command(expected)
        c.emu_start(AWAKE | 1, 0xFFFFFFFF, count=500000)
        if during:
            assert self.saved and (self.steps == 64 if not self.interrupt_at else
                                   c.reg_read(UC_ARM_REG_PC) == self.interrupt_at)
            pc = c.reg_read(UC_ARM_REG_PC)
            self.interrupt = None
            self.command(expected)
            self.irq_count += 1
            c.emu_start(pc | 1, 0xFFFFFFFF, count=500000)
            # The idle decision may precede deferred HCI dispatch.
            self.sleeping()
            if not word(c, 0x301003F8):
                self.extra_wakes += 1
                self.resume()
                c.emu_start(AWAKE | 1, 0xFFFFFFFF, count=500000)
        self.sleeping()
        if expected:
            assert word(c, 0x301003F8) == len(expected)
            assert c.mem_read(0x301005F4, len(expected)) == expected

    def count_host(self, cpu, pc, size, _):
        self.host_steps += 1

    def call(self, name, *args):
        h = self.host
        h.reg_write(UC_ARM_REG_SP, 0x14040000)
        h.reg_write(UC_ARM_REG_LR, RETURN | 1)
        for reg, arg in zip(ARGS, args):
            h.reg_write(reg, arg)
        run(h, self.host_symbols[name], RETURN)
        return h.reg_read(UC_ARM_REG_R0)

    def submit(self, op, data):
        self.host.mem_write(0x14030000, data)
        self.host.mem_write(0x14031000, LOCAL + PEER)
        return self.call("submit", op, len(data), 0x14030000, 0x14031000)

    def collect(self, status, cancel=False):
        result = self.call("collect", int(cancel), 0x14031100)
        assert result == status, (result, status)
        if status == FRAME:
            addr, n = unpack("<II", self.host.mem_read(0x14031100, 8))
            assert PAGE + 64 <= addr and addr + n <= PAGE + 64 + 1531
            return bytes(self.host.mem_read(addr, n))

    def check(self, op, data, expect, interrupt=False):
        assert self.submit(op, data)
        assert not self.submit(op, data)
        self.collect(WAIT)
        self.wake(VERSION if op == RX else BUFFERS, interrupt)
        if isinstance(expect, bytes):
            assert self.collect(FRAME) == expect
        else:
            self.collect(expect)
        self.collect(WAIT)


def costs(lab, length):
    # Compare only the host-side work. Exclude synthetic inputs, address setup
    # for the direct path and CM4 execution, as well as any time spent waiting.
    packet = b"\x02\x08\x00" + bytes(length)
    expect = LOCAL + PEER + packet[1:]
    h = lab.host
    h.mem_write(PAGE + 12, LOCAL + PEER)
    h.mem_write(PAGE + 80, packet)
    lab.host_steps = 0
    assert lab.call("direct", RX, len(packet), 0x14031100) == FRAME
    start, size = unpack("<II", h.mem_read(0x14031100, 8))
    assert h.mem_read(start, size) == expect
    counts = [lab.host_steps]
    for staged in (False, True):
        lab.host_steps = 0
        if staged:
            addr = lab.call("reserve")
            assert addr == PAGE + 80
            h.mem_write(addr, packet)
            assert lab.call("submit", RX, len(packet), addr, 0x14031000)
        else:
            assert lab.submit(RX, packet)
        lab.wake()
        assert lab.collect(FRAME) == expect
        counts.append(lab.host_steps)
    print(f"RX {length} payload bytes: ARM9 instruction hooks direct/copy/staged", *counts)


def main():
    stock = Lab(False)
    for event in (VERSION, BUFFERS, VERSION):
        stock.wake(event)
    print("Stock reset -> 17.47.4 -> HCI version, buffers, version -> WFI")
    lab = Lab(True)
    for length in (1, 28, 1500):
        body = b"\x08\x00" + bytes(i & 255 for i in range(length))
        for kind, extra, dst, src in [
            (0, OTHER + b"third!", OTHER, b"third!"), (2, b"", LOCAL, PEER),
            (3, OTHER, LOCAL, OTHER), (4, OTHER, OTHER, PEER),
        ]:
            packet = bytes([kind]) + extra + body
            lab.check(RX, packet, dst + src + body, True)
            lab.check(TX, (PEER if dst == LOCAL else dst) +
                      (LOCAL if src == PEER else src) + body, packet, True)
    print(f"24 BNEP translations; {lab.irq_count} mid-worker HCI injections")
    for data in (b"\1\0", b"\x82\x08\0", b"\2\xff\xff"):
        lab.check(RX, data, HOST)
    for data in (b"\0" * 14, b"\2\x08", b"\3" * 8, b"\4" * 8, b"\2" * 1504):
        lab.check(RX, data, INVALID)
    lab.check(TX, bytes(13), INVALID)
    assert not lab.submit(TX, bytes(1515))
    assert not lab.submit(RX, bytes(1516))
    request = b"\2\x08\x06" + bytes(28)
    assert lab.submit(RX, request)
    lab.collect(EXPIRED, cancel=True)
    assert not lab.call("reserve")
    assert not lab.submit(RX, request)
    lab.wake(VERSION)
    lab.collect(WAIT)
    lab.check(RX, request, LOCAL + PEER + request[1:])
    assert lab.submit(RX, request)
    lab.wake(BUFFERS)
    lab.host.mem_write(PAGE + 40, pack("<I", 0xFFFFFFFF))
    lab.collect(INVALID)
    print("Fallback, bounds, backpressure, cancellation, stale reply and invalid view passed")
    print(f"{lab.extra_wakes} additional synthetic wakes for deferred HCI")
    for n in (28, 1500):
        costs(lab, n)
    print(f"{lab.calls} idle calls; peak {lab.peak} instruction hooks, not hardware cycles")
    print(f"Observed callback stack delta {lab.depth} bytes, excluding IRQ entry")


if __name__ == "__main__":
    main()
