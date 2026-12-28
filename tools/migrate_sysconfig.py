"""Promote PiOS system records against an immutable, offline partition backup.

Only named records are copied. An old rollback kernel must never use a stale
boot seed. Do not promote a production card until BOTH bootable kernels
understand the marker. A trial reboot on an unmarked card changes no layout.
"""
import argparse
import contextlib
import ctypes as C
import fcntl
import hashlib
import os
from pathlib import Path
import stat
import struct
import subprocess
from syscfg_schema import MAGIC, READY, RECORDS, ROOT

PLAN = ROOT + "/PLAN"
NOTE = ROOT + "/NOTE.TMP"
STAGE = ROOT + "/COPY.TMP"

class Conflict(ValueError):
    pass

def require(ok, reason):
    if not ok:
        raise Conflict(reason)

def check_image(fd):
    """fsck in no-write mode plus explicit byte comparison of mirrored FATs."""
    b = os.pread(fd, 512, 0)
    require(len(b)==512 and b[510:] == b"\x55\xaa" and b[11:13] == b"\0\2",
            "expected a 512-byte-sector FAT partition image")
    reserved, = struct.unpack_from("<H", b, 14)
    size, = struct.unpack_from("<H", b, 22)
    size = size or struct.unpack_from("<I", b, 36)[0]
    require(reserved and size and b[16] in (1, 2) and
            (reserved + size*b[16])*512 < os.fstat(fd).st_size, "invalid FAT geometry")
    if b[16] == 2:
        start, span = reserved*512, size*512
        for off in range(0, span, 65536):
            n = min(65536, span-off)
            a, z = os.pread(fd,n,start+off), os.pread(fd,n,start+span+off)
            require(len(a)==n and a==z, "FAT mirror mismatch; no repair attempted")
    rc = subprocess.run(["fsck.fat","-n",f"/proc/self/fd/{fd}"], pass_fds=(fd,),
                        stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode
    require(rc==0, "fsck.fat -n rejected the partition; check offline, do not auto-repair")

class Files:
    def read(self, path, limit):
        kind = self.kind(path)
        if kind is None: return None
        require(kind == "file", "not a regular file: " + path)
        return self.rawread(path,limit)

    def dirs(self, path):
        for parent in reversed(Path(path).parents):
            if str(parent)==".": continue
            p=str(parent)
            if self.kind(p) is None: self.mkdir(p)
            require(self.kind(p)=="dir","not a directory: "+p)

class Image(Files):
    """Call the same FatFs as PiOS; both slots refer only to locked regular files."""
    def __init__(self, path, slot, write=False):
        self.lib = C.CDLL(str(Path(__file__).resolve().parents[1]/"build/syscfg-fat.so"))
        self.fd=os.open(path,(os.O_RDWR if write else os.O_RDONLY)|os.O_NOFOLLOW|os.O_NONBLOCK)
        self.slot=slot
        try:
            s=os.fstat(self.fd)
            require(stat.S_ISREG(s.st_mode) and (not write or s.st_nlink==1),
                    "use a regular partition image, not a device, symlink or writable hard link")
            fcntl.flock(self.fd,(fcntl.LOCK_EX if write else fcntl.LOCK_SH)|fcntl.LOCK_NB)
            check_image(self.fd)
            if self.lib.img_mount(slot,self.fd,int(write)):
                self.lib.img_close(slot)
                raise Conflict("cannot mount image in FatFs")
        except BaseException:
            os.close(self.fd)
            raise
    def close(self):
        try: require(self.lib.img_close(self.slot)==0,"cannot unmount image")
        finally: os.close(self.fd)
    def name(self,p): return f"{self.slot}:/{p}".encode("ascii")
    def kind(self,p):
        n=self.lib.img_kind(self.name(p))
        require(n in (-1,0,1),"cannot stat: "+p)
        return { -1: None, 0:"file", 1:"dir" }[n]
    def size(self,p):
        self.lib.img_size.restype=C.c_longlong
        n=self.lib.img_size(self.name(p));require(n>=0,"cannot size: "+p);return n
    def rawread(self,p,limit):
        b=C.create_string_buffer(limit or 1)
        n=self.lib.img_read(self.name(p),b,limit)
        require(0<=n<=limit,"unreadable/oversized: "+p)
        return b.raw[:n]
    def ls(self,p):
        b=C.create_string_buffer(65536)
        n=self.lib.img_list(self.name(p),b,len(b))
        require(n>=0,"unreadable or unknown migration directory")
        return [os.fsdecode(x).lower() for x in b.raw[:n].split(b"\0") if x]
    def mkdir(self,p): require(not self.lib.f_mkdir(self.name(p)),"mkdir failed: "+p)
    def new(self,p,data): require(not self.lib.img_new(self.name(p),data,len(data)),"exclusive write failed: "+p)
    def move(self,p,q): require(not self.lib.f_rename(self.name(p),self.name(q)),"no-replace rename failed: "+q)
    def remove(self,p): require(not self.lib.f_unlink(self.name(p)),"remove failed: "+p)

class Mounted(Files):
    """The operator must keep the FAT mount exclusive to this offline operation."""
    def __init__(self,root):
        self.root=root.resolve(strict=True)
        require(self.root.is_mount() and subprocess.check_output(
            ["findmnt","-n","-o","FSTYPE","-M",str(self.root)]).strip()==b"vfat",
            "target must be the root of an exclusively mounted vfat partition")
        self.fd=os.open(self.root,os.O_RDONLY|os.O_DIRECTORY)
        try: fcntl.flock(self.fd,fcntl.LOCK_EX|fcntl.LOCK_NB)
        except BaseException:
            os.close(self.fd);raise
    def close(self): os.close(self.fd)
    def kind(self,p):
        try: mode=(self.root/p).lstat().st_mode
        except FileNotFoundError: return None
        require(stat.S_ISREG(mode) or stat.S_ISDIR(mode),"unexpected file type: "+p)
        return "file" if stat.S_ISREG(mode) else "dir"
    def size(self,p): return (self.root/p).stat().st_size
    def rawread(self,p,limit):
        with (self.root/p).open("rb") as f: data=f.read(limit+1)
        require(len(data)<=limit,"oversized: "+p)
        return data
    def ls(self,p): return [f.name.lower() for f in (self.root/p).iterdir()]
    def syncdir(self,p):
        fd=os.open((self.root/p).parent,os.O_RDONLY|os.O_DIRECTORY)
        try: os.fsync(fd)
        finally: os.close(fd)
    def mkdir(self,p):
        (self.root/p).mkdir(mode=0o700); self.syncdir(p)
    def new(self,p,data):
        with (self.root/p).open("xb") as f:
            require(f.write(data)==len(data),"short write: "+p)
            f.flush();os.fsync(f.fileno())
        self.syncdir(p)
    def move(self,p,q):
        # FAT hard links do not exist. Refuse a collision even if another process
        # violates the exclusive-mount requirement between our checks.
        call=C.CDLL(None,use_errno=True).renameat2
        if call(self.fd,os.fsencode(p),self.fd,os.fsencode(q),1):
            e=C.get_errno();raise OSError(e,os.strerror(e),q)
        self.syncdir(p);self.syncdir(q)
    def remove(self,p):
        (self.root/p).unlink();self.syncdir(p)

# The user-mode supervisor parses at most 1119 bytes. Ignore overlong or
# unsupported units rather than changing an operator-owned malformed file.
UNIT_MAX = 512 + 3*160 + 128 - 1
RETIRED_LOGS = {
    "rin.conf": (b"rin-service", b"log=/sd/rin-service.log", b"log=/var/log/rin.log"),
    "timesync.conf": (b"timesync", b"log=/sd/timesync.log", b"log=/var/log/timesync.stdio.log"),
}

def unit_edits(fs):
    if fs.kind("etc/services") is None: return []
    require(fs.kind("etc/services")=="dir","not a directory: etc/services")
    edits=[]
    for file,(exe,retired,updated) in sorted(RETIRED_LOGS.items()):
        path="etc/services/"+file
        if fs.kind(path)!="file" or fs.size(path)>UNIT_MAX: continue
        old=fs.read(path,UNIT_MAX)
        lines=old.split(b"\n")
        execs=[line.removesuffix(b"\r") for line in lines if line.startswith(b"exec=")]
        if len(execs)!=1 or execs[0] not in (b"exec=/bin/"+exe,b"exec=/usr/bin/"+exe): continue
        fields=[i for i,line in enumerate(lines) if line.startswith(b"log=")]
        if len(fields)!=1: continue
        i=fields[0]
        value=lines[i].removesuffix(b"\r")
        if value!=retired: continue
        lines[i]=updated+lines[i][len(value):]
        new=b"\n".join(lines)
        require(len(new)<=UNIT_MAX,"edited unit would exceed supervisor limit: "+path)
        edits.append((path,old,new))
    return edits

def snapshot(fs):
    rows=[]
    for name,(old,new,limit) in RECORDS.items():
        a,b=fs.read(old,limit),fs.read(new,limit)
        require(a is None or b is None or a==b,"both layouts differ; preserve and resolve: "+name)
        rows.append((name,old,new,limit,a,b))
    return rows,unit_edits(fs)

def receipt(rows,units):
    h=hashlib.sha256(b"PiOS offline config migration v3\x00")
    for name,_,_,_,a,b in rows:
        h.update(name.encode()+b"\0")
        for data in (a,b):
            h.update(b"-" if data is None else b"+"+struct.pack("<H",len(data))+data)
    for path,old,new in units:
        for value in (path.encode(),old,new):
            h.update(struct.pack("<H",len(value))+value)
    return b"syscfg3:"+h.hexdigest().encode()+b"\n"

def migrate(target,snap,apply=False,step=lambda _:None):
    """The immutable snapshot authenticates the intended bytes across resumes.
    Never replace a differing final name. Recovery rewrites transaction-owned
    scratch only; every source is re-read before its removal. READY commits last.
    """
    rows,units=snap
    copies=[ROOT+f"/U{i:04d}.BAK" for i in range(len(units))]
    kind=target.kind(ROOT)
    require(kind in (None,"dir"),"migration directory is occupied")
    if kind=="dir":
        names=set(target.ls(ROOT))
        require(names <= {"ready","plan","note.tmp","copy.tmp",*(Path(c).name.lower() for c in copies)},"unrecognized migration files; leave untouched")
    ready=target.read(READY,len(MAGIC))
    if ready is not None:
        require(ready==MAGIC,"invalid READY; refusing stale credentials")
        # New data (especially the seed) legitimately changes after boot.
        require(not any(target.kind(old) is not None for _,old,_,_,_,_ in rows),
                "legacy names recreated on a promoted card; do not overwrite either layout")
        return "already current"
    stamp=receipt(rows,units)
    plan=target.read(PLAN,len(stamp))
    journal=plan is not None
    require(not journal or plan==stamp,"pending migration uses a different backup")
    if not journal and kind=="dir":
        require(set(target.ls(ROOT)) <= {"note.tmp"},"unowned scratch without a matching PLAN")
        pre=target.read(NOTE,len(stamp))
        require(pre is None or stamp.startswith(pre),"unrecognized pending marker")
    for name,old,new,limit,a,b in rows:
        src,dst=target.read(old,limit),target.read(new,limit)
        wanted=b if b is not None else a
        # Once journaled, source disappearance is allowed only after a verified
        # destination exists. A preexisting final file may never disappear.
        require(src==a or (journal and src is None and dst==wanted),
                "source changed since backup: "+name)
        require(dst==b or (journal and b is None and dst==wanted),
                "destination changed since backup: "+name)
    for (path,old,new),saved in zip(units,copies):
        live=target.read(path,UNIT_MAX)
        kept=target.read(saved,UNIT_MAX)
        require((live==old and kept is None) or
                (journal and ((live is None and kept==old) or
                              (live==new and kept in (None,old)))),
                "unit changed since backup: "+path)
    # A new matching unit did not come from our verified backup.
    expected={path for path,_,_ in units}
    require(all(path in expected for path,_,_ in unit_edits(target)),
            "additional unit needs a refreshed backup")
    if not apply: return "resume" if journal else "ready to stage"
    def put_final(scratch,path,data):
        old=target.read(scratch,max(len(data),256))
        if old is not None:
            if old!=data:
                target.remove(scratch);step("scratch-reset")
                old=None
        if old is None:
            target.new(scratch,data);step("scratch-closed")
        require(target.read(scratch,len(data))==data,"staging readback failed")
        target.move(scratch,path);step("published")
        require(target.read(path,len(data))==data,"final readback failed: "+path)
    if kind is None:
        target.dirs(ROOT);target.mkdir(ROOT);step("reserved")
    if not journal:
        put_final(NOTE,PLAN,stamp);step("owned")
    for name,old,new,limit,a,b in rows:
        data=b if b is not None else a
        if data is not None and target.read(new,limit) is None:
            target.dirs(new);put_final(STAGE,new,data)
    # Stage a complete new unit before moving its current name. The backup
    # is recoverable in the transaction directory if either rename is cut.
    for (path,old,new),saved in zip(units,copies):
        if target.read(path,UNIT_MAX)==new: continue
        target.dirs("var/log/.parent")
        stage=target.read(STAGE,UNIT_MAX)
        if stage!=new:
            if stage is not None: target.remove(STAGE)
            target.new(STAGE,new);step("unit-staged")
        require(target.read(STAGE,UNIT_MAX)==new,"unit staging verification failed")
        if target.read(saved,UNIT_MAX) is None:
            require(target.read(path,UNIT_MAX)==old,"unexpected unit update")
            target.move(path,saved);step("unit-backed-up")
        require(target.read(saved,UNIT_MAX)==old,"unit backup verification failed")
        target.move(STAGE,path);step("unit-replaced")
        require(target.read(path,UNIT_MAX)==new,"unit final verification failed")
    # No legacy system record is touched until every canonical file verifies.
    for _,_,new,limit,a,b in rows:
        require(target.read(new,limit)==(b if b is not None else a),"incomplete destination set")
    for name,old,new,limit,a,b in rows:
        src=target.read(old,limit)
        if src is None: continue
        require(src==a and src==target.read(new,limit),"source/final verification failed: "+name)
        target.remove(old);step("retired")
    for (path,old,new),saved in zip(units,copies):
        if target.read(saved,UNIT_MAX) is None: continue
        require(target.read(saved,UNIT_MAX)==old and target.read(path,UNIT_MAX)==new,
                "unit verification failed: "+path)
        target.remove(saved);step("unit-retired")
    put_final(NOTE,READY,MAGIC);step("committed")
    return "promoted"

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("backup",type=Path,help="clean, private, immutable FAT partition backup")
    g=ap.add_mutually_exclusive_group()
    g.add_argument("--image",type=Path,help="separate private working copy; never a block device")
    g.add_argument("--mount",type=Path,help="exclusive offline vfat mount matching the backup")
    ap.add_argument("--apply",action="store_true")
    ap.add_argument("--all-readers-v3",action="store_true",
                    help="assert both bootable slots and all writers understand this layout")
    args=ap.parse_args()
    if args.apply and not (args.image or args.mount) or args.apply and not args.all_readers_v3:
        ap.error("apply requires a separate --image or --mount and --all-readers-v3")
    os.umask(0o077)
    if args.image and os.path.samefile(args.image,args.backup):
        ap.error("backup must not also be the target")
    try:
        with contextlib.ExitStack() as stack:
            def opened(fs): stack.callback(fs.close);return fs
            source=opened(Image(args.backup,0))
            rows=snapshot(source)
            dest=(opened(Image(args.image,1,args.apply)) if args.image else
                  opened(Mounted(args.mount)) if args.mount else source)
            if isinstance(dest,Image) and dest is not source:
                require(os.fstat(dest.fd).st_size==os.fstat(source.fd).st_size and
                        os.pread(dest.fd,512,0)==os.pread(source.fd,512,0),
                        "target partition identity/geometry differs from backup")
            if isinstance(dest,Mounted):
                # Linux FAT_IOCTL_GET_VOLUME_ID; never guess from a mount label.
                serial=fcntl.ioctl(dest.fd,0x80047213,b"\0"*4)
                boot=os.pread(source.fd,512,0)
                i=39 if boot[22:24]!=b"\0\0" else 67
                require(serial==boot[i:i+4],"mounted FAT volume ID differs from backup")
            result=migrate(dest,rows,args.apply)
            if args.image and args.apply: check_image(dest.fd)
            print(result)
    except (OSError,ValueError) as exc:
        ap.exit(1, f"syscfg: {exc}\n")

if __name__=="__main__":
    main()
