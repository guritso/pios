"""Exercise package management through the actual ARM user shell."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from pkg_fixture import RESIDENT, FIRST, compiled_manager
from bridge import wire_reply
from packages import packet_stream
from tty_wire import foreground_id


class PackageCLI(unittest.TestCase):
    def setUp(self):
        v = Vita()
        # These fixtures exercise the legacy bridge catalog.
        v.cpu.mem_write(v.addr["repo_source"], b"\0")
        self.addCleanup(v.close)
        self.cmd = v.command

    def transfer(self, name, action, data, versions):
        ticket = foreground_id(self.cmd("pkg -S " + name))
        self.assertEqual(self.cmd("@pkgpoll"), f"{ticket} pkg:{action}:{name}")
        for frame in packet_stream(ticket, data):
            self.assertEqual(self.cmd(frame), "OK")
        verb = "installed" if action == "install" else "updated"
        self.assertEqual(self.cmd("@wait " + ticket), f"done\n{verb} /bin/{name} {versions}")

    def test_help_and_catalog(self):
        for op in ("", "-Q", "-R", "-S"):
            output = self.cmd("pkg " + op + " --help")
            self.assertIn("Usage: pkg", output)
            self.assertLessEqual(max(map(len, output.splitlines())), 26)
            if op:
                self.assertEqual(self.cmd(f"pkg {op}h"), output)
        ticket = foreground_id(self.cmd("pkg --sync --list"))
        self.assertEqual(self.cmd("@poll"), f"{ticket} pkg:list")
        self.assertEqual(self.cmd(wire_reply(ticket, "hello@abcdef12 pkg@abcdef34")), "OK")
        self.assertEqual(self.cmd("@wait " + ticket), "done\nhello@abcdef12\npkg@abcdef34")
        self.assertIn("pkg -Syu", self.cmd("pkg -Syu --help"))
        self.assertEqual(self.cmd("pkg -Syu"), "Signed catalog required")
        self.assertEqual(self.cmd("@pkgpoll"), "")

    def test_page(self):
        ticket = foreground_id(self.cmd("pkg -Sl 2"))
        self.assertEqual(self.cmd("@poll"), f"{ticket} pkg:list:2")
        self.assertEqual(self.cmd(wire_reply(ticket, "hello@1.0.0 next=3")), "OK")
        self.assertEqual(self.cmd("@wait " + ticket), "done\nhello@1.0.0\nnext=3")
        self.assertEqual(self.cmd("pkg -Sl 0"), "EINVAL")

    def test_remove_and_override(self):
        self.assertEqual(self.cmd("pkg --version"), f"pkg {RESIDENT}")
        self.assertEqual(self.cmd("pkg -Q pkg"), f"pkg {RESIDENT}")
        hello = Path("build/hello.elf").read_bytes()
        self.transfer("hello", "install", hello, "1.0.0")
        self.transfer("hello", "update", hello.replace(b"PIOSV:1.0.0", b"PIOSV:1.2.3"), "1.0.0 -> 1.2.3")
        self.transfer("other", "install", hello.replace(b"PIOSV:", b"LEGACY"), "unknown")
        self.assertEqual(self.cmd("pkg --query"), f"pkg {RESIDENT}\nhello 1.2.3\nother unknown")
        self.assertIn("Usage", self.cmd("pkg remove hello extra"))
        self.assertIn("Usage", self.cmd("pkg -R --help"))
        self.assertEqual(self.cmd("pkg -Q hello"), "hello 1.2.3")
        self.assertEqual(self.cmd("pkg --remove hello"), "removed hello")
        self.assertEqual(self.cmd("pkg -Q hello"), "ENOENT")
        self.assertEqual(self.cmd("run /bin/hello"), "ENOENT")
        self.assertEqual(self.cmd("pkg remove hello"), "ENOENT")
        self.assertEqual(self.cmd("pkg -R ls"), "EROFS")
        self.assertEqual(self.cmd("pkg -Q"), f"pkg {RESIDENT}\nother unknown")
        self.transfer("pkg", "update", compiled_manager(FIRST), f"{RESIDENT} -> {FIRST}")
        self.assertEqual(self.cmd("pkg -V"), f"pkg {FIRST}")
        self.assertEqual(self.cmd("pkg -Q pkg"), f"pkg {FIRST}")
        self.assertEqual(self.cmd("pkg remove pkg"), "removed pkg")
        self.assertEqual(self.cmd("pkg --version"), f"pkg {RESIDENT}")
        self.assertEqual(self.cmd("pkg -Q pkg"), f"pkg {RESIDENT}")
        self.assertEqual(self.cmd("pkg -R pkg"), "EROFS")


if __name__ == "__main__":
    unittest.main()
