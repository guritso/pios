"""Real ARM prompt status on the physical LCD and SSH interactive PTY."""
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


RED = 0xf800
RED_DOLLAR = b"\x1b[31m$\x1b[0m"


class PromptStatus(unittest.TestCase):
    def fixture(self, enabled):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        path = root / "card.img"
        subprocess.run(["mkfs.fat", "-C", "-F", "16", str(path), "16384"],
                       check=True, capture_output=True)
        with PyFatFS(str(path)) as fs:
            fs.makedir("/root")
            fs.makedir("/etc")
            fs.writebytes("/etc/profile", f"PROMPT_STATUS_COLOR={int(enabled)}\n".encode())
        return root, path

    def local(self, enabled):
        _, card = self.fixture(enabled)
        v = Vita(card, auto_tmp=True)
        self.addCleanup(v.close)
        now = 0

        def step(event=None):
            nonlocal now
            if event is not None:
                v.events.append(event)
            now += 40
            v.call("schedule", now)

        def prompt(expected=None):
            v.call("refresh")
            # Only the live prompt row may carry its red status marker.
            red = [row[2] for row in v.lines if row[3] == RED]
            self.assertEqual(red, ["$"] if expected else [], v.lines)
            if expected:
                dollar = next(row for row in v.lines if row[3] == RED)
                self.assertEqual(dollar[1], max(row[1] for row in v.lines))
            return [row[2] for row in v.lines]

        def command(text, red=False):
            for char in text:
                step(256 + ord(char))
            step(13)
            step(-13)
            for _ in range(24):
                step()
            return prompt(red)

        step()
        prompt()
        for text, status in (("cd /inexistente", "1"),
                             ("cat /tmp/no", "1"), ("nothing_named_this", "127")):
            command("clear")
            command(text, enabled)
            self.assertIn(status, command("echo $?"))
        command("clear")
        self.assertIn("0", command("echo $?"))

    def test_lcd_enabled(self):
        self.local(True)

    def test_lcd_disabled(self):
        self.local(False)

    def remote(self, enabled):
        if "pan-test" not in os.environ.get("PIOS_ARM_BUILD", ""):
            self.skipTest("actual SSH listener requires PAN_TEST")
        from emulator_ssh import EmulatorSSH
        folder, card = self.fixture(enabled)
        ssh = EmulatorSSH(state=folder / "ssh", card_image=card,
                          build=os.environ["PIOS_ARM_BUILD"])
        self.addCleanup(ssh.close)
        v = ssh.boot()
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

        def exchange(data=b"", red=False):
            nonlocal now
            if data:
                proc.stdin.write(data + b"\r")
                proc.stdin.flush()
            expected = b"~ " + RED_DOLLAR + b" " if red else b"~ $ "
            received = bytearray()
            deadline = time.monotonic() + 120
            while time.monotonic() < deadline:
                now += 8
                ssh.step(v, now)
                received.extend(proc.stdout.read() or b"")
                if expected in received:
                    if not red:
                        self.assertNotIn(RED_DOLLAR, received, received)
                    return bytes(received)
                if proc.poll() is not None:
                    break
                time.sleep(.0006)
            self.fail((expected, received))

        exchange()
        for text, status in ((b"cd /inexistente", b"1"),
                             (b"cat /tmp/no", b"1"), (b"nothing_named_this", b"127")):
            exchange(text, enabled)
            self.assertIn(b"\r\n" + status + b"\r\n", exchange(b"echo $?"))
        self.assertIn(b"\r\n0\r\n", exchange(b"echo $?"))

    def test_ssh_enabled(self):
        self.remote(True)

    def test_ssh_disabled(self):
        self.remote(False)


if __name__ == "__main__":
    unittest.main()
