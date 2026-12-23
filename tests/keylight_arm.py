"""Actual ARM applet and keylight driver against a modeled ADI bus, not a board."""
import os
import sys
from pathlib import Path

from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_PC

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita

v = Vita(build=os.environ.get("PIOS_ARM_BUILD", "build-legacy"))
try:
    assert "light keys" in v.command("light --help")
    assert v.command("light keys") == "ENODEV"
    # Existing display ABI remains unchanged on Unicorn.
    assert v.command("light 45") == "OK"
    assert v.command("light status").strip() == "45%"
    assert v.command("light").strip() == "45%"
    assert v.command("light 0") == "EINVAL"
    v.cpu.mem_map(0x82000000, 0x2000)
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
    print("ARM keypad light: original LCD ABI, bounded ADI, all safe levels, "
          "verified writes, stale reply, timeout and isolation OK (modeled registers)")
finally:
    v.close()
