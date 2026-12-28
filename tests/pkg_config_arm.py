"""ARM pkg 1.4.1 through the real resident CLI and disposable FAT."""
from contextlib import closing
from pathlib import Path
import os
import tempfile
from sysconfig_arm import Vita,Image,card,cmd
from pkg_fixture import RESIDENT

def tests(d):
    prev="etc/pios/pkgcfg/previous"; lock="etc/pios/pkgcfg/writer"
    old=b"url=http://old.invalid\n";wanted=b"url=http://chosen.invalid\n"
    for i,entries in enumerate([{},{"PKG.CONF":old},{"REPO.URL":old},
            {"etc/pkg.conf":old},{prev:old,lock:b"", "etc/pios/pkgcfg/next":b"url=http://torn"}]):
        p=card(d,f"pkg{i}.img",entries)
        with closing(Vita(p,build="build-pan-test")) as v:
            v.call("fstab_boot");v.call("schedule",1)
            out=cmd(v,"pkg repo"); assert out==(old.decode().strip() if entries else "no pkg.conf"),(i,out)
            out=cmd(v,"pkg repo set http://chosen.invalid");assert out=="OK",(i,out)
            assert cmd(v,"pkg repo")==wanted.decode().strip()
            assert cmd(v,"pkg --version")==f"pkg {RESIDENT}"
            assert cmd(v,"pkg -Q pkg")==f"pkg {RESIDENT}"
        with closing(Image(p,0)) as fs:
            assert fs.read("etc/pkg.conf",160)==wanted
            for ident in ("PKG.CONF","REPO.URL"):
                assert fs.read(ident,160)==entries.get(ident)
            assert fs.kind(prev) is None and fs.kind("etc/pios/pkgcfg/next") is None
    # /etc collides with a file: never fall back to a root-level write.
    p=card(d,"obstruct.img",{"etc":b"foreign"})
    with closing(Vita(p,build="build-pan-test")) as v:
        v.call("schedule",1);assert cmd(v,"pkg repo set http://test.invalid")!="OK"
    with closing(Image(p,0)) as fs:
        assert fs.read("etc",10)==b"foreign" and fs.kind("PKG.CONF") is None
    print("ARM pkg: new card, both legacy reads, previous-file recovery, canonical set and blocked parent")

    old=b"url=http://old.invalid\n"
    p=card(d,"full.img",{"etc/pkg.conf":old,lock:b""})
    with closing(Image(p,1,True)) as fs:
        try:fs.new("filler",b"x"*(17<<20))
        except ValueError:pass
        else:raise AssertionError("short write fixture not full")
    with closing(Vita(p,build="build-pan-test")) as v:
        v.call("schedule",1)
        assert cmd(v,"pkg repo set http://new.invalid")!="OK"
    with closing(Image(p,0)) as fs:
        assert fs.read("etc/pkg.conf",160)==old and fs.kind("PKG.CONF") is None
    print("ARM pkg: full card did not truncate an existing trusted setting")

if __name__=="__main__":
    os.umask(0o077)
    with tempfile.TemporaryDirectory() as d: tests(Path(d))
