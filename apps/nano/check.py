"""Run the standalone editor on ARM with a disposable FAT card."""
from pathlib import Path
import subprocess
import os
import tempfile
from pyfatfs.PyFatFS import PyFatFS
from arm import Vita

tmp = tempfile.TemporaryDirectory()
card = Path(tmp.name)/"sd.img"
subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
large = b"0123456789abcdef\n" * 4200
with PyFatFS(str(card)) as fs:
    fs.writebytes("/nano", Path("build/nano.elf").read_bytes())
    fs.writebytes("/keytap.elf", Path("build/keytap.elf").read_bytes())
    fs.writebytes("/big",large)
    fs.writebytes("/note", b"two\n")
    fs.writebytes("/locked", b"keep")
    fs.writebytes("/locked.bak", b"prior")
v = Vita(card, block_clock=True, build=os.environ.get("PIOS_TEST_BUILD", "build"))
sid = v.command("@open").split()[1]
def rpc(line):
    return v.command("@s" + sid + ":" + line)

def send(data=b"", until=None):
    received = bytearray()
    for _ in range(3000):
        reply = rpc("@io" + data[:54].hex())
        assert reply[0] in "+-", reply
        ack = int(reply[1:3], 16)
        assert ack <= min(54, len(data))
        data = data[ack:]
        received.extend(bytes.fromhex(reply[3:]))
        if not data and (reply.startswith("-") or (until in received if until else len(reply) < 207)):
            return bytes(received)
    raise AssertionError((data, received[-180:]))

assert rpc("@pty 000a001a") == "OK"
send(until=b"$ ")
def launch(path):
    out = send(b"/sd/nano /sd/" + path + b"\r", b"^O Write")
    assert b"^O Write" in out, out[-250:]
launch(b"big")
send(b"X")
send(b"\033[1;5F")
send(b"Y")
send(b"\x0f")
out = send(b"\r", b"Saved")
send(b"\x18", b"$ ")
print("ARM large file saved", flush=True)
launch(b"note")
send(b"one\r\033[B\033[A\033[C")
assert b"File: " in send(b"\x0f")
assert b"Saved" in send(b"\r")
send(b"\x18", b"$ ")
launch(b"locked")
send(b"X\x0f")
assert b"Cannot create .bak" in send(b"\r")
send(b"\x18n", b"$ ")
assert b"one\r\ntwo" in send(b"cat /sd/note\r", b"$ ")
assert b"keep" in send(b"cat /sd/locked\r", b"$ ")
assert b"prior" in send(b"cat /sd/locked.bak\r", b"$ ")
now = 0
def press(code=0):
    global now
    if code:
        v.events.append(code)
    for _ in range(10):
        now += 12
        v.call("schedule", now)

for c in "/sd/nano /sd/mobile":
    press(256 + ord(c))
press(13);press(-13)
press()
assert any(v.cpu.mem_read(v.addr["fb_owner"], 4)), v.lines
for k in ("#", "2", "2", "#", "2", "2", "#", "2"):
    press(ord(k) if isinstance(k,str) else k)
    press(-ord(k) if isinstance(k,str) else -k)
send(b'/sd/keytap.elf text "AI text"\r',b"$ ")
for k in (8,13,9):
    press(k);press(-k)
press()
assert not any(v.cpu.mem_read(v.addr["fb_owner"], 4))
assert b"B22aAI text" in send(b"cat /sd/mobile\r", b"$ ")
v.close()
with PyFatFS(str(card)) as fs:
    result = fs.readbytes("/" + next(n for n in fs.listdir("/") if n.lower() == "big"))
    assert result == b"X" + large + b"Y", (len(result),result[:10],result[-10:])
    assert not any(n.lower().startswith(".nano-") for n in fs.listdir("/"))
print("ARM editor: save, backup conflict, discard and PTY restore OK")
