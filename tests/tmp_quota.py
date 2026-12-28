"""Test real FatFs allocation limits through PiOS ARM user syscalls."""
import os
import struct
import subprocess
import unittest
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS
from fhs_runtime import CardFixture

class Quota(CardFixture):
    def exercise(self,nearly_full):
        self.format(12)
        elf=self.path.parent/"quota.elf"
        subprocess.run(["clang","--target=arm-none-eabi","-fuse-ld=lld","-Os","-mthumb",
            "-march=armv5te","-ffreestanding","-nostdlib","-fno-pie","-fno-stack-protector",
            "-Iinclude","-Iusr","-Wl,-T,arch/arm/user.ld","-Wl,-e,_start","-Wl,-n",
            "-Wl,--strip-all","-Wl,--gc-sections","tests/tmp_quota_probe.c","usr/user_rt.c",
            "-o",str(elf)],check=True)
        with PyFatFS(str(self.path)) as fs:
            fs.writebytes("PROBE.ELF",elf.read_bytes())
            fs.writebytes("PROOF.BIN",b"\0"*12)
        raw=self.path.read_bytes()
        csec=raw[13]; rsv=struct.unpack_from("<H",raw,14)[0]
        total=struct.unpack_from("<H",raw,19)[0]
        dat=rsv+raw[16]*struct.unpack_from("<H",raw,22)[0]+(struct.unpack_from("<H",raw,17)[0]*32+511)//512
        clusters=(total-dat)//csec
        def entry(i):
            off=512*rsv+i+i//2
            v=struct.unpack_from("<H",raw,off)[0]
            return (v>>4) if i&1 else (v&0xfff)
        if nearly_full:
            free=sum(not entry(i) for i in range(2,clusters+2))
            with PyFatFS(str(self.path)) as fs:
                fs.writebytes("FILL",b"K"*((free-56)*csec*512))
        self.boot()
        before=self.cmd("mount").splitlines()[0]
        self.assertRegex(before,r"quota=512B/[^ ]+")
        self.assertEqual(self.cmd("/sd/PROBE.ELF"),"QUOTA PASS")
        self.assertEqual(self.cmd("mount").splitlines()[0],before)
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as fs:
            a,b,c=struct.unpack("<III",fs.readbytes("PROOF.BIN"))
            limit=((clusters//8)-1)*csec*512
            if nearly_full: self.assertLess(a,56*csec*512)
            else: self.assertEqual(a,limit)
            self.assertLessEqual(b,a)
            if nearly_full: self.assertEqual(b, a-4096)  # persistent writer spent its reserve
            else: self.assertEqual(b,a)
            self.assertEqual(c, a-8192 if nearly_full else a)  # published data no longer charged
            self.assertEqual(fs.getsize("KEEP.BIN"),4096)
            self.assertEqual(fs.getsize("EXPORT.BIN"),4096)
    def test_aggregate_quota_and_refunds(self):
        self.exercise(False)
    def test_actual_free_clusters_reserved_for_persistence(self):
        self.exercise(True)
if __name__=="__main__": unittest.main()
