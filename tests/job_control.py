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
v.close()
