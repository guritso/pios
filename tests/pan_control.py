"""Exercise the tty1 applet and syscall with a simulated idle controller."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita

v = Vita(build="build-pan-test")


def local(line):
    v.cpu.mem_write(v.buffer, line.encode() + bytes(1))
    v.call("shell_service", 0, v.buffer, v.buffer + 256)
    return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(bytes(1))[0].decode()


def set_word(name, value):
    v.cpu.mem_write(v.addr[name], value.to_bytes(4, "little"))


assert not {"remoted", "remote_enqueue", "remote_init", "remote_direct", "remote_send",
            "channel_request", "channel_poll", "channel_incident"} & v.addr.keys()
v.call("schedule", 1)
assert "remoted" not in local("ps") and "copy" in local("ps")
assert local("dmesg -b") == "ENOSYS"
assert local("display") == "pio\n"
assert local("display stats").startswith("pio frames ")
assert local("bt cm4").startswith("CM4 link=0")
assert local("bt list") == "No devices. Use bt scan"
assert local("bt scan").startswith("ENETDOWN")
set_word("working", 1)
set_word("connected", 1)
assert "bt disconnect" in local("bt scan")
assert not any(v.cpu.mem_read(v.addr["pending_op"], 4))
set_word("connected", 0)
assert local("bt scan").startswith("Scanning")
assert local("bt scan").startswith("EBUSY")
assert local("bt scan stop") == "Scan stopped"
assert local("bt scan").startswith("Scanning")
set_word("pending_op", 0)
set_word("scanning", 1)
assert local("bt scan stop") == "Stopping scan"
set_word("scanning", 0)
set_word("pending_op", 0)
set_word("peer_count", 1)
v.cpu.mem_write(v.addr["peers"], bytes(range(1, 7)) + b"Redmi\0")
assert "01:02:03:04:05:06" in local("bt list"), local("bt list")
assert "Redmi" in local("bt list")
assert local("bt pair 2").startswith("ENOENT")
for cmd in ("pair 1", "connect 1", "disconnect", "forget"):
    assert local("bt " + cmd) == "Requested", cmd
    assert local("bt scan").startswith("EBUSY")
    set_word("pending_op", 0)
print("ARM tty1 Bluetooth applet and queued control requests passed")

# Keep the actual ARM service manager, applet and SVC. Replace only the
# state and power callbacks because the virtual NIC has no HCI transport.
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_PC, UC_ARM_REG_LR

off, starting, active, stopping = range(4)
state = off
requests = []

def hardware(cpu, pc, size, name):
    global state
    if name == "bluetooth_power":
        on = cpu.reg_read(UC_ARM_REG_R0)
        requests.append(on)
        state = starting if on else stopping
        result = 1
    else:
        result = state
    cpu.reg_write(UC_ARM_REG_R0, result)
    cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

for symbol in ("bluetooth_state", "bluetooth_power"):
    addr = v.addr[symbol]
    v.cpu.hook_add(UC_HOOK_CODE, hardware, symbol, addr, addr)
v.call("service_register", v.addr["bluetooth_service"])
v.call("services_poll")
assert state == starting and requests == [1]
state = active
v.call("services_poll")
assert local("service --status-all") == "bluetooth active"
assert local("bt off") == "bluetooth stopping"
v.call("services_poll")
assert state == stopping
assert local("bt on").startswith("EBUSY")
state = off
v.call("services_poll")
assert local("service bluetooth status") == "bluetooth inactive"
assert local("bt on") == "bluetooth starting"
v.call("services_poll")
state = active
v.call("services_poll")
assert local("service bluetooth restart") == "bluetooth restarting"
v.call("services_poll")
v.call("services_poll")
assert requests == [1, 0, 1, 0]
state = off
v.call("services_poll")
assert requests == [1, 0, 1, 0, 1]
set_word("uptime_ms", 16000)
v.call("services_poll")
assert local("service bluetooth status") == "bluetooth failed"
print("ARM Bluetooth service start, stop, restart ordering and timeout passed")
