"""Regression coverage for persistent USB attachment handling and retry policy."""
import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import boot
from usb_image import provision, SOURCE
from usb_watch import Gate


class WatchTests(unittest.TestCase):
    def test_usb_repository_provisioning(self):
        config = dict(url="http://127.0.0.1:8080", public_key="ab" * 32, min_serial=3)
        image = Path("build/pios.bin").read_bytes()
        elf = Path("build/arm/pios.elf")
        settings = SOURCE.pack(config["url"].encode(), bytes.fromhex(config["public_key"]), 3)
        result = provision(image, config, elf)
        self.assertEqual(result.count(settings), 1)
        self.assertEqual(len(result), len(image))
        self.assertEqual(Path("build/pios.bin").read_bytes(), image)
        for invalid in (dict(public_key="00" * 32), dict(min_serial=0), dict(url="file:///tmp")):
            with self.assertRaises(ValueError):
                provision(image, {**config, **invalid}, elf)
        with self.assertRaises(ValueError):
            provision(image[1:], config, elf)

    def test_wait_for_replug_and_retry_three_times(self):
        g = Gate()
        self.assertIsNone(g.observe(("old",), 0))
        self.assertIsNone(g.observe((), 1))
        self.assertIsNone(g.observe((), 2))
        self.assertEqual(g.observe(("new",), 2.1), "new")
        g.notify(75, 3)
        self.assertIsNone(g.observe(("new",), 3.9))
        self.assertEqual(g.observe(("new",), 4), "new")
        g.notify(75, 5)
        self.assertEqual(g.observe(("new",), 7), "new")
        g.notify(75, 8)
        self.assertIsNone(g.observe(("new",), 90))
        g.observe((), 91)
        g.observe((), 92)
        self.assertEqual(g.observe(("other",), 93), "other")

    def test_no_retry_after_partial_boot_or_for_ambiguous_device(self):
        g = Gate()
        g.observe((), 0)
        g.observe((), 1)
        self.assertIsNone(g.observe(("a", "b"), 2))
        self.assertEqual(g.observe(("a",), 3), "a")
        g.notify(1, 4)
        self.assertIsNone(g.observe(("a",), 6))
        self.assertIsNone(g.observe(("b",), 7))
        g.observe((), 8)
        self.assertIsNone(g.observe(("b",), 8.2))  # transient re-enumeration
        g.observe((), 9)
        g.observe((), 10)
        self.assertEqual(g.observe(("b",), 11), "b")

    def test_loader_marks_only_initial_handshake_as_retryable(self):
        with tempfile.TemporaryDirectory() as root:
            port = Path(root) / "3-1"
            port.mkdir()
            (port / "busnum").write_text("3")
            (port / "devnum").write_text("9")
            for data, status in ((b"initial response code ffffffff", 75),
                                 (b"BSL_REP_VER: SPRD3", 1)):
                with (self.subTest(data=data), patch.object(boot, "devices", return_value=[port]),
                      patch.object(boot.os, "access", return_value=True),
                      patch.object(boot.subprocess, "run", return_value=SimpleNamespace(
                          returncode=1, stdout=data)) as run, contextlib.redirect_stdout(io.StringIO())):
                    with self.assertRaises(SystemExit) as error:
                        boot.load(Path(root), root, port / "queued.bin", "3-1:3:9")
                    self.assertEqual(error.exception.code == 75, status == 75)
                    self.assertEqual(run.call_args.args[0][-1], "ram")


if __name__ == "__main__":
    unittest.main()
