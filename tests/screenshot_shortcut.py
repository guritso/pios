"""Offline ARM test: physical SOS+0 runs the installed ELF on a disposable FAT16 card."""
import ctypes
import hashlib
import io
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from unittest.mock import patch

from PIL import Image
from pyfatfs.PyFatFS import PyFatFS
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from keypad_matrix import setup as matrix_setup, sample as matrix_sample


def make_card(root):
    """Build the same signed receipt/index and immutable ELF store restored at boot."""
    card = root / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                   check=True, capture_output=True)
    elf = Path("build/screenshot.elf").read_bytes()
    digest = hashlib.blake2b(elf, digest_size=32).digest()
    manifest = struct.pack("<8sII13s10sxI32s4x", b"PIOSIDX1", 1, 1,
                           b"screenshot", b"1.1.0", len(elf), digest)
    so = root / "fixture-sign.so"
    subprocess.run(["cc", "-shared", "-fPIC", "crypto/monocypher.c", "-o", so], check=True)
    signer = ctypes.CDLL(str(so))
    key, pub, sig = (ctypes.create_string_buffer(n) for n in (64, 32, 64))
    signer.crypto_eddsa_key_pair(key, pub, ctypes.create_string_buffer(bytes(range(32))))
    signer.crypto_eddsa_sign(sig, key, manifest, len(manifest))
    registry = struct.pack("<IIIII61s3x", 0x31474b50, 1, 1, 1, 1, b"screenshot")
    with PyFatFS(str(card)) as fs:
        fs.makedirs("/PIOS-TMP/PKG")
        fs.writebytes("/PIOS-TMP/OWNER.PIO", b"PiOS temporary volume v1\r\n")
        fs.writebytes("/PIOS-TMP/PKG/00000001.IDX", manifest + sig.raw)
        fs.writebytes("/PIOS-TMP/PKG/00000001.ELF", elf)
        fs.writebytes("/PIOS-TMP/PKG/STATE1.DB",
                      registry + hashlib.blake2b(registry, digest_size=32).digest())
        fs.writebytes("/game.elf", Path("build/breakout.elf").read_bytes())
        fs.writebytes("/wmprobe.elf", Path("build/wmprobe.elf").read_bytes())
        fs.writebytes("/keytap.elf", Path("build/keytap.elf").read_bytes())
    return card, pub.raw


def test(card, pub):
    v = Vita(card, build=os.getenv("PIOS_ARM_BUILD", "build"), block_clock=True)
    frames, delivered, lights = [], [], []
    now = 0

    def u32(sym):
        return int.from_bytes(v.cpu.mem_read(v.addr[sym], 4), "little")

    def step(event=None):
        nonlocal now
        if event is not None:
            v.events.append(event)
        old_light = v.light
        now += 19
        v.call("schedule", now)
        if v.light != old_light:
            lights.append(v.light)

    def type_text(s):
        for c in s:
            step(256 + ord(c))

    def wait(predicate):
        for _ in range(500):
            if predicate():
                return
            step()
        raise AssertionError((len(frames), u32("proc_count"), u32("fb_owner"), v.lines))

    def hook(name, fn):
        pc = v.addr[name]
        v.cpu.hook_add(UC_HOOK_CODE, fn, None, pc, pc)

    def capture(physical=False):
        nonlocal now
        count = len(frames)
        procs = u32("proc_count")
        normal = u32("light")
        start = len(lights)
        assert normal > 0
        if physical:
            # Actual board matrix coordinates: column 2/row 3 is 0,
            # column 4/row 4 is SOS. Both arrive in one hardware sample.
            matrix_setup(v, {26: ord("0"), 36: 0x2b})
            now += 19
            v.put(v.addr["platform"], 0)
            matrix_sample(v, [26, 36], now, 3)
            v.put(v.addr["platform"], 1)
        else:
            step(0x2b)
            step(ord("0"))
        wait(lambda: len(frames) > count and u32("proc_count") == procs)
        # Bounce and autorepeat after the child has already been reaped.
        if physical:
            for positions in ([26,36], [36], []):
                now += 19
                v.put(v.addr["platform"], 0)
                matrix_sample(v, positions, now, 0)
                v.put(v.addr["platform"], 1)
                step()
        else:
            for _ in range(3):
                step(ord("0"))
            step(-ord("0"))
            step(-0x2b)
        wait(lambda: len(lights) >= start + 2 and lights[-1] == normal)
        assert lights[start:] == [(normal * 25 + 50) // 100, normal], lights[start:]
        assert u32("light") == normal
        assert len(frames) == count + 1 and u32("console_head") == 0

    try:
        # Use a fixture trust root, not a forged in-memory package or a network server.
        v.cpu.mem_write(v.addr["repo_source"], struct.pack("<81s32s3xI", b"http://offline.invalid", pub, 1))
        v.call("fstab_boot")
        wait(lambda: u32("proc_count") == 1 and any(t == "~ $ " for _, _, t, _ in v.lines))
        assert u32("online") == 0
        hook("display_capture", lambda *args: frames.append((u32("fb_owner"), bytes(v.display_pixels()))))
        hook("input_key", lambda cpu, *args: delivered.append(cpu.reg_read(UC_ARM_REG_R0)))
        type_text("echo draft")
        capture()
        assert frames[0][0] == 0 and u32("input_owner") == 0
        step(13); step(-13)
        wait(lambda: any(t == "draft" for _, _, t, _ in v.lines))
        type_text("/sd/game.elf --auto")
        step(13); step(-13)
        wait(lambda: u32("fb_owner") != 0 and u32("input_owner") == u32("fb_owner"))
        owner = u32("fb_owner")
        for _ in range(12):
            step()
        before = v.frames
        capture()
        assert frames[1][0] == owner == u32("fb_owner") == u32("input_owner")
        assert ord("0") not in delivered, delivered
        wait(lambda: v.frames > before)
        assert u32("online") == 0 and frames[0][1] != frames[1][1]
        step(0x103); step(-0x103)
        wait(lambda: not u32("fb_owner"))
        type_text("/sd/wmprobe.elf seat"); step(13); step(-13)
        wait(lambda: u32("wm_owner") and u32("focused") and v.frames>before)
        for _ in range(12): step()
        server, client=u32("wm_owner"),u32("focused")
        assert server!=client and server==u32("fb_owner")==u32("input_owner")
        capture(physical=True)
        assert frames[2][0]==server and u32("focused")==client
        # A genuine authenticated remote keytap command queues Fn+0; the
        # outer seat loop runs the same installed screenshot ELF.
        v.cpu.mem_write(v.buffer,b"/sd/keytap.elf fn+0\0")
        assert 0<v.call("tty_session_exec",v.buffer,0)<2**31
        wait(lambda:len(frames)==4 and v.call("tty_session_result",2)==0)
        v.call("tty_session_close",2)
        wait(lambda:len(lights)>=8 and v.light==u32("light"))
        assert frames[3][0]==server and u32("focused")==client
        # SOS+OK recovers the actual physical console, not a virtual input.
        step(0x2b); step(13); step(-13); step(-0x2b)
        for _ in range(12): step()
        type_text("echo recovered-seat"); step(13); step(-13)
        wait(lambda: any(t=="recovered-seat" for _,_,t,_ in v.lines))
    finally:
        v.close()

    with PyFatFS(str(card), read_only=True) as fs:
        folder = "/"
        for part in ("pictures", "screenshot"):
            folder = folder.rstrip("/") + "/" + next(n for n in fs.listdir(folder) if n.casefold() == part)
        names = sorted(fs.listdir(folder))
        assert len(names) == 4 and all(n.lower().endswith(".png") for n in names), names
        for name, (_, physical) in zip(names, frames):
            data = fs.readbytes(folder + "/" + name)
            image = Image.open(io.BytesIO(data))
            assert image.mode == "RGB" and image.size == (160, 128)
            expected = bytearray()
            for y in range(128):
                for x in range(160):
                    color, = struct.unpack_from("<H", physical, 2 * (128 * x + 127 - y))
                    expected.extend(((color >> 11) * 255 // 31, ((color >> 5) & 63) * 255 // 63,
                                     (color & 31) * 255 // 31))
            assert image.tobytes() == expected, name
            print(f"{name}: {len(data)} bytes, exact LCD pixels")


def override(card,pub):
    with PyFatFS(str(card)) as fs:
        if not fs.exists("/etc"):fs.makedir("/etc")
        fs.writebytes("/etc/profile",b"export PIOS_FN0=/bin/uptime\n")
    v=Vita(card,build=os.getenv("PIOS_ARM_BUILD","build"),block_clock=True)
    now=0; launched=[]
    def step(key=None):
        nonlocal now
        if key is not None:v.events.append(key)
        now+=20;v.call("schedule",now)
    def record(cpu,*args):
        address=cpu.reg_read(UC_ARM_REG_R0)
        launched.append(bytes(cpu.mem_read(address,32)).split(b"\0")[0])
    def chord(key):
        step(0x2b);step(key);step(-key);step(-0x2b)
    try:
        v.cpu.mem_write(v.addr["repo_source"],struct.pack("<81s32s3xI",b"http://offline.invalid",pub,1))
        v.call("fstab_boot")
        pc=v.addr["proc_spawn_path"];v.cpu.hook_add(UC_HOOK_CODE,record,None,pc,pc)
        for _ in range(40):step()
        for key in (None,ord("2")):
            if key:chord(key)
            for _ in range(40):step()
            chord(ord("0"))
            for _ in range(20):step()
        assert launched.count(b"/bin/uptime")==2 and b"/bin/screenshot" not in launched,launched
        # Remote SSH-style exec has no authority to replace the binding.
        v.cpu.mem_write(v.buffer,b"/sd/wmprobe.elf auxcheck\0")
        assert 0<v.call("tty_session_exec",v.buffer,0)<2**31
        for _ in range(60):step()
        assert v.call("tty_session_result",2)==0
        v.call("tty_session_close",2)
    finally:v.close()

with tempfile.TemporaryDirectory(prefix="pios-local-shot-") as tmp:
    card, pub = make_card(Path(tmp))
    # No gateway, host companion, or OpenSSH. Unexpected network use should fail the test.
    with patch("socket.socket", side_effect=AssertionError("unexpected network access")):
        test(card, pub)
        override(card,pub)
print("ARM local SOS+0: four exact offline PNGs (TTY, direct game, physical and virtual compositor shortcut); local per-VT profile binding, remote denial, SOS+OK recovery and hold debounce")
