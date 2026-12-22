"""Per-tab clients, real ARM shells, concurrent jobs and lifecycle."""
import contextlib
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from arm import Vita
from bridge import wire_reply
from packages import PackagePump, publish
from term_sessions import OPENED, Terminals
from tty_wire import command_allowed, foreground_id


class TerminalCases(unittest.TestCase):
    def setUp(self):
        self.v = Vita()
        self.v.cpu.mem_write(self.v.addr["repo_source"], b"\0")
        self.addCleanup(self.v.close)
        # Put the permanent pane into its idle state before measuring resources.
        self.assertEqual(self.v.command("tty"), "remote")
        self.baseline = self.v.call("page_free_count")

    def tty(self):
        reply = self.v.command("@open")
        self.assertRegex(reply, OPENED)
        return reply.split()[1]

    def rpc(self, sid, line):
        return self.v.command(f"@s{sid}:{line}")

    def test_bounds_routing_and_cleanup(self):
        a, b, c = (self.tty() for _ in range(3))
        extra = [self.tty() for _ in range(13)]
        self.assertEqual(self.rpc(extra[-1], "tty"), "pts16")
        self.assertEqual(self.rpc(extra[-1], "echo independent"), "independent")
        offset, rows = 0, []
        while True:
            page = self.rpc(extra[-1], f"procs {offset}")
            self.assertTrue(page.startswith("PID PPID STATE TTY TICKS NAME"), page)
            data, _, cursor = page.partition("\n[offset ")
            rows.extend(data.splitlines()[1:])
            if not cursor:
                break
            updated = int(cursor.rstrip("]"))
            self.assertGreater(updated, offset)
            offset = updated
        self.assertEqual(sum(" pts" in line and line.endswith(" sh") for line in rows), 16)
        self.assertTrue(any("pts16" in line for line in rows))
        self.assertEqual([self.rpc(s, "tty") for s in (a, b, c)], ["pts1", "pts2", "pts3"])
        self.assertEqual(self.rpc(a, "cd /"), "OK")
        self.assertEqual(self.rpc(a, "pwd"), "/")
        self.assertEqual(self.rpc(b, "pwd"), "/tmp")
        self.assertEqual(self.rpc(a, "PATH="), "OK")
        self.assertEqual(self.rpc(a, "pwd"), "ENOENT: help")
        self.assertEqual(self.rpc(a, "/bin/pwd"), "/")
        self.assertEqual(self.rpc(b, "echo " + "x" * 106), "x" * 106)
        job = foreground_id(self.rpc(b, "pkg list"))
        self.assertIsNotNone(job)
        self.assertEqual(self.rpc(c, "@wait " + job), "ENOENT")
        self.assertEqual(self.rpc(c, "@intr " + job), "ENOENT")
        self.assertEqual(self.rpc(c, "@reset-ttys"), "EINVAL")
        self.assertEqual(self.v.command("@poll"), job + " pkg:list")
        self.assertEqual(self.rpc(b, "@close"), "OK")
        self.assertEqual(self.rpc(b, "tty"), "ENOTCONN: terminal closed")
        self.assertEqual(self.v.command(wire_reply(job, "late")), "ENOENT")
        reopened = self.tty()
        self.assertNotEqual(reopened, b)
        self.assertEqual(self.rpc(reopened, "tty"), "pts2")
        self.assertEqual(self.rpc(reopened, "pwd"), "/tmp")
        self.assertEqual(self.v.command("@reset-ttys"), "OK")
        self.assertEqual(self.rpc(a, "@close"), "ENOTCONN: terminal closed")
        self.assertEqual(self.v.call("page_free_count"), self.baseline)
        # A link drop cleans even if the local bridge cannot send close packets.
        again = self.tty()
        self.assertIsNotNone(foreground_id(self.rpc(again, "get example")))
        self.v.put(self.v.addr["online"], 0)
        self.v.call("schedule", 2)
        self.assertEqual(self.v.call("page_free_count"), self.baseline)
        self.assertEqual(self.rpc(again, "@close"), "ENOTCONN: terminal closed")

    def test_low_memory_closes_and_reopens(self):
        # Derive the cost of this image's shell instead of assuming a fixed
        # ELF size. Preserve the eight-page command reserve, then verify
        # saturation, reuse, and full reclamation at the same pressure.
        probe = self.tty()
        cost = self.baseline - self.v.call("page_free_count")
        self.assertGreater(cost, 0)
        self.assertEqual(self.rpc(probe, "@close"), "OK")
        self.assertEqual(self.v.call("page_free_count"), self.baseline)
        reserved = []
        allowance = 2 * cost + 8
        while self.v.call("page_free_count") > allowance:
            reserved.append(self.v.call("page_alloc"))
        baseline = self.v.call("page_free_count")
        sids = []
        for _ in range(16):
            result = self.v.command("@open")
            if result == "ENOMEM":
                break
            self.assertRegex(result, OPENED)
            sids.append(result.split()[1])
        self.assertEqual(result, "ENOMEM")
        self.assertGreaterEqual(len(sids), 2)
        self.assertEqual(self.rpc(sids.pop(), "@close"), "OK")
        self.assertRegex(self.v.command("@open"), OPENED)
        self.assertEqual(self.v.command("@reset-ttys"), "OK")
        self.assertEqual(self.v.call("page_free_count"), baseline)
        for page in reserved:
            self.v.call("page_free", page)
        self.assertEqual(self.v.call("page_free_count"), self.baseline)

    def test_safe_legacy_negotiation(self):
        # Simulate the currently installed one-request bridge; the probe is
        # printable but must be refused locally, before an L2CAP exchange.
        import select
        with tempfile.TemporaryDirectory() as tmp, socket.socket(
            socket.AF_UNIX, socket.SOCK_SEQPACKET
        ) as listener:
            path = Path(tmp) / ".local/state/pios/console.sock"
            path.parent.mkdir(parents=True)
            listener.bind(str(path))
            listener.listen(3)
            for args, expected in ((["--once", "tty"], ["@open-tty/1", "tty"]),
                                   (["--require-private", "--once", "tty"], ["@open-tty/1"])):
                with subprocess.Popen(
                    [sys.executable, "-B", str(ROOT / "tools/console.py"), *args],
                    env=dict(os.environ, HOME=tmp), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    text=True
                ) as child:
                    for cmd in expected:
                        self.assertTrue(select.select([listener], [], [], 3)[0])
                        peer, _ = listener.accept()
                        with peer:
                            line = peer.recv(512).decode("ascii")
                            self.assertEqual(line, cmd)
                            self.assertTrue(line.isprintable())
                            if line == "@open-tty/1": self.assertFalse(command_allowed(line))
                            reply = self.v.command(line) if command_allowed(line) else "EINVAL"
                            peer.sendall((reply + "\n").encode())
                    out, err = child.communicate(timeout=3)
                    if args[0] == "--require-private":
                        self.assertNotEqual(child.returncode, 0)
                        self.assertIn("require an updated bridge", err)
                    else:
                        self.assertEqual((child.returncode, out), (0, "remote\n"))
                        self.assertIn("tabs are not isolated", err)

    def test_real_console_processes(self):
        with tempfile.TemporaryDirectory() as tmp, socket.socket(
            socket.AF_UNIX, socket.SOCK_SEQPACKET
        ) as listener:
            path = Path(tmp) / ".local/state/pios/console.sock"
            path.parent.mkdir(parents=True)
            listener.bind(str(path))
            listener.listen(8)
            mux = Terminals(listener)
            self.addCleanup(mux.clear)
            exchanges = []

            def dispatch(wire):
                reply = self.v.command(wire)
                exchanges.append((wire, reply))
                return reply

            def until(pred, timeout=8):
                end = time.monotonic() + timeout
                while not pred():
                    if time.monotonic() >= end:
                        self.fail(f"timeout: exchanges={exchanges[-8:]}")
                    mux.poll(dispatch, .02)

            def count(sid, cmd):
                return sum(w == f"@s{sid}:{cmd}" for w, _ in exchanges)

            def start(*args):
                n = len([1 for w, _ in exchanges if w == "@open"])
                child = subprocess.Popen(
                    [sys.executable, "-B", str(ROOT / "tools/console.py"), *args],
                    env=dict(os.environ, HOME=tmp, PYTHONUNBUFFERED="1"),
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    text=True)
                def cleanup():
                    if child.poll() is None: child.kill()
                    with contextlib.suppress(ValueError): child.communicate(timeout=3)
                self.addCleanup(cleanup)
                until(lambda: len([w for w, _ in exchanges if w == "@open"]) > n)
                sid = [r.split()[1] for w, r in exchanges if w == "@open"][-1]
                return child, sid

            def write(child, text):
                child.stdin.write(text + "\n")
                child.stdin.flush()

            a, sa = start()
            write(a, "cd /\npwd\ntop")
            until(lambda: count(sa, "ps") == 1)
            b, sb = start()
            write(b, "pwd\npkg list")
            until(lambda: count(sb, "pkg list") and count(sa, "ps") > 1)
            self.assertIn((f"@s{sa}:pwd", "/"), exchanges)
            self.assertIn((f"@s{sb}:pwd", "/tmp"), exchanges)
            sidrows = self.v.command("procs").splitlines()
            self.assertTrue(any(row.startswith(f"{int(sa, 16)} 0 ") and row.endswith(" sh")
                                for row in sidrows), sidrows)
            self.assertTrue(any(row.startswith(f"{int(sb, 16)} 0 ") and row.endswith(" sh")
                                for row in sidrows), sidrows)
            self.assertTrue(any(row.split()[1] == str(int(sb, 16)) and row.endswith(" pkg")
                                for row in sidrows[1:]), sidrows)
            # Complete pkg while the second monitor sample is still live.
            nticket, name = self.v.command("@poll").split()
            self.assertEqual(name, "pkg:list")
            self.assertEqual(self.v.command(wire_reply(nticket, "bench@12345678")), "OK")
            until(lambda: any(r == "done\nbench@12345678" for _, r in exchanges))
            self.assertFalse(any(r == "EBUSY: foreground" for _, r in exchanges))
            # Start another foreground, then destroy the remote tab/process.
            write(b, "get example")
            until(lambda: count(sb, "get example"))
            ticket = self.v.command("@poll").split()[0]
            b.kill()
            b.communicate(timeout=3)
            until(lambda: count(sb, "@close"))
            self.assertEqual(self.v.command(wire_reply(ticket, "late")), "ENOENT")
            self.assertNotIn("pts2", self.v.command("procs"))
            # Ctrl+C returns only this client to its original shell. Exit waits
            # for the broker to close the ARM terminal before returning.
            a.send_signal(signal.SIGINT)
            write(a, "pwd\nexit")
            until(lambda: count(sa, "@close"))
            out, err = a.communicate(timeout=3)
            self.assertEqual((a.returncode, err), (0, ""))
            self.assertGreaterEqual(out.count("Kernel tasks"), 2)
            self.assertNotIn("paused", out)
            self.assertEqual(out.splitlines()[-1], "/")
            self.assertNotIn("pts", self.v.command("procs"))
            self.assertFalse(mux.peers)
            self.assertEqual(self.v.call("page_free_count"), self.baseline)

            # Exercise SIGKILL during a preempted CPU job (not just I/O).
            bench = ROOT / "build/bench.elf"
            with patch.dict(os.environ, {"PIOS_APP_CATALOG": tmp}):
                publish(Path(tmp), [f"bench={bench}"])
                install = foreground_id(self.v.command("pkg install bench"))
                pump = PackagePump()
                for _ in range(bench.stat().st_size // 40 + 6):
                    pump.tick(self.v.command)
                    if pump.stream is None: break
                self.assertEqual(self.v.command("@wait " + install), "done\ninstalled /bin/bench 1.1.0")
            after_install = self.v.call("page_free_count")
            c, sc = start("bench", "256")
            until(lambda: count(sc, "bench 256"))
            deferred = foreground_id([r for w, r in exchanges if w == f"@s{sc}:bench 256"][-1])
            self.assertTrue(deferred and int(deferred, 16) & 0x80000000)
            self.assertIn(" bench", self.v.command("procs"))
            c.kill()
            c.communicate(timeout=3)
            until(lambda: count(sc, "@close"))
            self.assertNotIn(" bench", self.v.command("procs"))
            self.assertEqual(self.v.call("page_free_count"), after_install)
            fresh = self.tty()
            self.assertEqual(self.rpc(fresh, "tty"), "pts1")
            self.assertEqual(self.rpc(fresh, "@close"), "OK")


if __name__ == "__main__":
    unittest.main(verbosity=2)
