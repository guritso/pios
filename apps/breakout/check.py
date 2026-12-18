"""Install the real ELF and drive framebuffer/input through ARM emulation."""
from pathlib import Path
from arm import Vita
from packages import packet_stream
from tty_wire import foreground_id

v = Vita()
cmd = v.command
ticket = foreground_id(cmd("pkg -S breakout"))
assert cmd("@pkgpoll") == ticket + " pkg:install:breakout"
for packet in packet_stream(ticket, Path("build/breakout.elf").read_bytes()):
    assert cmd(packet) == "OK"
assert cmd("@wait " + ticket) == "done\ninstalled /bin/breakout"
assert cmd("breakout") == "breakout: DISPLAY is unset"
job = foreground_id(cmd("DISPLAY=:0 breakout"))
assert job
now = 0
def step(ms, *keys):
    global now
    v.events.extend(keys)
    for _ in range(ms // 10):
        now += 10
        v.call("schedule", now)

def pixel(x, y):
    i = 2 * (128*x + 127-y)
    return int.from_bytes(v.pixels()[i:i+2], "little")

def capture():
    buf = v.pixels()
    return tuple(tuple(int.from_bytes(buf[2*(128*x+127-y):2*(128*x+128-y)],"little")
                       for x in range(160)) for y in range(128))

step(120)
initial = capture()
# The title and control legends must stay off the playfield. Only the compact
# HUD at y=3..7 and the stage are visible on the first frame.
assert len(set(initial[5][48:123])) == 1
assert len(set(initial[127][5:155])) == 1
assert pixel(80,115) == 0xef9f
step(120, ord('4'), -ord('4'))
assert pixel(72,115) == 0xef9f
step(120, -ord('4'), 7)
assert pixel(80,115) == 0xef9f
step(120, 13)
assert capture() != initial
step(1000)
assert any(pixel(x, y) != initial[y][x] for y in range(16, 69) for x in range(6, 154)), "no brick hit"
# Park the paddle against the wall. The uncontrolled ball eventually misses.
step(3500, ord('4'))
step(120, -ord('4'))
assert pixel(137,5) != initial[5][137], "no life lost"
step(120, 9)
assert cmd("@wait " + job).startswith("done")
assert cmd("pwd") == "/tmp"
assert not any(v.cpu.mem_read(v.addr["fb_owner"], 4))
job = foreground_id(cmd("DISPLAY=:0 breakout --auto"))
assert job
step(3700)
auto = capture()
assert any(auto[y][6:154] != initial[y][6:154] for y in range(16,69)), "Auto did not serve and hit bricks"
assert auto[5][137] == initial[5][137], "Auto missed its first return"
assert auto != initial
step(120, 9)
assert cmd("@wait " + job).startswith("done")

job = foreground_id(cmd("DISPLAY=:0 breakout --stress"))
assert job
step(240)
assert capture() != initial
step(120, 9)
assert cmd("@wait " + job).startswith("done")
assert cmd("pwd") == "/tmp"
assert not any(v.cpu.mem_read(v.addr["fb_owner"], 4))
job = foreground_id(cmd("DISPLAY=:0 breakout --verbose"))
assert job
step(120)
assert "opened :0" in cmd("@wait " + job)
step(120, 9)
assert "exiting" in cmd("@wait " + job)
v.close()
print("Breakout ARM: install, paddle, serve, brick hit, life lost, exit, display restoration, Auto and Stress OK")
