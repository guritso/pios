"""ARM integration: timer slices keep a busy app and board tasks moving."""
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from packages import PackagePump, publish
from tty_wire import foreground_id


class PreemptionTests(unittest.TestCase):
    def test_busy_bench_keeps_other_terminal_and_board_tasks_live(self):
        vita = Vita()
        vita.cpu.mem_write(vita.addr["repo_source"], b"\0")
        bench = Path("build/bench.elf")
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, {"PIOS_APP_CATALOG": tmp}):
            publish(Path(tmp), [f"bench={bench}"])
            install = foreground_id(vita.command("pkg install bench"))
            self.assertIsNotNone(install)
            pump = PackagePump()
            for _ in range(bench.stat().st_size // 40 + 6):
                pump.tick(vita.command)
                if pump.stream is None:
                    break
            self.assertEqual(vita.command("@wait " + install), "done\ninstalled /bin/bench 1.1.0")

        cwd = vita.command("pwd")
        job = foreground_id(vita.command("bench 256"))
        self.assertIsNotNone(job, "an interrupted command must return a foreground handle")
        self.assertTrue(int(job, 16) & 0x80000000)
        self.assertEqual(vita.command("@wait " + job), "pending")
        frames_before, user_before = vita.frames, vita.user_steps
        # Enter a command on the real virtual keypad while the remote job
        # stays CPU-bound. This drives keyboard, LCD, and another user shell.
        for i, key in enumerate([256 + ord(c) for c in "top"] + [13, -13], 1):
            vita.events.append(key)
            vita.call("schedule", i * 40)
        self.assertGreater(vita.frames, frames_before)
        self.assertGreater(vita.user_steps, user_before)
        first = [text for _, _, text, _ in vita.lines if text.startswith("top ")]
        self.assertTrue(first, vita.lines)
        vita.call("schedule", 1400)
        self.assertTrue(any(text.startswith("top ") and text not in first
                            for _, _, text, _ in vita.lines), vita.lines)
        self.assertEqual(vita.command("@wait " + job), "pending")

        # Repeated 4 ms quanta eventually finish the original job.
        done = ""
        for now in range(1410, 6500, 10):
            vita.call("schedule", now)
            done = vita.command("@wait " + job)
            if done.startswith("done\n"):
                break
        self.assertRegex(done, re.compile(r"^done\nCPU bench: 262144 iterations"))
        self.assertEqual(vita.command("pwd"), cwd)

        stress = foreground_id(vita.command("bench stress forever"))
        self.assertTrue(stress and int(stress, 16) & 0x80000000)
        samples = []
        for now in (6600, 7600, 8600, 9600, 10600, 11600):
            vita.call("schedule", now)
            samples.append(vita.command("@wait " + stress))
        self.assertIn("CPU stress started", "".join(samples))
        self.assertIn("iterations in ", "".join(samples))
        self.assertEqual(vita.command("@intr " + stress), "done\nECANCELED")
        self.assertEqual(vita.command("pwd"), cwd)


if __name__ == "__main__":
    unittest.main()
