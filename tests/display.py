"""Drive the packaged ARM display app through the foreground protocol."""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from packages import packet_stream
from tty_wire import foreground_id

v = Vita()
cmd = v.command
assert cmd("ls /dev").split() == ["fb0", "input0", "null"]
ticket = foreground_id(cmd("pkg -S sky"))
assert cmd("@pkgpoll") == ticket + " pkg:install:sky"
for packet in packet_stream(ticket, Path("build/sky.elf").read_bytes()):
    assert cmd(packet) == "OK"
assert cmd("@wait " + ticket) == "done\ninstalled /bin/sky"
sid = cmd("@open").split()[1]
assert cmd("echo $DISPLAY") == ""
assert cmd("sky") == "sky: DISPLAY is unset"
assert cmd("DISPLAY=:1 sky") == "sky: unknown display"
job = foreground_id(cmd("DISPLAY=:0 sky"))
assert job
assert cmd("pwd") == "EBUSY: foreground"
now = 0

def step(key=0):
    global now
    if key:
        v.events.append(key)
    for _ in range(12):
        now += 10
        v.call("schedule", now)

def pixel(x, y):
    i = 2 * (128 * x + 127 - y)
    return int.from_bytes(v.pixels()[i:i+2], "little")

step()
assert pixel(107, 52) == 0xffb0
assert "sky: opened :0" in cmd("@wait " + job)
assert "Stopped" in cmd("@stop " + job)
step()
assert "Stopped sky" in cmd("jobs")
job = foreground_id(cmd("fg %1"))
assert job
step()
assert pixel(107, 52) == 0xffb0
assert cmd(f"@s{sid}:sky") == "sky: DISPLAY is unset"
assert cmd(f"@s{sid}:DISPLAY=:0 sky") == "EBUSY"
assert cmd(f"@s{sid}:pwd") == "/tmp"
step(4)
assert pixel(107, 52) != 0xffb0
assert "sky: sun y=32" in cmd("@wait " + job)
step(13)
assert cmd("@wait " + job).startswith("done")
assert v.lines
assert cmd("echo $DISPLAY") == ""
assert cmd("export DISPLAY=:0") == ""
assert cmd("echo $DISPLAY") == ":0"
job = foreground_id(cmd("sky"))
step()
assert cmd("@intr " + job).startswith("done")
step()
assert v.lines and not any(v.cpu.mem_read(v.addr["fb_owner"], 4))
assert cmd("unset DISPLAY") == ""
assert cmd("sky") == "sky: DISPLAY is unset"
def local(line):
    v.cpu.mem_write(v.buffer, line.encode() + bytes(1))
    v.call("shell_service", 0, v.buffer, v.buffer + 256)
    return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(bytes(1))[0].decode()

assert local("echo $DISPLAY") == ":0"
assert local("DISPLAY= sky") == "sky: DISPLAY is unset"
assert local("echo $DISPLAY") == ":0"
assert foreground_id(local("sky"))
step()
step(0x103)
assert not any(v.cpu.mem_read(v.addr["fb_owner"], 4))
assert local("pwd") == "/tmp"
v.close()
print("ARM framebuffer, keyboard, exclusive access and console restoration OK")
