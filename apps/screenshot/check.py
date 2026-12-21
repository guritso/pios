"""ARM screenshot, real OpenSSH PTY export, and exact decoded pixel checks."""

import ctypes
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import logging
import os
from pathlib import Path
import subprocess
import struct
import tempfile
import threading
import time

from PIL import Image
from pyfatfs.PyFatFS import PyFatFS
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R1

from arm import Vita
from emulator_ssh import EmulatorSSH

ROOT = Path.cwd()
APP = ROOT / "build/screenshot.elf"
PNG_DIR = "/pictures/screenshot"


def card_image(path, game=False, seed=False):
    subprocess.run(["mkfs.fat", "-C", "-F", "16", path, "16384"],
                   check=True, capture_output=True)
    with PyFatFS(str(path)) as fs:
        fs.writebytes("shot.elf", APP.read_bytes())
        if game:
            fs.writebytes("game.elf", (ROOT / "build/breakout.elf").read_bytes())
            fs.writebytes("hud.elf", (ROOT / "build/hud.elf").read_bytes())
        if seed:
            fs.makedirs(PNG_DIR)
            fs.writebytes(PNG_DIR + "/shot-000001f4-000.png", b"cannot overwrite this")


def command(v, text):
    v.cpu.mem_write(v.buffer, text.encode() + b"\0")
    v.call("shell_service", 0, v.buffer, v.buffer + 256)
    return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0")[0].decode()


def read(v, sym):
    return int.from_bytes(v.cpu.mem_read(v.addr[sym], 4), "little")


def pixels_match(png, physical):
    image = Image.open(io.BytesIO(png))
    assert image.size == (160, 128) and image.mode == "RGB", (image.size, image.mode)
    actual = image.tobytes()
    expected = bytearray()
    for y in range(128):
        for x in range(160):
            i = 2 * (128 * x + 127 - y)
            rgb = physical[i] | physical[i + 1] << 8
            expected.extend(((rgb >> 11) * 255 // 31, ((rgb >> 5) & 63) * 255 // 63,
                             (rgb & 31) * 255 // 31))
    assert actual == expected, "decoded PNG differs from the submitted game frame"


def collision(folder, build):
    card = folder / "collision.img"
    card_image(card, seed=True)
    v = Vita(card, auto_tmp=True, build=build, block_clock=True)
    try:
        v.call("schedule", 500)
        command(v, "/sd/shot.elf")
        for _ in range(180):
            v.call("schedule", 500)
    finally:
        v.close()
    with PyFatFS(str(card)) as fs:
        assert fs.readbytes(PNG_DIR + "/shot-000001f4-000.png") == b"cannot overwrite this"
        fresh = fs.readbytes(PNG_DIR + "/shot-000001f4-001.png")
        assert Image.open(io.BytesIO(fresh)).size == (160, 128)
    print("ARM PNG, existing name preserved, suffix allocated", flush=True)


def older(folder, prior):
    card = folder / "legacy.img"
    card_image(card)
    v = Vita(card, auto_tmp=True, build=prior, block_clock=True)
    try:
        message = command(v, "/sd/shot.elf")
        for t in range(0, 1000, 20):
            v.call("schedule", t)
        emitted = " ".join([message] + [entry[2] for entry in v.lines] + [entry[2] for entry in v.pending_lines])
        assert "no display capture API" in emitted or "no display capture" in emitted, emitted
    finally:
        v.close()
    with PyFatFS(str(card)) as fs:
        assert not fs.exists(PNG_DIR)
    print("Prior production kernel: explicit compatibility message and no file", flush=True)


def unavailable(folder, build):
    card = folder / "unavailable.img"
    card_image(card)
    with PyFatFS(str(card)) as fs:
        fs.writebytes("pictures", b"cannot replace a file with a directory")
    v = Vita(card, auto_tmp=True, build=build, block_clock=True)
    try:
        message = command(v, "/sd/shot.elf")
        for t in range(0, 800, 20):
            v.call("schedule", t)
        emitted = " ".join([message] + [entry[2] for entry in v.lines] + [entry[2] for entry in v.pending_lines])
        assert any(e in emitted for e in ("ENOTDIR", "EEXIST", "ENOENT")), emitted
    finally:
        v.close()
    with PyFatFS(str(card)) as fs:
        assert fs.isfile("pictures")
        assert fs.readbytes("pictures") == b"cannot replace a file with a directory"
    print("Directory conflict reported; existing SD data untouched", flush=True)


def write_fault(folder, build):
    card = folder / "write-fault.img"
    card_image(card)
    with PyFatFS(str(card)) as fs:
        fs.makedirs(PNG_DIR)
    v = Vita(card, auto_tmp=True, build=build, block_clock=True)
    real_write = v.card.write
    writes = 0

    def fail_once(lba, payload):
        nonlocal writes
        writes += 1
        if writes == 7:
            raise OSError("test SD write failure")
        return real_write(lba, payload)

    exit_codes = []

    def exiting(cpu, pc, size, user):
        exit_codes.append(cpu.reg_read(UC_ARM_REG_R1))

    try:
        address = v.addr["proc_terminate"]
        v.cpu.hook_add(UC_HOOK_CODE, exiting, None, address, address)
        v.call("schedule", 500)
        v.card.write = fail_once
        command(v, "/sd/shot.elf")
        for _ in range(160):
            v.call("schedule", 500)
        assert writes >= 7 and 1 in exit_codes, (writes, exit_codes)
    finally:
        v.close()
    with PyFatFS(str(card)) as fs:
        remaining = fs.listdir(PNG_DIR)
        assert all(name.endswith(".part") for name in remaining), remaining
    print("Injected SD write fault refused success and did not publish an incomplete PNG", flush=True)


def install_package(folder, v, step):
    """Publish only inside the disposable fixture, using the normal signed index."""
    signer = folder / "fixture-sign.so"
    subprocess.run(["cc", "-shared", "-fPIC", "crypto/monocypher.c", "-o", signer], check=True)
    lib = ctypes.CDLL(str(signer))
    key, pub = ctypes.create_string_buffer(64), ctypes.create_string_buffer(32)
    lib.crypto_eddsa_key_pair(key, pub, ctypes.create_string_buffer(bytes(range(32))))
    elf = APP.read_bytes()
    digest = hashlib.blake2b(elf, digest_size=32).digest()
    manifest = struct.pack("<8sII13s10sxI32s4x", b"PIOSIDX1", 1, 1, b"screenshot", b"1.0.0", len(elf), digest)
    signature = ctypes.create_string_buffer(64)
    lib.crypto_eddsa_sign(signature, key, manifest, len(manifest))
    files = {"/index.bin": manifest + signature.raw, "/pool/" + digest.hex() + ".elf": elf}

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            body = files.get(self.path)
            if body is None:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            endpoint = f"http://10.0.2.2:{server.server_port}".encode()
            v.cpu.mem_write(v.addr["repo_source"], struct.pack("<81s32s3xI", endpoint, pub.raw, 1))

            def request(op, text=""):
                v.cpu.mem_write(v.buffer, text.encode() + b"\0")
                assert v.call("loop_package", op, v.buffer, v.buffer + 256) == 0
                return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0")[0].decode()

            for op, name, expected in ((12, "", "catalog synchronized"),
                                       (8, "screenshot", "installed /bin/screenshot")):
                initial = request(op, name)
                assert initial.startswith("queued "), initial
                ticket = initial.split()[1]
                for _ in range(10000):
                    step()
                    reply = request(5, ticket)
                    if reply != "pending":
                        assert reply == expected, reply
                        break
                else:
                    raise AssertionError("package request stalled")
        finally:
            server.shutdown()
            thread.join()


def over_ssh(folder, build):
    logging.basicConfig(level=logging.INFO)
    src = folder / "game.img"
    card_image(src, game=True)
    ssh = EmulatorSSH(port=0, state=folder / "ssh", build=build, card_image=src)
    v = ssh.boot()
    output = folder / "fetched.png"
    done = folder / "helper.log"
    proc = None
    captures = []
    t = 0

    def observed(cpu, pc, size, unused):
        captures.append((read(v, "fb_owner"), bytes(v.display_pixels()), v.overlay_plane is not None))

    def step(count=1):
        nonlocal t
        for _ in range(count):
            t += 15
            ssh.step(v, t)
            time.sleep(0.001)

    try:
        for _ in range(1300):
            if read(v, "online"): break
            step()
        assert read(v, "online"), "no DHCP lease"
        install_package(folder, v, step)
        command(v, "/sd/hud.elf on &")
        step(12)
        command(v, "DISPLAY=:0 /sd/game.elf --auto")
        # The package polls display metrics; wait for its actual layer.
        for _ in range(160):
            if read(v, "fb_owner") and v.overlay_plane is not None:
                break
            step()
        owner = read(v, "fb_owner")
        assert owner and v.overlay_plane is not None
        address = v.addr["display_capture"]
        v.cpu.hook_add(UC_HOOK_CODE, observed, None, address, address)
        env = dict(os.environ, SSH_ASKPASS=str(ssh.askpass), SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
        with done.open("wb") as log:
            proc = subprocess.Popen([os.sys.executable, str(ROOT / "tools/screenshot_fetch.py"),
                                     "-F", str(ssh.config), "pios-emulator", "-o", str(output)],
                                    stdout=log, stderr=log, env=env, start_new_session=True)
            deadline = time.monotonic() + 210
            while proc.poll() is None and time.monotonic() < deadline:
                step()
            assert proc.poll() == 0, done.read_text()
        assert read(v, "fb_owner") == owner
        assert len(captures) == 1 and captures[0][0] == owner and captures[0][2], captures
        pixels_match(output.read_bytes(), captures[0][1])
        v.close()
        with PyFatFS(str(ssh.card), read_only=True) as fs:
            # FAT compares names case-insensitively; PyFatFS may return the
            # 8.3 spelling for a directory created by the guest.
            actual = "/"
            for component in PNG_DIR.strip("/").split("/"):
                entries = fs.listdir(actual)
                match = next((name for name in entries if name.casefold() == component), None)
                assert match is not None, (actual, entries, done.read_text())
                actual = actual.rstrip("/") + "/" + match
            names = fs.listdir(actual)
            assert len(names) == 1
            assert fs.readbytes(actual + "/" + names[0]) == output.read_bytes()
        print("Real OpenSSH shell export, checksum, exact game + HUD pixels, ownership retained", flush=True)
    finally:
        if proc and proc.poll() is None:
            proc.kill()
            proc.wait()
        v.close()
        ssh.close()


with tempfile.TemporaryDirectory(prefix="pios-shot-test-") as tmp:
    root = Path(tmp)
    build = os.getenv("PIOS_SCREENSHOT_KERNEL", "build-pan-test")
    collision(root, build)
    unavailable(root, build)
    write_fault(root, build)
    prior = Path(os.getenv("PIOS_PREVIOUS_KERNEL", "build/breakout-16-production"))
    old = root / "prior"
    (old / "arm").mkdir(parents=True)
    (old / "arm/pios.elf").symlink_to((prior / "pios.elf").resolve())
    (old / "pios.bin").symlink_to((prior / "pios.bin").resolve())
    older(root, old)
    over_ssh(root, build)
