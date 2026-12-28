"""Real boot records and local MOTD suppression, through the ARM LCD renderer."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


class RecordingVita(Vita):
    """Observe actual submitted LCD frames, including the transient init screen."""
    def __init__(self, *args, **kwargs):
        self.drawn = []
        super().__init__(*args, **kwargs)

    def device(self, cpu, pc, size, name):
        frames = self.frames
        super().device(cpu, pc, size, name)
        if self.frames != frames:
            self.drawn.append(tuple(self.lines))


class ConsoleBoot(unittest.TestCase):
    def boot(self, motd, *, fstab=None, service=False, pending_mount=False):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        card = Path(folder.name) / "card.img"
        subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                       check=True, capture_output=True)
        # Provision the home first so this test isolates MOTD's read-only
        # behavior rather than the initial account-directory creation.
        with PyFatFS(str(card)) as fs:
            fs.makedir("/root")
            if motd is not None or fstab is not None:
                fs.makedir("/etc")
            if motd is not None:
                fs.writebytes("/etc/motd", motd)
            if fstab is not None:
                fs.writebytes("/etc/fstab", fstab)
            if pending_mount:
                fs.makedir("/PIOS-TMP")
                fs.writebytes("/PIOS-TMP/OWNER.PIO", b"PiOS temporary volume v1\r\n")
                for number in range(128):
                    fs.makedir(f"/PIOS-TMP/T{number:07X}")
        original = card.read_bytes()
        v = RecordingVita(card, auto_tmp=fstab is not None or pending_mount)
        self.addCleanup(v.close)
        if service:
            if "loop_start" not in v.addr:
                self.skipTest("PAN_TEST is required for real SSH startup")
            from pan_card import setup_record
            v.cpu.mem_write(v.buffer, os.urandom(32) + setup_record(b"\x01\x02\x03\x04\x05\x06", "test"))
            self.assertEqual(v.call("loop_start", v.buffer), 0)
        v.call("schedule", 40)
        v.call("refresh")
        if not service and not pending_mount:
            self.assertEqual(card.read_bytes(), original, "console boot modified its card")
        return v

    @staticmethod
    def rows(v):
        return "\n".join(row[2] for row in v.lines)

    @staticmethod
    def screen(frame):
        """Combine adjacent draw calls (the colored marker and normal label)."""
        lines = {}
        for x, y, text, _ in sorted(frame, key=lambda row: (row[1], row[0])):
            first, line = lines.get(y, (x, ""))
            col = (x - first) // 6
            lines[y] = (first, line.ljust(col)[:col] + text)
        return "\n".join(line for _, line in lines.values())

    def boot_frames(self, v):
        frames = [frame for frame in v.drawn if any(
            text == "[ OK ]" or text == "[FAILED]" or text == "[....]"
            or "PiOS ARM emulator" in text for _, _, text, _ in frame)]
        self.assertTrue(frames, v.drawn)
        for frame in frames:
            self.assertNotIn("$", self.screen(frame))
            for _, _, text, color in frame:
                if text == "[ OK ]":
                    self.assertEqual(color, 0x07e0)
                elif text == "[FAILED]":
                    self.assertEqual(color, 0xf800)
                elif color in (0x07e0, 0xf800):
                    self.fail(("unexpected colored boot label", text, color))
        return "\n".join(self.screen(frame) for frame in frames)

    def clean_terminal(self, v):
        rows = self.rows(v)
        for text in ("[ OK ]", "[FAILED]", "[....]", "PiOS ARM emulator",
                     "Started scheduler", "Started tty1"):
            self.assertNotIn(text, rows)
        self.assertIn("$", rows)
        return rows

    @staticmethod
    def raw_log(v):
        v.cpu.mem_write(v.buffer, b"\0")
        v.call("log_read", v.buffer, v.buffer + 256)
        return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0", 1)[0]

    def test_configured_motd(self):
        v = self.boot(b"Local MOTD\r\nCustom welcome")
        startup = self.boot_frames(v)
        self.assertIn("[ OK ] Started scheduler", startup)
        self.assertIn("[ OK ] Started tty1", startup)
        self.assertNotIn("Local MOTD", startup)
        self.assertNotIn("Custom welcome", startup)
        rows = self.clean_terminal(v)
        self.assertNotIn("Local MOTD", rows)
        self.assertNotIn("Custom welcome", rows)
        self.assertNotIn("help   # enter", rows)
        self.assertNotIn("* erase", rows)
        # The original diagnostic format is preserved, not replaced by UI tags.
        raw = self.raw_log(v)
        self.assertIn(b"kernel scheduler ready", raw)
        self.assertNotIn(b"[ OK ]", raw)
        # Later dmesg entries stay in the log and do not overwrite a prompt.
        v.cpu.mem_write(v.buffer, b"40 test after-boot\0")
        v.call("log_commit", v.buffer)
        v.call("refresh")
        self.assertNotIn("test after-boot", self.rows(v))
        # Try to page up through shell history. Boot rows are not in it.
        now = 80
        for key in (ord("#"), -ord("#"), ord("3"), -ord("3")):
            v.events.append(key)
            now += 40
            v.call("schedule", now)
        v.call("refresh")
        self.clean_terminal(v)

    def test_default_motd(self):
        self.assertNotIn("Welcome to PiOS.", self.rows(self.boot(None)))

    def test_empty_motd(self):
        v = self.boot(b"")
        self.assertIn("[ OK ] Started scheduler", self.boot_frames(v))
        rows = self.clean_terminal(v)
        self.assertNotIn("Welcome to PiOS.", rows)

    def test_actual_fstab_failure(self):
        v = self.boot(b"", fstab=b"invalid policy\n")
        startup = self.boot_frames(v)
        self.assertIn("[FAILED] Apply /etc/fstab", startup)
        self.assertIn("[ OK ] Started scheduler", startup)
        self.clean_terminal(v)

    def test_actual_ssh_startup(self):
        v = self.boot(b"", service=True)
        startup = self.boot_frames(v)
        self.assertIn("[....] Starting sshd", startup)
        self.assertIn("[ OK ] Started sshd", startup)
        self.assertLess(startup.index("[....] Starting sshd"),
                        startup.index("[ OK ] Started sshd"))
        self.clean_terminal(v)

    def test_pending_mount_does_not_enter_terminal_history(self):
        v = self.boot(b"", pending_mount=True)
        startup = self.boot_frames(v)
        self.assertIn("[....] Mounting /tmp", startup)
        self.assertNotIn("[ OK ] Mounted /tmp", startup)
        self.clean_terminal(v)
        # The real scan takes several scheduler turns. Switch away before it
        # completes; neither terminal receives boot output after handoff.
        now = 40
        def step(code=None):
            nonlocal now
            if code is not None:
                v.events.append(code)
            now += 40
            v.call("schedule", now)
        for code in (0x2b, ord("2"), -ord("2"), -0x2b):
            step(code)
        for _ in range(16):
            step()
        v.call("refresh")
        self.clean_terminal(v)
        for code in (0x2b, ord("1"), -ord("1"), -0x2b):
            step(code)
        v.call("refresh")
        self.clean_terminal(v)
        for _ in range(8):
            step()
        v.call("refresh")
        self.clean_terminal(v)
        self.assertIn(b"/tmp SD /PIOS-TMP/", self.raw_log(v))


if __name__ == "__main__":
    unittest.main()
