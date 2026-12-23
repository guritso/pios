"""Host companion: protocol and CLI tests. No live handset or desktop actions."""
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import console_companion as companion


FAKE_SSH = r'''
import json, os, sys
from pathlib import Path
sandbox = Path(os.environ["TEST_SANDBOX"])
with (sandbox / "sessions").open("a") as f:
    print(json.dumps(sys.argv[1:]), file=f)
def emit(s): sys.stdout.buffer.write(s); sys.stdout.buffer.flush()
emit(b"PiOS\r\n~ \x1b[31m$\x1b[0m ")
count = 0
command = bytearray()
while byte := sys.stdin.buffer.read(1):
    if byte != b"\r":
        command.extend(byte)
        continue
    line = bytes(command)
    command.clear()
    with (sandbox / "commands").open("a") as f: print(line.decode(), file=f)
    if line == b"exit": break
    emit(line + b"\r\n")
    if line == b"cat /proc/console-actions":
        count += 1
        if count == 1:
            data = b"v1 1\n1 previous"
        else:
            data = b"v1 3\n1 previous\n2 play-pause\n3 shot"
        emit(data.replace(b"\n", b"\r\n") + b"\r\n\r\n~ $ ")
        (sandbox / "polls").write_text(str(count))
    else:
        emit(b"EINVAL\r\n\r\n~ $ ")
'''


class JournalTest(unittest.TestCase):
    def test_prompt_with_status_color(self):
        for tail in (b"~ $ ", b"/etc # ", b"~ \x1b[31m$\x1b[0m "):
            self.assertTrue(companion.is_shell_prompt(tail))
        for tail in (b"~ $", b"~ \x1b[31m$", b"> ", b"~ $ another line"):
            self.assertFalse(companion.is_shell_prompt(tail))

    def test_parse_and_baseline(self):
        body = (b"cat /proc/console-actions\r\nv1 3\r\n1 shot\r\n"
                b"2 play-pause\r\n3 future-verb\r\n\r\n~ $ ")
        head, verbs = companion.snapshot(body)
        self.assertEqual((head, verbs), (3, ["shot", "play-pause", "future-verb"]))
        self.assertEqual(companion.advance(None, head, verbs), [])
        self.assertEqual(companion.advance(1, head, verbs), ["play-pause"])
        self.assertEqual(companion.advance(3, head, verbs), [])
        self.assertEqual(companion.snapshot(b"v1 0\r\n\r\n~ $ "), (0, []))

    def test_wrap_gaps_and_invalid_inputs(self):
        head, verbs = companion.snapshot(b"v1 1\n4294967295 shot\n0 next\n1 previous\n~ $ ")
        self.assertEqual(companion.advance(0xfffffffe, head, verbs), ["next", "previous"])
        self.assertEqual(companion.advance(0xfffffff0, head, verbs), [])
        for body in (b"v1 3\n0 shot\n~ $ ", b"v1 4294967296\n~ $ ",
                     b"v1 1\n1 unsafe;cmd\n~ $ ", b"EIO\n~ $ ",
                     b"v1 2\n1 shot\n\n2 next\n~ $ "):
            with self.subTest(body=body), self.assertRaises(ValueError):
                companion.snapshot(body)

    def test_fixed_local_commands(self):
        with patch.object(companion.shutil, "which", return_value="/stub"), \
             patch.object(companion.subprocess, "run") as run:
            companion.media("volume-up")
            self.assertEqual(run.call_args.args[0],
                             ["wpctl", "set-volume", "--limit", "1", "@DEFAULT_AUDIO_SINK@", "5%+"])
            companion.media("volume-down")
            self.assertEqual(run.call_args.args[0][-1], "5%-")
            with self.assertRaises(ValueError):
                companion.media("launch-shell")
        with patch.object(companion.shutil, "which", side_effect=lambda t: t == "busctl"), \
             patch.object(companion.subprocess, "run") as run:
            run.return_value.stdout = b":1.34 not-a-player\norg.mpris.MediaPlayer2.Example 123\n"
            companion.media("previous")
            self.assertEqual(run.call_args.args[0], ["busctl", "--user", "call",
                             "org.mpris.MediaPlayer2.Example", "/org/mpris/MediaPlayer2",
                             "org.mpris.MediaPlayer2.Player", "Previous"])


class CompanionCliTest(unittest.TestCase):
    def test_cli_only_observes_media_even_when_old_device_requests_capture(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            media = ('import json, os, sys\nfrom pathlib import Path\n'
                     'with (Path(os.environ["TEST_SANDBOX"]) / "media").open("a") as f:\n'
                     '    print(json.dumps(sys.argv[1:]), file=f)\n')
            for name, code in (("ssh", FAKE_SSH), ("playerctl", media)):
                path = tmp / name
                path.write_text(f"#!{sys.executable}\n" + code)
                path.chmod(0o700)
            args = [sys.executable, "-B", str(ROOT / "tools/console_companion.py"),
                    "--interval", "0.1", "-i", "test-key", "-F", "test-config",
                    "-p", "2222", "-o", str(tmp / "out"), "root@simulated"]
            env = dict(os.environ, PATH=str(tmp), TEST_SANDBOX=str(tmp))
            with subprocess.Popen(args, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  text=True) as proc:
                try:
                    for _ in range(100):
                        ticks = tmp / "polls"
                        if (ticks.exists() and int(ticks.read_text() or "0") >= 3) or proc.poll() is not None:
                            break
                        time.sleep(0.05)
                    else:
                        self.fail("host helper did not continue polling")
                finally:
                    if proc.poll() is None:
                        proc.send_signal(signal.SIGINT)
                    try:
                        stdout, stderr = proc.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.communicate()
                        raise
            self.assertEqual(proc.returncode, 0, stderr)
            self.assertNotIn("Saved ", stdout)
            self.assertFalse((tmp / "out").exists())
            self.assertLessEqual(set((tmp / "commands").read_text().splitlines()),
                                 {"cat /proc/console-actions", "exit"})
            self.assertEqual([json.loads(x) for x in (tmp / "media").read_text().splitlines()],
                             [["play-pause"]])
            sessions = [json.loads(x) for x in (tmp / "sessions").read_text().splitlines()]
            self.assertEqual(len(sessions), 1)
            for args in sessions:
                self.assertEqual(args[-2:], ["--", "root@simulated"])
                for setting in ("StrictHostKeyChecking=yes", "BatchMode=yes",
                                "ClearAllForwardings=yes", "ForwardAgent=no", "ControlPath=none"):
                    self.assertIn(setting, args)
                for flag, value in (("-F", "test-config"), ("-i", "test-key"), ("-p", "2222")):
                    self.assertEqual(args[args.index(flag) + 1], value)


if __name__ == "__main__":
    unittest.main()
