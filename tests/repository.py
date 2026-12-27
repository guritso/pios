"""Signed HTTP repository through the ARM kernel and real bridge transport."""
import ctypes
import os
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from packages import BinaryPump, PackagePump, digest, packet_stream, peer_limit
from http_bytes import fetch_bytes
from tty_wire import foreground_id


class Repository(unittest.TestCase):
    def test_signed(self):
        with tempfile.TemporaryDirectory() as folder, ThreadPoolExecutor(1) as pool:
            root = Path(folder)
            lib = root / "sign.so"
            subprocess.run(["cc", "-shared", "-fPIC", "crypto/monocypher.c", "-o", lib], check=True)
            c = ctypes.CDLL(str(lib))
            key, pub = ctypes.create_string_buffer(64), ctypes.create_string_buffer(32)
            c.crypto_eddsa_key_pair(key, pub, ctypes.create_string_buffer(bytes(range(32))))
            data = Path("build/hello.elf").read_bytes()
            h = digest(data)
            (root / "pool").mkdir()
            (root / "pool" / (h + ".elf")).write_bytes(data)
            def signed(serial):
                raw = struct.pack("<8sII", b"PIOSIDX1", serial, 4)
                for name in (b"alpha", b"beta", b"gamma", b"hello"):
                    raw += struct.pack("<13s10sxI32s4x", name, b"1.0.0", len(data), bytes.fromhex(h))
                sig = ctypes.create_string_buffer(64)
                c.crypto_eddsa_sign(sig, key, raw, len(raw))
                return raw + sig.raw

            http = ThreadingHTTPServer(("127.0.0.1", 0), partial(SimpleHTTPRequestHandler, directory=folder))
            self.addCleanup(http.server_close)
            threading.Thread(target=http.serve_forever, daemon=True).start()
            self.addCleanup(http.shutdown)
            url = f"http://127.0.0.1:{http.server_port}"
            card = root / "card.img"
            subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
            v = None
            cmd = None
            def boot():
                nonlocal v, cmd
                if v:
                    v.close()
                    subprocess.run(["fsck.fat", "-n", card], check=True)
                v = Vita(card)
                v.cpu.mem_write(v.addr["repo_source"], struct.pack("<81s32s3xI", url.encode(), pub.raw, 1))
                v.call("fstab_boot")
                cmd = v.command
                self.assertIn("/sd/PIOS-TMP/", cmd("mount"))
            boot()
            self.addCleanup(lambda: v.close())
            def transfer(op, path):
                ticket = foreground_id(cmd(op))
                poll = cmd("@pkgpoll")
                self.assertEqual(poll, f"{ticket} GET {url}/{path}")
                pump = BinaryPump(pool)
                pump.limit = peer_limit(cmd("@pkgmax"))
                pump.chunk = 448
                with patch.dict(os.environ, PIOS_HTTP_ORIGINS=url):
                    pump._polled(poll)
                    pump.job.result(timeout=5)
                    for _ in range(1000):
                        for frame, callback in pump.plan(time.monotonic(), 1):
                            result = cmd(frame)
                            if callback:
                                callback(result)
                        if pump.ticket is None:
                            return cmd("@wait " + ticket)
                self.fail("transfer stalled")

            for line in ("pkg -Sl", "pkg -S hello"):
                self.assertEqual(cmd(line), "No index. Run pkg -Sy")
            # PTY exercise: one signed refresh and one install under the
            # same foreground command, including a refused invalid refresh.
            sid = cmd("@open").split()[1]
            prefix = "@s" + sid + ":"
            self.assertEqual(cmd(prefix + "@pty 00180050"), "OK")
            def terminal(keys=b""):
                result = bytearray()
                for _ in range(120):
                    reply = cmd(prefix + "@io" + keys[:54].hex())
                    self.assertEqual(reply[0], "+", reply)
                    keys = keys[int(reply[1:3], 16):]
                    result.extend(bytes.fromhex(reply[3:]))
                    if not keys and len(reply) == 3:
                        break
                return bytes(result)

            def deliver(blob, suffix):
                poll = cmd("@pkgpoll")
                self.assertEqual(poll[9:], "GET " + url + "/" + suffix)
                log = terminal()
                for frame in packet_stream(poll[:8], blob):
                    answer = cmd(frame)
                    if answer != "OK":
                        self.assertEqual(answer, "EACCES")
                        break
                return log + terminal()

            terminal()
            log = terminal(b"pkg -Sy hello\r")
            invalid = signed(1)
            log += deliver(invalid[:-1] + bytes([invalid[-1] ^ 1]), "index.bin")
            self.assertIn(b"EACCES", log)
            self.assertEqual(cmd("@pkgpoll"), "")
            log = terminal(b"pkg -Sy hello\r")
            log += deliver(signed(1), "index.bin")
            log += deliver(data, "pool/" + h + ".elf")
            for needle in ("GET " + url + "/index.bin", "Installing hello",
                           "GET " + url + "/pool/" + h + ".elf", "[##########] 100%",
                           "installed /bin/hello 1.0.0"):
                self.assertIn(needle.encode(), log)
            log = terminal(b"pkg -R hello\r")
            self.assertIn(b"Removing /bin/hello", log)
            self.assertIn(b"removed hello", log)
            self.assertTrue(cmd(prefix + "@io" + b"exit\r".hex()).startswith("-"))
            boot()

            index = root / "index.bin"
            index.write_bytes(signed(2))
            self.assertEqual(transfer("pkg -Sy", "index.bin"), "done\ncatalog synchronized")
            self.assertEqual(cmd("pkg -Sl 2"), "hello@1.0.0")
            for invalid in (signed(1), signed(3)[:-1] + bytes([signed(3)[-1] ^ 1])):
                index.write_bytes(invalid)
                self.assertIn("EACCES", transfer("pkg -Sy", "index.bin"))
            self.assertEqual(transfer("pkg -S hello", f"pool/{h}.elf"), "done\ninstalled /bin/hello 1.0.0")
            self.assertEqual(cmd("pkg -Q hello"), "hello 1.0.0")
            ticket = foreground_id(cmd("pkg -S hello"))
            cmd("@pkgpoll")
            self.assertEqual(cmd(next(packet_stream(ticket, data + b"!"))), "EACCES")
            self.assertEqual(cmd("pkg -Q hello"), "hello 1.0.0")
            # A gateway may claim the correct digest and still send bad bytes.
            ticket = foreground_id(cmd("pkg -S hello"))
            cmd("@pkgpoll")
            frames = packet_stream(ticket, data)
            self.assertEqual(cmd(next(frames)), "OK")
            for frame in frames:
                if " part 0 " in frame:
                    frame = frame.replace(" part 0 7f", " part 0 00")
                result = cmd(frame)
            self.assertNotEqual(result, "OK")
            self.assertEqual(cmd("pkg -Q hello"), "hello 1.0.0")
            with patch.dict(os.environ, PIOS_HTTP_ORIGINS=""):
                with self.assertRaises(PermissionError):
                    fetch_bytes(url + "/index.bin", 8192)
            # Exercise the sequential transport used by the emulator.
            index.write_bytes(signed(3))
            slow = PackagePump(pool)
            ticket = foreground_id(cmd("pkg -Sy"))
            with patch.dict(os.environ, PIOS_HTTP_ORIGINS=url):
                slow.tick(cmd)
                slow.pending[1].result(timeout=5)
                for _ in range(30):
                    slow.tick(cmd)
                    if slow.stream is None:
                        break
            self.assertEqual(cmd("@wait " + ticket), "done\ncatalog synchronized")

            boot()
            self.assertEqual(cmd("pkg -Sl 2"), "hello@1.0.0")
            self.assertEqual(cmd("pkg -Q hello"), "hello 1.0.0")
            self.assertIn("Hello from", cmd("hello"))
            self.assertIn("Hello from", cmd("/usr/bin/hello"))
            self.assertEqual(transfer("pkg -S hello", f"pool/{h}.elf"), "done\nupdated /bin/hello 1.0.0 -> 1.0.0")
            boot()
            self.assertIn("Hello from", cmd("hello"))
            self.assertEqual(cmd("pkg -R hello"), "removed hello")
            boot()
            self.assertEqual(cmd("pkg -Q hello"), "ENOENT")
            self.assertIn("hello@", cmd("pkg -Sl 2"))

            # A signed v2 catalog can span more than 128 entries. The final
            # ELF has a large non-loaded trailer, like a game with assets.
            large = data.ljust(150000, b"X")
            large_hash = digest(large)
            (root / "pool" / (large_hash + ".elf")).write_bytes(large)
            names = [f"app{i:03d}" for i in range(129)] + ["z" * 60]
            raw = struct.pack("<8sII", b"PIOSIDX2", 4, len(names))
            for name in names:
                payload = large if name == names[-1] else data
                raw += struct.pack("<61s10sxI32s4x", name.encode(), b"1.0.0",
                                   len(payload), bytes.fromhex(digest(payload)))
            sig = ctypes.create_string_buffer(64)
            c.crypto_eddsa_sign(sig, key, raw, len(raw))
            index.write_bytes(raw + sig.raw)
            self.assertIn("synchronized", transfer("pkg -Sy", "index.bin"))
            self.assertIn(names[-1], cmd("pkg -Sl 65"))
            for name in names[:6] + names[-1:]:
                obj = large_hash if name == names[-1] else h
                self.assertIn("installed", transfer("pkg -S " + name, f"pool/{obj}.elf"))
            self.assertIn("Hello from", cmd(names[-1]))
            boot()
            for name in names[:6] + names[-1:]:
                self.assertEqual(cmd("pkg -Q " + name), name + " 1.0.0")
            # Optional signed multicall package from the sibling publisher.
            if os.environ.get("PIOS_COREUTILS_ELF"):
                utility = Path(os.environ["PIOS_COREUTILS_ELF"]).read_bytes()
                obj = digest(utility)
                (root / "pool" / (obj + ".elf")).write_bytes(utility)
                raw = struct.pack("<8sII61s10sxI32s4x", b"PIOSIDX2", 5, 1,
                                  b"coreutils", b"1.0.0", len(utility), bytes.fromhex(obj))
                c.crypto_eddsa_sign(sig, key, raw, len(raw))
                index.write_bytes(raw + sig.raw)
                self.assertIn("synchronized", transfer("pkg -Sy", "index.bin"))
                self.assertIn("installed", transfer("pkg -S coreutils", f"pool/{obj}.elf"))
                self.assertIn("hello", cmd("coreutils echo hello"))
                boot()
                self.assertIn("hello", cmd("/usr/bin/echo hello"))
                self.assertIn("removed", cmd("pkg -R coreutils"))
                self.assertIn("hello", cmd("echo hello"))
            self.assertIn("Hello from", cmd(names[-1]))
            # Corruption must never be accepted as an executable on reboot.
            v.close()
            image = card.read_bytes()
            pos = image.find(large)
            self.assertGreater(pos, 0)
            with card.open("r+b") as f:
                f.seek(pos + 100)
                f.write(bytes([large[100] ^ 1]))
            v = None
            boot()
            self.assertIn("EIO", cmd("run /bin/" + names[-1]))
            self.assertIn("Hello from", cmd(names[0]))



if __name__ == "__main__":
    unittest.main()
