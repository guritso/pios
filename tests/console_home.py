"""Run the actual ARM shell and physical console against disposable FAT cards."""
import os
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


class ConsoleHome(unittest.TestCase):
    def boot(self, provisioned=False, missing=False, dirty=False):
        if missing:
            path = None
        else:
            tmp = tempfile.TemporaryDirectory()
            self.addCleanup(tmp.cleanup)
            path = Path(tmp.name) / "card.img"
            subprocess.run(["mkfs.fat", "-C", "-F", "16", path, "16384"],
                           check=True, capture_output=True)
            if provisioned:
                with PyFatFS(str(path)) as fs:
                    fs.makedirs("/root/child")
                    fs.makedirs("/guest/nested")
                    fs.writebytes("/root/keep", b"keep this file")
            if dirty:
                # Mark both FAT16 copies dirty, preserving their agreement.
                # The guard must not attempt to provision a home on this card.
                with path.open("r+b") as image:
                    bpb = image.read(512)
                    reserved = struct.unpack_from("<H", bpb, 14)[0]
                    fat_size = struct.unpack_from("<H", bpb, 22)[0]
                    for copy in range(bpb[16]):
                        offset = (reserved + copy * fat_size) * 512 + 3
                        image.seek(offset)
                        flags = image.read(1)[0]
                        image.seek(offset)
                        image.write(bytes([flags & ~0x80]))
            self.original = path.read_bytes()
        v = Vita(path, auto_tmp=True)
        self.addCleanup(v.close)
        self.v, self.now = v, 40
        v.call("schedule", self.now)
        return path

    def step(self, event=None):
        if event is not None:
            self.v.events.append(event)
        self.now += 40
        self.v.call("schedule", self.now)

    def visible(self):
        self.v.call("refresh")
        return [r[2] for r in self.v.lines]

    def key(self, code):
        self.step(code)
        self.step(-code)

    def run_line(self, text):
        for char in text:
            self.step(256 + ord(char))
        self.key(13)
        for _ in range(18):
            self.step()
        rows = self.visible()
        self.assertTrue(rows, text)
        return rows

    def cwd(self, tty=0):
        v = self.v
        v.call("proc_shell_cwd", tty, v.buffer, 160)
        return bytes(v.cpu.mem_read(v.buffer, 160)).split(b"\0", 1)[0].decode()

    def expect_cd(self, command, directory):
        rows = self.run_line("clear")
        rows = self.run_line(command)
        self.assertEqual(self.cwd(), directory, rows)
        self.assertNotIn("OK", rows, rows)
        self.assertFalse(any("ENOENT" in r or "EINVAL" in r for r in rows), rows)

    def test_blank_card(self):
        path = self.boot()
        self.assertIn("~ $ ", self.visible())
        self.assertIn("/root", self.run_line("pwd"))
        self.assertIn("/root", self.run_line("echo $HOME"))
        self.expect_cd("cd /tmp", "/tmp")
        self.assertIn("/tmp $ ", self.visible())
        self.expect_cd("cd", "/root")
        self.assertIn("~ $ ", self.visible())
        # A newly initialized home must be a real directory on the FAT card.
        self.assertIn("root/", self.run_line("ls /sd"))
        self.v.close()
        self.assertNotEqual(path.read_bytes(), self.original)
        with PyFatFS(str(path)) as fs:
            spelling = next(name for name in fs.listdir("/") if name.casefold() == "root")
            self.assertTrue(fs.isdir("/" + spelling))
        subprocess.run(["fsck.fat", "-n", path], check=True, capture_output=True)
        # Re-opening the same backing image preserves the real home and does
        # not rewrite it. Disable fresh /tmp provisioning on this test boot.
        after = path.read_bytes()
        self.v = Vita(path, auto_tmp=False)
        self.addCleanup(self.v.close)
        self.now = 40
        self.v.call("schedule", self.now)
        self.assertIn("~ $ ", self.visible())
        self.assertIn("/root", self.run_line("pwd"))
        self.v.close()
        self.assertEqual(path.read_bytes(), after)

    def test_provisioned_card_and_home_variable(self):
        path = self.boot(provisioned=True)
        self.assertIn("~ $ ", self.visible())
        self.assertIn("/root", self.run_line("pwd"))
        self.assertIn("keep this file", self.run_line("cat keep"))
        self.expect_cd("cd ~/child", "/root/child")
        self.assertIn("~/child $ ", self.visible())
        self.expect_cd("cd", "/root")
        self.run_line("export HOME=/sd/guest")
        self.expect_cd("cd", "/sd/guest")
        self.expect_cd("cd ~/nested", "/sd/guest/nested")
        self.run_line("unset HOME")
        self.run_line("clear")
        rows = self.run_line("cd")
        self.assertIn("cd: HOME not set", rows)
        self.assertEqual(self.cwd(), "/sd/guest/nested")
        self.run_line("cd ~/nonexistent")
        self.assertEqual(self.cwd(), "/sd/guest/nested")
        # Additional physical terminals have independent login state.
        self.step(0x2b)
        self.key(ord("2"))
        self.step(-0x2b)
        self.assertIn("~ $ ", self.visible())
        self.assertIn("/root", self.run_line("pwd"))
        self.step(0x2b)
        self.key(ord("1"))
        self.step(-0x2b)
        self.assertEqual(self.cwd(), "/sd/guest/nested")
        self.v.close()
        with PyFatFS(str(path)) as fs:
            self.assertEqual(fs.readbytes("/root/keep"), b"keep this file")

    def test_missing_card(self):
        self.boot(missing=True)
        self.assertIn("/tmp $ ", self.visible())
        self.assertNotIn("~ $ ", self.visible())
        self.assertIn("/tmp", self.run_line("pwd"))
        self.assertIn("/root", self.run_line("echo $HOME"))
        self.run_line("cd")
        self.assertEqual(self.cwd(), "/tmp")
        self.assertIn("ENODEV", self.visible())
        self.assertEqual([row[2] for row in self.v.lines if row[3] == 0xf800], ["$"])
        self.assertIn("/tmp", self.run_line("pwd"))
        self.assertIn("/tmp $ ", self.visible())

    def test_dirty_card_home_not_created(self):
        path = self.boot(dirty=True)
        self.assertIn("/tmp $ ", self.visible())
        self.assertIn("/tmp", self.run_line("pwd"))
        self.assertIn("/root", self.run_line("echo $HOME"))
        self.v.close()
        self.assertEqual(path.read_bytes(), self.original,
                         "login mutated a FAT volume rejected by its guard")

    def test_remote_pty_login(self):
        card = self.boot(provisioned=True)
        v = self.v
        if "loop_start" not in v.addr:
            # The legacy unauthenticated test transport keeps its /tmp pane.
            sid = v.command("@open").split()[1]
            rpc = lambda s: v.command("@s" + sid + ":" + s)
            self.assertEqual(rpc("@pty 00180050"), "OK")
            rows = b""
            for _ in range(100):
                reply = rpc("@io")
                self.assertTrue(reply.startswith("+"), reply)
                rows += bytes.fromhex(reply[3:])
                if b"/tmp $ " in rows:
                    break
            self.assertEqual(rows, b"/tmp $ ")
            return
        # PAN uses the real OpenSSH client over the loopback-only test gateway.
        from emulator_ssh import EmulatorSSH
        v.close()
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        ssh = EmulatorSSH(state=Path(tmp.name) / "ssh", card_image=card,
                          build=os.environ.get("PIOS_ARM_BUILD", "build-pan-test"))
        self.addCleanup(ssh.close)
        self.v = v = ssh.boot()
        self.addCleanup(v.close)
        env = dict(os.environ, SSH_ASKPASS=str(ssh.askpass),
                   SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
        proc = subprocess.Popen(["ssh", "-F", str(ssh.config), "-tt", "pios-emulator"],
                                env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, start_new_session=True)

        def stop():
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)
            proc.stdin.close()
            proc.stdout.close()

        self.addCleanup(stop)
        os.set_blocking(proc.stdout.fileno(), False)
        now = 0

        def exchange(data, expected):
            nonlocal now
            if data:
                proc.stdin.write(data)
                proc.stdin.flush()
            received = bytearray()
            deadline = time.monotonic() + 120
            while time.monotonic() < deadline:
                now += 8
                ssh.step(v, now)
                received.extend(proc.stdout.read() or b"")
                if expected in received:
                    return bytes(received)
                if proc.poll() is not None:
                    break
                time.sleep(.0006)
            self.fail((expected, received))

        self.assertIn(b"~ $ ", exchange(b"", b"~ $ "))
        self.assertIn(b"\r\n/root\r\n", exchange(b"pwd\r", b"~ $ "))
        result = exchange(b"cd /tmp\r", b"/tmp $ ")
        self.assertNotIn(b"OK", result)
        self.assertIn(b"~ $ ", exchange(b"cd\r", b"~ $ "))
        self.assertIn(b"~/child $ ", exchange(b"cd ~/child\r", b"~/child $ "))
        self.assertIn(b"/root/child $ ", exchange(
            b"export HOME=/sd/guest\r", b"/root/child $ "))
        self.assertIn(b"~ $ ", exchange(b"cd\r", b"~ $ "))
        self.assertIn(b"/sd/guest\r\n", exchange(b"pwd\r", b"~ $ "))
        self.assertEqual(self.cwd(), "/root", "remote cwd changed local terminal")


if __name__ == "__main__":
    unittest.main()
