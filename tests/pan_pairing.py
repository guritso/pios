"""Inject pairing events into the linked ARM image. No physical radio required."""
import subprocess
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_SP

build = Path(sys.argv[1] if len(sys.argv) > 1 else "build-pan")
table = subprocess.check_output(["llvm-nm", "--defined-only", build / "arm/pios.elf"], text=True)
symbols = {name: int(addr, 16) for addr, _, name in (line.split(maxsplit=2) for line in table.splitlines())}
cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
base = 0x14000000
cpu.mem_map(base, 4 << 20)
cpu.mem_write(base, (build / "pios.bin").read_bytes())
peer = bytes(range(1, 7))
cpu.mem_write(symbols["nap"], peer)
cpu.mem_write(symbols["hci_stack"], (base + 0x100000).to_bytes(4, "little"))
actions, screen, logs = [], [], []


def string(ptr):
    return bytes(cpu.mem_read(ptr, 64)).split(b"\0")[0]


def hook(cpu, pc, size, name):
    arg = cpu.reg_read(UC_ARM_REG_R0)
    if name == "gap_pairing_set_state_and_run":
        actions.append(cpu.reg_read(UC_ARM_REG_R1))
    elif name == "output":
        screen.append(string(arg))
    elif name == "klog":
        logs.append(string(cpu.reg_read(UC_ARM_REG_R2)))
    cpu.reg_write(UC_ARM_REG_R0, 0)
    cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))


for name in ("sys_timer_ms", "gap_pairing_set_state_and_run", "klog", "output"):
    addr = symbols[name]
    cpu.hook_add(UC_HOOK_CODE, hook, name, addr, addr)


def event(code, data):
    ptr, stop = base + 0x200000, base + 0x300000
    cpu.mem_write(ptr, bytes((code, len(data))) + data)
    for reg, value in ((UC_ARM_REG_R0, 4), (UC_ARM_REG_R1, 0), (UC_ARM_REG_R2, ptr),
                       (UC_ARM_REG_R3, len(data)+2), (UC_ARM_REG_SP, stop - 16),
                       (UC_ARM_REG_LR, stop | 1)):
        cpu.reg_write(reg, value)
    cpu.emu_start(symbols["event"] | 1, stop, count=500000)
    assert cpu.reg_read(UC_ARM_REG_PC) == stop


event(0x16, peer)
event(0x33, peer + bytes(4))
assert actions == [2, 6] and not screen
event(0x16, peer[::-1])
pin = string(symbols["legacy_pin"])
assert pin.isdigit() and len(pin) == 6 and screen[-1].endswith(pin)
assert all(pin not in line for line in logs)
event(0x33, peer[::-1] + bytes(4))
assert actions[-2:] == [1, 5] and b"accept" in screen[-1]
event(0xe1, bytes(2) + peer[::-1] + bytes([5]))
event(0x06, bytes([5, 1, 0]))
assert string(symbols["last_error"]) == b"BT pairing 0x05"
assert int.from_bytes(cpu.mem_read(symbols["backoff_ms"], 4), "little") == 20000
print("ARM pairing prompts, peer filtering, log redaction and failure handling passed")
cpu.mem_write(symbols["failed_this_attempt"], bytes(4))
cpu.mem_write(symbols["connecting"], bytes([1, 0, 0, 0]))
screen_before=list(screen)
event(0xc3, bytes(13))
assert not any(cpu.mem_read(symbols["connecting"], 4))
assert string(symbols["last_error"]) == b"BT NAP timeout"
assert logs[-1] == b"NAP timeout" and screen == screen_before

cpu.mem_write(symbols["scanning"], b"\x01")
name = b"Redmi\x1b"
data = bytearray(25)
data[:6] = peer[::-1]
data[12:14] = bytes([1, 211])
data[23:25] = bytes([1, len(name)])
for _ in range(2):
    event(0xdc, bytes(data) + name)
assert cpu.mem_read(symbols["peer_count"], 4) == bytes([1, 0, 0, 0])
assert b"Redmi?\0" in cpu.mem_read(symbols["peers"], 40)
for i in range(30):
    data[0] = i + 10
    event(0xdc, bytes(data) + name)
event(0xdd, bytes(1))
assert logs[-1] == b"BT 24+ found: bt list" and screen == screen_before, logs
print("ARM discovery deduplication, sanitization and capacity passed")

# A rejected Inquiry command has no subsequent GAP completion.
cpu.mem_write(symbols["scanning"], b"\x01")
event(0x0f, bytes([0x12, 1, 1, 4]))
assert logs[-1] == b"BT scan rejected 0x12" and screen == screen_before
assert not cpu.mem_read(symbols["scanning"], 1)[0]

def tick(now):
    stop = base + 0x300000
    cpu.reg_write(UC_ARM_REG_R0, now & 0xffffffff)
    cpu.reg_write(UC_ARM_REG_SP, stop - 16)
    cpu.reg_write(UC_ARM_REG_LR, stop | 1)
    cpu.emu_start(symbols["scan_tick"] | 1, stop, count=500000)
    assert cpu.reg_read(UC_ARM_REG_PC) == stop

cancel = []
def cancel_hook(cpu, pc, size, user):
    cancel.append(pc)
    cpu.reg_write(UC_ARM_REG_R0, 0)
    cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

addr = symbols["gap_inquiry_stop"]
cpu.hook_add(UC_HOOK_CODE, cancel_hook, None, addr, addr)
start = 0xfffffe00
for accepted in (False, True):
    cpu.mem_write(symbols["scanning"], b"\x01")
    cpu.mem_write(symbols["scan_started"], start.to_bytes(4, "little"))
    if accepted:
        event(0x0f, bytes([0, 1, 1, 4]))
    tick(start + 10999)
    assert cpu.mem_read(symbols["scanning"], 1)[0]
    tick(start + 11000)
    assert not cpu.mem_read(symbols["scanning"], 1)[0]
    event(0xdd, b"\0")
    expected=b"BT scan timeout" if accepted else b"BT scan no HCI status"
    assert expected in logs and string(symbols["scan_result"])==expected and screen==screen_before
assert len(cancel) == 2
print("ARM inquiry rejection, timeout, timer wrap and late completion passed")

# Distinguish active PAN from a transient refusal while disconnected.
def flag(name, value):
    cpu.mem_write(symbols[name], bytes([value]))

flag("connected", 1)
flag("scanning", 1)
event(0x0f, bytes([12, 1, 1, 4]))
assert b"bt disconnect" in logs[-1] and screen == screen_before
flag("connected", 0)
flag("working", 1)
flag("scanning", 1)
flag("scan_accepted", 0)
event(0x0f, bytes([12, 1, 1, 4]))
assert logs[-1] == b"0x0c retry basic", logs
modes = []
def mode_hook(cpu, pc, size, name):
    if name == "hci_send_cmd":
        assert cpu.reg_read(UC_ARM_REG_R0) == symbols["hci_write_inquiry_mode"]
        modes.append(cpu.reg_read(UC_ARM_REG_R1))
    cpu.reg_write(UC_ARM_REG_R0, int(name != "hci_send_cmd"))
    cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

for name in ("hci_send_cmd", "hci_can_send_command_packet_now"):
    addr = symbols[name]
    cpu.hook_add(UC_HOOK_CODE, mode_hook, name, addr, addr)
due = int.from_bytes(cpu.mem_read(symbols["scan_retry_at"], 4), "little")
cpu.mem_write(symbols["scan_started"], ((due-750) & 0xffffffff).to_bytes(4, "little"))
tick(due - 1)
assert not modes
tick(due)
assert modes == [0], modes
event(0x0e, bytes([1, 0x45, 0x0c, 0]))
assert logs[-1] == b"basic mode enabled"
# Simulate the second Inquiry reaching the controller.
flag("scan_phase", 0)
event(0x0f, bytes([12, 1, 1, 4]))
assert logs[-1] == b"BT scan rejected 0x0c" and screen == screen_before
tick(due + 10)
assert modes == [0, 2]
print("ARM 0x0c online guidance, retry delay, basic mode and EIR restoration passed")

# HCI Disconnection Complete reports the controller reason, not BNEP state.
event(0x05, bytes([0, 42, 0, 8]))
assert b"handle=42 reason=0x08" in logs[-1], logs[-1]

# sys_timer_ms is stubbed to zero, so these attempts span clock wrap.
for code, elapsed, auth, remaining in (
    (4, 15364, 0, 4636), (4, 21000, 0, 0), (4, 0, 0, 20000),
    (4, 15364, 1, 20000), (5, 15364, 0, 20000),
):
    for name, value in (("connecting", 1), ("failed_this_attempt", 0), ("auth_failed", auth),
                        ("backoff_ms", 10000), ("attempt_started", -elapsed)):
        cpu.mem_write(symbols[name], (value & 0xffffffff).to_bytes(4, "little"))
    event(0xc1, bytes([code]) + bytes(12))
    assert int.from_bytes(cpu.mem_read(symbols["retry"], 4), "little") == remaining
    assert int.from_bytes(cpu.mem_read(symbols["backoff_ms"], 4), "little") == 20000
print("ARM NAP page timeout, clock wrap, refusal and authentication backoff passed")

# Layout of the leading 32-bit fields in net/pan/radio.h. Exercise
# actual BTstack command descriptors and the ARM event parser together.
from struct import pack
sample = symbols["link_sample"]
cpu.mem_write(symbols["connected"], pack("<I", 1))
cpu.mem_write(sample, pack("<7I", 50, 0, 1, 0, 0, 0, 0))
event(0x38, pack("<HH", 50, 8192))
assert logs[-1] == b"slots=8192", logs[-1]
for opcode, data in ((0x0c36, b"\x00\x20"), (0x1405, b"\xf8"),
                     (0x1403, b"\xdc"), (0x1401, b"\x01\x01")):
    cpu.mem_write(sample + 24, pack("<I", 1))
    event(0x0e, pack("<BHBH", 1, opcode, 0, 50) + data)
assert logs[-1] == b"slots=8192 rssi=-8 quality=220 failed=257", logs[-1]
print("ARM link diagnostics and supervision change event passed")

event(0x14, pack("<BHBH", 0, 50, 2, 800))
assert logs[-1] == b"handle=50 status=0x00 mode=2 slots=800"
count = len(logs)
event(0x14, bytes(5))
assert len(logs) == count
event(0x14, pack("<BHBH", 12, 50, 0, 0))
assert logs[-1] == b"handle=50 status=0x0c mode=0 slots=0"
print("ARM link mode, failed transition and truncated event passed")
