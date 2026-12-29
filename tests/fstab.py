"""PiOS fstab boot and reload tests using disposable FAT volumes only."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


class Fstab(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "card.img"
        subprocess.run(["mkfs.fat", "-C", "-F", "16", self.path, "16384"],
                       check=True, capture_output=True)
        self.v = None

    def boot(self, auto=True):
        if self.v:
            self.v.close()
        self.v = Vita(self.path, auto_tmp=auto)
        self.cmd = self.v.command

    def tearDown(self):
        if self.v:
            self.v.close()
        subprocess.run(["fsck.fat", "-n", self.path], check=True, capture_output=True)

    def test_persistent_swap(self):
        self.boot()
        self.assertNotIn("/etc", self.cmd("ls /"))
        self.assertEqual(self.cmd("swapon -a"), "ENOENT")
        self.assertEqual(self.cmd("mkdir /etc"), "OK")
        self.assertIn("/etc", self.cmd("ls /"))
        line = "/sd/swapfile none swap sw,size=8M 0 0"
        self.assertEqual(self.cmd("write /etc/fstab " + line), "OK")
        self.assertEqual(self.cmd("cat /sd/etc/fstab"), line)
        self.assertEqual(self.cmd("mount -a"), "OK")
        self.assertEqual(self.cmd("swapon --show"), "No active swap")
        for _ in range(2):
            self.assertEqual(self.cmd("swapon -a"), "OK")
            self.assertEqual(self.cmd("swapon --show"), "/sd/swapfile 0/8192 KiB")
        self.assertEqual(self.cmd("swapoff -a"), "Swap disabled")
        self.boot()
        self.assertEqual(self.cmd("cat /etc/fstab"), line)
        self.assertEqual(self.cmd("swapon --show"), "/sd/swapfile 0/8192 KiB")
        self.assertIn("/sd/tmp/", self.cmd("mount"))

    def test_mount_swap_and_noauto(self):
        with PyFatFS(str(self.path)) as fs:
            fs.makedir("etc")
            fs.writebytes("etc/fstab", b"# test\r\n/sd\t/tmp vfat defaults 0 0\r\n"
                          b"ram none swap sw,size=64K # RAM only\n"
                          b"/sd/swapfile none swap noauto 0 0")
        self.boot(auto=False)
        self.assertEqual(self.cmd("swapon -a"), "OK")
        self.assertEqual(self.cmd("swapon --show"), "RAM 0/64 KiB")
        self.assertNotIn("/sd/tmp/", self.cmd("mount"))
        self.assertEqual(self.cmd("mount -a"), "OK")
        self.assertIn("/sd/tmp/", self.cmd("mount"))
        self.boot()
        self.assertEqual(self.cmd("swapon --show"), "RAM 0/64 KiB")
        self.assertNotIn("swapfile", self.cmd("ls /sd").lower())
        self.assertEqual(self.cmd("write /etc/fstab /sd /tmp vfat noauto 0 0"), "OK")
        self.boot()
        self.assertEqual(self.cmd("mount -a"), "OK")
        self.assertNotIn("/sd/tmp/", self.cmd("mount"))

    def test_refuse_oversize_and_protect_existing_file(self):
        with PyFatFS(str(self.path)) as fs:
            fs.makedir("etc")
            fs.writebytes("etc/fstab", b"ram none swap sw\n#" + b"x" * 500)
        self.boot()
        self.assertEqual(self.cmd("swapon -a"), "E2BIG")
        self.assertEqual(self.cmd("swapon --show"), "No active swap")
        self.assertEqual(self.cmd("write /sd/note keep"), "OK")
        line = "write /etc/fstab /sd/note none swap sw"
        self.assertEqual(self.cmd(line), "OK")
        self.assertEqual(self.cmd("swapon -a"), "EEXIST")
        self.assertEqual(self.cmd(line + ",nofail"), "OK")
        self.assertEqual(self.cmd("swapon -a"), "OK")
        self.assertEqual(self.cmd("swapon --show"), "No active swap")
        self.assertEqual(self.cmd("cat /sd/note"), "keep")

    def test_invalid_table_applies_nothing(self):
        with PyFatFS(str(self.path)) as fs:
            fs.makedir("etc")
            fs.writebytes("etc/fstab", b"ram none swap defaults\n/sd/bad none swap size=9M")
        self.boot()
        self.assertEqual(self.cmd("swapon -a"), "EINVAL")
        self.assertEqual(self.cmd("swapon --show"), "No active swap")
        self.assertNotIn("/sd/tmp/", self.cmd("mount"))
        for bad in ("ram none swap size=0", "/sd/../tmp/file none swap sw",
                    "/sd/pios-tmp/x none swap sw", "/sd/TMP/x none swap sw", "ram none swap unknown"):
            self.assertEqual(self.cmd("write /etc/fstab " + bad), "OK")
            self.assertEqual(self.cmd("swapon -a"), "EINVAL")


if __name__ == "__main__":
    unittest.main()
