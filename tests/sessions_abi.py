"""Exercise USR environment, device ownership, output and foreground groups."""
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from packages import packet_stream
from tty_wire import foreground_id

v = Vita()
v.cpu.mem_write(v.addr["repo_source"], b"\0")
cmd = v.command
t = foreground_id(cmd("pkg -S probe"))
assert cmd("@pkgpoll") == t + " pkg:install:probe"
for packet in packet_stream(t, Path("build/probe.elf").read_bytes()):
    assert cmd(packet) == "OK"
assert cmd("@wait " + t) == "done\ninstalled /bin/probe unknown"
assert cmd('TEST=abc') == 'OK'
assert cmd('echo "$TEST" \'$TEST\'') == 'abc $TEST'
assert "TEST=" not in cmd('env')
assert cmd('export TEST') == ''
assert cmd("probe exec") == "changed"
assert cmd('echo $TEST') == 'abc'
assert cmd('TEMP="a b" env').endswith("TEMP=a b\n")
assert cmd('echo $TEMP') == ''
assert cmd('unset TEST') == ''
assert cmd('echo $TEST') == ''
job = foreground_id(cmd("probe flood"))
assert job
data = ""
for _ in range(30):
    reply = cmd("@wait " + job)
    if reply.startswith("done\n"):
        data += reply[5:]
        break
    if reply.startswith("pending\n\x1elog "):
        data += reply.split("log ", 1)[1]
assert data == "".join(chr(65+(i&15)) for i in range(803))*2+"END", len(data)
job = foreground_id(cmd("probe bytes"))
data = bytearray()
for _ in range(10):
    reply = cmd("@wait " + job)
    if reply.startswith("done\n"):
        data.extend(reply[5:].encode())
        break
    if reply.startswith("pending\n\x1ehex "):
        data.extend(bytes.fromhex(reply.split("hex ", 1)[1]))
assert data == bytes(range(256))
job = foreground_id(cmd("probe devices"))
assert job
v.events.append(4)
for i in range(1, 10): v.call("schedule", i*10)
assert cmd("@wait " + job) == "done\n4"
job = foreground_id(cmd("probe parent"))
assert job
log = cmd("@wait " + job)
assert "parent " in log and "child " in log, repr(log)
ids = log.split("log ", 1)[1].splitlines()
assert ids[0].split()[1] == ids[1].split()[1]
assert cmd("@intr " + job).startswith("done")
assert cmd("pwd") == "/tmp"
assert "probe" not in cmd("procs")
v.close()
print("ARM environment, execve, devices, streaming and group interrupt OK")
