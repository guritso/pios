"""Download a signed package larger than the ARM heap through emulated PAN."""
import ctypes
import hashlib
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from pan_card import setup_record

NET_RESULT, NET_CANCEL, NET_WATCH = 5, 6, 15
NET_INSTALL, NET_UPDATE, NET_SYNC = 8, 9, 12


def digest(data):
    return hashlib.blake2b(data, digest_size=32).digest()


def run(folder, *, ram_only=False):
    signer = folder / "sign.so"
    subprocess.run(["cc", "-shared", "-fPIC", "crypto/monocypher.c", "-o", signer], check=True)
    c = ctypes.CDLL(str(signer))
    key, pub = ctypes.create_string_buffer(64), ctypes.create_string_buffer(32)
    c.crypto_eddsa_key_pair(key, pub, ctypes.create_string_buffer(bytes(range(32))))

    hello = Path("build/hello.elf").read_bytes()
    large = hello.ljust(640 * 1024, b"\x00")
    update = hello + b"update fixture"
    bodies = {}
    index = b""
    suspended = threading.Event()
    release = threading.Event()
    mode = "fixed"

    def select(serial, elf):
        nonlocal index
        h = digest(elf)
        bodies["/pool/" + h.hex() + ".elf"] = elf
        raw = struct.pack("<8sII13s10sxI32s4x", b"PIOSIDX1", serial, 1, b"hello", b"1.0.0", len(elf), h)
        sig = ctypes.create_string_buffer(64)
        c.crypto_eddsa_sign(sig, key, raw, len(raw))
        index = raw + sig.raw

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            if self.path == "/index.bin":
                data = index
                shape = "fixed"
            else:
                data = bodies.get(self.path)
                shape = mode
            if data is None:
                self.send_error(404)
                return
            self.send_response(200)
            chunked = shape.startswith("chunk") or shape == "digest"
            self.send_header("Transfer-Encoding" if chunked else "Content-Length", "chunked" if chunked else str(len(data)))
            self.end_headers()

            def send(data):
                if chunked:
                    self.wfile.write(f"{len(data):x}\r\n".encode() + data + b"\r\n")
                else:
                    self.wfile.write(data)

            try:
                if shape == "truncated":
                    send(data[:1000])
                    return
                if shape == "digest":
                    data = data[:-1] + bytes([data[-1] ^ 1])
                if shape == "hold":
                    send(data[:4096])
                    suspended.set()
                    if not release.wait(45):
                        return
                    send(data[4096:])
                elif chunked:
                    for i in range(0, len(data), 151):
                        send(data[i:i+151])
                else:
                    send(data)
                if chunked:
                    self.wfile.write(b"0\r\n" if shape == "chunk-bad-end" else b"0\r\nX-PiOS: test\r\n\r\n")
            except (BrokenPipeError, ConnectionResetError):
                pass

    select(1, hello if ram_only else large)
    card = folder / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as http:
        threading.Thread(target=http.serve_forever, daemon=True).start()
        peer, gateway = socket.socketpair(type=socket.SOCK_SEQPACKET)
        with peer, gateway, subprocess.Popen(["build-pan-test/gateway", "0"], stdin=gateway) as gw:
            gateway.close()
            peer.settimeout(.001)
            v = Vita(card, build="build-pan-test")
            base = f"http://10.0.2.2:{http.server_port}".encode()
            v.cpu.mem_write(v.addr["repo_source"], struct.pack("<81s32s3xI", base, pub.raw, 1))
            if not ram_only:
                v.call("fstab_boot")
            seed = os.urandom(32) + setup_record(bytes(range(6)), "testpass")
            v.cpu.mem_write(v.buffer, seed)
            assert v.call("loop_start", v.buffer) == 0
            heap = int.from_bytes(v.cpu.mem_read(v.addr["heap_bytes"], 4), "little")
            assert 0 < heap < len(large), (heap, len(large))
            tick = writes = 0
            write = v.card.write

            def record_write(lba, data):
                nonlocal writes
                write(lba, data)
                writes += 1

            v.card.write = record_write
            a, out = v.buffer, v.buffer + 256

            def step():
                nonlocal tick
                tick += 1
                try:
                    data = peer.recv(1600)
                except TimeoutError:
                    data = b""
                if data:
                    v.cpu.mem_write(a, data)
                v.call("schedule", tick * 10)
                n = v.call("loop_io", a, len(data), instruction_limit=120_000_000)
                assert n <= 1600 and gw.poll() is None, (n, gw.returncode)
                if n:
                    peer.sendall(v.cpu.mem_read(a, n))

            def await_condition(fn, limit=12000):
                for _ in range(limit):
                    step()
                    value = fn()
                    if value:
                        return value
                raise AssertionError("PAN test stalled")

            def network(op, arg=""):
                v.cpu.mem_write(a, arg.encode() + b"\x00")
                rc = v.call("loop_package", op, a, out)
                assert rc == 0, (op, rc)
                return bytes(v.cpu.mem_read(out, 208)).split(b"\0", 1)[0].decode()

            def submit(op, name=""):
                text = network(op, name)
                assert text.startswith("queued "), text
                return text.split()[1]

            def finish(ticket):
                def state():
                    r = network(NET_RESULT, ticket)
                    return r if r != "pending" else None
                return await_condition(state)

            def image():
                return v.call("loop_package_lookup")

            try:
                await_condition(lambda: v.cpu.mem_read(v.addr["online"], 1)[0], 1800)
                assert finish(submit(NET_SYNC)) == "catalog synchronized"
                if ram_only:
                    before = writes
                    result = finish(submit(NET_INSTALL, "hello"))
                    assert result == "installed /bin/hello" and image(), result
                    assert writes == before, "RAM-only package performed SD writes"
                    print("PAN preserved RAM-only package installation without staging writes to SD.", flush=True)
                    return
                mode = "hold"
                before = writes
                first = submit(NET_INSTALL, "hello")
                await_condition(lambda: suspended.is_set() and writes > before)
                assert network(NET_RESULT, first) == "pending"
                assert not image(), "incomplete package became visible"
                assert network(NET_WATCH, first) == base.decode() + "/pool/" + digest(large).hex() + ".elf"
                partial = network(NET_WATCH, first)
                assert partial.startswith("[") and f"/{len(large)} B" in partial, partial
                print("Staged bytes on SD before EOF while /bin stayed unchanged", flush=True)
                release.set()
                result = finish(first)
                assert result == "installed /bin/hello", result
                final = network(NET_WATCH, first)
                assert final == f"[##########] 100%\n{len(large)}/{len(large)} B", final
                assert network(NET_WATCH, first) == ""
                old = image()
                assert old

                select(2, update)
                assert finish(submit(NET_SYNC)) == "catalog synchronized"
                for mode in ("truncated", "chunk-bad-end", "digest"):
                    text = finish(submit(NET_UPDATE, "hello"))
                    assert text in ("EIO", "EINVAL"), (mode, text)
                    assert image() == old, mode

                mode = "hold"
                release.clear()
                suspended.clear()
                before = writes
                cancelled = submit(NET_UPDATE, "hello")
                await_condition(lambda: suspended.is_set() and writes > before)
                assert network(NET_CANCEL, cancelled) == "OK"
                assert finish(cancelled) == "ECANCELED"
                release.set()
                assert image() == old

                mode = "chunk-good"
                text = finish(submit(NET_UPDATE, "hello"))
                assert text == "updated /bin/hello", text
                assert image() != old
                print("PAN streamed a >heap signed ELF to SD before EOF; incomplete, invalid, and cancelled updates preserved the old image; chunked retry installed.", flush=True)
            finally:
                release.set()
                peer.shutdown(socket.SHUT_WR)
                gw.wait(timeout=5)
                v.close()
                http.shutdown()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as path:
        run(Path(path))
    with tempfile.TemporaryDirectory() as path:
        run(Path(path), ram_only=True)
