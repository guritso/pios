"""ARM shell and FAT policy on RAM and a disposable FAT16 microSD."""
from pathlib import Path
import subprocess
import tempfile
from arm import Vita
from tty_wire import foreground_id

def exercise(v, sd=False):
    def expect(command, expected):
        reply = v.command(command)
        ticket = foreground_id(reply)
        if ticket:
            for _ in range(64):
                reply = v.command("@wait " + ticket)
                if reply.startswith("done\n"):
                    reply = reply[5:]
                    break
                assert reply == "pending", (command, reply)
            else:
                raise AssertionError(("timeout", command))
        actual = reply.strip()
        assert actual == expected, (command, actual, expected)

    a = "setpriv --reuid 1000 --regid 20 "
    b = "setpriv --reuid 1001 --regid 20 "
    c = "setpriv --reuid 1002 --regid 21 "
    expect("id", "uid=0 gid=0")
    expect(a+"id", "uid=1000 gid=20")
    expect(a+"env id -g", "20")
    for directory in ("u", "u/1000", "g", "g/20"):
        expect("mkdir "+directory, "OK")
    expect(a+"write u/1000/test private", "OK")
    expect(a+"cat u/1000/test", "private")
    for path in ("u/1000/test","U/1000/test","g/20/../../u/1000/test",
                 "/sd/etc/vita.key","/root/.ssh/authorized_keys","/stock/test"):
        expect(b+"cat "+path, "EACCES")
    if sd:
        raw = "/sd/PIOS-TMP/T0000000/u/1000/test"
        expect("cat "+raw, "private")
        expect(a+"cat "+raw, "EACCES")
        expect(b+"cat "+raw, "EACCES")
        expect(b+"rm "+raw, "EACCES")
        expect(a+"cat u/1000/test", "private")
    expect(a+"write g/20/msg shared", "OK")
    expect(b+"cat g/20/msg", "shared")
    expect(c+"cat g/20/msg", "EACCES")
    expect(c+"rm g/20/msg", "EACCES")
    expect(b+"mv g/20/msg u/1000/test2", "EACCES")
    expect(b+"rm g/20/msg", "OK")
    expect(a+"rm u/1000/test", "OK")
    expect(a+"rmdir u/1000", "EACCES")
    expect("id", "uid=0 gid=0")

v = Vita()
try:
    exercise(v)
finally:
    v.close()

with tempfile.TemporaryDirectory() as folder:
    card = Path(folder) / "test.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
    v = Vita(card, auto_tmp=True)
    try:
        assert "/tmp FAT16 (/sd/PIOS-TMP/T0000000)" in v.command("mount")
        exercise(v, sd=True)
    finally:
        v.close()
print("ARM credentials, exec, shared groups, private user files and path checks passed")
