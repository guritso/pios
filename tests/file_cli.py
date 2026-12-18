"""Check file(1) against ARM descriptors and a disposable FAT16 image."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


class FileTests(unittest.TestCase):
    def test_types(self):
        v = Vita()
        self.addCleanup(v.close)
        cmd = v.command
        self.assertEqual(cmd("file /"), "/: directory")
        self.assertEqual(cmd("file -b /bin/sh"), "ELF 32-bit LSB executable, ARM")
        self.assertEqual(cmd("file --brief /proc/version"), "ASCII text")
        cmd("mkdir folder")
        self.assertEqual(cmd("file folder"), "folder: directory")
        cmd("touch sample.png")
        self.assertEqual(cmd("file sample.png"), "sample.png: empty")
        cmd("write sample.png hello")
        self.assertEqual(cmd("file sample.png"), "sample.png: ASCII text")
        cmd("write -x GIF89a")
        self.assertEqual(cmd("file -- -x"), "-x: GIF image data")
        self.assertIn("ENOENT", cmd("file missing"))
        self.assertIn("EINVAL", cmd("file -x"))
        self.assertIn("EINVAL", cmd("file -b"))

    def test_swap(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        card = Path(folder.name) / "card.img"
        subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                       check=True, capture_output=True)
        v = Vita(card)
        self.addCleanup(v.close)
        v.command("swapon /sd/test.swp 8M")
        v.command("swapoff")
        self.assertEqual(v.command("file -b /sd/test.swp"), "PiOS swap file, version 1")


if __name__ == "__main__":
    unittest.main()
