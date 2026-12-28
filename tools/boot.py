"""One USB boot and its authenticated bridge. Managed by usb_watch.py if configured."""

import argparse
from contextlib import ExitStack, contextmanager
import fcntl
import os
import socket
import hashlib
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


def packet(args, address, key, setup=b""):
    rom, init, iram, psram = load_images(args)
    if len(address) != 6 or len(key) != 32:
        raise ValueError("adapter/key")
    data = b"VBT1" + iram + psram + board_config(rom, init) + address[::-1] + key + setup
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


def device_id(node):
    return f"{node.name}:{(node / 'busnum').read_text().strip()}:{(node / 'devnum').read_text().strip()}"


def upload_ram(tools, image, expected=None, *, pass_fds=()):
    print("With the VITA powered off, hold 1 and connect USB", flush=True)
    while not (nodes := devices()):
        if expected:
            raise SystemExit("The selected USB device disconnected before loading")
        time.sleep(0.2)
    if len(nodes) != 1:
        raise SystemExit("More than one Spreadtrum device is connected")
    if expected and device_id(nodes[0]) != expected:
        raise SystemExit("The selected USB device changed before loading")
    # Enumeration in sysfs can precede the device node and udev permissions.
    bus = int((nodes[0] / "busnum").read_text())
    dev = int((nodes[0] / "devnum").read_text())
    usb = Path(f"/dev/bus/usb/{bus:03}/{dev:03}")
    deadline = time.monotonic() + 3
    while not os.access(usb, os.R_OK | os.W_OK):
        if time.monotonic() >= deadline:
            print("USB device unavailable or permission denied", flush=True)
            raise SystemExit(75 if expected else 1)
        time.sleep(0.05)
    command = [
        tools / "spd_dump", "--wait", "0",
        "fdl", tools / "nor_fdl1.bin", "0x40004000",
        "fdl", image, "ram",
    ]
    try:
        result = subprocess.run(command, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=45, check=False, pass_fds=pass_fds)
        output, failed = result.stdout, bool(result.returncode)
    except subprocess.TimeoutExpired as error:
        output, failed = error.stdout or b"", True
        print("USB loader timed out", flush=True)
    print(output.decode(errors="replace"), flush=True)
    if failed or b"SPRD3" not in output or b"0x65620001" not in output:
        if b"SPRD3" not in output and b"0x65620001" not in output:
            print("USB handshake failed before FDL1; retryable", flush=True)
            raise SystemExit(75)
        raise SystemExit("Boot could not be confirmed; reconnect to retry")


def load(tools, folder, image, expected=None, *, server_timeout=25):
    upload_ram(tools, image, expected)
    env = dict(os.environ, VITA_CAPTURAS=folder)
    with subprocess.Popen(
        [
            "timeout", "--kill-after=2s", f"{server_timeout}s", "stdbuf",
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


def queued_direct(path, image):
    return path.with_name(hashlib.sha256(image).hexdigest() + ".direct").is_file()


USB_LOCK = "/tmp/vita-iv-usb.lock"


@contextmanager
def usb_lock():
    fd = os.open(USB_LOCK, os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, "r+b") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise SystemExit("USB is in use by another monitor")
        yield


def main():
    configure("bridge")
    parser = argparse.ArgumentParser()
    parser.add_argument("fphelper", type=Path)
    parser.add_argument("--backup", type=Path, required=True)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--image", type=Path, default=Path("build/pios.bin"))
    parser.add_argument("--connected", metavar="DEVICE_ID")
    parser.add_argument("--direct", action="store_true")
    parser.add_argument("--server-timeout", type=int, default=25, choices=range(1,181), metavar="SECONDS")
    parser.add_argument("--ab", type=Path, nargs=2, metavar=("SLOTS", "PUBLIC_KEY"))
    args = parser.parse_args()
    # Pin both the payload and its transport across atomic queue replacements.
    if args.ab:
        from boot_ab import locked
        # A manual invocation must not consume the single trial while
        # waiting for the owner to connect the handset.
        if not args.connected:
            if devices():
                raise SystemExit("Disconnect the VITA before starting the boot loader")
            print("With the VITA powered off, hold 1 and connect USB", flush=True)
            while not (nodes := devices()):
                time.sleep(0.2)
            if len(nodes) != 1:
                raise SystemExit("Expected a single VITA")
            args.connected = device_id(nodes[0])
        # Reserve the physical transport before consuming a trial.
        with usb_lock(), locked(*args.ab) as slots:
            slots.boot(lambda data: boot_image(args, data, True))
        return
    boot_image(args, args.image.read_bytes())


def boot_image(args, payload, signed=False):
    if signed:
        args.direct = True
    args.direct = args.direct or queued_direct(args.image, payload)
    setup = b""
    pending = args.image.with_name(hashlib.sha256(payload).hexdigest() + ".pan")
    if not signed and args.direct and pending.is_file():
        setup = pending.read_bytes()
        if len(setup) != 179 or not setup.startswith(b"PAN1"):
            raise SystemExit("Invalid PAN setup record")
    key = os.urandom(32)
    addr = "00:00:00:00:00:00"
    with ExitStack() as stack:
        if not args.direct:
            addr = subprocess.check_output(["bluetoothctl", "show"], text=True).split()[1]
            listener = stack.enter_context(socket.socket(
                socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP))
            listener.setsockopt(274, 4, bytes([1, 0]))
            listener.bind((addr, 0x1003))
            listener.listen(1)
        if not signed:
            stack.enter_context(usb_lock())
        with tempfile.TemporaryDirectory(dir="/dev/shm") as folder:
            if devices() and not args.connected:
                raise SystemExit("Disconnect the VITA before starting the boot loader")
            (Path(folder) / "live.bin").write_bytes(
                packet(args, bytes.fromhex(addr.replace(":", "")), key, setup)
            )
            # The watched queue is replaced atomically. Pin the selected file
            # for this entire attempt, independent of subsequent builds.
            image = Path(folder) / "pios.bin"
            image.write_bytes(payload)
            load(args.bin.resolve(), folder, image, args.connected, server_timeout=args.server_timeout)
        if setup and pending.exists() and pending.read_bytes() == setup:
            pending.unlink()
        LOGGER.info("USB boot confirmed")
        print("PiOS USB boot confirmed", flush=True)
        if not args.direct:
            serve(listener, key)


if __name__ == "__main__":
    main()
