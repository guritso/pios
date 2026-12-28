"""ARM PAN manager, real FatFs and BTstack key cache, synthetic peer keys."""
from pathlib import Path
import subprocess
import sys
import tempfile
import shutil
from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


def fat_name(fs,path):
    # PyFatFS does not fold names marked lowercase in FAT short-name flags.
    cur = "/"
    for part in path.strip("/").split("/"):
        name = next((x for x in fs.listdir(cur) if x.casefold()==part.casefold()), part)
        cur = cur.rstrip("/")+"/"+name
    return cur

def boot(card):
    v = Vita(card, build="build-pan-test")
    v.call("fstab_boot")
    assert v.call("loop_bond", 0, v.buffer) == 0
    v.call("schedule", 1)
    return v


def command(line):
    v.cpu.mem_write(v.buffer, line.encode() + b"\0")
    v.call("shell_service", 0, v.buffer, v.buffer + 256)
    return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0")[0].decode()


def check(op, record):
    v.cpu.mem_write(v.buffer, record if op == 1 else bytes(23))
    assert v.call("loop_bond", op, v.buffer) == 1
    assert bytes(v.cpu.mem_read(v.buffer, 23)) == record


def device(record):
    mac = record[:6].hex(":")
    return next(line.split()[0] for line in command("bt paired").splitlines() if mac in line)


with tempfile.TemporaryDirectory() as folder:
    card = Path(folder) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
    a = bytes.fromhex("24fe9a06648e04") + bytes(range(16))
    b = bytes.fromhex("2cfe4f84774905") + bytes(range(16, 32))
    with PyFatFS(str(card)) as fs:
        fs.makedirs("/etc")
        fs.writebytes("/etc/nap.key", a)
        fs.writebytes("/etc/nap.mac", a[:6])
    v3 = "--syscfg3" in sys.argv
    if v3:
        backup = card.with_name("backup.img")
        shutil.copyfile(card, backup)
        subprocess.run([sys.executable,"tools/migrate_sysconfig.py",str(backup),"--image",
                        str(card),"--apply","--all-readers-v3"],check=True)
    target = "/etc/bluetooth/nap.mac" if v3 else "/etc/nap.mac"
    v = boot(card)
    check(3, a)
    check(1, b)
    assert command("bt connect " + device(a)) == "Requested"
    check(2, a)
    check(1, b[:-1] + b"X")
    check(1, b)
    v.close()
    with PyFatFS(str(card)) as fs:
        assert not fs.exists("/etc/nap.key")
        assert fs.readbytes(fat_name(fs,target)) == a[:6]
        if v3: assert not fs.exists(fat_name(fs,"/etc/nap.mac"))
        for r in (a, b):
            assert fs.readbytes("/etc/bluetooth/" + r[:6].hex() + ".key") == r
        fs.writebytes("/etc/bluetooth/abcdef123456.key", b)
        fs.writebytes("/etc/bluetooth/123456abcdef.key", a[:10])
        fs.move("/etc/bluetooth/" + b[:6].hex() + ".key",
                "/etc/bluetooth/" + b[:6].hex() + ".bak")
    v = boot(card)
    check(3, a)
    assert len(command("bt paired").strip().splitlines()) == 2
    assert command("bt fallback") == "Off"
    check(4, a)
    assert command("bt fallback on") == "Requested"
    check(2, a)
    assert command("bt fallback") == "On"
    check(4, b)
    check(5, b)
    assert command("bt fallback") == "On (alternate)"
    v.close()
    v=boot(card)
    check(3, a)
    assert command("bt fallback") == "On"
    check(6, b)  # first DHCP timeout, including timer wrap
    check(4, a)
    assert command("bt fallback off") == "Requested"
    check(2, a)
    check(4, a)
    assert command("bt fallback") == "Off"
    assert command("bt connect p9999").startswith("ENOENT")
    assert command("bt connect " + device(b).lower()) == "Requested"
    check(2, b)
    assert command("bt connect " + device(a)) == "Requested"
    check(2, a)
    assert command("bt forget " + device(b)) == "Requested"
    check(2, a)
    v.close()
    v = boot(card)
    check(3, a)
    assert b[:6].hex(":") not in command("bt paired")
    assert command("bt forget") == "Requested"
    assert v.call("loop_bond", 2, v.buffer) == 0
    v.close()
    v = boot(card)
    assert command("bt paired") == "No saved devices"
    v.close()
    if v3:
        with PyFatFS(str(card)) as fs:
            assert not fs.exists(fat_name(fs,"/etc/nap.auto"))
            assert fs.readbytes(fat_name(fs,"/etc/bluetooth/nap.auto"))==b"0"
    print("ARM bond migration, rotation, recovery, selection, reboot and scoped forget passed")
