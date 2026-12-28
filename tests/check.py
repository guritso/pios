import os
import subprocess
import sys
import unittest
import tempfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from pkg_fixture import RESIDENT, FIRST, SECOND, compiled_manager
from arm import Vita
from proc import compile_user_elf
from tty_wire import foreground_id
from boot import packet
from bridge import Session, fetch, local_request, wire_reply
from packages import BinaryPump, PackagePump, LEGACY_BYTES, MAX_BYTES, catalog, digest, listing, packet_stream, publish


class Tests(unittest.TestCase):
    def setUp(self):
        self.v = Vita()
        # This suite exercises the development bridge, not a provisioned repo.
        self.v.cpu.mem_write(self.v.addr["repo_source"], b"\0")
        self.cmd = self.v.command

    def submit(self, command):
        reply = self.cmd(command)
        ticket = foreground_id(reply)
        self.assertIsNotNone(ticket, reply)
        return ticket

    def result(self, ticket):
        reply = self.cmd("@wait " + ticket)
        self.assertTrue(reply.startswith("done\n"), reply)
        return reply[5:]

    def completed_command(self, command):
        """Drain the actual foreground protocol, including CPU slices."""
        reply = self.cmd(command)
        ticket = foreground_id(reply)
        if ticket is None:
            return reply
        data = bytearray()
        for _ in range(256):
            reply = self.cmd("@wait " + ticket)
            if reply.startswith("done\n"):
                data.extend(reply[5:].encode())
                return data.decode()
            elif reply.startswith("pending\n\x1elog "):
                data.extend(reply[len("pending\n\x1elog "):].encode())
            elif reply.startswith("pending\n\x1ehex "):
                data.extend(bytes.fromhex(reply[len("pending\n\x1ehex "):]))
            else:
                self.assertTrue(reply == "pending" or reply.startswith("pending\n"), reply)
        self.fail((command, ticket, "foreground did not complete", reply))

    def local(self, line):
        self.v.cpu.mem_write(self.v.buffer, line.encode() + bytes(1))
        self.v.call("shell_service", 0, self.v.buffer, self.v.buffer + 256)
        return bytes(self.v.cpu.mem_read(self.v.buffer + 256, 208)).split(bytes(1))[0].decode()

    def processes(self):
        self.v.call("proc_list_text", self.v.buffer, 208)
        text = bytes(self.v.cpu.mem_read(self.v.buffer, 208)).split(bytes(1))[0].decode()
        return [line.split() for line in text.splitlines()[1:]]

    def list_bin(self):
        reply, names = self.cmd("ls /bin"), []
        while True:
            rows = reply.splitlines()
            for name in rows:
                if not name.startswith("[offset "): names.append(name)
            if not rows or not rows[-1].startswith("[offset "): return names
            reply = self.cmd("ls /bin " + rows[-1][8:-1])

    def poll(self, name):
        ticket, got = self.cmd("@poll").split()
        self.assertEqual(got, name)
        return ticket

    def finish(self, name, data):
        ticket = self.poll(name)
        self.assertEqual(self.cmd(wire_reply(ticket, data)), "OK")
        return ticket

    def test_command_info(self):
        def info(line):
            # A timer slice in the applet returns a foreground handle.
            reply = self.cmd(line)
            ticket = foreground_id(reply)
            return self.result(ticket) if ticket else reply

        commands = self.list_bin() + ["cd", "exit", "help", "run"]
        self.assertIn("file", commands)
        for name in commands:
            with self.subTest(command=name):
                self.assertEqual(info(name + " --version"), name + " 1.0.0")
                usage = info(name + " --help")
                self.assertTrue(usage.startswith("Usage"), usage)
                self.assertIn("--version", usage)
                self.assertLessEqual(max(map(len, usage.splitlines())), 26)
                if name not in ("ls", "df"):
                    self.assertEqual(info(name + " -h"), usage)

    def test_bridge_local_disconnect(self):
        from unittest.mock import Mock

        client, session = Mock(), Mock()
        client.recv.side_effect = TimeoutError()
        local_request(client, session, None)
        session.request.assert_not_called()
        client.recv.side_effect = None
        client.recv.return_value = b"tty"
        session.request.return_value = "remote"
        client.sendall.side_effect = ConnectionResetError()
        local_request(client, session, None)
        session.request.assert_called_once_with(None, "tty")
        session.request.side_effect = TimeoutError()
        with self.assertRaises(TimeoutError):
            local_request(client, session, None)

    def test_arm_shell(self):
        self.assertIn("Unicorn", self.cmd("uname"))
        self.assertIn("free ", self.cmd("free"))
        self.assertIn("lcd run", self.cmd("ps"))
        self.assertEqual("OK", self.cmd("light 40"))
        self.assertEqual(self.v.light, 40)
        for n in ("", "0", "-1", "1000", "abc"):
            self.assertEqual(self.cmd("light " + n), "EINVAL")
        self.assertEqual(self.cmd("stop tty"), "EINVAL")
        self.cmd("stop lcd")
        self.v.events.append(ord("2"))
        before = self.v.frames
        self.v.call("schedule", 50)
        self.assertEqual(self.v.frames, before)
        self.v.events.append(-ord("2"))
        self.cmd("start lcd")
        self.v.call("schedule", 100)
        self.assertGreater(self.v.frames, before)
        self.assertEqual(self.cmd("cat /proc/uptime"), "100 ms")

    def test_user_shell_process(self):
        self.assertIn("PID PPID STATE", self.cmd("procs"))
        shells = {tty: (int(pid), int(ppid)) for pid, ppid, _, tty, _, name in self.processes()
                  if name == "sh"}
        self.assertIn("remote", shells)
        self.assertIn("tty1", shells)
        self.assertNotEqual(shells["remote"][0], shells["tty1"][0])
        self.assertEqual(shells["remote"][1], 0)
        self.assertEqual(shells["tty1"][1], 0)
        self.assertNotIn("proc shell fallback", self.cmd("dmesg"))
        self.assertEqual(self.cmd("run /tmp/missing.elf"), "ENOENT")

    def test_remote_views(self):
        import views

        self.cmd("mount /tmp")
        blocks = views.lsblk(self.cmd("lsblk"), self.cmd("mount"))
        self.assertIn("MOUNTPOINTS", blocks)
        self.assertIn("FAT12", blocks)
        self.assertIn("ENODEV", blocks)
        top = views.top(
            self.cmd("top"), self.cmd("procs"), self.cmd("ps"), self.cmd("cpu")
        )
        self.assertIn("CPU unavailable (emu)", top)
        self.assertIn("TICKS", top)
        for label in ("STATE", "COMMAND", "Kernel tasks", "RUNS", "RAM     "):
            self.assertIn(label, top)
        self.assertIn("remoted", top)
        self.assertNotIn("100.0%", top)

    def test_cpu_accounting(self):
        # Exercise the board path with an explicit MMIO clock fixture.
        from unicorn import UC_HOOK_CODE

        self.assertIn("CPU unavailable (emu)", self.cmd("cpu"))
        shell_pid = next(row[0] for row in self.processes()
                         if row[3] == "remote" and row[-1] == "sh")
        self.v.cpu.mem_map(0x81003000, 4096)
        self.v.put(self.v.addr["platform"], 0)
        clock = 0xFFFFFE00

        def advance(cpu, pc, size, data):
            nonlocal clock
            self.v.put(0x8100300C, clock)
            clock = (clock + 5) & 0xFFFFFFFF

        addr = self.v.addr["sys_timer_ms"]
        self.v.cpu.hook_add(UC_HOOK_CODE, advance, None, addr, addr)
        self.assertIn("CPU sampling", self.completed_command("cpu"))
        clock = (clock + 975) & 0xFFFFFFFF
        result = self.completed_command("cpu")
        self.assertIn("CPU proc ", result)
        self.assertIn("PID CPU% MS KiB", result)
        first = result.splitlines()[0].split()
        self.assertAlmostEqual(float(first[2][:-1]) + float(first[4][:-1]), 100.0)
        pid, pct, ms, kib = next(row.split() for row in result.splitlines()[2:]
                                 if row.split()[0] == shell_pid)
        self.assertEqual(pid, shell_pid)
        self.assertGreater(float(pct), 0)
        # CPU is sampled by a new transient child each time. The total
        # includes both the persistent shell and the short-lived applets.
        self.assertGreater(float(first[2][:-1]), float(pct))
        self.assertGreaterEqual(len(result.splitlines()), 4)
        self.assertGreater(int(ms), 0)
        self.assertGreater(int(kib), 0)
        from views import cpu_counters
        ids = []
        for _ in range(22):
            reply = self.cmd("@open")
            self.assertTrue(reply.startswith("tty "), reply)
            ids.append(str(int(reply.split()[1], 16)))
        self.assertIn("[offset ", self.completed_command("cpu 0"))
        counters = cpu_counters(self.completed_command)
        self.assertTrue(all(pid in counters for pid in ids), counters)
        self.assertTrue(all(counters[pid][2] > 0 for pid in ids))

    def test_ram_swap_does_not_need_microsd(self):
        self.assertEqual(self.cmd("swapon ram 64kb"), "Swap RAM enabled")
        self.assertEqual(self.cmd("swapon ram 64K"), "Swap RAM enabled")
        self.assertEqual(self.cmd("swapon ram 32K"), "EBUSY")
        self.assertEqual(self.cmd("swapon --show"), "RAM 0/64 KiB")
        self.assertNotEqual(self.cmd("swapon /sd/TEST.SWP 8M"), "Swap SD enabled")
        self.assertEqual(self.cmd("swapon status"), "swap 0 0 64 0 0")
        self.assertEqual(self.cmd("swapoff -a"), "Swap disabled")
        self.assertEqual(self.cmd("swapon --show"), "No active swap")

    def test_top(self):
        self.cmd("tty")
        shells = {tty: pid for pid, _, _, tty, _, name in self.processes() if name == "sh"}
        lines = self.cmd("top").splitlines()
        self.assertTrue(lines[0].startswith("top "))
        self.assertTrue(lines[0].endswith(" ms"))
        ram = next(l for l in lines if l.startswith("ram "))
        total, used, avail = map(int, ram.split()[1:])
        self.assertEqual(total, used + avail)
        # Sparse /tmp pages are already in the pool; not a separate arena.
        info = self.cmd("free").splitlines()
        heap = int(info[0].split()[2])
        pages = int(info[2].split("/")[-1])
        self.assertEqual(total, heap // 1024 + pages * 4)
        self.assertGreater(used, 0)
        rows = [l.split() for l in lines if l.startswith("p ")]
        for tty in ("remote", "tty1"):
            sh = next((r for r in rows if r[1] == shells[tty]), None)
            self.assertIsNotNone(sh, lines)
            self.assertEqual((sh[2], sh[4], sh[-1]), ("0", tty, "sh"))
            self.assertIn(sh[3], ("ready", "block"))
        top = next(r for r in rows if r[-1] == "top")
        self.assertEqual((top[2], top[3], top[4]), (shells["remote"], "run", "remote"))
        self.assertNotIn(top[1], shells.values())
        self.assertTrue(any(l.startswith("t 2 tty1 run") for l in lines))
        self.assertTrue(any(" lcd " in l for l in lines))

    def test_fslog_and_unknown(self):
        self.cmd("write flg.txt data")
        self.cmd("rm /tmp/flg.txt")
        self.cmd("nope")
        # Boot records can fill the first legacy reply. Use the real log
        # stream to check the latest events, without truncating the check.
        self.assertEqual(self.cmd("dmesg --all > /tmp/test-log"), "")
        for event in ("fs.pts0 write OK", "fs.pts0 rm OK", "sh.pts0 unknown command ENOENT"):
            self.assertIn(event, self.cmd(f"grep -F '{event}' /tmp/test-log"))
        self.assertEqual(self.cmd("cat /proc/kmsg"), self.cmd("dmesg"))

    def test_observed_state(self):
        self.assertNotIn("bt0", self.cmd("net"))
        self.assertIn("Unicorn bridge connected", self.cmd("net"))
        self.assertNotIn("bt run", self.cmd("ps"))
        self.assertIn("Unicorn heap", self.cmd("free"))
        before = int(self.cmd("free").splitlines()[1].split()[1])
        self.v.call("malloc", 1024)
        after = int(self.cmd("free").splitlines()[1].split()[1])
        self.assertGreaterEqual(before - after, 1024)
        self.assertIn("/sd unmounted", self.cmd("mount"))
        self.assertEqual(self.cmd("mount /sd"), "ENODEV")
        self.assertEqual(self.cmd("mount /tmp"), "OK")
        self.assertIn("/tmp FAT12", self.cmd("mount"))
        self.assertEqual(self.submit("gsm"), self.poll("gsm:status"))

    def test_lcd(self):
        self.v.cpu.mem_write(self.v.buffer, b"a" * 27 + b"\0")
        self.v.call("output", self.v.buffer)
        self.v.call("schedule", 50)
        self.assertIn("a" * 26, [r[2] for r in self.v.lines])
        for x, y, text, _ in self.v.lines:
            self.assertLessEqual(x + len(text) * 6, 160)
            self.assertLessEqual(y + 12, 128)
        self.assertGreater(len(set(memoryview(self.v.pixels()).cast("H"))), 12)

    def test_keypad(self):
        before = self.v.pixels()
        # Multi-tap "ps": one 7, pause, four 7s, then OK.
        self.key(ord("7"))
        self.step(420)
        self.key(*([ord("7")] * 4))
        self.assertEqual(self.prompt(), "ps")
        self.key(13)
        self.assertNotEqual(before, self.v.pixels())
        self.assertTrue(any("TID TASK" in t for _, _, t, _ in self.v.lines))

    def key(self, *keys):
        for key in keys:
            self.v.events.append(key if isinstance(key, int) else 256 + ord(key))
            self.step()
            if isinstance(key, int) and key < 256:
                self.v.events.append(-key)
                self.step()

    def step(self, delta=40):
        self.now = getattr(self, "now", 0) + delta
        self.v.call("schedule", self.now)

    def prompt_line(self):
        # A nonzero command status draws the literal '$' as a separate red
        # glyph, leaving the following cell blank instead of drawing a space.
        return "".join(t + (" " if t == "$" and color == 0xf800 else "")
                       for _, y, t, color in self.v.lines if y == 114)

    def prompt(self):
        line = self.prompt_line()
        # The prompt can be horizontally scrolled out of view.
        return line.split(" $ ", 1)[1] if " $ " in line else line

    def has_prompt(self):
        return self.prompt_line().endswith(" $ ")

    def test_live_top(self):
        self.key(*"top", 13)

        def stamp():
            return next(t for _, _, t, _ in self.v.lines if t.startswith("top "))

        first = stamp()
        self.assertEqual(self.cmd("tty"), "remote")
        self.step(1050)
        self.assertNotEqual(stamp(), first)
        self.key(0x103)
        self.step(1100)
        self.assertTrue(self.has_prompt(), self.v.lines)
        self.key(*"tty", 13)
        self.assertIn("tty1", [t for _, _, t, _ in self.v.lines])

    def test_top_lcd_scrolls_all_processes(self):
        sids = []
        for _ in range(16):
            reply = self.cmd("@open")
            self.assertTrue(reply.startswith("tty "), reply)
            sids.append(reply.split()[1])
        pid = int(sids[-1], 16)
        self.key(*"top", 13)
        def lines():
            return [t for _, _, t, _ in self.v.lines]
        def last_shell():
            return any(t.strip().startswith(f"{pid} sh ") for t in lines())
        self.assertTrue(any(t.startswith("top ") for t in lines()))
        self.assertFalse(last_shell())
        for _ in range(16):
            self.key(5)
        self.assertTrue(last_shell(), lines())
        self.step(1100)
        self.assertTrue(last_shell(), lines())
        for _ in range(16):
            self.key(4)
        self.assertTrue(any(t.startswith("top ") for t in lines()))
        self.key(0x103)
        self.assertTrue(self.has_prompt(), lines())

    def test_bluetooth_commands_and_local_control(self):
        self.assertIn("bt", self.list_bin())
        self.assertEqual(self.cmd("bt"), "BT unavailable")
        self.assertEqual(self.local("bt status"), "BT unavailable")
        for verb in ("pause", "resume", "reconnect"):
            self.assertEqual(self.cmd("bt " + verb), "EPERM: use tty1")
            self.assertEqual(self.local("bt " + verb), "ENODEV")
        self.assertIn("bt --help", self.local("bt nonsense"))

    def test_bridge_timeout_records_phase_and_kind_not_arguments(self):
        from unittest.mock import Mock
        from diagnostics import LOGGER
        sock = Mock()
        sock.send.side_effect = len
        sock.recv.side_effect = TimeoutError()
        with self.assertLogs(LOGGER, level="WARNING") as log:
            with self.assertRaises(TimeoutError):
                Session(bytes(32)).request(sock, "@sdeadbeef:@wait 12345678")
        self.assertIn("phase=receive kind=private-foreground-wait", log.output[0])
        self.assertNotIn("deadbeef", log.output[0])
        self.assertNotIn("12345678", log.output[0])

    def test_reconnect_saves_numeric_snapshot_only(self):
        from bridge import save_incident
        from diagnostics import LOGGER
        pages = iter(["BT#4 1/2 reason=8 state=5\n12 ms idle=2 gap=1\n"
                      "rx=7 tx=8 done=9\nqueued=0 flight=2/4\nmax=remoted 55 ms", "private text"])
        with self.assertLogs(LOGGER, level="INFO") as records:
            save_incident(lambda _: next(pages))
        self.assertEqual(len(records.output), 1)
        self.assertIn("reason=8", records.output[0])

    def test_batch_timeout_diagnostics(self):
        from unittest.mock import Mock
        from diagnostics import LOGGER
        sock = Mock()
        sock.send.side_effect = len
        sock.recv.side_effect = TimeoutError()
        with self.assertLogs(LOGGER, level="WARNING") as logs:
            with self.assertRaises(TimeoutError):
                Session(bytes(32)).batch(sock, ["@sdeadbeef:cpu 42", "echo private-text"])
        self.assertIn("phase=receive kind=private-cpu pending=2", logs.output[0])
        self.assertNotIn("deadbeef", logs.output[0])
        self.assertNotIn("private-text", logs.output[0])
        sock.send.side_effect = TimeoutError()
        with self.assertLogs(LOGGER, level="WARNING") as logs:
            with self.assertRaises(TimeoutError):
                Session(bytes(32)).batch(sock, ["top"])
        self.assertIn("phase=send kind=top", logs.output[0])

    def test_live_ping(self):
        self.key(*"ping", 13)
        self.finish("ping:gateway", "pong")
        self.step(500)
        self.assertEqual(self.cmd("@poll"), "")
        self.step(550)
        self.finish("ping:gateway", "pong")
        self.key(8, ord("2"))
        self.step(2000)
        self.assertEqual(self.cmd("@poll"), "")
        self.assertTrue(self.has_prompt(), self.v.lines)

    def test_cursor(self):
        def block(x):
            pixels = memoryview(self.v.pixels()).cast("H")
            return [pixel for col in range(x, x+6)
                    for pixel in pixels[col * 128 + 3 : col * 128 + 13]]

        self.assertEqual(block(44), [0xffff] * 60)
        frames = self.v.frames
        self.step(440)
        self.assertEqual(self.v.frames, frames)
        self.step(80)
        self.assertEqual(block(44), [0] * 60)
        self.key("t", "o", "u", 1)
        self.assertEqual(self.prompt(), "touch ")
        self.assertEqual(block(80), [0xffff] * 60)
        self.step(520)
        self.assertEqual(block(80), [0] * 60)
        self.step(500)
        self.assertEqual(block(80), [0xffff] * 60)
        self.key(*("x" * 23))
        self.assertEqual(block(152), [0xffff] * 60)
        self.step(540)
        self.assertEqual(block(152), [0] * 60)
        self.step(500)
        self.assertEqual(block(152), [0xffff] * 60)

    def hold(self, code=13):
        self.v.events.append(code)
        self.step()
        self.step(600)
        self.v.events.append(-code)
        self.step()

    def test_ctrl_sticky_and_codes(self):
        self.key(*"ec alfa beta")
        self.key(8)
        self.assertNotIn("Ctrl", str(self.v.lines))
        self.assertEqual(self.prompt(), "ec alfa beta")
        self.key(4, "x")
        self.assertEqual(self.prompt(), "xec alfa beta")
        self.key(8)
        self.key(5, "!")
        self.assertEqual(self.prompt(), "xec alfa beta!")
        self.key(8)
        self.key(ord("*"))
        self.assertEqual(self.prompt(), "xec alfa ")
        self.key(8)
        self.key(ord("4"), "z")
        self.assertEqual(self.prompt(), "xec zalfa ")
        self.key(8)
        self.key(ord("6"), "!")
        self.assertEqual(self.prompt(), "xec zalfa !")
        self.key(8)
        self.key(1)
        self.assertEqual(self.prompt(), "xec zalfa !")
        self.key(8, 8)
        # Direct PC Ctrl codes work without toggling sticky Ctrl.
        self.key(0x101, 0x11D, 0x10B)
        self.assertEqual(self.prompt(), "xec ")
        self.key(*"one two", 0x11C, 0x117)
        self.assertEqual(self.prompt(), "xec two")
        self.key(0x105, "3", 0x115)
        self.assertEqual(self.prompt(), "")
        self.key(*"hi", 13)
        self.assertIn("/tmp $ hi", [r[2] for r in self.v.lines])
        self.key(8, ord("0"))
        self.assertNotIn("/tmp $ hi", [r[2] for r in self.v.lines])
        self.key(*"abc", 0x103)
        self.assertEqual(self.prompt(), "")

    def test_keypad_case(self):
        self.key(ord("*"), ord("2"), ord("2"))
        self.assertEqual(self.prompt(), "B")
        self.hold(ord("2"))
        self.hold(ord("2"))
        self.assertEqual(self.prompt(), "B22")
        self.key(ord("*"), ord("2"))
        self.assertEqual(self.prompt(), "B22a")
        self.key(ord("0"), ord("0"))
        self.assertEqual(self.prompt(), "B22a  ")
        self.key(9)
        self.hold(ord("0"))
        self.assertEqual(self.prompt(), "B22a 0")
        self.hold(9)
        self.assertEqual(self.prompt(), "B22a ")
        for letter, key in zip("adgjmptw", "23456789"):
            self.key(0x103, ord(key))
            self.assertEqual(self.prompt(), letter)
            self.key(0x103)
            self.hold(ord(key))
            self.assertEqual(self.prompt(), key)
        self.key(0x103)
        for symbol in "./-_|~":
            self.key(ord("1"))
            self.assertEqual(self.prompt(), symbol)
        self.key(0x103)
        self.hold(ord("1"))
        self.assertEqual(self.prompt(), "1")
        self.key(0x103)
        self.hold(ord("*"))
        self.assertIn("Symbol 1/", self.prompt())
        self.key(13)
        self.assertEqual(self.prompt(), ".")
        self.hold(ord("*"))
        self.key(5, 9)
        self.assertEqual(self.prompt(), ".")

    def test_edit_rocker(self):
        self.key(*"echo ac")
        self.key(ord("#"))
        self.assertEqual(self.prompt(), "echo ac")
        self.key(ord("4"), ord("#"), ord("2"), ord("2"))
        self.assertEqual(self.prompt(), "echo abc")
        self.assertEqual(self.v.cursor_x, 44 + 7 * 6)
        self.key(9, "x", ord("#"), ord("6"), "!")
        self.assertEqual(self.prompt(), "echo axc!")
        self.key(ord("5"))
        self.assertIn("axc!", [r[2] for r in self.v.lines])
        self.key(*"ab", ord("1"), "x", ord("7"), "y")
        self.assertEqual(self.prompt(), "xaby")
        self.key(ord("#"))

    def test_edit_tab_and_pan(self):
        self.key(*"ec ok", 6, 6, 6, 1)
        self.assertEqual(self.prompt(), "echo ok")
        self.key(13, *("a" * 28), *([6] * 28), 6, 9, "b")
        self.assertEqual(self.prompt(), "b" + "a" * 18)
        self.assertEqual(self.v.cursor_x, 50)
        self.key(*([7] * 30), "c")
        self.assertEqual(self.prompt(), "a" * 24 + "c")
        self.assertEqual(self.v.cursor_x, 152)

    def test_hold_scroll(self):
        self.v.cpu.mem_write(
            self.v.buffer, "\n".join(f"row{i}" for i in range(25)).encode() + b"\0"
        )
        self.v.call("output", self.v.buffer)
        self.key("z")
        self.v.events.append(4)
        self.step()
        self.assertIn("row16", [r[2] for r in self.v.lines])
        self.step(500)
        self.assertIn("row16", [r[2] for r in self.v.lines])
        self.step(80)
        self.step(100)
        self.assertIn("row14", [r[2] for r in self.v.lines])
        self.v.events.append(-4)
        self.step()
        self.step(500)
        self.assertIn("row14", [r[2] for r in self.v.lines])
        self.key(13)
        self.assertEqual(self.prompt(), "z")

    def test_green_tab(self):
        self.key(*"tou", 1)
        self.assertEqual(self.prompt(), "touch ")
        self.key(*"note", 1)
        self.assertEqual(self.prompt(), "touch note")
        self.assertEqual(self.cmd("cat /tmp/note"), "ENOENT")
        self.key(13)
        self.assertEqual(self.cmd("cat /tmp/note"), "")
        self.key(*"ca", 1, *"no", 1)
        self.assertEqual(self.prompt(), "cat note ")
        self.key(13, *"st", 1)
        self.assertEqual(self.prompt(), "st")
        self.assertIn("start stop", str(self.v.lines))

    def test_tab_installed_commands_after_builtin_list(self):
        # The local completion list must not stop after the first installed apps.
        image = Path("build/hello.elf").read_bytes()
        for name in ("aa", "ab", "ac", "ad", "ae", "af", "ag", "ah", "torus"):
            ticket = self.submit("pkg install " + name)
            self.assertEqual(self.cmd("@pkgpoll"), ticket + " pkg:install:" + name)
            for frame in packet_stream(ticket, image):
                self.assertEqual(self.cmd(frame), "OK")
            self.assertEqual(self.result(ticket), "installed /bin/" + name + " 1.0.0")
        self.assertIn("torus", self.list_bin())
        self.key(*"tor", 1)
        self.assertEqual(self.prompt(), "torus ")

    def test_tab_paths(self):
        for cmd in [
            "mkdir /tmp/docs",
            'mkdir "/tmp/new dir"',
            'write "/tmp/my file" hi',
            "touch /tmp/alpha",
            "touch /tmp/alpine",
            "cd /",
        ]:
            self.assertEqual(self.cmd(cmd), "OK")
        for source, expected in [
            ("cd /tm", "cd /tmp/"),
            ("cd ne", 'cd "new dir/"'),
            ("cat /proc/ve", "cat /proc/version "),
            ("cat al", "cat alp"),
            ("cat my", 'cat "my file" '),
            ('cp "my file" do', 'cp "my file" docs/'),
            ("mv alpha do", "mv alpha docs/"),
            ("echo al", "echo al"),
            ("write alpha my", "write alpha my"),
            ("rm xyz", "rm xyz"),
        ]:
            self.key(*source, 1)
            self.assertEqual(self.prompt(), expected)
            self.v.power_pressed = True
            self.step()
            self.v.power_pressed = False
            self.step()
        self.assertEqual(self.cmd('cat "/tmp/my file"'), "hi")

    def test_arrows(self):
        self.key(*"echo alfa", 13, *"echo beta", 13, *"ra")
        self.cmd("echo private")
        for key, expected in [
            (4, "echo beta"),
            (4, "echo alfa"),
            (4, "echo alfa"),
            (5, "echo beta"),
            (5, "ra"),
            (9, "r"),
        ]:
            self.key(key)
            self.assertEqual(self.prompt(), expected)
        self.v.power_pressed = True
        self.step()
        self.v.power_pressed = False
        self.step()
        self.assertEqual(self.prompt(), "")
        for i in range(17):
            self.key(*str(i), 13)
        self.key(*([4] * 17))
        self.assertEqual(self.prompt(), "1")
        self.v.power_pressed = True
        self.step()
        self.step(3100)
        self.v.power_pressed = False
        self.step()
        pending = self.v.addr["shutdown_pending"]
        self.assertFalse(self.v.cpu.mem_read(pending, 1)[0])
        self.assertIn("Power off? OK / Back", [t for _, _, t, _ in self.v.lines])
        self.key(9)
        self.assertFalse(self.v.cpu.mem_read(pending, 1)[0])
        self.v.power_pressed = True
        self.step()
        self.step(600)
        self.v.power_pressed = False
        self.step()
        self.key(13)
        self.assertTrue(self.v.cpu.mem_read(pending, 1)[0])

    def test_scrollback(self):
        self.v.cpu.mem_write(
            self.v.buffer, "\n".join(f"row{i}" for i in range(80)).encode() + b"\0"
        )
        self.v.call("output", self.v.buffer)
        self.key("a", ord("#"), ord("3"))
        self.assertIn("row70", [r[2] for r in self.v.lines])
        self.key(ord("9"))
        self.assertIn("row79", [r[2] for r in self.v.lines])
        self.key(ord("3"), ord("1"))
        self.assertIn("row7", [r[2] for r in self.v.lines])
        self.key(ord("7"))
        self.assertIn("row79", [r[2] for r in self.v.lines])
        self.assertEqual(self.prompt(), "a")
        self.key(ord("#"), 9, *"clear", 13, ord("#"), ord("3"))
        self.assertNotIn("row", str(self.v.lines))
        self.key(ord("2"))
        self.assertEqual(self.prompt(), "clear")

    def test_independent_terminals(self):
        self.assertEqual(self.cmd("tty"), "remote")
        self.assertIn("remoted run", self.cmd("ps"))
        for i, ch in enumerate("tt", 1):
            self.v.events.append(256 + ord(ch))
            self.v.call("schedule", i * 40)
        before = self.v.pixels()
        frames = self.v.frames
        self.assertEqual(self.cmd("echo private"), "private")
        self.cmd("get example")
        self.finish("get:example", "private")
        self.v.call("schedule", 120)
        self.cmd("get example")
        # Compare the same blink phase, 31 seconds after the last key.
        self.v.call("schedule", 31_080)
        self.assertEqual(self.v.frames, frames)
        self.assertEqual(self.v.pixels(), before)
        self.v.events.extend([256 + ord("y"), 13])
        self.v.call("schedule", 31_120)
        self.v.call("schedule", 31_160)
        self.assertIn("tty1", [r[2] for r in self.v.lines])
        self.assertNotIn("private", str(self.v.lines))

    def test_local_network_reply(self):
        for i, ch in enumerate("get example", 1):
            self.v.events.append(256 + ord(ch))
            self.v.call("schedule", i * 10)
        self.v.events.append(13)
        self.v.call("schedule", 120)
        self.finish("get:example", "local-result")
        self.v.call("schedule", 200)
        self.assertIn("local-result", [r[2] for r in self.v.lines])

    def arm_link(self):
        vita = self.v
        self.assertEqual(self.cmd("@window"), "4")

        class Link:
            def getsockopt(self, *args):
                return (480).to_bytes(2, "little") + bytes(10)

            def send(self, packet):
                vita.cpu.mem_write(vita.buffer, packet)
                vita.call("remote_enqueue", vita.buffer, len(packet))
                return len(packet)

            def recv(self, size):
                for _ in range(16):
                    vita.reply = b""
                    vita.call("remoted")
                    if vita.reply:
                        return vita.reply
                raise TimeoutError("missing cumulative ACK")

        return Link()

    def test_burst_transport(self):
        from bt_bench import stream
        link = self.arm_link()
        self.assertEqual(self.cmd("@burst"), "32 448")
        for window, size in [(1, 80), (8, 209), (16, 448), (32, 448)]:
            count = size * (window + 1) + 17
            result = stream(self.v.session, link, window, size, count)
            self.assertTrue(result.startswith(f"bytes={count} "), result)
        self.assertEqual(self.cmd("tty"), "remote")

    def test_sliding_window(self):
        vita = self.v
        link = self.arm_link()
        routes = vita.session.batch(link, ["@open"] * 4)
        self.assertEqual(len(set(routes)), 4)
        prefix = ["@s" + route.split()[1] + ":" for route in routes]
        names = vita.session.batch(link, [p + "tty" for p in prefix])
        self.assertEqual(len(set(names)), 4)
        self.assertTrue(all(n.startswith("pts") for n in names))
        self.assertEqual(vita.session.batch(link, [p + "tty" for p in reversed(prefix)]),
                         names[::-1])
        self.assertEqual(vita.session.batch(link, [p + "tty" for p in prefix] * 3), names * 3)
        self.assertEqual(vita.session.batch(link, [p + "@close" for p in prefix]),
                         ["OK"] * 4)

    def test_binary_package_window(self):
        link = self.arm_link()
        self.assertEqual(self.cmd("@features"), "pipeline-v1")
        with tempfile.TemporaryDirectory() as temp, patch.dict(os.environ, {"PIOS_APP_CATALOG": temp}):
            publish(Path(temp), ["hello=build/hello.elf"])
            pump = BinaryPump()
            ticket = self.submit("pkg install hello")
            for tick in range(80):
                work = pump.plan(tick, 4)
                if not work:
                    break
                frames = [cmd for cmd, _ in work]
                replies = self.v.session.batch(link, frames + ["@next"])
                self.assertEqual(replies[-1], "")
                if isinstance(frames[0], bytes):
                    self.assertEqual(replies[:-2], [None] * (len(frames) - 1))
                    self.assertTrue(replies[-2].startswith("ack "))
                for (_, callback), reply in zip(work, replies):
                    if callback:
                        callback(reply)
                if pump.ticket is None:
                    break
            self.assertEqual(self.result(ticket), "installed /bin/hello 1.0.0")
            ticket = self.submit("pkg update hello")
            self.cmd("@pkgpoll")
            image = Path("build/hello.elf").read_bytes()
            self.assertEqual(self.cmd(next(packet_stream(ticket, image))), "OK")
            bad = bytes([1]) + int(ticket, 16).to_bytes(4, "little") + b"\x01\x00x"
            self.assertEqual(self.v.session.batch(link, [bad]), ["EINVAL"])
            self.assertEqual(self.result(ticket), "EINVAL")
            self.assertEqual(self.cmd("hello"), "Hello from /bin/hello!\n")

    def test_large_package_install_update_rollback(self):
        from bridge import Radio
        image = compile_user_elf(r"""
            static const volatile unsigned char data[70004] = {
                [0]='X', [70000]='W', [70001]='I', [70002]='D', [70003]='E'};
            void _start(void) {
                char msg[5];
                for (int i=0; i<4; ++i) msg[i]=(char)data[70000+i];
                msg[4]='\n'; sys_write(1, msg, 5); sys_exit(0);
            }
        """)
        self.assertGreater(image.rfind(b"WIDE"), 65535)
        link = self.arm_link()
        radio = Radio(self.v.session, link)
        self.assertEqual(radio.package_limit, MAX_BYTES)
        pump = BinaryPump()
        self.assertEqual(pump.limit, LEGACY_BYTES)
        pump.limit, pump.chunk, pump.credit = radio.package_limit, radio.active_chunk, radio.active_window
        pump.pipeline = True

        with tempfile.TemporaryDirectory() as temp, patch.dict(os.environ, {"PIOS_APP_CATALOG": temp}):
            folder = Path(temp)
            app = folder / "input.elf"
            def put(action, blob, corrupt=False):
                app.write_bytes(blob)
                publish(folder, [f"wide={app}", "hello=build/hello.elf"])
                # A large entry cannot make an older device's small packages unusable.
                self.assertTrue(catalog("hello", folder, limit=LEGACY_BYTES))
                with self.assertRaises(ValueError): catalog("wide", folder, limit=LEGACY_BYTES)
                ticket = self.submit("pkg " + action + " wide")
                wide = len(blob) > 65536
                flags, prefix = ((4, 5), 9) if wide else ((0, 1), 7)
                past64 = False
                for tick in range(2000):
                    work = pump.plan(tick, radio.active_window)
                    frames = [cmd for cmd, cb in work]
                    for i, frame in enumerate(frames):
                        if not isinstance(frame, bytes): continue
                        self.assertIn(frame[0], flags)
                        self.assertLessEqual(len(frame), 455)
                        offset = int.from_bytes(frame[5:prefix], "little")
                        past64 |= offset > 65535
                        if corrupt and offset + len(frame) - prefix == len(blob):
                            frames[i] = frame[:-1] + bytes([frame[-1] ^ 1])
                    replies = self.v.session.batch(link, frames, radio.active_window)
                    for (_, cb), reply in zip(work, replies):
                        if cb: cb(reply)
                    if not pump.ticket: break
                if len(blob) >= 65536 + pump.chunk:
                    self.assertTrue(past64)
                return self.result(ticket)

            base = Path("build/hello.elf").read_bytes()
            self.assertEqual(put("install", base.ljust(65536, b"\0")), "installed /bin/wide 1.0.0")
            self.assertEqual(put("update", base.ljust(65537, b"\0")), "updated /bin/wide 1.0.0 -> 1.0.0")
            self.assertEqual(put("update", image), "updated /bin/wide 1.0.0 -> unknown")
            self.assertEqual(self.cmd("wide"), "WIDE\n")
            updated = image.replace(b"WIDE", b"NEXT").ljust(MAX_BYTES, b"\0")
            self.assertEqual(put("update", updated), "updated /bin/wide unknown -> unknown")
            self.assertEqual(self.cmd("wide"), "NEXT\n")
            # The staging allocation and temporary process pages must both return.
            baseline = self.cmd("free")
            self.assertIn("free ", baseline)
            self.assertEqual(put("update", updated, corrupt=True), "EIO")
            self.assertEqual(self.cmd("wide"), "NEXT\n")
            self.assertEqual(self.cmd("free"), baseline)
            ticket = self.submit("pkg update wide")
            self.assertEqual(self.cmd("@pkgpoll"), ticket + " pkg:update:wide")
            self.assertEqual(self.cmd(next(packet_stream(ticket, updated))), "OK")
            self.assertEqual(self.cmd(f"@pkg {ticket} part 0 7f454c46"), "OK")
            self.assertEqual(self.cmd(f"@pkg {ticket} end"), "EINVAL")
            self.assertEqual(self.result(ticket), "EINVAL")
            self.assertEqual(self.cmd("wide"), "NEXT\n")
            self.assertEqual(self.cmd("free"), baseline)
            app.write_bytes(updated + b"x")
            with self.assertRaises(ValueError): publish(folder, [f"wide={app}"])

    def test_old_device_package_limit(self):
        from bridge import Radio
        link = self.arm_link()
        # Actual ARM guest for install/errors; withhold only the new capability.
        def command(_, cmd):
            return "EINVAL" if cmd == "@pkgmax" else self.v.session.request(link, cmd)
        radio = Radio(SimpleNamespace(request=command), link)
        self.assertEqual(radio.package_limit, LEGACY_BYTES)
        base = Path("build/hello.elf").read_bytes()
        with tempfile.TemporaryDirectory() as temp, patch.dict(os.environ, {"PIOS_APP_CATALOG": temp}):
            folder = Path(temp)
            for name, size in [("small", LEGACY_BYTES), ("big", LEGACY_BYTES+1)]:
                (folder / name).write_bytes(base.ljust(size, b"\0"))
            publish(folder, [f"{n}={folder / n}" for n in ("small", "big")])
            pump = BinaryPump()
            pump.limit = radio.package_limit
            for name, expected in [("small", "installed /bin/small 1.0.0"), ("big", "EINVAL")]:
                ticket = self.submit("pkg install " + name)
                for tick in range(1000):
                    work = pump.plan(tick, 4)
                    frames = [cmd for cmd, cb in work]
                    binary = [frame for frame in frames if isinstance(frame, bytes)]
                    if name == "big": self.assertFalse(binary)
                    else: self.assertTrue(all(f[0] in (0, 1) for f in binary))
                    replies = self.v.session.batch(link, frames)
                    for (_, cb), reply in zip(work, replies):
                        if cb: cb(reply)
                    if not pump.ticket: break
                self.assertEqual(self.result(ticket), expected)
            self.assertEqual(self.cmd("small"), "Hello from /bin/hello!\n")
            self.assertNotIn("big", self.list_bin())

    def test_replay(self):
        pkt = self.v.session.pack("write secret one")
        bad = bytearray(pkt)
        bad[-1] ^= 1
        self.assertEqual(self.v.packet(bytes(bad)), b"")
        self.assertEqual(self.v.packet(Session(os.urandom(32)).pack("shutdown")), b"")
        self.assertEqual(self.v.session.unpack(self.v.packet(pkt)), "OK")
        self.cmd("rm secret")
        self.assertFalse(self.v.packet(pkt))
        self.assertEqual(self.cmd("cat secret"), "ENOENT")

    def test_fs(self):
        for i in range(8):
            self.assertEqual(self.cmd(f"write /tmp/f{i} hello world"), "OK")
        self.assertEqual(self.cmd("write ninth x"), "OK")
        self.assertEqual(self.cmd("cat ninth"), "x")
        self.assertEqual(self.cmd("cat f3"), "hello world")
        self.assertEqual(self.cmd("rm f3"), "OK")
        self.assertEqual(self.cmd("write full x"), "OK")
        self.assertEqual(self.cmd("cat /tmp/../flash"), "ENOENT")

    def test_paths(self):
        self.assertEqual(self.cmd("pwd"), "/tmp")
        self.assertEqual(self.cmd("mkdir docs"), "OK")
        self.assertEqual(self.cmd("cd docs"), "OK")
        self.assertEqual(self.cmd("pwd"), "/tmp/docs")
        self.assertEqual(self.cmd("write original example"), "OK")
        self.assertEqual(self.cmd("cp original other"), "OK")
        self.assertEqual(self.cmd("mv other ../moved"), "OK")
        self.assertEqual(self.cmd("cat ../moved"), "example")
        self.assertEqual(self.cmd("rm original"), "OK")
        self.assertEqual(self.cmd("cd .."), "OK")
        self.assertEqual(self.cmd("rmdir docs"), "OK")
        self.assertEqual(self.cmd("ls /sd"), "ENODEV")
        self.assertEqual(self.cmd("rm /tmp"), "EBUSY")
        self.assertEqual(self.cmd("write 1:/x fail"), "EINVAL")
        self.assertEqual(self.cmd("write /stock/x fail"), "EROFS")

    def test_clear(self):
        before = self.v.pixels()
        self.assertEqual(self.cmd("clear"), "\x1b[2J\x1b[H")
        self.v.call("schedule", 40)
        self.assertEqual(before, self.v.pixels())
        for i, c in enumerate("clear", 2):
            self.v.events.append(256 + ord(c))
            self.v.call("schedule", i * 40)
        self.v.events.append(13)
        self.v.call("schedule", 280)
        self.assertEqual(
            [line[2] for line in self.v.lines], ["/tmp $ "]
        )

    def test_local_tty_prompt(self):
        self.assertNotIn("Welcome to PiOS.", [line[2] for line in self.v.lines])
        self.assertNotIn("ARM emulated", str(self.v.lines))
        self.assertNotIn("BT connected", str(self.v.lines))
        self.key(*"echo $HOME", 13)
        self.assertIn("/root", [line[2] for line in self.v.lines])
        self.key(*"mkdir /tmp/sub", 13, *"cd /tmp/sub", 13)
        rows = [line[2] for line in self.v.lines]
        self.assertEqual(rows[-2:], ["/tmp $ cd /tmp/sub", "/tmp/sub $ "])
        self.assertEqual(self.v.lines[-1][1] - self.v.lines[-2][1], 16)
        self.key(*"cd", 13)
        self.assertIn("ENODEV", [line[2] for line in self.v.lines])
        self.assertEqual(self.prompt_line(), "/tmp/sub $ ")
        self.assertTrue(any(y == 114 and text == "$" and color == 0xf800
                            for _, y, text, color in self.v.lines))
        self.key(*"export HOME=/tmp", 13, *"cd", 13, *"pwd", 13)
        self.assertIn("/tmp", [line[2] for line in self.v.lines])
        self.key(*"export HOME=/root", 13, *"cd /tmp/sub", 13)
        self.key(*"clear", 13)
        self.assertEqual([line[2] for line in self.v.lines], ["/tmp/sub $ "])

    def test_local_empty_ls_and_mutations(self):
        self.key(*"mkdir /tmp/empty", 13)
        self.assertEqual([line[2] for line in self.v.lines][-2:],
                         ["/tmp $ mkdir /tmp/empty", "/tmp $ "])
        self.key(*"ls /tmp/empty", 13)
        self.assertEqual([line[2] for line in self.v.lines][-2:], ["..", "/tmp $ "])
        self.key(*"cd /tmp/empty", 13, *"touch a", 13, *"ls", 13)
        self.assertEqual([line[2] for line in self.v.lines][-2:], ["a", "/tmp/empty $ "])
        self.key(*"rm a", 13)
        self.assertEqual([line[2] for line in self.v.lines][-2:],
                         ["/tmp/empty $ rm a", "/tmp/empty $ "])
        self.key(*"ls", 13)
        self.assertEqual([line[2] for line in self.v.lines][-2:], ["..", "/tmp/empty $ "])
        self.key(*"ls /missing", 13)
        self.assertEqual([text for _, y, text, _ in self.v.lines if y < 114][-1], "ENOENT")
        self.assertEqual(self.prompt_line(), "/tmp/empty $ ")
        self.assertTrue(any(y == 114 and text == "$" and color == 0xf800
                            for _, y, text, color in self.v.lines))
        self.assertEqual(self.cmd("ls /tmp/empty"), "..")
        self.assertEqual(self.cmd("ls /tmp/empty 0"), "(empty)")

    def test_ping(self):
        ticket = self.submit("ping")
        self.assertEqual(self.cmd("@wait " + ticket), "pending")
        self.v.call("schedule", 30)
        self.assertEqual(self.finish("ping:gateway", fetch("ping:gateway")), ticket)
        self.assertIn("pong 30 ms", self.result(ticket))
        self.assertEqual(self.cmd("ping -f"), "EINVAL")
        ticket = self.submit("ping 127.0.0.1")
        with patch(
            "bridge.subprocess.run",
            return_value=SimpleNamespace(returncode=0, stdout="icmp_seq=1 time=1 ms"),
        ):
            self.finish("ping:127.0.0.1", fetch("ping:127.0.0.1"))
        self.assertIn("Linux ICMP: OK", self.result(ticket))

    def test_log_privacy_and_wrap(self):
        self.cmd("write private secret")
        self.cmd("rm nonexistent")
        self.cmd("clear")
        report = self.cmd("dmesg")
        self.assertIn("fs.pts0 rm ENOENT", report)
        for value in ("private", "secret", "nonexistent"):
            self.assertNotIn(value, report)
        self.assertEqual(self.cmd("cat /proc/kmsg"), report)
        for i in range(66):
            self.cmd("badcmd")
        self.assertIn("unknown command", self.cmd("dmesg 63"))
        self.assertEqual(self.cmd("dmesg 64"), "(empty)")

    def test_gateway(self):
        a = self.submit("get example")
        self.assertEqual(self.poll("get:example"), a)
        self.assertEqual(self.cmd("get ip"), "EBUSY: foreground")
        self.assertEqual(self.cmd("@intr " + a), "done\nECANCELED")
        self.assertEqual(self.cmd(wire_reply(a, "late")), "ENOENT")
        b = self.submit("get ip")
        self.assertEqual(self.cmd(wire_reply(b, "early")), "ENOENT")
        self.assertEqual(self.finish("get:ip", "pending"), b)
        self.assertEqual(self.result(b), "pending")  # Payload is not a control reply.
        self.assertEqual(self.cmd(wire_reply(b, "duplicate")), "ENOENT")
        self.assertEqual(self.cmd("@data untagged"), "EINVAL")
        c = self.submit("gsm example")
        self.assertEqual(self.poll("gsm:example"), c)
        with patch("bridge.gsm_device", return_value=None):
            self.assertEqual(fetch("gsm:example"), "GSM: ENETDOWN")
        self.assertEqual(fetch("file:///etc/passwd"), "EACCES")
        self.assertEqual(fetch("get:gsmstatus"), "EACCES")
        self.v.call("schedule", 31000)
        self.assertEqual(self.result(c), "ETIMEDOUT")
        self.assertEqual(self.cmd(wire_reply(c, "late")), "ENOENT")
        self.assertEqual(self.cmd("@poll"), "")
        self.cmd("stop net")
        self.assertEqual(self.cmd("get example"), "ENETDOWN")

    def test_queue_three_processes(self):
        local = foreground_id(self.local("get example"))
        remote = self.submit("ping remote")
        self.assertIsNotNone(local)
        rows = self.processes()
        sh = {tty: int(pid) for pid, ppid, state, tty, ticks, name in rows if name == "sh"}
        self.assertEqual(
            {(int(ppid), state, tty, name) for pid, ppid, state, tty, ticks, name in rows if name != "sh"},
            {(sh["remote"], "block", "remote", "ping"), (sh["tty1"], "block", "tty1", "get")},
        )
        self.assertEqual(self.cmd("@wait " + local), "ENOENT")
        self.assertEqual(self.cmd("@intr " + local), "ENOENT")

        # A third real ARM PID submits GSM alongside both tty children. It
        # cannot retrieve or cancel their tickets even with exact IDs.
        elf = compile_user_elf(r"""
            static inline int net(unsigned op, const char *arg, char *out) {
                register uint32_t r0 __asm__("r0") = op;
                register uint32_t r1 __asm__("r1") = (uint32_t)(uintptr_t)arg;
                register uint32_t r2 __asm__("r2") = (uint32_t)(uintptr_t)out;
                register uint32_t r3 __asm__("r3") = 128;
                register uint32_t r7 __asm__("r7") = 30;
                __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r7) : "memory");
                return (int)r0;
            }
            void _start(void) {
                char msg[128], id[9];
                if (net(5, "LOCAL", msg) != -2 || net(6, "REMOTE", msg) != -2 ||
                    net(10, "LOCAL", msg) != -2) sys_exit(1);
                if (net(4, "status", msg)) sys_exit(2);
                for (unsigned i = 0; i < sizeof id; i++) id[i] = msg[i + 7];
                if (net(10, id, msg)) sys_exit(3);
                sys_write(1, msg, 10);
                sys_exit(0);
            }
        """.replace("LOCAL", local).replace("REMOTE", remote))
        name = b"gsm-fixture\0"
        image = self.v.call("malloc", len(elf) + len(name))
        self.assertNotEqual(image, 0)
        self.v.cpu.mem_write(image, elf + name)
        pid = self.v.call("proc_create_elf_mem", image, len(elf), 2, 0xFFFFFFFF, image + len(elf))
        self.v.call("free", image)
        self.assertGreater(pid, 0)
        self.v.call("proc_run")
        self.assertEqual(self.finish("get:example", "local only"), local)
        self.assertEqual(self.finish("ping:remote", "remote only"), remote)
        gsm = self.finish("gsm:status", "radio down")
        self.assertNotIn(gsm, (local, remote))
        self.assertEqual(self.result(remote), "remote only")
        self.assertEqual(self.cmd("@wait " + local), "ENOENT")
        self.assertEqual(self.v.call("proc_wait", pid, self.v.buffer), pid)
        self.assertEqual(int.from_bytes(self.v.cpu.mem_read(self.v.buffer, 4), "little"), 0)
        self.assertEqual(bytes(self.v.cpu.mem_read(self.v.addr["proc_stdout"], 10)), b"radio down")
        self.assertEqual(self.local("tty"), "tty1")
        self.assertEqual(self.cmd("tty"), "remote")

    def test_queue_process_exit(self):
        old = self.submit("get example")
        self.assertEqual(self.poll("get:example"), old)
        shells = {tty: int(pid) for pid, _, _, tty, _, name in self.processes() if name == "sh"}
        pid = shells["remote"]
        local_pid = shells["tty1"]
        self.assertEqual(self.v.call("proc_kill", pid, 9), 0)
        self.v.call("proc_run")
        self.assertEqual(self.cmd(wire_reply(old, "old owner")), "ENOENT")
        self.assertEqual(self.result(old), "ECANCELED")
        self.assertFalse(any(row[-1] == "get" for row in self.processes()))
        self.assertEqual(self.local("tty"), "tty1")
        self.assertTrue(any(int(row[0]) == local_pid and row[3] == "tty1" and row[-1] == "sh"
                            for row in self.processes()))
        new = self.submit("get ip")
        self.assertNotEqual(new, old)
        self.assertEqual(self.finish("get:ip", "new owner"), new)
        self.assertEqual(self.cmd("@wait " + old), "ENOENT")
        self.assertTrue(any(row[3] == "remote" and row[-1] == "sh" and int(row[0]) != pid
                            for row in self.processes()))

    def test_bin_namespace(self):
        self.assertIn("/bin", self.cmd("ls /").split())
        self.assertEqual(self.cmd("cd /bin"), "OK")
        self.assertEqual(self.list_bin()[0], "sh")
        self.assertTrue({"ls", "ping", "pkg", "top", "jobs", "write", "uname"}.issubset(self.list_bin()))
        self.assertTrue(self.cmd("cat sh").startswith(".ELF"))
        self.assertTrue(self.cmd("cat /bin/ping").startswith(".ELF"))
        for name in ("ls", "echo"):
            self.v.cpu.mem_write(self.v.buffer, f"/bin/{name}".encode() + b"\0")
            ptr = self.v.call("bin_lookup", self.v.buffer)
            if name == "ls": applet = ptr
            else: self.assertEqual(applet, ptr)
        self.assertEqual(self.cmd("rm /bin/ping"), "EROFS")
        self.assertEqual(self.cmd('echo "a  b" c'), "a  b c")
        self.assertEqual(self.cmd('echo "" x'), " x")
        self.assertEqual(self.cmd('echo "missing'), "EINVAL")
        self.assertEqual(self.cmd("echo " + "x " * 12), "E2BIG")
        self.assertEqual(self.cmd("write sh wrong"), "EROFS")
        self.assertEqual(self.cmd("rm sh"), "EROFS")
        self.assertEqual(self.cmd("mkdir /bin/bad"), "EROFS")
        self.assertEqual(self.cmd("run /bin/missing"), "ENOENT")
        # Start an actual second ARM user shell, return to its parent on exit.
        parent = self.cmd("procs")
        self.assertEqual(self.cmd("run /bin/sh"), "")
        self.assertGreater(self.cmd("procs").count(" sh"), parent.count(" sh"))
        self.assertIn("exit 0", self.cmd("exit"))

    def test_full_catalog_over_bridge(self):
        source = Path("build/hello.elf")
        names = ["a" * 12, "b" * 12, "c" * 12, "d" * 12, "pkg"]
        with tempfile.TemporaryDirectory() as temp, patch.dict(os.environ, {"PIOS_APP_CATALOG": temp}):
            publish(Path(temp), [f"{name}={source}" for name in names])
            ticket = self.submit("pkg list")
            self.assertEqual(self.finish("pkg:list", fetch("pkg:list")), ticket)
            prefix = digest(source.read_bytes())[:7]
            self.assertEqual(self.result(ticket), " ".join(f"{n}@{prefix}" for n in names))

    def test_local_package_update(self):
        image = Path("build/hello.elf").read_bytes()
        with tempfile.TemporaryDirectory() as temp, patch.dict(os.environ, {"PIOS_APP_CATALOG": temp}):
            root = Path(temp)
            source = root / "input.elf"
            source.write_bytes(image)
            publish(root, [f"hello={source}"])
            p = self.submit("pkg list")
            self.assertEqual(self.finish("pkg:list", fetch("pkg:list")), p)
            self.assertEqual(self.result(p), "hello@" + digest(image)[:8])
            def pull(action):
                ticket = self.submit(f"pkg {action} hello")
                pump = PackagePump()
                def command(line):
                    self.assertLessEqual(len(line), 111)
                    return self.cmd(line)
                pump.tick(command)
                # Downloads do not block ordinary requests on the authenticated link.
                ping = foreground_id(self.local("ping"))
                self.assertEqual(self.finish("ping:gateway", "pong"), ping)
                for i in range(len(image)//40+4):
                    pump.tick(command)
                    if pump.stream is None: break
                return self.result(ticket)
            self.assertEqual(pull("install"), "installed /bin/hello 1.0.0")
            self.assertEqual(self.cmd("run hello"), "Hello from /bin/hello!\nexit 0")
            self.assertEqual(self.cmd("pkg install hello"), "EEXIST")
            self.assertEqual(self.cmd("pkg update sh"), "EROFS")
            self.assertEqual(self.cmd("pkg install ls"), "EROFS")
            self.assertEqual(self.cmd("pkg install ../evil"), "EINVAL")
            self.assertEqual(self.cmd("pkg update missing"), "ENOENT")
            # Incomplete or corrupted updates must never replace the live image.
            t = self.submit("pkg update hello")
            self.assertEqual(self.cmd("@pkgpoll"), t + " pkg:update:hello")
            self.assertEqual(self.cmd(f"@pkg {t} begin 52 " + "0"*64), "OK")
            self.assertEqual(self.cmd(f"@pkg {t} part 1 00"), "EINVAL")
            self.assertEqual(self.result(t), "EINVAL")
            t = self.submit("pkg update hello")
            self.cmd("@pkgpoll")
            self.assertEqual(self.cmd(f"@pkg {t} begin 52 " + "0"*64), "OK")
            self.cmd(f"@pkg {t} part 0 " + "00"*40)
            self.cmd(f"@pkg {t} part 40 " + "00"*12)
            self.assertEqual(self.cmd(f"@pkg {t} end"), "EIO")
            self.assertEqual(self.result(t), "EIO")
            self.assertEqual(self.cmd("run /bin/hello"), "Hello from /bin/hello!\nexit 0")
            t = self.submit("pkg update hello")
            self.cmd("@pkgpoll")
            for frame in packet_stream(t, b"X"*80):
                response = self.cmd(frame)
            self.assertEqual(response, "EINVAL")  # valid digest, not a PiOS ELF
            self.assertIn("Hello from", self.cmd("run /bin/hello"))
            updated = image.replace(b"Hello from", b"Ready from")
            self.assertNotEqual(digest(updated), digest(image))
            source.write_bytes(updated)
            publish(root, [f"hello={source}"])
            self.assertEqual(pull("update"), "updated /bin/hello 1.0.0 -> 1.0.0")
            self.assertEqual(self.cmd("run /bin/hello"), "Ready from /bin/hello!\nexit 0")
            self.assertIn("hello", self.list_bin())
            from console import command_names
            with patch("console.query", side_effect=lambda _, line: self.cmd(line)):
                self.assertIn("hello", command_names(None))
            self.assertEqual(self.cmd("hello"), "Ready from /bin/hello!\n")

    def test_install_and_run_cpu_benchmark(self):
        image = Path("build/bench.elf").read_bytes()
        with tempfile.TemporaryDirectory() as temp, patch.dict(os.environ, {"PIOS_APP_CATALOG": temp}):
            publish(Path(temp), ["bench=build/bench.elf"])
            ticket = self.submit("pkg install bench")
            pump = PackagePump()
            for _ in range(len(image) // 40 + 5):
                pump.tick(self.cmd)
                if pump.stream is None:
                    break
            self.assertEqual(self.result(ticket), "installed /bin/bench 1.1.0")
            self.assertIn("bench", self.list_bin())
            self.assertEqual(self.cmd("bench -V"), "bench 1.1.0")
            self.assertIn("Usage", self.cmd("bench --help"))
            result = self.cmd("run bench 4")
            self.assertIn("CPU bench: 4096 iterations", result)
            self.assertIn("checksum: 3497634869", result)
            self.assertIn("CPU timing unavailable", result)
            self.assertIn("exit 0", result)
            self.assertIn("exit 2", self.cmd("run bench 0"))
            self.assertIn("exit 2", self.cmd("run bench 16385"))
            self.assertIn("exit 2", self.cmd("run bench stress 6"))
            self.assertNotIn(" bench", self.cmd("procs"))

            # Drive the board accounting path with a simulated timer. This
            # verifies the timing/reporting logic, not real handset speed.
            from unicorn import UC_HOOK_CODE, UC_HOOK_INTR
            from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R7
            self.v.cpu.mem_map(0x81003000, 4096)
            self.v.irq_every = 0
            self.v.put(self.v.addr["platform"], 0)
            clock = 0

            def advance(cpu, pc, size, data):
                nonlocal clock
                self.v.put(0x8100300C, clock)
                clock += 1200

            addr = self.v.addr["sys_timer_ms"]
            self.v.cpu.hook_add(UC_HOOK_CODE, advance, None, addr, addr)
            # The explicit clock advances on every hardware timer read,
            # including scheduler work. Deferred foreground completion
            # therefore includes real (fixture) loop/other-process time.
            # Independently integrate the intervals passed to the CPU
            # accounting boundary, not its reported counters or load.
            attributed, samples = {}, []
            before = pending_pid = None

            def running_pid(cpu):
                proc = int.from_bytes(cpu.mem_read(self.v.addr["current"], 4), "little")
                # The ARM struct proc begins with a 32-bit next pointer, then pid.
                return int.from_bytes(cpu.mem_read(proc + 4, 4), "little") if proc else 0

            def sampled(cpu, number, _):
                nonlocal pending_pid
                if number == 2 and cpu.reg_read(UC_ARM_REG_R7) == 37: # SYS_CPU
                    pending_pid = running_pid(cpu)

            def accounted(cpu, pc, size, data):
                nonlocal before, pending_pid
                now, pid = cpu.reg_read(UC_ARM_REG_R0), running_pid(cpu)
                if before is not None:
                    attributed[pid] = attributed.get(pid, 0) + ((now - before) & 0xffffffff)
                before = now
                if pid and pending_pid == pid:
                    samples.append((pid, now, attributed.get(pid, 0)))
                    pending_pid = None

            self.v.cpu.hook_add(UC_HOOK_INTR, sampled)
            addr = self.v.addr["charge_cpu"]
            self.v.cpu.hook_add(UC_HOOK_CODE, accounted, None, addr, addr)
            result = self.completed_command("run bench stress 1")
            self.assertIn("CPU stress: 262144 iterations", result)
            self.assertIn("checksum: 2009472051", result)
            self.assertGreaterEqual(len(samples), 2, samples)
            self.assertEqual(len({row[0] for row in samples}), 1, samples)
            elapsed = samples[-1][2] - samples[0][2]
            peaks = []
            for (_, t0, c0), (_, t1, c1) in zip(samples, samples[1:]):
                dt, busy = t1 - t0, c1 - c0
                self.assertGreaterEqual(dt, 100)
                self.assertGreater(busy, 0)
                self.assertLessEqual(busy, dt)
                peaks.append((1000 * busy + dt // 2) // dt)
            peak = max(peaks)
            self.assertGreaterEqual(elapsed, 1000)
            self.assertIn(f"CPU: {elapsed} ms", result)
            self.assertIn(f"{262144 // elapsed} kiter/s", result)
            self.assertIn(f"Peak bench CPU: {peak // 10}.{peak % 10}%", result)
            self.assertIn("exit 0", result)

    def test_pkg_self_update_and_progress(self):
        self.v.cpu.mem_write(self.v.addr["repo_source"], b"\0")  # legacy transport
        image = compiled_manager(FIRST)
        self.assertEqual(self.cmd("pkg version"), f"pkg {RESIDENT}")
        self.assertEqual(self.cmd("pkg -Q pkg"), f"pkg {RESIDENT}")
        self.assertEqual(self.cmd("pkg install pkg"), "EEXIST")
        self.assertEqual(self.cmd("pkg update ls"), "EROFS")
        self.assertEqual(self.cmd("pkg update sh"), "EROFS")
        with tempfile.TemporaryDirectory() as temp, patch.dict(os.environ, {"PIOS_APP_CATALOG": temp}):
            root = Path(temp)
            source = root / "pkg.elf"
            source.write_bytes(image)
            publish(root, [f"pkg={source}"])
            self.assertIn("pkg@", listing())

            def begin(data):
                ticket = self.submit("pkg update pkg")
                self.assertEqual(self.cmd("@wait " + ticket), "pending\nWaiting for pkg")
                self.assertEqual(self.cmd("@pkgpoll"), ticket + " pkg:update:pkg")
                frames = iter(packet_stream(ticket, data))
                self.assertEqual(self.cmd(next(frames)), "OK")
                self.assertEqual(self.cmd("@wait " + ticket),
                                 f"pending\nDownload pkg\n[----------] 0%\n0/{len(data)} B")
                for _ in range(50):
                    self.assertEqual(self.cmd(next(frames)), "OK")
                self.assertEqual(self.cmd("@wait " + ticket),
                                 f"pending\nDownload pkg\n[{'#' * (20000 // len(data))}{'-' * (10 - 20000 // len(data))}] {200000 // len(data)}%\n2000/{len(data)} B")
                return ticket, frames

            ticket, frames = begin(catalog("pkg"))
            self.assertEqual(self.local("pkg version"), f"pkg {RESIDENT}")
            for frame in frames:
                self.assertEqual(self.cmd(frame), "OK")
            self.assertEqual(self.result(ticket), f"updated /bin/pkg {RESIDENT} -> {FIRST}")
            self.assertEqual(self.cmd("pkg version"), f"pkg {FIRST}")
            self.assertEqual(self.list_bin().count("pkg"), 1)

            changed = compiled_manager(SECOND)
            self.assertNotEqual(changed, image)
            ticket, frames = begin(changed)
            self.assertEqual(self.cmd("@intr " + ticket), "done\nECANCELED")
            self.assertEqual(self.cmd(next(frames)), "ENOENT")
            self.assertEqual(self.cmd("pkg version"), f"pkg {FIRST}")
            ticket, frames = begin(changed)
            for frame in frames:
                self.assertEqual(self.cmd(frame), "OK")
            self.assertEqual(self.result(ticket), f"updated /bin/pkg {FIRST} -> {SECOND}")
            self.assertEqual(self.cmd("pkg version"), f"pkg {SECOND}")
            self.assertEqual(self.cmd("pkg -Q pkg"), f"pkg {SECOND}")
            fresh = Vita(); self.addCleanup(fresh.close)
            self.assertEqual(fresh.command("pkg version"), f"pkg {RESIDENT}")
            self.assertEqual(fresh.command("pkg -Q pkg"), f"pkg {RESIDENT}")

    def test_pkg_keypad_progress(self):
        self.v.cpu.mem_write(self.v.addr["repo_source"], b"\0")  # legacy transport
        self.key(*"pkg update pkg", 13)
        ticket, name = self.cmd("@pkgpoll").split()
        self.assertEqual(name, "pkg:update:pkg")
        image = compiled_manager(FIRST)
        frames = packet_stream(ticket, image)
        self.assertEqual(self.cmd(next(frames)), "OK")
        self.assertEqual(self.cmd(next(frames)), "OK")
        for _ in range(10):
            self.step(100)
            rows = [text for _, _, text, _ in self.v.lines]
            if "Download pkg" in rows:
                break
        self.assertIn("Download pkg", rows)
        self.assertIn(f"40/{len(image)} B", rows)
        self.key(0x103)
        self.step(100)
        self.assertEqual(self.cmd(next(frames)), "ENOENT")
        self.assertEqual(self.cmd("pkg version"), f"pkg {RESIDENT}")

    def test_pkg_cancellation(self):
        self.v.cpu.mem_write(self.v.addr["repo_source"], b"\0")  # legacy transport
        image = Path("build/hello.elf").read_bytes()
        t = self.submit("pkg install hello")
        self.cmd("@pkgpoll")
        frames = packet_stream(t, image)
        self.assertEqual(self.cmd(next(frames)), "OK")
        self.assertEqual(self.cmd(next(frames)), "OK")
        self.assertEqual(self.cmd("@intr " + t), "done\nECANCELED")
        self.assertEqual(self.cmd(next(frames)), "ENOENT")
        self.assertNotIn("hello", self.list_bin())
        self.assertEqual(self.result(t), "ECANCELED")
        u = self.submit("pkg install hello")
        self.assertEqual(self.cmd("@pkgpoll"), u + " pkg:install:hello")
        self.assertEqual(self.cmd(next(packet_stream(u, image))), "OK")
        self.v.call("schedule", 31001)
        self.assertEqual(self.result(u), "ETIMEDOUT")
        self.assertNotIn("hello", self.list_bin())
        oversized = self.submit("pkg install hello")
        self.cmd("@pkgpoll")
        self.assertEqual(self.cmd(f"@pkg {oversized} begin {MAX_BYTES+1} " + "0"*64), "EINVAL")
        self.assertEqual(self.result(oversized), "EINVAL")
        stopped = self.submit("pkg install hello")
        self.cmd("@pkgpoll")
        self.assertEqual(self.cmd(next(packet_stream(stopped, image))), "OK")
        self.assertEqual(self.local("stop net"), "")
        self.assertEqual(self.result(stopped), "ENETDOWN")
        self.assertEqual(self.cmd("@pkg " + stopped + " end"), "ENOENT")
        self.assertNotIn("hello", self.list_bin())

    def test_catalog_boundary(self):
        source = Path("build/hello.elf")
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            publish(root, [f"hello={source}"])
            data = source.read_bytes()
            path = root / f"hello-{digest(data)}.elf"
            path.write_bytes(bytes(len(data)))
            with self.assertRaises(ValueError): catalog("hello", root)
            path.unlink()
            path.symlink_to(source.resolve())
            with self.assertRaises(OSError): catalog("hello", root)
            with self.assertRaises(FileNotFoundError): catalog("../hello", root)
            for name in ("sh", "run", "ls", "write"):
                with self.assertRaises(ValueError): publish(root, [f"{name}={source}"])
            with patch.dict(os.environ, {"PIOS_APP_CATALOG": str(root / "missing")}):
                self.assertEqual(listing(), "ENOENT")

    def test_host_foreground_console(self):
        from contextlib import redirect_stderr, redirect_stdout
        from io import StringIO
        from console import command_line, run
        from tty_wire import command_allowed

        for name in ("@wait", "@intr"):
            self.assertTrue(command_allowed(name + " 12345678"))
            self.assertFalse(command_allowed(name + " 12345678 x"))
        for name in ("@poll", "@pkgpoll", "@time 1", "@data 00000001 alien"):
            self.assertFalse(command_allowed(name))
        self.assertEqual(command_line(["echo", "blue  sky", ""]), 'echo "blue  sky" ""')

        queries = []
        def query(_, line):
            queries.append(line)
            if line.startswith("@wait "):
                self.finish("get:example", "only from gateway")
            return self.cmd(line)
        with patch("console.query", side_effect=query), redirect_stdout(StringIO()) as out:
            run(None, "get example", once=True)
        self.assertEqual(out.getvalue(), "only from gateway\n")
        self.assertEqual(len(queries), 2)

        replies = ["\x1equeued 00000002", "pending\nWaiting for bench",
                   "pending\nDownload bench\n40/100 B (40%)",
                   "pending\nDownload bench\n100/100 B (100%)",
                   "done\ninstalled /bin/bench 1.1.0"]
        with patch("console.query", side_effect=replies), patch("console.time.sleep"), \
             redirect_stderr(StringIO()) as err, redirect_stdout(StringIO()) as out:
            run(None, "pkg install bench", once=True)
        self.assertEqual(out.getvalue(), "installed /bin/bench 1.1.0\n")
        self.assertIn("40/100 B (40%)", err.getvalue())
        self.assertIn("100/100 B (100%)", err.getvalue())

        def interrupt(_, line):
            if line.startswith("@wait "): raise KeyboardInterrupt
            return self.cmd(line)
        with patch("console.query", side_effect=interrupt):
            with self.assertRaises(KeyboardInterrupt):
                run(None, "gsm", once=True)
        self.assertEqual(self.cmd("@poll"), "")
        self.assertEqual(self.cmd("tty"), "remote")

    def test_nested_shell_foreground_returns_to_parent(self):
        self.assertEqual(self.cmd("run /bin/sh"), "")
        ticket = self.submit("get ip")
        self.assertEqual(self.finish("get:ip", "nested shell"), ticket)
        self.assertEqual(self.result(ticket), "nested shell")
        self.assertEqual(self.cmd("exit"), "exit 0")
        self.assertEqual(self.cmd("echo parent"), "parent")

    def test_host(self):
        session = Session(os.urandom(32))
        cmds = ["shutdown --help", "cat -V", "pkg -Q", "echo parity", "write x hello", "cat x", "shutdown"]
        data = bytearray(session.key)
        for c in cmds:
            msg = session.pack(c)
            data += bytes([len(msg)]) + msg
        stream = subprocess.check_output(["build/pios", "--wire"], input=data)
        session.counter = 0
        for cmd in cmds:
            session.counter += 1
            n = stream[0]
            self.assertEqual(session.unpack(stream[1 : n + 1]), self.cmd(cmd))
            stream = stream[n + 1 :]
        self.assertFalse(stream)


if __name__ == "__main__":
    if "--firmware" in sys.argv:
        args = SimpleNamespace(backup=Path("backup"), fphelper=Path(sys.argv[-1]))
        data = packet(args, bytes(6), os.urandom(32))
        assert len(data) == 221154 and data[12:16] == b"VBT1"
        print("USB + BT packet OK")
    else:
        unittest.main(verbosity=2)
