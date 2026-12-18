"""Exercise the native client, bridge mux and actual ARM slave endpoints."""
import os
from pathlib import Path
import pty
import select
import signal
import socket
import subprocess
import sys
import tempfile
import termios
import time

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "tools"))
from arm import Vita
from bridge import wire_reply
from term_sessions import Terminals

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

prompt = b"vita:/tmp$ "
assert rpc("@pty 00180050") == "OK"
assert rpc("pwd") == "EBUSY: pty"
assert rpc("@iozz") == "EINVAL"
assert send(until=prompt) == prompt
assert b"24 80" in send(b"stty size\r", prompt)
assert rpc("@pty 00100028") == "OK"
assert b"16 40" in send(b"\033[A\r", prompt)
assert b"/tmp\r\n" in send(b"pw\t\r", prompt)
assert b"/tmp\r\n" in send(b"pd\033[Dw\r", prompt)
assert b"1 2 8" in send(b"echo one two | wc\r", prompt)
assert b"5\r\n" in send(b"echo ping | grep pin | wc -c\r", prompt)
assert b"a|b" in send(b"echo 'a|b' | cat\r", prompt)
assert b"ENOENT" in send(b"cat | unknown\r", prompt)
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
assert b"top " in send(b"top\r")
v.call("schedule", 1200)
assert b"top 1200 ms" in send()
send(b"\3", prompt)
send(b"ping\r")
ticket, kind = v.command("@poll").split()
assert kind.startswith("ping") or kind.startswith("echo"), kind
assert v.command(wire_reply(ticket, "pong")) == "OK"
assert b"pong" in send()
v.call("schedule", 2500)
assert v.command("@poll")
send(b"\3", prompt)
send(b"stty raw\r", prompt)
send(b"cat\n")
payload = bytes(range(256))*6
assert send(payload, payload) == payload
assert rpc("@close") == "OK"

now = 3000
def keys(events):
    global now
    for key in events:
        if key: v.events.append(key)
        now += 50
        v.call("schedule", now)
    return [s for _,_,s,_ in v.lines]
assert ">" in keys([*map(lambda c: 256+ord(c), "cat"), 13, -13, 0])
assert "x" in keys([256+ord("x"), 13, -13, 0, 0])
assert "$" in keys([0x104, 0, 0])

with tempfile.TemporaryDirectory() as home, socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener:
    path = Path(home) / ".local/state/pios/console.sock"
    path.parent.mkdir(parents=True)
    listener.bind(str(path))
    listener.listen(4)
    listener.setblocking(False)
    mux = Terminals(listener)
    master, slave = pty.openpty()
    original = termios.tcgetattr(slave)
    child = subprocess.Popen([root / "build/vita"], env=dict(os.environ, HOME=home),
                             stdin=slave, stdout=slave, stderr=slave)
    def pump(marker):
        result = b""
        deadline = time.monotonic() + 6
        while marker not in result and time.monotonic() < deadline:
            mux.poll(v.command, .01)
            if select.select([master], [], [], 0)[0]:
                result += os.read(master, 8192)
        assert marker in result, (marker, result)
    try:
        pump(prompt)
        termios.tcsetwinsize(slave, (34, 98))
        child.send_signal(signal.SIGWINCH)
        os.write(master, b"stty size\r")
        pump(b"34 98")
        os.write(master, b"cat\r")
        pump(b"cat\r\n")
        os.write(master, b"native\r")
        pump(b"native\r\nnative\r\n")
        os.write(master, b"\4")
        pump(prompt)
        os.write(master, b"exit\r")
        deadline = time.monotonic()+5
        while child.poll() is None and time.monotonic() < deadline:
            mux.poll(v.command, .01)
        assert child.wait(timeout=1) == 0
        assert termios.tcgetattr(slave) == original
    finally:
        if child.poll() is None: child.kill()
        child.wait()
        os.close(master)
        os.close(slave)
        mux.clear()
v.close()
print("ARM PTY, native Linux terminal, signals, pipelines, raw bytes and keypad stdin OK")
