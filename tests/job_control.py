"""Run the actual USR shell, child processes and descriptor table on ARM."""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from tty_wire import foreground_id

v = Vita()
cmd = v.command
def expect(line, expected):
    actual = cmd(line)
    assert actual == expected, (line, actual, expected)

expect("echo abc >f", "")
expect("echo xyz >>f", "")
expect("cat <f", "abcxyz")
expect("cat </dev/null", "")
expect("badcmd >errors 2>&1", "")
expect("cat errors", "ENOENT: help")
expect("badcmd 2>&1 >/dev/null", "ENOENT: help")
expect("echo 'a>b'", "a>b")
expect("echo test >/missing/dir/a", "ENOENT")
expect("pwd", "/tmp")
assert cmd("echo bg &").startswith("[1] ")
expect("@drain", "6267")
expect("echo 'a&b'", "a&b")
assert "Done echo" in cmd("jobs")
assert cmd("cat &").startswith("[2] ")
assert "Stopped cat" in cmd("jobs")
expect("bg %2", "")
assert "Stopped cat" in cmd("jobs")
ticket = foreground_id(cmd("fg %2"))
assert ticket
stopped = cmd("@stop " + ticket)
assert "Stopped" in stopped, stopped
ticket = foreground_id(cmd("fg %2"))
assert ticket
assert cmd("@intr " + ticket).startswith("done")
expect("pwd", "/tmp")
expect("nohup env X=ok echo hello", "")
expect("cat nohup.out", "hello")
expect("nohup env echo hello >/dev/null 2>&1", "")
pid = cmd("get example &").split()[1]
ticket = foreground_id(cmd("wait " + pid))
assert ticket
expect("@intr " + ticket, "done\nEINTR")
assert "Running get" in cmd("jobs")
expect("kill " + pid, "")
expect("wait " + pid, "")
assert " get" not in cmd("procs")
sid = cmd("@open").split()[1]
def remote(line):
    return cmd(f"@s{sid}:" + line)
assert remote("get example &").startswith("[1] ")
assert remote("nohup get example >/dev/null 2>&1 &").startswith("[2] ")
assert remote("get example &").startswith("[3] ")
assert remote("disown %3") == ""
assert remote("@close") == "OK"
survivors = [line for line in cmd("procs").splitlines() if line.endswith(" get")]
assert len(survivors) == 2 and all(s.split()[1] == "0" for s in survivors), survivors
v.close()
