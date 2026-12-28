"""Bounded stdout/stderr of actual ARM services on disposable FAT16."""
import os
import re
import struct
import subprocess
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS
from local_session import Boot,card_create

CAP=32768
DUAL_NAMES=("timesync","abc-01234567890")
OWNER=b"PiOS service log archive v1\n"
LOG="/var/log/"
def get(fs,path):
    # FatFs' 8.3 directory entries can be uppercase on disk.
    base="/"
    for name in path.strip("/").split("/"):
        names={n.casefold():n for n in fs.listdir(base)}
        assert name.casefold() in names,(base,names,name)
        base=base.rstrip("/")+"/"+names[name.casefold()]
    return fs.readbytes(base)
def names(fs,path):
    base="/"
    for part in path.strip("/").split("/"):
        base=base.rstrip("/")+"/"+{s.casefold():s for s in fs.listdir(base)}[part.casefold()]
    return {s.casefold() for s in fs.listdir(base)}
def archive(fs,name,prev=None,stage=None,expired=None,marker=True):
    d=LOG+name+".log.archive/"
    fs.makedirs(d)
    if marker:fs.writebytes(d+"owner",OWNER)
    if prev is not None:fs.writebytes(d+"previous.log",prev)
    if stage is not None:fs.writebytes(d+"next.log",stage)
    if expired is not None:fs.writebytes(d+"expired.log",expired)
def unit(fs,name,arg,log=None):
    fs.writebytes("/etc/services/"+name+".conf",("exec=/sd/worker.elf\narg="+arg+"\nlog="+(log or LOG+name+".log")+"\n").encode())
def boot_supervisor(card):
    boot=Boot(card)
    v=boot.v
    ptr=v.call("malloc",4096);assert ptr
    v.cpu.mem_write(ptr,b"/bin/serviced\0")
    supervisor=v.call("proc_spawn_path",ptr,2,0xfffffffe,0)
    assert 0<supervisor<2**31,supervisor
    boot.step(60)
    return boot,ptr
def remote(boot,ptr,cmd,expected=0):
    v=boot.v
    tty=2;tab=boot.u32("tabs")
    while tab:
        nxt,index=struct.unpack("<Ii",v.cpu.mem_read(tab,8))
        if index!=tty:break
        tty+=1;tab=nxt
    peer=ptr+256;v.cpu.mem_write(ptr,cmd.encode()+b"\0")
    assert 0<v.call("tty_session_exec",ptr,peer)<2**31
    out=bytearray()
    for _ in range(800):
        boot.step(2)
        for c in (1,2):
            while True:
                n=v.call("pipe_end_read",peer+4*c,ptr+512,256)
                if n in (0,2**32-11):break
                assert n<=256,n
                out.extend(v.cpu.mem_read(ptr+512,n))
        rc=v.call("tty_session_result",tty)
        if rc!=0xffffffff:break
    assert rc==expected,(cmd,rc,out)
    for c in range(3):v.call("pipe_end_close",peer+4*c)
    v.call("tty_session_close",tty);boot.step(10)
    return bytes(out).decode()
def run_unit(boot,ptr,name,expected):
    remote(boot,ptr,"service "+name+" start")
    for _ in range(150):
        boot.step(20)
        status=remote(boot,ptr,"service "+name+" status")
        if expected in status:return
        assert "failed" not in status,(name,status)
    raise AssertionError((name,status))
def fixture(folder):
    card,_=card_create(folder,None)
    with PyFatFS(str(card)) as fs:
        fs.makedirs("/etc/services");fs.makedirs(LOG)
        fs.writebytes("/worker.elf",Path("build/serviceprobe.elf").read_bytes())
        unit(fs,"rot","managed")
        fs.writebytes(LOG+"rot.log.1",b"operator's unrelated .1\n")
        unit(fs,"collision","once")
        fs.writebytes(LOG+"collision.log",b"X"*CAP)
        archive(fs,"collision",prev=b"operator data",marker=False)
        unit(fs,"resume","once")
        archive(fs,"resume",prev=b"Q"*CAP,stage=b"V"*1024,expired=b"P"*CAP)
        unit(fs,"park","once")
        fs.writebytes(LOG+"park.log",b"R"*10240)
        archive(fs,"park",stage=b"S"*1024,expired=b"P"*CAP)
        unit(fs,"partial","partial")
        fs.writebytes(LOG+"partial.log",b"J"*(CAP-100))
        unit(fs,"custom","unmanaged","/sd/custom.log")
        unit(fs,"quiet","unmanaged","none")
        for name in DUAL_NAMES:
            unit(fs,name,"dual",LOG+name+".stdio.log")
            fs.writebytes(LOG+name+".log",b"original application log\n")
    return card
with tempfile.TemporaryDirectory(dir="build") as td:
    card=fixture(Path(td))
    boot,ptr=boot_supervisor(card)
    try:
        for service,expect in (("rot","inactive"),("collision","failed status="),
                               ("resume","inactive"),("park","inactive"),
                               ("partial","inactive"),("custom","inactive"),("quiet","inactive"),
                               *[(name,"inactive") for name in DUAL_NAMES]):
            run_unit(boot,ptr,service,expect)
            print(service,expect,flush=True)
    finally:boot.v.call("free",ptr);boot.close()
    with PyFatFS(str(card),read_only=True) as fs:
        all_data=b"A"*32768+b"C"*18432+b"B"*30720+b"D"*38912
        active=len(all_data)%CAP
        assert get(fs,LOG+"rot.log")==all_data[-active:]
        assert get(fs,LOG+"rot.log.archive/previous.log")==all_data[-active-CAP:-active]
        assert get(fs,LOG+"rot.log.1")==b"operator's unrelated .1\n"
        assert names(fs,LOG+"rot.log.archive")=={"owner","previous.log"}
        assert get(fs,LOG+"collision.log")==b"X"*CAP
        assert get(fs,LOG+"collision.log.archive/previous.log")==b"operator data"
        assert names(fs,LOG+"collision.log.archive")=={"previous.log"}
        assert get(fs,LOG+"resume.log")==b"V"*1024+b"Z"*1024
        assert get(fs,LOG+"resume.log.archive/previous.log")==b"Q"*CAP
        assert names(fs,LOG+"resume.log.archive")=={"owner","previous.log"}
        assert get(fs,LOG+"park.log")==b"R"*10240+b"Z"*1024
        assert get(fs,LOG+"park.log.archive/previous.log")==b"P"*CAP
        assert names(fs,LOG+"park.log.archive")=={"owner","previous.log"}
        assert get(fs,LOG+"partial.log")==b"L"*(CAP-100)
        assert get(fs,LOG+"partial.log.archive/previous.log")==b"J"*(CAP-100)+b"L"*100
        assert get(fs,"/custom.log")==b"U"*71680
        assert "quiet.log" not in names(fs,LOG)
        for name in DUAL_NAMES:
            assert get(fs,LOG+name+".log")==b"original application log\n"+b"I"*1024+b"J"*1024
            assert get(fs,LOG+name+".stdio.log")==b"T"*2048
            assert get(fs,LOG+name+".stdio.log.archive/previous.log")==b"S"*CAP
            assert names(fs,LOG+name+".stdio.log.archive")=={"owner","previous.log"}
    result=subprocess.run(["fsck.fat","-n",str(card)],text=True,capture_output=True)
    assert result.returncode==0,(result.stdout,result.stderr)
# A full disposable card, with enough room to boot but not enough to
# stage the whole next segment. Both original generations must survive.
with tempfile.TemporaryDirectory(dir="build") as td:
    card,_=card_create(Path(td),None)
    with PyFatFS(str(card)) as fs:
        fs.makedirs("/etc/services");fs.makedirs(LOG)
        fs.writebytes("/worker.elf",Path("build/serviceprobe.elf").read_bytes())
        unit(fs,"full","large")
        fs.writebytes(LOG+"full.log",b"F"*CAP)
        archive(fs,"full",prev=b"P"*CAP)
        fat=fs.fs
        sectors=fat.bpb_header["BPB_TotSec16"] or fat.bpb_header["BPB_TotSec32"]
        valid=(sectors-fat.first_data_sector)//fat.bpb_header["BPB_SecPerClus"]
        free=sum(v==0 for v in fat.fat[2:valid+2])*fat.bytes_per_cluster
        fill=free-24576
        assert fill>0
        fs.writebytes("/FILLER.BIN",b"F"*fill)
    boot,ptr=boot_supervisor(card)
    try:run_unit(boot,ptr,"full","failed status=27")
    finally:boot.v.call("free",ptr);boot.close()
    with PyFatFS(str(card),read_only=True) as fs:
        assert get(fs,LOG+"full.log")==b"F"*CAP
        assert get(fs,LOG+"full.log.archive/previous.log")==b"P"*CAP
        assert names(fs,LOG+"full.log.archive")=={"owner","previous.log"}
        assert len(get(fs,"/FILLER.BIN"))==fill
    result=subprocess.run(["fsck.fat","-n",str(card)],text=True,capture_output=True)
    assert result.returncode==0,(result.stdout,result.stderr)
print("ARM managed logs: shared dup/child stdout+stderr, multiple live rotations, bounded exact contents, collision, two interrupted rename states, parallel own-app and managed stdio writers (including 15-char name), custom/none, FAT-full preserves both generations, FAT fsck")
