"""Host monitor contention tests. No Bluetooth or physical device is used."""
import io
import os
import pty
import select
import signal
import socket
import subprocess
import sys
import tempfile
import termios
import time
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import console
import views
from arm import Vita
from bridge import wire_reply
from term_sessions import Terminals


class TopTests(unittest.TestCase):
    def test_monitor_drains_deferred_output(self):
        replies = ["\x1equeued 800001f0", "pending\n\x1elog to", "pending",
                   "pending\nWaiting for data", "pending\n\x1elog p 8000 ms\n",
                   "done\nram 3231 371 2860"]
        with patch("console.query", side_effect=replies) as query, patch("console.time.sleep") as sleep:
            result = console.monitor_query(None, "top")
        self.assertEqual(result, "top 8000 ms\nram 3231 371 2860")
        self.assertEqual(sleep.call_count, 2)
        self.assertEqual([c.args[1] for c in query.call_args_list],
                         ["top"] + ["@wait 800001f0"] * 5)

    def test_top_accepts_fragmented_sample(self):
        waits = iter(["pending\n\x1elog top 8000 ms\n", "done\nram 3231 371 2860"])
        def query(_, cmd):
            if cmd == "@wait 800001f0":
                return next(waits)
            return {"help": "top", "top": "\x1equeued 800001f0",
                    "procs 0": "PID PPID", "ps": "TID TASK"}[cmd]

        output = io.StringIO()
        with patch("console.query", side_effect=query), redirect_stdout(output):
            self.assertIsNone(console.run(None, "top", True))
        self.assertIn("top - up 00:00:08", output.getvalue())
        self.assertIn("371 KiB used", output.getvalue())

    def test_monitor_keeps_output_with_empty_tail(self):
        for command in ("ps", "procs 0", "cpu", "help", "ls /", "mount", "pwd"):
            with self.subTest(command=command), patch("console.query", side_effect=[
                    "\x1equeued 80000001", "pending\n\x1elog first\n", "pending\n\x1elog last", "done\n"]):
                self.assertEqual(console.monitor_query(None, command), "first\nlast")

    def test_monitor_decodes_split_bytes_after_assembly(self):
        with patch("console.query", side_effect=[
                "\x1equeued 80000002", "pending\n\x1ehex c3", "pending\n\x1ehex a9", "done\n.txt"]):
            self.assertEqual(console.monitor_query(None, "ls /"), "é.txt")

    def test_monitor_interrupts_only_its_unfinished_ticket(self):
        for part, error in (("x", TimeoutError), ("x" * 65537, console.MonitorSampleError)):
            with self.subTest(error=error), patch("console.query", side_effect=[
                    "\x1equeued 80000003", "pending\n\x1elog " + part, OSError()]) as query, \
                    patch("console.time.monotonic", side_effect=[0, 13]):
                with self.assertRaises(error):
                    console.monitor_query(None, "top")
                self.assertEqual(query.call_args.args[1], "@intr 80000003")

    def test_vita_top_shows_exact_swap_sample_and_legacy_absence(self):
        mem = "mem arm heap 528040 B free 500548 B pages 593/647"
        base = f"top 8000 ms\n{mem}"
        cases = [
            ("swap 80 24 256 2048 8192", ["VRAM    24 KiB / 256 KiB used", "Swap SD 2 MiB / 8 MiB used"]),
            ("swap 0 0 256 0 8192", ["VRAM    0 KiB / 256 KiB used", "Swap SD 0 KiB / 8 MiB used"]),
            ("swap 0 0 0 0 0", []),
            ("swap 64 4 256 0 0", ["VRAM    4 KiB / 256 KiB used"]),
            ("swap 0 0 0 12 1024", ["Swap SD 12 KiB / 1 MiB used"]),
            ("", []),  # no telemetry in an older firmware
            ("swap 80 24 256 2048", []),  # incomplete packet
            ("swap 80 257 256 2048 8192", []),  # impossible occupied size
        ]
        for record, swap in cases:
            with self.subTest(record=record):
                replies = {"help": "top", "top": f"{base}\n{record}",
                           "procs 0": "PID PPID", "ps": "TID TASK"}
                out = io.StringIO()
                with patch("console.query", side_effect=lambda _, cmd: replies[cmd]), redirect_stdout(out):
                    console.run(None, "top", True)
                frame = out.getvalue().splitlines()
                self.assertIn("RAM     3.03 MiB managed, 243 KiB used, 2.79 MiB avail", frame)
                self.assertFalse(any(s.startswith(("Heap ", "RAM pool ")) for s in frame))
                self.assertEqual([s for s in frame if s.startswith(("VRAM ", "Swap SD "))], swap)

    def test_ram_snapshot_takes_precedence_over_legacy(self):
        import views
        ram = views._memory_rows(["mem arm heap 528040 B free 500548 B pages 593/647",
                                  "ram 3231 371 2860"])
        self.assertEqual(ram, ["RAM     3.16 MiB managed, 371 KiB used, 2.79 MiB avail"])
        self.assertEqual(views._memory_rows(["ram 3231 100 2860"]), ["RAM     unavailable"])

    def test_busy_at_each_probe(self):
        for collision in ("help", "help 2", "top", "cpu", "procs 0", "ps", "cpu 0"):
            with self.subTest(collision=collision):
                replies = {"help": "top\n[offset 2]", "help 2": "cpu", "top": "top 8000",
                           "cpu": "CPU sampling", "cpu 0": "CPU ticks 8000", "procs 0": "PID PPID", "ps": "TID TASK"}
                busy = True
                calls = []

                def query(_, command):
                    nonlocal busy
                    calls.append(command)
                    if command == collision and busy:
                        busy = False
                        return console.BUSY
                    return replies[command]

                out = io.StringIO()
                with patch("console.query", side_effect=query), redirect_stdout(out), \
                     patch("console.time.sleep", side_effect=[None, KeyboardInterrupt()]):
                    with self.assertRaises(KeyboardInterrupt):
                        console.run(None, "top", False)
                self.assertIn("top paused:", out.getvalue())
                self.assertEqual(out.getvalue().count("top - up"), 1)
                self.assertNotIn("EBUSY", out.getvalue())
                self.assertFalse(any(cmd.startswith("@") for cmd in calls))

    def test_invalid_sample_recovers_and_logs_without_reply_body(self):
        tops = iter(("top 7999", "EIO: hidden detail", "EIO: hidden detail", "top 8000"))
        replies = {"help": "top", "procs 0": "PID PPID", "ps": "TID TASK"}
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as state, \
             patch.dict(os.environ, XDG_STATE_HOME=state), redirect_stdout(out), \
             patch("console.query", side_effect=lambda _, cmd: next(tops) if cmd == "top" else replies[cmd]), \
             patch("console.time.sleep", side_effect=[None, None, None, KeyboardInterrupt()]):
            with self.assertRaises(KeyboardInterrupt):
                console.run_top(None, False)
            log = Path(state) / "pios/log/console.log"
            recorded = log.read_text()
            self.assertEqual(log.stat().st_mode & 0o777, 0o600)
            self.assertEqual(recorded.count("sample-failed phase=top reason=EIO"), 1)
            self.assertIn("resumed sample-ok", recorded)
            self.assertNotIn("hidden detail", recorded + out.getvalue())
        self.assertEqual(out.getvalue().count("top - up"), 2)

    def test_transport_failure_records_probe_and_errno(self):
        with tempfile.TemporaryDirectory() as state, patch.dict(os.environ, XDG_STATE_HOME=state), \
             patch("console.query", side_effect=["top", ConnectionResetError(104, "hidden detail")]):
            with self.assertRaises(ConnectionResetError):
                console.run_top(None, False)
            log = (Path(state) / "pios/log/console.log").read_text()
            self.assertIn("closed phase=top error=ConnectionResetError errno=104", log)
            self.assertNotIn("hidden detail", log)

    def test_cpu_ranking_refreshes_across_pages(self):
        procs = "PID PPID STATE TTY TICKS NAME\n" + "\n".join(
            f"{pid} 0 run remote 0 p{pid}" for pid in (31, 9, 4, 2, 3, 32)
        )
        def ordered(frame):
            return [int(line.split()[0]) for line in frame.splitlines() if line.split() and line.split()[0].isdigit()]

        first = views.cpu_counters({
            "cpu 0": "CPU ticks 1000\n2 0 16\n3 0 16\n4 0 16\n9 0 16\n[offset 4]",
            "cpu 4": "CPU ticks 1050\n31 0 16",
        }.__getitem__)
        second = views.cpu_counters({
            "cpu 0": "CPU ticks 2000\n2 50 16\n3 50 16\n4 9 16\n9 100 16\n[offset 4]",
            "cpu 4": "CPU ticks 2050\n31 730 16",
        }.__getitem__)
        third = dict(second, **{"2": (3000, 750, 16), "31": (3050, 930, 16)})
        def rank(previous, current):
            return ordered(views.top("top 1000", procs, "", "", counters=views.counter_usage(previous, current)))
        self.assertEqual(rank({}, first), [2, 3, 4, 9, 31, 32])
        self.assertEqual(rank(first, second), [31, 9, 2, 3, 4, 32])
        self.assertEqual(rank(second, third), [2, 31, 3, 4, 9, 32])
        legacy = "CPU proc 9.9% loop 90.1%\nPID CPU% MS KiB\n9 9.9 99 16\n4 0.0 0 16"
        self.assertEqual(ordered(views.top("top 1000", procs, "", legacy)), [9, 4, 2, 3, 31, 32])

    def test_process_pages(self):
        head = "PID PPID STATE TTY TICKS NAME"
        a, b = "1 0 run pts1 4 sh", "2 0 run pts2 5 sh"
        pages = {"procs 0": f"{head}\n{a}\n[offset 1]",
                 "procs 1": f"{head}\n{a}\n{b}"}
        self.assertEqual(views.process_table(pages.__getitem__), (f"{head}\n{a}\n{b}", False))
        pages["procs 1"] += "\n[offset 1]"
        self.assertEqual(views.process_table(pages.__getitem__), (f"{head}\n{a}\n{b}", True))
        old = {"procs 0": "EINVAL", "procs": f"{head}\n{a}"}
        self.assertEqual(views.process_table(old.__getitem__), (old["procs"], False))

    def test_short_sample_preserves_scroll_target(self):
        view = console.Fullscreen(0)
        size = os.terminal_size((25, 5))
        with patch("console.shutil.get_terminal_size", return_value=size), redirect_stdout(io.StringIO()):
            view.lines = ["line " + str(i) for i in range(20)]
            view.keys(b"\x1b[B" * 8)
            self.assertEqual(view.layout()[2], 8)
            view.lines = ["temporarily shorter"]
            self.assertEqual(view.layout()[2], 0)
            view.lines = ["line " + str(i) for i in range(20)]
            self.assertEqual(view.layout()[2], 8)
            view.keys(b"\x1bOA" * 50)
            self.assertEqual(view.layout()[2], 0)

    def test_arm_monitor_in_scrolling_pty(self):
        vita = Vita()
        self.addCleanup(vita.close)
        for _ in range(12):
            self.assertTrue(vita.command("@open").startswith("tty "))
        with tempfile.TemporaryDirectory() as home, socket.socket(
            socket.AF_UNIX, socket.SOCK_SEQPACKET
        ) as listener:
            address = Path(home) / ".local/state/pios/console.sock"
            address.parent.mkdir(parents=True)
            listener.bind(str(address))
            listener.listen(8)
            listener.setblocking(False)
            mux = Terminals(listener)
            self.addCleanup(mux.clear)
            master, slave = pty.openpty()
            self.addCleanup(os.close, master)
            self.addCleanup(os.close, slave)
            old = termios.tcgetattr(slave)
            termios.tcsetwinsize(slave, (5, 45))
            env = dict(os.environ, HOME=home)
            env.pop("LINES", None)
            env.pop("COLUMNS", None)
            for interrupt in (False, True):
                child = subprocess.Popen([sys.executable, "-B", str(ROOT / "tools/console.py"), "top"],
                                         env=env, stdin=slave, stdout=slave, stderr=slave)
                output = bytearray()

                def until(predicate):
                    deadline = time.monotonic() + 12
                    while not predicate():
                        self.assertLess(time.monotonic(), deadline, repr(bytes(output)[-300:]))
                        mux.poll(vita.command, .01)
                        if select.select([master], [], [], 0)[0]:
                            output.extend(os.read(master, 65536))

                try:
                    until(lambda: b"1-4/" in output)
                    self.assertFalse(termios.tcgetattr(slave)[3] & (termios.ECHO | termios.ICANON))
                    if interrupt:
                        child.send_signal(signal.SIGINT)
                    else:
                        os.write(master, b"\x1b[")
                        time.sleep(.03)
                        os.write(master, b"B")
                        until(lambda: output.count(b"2-5/") >= 2)  # survive next sample
                        os.write(master, b"\x1bOA")
                        until(lambda: output.count(b"1-4/") >= 2)
                        os.write(master, b"\x1b[B" * 100)
                        until(lambda: b"Kernel tasks" in output or b"remoted" in output)
                        os.write(master, b"q")
                    until(lambda: child.poll() is not None and b"\x1b[?1049l" in output)
                    self.assertEqual(child.returncode, 130 if interrupt else 0)
                    self.assertEqual(termios.tcgetattr(slave), old)
                    self.assertNotIn(b"^[[", output)
                finally:
                    if child.poll() is None:
                        child.kill()
                    child.wait(timeout=3)

    def test_two_legacy_console_processes(self):
        vita = Vita()
        with tempfile.TemporaryDirectory() as home, socket.socket(
            socket.AF_UNIX, socket.SOCK_SEQPACKET
        ) as listener:
            address = Path(home) / ".local/state/pios/console.sock"
            address.parent.mkdir(parents=True)
            listener.bind(str(address))
            listener.listen(4)

            def client(*args):
                return subprocess.Popen(
                    [sys.executable, "-B", str(ROOT / "tools/console.py"), "--shared", *args],
                    env=dict(os.environ, HOME=home), stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE, text=True
                )

            top = client("top")
            pkg = None
            collided = resumed = False
            try:
                deadline = time.monotonic() + 15
                while time.monotonic() < deadline:
                    if resumed and pkg.poll() is not None:
                        break
                    if not select.select([listener], [], [], 0.1)[0]:
                        continue
                    peer, _ = listener.accept()
                    with peer:
                        command = peer.recv(256).decode()
                        reply = vita.command(command)
                        peer.sendall((reply + "\n").encode())
                    if command == "ps" and pkg is None:
                        pkg = client("--once", "pkg list")
                    elif command == "top" and reply == console.BUSY and not collided:
                        collided = True
                        ticket, name = vita.command("@poll").split()
                        self.assertEqual(name, "pkg:list")
                        self.assertEqual(vita.command(wire_reply(ticket, "bench@12345678")), "OK")
                    elif command == "ps" and collided and reply != console.BUSY:
                        resumed = True
                    self.assertFalse(command.startswith("@intr "))
                self.assertTrue(collided, "two clients never overlapped")
                self.assertTrue(resumed, "monitor did not resume after pkg finished")
                result, err = pkg.communicate(timeout=2)
                self.assertEqual((pkg.returncode, result.strip(), err), (0, "bench@12345678", ""))
                self.assertIsNone(top.poll())
                # Sending the ps reply does not mean the client has rendered it.
                # Wait for the resumed frame before interrupting the monitor.
                rendered = bytearray()
                while rendered.count(b"Kernel tasks") < 2:
                    ready, _, _ = select.select([top.stdout], [], [], 2)
                    self.assertTrue(ready, "timed out waiting for resumed top frame")
                    chunk = os.read(top.stdout.fileno(), 4096)
                    self.assertTrue(chunk, "top closed stdout before resuming")
                    rendered.extend(chunk)
                top.send_signal(signal.SIGINT)
                remaining, err = top.communicate(timeout=3)
                frames = rendered.decode() + remaining
                self.assertEqual(err, "")
                self.assertEqual(top.returncode, 130)
                self.assertIn("top paused:", frames)
                self.assertGreaterEqual(frames.count("Kernel tasks"), 2)
            finally:
                for child in (top, pkg):
                    if child is not None and child.poll() is None:
                        child.kill()
                        child.communicate()


if __name__ == "__main__":
    unittest.main()
