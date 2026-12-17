import os
import subprocess
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from boot import packet
from bridge import Session, fetch, local_request


class Tests(unittest.TestCase):
    def setUp(self):
        self.v = Vita()
        self.cmd = self.v.command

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
        self.cmd("start lcd")
        self.v.call("schedule", 100)
        self.assertGreater(self.v.frames, before)
        self.assertEqual(self.cmd("cat /proc/uptime"), "100 ms")

    def test_user_shell_process(self):
        self.assertIn("PID PPID STATE", self.cmd("procs"))
        lines = self.cmd("procs").splitlines()
        shell = next(line for line in lines[1:] if line.endswith(" sh"))
        self.assertEqual(shell.split()[3], "remote")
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
        for label in ("STATE", "COMMAND", "Kernel tasks", "RUNS", "pages free"):
            self.assertIn(label, top)
        self.assertIn("remoted", top)
        self.assertNotIn("100.0%", top)

    def test_cpu_accounting(self):
        # Exercise the board path with an explicit MMIO clock fixture.
        from unicorn import UC_HOOK_CODE

        self.assertIn("CPU unavailable (emu)", self.cmd("cpu"))
        self.v.cpu.mem_map(0x81003000, 4096)
        self.v.put(self.v.addr["platform"], 0)
        clock = 0xFFFFFE00

        def advance(cpu, pc, size, data):
            nonlocal clock
            self.v.put(0x8100300C, clock)
            clock = (clock + 5) & 0xFFFFFFFF

        addr = self.v.addr["sys_timer_ms"]
        self.v.cpu.hook_add(UC_HOOK_CODE, advance, None, addr, addr)
        self.assertIn("CPU sampling", self.cmd("cpu"))
        clock = (clock + 975) & 0xFFFFFFFF
        result = self.cmd("cpu")
        self.assertIn("CPU proc ", result)
        self.assertIn("PID CPU% MS KiB", result)
        first = result.splitlines()[0].split()
        self.assertAlmostEqual(float(first[2][:-1]) + float(first[4][:-1]), 100.0)
        pid, pct, ms, kib = result.splitlines()[2].split()
        self.assertEqual(pid, "1")
        self.assertGreater(float(pct), 0)
        self.assertEqual(float(pct), float(first[2][:-1]))
        self.assertGreater(int(ms), 0)
        self.assertGreater(int(kib), 0)

    def test_top(self):
        lines = self.cmd("top").splitlines()
        self.assertTrue(lines[0].startswith("top "))
        self.assertTrue(lines[0].endswith(" ms"))
        self.assertTrue(any(l.startswith("mem ") and "pages" in l for l in lines))
        self.assertTrue(any(l.startswith("p 1 0 run remote") for l in lines))
        self.assertTrue(any(l.startswith("t 2 tty1 run") for l in lines))
        self.assertTrue(any(" lcd " in l for l in lines))

    def test_fslog_and_unknown(self):
        self.cmd("write flg.txt data")
        self.assertIn("fs.pts0 write OK", self.cmd("dmesg"))
        self.cmd("rm /tmp/flg.txt")
        self.assertIn("fs.pts0 rm OK", self.cmd("dmesg"))
        self.cmd("nope")
        self.assertIn("sh.pts0 unknown command ENOENT", self.cmd("dmesg"))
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
        self.assertEqual(self.cmd("gsm"), "queued -> /tmp/http")
        self.assertEqual(self.cmd("@poll"), "gsmstatus")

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
        # Multi-tap "ps": one 7, pause, four 7s, then enter.
        for time, key in zip([40, 800, 840, 880, 920, 960], "77777#"):
            self.v.events.append(ord(key))
            self.v.call("schedule", time)
        self.assertNotEqual(before, self.v.pixels())
        self.assertIn(
            b"TID TASK", bytes(self.v.cpu.mem_read(self.v.addr["history"], 8 * 27))
        )

    def key(self, *keys):
        for key in keys:
            self.v.events.append(key if isinstance(key, int) else 256 + ord(key))
            self.step()
            if key in (1, 4, 5, 13):
                self.v.events.append(-key)
                self.step()

    def step(self, delta=40):
        self.now = getattr(self, "now", 0) + delta
        self.v.call("schedule", self.now)

    def prompt(self):
        return "".join(t for x, y, t, _ in self.v.lines if y == 114 and x > 2)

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
        self.assertIn("$", [t for _, _, t, _ in self.v.lines])
        self.key(*"tty", 13)
        self.assertIn("tty1", [t for _, _, t, _ in self.v.lines])

    def test_live_ping(self):
        self.key(*"ping", 13)
        self.assertEqual(self.cmd("@poll"), "ping:gateway")
        self.cmd("@data pong")
        self.step(500)
        self.assertEqual(self.cmd("@poll"), "")
        self.step(550)
        self.assertEqual(self.cmd("@poll"), "ping:gateway")
        self.cmd("@data pong")
        self.hold(1)
        self.key(ord("2"))
        self.step(2000)
        self.assertEqual(self.cmd("@poll"), "")
        self.assertIn("$", [t for _, _, t, _ in self.v.lines])

    def test_cursor(self):
        def bar(x):
            pixels = memoryview(self.v.pixels()).cast("H")
            return list(pixels[x * 128 + 3 : x * 128 + 13])

        self.assertEqual(bar(14), [0x4FC0] * 10)
        frames = self.v.frames
        self.step(440)
        self.assertEqual(self.v.frames, frames)
        self.step(80)
        self.assertEqual(bar(14), [0] * 10)
        self.key("t", "o", 1)
        self.assertEqual(self.prompt(), "touch ")
        self.assertEqual(bar(50), [0x4FC0] * 10)
        self.step(520)
        self.assertEqual(bar(50), [0] * 10)
        self.step(500)
        self.assertEqual(bar(50), [0x4FC0] * 10)
        self.key(*("x" * 23))
        self.assertEqual(bar(158), [0x4FC0] * 10)
        self.key(8)
        before = self.v.frames
        self.step(540)
        self.assertEqual(before, self.v.frames)
        self.key(13)
        self.assertEqual(bar(158), [0x4FC0] * 10)

    def hold(self, code=13):
        self.v.events.append(code)
        self.step()
        self.step(600)
        self.v.events.append(-code)
        self.step()

    def test_ctrl_sticky_and_codes(self):
        self.key(*"ec alfa beta")
        self.hold(1)
        self.assertIn("Ctrl", str(self.v.lines))
        self.assertEqual(self.prompt(), "ec alfa beta")
        self.key(4, "x")
        self.assertNotIn("Ctrl", str(self.v.lines))
        self.assertEqual(self.prompt(), "xec alfa beta")
        self.hold(1)
        self.key(5, "!")
        self.assertEqual(self.prompt(), "xec alfa beta!")
        self.hold(1)
        self.key(ord("*"))
        self.assertEqual(self.prompt(), "xec alfa ")
        self.hold(1)
        self.key(ord("4"), "z")
        self.assertEqual(self.prompt(), "xec zalfa ")
        self.hold(1)
        self.key(ord("6"), "!")
        self.assertEqual(self.prompt(), "xec zalfa !")
        self.hold(1)
        self.key(1)
        self.assertNotIn("Ctrl", str(self.v.lines))
        self.assertEqual(self.prompt(), "xec zalfa !")
        self.hold(1)
        self.hold(1)
        self.assertNotIn("Ctrl", str(self.v.lines))
        # Direct PC Ctrl codes work without toggling sticky Ctrl.
        self.key(0x101, 0x11D, 0x10B)
        self.assertEqual(self.prompt(), "xec ")
        self.key(*"one two", 0x11C, 0x117)
        self.assertEqual(self.prompt(), "xec two")
        self.key(0x105, "3", 0x115)
        self.assertEqual(self.prompt(), "")
        self.key(*"hi", 13)
        self.assertIn("hi", [r[2] for r in self.v.lines])
        self.hold(1)
        self.key(8)
        self.assertNotIn("hi", [r[2] for r in self.v.lines])
        self.key(*"abc", 0x103)
        self.assertEqual(self.prompt(), "")

    def test_edit_rocker(self):
        self.key(*"echo ac")
        self.hold()
        self.assertIn("Edit   ^ left   v right", str(self.v.lines))
        self.assertEqual(self.prompt(), "echo ac")
        self.key(4, ord("2"), ord("2"))
        self.assertEqual(self.prompt(), "echo abc")
        self.assertEqual(self.v.cursor_x, 14 + 7 * 6)
        self.key(9, "x", 5, "!")
        self.assertEqual(self.prompt(), "echo axc!")
        self.hold()
        self.assertNotIn("Edit   ^ left   v right", str(self.v.lines))
        self.key(13)
        self.assertIn("axc!", [r[2] for r in self.v.lines])
        self.key(*"ab", 6, 4, 5, "x")
        self.assertEqual(self.prompt(), "axb")

    def test_edit_tab_and_pan(self):
        self.key(*"ec ok", 6, 6, 6, 1)
        self.assertEqual(self.prompt(), "echo ok")
        self.key(13, *("a" * 28), *([6] * 28), 6, 9, "b")
        self.assertEqual(self.prompt(), "b" + "a" * 23)
        self.assertEqual(self.v.cursor_x, 20)
        self.key(*([7] * 30), "c")
        self.assertEqual(self.prompt(), "a" * 23 + "c")
        self.assertEqual(self.v.cursor_x, 158)

    def test_hold_scroll(self):
        self.v.cpu.mem_write(
            self.v.buffer, "\n".join(f"row{i}" for i in range(25)).encode() + b"\0"
        )
        self.v.call("output", self.v.buffer)
        self.key("z", 8)
        self.v.events.append(4)
        self.step()
        self.assertIn("row16", [r[2] for r in self.v.lines])
        self.step(320)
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
        self.step(60)
        self.assertTrue(self.v.cpu.mem_read(pending, 1)[0])

    def test_scrollback(self):
        self.v.cpu.mem_write(
            self.v.buffer, "\n".join(f"row{i}" for i in range(80)).encode() + b"\0"
        )
        self.v.call("output", self.v.buffer)
        self.key("a", 8, 4)
        self.assertIn("row71", [r[2] for r in self.v.lines])
        self.key(5)
        self.assertIn("row79", [r[2] for r in self.v.lines])
        self.key(*([4] * 66))
        self.assertIn("row8", [r[2] for r in self.v.lines])
        self.key(13)
        self.assertEqual(self.prompt(), "a")
        self.key(9, *"clear", 13, 8, 4)
        self.assertNotIn("row", str(self.v.lines))
        self.key(13, 4)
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
        self.cmd("@data private")
        self.v.call("schedule", 120)
        self.cmd("get example")
        # Compare the same blink phase, 31 seconds after the last key.
        self.v.call("schedule", 31_080)
        self.assertEqual(self.v.frames, frames)
        self.assertEqual(self.v.pixels(), before)
        self.v.events.extend([256 + ord("y"), ord("#")])
        self.v.call("schedule", 31_120)
        self.v.call("schedule", 31_160)
        self.assertIn("tty1", [r[2] for r in self.v.lines])
        self.assertNotIn("private", str(self.v.lines))

    def test_local_network_reply(self):
        for i, ch in enumerate("get example", 1):
            self.v.events.append(256 + ord(ch))
            self.v.call("schedule", i * 10)
        self.v.events.append(ord("#"))
        self.v.call("schedule", 120)
        self.assertEqual(self.cmd("@poll"), "example")
        self.cmd("@data local-result")
        self.v.call("schedule", 200)
        self.assertIn("local-result", [r[2] for r in self.v.lines])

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
        self.v.events.append(ord("#"))
        self.v.call("schedule", 280)
        self.assertEqual(
            [line[2] for line in self.v.lines], ["PiOS   ARM emulated", "$"]
        )

    def test_ping(self):
        self.assertEqual(self.cmd("ping"), "queued: ping status")
        self.assertEqual(self.cmd("ping status"), "pending")
        self.v.call("schedule", 30)
        self.assertEqual(self.cmd("@data " + fetch(self.cmd("@poll"))), "OK")
        self.assertIn("pong 30 ms", self.cmd("ping status"))
        self.assertEqual(self.cmd("ping -f"), "EINVAL")
        self.assertEqual(self.cmd("ping 127.0.0.1"), "queued: ping status")
        with patch(
            "bridge.subprocess.run",
            return_value=SimpleNamespace(returncode=0, stdout="icmp_seq=1 time=1 ms"),
        ):
            self.cmd("@data " + fetch(self.cmd("@poll")))
        self.assertIn("Linux ICMP: OK", self.cmd("ping status"))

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
        self.cmd("get example")
        self.assertEqual(self.cmd("@poll"), "example")
        self.assertEqual(self.cmd("get ip"), "EBUSY")
        self.cmd("@data hello")
        self.assertEqual(self.cmd("cat /tmp/http"), "hello")
        self.assertEqual(fetch("file:///etc/passwd"), "EACCES")
        self.cmd("gsm example")
        self.assertEqual(self.cmd("@poll"), "gsm-example")
        with patch("bridge.gsm_device", return_value=None):
            self.assertEqual(fetch("gsm-example"), "GSM: ENETDOWN")
        self.v.call("schedule", 31000)
        self.assertEqual(self.cmd("@poll"), "")
        self.cmd("stop net")
        self.assertEqual(self.cmd("get example"), "ENETDOWN")

    def test_host(self):
        session = Session(os.urandom(32))
        cmds = ["echo parity", "write x hello", "cat x", "shutdown"]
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
