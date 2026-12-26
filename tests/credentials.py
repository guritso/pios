"""ARM shell and FAT access policy on a disposable in-memory volume."""
from arm import Vita

v = Vita()
def expect(command, expected):
    actual = v.command(command).strip()
    assert actual == expected, (command, actual, expected)

try:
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
    expect(a+"write g/20/msg shared", "OK")
    expect(b+"cat g/20/msg", "shared")
    expect(c+"cat g/20/msg", "EACCES")
    expect(c+"rm g/20/msg", "EACCES")
    expect(b+"mv g/20/msg u/1000/test2", "EACCES")
    expect(b+"rm g/20/msg", "OK")
    expect(a+"rm u/1000/test", "OK")
    expect(a+"rmdir u/1000", "EACCES")
    expect("id", "uid=0 gid=0")
finally:
    v.close()
print("ARM credentials, exec, shared groups, private user files and path checks passed")
