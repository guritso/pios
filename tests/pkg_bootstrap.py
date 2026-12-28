"""Run real ARM fstab/repo/FatFs startup on disposable partition images."""
from contextlib import closing
from pathlib import Path
import os
import shutil
import struct
import subprocess
import sys
import tempfile

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from migrate_sysconfig import Image

DB = "var/lib/pkg"
BEGIN, STAGE, FINAL = (DB+"/"+p for p in ("PIOSPKG2.BGN","PIOSPKG2.NEW","V2.READY"))
MAGIC = b"PIOSPKG2"
OWNER = {"PIOS-TMP/OWNER.PIO": b"PiOS temporary volume v1\r\n"}
LEGACY = {**OWNER, "PIOS-TMP/PKG/keep.txt": b"original legacy bytes"}
CONFIG = struct.pack("<81s32s3xI",b"http://offline.invalid",bytes(range(32)),1)

def fixture(folder,name,rows,fat=16):
    image=folder/(name+".img")
    subprocess.run(["mkfs.fat","-C","-F",str(fat),image,"40960" if fat==32 else "16384"],check=True,capture_output=True)
    with closing(Image(image,1,True)) as fs:
        for p,b in rows.items():
            fs.dirs(p)
            if b is None: fs.mkdir(p)
            else: fs.new(p,b)
    return image

def interrupted(v,point):
    """Inject one fault only at the exact native bootstrap operation."""
    hits=[]
    def path(cpu,reg):
        return bytes(cpu.mem_read(cpu.reg_read(reg),64)).split(b"\0",1)[0]
    def inject(cpu,pc,size,tag):
        if hits: return
        if tag=="write":
            if cpu.reg_read(UC_ARM_REG_R2)!=8 or bytes(cpu.mem_read(cpu.reg_read(UC_ARM_REG_R1),8))!=MAGIC:
                return
            # FatFs really commits the shorter prefix to the card on close.
            cpu.reg_write(UC_ARM_REG_R2,3)
        elif tag=="dir":
            if path(cpu,UC_ARM_REG_R0)!=("1:/"+DB).encode(): return
        elif tag=="begin" or tag=="stage" or tag=="read-stage" or tag=="read-final":
            filename,mode={"begin":(BEGIN,6),"stage":(STAGE,6),"read-stage":(STAGE,1),
                           "read-final":(FINAL,1)}[tag]
            if path(cpu,UC_ARM_REG_R1)!=("1:/"+filename).encode() or cpu.reg_read(UC_ARM_REG_R2)!=mode:
                return
        elif tag=="rename":
            if path(cpu,UC_ARM_REG_R0)!=("1:/"+STAGE).encode() or path(cpu,UC_ARM_REG_R1)!=("1:/"+FINAL).encode():
                return
        hits.append(tag)
        if tag!="write":
            cpu.reg_write(UC_ARM_REG_R0,1) # FR_DISK_ERR
            cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    func={"dir":"f_mkdir","begin":"f_open","stage":"f_open","write":"f_write",
          "read-stage":"f_open","rename":"f_rename","read-final":"f_open"}[point]
    pc=v.addr[func]
    v.cpu.hook_add(UC_HOOK_CODE,inject,point,pc,pc)
    return hits

def boot(p,expect,point=None):
    with closing(Vita(p)) as v:
        v.cpu.mem_write(v.addr["repo_source"],CONFIG)
        hits=interrupted(v,point) if point else []
        v.call("fstab_boot")
        assert not point or hits==[point], (point,hits)
        # These are the real selection and mount bits used by the package writer.
        bits=tuple(int.from_bytes(v.cpu.mem_read(v.addr[k],1),"little") for k in ("mounted","layout"))
        assert bits==expect, (p.name,point,bits,expect)
    subprocess.run(["fsck.fat","-n",p],check=True,capture_output=True)

def snapshot(p,rows):
    with closing(Image(p,0)) as fs:
        for k,b in rows.items():
            if b is None: assert fs.kind(k) is None,(p.name,k,fs.kind(k))
            elif b is True: assert fs.kind(k)=="dir",(p.name,k)
            else: assert fs.read(k,len(b))==b,(p.name,k)

def rename_cuts(d,fat):
    # These copies contain exactly the sectors durable at the indicated
    # boundary, not a mocked C return value or a graceful FAT unmount.
    p=fixture(d,"sector-source",{},fat)
    snapshots=[]
    with closing(Vita(p)) as v:
        v.cpu.mem_write(v.addr["repo_source"],CONFIG)
        active=[False]
        def snapshot_now():
            q=d/f"sector-{len(snapshots)}.img"
            shutil.copyfile(p,q)
            snapshots.append(q)
        original=v.card.write
        def write_sector(lba,data):
            original(lba,data)
            if active[0]: snapshot_now()
        v.card.write=write_sector
        def leave(cpu,pc,n,data): active[0]=False
        def enter(cpu,pc,n,data):
            dest=bytes(cpu.mem_read(cpu.reg_read(UC_ARM_REG_R1),48)).split(b"\0",1)[0]
            if dest!=("1:/"+FINAL).encode(): return
            ret=cpu.reg_read(UC_ARM_REG_LR)&~1
            cpu.hook_add(UC_HOOK_CODE,leave,None,ret,ret)
            active[0]=True
            snapshot_now()
        pc=v.addr["f_rename"]
        v.cpu.hook_add(UC_HOOK_CODE,enter,None,pc,pc)
        v.call("fstab_boot")
    assert len(snapshots)>=2, "no actual FatFs rename sector write observed"
    for cut in snapshots:
        # On this short-name, same-directory fresh FAT transaction the
        # old or new marker must be usable at each full-sector boundary.
        subprocess.run(["fsck.fat","-n",cut],check=True,capture_output=True)
        boot(cut,(1,1));snapshot(cut,{BEGIN:b"",FINAL:MAGIC,STAGE:None})
        cut.unlink()
    p.unlink()
    print(f"ARM pkg: every persisted whole-sector boundary of the real FAT{fat} publish ({len(snapshots)})")

def tests(d):
    for name,rows,extra in [
        ("fresh",{},{}), ("existing-empty",{DB:None},{}),
        ("only-intent",{BEGIN:b""},{}),
        ("loose-user-file",{"usr/bin/foreign":b"not an installed command"},{"usr/bin/foreign":b"not an installed command"}),
        *[(f"prefix-{n}",{BEGIN:b"",STAGE:MAGIC[:n]}, {}) for n in range(9)],
        ("valid-old-v2",{FINAL:MAGIC, DB+"/keep.txt":b"leave"},{DB+"/keep.txt":b"leave",BEGIN:None}),
        ("valid-legacy-and-v2",{**LEGACY, FINAL:MAGIC},LEGACY),
        ("old-v2-with-unrelated-stage",{FINAL:MAGIC,STAGE:b"user note"},{STAGE:b"user note"})]:
        p=fixture(d,name,rows)
        for _ in range(2):
            boot(p,(1,1))
            snapshot(p,{FINAL:MAGIC,**extra})
        if name=="loose-user-file":
            with closing(Vita(p)) as v:
                v.cpu.mem_write(v.addr["repo_source"],CONFIG)
                v.call("fstab_boot")
                assert v.command("pkg -Q foreign")=="ENOENT"
        p.unlink()
    print("ARM pkg: fresh/empty/resumed stores; all nine prefix lengths; v2 precedence; idempotence")

    for i,rows in enumerate([
        {DB+"/note.txt":b"foreign"}, {DB+"/INDEX.NEW":b"foreign index"},
        {STAGE:MAGIC}, {BEGIN:b"wrong"}, {BEGIN:None}, {FINAL:None},
        {FINAL:b""},{FINAL:MAGIC[:4]},{FINAL:b"xxxxxxxx"},
        {BEGIN:b"",STAGE:b"xyz"}, {BEGIN:b"",STAGE:MAGIC+b"x"},
        {BEGIN:b"",STAGE:None}, {BEGIN:b"",DB+"/extra":b"preserve"},
        {DB:b"not a directory"},
        {**LEGACY,FINAL:b"torn"},
        # Possible cross-link from a torn FAT rename, never automatically unlinked.
        {BEGIN:b"",FINAL:MAGIC,STAGE:MAGIC}]):
        p=fixture(d,f"refuse-{i}",rows)
        boot(p,(0,0))
        snapshot(p,{**{k:(True if val is None else val) for k,val in rows.items()},
                    **({} if FINAL in rows else {FINAL:None})})
        p.unlink()
    for name,rows in [("legacy",LEGACY),("legacy-and-empty",{**LEGACY,DB:None}),
                      ("legacy-and-foreign",{**LEGACY,DB+"/file":b"untouched"})]:
        p=fixture(d,name,rows)
        boot(p,(1,0))
        snapshot(p,{**{k:(True if val is None else val) for k,val in rows.items()},
                    BEGIN:None,STAGE:None,FINAL:None})
        p.unlink()
    print("ARM pkg: unknown, orphan, invalid-marker states refused intact; legacy DB never initialized")

    for point in ("dir","begin","stage","write","read-stage","rename","read-final"):
        p=fixture(d,"interrupt-"+point,{})
        boot(p,(0,0),point)
        expected={FINAL:MAGIC if point=="read-final" else None}
        if point=="write": expected[STAGE]=MAGIC[:3]
        elif point in ("read-stage","rename"): expected[STAGE]=MAGIC
        snapshot(p,expected)
        boot(p,(1,1));snapshot(p,{BEGIN:b"",FINAL:MAGIC,STAGE:None})
        p.unlink()
    print("ARM pkg: seven FatFs fault boundaries; real short write, readback and no-replace rename; reboot recovery")
    for fat in (16,32): rename_cuts(d,fat)

if __name__=="__main__":
    os.umask(0o077)
    with tempfile.TemporaryDirectory() as td: tests(Path(td))
