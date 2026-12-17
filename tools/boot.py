"""Single-use loader. Never publish the private boot packet into another watcher."""

import argparse
import fcntl
import os
import socket
import struct
import subprocess
import tempfile
import time
import zlib
from pathlib import Path

from bluetooth_probe import load_images
from bridge import serve
from bt_packet import board_config
from diagnostics import LOGGER, configure


def packet(args, address, key):
    rom, init, iram, psram = load_images(args)
    if len(address) != 6 or len(key) != 32:
        raise ValueError("adapter/key")
    data = b"VBT1" + iram + psram + board_config(rom, init) + address[::-1] + key
    return struct.pack("<4sII", b"VIV1", len(data), zlib.crc32(data)) + data


def devices():
    result = []
    for node in Path("/sys/bus/usb/devices").glob("*"):
        try:
            if (
                (node / "idVendor").read_text().strip(),
                (node / "idProduct").read_text().strip(),
            ) == ("1782", "4d00"):
                result.append(node)
        except OSError:
            pass
    return result


def load(tools, folder):
    print("With the VITA powered off, hold 1 and connect USB", flush=True)
    while not (nodes := devices()):
        time.sleep(0.2)
    if len(nodes) != 1:
        raise SystemExit("More than one Spreadtrum device is connected")
    # Enumeration in sysfs can precede the device node and udev permissions.
    bus = int((nodes[0] / "busnum").read_text())
    dev = int((nodes[0] / "devnum").read_text())
    usb = Path(f"/dev/bus/usb/{bus:03}/{dev:03}")
    deadline = time.monotonic() + 3
    while not os.access(usb, os.R_OK | os.W_OK):
        if time.monotonic() >= deadline:
            raise SystemExit("USB device unavailable or permission denied")
        time.sleep(0.05)
    result = subprocess.run(
        [
            tools / "spd_dump",
            "--wait",
            "0",
            "fdl",
            tools / "nor_fdl1.bin",
            "0x40004000",
            "fdl",
            Path("build/pios.bin").resolve(),
            "ram",
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=45,
        check=False,
    )
    print(result.stdout.decode(errors="replace"), flush=True)
    if (
        result.returncode
        or b"SPRD3" not in result.stdout
        or b"0x65620001" not in result.stdout
    ):
        raise SystemExit("Boot could not be confirmed")
    env = dict(os.environ, VITA_CAPTURAS=folder)
    with subprocess.Popen(
        [
            "stdbuf",
            "-oL",
            tools / "servidor",
            "--wait",
            "10",
            "--",
            "--bright",
            "55",
            "vita",
        ],
        cwd=folder,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    ) as proc:
        try:
            for line in proc.stdout:
                print(line.decode(errors="replace").rstrip(), flush=True)
                if b"PiOS USB done, BT=1" in line:
                    return
                if b"PiOS USB done" in line:
                    break
        finally:
            proc.terminate()
    raise SystemExit("Bluetooth could not be confirmed")


def main():
    configure("bridge")
    parser = argparse.ArgumentParser()
    parser.add_argument("fphelper", type=Path)
    parser.add_argument("--backup", type=Path, required=True)
    parser.add_argument("--bin", type=Path, required=True)
    args = parser.parse_args()
    key = os.urandom(32)
    addr = subprocess.check_output(["bluetoothctl", "show"], text=True).split()[1]
    with socket.socket(
        socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP
    ) as listener:
        listener.setsockopt(274, 4, bytes([1, 0]))
        listener.bind((addr, 0x1003))
        listener.listen(1)
        fd = os.open(
            "/tmp/vita-iv-usb.lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600
        )
        with (
            os.fdopen(fd, "r+b") as lock,
            tempfile.TemporaryDirectory(dir="/dev/shm") as folder,
        ):
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                raise SystemExit("USB is in use by another monitor")
            if devices():
                raise SystemExit("Disconnect the VITA before starting the boot loader")
            (Path(folder) / "live.bin").write_bytes(
                packet(args, bytes.fromhex(addr.replace(":", "")), key)
            )
            load(args.bin.resolve(), folder)
        LOGGER.info("USB boot confirmed")
        serve(listener, key)


if __name__ == "__main__":
    main()
