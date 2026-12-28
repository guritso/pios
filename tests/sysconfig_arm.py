"""ARM USB provisioner, card authority selection, and real resident pkg CLI."""
from contextlib import closing
from pathlib import Path
import os
import subprocess
import sys
import tempfile
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
from migrate_sysconfig import Image
from syscfg_schema import MAGIC,READY,RECORDS,ROOT

def card(folder,name,entries):
    p=folder/name
    subprocess.run(["mkfs.fat","-C","-F","16",p,"16384"],check=True,capture_output=True)
    with closing(Image(p,1,True)) as fs:
        for k,val in entries.items(): fs.dirs(k);fs.new(k,val)
    return p

def cmd(v,line):
    v.cpu.mem_write(v.buffer,line.encode()+b"\0")
    v.call("shell_service",0,v.buffer,v.buffer+256)
    return bytes(v.cpu.mem_read(v.buffer+256,208)).split(b"\0")[0].decode().strip()

def setup(v,record):
    v.cpu.mem_write(v.buffer,record)
    return v.call("pan_setup",v.buffer)

def tests(d):
    record=b"PAN1"+b"\x02PiOS2"+b"p"*48+b"h"*121
    for v3 in (False,True):
        p=card(d,f"valid{v3}.img",{READY:MAGIC} if v3 else {})
        for i in range(2):
            with closing(Vita(p,build="build-pan-test")) as v:
                assert setup(v,record)==1
                assert setup(v,record[:-1]+b"!")==0
            with closing(Image(p,0)) as fs:
                for id,data in [("host",record[58:]),("password",record[10:58]),("target",record[4:10])]:
                    old,new,n=RECORDS[id]
                    assert fs.read(new if v3 else old,n)==data
                    assert fs.kind(old if v3 else new) is None
    # Pending/invalid markers, orphaned identity, incomplete credential pair:
    # genuine USB entry point must not mint a replacement or create a target.
    for n,entries in enumerate([{ROOT+"/PLAN":b"unfinished"}, {READY:b"future"},
                                {RECORDS["host"][1]:b"preserve"},
                                {RECORDS["password"][0]:record[10:58]},
                                {READY:MAGIC,RECORDS["host"][1]:record[58:]},
                                {READY:MAGIC, RECORDS["password"][0]:record[10:58]},
                                {RECORDS["host"][0]:b"wrong", RECORDS["password"][0]:record[10:58]}]):
        p=card(d,f"refuse{n}.img",entries)
        with closing(Vita(p,build="build-pan-test")) as v: assert setup(v,record)==0
        with closing(Image(p,0)) as fs:
            for path,data in entries.items(): assert fs.read(path,len(data))==data
            for path in RECORDS["target"][:2]: assert fs.kind(path) is None
    with closing(Vita(build="build-pan-test")) as v: assert setup(v,record)==0
    print("ARM: v2/v3 provisioning twice, mismatch/absent card/interrupted/orphaned identity refused")
if __name__=="__main__":
    os.umask(0o077)
    with tempfile.TemporaryDirectory() as d: tests(Path(d))
