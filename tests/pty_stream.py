"""Exercise byte streams, terminal lifecycles and actual ARM slave endpoints."""
from pathlib import Path
import sys
from unicorn import UC_HOOK_CODE, UC_HOOK_INTR
from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_R7

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "tools"))
from arm import Vita
from bridge import wire_reply

v = Vita()
sid = v.command("@open").split()[1]
def rpc(line):
    return v.command("@s" + sid + ":" + line)

def send(data=b"", until=None):
    received = bytearray()
    for _ in range(150):
        reply = rpc("@io" + data[:54].hex())
        assert reply[0] in "+-", reply
        ack = int(reply[1:3], 16)
        assert ack <= min(54, len(data))
        data = data[ack:]
        received.extend(bytes.fromhex(reply[3:]))
        if not data and (reply.startswith("-") or (until in received if until else len(reply) < 207)):
            return bytes(received)
    raise AssertionError((data, received[-180:]))

prompt = b"/tmp $ "
assert rpc("@pty 00180050") == "OK"
assert rpc("pwd") == "EBUSY: pty"
assert rpc("@iozz") == "EINVAL"
assert send(until=prompt) == prompt
assert send(b"cd /\r", b"/ $ ") == b"cd /\r\n/ $ "
assert send(b"export HOME=/tmp\r", b"/ $ ").endswith(b"/ $ ")
assert send(b"cd\r", b"~ $ ") == b"cd\r\n~ $ "
assert send(b"export HOME=/root\r", prompt).endswith(prompt)
assert send(b"cd /tmp\r", prompt) == b"cd /tmp\r\n/tmp $ "
assert send(b"mkdir empty\r", prompt) == b"mkdir empty\r\n/tmp $ "
assert send(b"ls empty\r", prompt) == b"ls empty\r\n..\r\n/tmp $ "
assert b"\r\n0\r\n" in send(b"ls empty | wc -l\r", prompt)
assert send(b"ls --all empty\r", prompt) == b"ls --all empty\r\n/tmp $ "
assert send(b"touch empty/f\r", prompt) == b"touch empty/f\r\n/tmp $ "
assert send(b"ls empty\r", prompt) == b"ls empty\r\nf\r\n/tmp $ "
assert send(b"rm empty/f\r", prompt) == b"rm empty/f\r\n/tmp $ "
assert send(b"rmdir empty\r", prompt) == b"rmdir empty\r\n/tmp $ "
assert b"ENOENT" in send(b"ls empty\r", prompt)
assert b"\x1b[2J\x1b[3J\x1b[H" in send(b"clear\r", prompt)
assert b"24 80" in send(b"stty size\r", prompt)
assert rpc("@pty 00100028") == "OK"
assert b"16 40" in send(b"\033[A\r", prompt)
# The PTY is byte-streamed; long lines need not fit in one legacy packet.
longline = b"echo " + b"a" * 120 + b" " + b"b" * 120
assert longline[5:] + b"\r\n" in send(longline + b"\r", prompt)
# Ignore a whole over-limit command and never run its valid prefix.
prefix = b"touch /tmp/unsafe-prefix"
oversized = prefix + b" " * (511 - len(prefix)) + b"x"
assert b"E2BIG: command too long; not executed" in send(oversized + b"\r", prompt)
assert b"ENOENT" in send(b"cat /tmp/unsafe-prefix\r", prompt)
assert b"E2BIG" not in send(b"echo " + b" " * 505 + b"x\r", prompt) # exactly 511
send(b"cat > /tmp/overflow-script\r")
send(oversized + b"\r" + b"echo after-overflow\r")
send(b"\x04", prompt)
script = send(b"cat /tmp/overflow-script | sh\r", prompt)
assert b"E2BIG: command too long; not executed" in script and b"after-overflow" in script, script
assert b"ENOENT" in send(b"cat /tmp/unsafe-prefix\r", prompt)
assert b"/tmp\r\n" in send(b"pw\t\r", prompt)
assert b"/tmp\r\n" in send(b"pd\033[Dw\r", prompt)
assert b"1 2 8" in send(b"echo one two | wc\r", prompt)
assert b"5\r\n" in send(b"echo ping | grep pin | wc -c\r", prompt)
assert b"a|b" in send(b"echo 'a|b' | cat\r", prompt)
assert b"unknown: command not found" in send(b"cat | unknown\r", prompt)
assert b"\r\n127\r\n" in send(b"echo $?\r", prompt)
assert b"\r\n/tmp\r\n" in send(b"pwd\r", prompt)
send(b"cat /bin/sh | wc -c\r", prompt)
size = int(send(b"cat /bin/sh | wc -c\r", prompt).splitlines()[1])
assert size > 4096
assert b"\r\n" + str(size).encode() + b"\r\n" in send(b"cat /bin/sh | cat | wc -c\r", prompt)
assert b"\r\n" in send(b"cat /bin/sh | head -1 | wc -c\r", prompt)
send(b"cat > note\r")
send(b"one\ntwo\nthree\n")
send(b"\4", prompt)
assert b"\r\ntwo\r\n" in send(b"head -n 2 note | tail -1\r", prompt)
send(b"cat | grep hello\r")
assert b"hello\r\nhello\r\n" in send(b"hello\r")
assert b"Stopped" in send(b"\032", prompt)
assert b"Stopped cat" in send(b"jobs\r", prompt)
send(b"fg %1\r")
send(b"\3", prompt)
assert " cat" not in v.command("procs")
# Interrupt the shell just after spawnve, before it can give top the PTY.
spawned = preempted = False
def watch_spawn(cpu, number, _):
    global spawned
    if number == 2 and cpu.reg_read(UC_ARM_REG_R7) == 45:  # SYS_SPAWNVE
        spawned = True
def preempt_shell(cpu, _addr, _size, _):
    global preempted
    if spawned and not preempted and cpu.reg_read(UC_ARM_REG_CPSR) & 0x9f == 0x10:
        preempted = True
        cpu.mem_write(0x8100000C, (5).to_bytes(4, "little"))
        v.on_intr(cpu, 5, None)
irq = v.cpu.hook_add(UC_HOOK_INTR, watch_spawn)
user = v.cpu.hook_add(UC_HOOK_CODE, preempt_shell, None, 0x400000, 0x4fffff)
try:
    frame = send(b"top\r", b"PPID")
finally:
    v.cpu.hook_del(user)
    v.cpu.hook_del(irq)
assert preempted, "foreground handoff test never interrupted the shell"
enter = b"\x1b[?1049h\x1b[?25l"
leave = b"\x1b[?1049l\x1b[?25h"
assert frame.count(enter) == 1 and frame.index(enter) < frame.index(b"\x1b[2J"), frame
assert b"top " in frame and b"PPID" in frame, frame
v.call("schedule", 1200)
delta = send()
assert b"top 1200 ms" in delta and b"\x1b[2J" not in delta and b"PPID" not in delta, delta
assert b"\x1b[?25" not in delta, delta
stopped = send(b"\032", prompt)
assert leave in stopped and stopped.index(leave) < stopped.index(prompt), stopped
resumed = send(b"fg\r")
v.call("schedule", 2400)
resumed += send()
assert enter in resumed and b"PPID" in resumed, resumed
closed = send(b"q", prompt)
assert closed.count(leave) == 1 and closed.index(leave) < closed.index(prompt), closed
assert b"q" not in closed and b"top" not in closed, closed
assert b"/tmp\r\n" in send(b"pwd\r", prompt)
# An interactive shell may echo the line one transport poll before top has
# been scheduled. Wait for the actual mode transition, not only its echo.
assert enter in send(b"top\r", enter)
assert leave in send(b"\3", prompt)
batch = send(b"top | head -1\r", prompt)
assert b"top " in batch and b"\x1b[?25" not in batch, batch
send(b"ping\r")
ticket, kind = v.command("@poll").split()
assert kind.startswith("ping") or kind.startswith("echo"), kind
assert v.command(wire_reply(ticket, "pong")) == "OK"
assert b"pong" in send()
v.call("schedule", 3700)
assert v.command("@poll")
send(b"\3", prompt)
send(b"stty raw\r", prompt)
send(b"cat\n")
payload = bytes(range(256))*6
assert send(payload, payload) == payload
assert rpc("@close") == "OK"

now = 4500
def keys(events):
    global now
    for key in events:
        if key: v.events.append(key)
        now += 50
        v.call("schedule", now)
    return [s for _,_,s,_ in v.lines]
assert "> " in keys([*map(lambda c: 256+ord(c), "cat"), 13, -13, 0])
assert "x" in keys([256+ord("x"), 13, -13, 0, 0])
assert any(row.endswith(" $ ") for row in keys([0x104, 0, 0]))

v.close()
print("ARM PTY, signals, pipelines, raw bytes and keypad stdin OK")
