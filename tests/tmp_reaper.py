"""Mark-based scratch collection, cold boot and fault injection on a disposable FAT16."""
import shutil
import struct
import subprocess
import time
import unittest
from unittest.mock import patch
from pyfatfs.PyFatFS import PyFatFS
from fhs_runtime import CardFixture

class Reaper(CardFixture):
    def fresh(self):
        self.format()
        with PyFatFS(str(self.path)) as fs:
            fs.makedir("PIOS-TMP")
            fs.writebytes("PIOS-TMP/OWNER.PIO",b"PiOS temporary volume v1\r\n")
            fs.makedir("PIOS-TMP/PKG")
            fs.writebytes("PIOS-TMP/PKG/KEEP",b"legacy catalog")
            for n in (1,2):
                root=f"PIOS-TMP/T{n:07X}"
                fs.makedir(root)
                fs.writebytes(root+"/KEEP",b"unrelated data")
            fs.writebytes("PIOS-TMP/M0000002",b"not an ownership proof")
            fs.writebytes("SAFE.TXT",b"persistent")
        self.boot()
        self.assertIn("/sd/PIOS-TMP/T0000003",self.cmd("mount"))
        self.ok("mkdir /tmp/a","mkdir /tmp/a/b","write /tmp/a/b/here old")
        self.stop()

    def boot_to_expiry(self):
        self.boot(); self.stop()
        self.boot(); self.stop()
        self.boot()

    def preserve(self,fs):
        for n in (1,2):
            self.assertEqual(fs.readbytes(f"PIOS-TMP/T{n:07X}/KEEP"),b"unrelated data")
        self.assertEqual(fs.readbytes("PIOS-TMP/PKG/KEEP"),b"legacy catalog")
        self.assertEqual(fs.readbytes("SAFE.TXT"),b"persistent")
        self.assertEqual(fs.readbytes("PIOS-TMP/M0000002"),b"not an ownership proof")

    def test_stale_large_file_incremental_restart(self):
        self.fresh()
        big="PIOS-TMP/T0000003/BIG"
        with PyFatFS(str(self.path)) as fs: fs.writebytes(big,b"F"*(1<<20))
        self.boot_to_expiry()
        self.assertIn("T0000006",self.cmd("mount"))
        # The already-usable shell can run during GC; the GC cannot synchronously
        # free a 512-cluster file in one scheduler turn.
        self.assertEqual(self.cmd("echo alive"),"alive")
        snapshot=self.path.parent/"paused.img"
        for _ in range(100):
            self.ticks(40)
            # The CPU is paused between scheduler turns; open only a clone.
            shutil.copyfile(self.path,snapshot)
            with PyFatFS(str(snapshot),read_only=True) as fs:
                self.preserve(fs)
                if fs.exists(big) and 0<fs.getsize(big)<1<<20: break
        else: self.fail("could not interrupt after a bounded, synced truncation")
        self.stop()
        self.boot()
        self.ticks(1500)
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as fs:
            self.assertFalse(fs.exists("PIOS-TMP/T0000003"))
            self.assertFalse(fs.exists("PIOS-TMP/M0000003"))
            self.assertTrue(fs.exists("PIOS-TMP/T0000007"))
            self.preserve(fs)

    def test_interrupted_cleanup_stops_without_touching_foreign_data(self):
        self.fresh()
        self.boot_to_expiry()
        # Reject the very first write of the GC pass before it reaches the image.
        with patch.object(self.v.card,"write",side_effect=OSError("injected GC write fault")) as bad:
            self.ticks(700)
            self.assertEqual(bad.call_count,1)
        self.assertIn("I/O fault",self.cmd("mount"))
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as fs: self.preserve(fs)
        self.boot()
        self.ticks(700)
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as fs:
            self.assertFalse(fs.exists("PIOS-TMP/T0000003"))
            self.preserve(fs)

    def test_torn_rename_crosslink_refuses_cleanup_with_equal_mirrors(self):
        self.fresh()
        # Simulate a torn cross-namespace rename: both dirents reference the
        # very same chain, although both FAT mirrors match and are clean.
        with PyFatFS(str(self.path)) as fs: fs.writebytes("PIOS-TMP/T0000003/CROSS.TXT",b"")
        data=bytearray(self.path.read_bytes())
        a=data.index(b"SAFE    TXT"); b=data.index(b"CROSS   TXT")
        self.assertEqual(data.count(b"CROSS   TXT"),1)
        original=bytes(data[b+26:b+32])
        data[b+26:b+32]=data[a+26:a+32]
        self.path.write_bytes(data)
        self.boot_to_expiry()
        self.ticks(1500)
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as fs:
            self.assertEqual(fs.readbytes("PIOS-TMP/T0000003/CROSS.TXT"),b"persistent")
            self.assertTrue(fs.exists("PIOS-TMP/T0000003"))
            self.preserve(fs)
        # Remove only the intentionally injected alias in the synthetic image
        # so the common fsck -n teardown can check all other filesystem state.
        with self.path.open("r+b") as f:
            f.seek(b+26)
            self.assertEqual(f.read(6),bytes(data[a+26:a+32]))
            f.seek(b+26); f.write(original)

    def test_multiwindow_fat32_rejects_high_orphan_then_recovers(self):
        subprocess.run(["mkfs.fat","-C","-F","32","-s","1",self.path,"81920"],check=True,capture_output=True)
        self.boot();self.ok("write /tmp/a owned");self.stop()
        self.boot();self.stop();self.boot();self.stop()
        with self.path.open("r+b") as f:
            b=f.read(512)
            first=struct.unpack_from("<H",b,14)[0]
            fatsz=struct.unpack_from("<I",b,36)[0]
            total=struct.unpack_from("<I",b,32)[0]
            high=(total-first-b[16]*fatsz)//b[13]-3
            self.assertGreater(high,16384*8+2)
            loc=[(first+i*fatsz)*512+high*4 for i in range(b[16])]
            for pos in loc:
                f.seek(pos);self.assertEqual(f.read(4),b"\0"*4)
                f.seek(pos);f.write(b"\xff\xff\xff\x0f")
        self.boot()
        self.ticks(3500)
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as fs:
            self.assertTrue(fs.exists("PIOS-TMP/T0000000"))
        with self.path.open("r+b") as f:
            for pos in loc: f.seek(pos);f.write(b"\0"*4)
        start=time.monotonic()
        self.boot()
        self.ticks(3500)
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as fs:
            self.assertFalse(fs.exists("PIOS-TMP/T0000000"))
        print(f"FAT32 two-window clean scan + 3500 emulated scheduler turns: {time.monotonic()-start:.2f}s",flush=True)

    def test_full_card_background_gc_does_not_hide_ram_tmp(self):
        self.fresh()
        self.boot();self.stop()
        self.boot();self.stop()
        # Count usable FAT16 data clusters, excluding reserved FAT padding.
        raw=self.path.read_bytes()
        csize=raw[13]
        start=struct.unpack_from("<H",raw,14)[0]
        rootsecs=(struct.unpack_from("<H",raw,17)[0]*32+511)//512
        fatsz=struct.unpack_from("<H",raw,22)[0]
        data=start+raw[16]*fatsz+rootsecs
        total=struct.unpack_from("<H",raw,19)[0] or struct.unpack_from("<I",raw,32)[0]
        clusters=(total-data)//csize
        fat=struct.unpack_from(f"<{clusters}H",raw,start*512+4)
        with PyFatFS(str(self.path)) as fs: fs.writebytes("FILL",b"z"*(fat.count(0)*512*csize))
        self.boot()
        self.assertNotIn("/tmp FAT16",self.cmd("mount"))
        self.ok("write /tmp/local do_not_hide")
        self.ticks(2200)
        self.assertEqual(self.cmd("cat /tmp/local"),"do_not_hide")
        self.assertEqual(self.cmd("mount /tmp sd"),"EBUSY")
        self.ok("rm /tmp/local","mount /tmp sd")
        self.assertIn("/tmp FAT16",self.cmd("mount"))
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as fs: self.preserve(fs)

if __name__=="__main__": unittest.main()
