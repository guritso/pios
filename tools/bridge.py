"""Authenticated PiOS terminal and HTTPS gateway. One instance per RAM boot."""

import os
import re
import select
import socket
import subprocess
import time
from datetime import datetime
from pathlib import Path

from diagnostics import LOGGER, fault
from nacl.bindings import crypto_aead_xchacha20poly1305_ietf_decrypt as decrypt
from nacl.bindings import crypto_aead_xchacha20poly1305_ietf_encrypt as encrypt
from nacl.exceptions import CryptoError

ENDPOINTS = {"example": "https://example.com/", "ip": "https://api.ipify.org/"}
CONTROL = Path.home() / ".local/state/pios/console.sock"


class Session:
    def __init__(self, key):
        self.key = key
        self.counter = 0

    def pack(self, command):
        data = command.encode("ascii")
        if not 0 < len(data) < 112 or not command.isprintable():
            raise ValueError("Use 1-111 printable ASCII characters")
        self.counter += 1
        seq = self.counter.to_bytes(8, "little")
        return seq + encrypt(data, None, seq + bytes(16), self.key)

    def unpack(self, packet):
        seq = self.counter.to_bytes(8, "little")
        if len(packet) < 24 or packet[:8] != seq:
            raise ConnectionError("incorrect sequence number")
        data = decrypt(packet[8:], None, seq + b"\x01" + bytes(15), self.key)
        return data.decode("ascii")

    def request(self, link, cmd):
        packet = self.pack(cmd)
        if link.send(packet) != len(packet):
            raise ConnectionError("incomplete send")
        return self.unpack(link.recv(240))


def gsm_device():
    try:
        rows = subprocess.check_output(
            ["nmcli", "-t", "-f", "TYPE,DEVICE", "connection", "show", "--active"],
            text=True,
            timeout=2,
            stderr=subprocess.DEVNULL,
        )
        for row in rows.splitlines():
            if row.startswith("gsm:"):
                device = row[4:]
                if device and device in dict(socket.if_nameindex()).values():
                    return device
    except (OSError, subprocess.SubprocessError) as exc:
        fault("nmcli", exc)
        return ""
    return None


def ping(host):
    if host == "gateway":
        return "pong"
    if not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9.-]{0,57}", host):
        return "EINVAL"
    args = ["ping", "-4", "-n", "-c", "1", "-W", "2"]
    if os.getenv("PIOS_IFACE"):
        args.extend(["-I", os.environ["PIOS_IFACE"]])
    try:
        result = subprocess.run(
            args + [host],
            env=dict(os.environ, LC_ALL="C"),
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        fault("ping", exc)
        return "Linux ICMP: timeout"
    except OSError as exc:
        fault("ping", exc)
        return "Linux ICMP: unavailable"
    if result.returncode:
        LOGGER.warning("ping exit=%d", result.returncode)
        return "Linux ICMP: no reply" if result.returncode == 1 else "Linux ICMP: error"
    line = next((s for s in result.stdout.splitlines() if "icmp_seq=" in s), "reply")
    return ("Linux ICMP: OK " + line)[:104]


def fetch(name):
    if name.startswith("ping:"):
        return ping(name[5:])
    if name == "gsmstatus":
        device = gsm_device()
        return "Linux GSM: " + (
            "unavailable" if device == "" else device or "no active interface"
        )
    iface = os.getenv("PIOS_IFACE")
    if name.startswith("gsm-"):
        iface = gsm_device()
        if not iface:
            return "GSM: ENETDOWN"
        name = name[4:]
    if name not in ENDPOINTS:
        return "EACCES"
    args = [
        "curl",
        "-q",
        "-fsS",
        "--noproxy",
        "*",
        "--max-time",
        "6",
        "--max-filesize",
        "65536",
        "--proto",
        "=https",
    ]
    if iface:
        args.extend(["--interface", "if!" + iface])
    try:
        result = subprocess.run(
            args + [ENDPOINTS[name]], capture_output=True, timeout=8, check=True
        )
    except (OSError, subprocess.SubprocessError) as exc:
        fault("https", exc)
        return "EHOSTUNREACH"
    return (
        "".join(chr(b) if 32 <= b <= 126 else " " for b in result.stdout[:104])
        or "empty"
    )


def clock_request():
    now = datetime.now().astimezone()
    return f"@time {int(now.timestamp() + now.utcoffset().total_seconds())}"


def local_request(client, session, link):
    # A client leaving or timing out must not disconnect the Bluetooth peer.
    client.settimeout(2)
    try:
        data = client.recv(512)
    except OSError as error:
        fault("console receive", error)
        return
    if not data:
        return
    try:
        cmd = data.decode("ascii")
        if cmd.startswith("@"):
            raise ValueError("reserved command")
        reply = session.request(link, cmd)
    except ValueError:
        reply = "EINVAL"
    try:
        client.sendall((reply + "\n").encode())
    except OSError as error:
        fault("console send", error)


def serve(listener, key):
    session = Session(key)
    CONTROL.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as control:
        CONTROL.unlink(missing_ok=True)
        control.bind(str(CONTROL))
        CONTROL.chmod(0o600)
        control.listen(4)
        print("PiOS is ready for a connection. Run make console.", flush=True)
        while True:
            # Fail fast on local queries while waiting for the handset.
            ready, _, _ = select.select([listener, control], [], [])
            if listener not in ready:
                client, _ = control.accept()
                with client:
                    client.settimeout(1)
                    try:
                        client.recv(512)
                        client.sendall(b"ENOTCONN: Bluetooth offline\n")
                    except OSError:
                        pass
                continue
            link, _ = listener.accept()
            with link:
                link.settimeout(9)
                try:
                    print(session.request(link, "uname"), flush=True)
                    LOGGER.info("Bluetooth authenticated")
                    due = sync_at = 0
                    while True:
                        if time.monotonic() >= sync_at:
                            session.request(link, clock_request())
                            sync_at = time.monotonic() + 60
                        if time.monotonic() >= due:
                            name = session.request(link, "@poll")
                            if name:
                                session.request(link, "@data " + fetch(name))
                            due = time.monotonic() + 1
                        if not select.select(
                            [control], [], [], max(0, due - time.monotonic())
                        )[0]:
                            continue
                        client, _ = control.accept()
                        with client:
                            local_request(client, session, link)
                except (OSError, CryptoError) as error:
                    fault("bluetooth", error)
                    print("Bluetooth disconnected", error, flush=True)
