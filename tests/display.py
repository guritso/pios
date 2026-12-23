"""Drive the ARM display app from a disposable FAT card."""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
import tempfile, subprocess
from pyfatfs.PyFatFS import PyFatFS
from tty_wire import foreground_id

tmp = tempfile.TemporaryDirectory()
card = Path(tmp.name) / "card.img"
subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
with PyFatFS(str(card)) as fs:
    fs.writebytes("/sky", Path("build/sky.elf").read_bytes())
v = Vita(card)
cmd = v.command
assert cmd("ls /dev").split() == ["fb0", "input0", "null", "overlay0", "ptmx", "wm0", "tty", "uinput"]
assert cmd("export PATH=/sd:/bin") == ""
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
assert cmd(f"@s{sid}:export PATH=/sd:/bin") == ""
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
assert local("export PATH=/sd:/bin") == ""
assert local("DISPLAY= sky") == "sky: DISPLAY is unset"
assert local("echo $DISPLAY") == ":0"
assert foreground_id(local("sky"))
step()
step(0x103)
assert not any(v.cpu.mem_read(v.addr["fb_owner"], 4))
# The disposable card is mounted; a restored local login keeps its real HOME.
assert local("pwd") == "/root"
v.close()
tmp.cleanup()
print("ARM framebuffer, keyboard, exclusive access and console restoration OK")
