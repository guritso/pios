"""Exercise the Pygame preview's real ARM terminals with a dummy display."""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

os.environ["SDL_VIDEODRIVER"] = "dummy"
os.environ["PIOS_PREVIEW"] = "1"
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

import emulator as emu
from packages import publish


class EmulatorTabs(unittest.TestCase):
    def setUp(self):
        catalog = self.enterContext(tempfile.TemporaryDirectory())
        self.enterContext(patch.dict(os.environ, {"PIOS_APP_CATALOG": catalog}))
        publish(Path(catalog), ["bench=build/bench.elf"])
        emu.reset()

    def test_preview_tabs_use_distinct_arm_shells_and_close(self):
        a, b = emu.tabs
        self.assertNotEqual(a.sid, b.sid)
        self.assertEqual((a.label, b.label), ("pts1", "pts2"))
        self.assertEqual(emu.rpc(a, "cd /"), "OK")
        self.assertNotEqual(emu.rpc(a, "pwd"), emu.rpc(b, "pwd"))
        emu.send("top", tab=a)
        self.assertEqual(a.live, "top")
        emu.send("pkg list", tab=b)
        self.assertIsNotNone(b.foreground)
        original = list(a.log)
        for _ in range(20):
            a.due = b.due = 0
            emu.tick()
            if b.foreground is None:
                break
        self.assertNotEqual(a.log, original)
        self.assertIsNone(b.foreground)
        self.assertTrue(any("bench@" in row for row, _ in b.log), b.log)
        buttons = emu.display()
        self.assertIn(("add", 0), [action for _, action in buttons])
        self.assertIn(("tab", 1), [action for _, action in buttons])
        emu.open_tab()
        c = emu.active_tab()
        self.assertEqual(c.label, "pts3")
        emu.send("exit")
        self.assertEqual(emu.rpc(c, "pwd"), "ENOTCONN: terminal closed")
        emu.close_tab(0)
        self.assertEqual(emu.rpc(a, "pwd"), "ENOTCONN: terminal closed")
        self.assertEqual(emu.rpc(b, "tty"), "pts2")

    def test_tab_strip_pages_and_defers_capacity_to_guest(self):
        # Exercise the desktop UI independently from the installed ARM image's RAM.
        count = 2
        closed = []

        def guest(command):
            nonlocal count
            if command == "@open":
                count += 1
                return f"tty {count:08x}" if count <= 15 else "ENOMEM"
            sid, operation = command[2:].split(":", 1)
            if operation == "tty":
                return f"pts{int(sid, 16)}"
            self.assertEqual(operation, "@close")
            closed.append(sid)
            return "OK"

        def actions():
            return [action for _, action in emu.display() if isinstance(action, tuple)]

        with patch.object(emu.vita, "command", side_effect=guest):
            for _ in range(13):
                emu.open_tab()
            self.assertEqual(emu.active_tab().label, "pts15")
            last = actions()
            self.assertEqual([i for name, i in last if name == "tab"], [12, 13, 14])
            self.assertIn(("page", 9), last)
            self.assertNotIn(("page", 15), last)
            self.assertIn(("add", 0), last)
            emu.open_tab()
            self.assertEqual(len(emu.tabs), 15)
            self.assertIn("ENOMEM", emu.tab_notice)

            emu.selected = 0
            self.assertIn(("page", 3), actions())
            self.assertNotIn(("close", 14), actions())
            emu.close_tab(14)
            self.assertEqual(closed, ["0000000f"])
            self.assertEqual(emu.active_tab().label, "pts1")

    def test_live_view_scrolls_actual_rows_and_keeps_each_tabs_position(self):
        emu.open_tab()
        a, b, _ = emu.tabs
        emu.selected = 0
        emu.send("top", tab=a)
        self.assertGreater(len(a.log), emu.PANE_ROWS)

        def displayed():
            # Capture only the rows actually passed to the display's text renderer.
            with patch.object(emu, "label") as draw:
                emu.display()
            return [args[2] for args, _ in draw.call_args_list
                    if args[0] == 438 and 177 <= args[1] < 177 + 20 * emu.PANE_ROWS]

        first = displayed()
        self.assertEqual(first[0], "$ top")
        self.assertTrue(emu.scroll_live(a, 1))
        self.assertEqual(displayed()[0], first[1])
        self.assertTrue(emu.scroll_live(a, 100))
        self.assertEqual(displayed(), [row for row, _ in a.log[-emu.PANE_ROWS:]])
        self.assertTrue(any("copy" in row for row in displayed()))
        anchor = emu.view_start(a)
        emu.send("top", repeat=True, tab=a)
        self.assertEqual(emu.view_start(a), anchor)
        self.assertEqual(displayed()[0], a.log[anchor][0])

        self.assertFalse(emu.scroll_live(b, -1))  # Prompt arrows remain history.
        emu.selected = 1
        emu.send("top", tab=b)
        self.assertEqual(emu.view_start(b), 0)
        self.assertEqual(displayed()[0], "$ top")
        emu.selected = 0
        self.assertEqual(emu.view_start(a), anchor)
        self.assertTrue(emu.scroll_live(a, -100))
        self.assertEqual(displayed()[0], "$ top")


if __name__ == "__main__":
    unittest.main(verbosity=2)
