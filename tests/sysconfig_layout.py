"""Real target FatFs on private disposable partition images; no device or real credentials."""
from contextlib import closing
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from migrate_sysconfig import (Conflict, Image, MAGIC, PLAN, READY, RECORDS, ROOT,
                              check_image, migrate, snapshot)

def image(path,write=False):
    return closing(Image(path,int(write),write))

def put(fs,path,value):
    fs.dirs(path);fs.new(path,value)

def make(path,fat=12):
    blocks={12:2048,16:16384,32:65536}[fat]
    subprocess.run(["mkfs.fat","-C","-F",str(fat),path,str(blocks)],check=True,
                   stdout=subprocess.DEVNULL)
    path.chmod(0o600)

def init(path):
    # Deliberately opaque fixtures, not production salts/keys or seeds.
    a={k: bytes((65+i,))*min(n,18) for i,(k,(_,_,n)) in enumerate(RECORDS.items())}
    a["seed"]=bytes(range(32)); a["password"]=b"v"*48
    stable={"root/.ssh/authorized_keys":b"fixture public account config\n",
            "etc/pios/battery.conf":b"points=fixture\n","etc/pios/session.conf":b"/bin/desktop --session\n",
            "etc/fstab":b"/sd/swap none swap sw,size=8M 0 0\n",
            "etc/tls/ca.pem":b"fixture trust store","etc/pkg.conf":b"url=http://fixture.invalid\n",
            "etc/ssh/sshd_config":b"PasswordAuthentication no\n",
            "etc/bluetooth/010203040506.key":b"b"*23,"etc/services/rin.enable":b"",
            "etc/services/private.conf":b"exec=/bin/rin\nlog=/sd/my-choice.log\n",
            "etc/services/double.conf":b"exec=/bin/bogus\nlog=/sd/rin-service.log\nlog=none\n",
            "etc/services/foreign.conf":b"exec=/bin/rin-service\nlog=/sd/rin-service.log\n",
            "etc/services/other.conf":b"exec=/bin/timesync\nlog=/sd/timesync.log\n",
            "PIOS-TMP/PKG/keep.idx":b"legacy catalog","System/keep.txt":b"stock",
            "root/.config/desktop/prefs":b"accent=blue","media/unknown":b"personal"}
    units={"etc/services/rin.conf":(b"# keep\r\nexec=/bin/rin-service\r\nlog=/sd/rin-service.log\r\narg=/sd/rin-service.log\r\n",
                                  b"# keep\r\nexec=/bin/rin-service\r\nlog=/var/log/rin.log\r\narg=/sd/rin-service.log\r\n"),
           "etc/services/timesync.conf":(b"exec=/bin/timesync\nlog=/sd/timesync.log",
                                        b"exec=/bin/timesync\nlog=/var/log/timesync.stdio.log")}
    with image(path,True) as fs:
        for k,data in a.items(): put(fs,RECORDS[k][0],data)
        # Equal, already-copied final name is safe; a differing one is not.
        put(fs,RECORDS["host"][1],a["host"])
        for p,data in stable.items(): put(fs,p,data)
        for p,(old,_) in units.items(): put(fs,p,old)
    return a,stable,units

def assert_done(path,rows,expected,stable,units):
    with image(path) as fs:
        assert fs.read(READY,32)==MAGIC and fs.kind(PLAN)=="file"
        assert migrate(fs,rows)=="already current"
        for key,(old,new,cap) in RECORDS.items():
            assert fs.kind(old) is None and fs.read(new,cap)==expected[key],key
        for p,value in stable.items(): assert fs.read(p,len(value))==value,p
        for p,(_,new) in units.items(): assert fs.read(p,len(new))==new,p
        assert fs.kind("var/log")=="dir"
        assert set(fs.ls(ROOT))=={"ready","plan"}

def expect_error(fn):
    try: fn()
    except (OSError,ValueError):return
    raise AssertionError("expected refusal")

def tests(d):
    source=d/"backup.img"; make(source)
    data,stable,units=init(source)
    with image(source) as fs: rows=snapshot(fs)
    backup_bytes=source.read_bytes()
    dest=d/"work.img"
    def reset(): shutil.copyfile(source,dest);dest.chmod(0o600)
    reset()
    signals=[]
    with image(dest,True) as fs:
        assert migrate(fs,rows)=="ready to stage"
        assert fs.kind(ROOT) is None
        assert migrate(fs,rows,True,signals.append)=="promoted"
    assert_done(dest,rows,data,stable,units)
    # Every durable step: shut down, reopen/recheck both FATs, resume, verify.
    class Stop(Exception): pass
    for stop in range(len(signals)):
        reset()
        count=0
        def cut(_):
            nonlocal count
            if count==stop: raise Stop
            count+=1
        with image(dest,True) as fs:
            try:migrate(fs,rows,True,cut)
            except Stop:pass
            else:raise AssertionError("cut point not reached")
        with image(dest,True) as fs:migrate(fs,rows,True)
        assert_done(dest,rows,data,stable,units)
    print("FatFs: resumed at all",len(signals),"durable boundaries, original and unit bytes verified")
    # The next boot legitimately rotated the seed; never restore backup bytes.
    with image(dest,True) as fs:
        path=RECORDS["seed"][1];fs.remove(path);fs.new(path,b"z"*32)
        assert migrate(fs,rows,True)=="already current"
        assert fs.read(path,32)==b"z"*32
    # Never replace a new, conflicting file, user unit, or unclaimed journal.
    reset()
    with image(dest,True) as fs:
        p=RECORDS["host"][1];fs.remove(p);fs.new(p,b"newer host")
        expect_error(lambda:migrate(fs,rows,True));assert fs.read(p,20)==b"newer host"
        assert fs.kind(ROOT) is None
    reset()
    with image(dest,True) as fs:
        p="etc/services/rin.conf";fs.remove(p);fs.new(p,b"exec=/bin/rin\nlog=/sd/custom\n")
        expect_error(lambda:migrate(fs,rows,True));assert fs.kind(ROOT) is None
    reset()
    with image(dest,True) as fs:
        put(fs,ROOT+"/personal",b"unknown")
        expect_error(lambda:migrate(fs,rows,True));assert fs.read(ROOT+"/personal",10)==b"unknown"
    reset()
    with image(dest,True) as fs:
        put(fs,ROOT+"/NOTE.TMP",b"syscfg3:")
        migrate(fs,rows,True)
    assert_done(dest,rows,data,stable,units)
    # Real disk full on FatFs; the publisher must not truncate a single source.
    reset()
    with image(dest,True) as fs:
        try:fs.new("filler",b"x"*(3<<20))
        except (ValueError,OSError):pass
        else:raise AssertionError("fixture did not fill up")
        expect_error(lambda:migrate(fs,rows,True))
        for k,(old,_,limit) in RECORDS.items():assert fs.read(old,limit)==data[k]
        fs.remove("filler")
    with image(dest,True) as fs:migrate(fs,rows,True)
    assert_done(dest,rows,data,stable,units)
    print("FatFs: differing destination, changed unit, foreign/short journal and real ENOSPC handled")
    # A legitimate unit filename is not authority to modify a foreign
    # executable or explicit custom log override.
    reset()
    with image(dest,True) as fs:
        replacements={
            "etc/services/rin.conf":b"exec=/bin/custom\nlog=/sd/rin-service.log\n",
            "etc/services/timesync.conf":b"exec=/bin/timesync\nlog=/sd/private.log\n"}
        for path,value in replacements.items():
            fs.remove(path);fs.new(path,value)
        shrunk=snapshot(fs)
        assert shrunk[1]==[]
        migrate(fs,shrunk,True)
        for path,value in replacements.items(): assert fs.read(path,len(value))==value
    # One damaged mirror (synthetic image): preflight cannot open it for writes.
    reset()
    with dest.open("r+b") as f:
        b=f.read(512)
        off=(int.from_bytes(b[14:16],"little")+int.from_bytes(b[22:24],"little"))*512+24
        f.seek(off);v=f.read(1);f.seek(off);f.write(bytes([v[0]^1]))
    expect_error(lambda:Image(dest,1,True))
    # CLI: explicit opt-in, fresh card, zero redundant files, FAT32 as on VITA.
    for fat in (16,32):
        fresh=d/f"fresh{fat}.img"; work=d/f"work{fat}.img";make(fresh,fat);shutil.copyfile(fresh,work)
        cli=[sys.executable,"tools/migrate_sysconfig.py",str(fresh),"--image",str(work)]
        assert subprocess.check_output(cli,text=True).strip()=="ready to stage"
        assert subprocess.run([*cli,"--apply"],capture_output=True).returncode!=0
        for result in ("promoted","already current"):
            assert subprocess.check_output([*cli,"--apply","--all-readers-v3"],text=True).strip()==result
        with image(work) as fs:
            assert fs.read(READY,len(MAGIC))==MAGIC and fs.kind("var/lib/pios/boot.rng") is None
    assert source.read_bytes()==backup_bytes
    print("CLI: FAT16/32 empty cards, unmarked rollback, repeated promotion, mirror guard; immutable backup unchanged")

if __name__=="__main__":
    os.umask(0o077)
    with tempfile.TemporaryDirectory() as d:tests(Path(d))
