"""ARM SYS_AUDIO_CONTROL and real guarded FAT persistence; no audio output."""
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita

GET, SET, MUTE, SET_MUTE, OUTPUT, ROUTE = range(0x4110, 0x4116)
BUILD = os.getenv("PIOS_ARM_BUILD", "build")
POLICY = "/etc/pios/audio.conf"
DISPLAY = "/etc/pios/display.conf"
DISPLAY_BYTES = b"dim=0\noff=0\n"


def inspect(card, expected, mutate=False):
    v = Vita(card, build=BUILD)
    try:
        v.call("fstab_boot")

        def call(op, value=0, reserved=0):
            tf = [0] * 20
            tf[0], tf[1], tf[2], tf[7] = op, value, reserved, 90
            v.cpu.mem_write(v.buffer, struct.pack("<20I", *tf))
            v.call("handle_other_syscall", v.buffer)
            return int.from_bytes(v.cpu.mem_read(v.buffer, 4), "little", signed=True)

        def gain():
            return int.from_bytes(v.cpu.mem_read(v.addr["audio_pcm_gain"], 4), "little")

        assert (call(GET), call(MUTE)) == expected
        assert gain() == (expected[0] * 32768 + 50) // 100
        assert call(OUTPUT) == 0 and call(ROUTE) == 0
        assert call(GET, 1) == -22 and call(MUTE, 1) == -22
        assert call(OUTPUT, 1) == -22 and call(ROUTE, 1) == -22
        assert call(SET, 101) == -22 and call(SET, 0xffffffff) == -22
        assert call(SET_MUTE, 2) == -22 and call(SET, 50, 1) == -22
        assert (call(GET), call(MUTE)) == expected
        if not mutate:
            return
        for percent in (0, 1, 50, 99, 100, 37):
            assert call(SET, percent) == 0
            assert call(GET) == percent
            assert gain() == (percent * 32768 + 50) // 100
        assert call(SET_MUTE, 1) == 0 and call(MUTE) == 1
        assert call(SET_MUTE, 0) == 0 and call(MUTE) == 0
        # Keyboard mute debounces its storage update, but applies immediately.
        v.put(v.addr["uptime_ms"], 100)
        v.call("audio_toggle_mute")
        assert call(MUTE) == 1
        v.put(v.addr["uptime_ms"], 600)
        v.call("audio_poll")
        assert call(MUTE) == 1 and call(GET) == 37
        assert call(ROUTE) == 0 and call(OUTPUT) == 0
    finally:
        v.close()


with tempfile.TemporaryDirectory(dir="build") as directory:
    card = Path(directory) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                   check=True, capture_output=True)
    with PyFatFS(str(card)) as f:
        f.makedir("/root")
        f.makedirs("/etc/pios")
        f.writebytes(DISPLAY, DISPLAY_BYTES)
    inspect(card, (100, 0), mutate=True)
    with PyFatFS(str(card), read_only=True) as f:
        assert f.readbytes(POLICY) == b"volume=37\nmute=1\n"
        assert f.readbytes(DISPLAY) == DISPLAY_BYTES
        assert not f.exists("/etc/pios/audio.new")
        assert not f.exists("/etc/pios/audio.bak")
    inspect(card, (37, 1))
    # Simulate power loss after moving the previous file to backup.
    with PyFatFS(str(card)) as f:
        f.remove(POLICY)
        f.writebytes("/etc/pios/audio.bak", b"volume=63\nmute=0\n")
        f.writebytes("/etc/pios/audio.new", b"volume=0\nmute=1\n")
    inspect(card, (63, 0))
    with PyFatFS(str(card)) as f:
        f.writebytes(POLICY, b"volume=101\nmute=1\n")
        f.remove("/etc/pios/audio.bak")
        f.remove("/etc/pios/audio.new")
    inspect(card, (100, 0))
    with PyFatFS(str(card), read_only=True) as f:
        assert f.readbytes(DISPLAY) == DISPLAY_BYTES
        assert f.readbytes(POLICY) == b"volume=101\nmute=1\n"
    print("PASS ARM SYS90 defaults, volume bounds/Q15, independent mute/routing, debounced key mute, FAT reboot/backup recovery, invalid policy defaults, unaffected display policy")
