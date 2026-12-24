"""Actual ARM applet and keylight driver against a modeled ADI bus, not a board."""
import os
import sys
from pathlib import Path

from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_PC

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from keypad_matrix import setup, sample

v = Vita(build=os.environ.get("PIOS_ARM_BUILD", "build-legacy"))
try:
    if v.session is not None:
        assert "light keys" in v.command("light --help")
        assert v.command("light keys") == "ENODEV"
        # Existing display ABI remains unchanged on Unicorn.
        assert v.command("light 45") == "OK"
        assert v.command("light status").strip() == "45%"
        assert v.command("light").strip() == "45%"
        assert v.command("light 0") == "EINVAL"
    v.call("display_idle_init")
    v.cpu.mem_map(0x82000000, 0x2000)
    setup(v, {})
    v.put(v.addr["platform"], 0)
    v.put(0x82000004, 1 << 21)
    reserved = 0x413
    reg = [0xf800 | reserved]  # stale high level with power down set
    requests, writes = [], []
    state = {"reject": False, "echo": 0x540, "stale_once": False, "late": False,
             "busy": False}

    def access(cpu, kind, addr, size, value, _):
        if addr == 0x82000008:
            assert value == 0x540, hex(value)
            requests.append(value)
            state["late"] = state["stale_once"]
        elif 0x82001000 <= addr < 0x82002000:
            assert addr == 0x82001540 and size == 4, (hex(addr), size)
            assert value & 0x7ff == reserved, hex(value)
            writes.append(value)
            if not state["reject"]:
                reg[0] = value

    def reply(cpu, access_type, addr, size, value, _):
        e = state["echo"] ^ (4 if state["late"] else 0)
        v.put(addr, (int(state["busy"]) << 31) | (e << 16) | reg[0])
        state["late"] = False

    v.cpu.hook_add(UC_HOOK_MEM_WRITE, access, None, 0x82000000, 0x82001fff)
    v.cpu.hook_add(UC_HOOK_MEM_READ, reply, None, 0x8200000c, 0x8200000c)
    # Advancing the scheduler in physical-platform mode also queries the timer.
    def timer(cpu, pc, size, _):
        now = int.from_bytes(cpu.mem_read(v.addr["uptime_ms"], 4), "little")
        cpu.reg_write(UC_ARM_REG_R0, now)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    clock = v.addr["sys_timer_ms"]
    v.cpu.hook_add(UC_HOOK_CODE, timer, None, clock, clock)
    def cmd(line):
        return v.command(line).rstrip("\n")
    if v.session is not None:
        for suffix in ("-1", "7", "99", "4294967296", "on xxx", "x"):
            assert cmd("light keys " + suffix) == "EINVAL", suffix
        assert not requests and not writes
        assert cmd("light keys status") == "keylight off"
        assert not writes
        reg[0] = reserved | 0xf000  # observe inherited state without raising the write limit
        assert cmd("light keys") == "keylight on, level 16" and not writes
        assert cmd("light keys off") == "OK" and reg[0] == reserved | 0xf800
        writes.clear()
        state["stale_once"] = True
        assert cmd("light keys on") == "OK"
        assert writes == [reserved | 0x5800, reserved | 0x5000]  # low current first, then enable
        assert cmd("light keys") == "keylight on, level 6"
        assert cmd("light keys on") == "OK" and len(writes) == 2
        for level in range(1, 7):
            assert cmd("light keys " + str(level)) == "OK"
            assert reg[0] == reserved | ((level - 1) << 12)
            assert cmd("light keys status") == "keylight on, level " + str(level)
        assert cmd("light keys 0") == "OK" and reg[0] == reserved | 0x5800
        n = len(writes)
        assert cmd("light keys off") == "OK" and len(writes) == n
        state["reject"] = True
        assert cmd("light keys 2") == "EIO" and reg[0] == reserved | 0x5800
        assert len(writes) == n + 1  # no attempt at enable if current was not verified
        state.update(reject=False, echo=0x53c)
        n = len(writes)
        assert cmd("light keys on") == "EIO" and len(writes) == n
        state.update(echo=0x540, busy=True)
        assert cmd("light keys status") == "ETIMEDOUT"
        state["busy"] = False
        v.put(0x82000004, (1 << 22) | (1 << 21))
        assert cmd("light keys on") == "ETIMEDOUT" and len(writes) == n
        v.put(0x82000004, 0)
        assert cmd("light keys") == "ETIMEDOUT"
    # Test the real ARM inactivity policy while retaining the original
    # command/notification ABI. Only transition events touch the ADI bus.
    v.put(0x82000004, 1 << 21)
    reg[0] = reserved | 0x5800
    def activity(ms, active):
        sample(v, [18] if active else [], ms & 0xffffffff)
    def manual(level):
        # Exercise the actual SYS_LIGHT dispatch (trapframe r0..r12).
        import struct
        tf = [0] * 20
        tf[0], tf[1], tf[7] = 0x101, level, 28
        v.cpu.mem_write(v.buffer, struct.pack("<20I", *tf))
        v.call("handle_other_syscall", v.buffer)
        return int.from_bytes(v.cpu.mem_read(v.buffer,4),"little")
    n = len(writes)
    m = len(requests)
    activity(10000, 0)
    assert len(requests) == m
    activity(10001, 1)
    assert reg[0] == reserved | 0x5000 and len(writes) == n + 1
    m = len(requests)
    activity(15002, 1)  # held > timeout
    activity(15003, 0)
    activity(19999, 0)
    assert reg[0] == reserved | 0x5000 and len(requests) == m
    activity(20000, 1)
    activity(20001, 0)
    activity(25000, 0)
    assert reg[0] == reserved | 0x5000 and len(requests) == m
    activity(25001, 0)
    assert reg[0] == reserved | 0x5800 and len(writes) == n + 2
    m = len(requests)
    activity(30001, 0)
    assert len(requests) == m
    # Explicit writes cancel the automatic owner's deadline; a manually
    # enabled lamp stays enabled and is never claimed by a keypress.
    activity(31000, 1)
    activity(31001, 0)
    assert manual(2) == 0
    activity(40000, 0)
    activity(40001, 1)
    activity(40002, 0)
    activity(50000, 0)
    assert reg[0] == reserved | 0x1000
    assert manual(0) == 0
    # Manual off while a key remains held doesn't turn the light back on.
    activity(51000, 1)
    assert manual(0) == 0
    activity(51001, 1)
    assert reg[0] & 0x800
    activity(51002, 0)
    # Deadline arithmetic spans the uint32 millisecond wrap.
    activity(0xffffff00, 1)
    activity(0xffffff01, 0)
    activity(0xffffff01 + 4999, 0)
    assert not reg[0] & 0x800
    activity(0xffffff01 + 5000, 0)
    assert reg[0] & 0x800
    # Off failure is retried after one second, not every poll.
    activity(10000, 1)
    activity(10001, 0)
    state["reject"] = True
    activity(15001, 0)
    assert not reg[0] & 0x800
    m = len(requests)
    activity(15002, 0)
    activity(16000, 0)
    assert len(requests) == m
    state["reject"] = False
    activity(16001, 0)
    assert reg[0] & 0x800
    print("ARM keypad auto: hold, repeat, 5s idle, manual takeover, "
          "rollover, bounded retry and zero idle bus traffic OK")
    if v.session is not None:
        print("ARM keypad light: original LCD ABI, bounded ADI, all safe levels, "
              "verified writes, stale reply, timeout and isolation OK (modeled registers)")
finally:
    v.close()
