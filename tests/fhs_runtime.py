"""User process entry points on ARM, never the handset or its SD card."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
from tty_wire import foreground_id, foreground_output, pending_status
from pyfatfs.PyFatFS import PyFatFS
import disks

class CardFixture(unittest.TestCase):
    def setUp(self):
        td=tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.path=Path(td.name)/"card.img"
        self.v=None
    def format(self,bits=16):
        subprocess.run(["mkfs.fat","-C","-F",str(bits),self.path,
                        str({12:1440,16:16384,32:65536}[bits])],check=True,capture_output=True)
    def stop(self):
        if self.v:
            self.v.close()
            self.v=None
    def boot(self,auto=True):
        self.stop()
        self.v=Vita(self.path,auto_tmp=auto)
    def cmd(self,line):
        answer=self.v.command(line)
        ticket=foreground_id(answer)
        for _ in range(256):
            if not ticket: return answer.strip()
            answer=self.v.command("@wait "+ticket)
            if pending_status(answer) is None: return foreground_output(answer).strip()
        self.fail(f"foreground timeout: {line}")
    def ticks(self,n):
        for i in range(n):
            self.v.call("schedule",(i+1)*10)
    def ok(self,*lines):
        for line in lines: self.assertEqual(self.cmd(line),"OK",line)
    def tearDown(self):
        self.stop()
        if self.path.exists():
            p=subprocess.run(["fsck.fat","-n",self.path],capture_output=True,text=True)
            self.assertEqual(p.returncode,0,p.stdout+p.stderr)

class Runtime(CardFixture):
    def test_card_root_overlay(self):
        self.format()
        with PyFatFS(str(self.path)) as fs:
            fs.makedir("PROC")
            fs.writebytes("PROC/HIDDEN",b"card")
            fs.writebytes("NOTE.TXT",b"hello")
        self.boot()
        self.assertEqual(self.cmd("cat /NOTE.TXT"),"hello")
        self.ok("mkdir /photos","write /photos/one saved")
        self.assertEqual(self.cmd("cat /sd/photos/one"),"saved")
        self.assertEqual(self.cmd("cat /sd/PROC/HIDDEN"),"card")
        self.assertNotEqual(self.cmd("cat /PROC/HIDDEN"),"card")
        self.assertNotEqual(self.cmd("write /TMP/OWNER.PIO bad"),"OK")
        self.assertEqual(self.cmd("write /sd/TMP/OWNER.PIO bad"),"EBUSY")
        listing=self.cmd("ls --all /").lower()
        self.assertIn("photos",listing)
        self.assertIn("note.txt",listing)
        for name in ("tmp","proc"):
            self.assertEqual(listing.count(name),1,listing)
        self.boot()
        self.assertEqual(self.cmd("cat /photos/one"),"saved")
        self.assertIn("/sd/tmp/T0000001",self.cmd("mount"))


    def test_owned_legacy_package_store_stays_in_place(self):
        self.format()
        with PyFatFS(str(self.path)) as fs:
            fs.makedirs("PIOS-TMP/PKG")
            fs.writebytes("PIOS-TMP/OWNER.PIO",b"PiOS temporary volume v1\r\n")
            fs.writebytes("PIOS-TMP/PKG/KEEP",b"legacy")
        self.boot()
        self.assertIn("/sd/tmp/T0000000",self.cmd("mount"))
        self.assertEqual(self.cmd("cat /sd/PIOS-TMP/PKG/KEEP"),"legacy")
        self.assertNotIn("pios-tmp",self.cmd("ls --all /").lower())
        self.assertEqual(self.cmd("cat /sd/tmp/PKG/KEEP"),"ENOENT")

    def test_without_card_private_runtime_and_shared_writer_lock(self):
        self.boot()
        self.ok("mkdir /run/demo","write /run/demo/service.lock A",
                "write /run/user/0/mine admin")
        holder=disks.Disks.hold_tmp(self,"/run/demo/service.lock",2)
        try:
            self.assertIn(self.cmd("write /run/demo/service.lock B"),("EBUSY","EAGAIN"))
        finally:
            disks.Disks.release_tmp(self,holder)
        self.assertEqual(self.cmd("cat /run/demo/service.lock"),"A")
        a="setpriv --reuid 1000 --regid 20 "
        b="setpriv --reuid 1001 --regid 20 "
        self.assertEqual(self.cmd(a+"/usr/bin/id"),"uid=1000 gid=20")
        self.ok(a+"write /run/user/1000/test private")
        self.assertEqual(self.cmd(a+"cat /run/user/1000/test"),"private")
        for path in ("/run/user/1000/test","/run/user/01000/test","/run/USER/1000/test",
                     "/run/user/1001/../1000/test","/run/demo/service.lock"):
            self.assertEqual(self.cmd(b+"cat "+path),"EACCES",path)
        self.assertEqual(self.cmd(a+"rmdir /run/user/1000"),"EACCES")
        self.assertEqual(self.cmd("mount /tmp sd"),"ENODEV")
        self.boot()
        self.assertEqual(self.cmd("cat /run/demo/service.lock"),"ENOENT")
        self.assertEqual(self.cmd("cat /run/user/0/mine"),"ENOENT")

    def test_full_run_does_not_prevent_dropping_privileges(self):
        self.boot()
        for i in range(150):
            rc=self.cmd(f"mkdir /run/f{i}")
            if rc=="ENOSPC": break
            self.assertEqual(rc,"OK")
        else: self.fail("64 KiB runtime never became full")
        restricted="setpriv --reuid 77 --regid 20 "
        self.assertEqual(self.cmd(restricted+"id"),"uid=77 gid=20")
        self.assertEqual(self.cmd(restricted+"mkdir /run/user/77"),"ENOSPC")
        self.ok("rmdir /run/f0")
        # The next setuid can provision it; repeated mkdir must be EEXIST.
        self.assertEqual(self.cmd(restricted+"mkdir /run/user/77"),"EEXIST")
        self.assertEqual(self.cmd("rmdir /run/USER/0"),"EBUSY")

    def test_persistent_siblings_homes_and_aliases(self):
        self.format()
        with PyFatFS(str(self.path)) as f:
            for d in ("etc","usr","usr/lib","usr/share","usr/share/tinystories","usr/share/tinystories/v1","var","var/lib","var/lib/pkg"): f.makedir(d)
            f.writebytes("etc/fstab",b"/swap none swap sw,size=8M 0 0\n")
            f.writebytes("usr/lib/probe",b"lib")
            f.writebytes("usr/share/tinystories/probe",b"resource")
            f.writebytes("usr/share/tinystories/v1/stories.q12",b"Q12")
            f.writebytes("usr/share/tinystories/v1/tokenizer.bin",b"TOK")
            f.writebytes("var/lib/pkg/admin",b"untouched")
            for d in ("etc/demo","var/lib/demo"): f.makedir(d)
            f.writebytes("etc/demo/dummy identity.txt",b"dummy only")
            f.writebytes("var/lib/demo/dummy counter.txt",b"synthetic")
            keyalias=f._get_dir_entry("etc/demo/dummy identity.txt").get_short_name()
            ctalias=f._get_dir_entry("var/lib/demo/dummy counter.txt").get_short_name()
        self.boot()
        self.assertEqual(self.cmd("swapon --show"),"/sd/swap 0/8192 KiB")
        self.assertEqual(self.cmd("cat /lib/probe"),"lib")
        a="setpriv --reuid 1000 --regid 20 "
        b="setpriv --reuid 1001 --regid 20 "
        self.ok(a+"mkdir /home/1000",a+"mkdir /home/1000/.config",
                a+"write /home/1000/.config/r private",
                "write /var/lib/demo/id stable","write /var/tmp/reboot durable",
                "mkdir /run/demo","write /run/demo/token volatile")
        self.assertEqual(self.cmd(a+"cat /usr/share/tinystories/probe"),"resource")
        listing=self.cmd(a+"ls /usr/share/tinystories/v1").lower()
        self.assertIn("stories.q12",listing)
        self.assertIn("tokenizer.bin",listing)
        self.assertEqual(self.cmd(a+"cat /usr/share/tinystories/v1/tokenizer.bin"),"TOK")
        self.assertEqual(self.cmd(a+"cat /lib/probe"),"lib")
        self.assertEqual(self.cmd(a+"write /usr/share/tinystories/probe no"),"EACCES")
        self.assertEqual(self.cmd(a+"cat /sd/usr/share/tinystories/probe"),"EACCES")
        self.assertEqual(self.cmd("cat /etc/demo/"+keyalias),"dummy only")
        self.assertEqual(self.cmd("cat /var/lib/demo/"+ctalias),"synthetic")
        for path in ("/etc/demo/"+keyalias,"/sd/ETC/DEMO/"+keyalias.upper(),
                     "/var/lib/demo/"+ctalias,"/sd/VAR/LIB/DEMO/"+ctalias.upper(),
                     "/run/demo/token","/RUN/DEMO/TOKEN"):
            # Denial occurs *before* FAT name or existence lookup.
            self.assertEqual(self.cmd(b+"cat "+path),"EACCES",path)
            self.assertEqual(self.cmd(b+"write "+path+" changed"),"EACCES",path)
        for path in ("/etc/demo","/sd/etc/demo","/var/lib/demo","/sd/var/lib/demo","/run/demo"):
            self.assertEqual(self.cmd(b+"ls "+path),"EACCES",path)
            self.assertEqual(self.cmd(b+"touch "+path+"/alien"),"EACCES",path)
        self.assertEqual(self.cmd(b+"cat /home/1000/.config/r"),"EACCES")
        self.assertEqual(self.cmd(a+"cat /sd/home/1000/.config/r"),"EACCES")
        self.assertEqual(self.cmd(a+"mv /home/1000 /home/1001"),"EACCES")
        self.assertEqual(self.cmd("write /sd/VAR/LIB/PKG/admin bad"),"EBUSY")
        self.assertEqual(self.cmd("mv /sd/VAR /sd/bad"),"EBUSY")
        self.assertEqual(self.cmd("cat /var/lib/pkg/admin"),"untouched")
        self.assertEqual(self.cmd("swapoff -a"),"Swap disabled")
        self.ok("umount /tmp","umount /sd")
        self.assertEqual(self.cmd("cat /run/demo/token"),"volatile")
        self.boot()
        self.assertEqual(self.cmd("cat /run/demo/token"),"ENOENT")
        for line,value in ((a+"cat /home/1000/.config/r","private"),
                           ("cat /var/tmp/reboot","durable"),("cat /var/lib/demo/id","stable"),
                           ("swapon --show","/sd/swap 0/8192 KiB")):
            self.assertEqual(self.cmd(line),value,line)
        self.stop()
        with PyFatFS(str(self.path),read_only=True) as f:
            names={n.lower():n for n in f.listdir("/")}
            self.assertTrue(f.isfile(names["swap"]))
            self.assertNotIn("swapfile",names)
            self.assertNotIn("run",names)

if __name__=="__main__":
    unittest.main()
