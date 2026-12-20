"""Run the actual CLI, PiOS compositor, and game against isolated ARM guest storage."""
import struct
import subprocess
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

from arm import Vita


def verify(card):
    v = Vita(card, auto_tmp=True, build="build-pan-test", block_clock=True)
    tick = 0
    admin = v.buffer + 768

    def advance(count=1, ms=40):
        nonlocal tick
        for _ in range(count):
            tick += ms
            v.call("schedule", tick)

    def command(text):
        v.cpu.mem_write(v.buffer, text.encode() + b"\0")
        v.call("shell_service", 0, v.buffer, v.buffer + 256)
        return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0")[0].decode()

    def stats(op=0):
        v.call("display_hud_apply", op, admin)
        return struct.unpack("<7I", v.cpu.mem_read(admin, 28))

    def request(text):
        reply = command(text)
        assert not reply.startswith(("EIO", "ENOSYS", "Permission", "command not found")), reply
        advance(4)

    def raw_and_composed():
        raw = bytes(v.display_source)
        out = bytes(v.display_pixels())
        assert v.overlay_plane is not None
        x, y, w, h, pix = v.overlay_plane
        assert (w, h, len(pix)) == (19, 56, 19 * 56 * 2)
        diff = {i // 2 for i, (a, b) in enumerate(zip(raw, out)) if a != b}
        assert diff
        assert all(y <= i // 128 < y + h and x <= i % 128 < x + w for i in diff)
        return raw, out, x, y

    try:
        assert stats()[:3] == (1, 0, 0)
        request("/sd/hud.elf on")
        assert stats()[:3] == (1, 1, 0)
        assert v.overlay_plane is None

        # Submit real framebuffer writes. Duplicate buffers and HUD-only paints
        # must not increment the presentation counter.
        v.put(v.addr["fb_owner"], 900)

        def write(pixels):
            # This deterministic fixture writes the resident source at the
            # compositor boundary; Breakout below exercises /dev/fb0 itself.
            physical = bytearray(40960)
            for x in range(160):
                for y in range(128):
                    src = (y * 160 + x) * 2
                    dst = (x * 128 + 127 - y) * 2
                    physical[dst:dst+2] = pixels[src:src+2]
            v.cpu.mem_write(v.addr["pixels"], bytes(physical))
            v.put(v.addr["pending_frame"], 1)
            advance()

        red = bytearray(b"\x00\xf8" * (160 * 128))
        green = bytearray(b"\xe0\x07" * (160 * 128))
        write(red)
        raw, shown, x, y = raw_and_composed()
        frames = stats()[2]
        assert frames > 0 and raw == red and shown != red
        for _ in range(8):
            write(red)
        assert stats()[2] == frames

        # Only one logical pixel changes, hidden under the opaque HUD plane.
        hidden = red[:]
        source = ((127 - x) * 160 + y) * 2
        hidden[source:source + 2] = b"\xff\xff"
        write(hidden)
        assert stats()[2] == frames and v.pixels() != raw
        write(green)
        assert stats()[2] == frames + 1
        assert stats()[4] > 0

        # One-second real elapsed timer window and stale-frame handling.
        advance(30)
        assert stats()[2] == frames + 1 and stats()[3] > 0 and stats()[6] > 0
        advance(32)
        assert stats()[3:5] == (0, 0)

        # Removing the HUD exposes the pristine game surface and does not
        # count an extra game presentation.
        stats(2)
        advance()
        assert stats()[2] == frames + 1
        assert v.overlay_plane is None and v.display_pixels() == v.pixels()
        v.put(v.addr["fb_owner"], 0)
        advance()
        assert stats()[:3] == (1, 0, 0)

        # Real, unmodified application exercises the same resident compositor.
        request("/sd/hud.elf toggle")
        assert stats()[1] == 1
        assert not command("DISPLAY=:0 /sd/break.elf --auto").startswith(("ENOENT", "EINVAL"))
        advance(37)
        raw, shown, _, _ = raw_and_composed()
        assert raw != shown and stats()[2] > 15 and stats()[3] > 0
        assert not (stats()[1] & 4), "Unicorn must not invent hardware CPU data"
        v.events.extend((9, -9))
        advance(22)
        assert v.overlay_plane is None and stats()[:3] == (1, 1, 0)
        request("/sd/hud.elf off")
        assert stats()[1] == 0
    finally:
        v.close()


with tempfile.TemporaryDirectory() as folder:
    card = Path(folder) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                   capture_output=True, check=True)
    with PyFatFS(str(card)) as fs:
        fs.writebytes("hud.elf", Path("build/hud.elf").read_bytes())
        fs.writebytes("break.elf", Path("build/breakout.elf").read_bytes())
    verify(card)
print("ARM HUD CLI, deduplicated LCD frames, overlay-only idle, pristine source, and Breakout OK")
