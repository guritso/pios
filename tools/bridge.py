"""Authenticated PiOS terminal and HTTPS gateway. One instance per RAM boot."""

import os
import re
import select
import socket
import subprocess
import time
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path

from bt_bench import stream
from diagnostics import LOGGER, fault
from packages import BinaryPump, PackagePump, listing, peer_limit
from tty_wire import command_allowed
from term_sessions import ROUTED, Terminals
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
        if isinstance(command, bytes):
            if (not 8 <= len(command) <= 455 or command[0] > 5
                    or (command[0] >= 4 and len(command) < 10)):
                raise ValueError("invalid package frame")
            data = command
        else:
            data = command.encode("ascii")
            if not command.isprintable() or not (0 < len(data) < 112 or ROUTED.fullmatch(command)):
                raise ValueError("Use 1-111 printable ASCII characters")
        self.counter += 1
        seq = self.counter.to_bytes(8, "little")
        return seq + encrypt(data, None, seq + bytes(16), self.key)

    def unpack(self, packet):
        return self._decode(packet, self.counter.to_bytes(8, "little"))

    def _decode(self, packet, seq):
        if len(packet) < 24 or packet[:8] != seq:
            raise ConnectionError("incorrect sequence number")
        data = decrypt(packet[8:], None, seq + b"\x01" + bytes(15), self.key)
        return data.decode("ascii")

    def batch(self, link, commands, window=4):
        # Count packets, including unacknowledged binary fragments. A
        # cumulative ACK releases the whole prefix through its sequence.
        if not 1 <= window <= 32:
            raise ValueError("invalid receive window")
        replies = [None] * len(commands)
        outstanding = []
        released = 0

        def receive():
            nonlocal released
            if not outstanding:
                raise ValueError("fragment group lacks its cumulative ACK")
            index, seq = outstanding.pop(0)
            try:
                replies[index] = self._decode(link.recv(240), seq)
            except TimeoutError:
                LOGGER.warning("Bluetooth batch timeout phase=receive kind=%s pending=%d window=%d",
                               request_kind(commands[index]), len(outstanding) + 1, window)
                raise
            released = index + 1

        for i, cmd in enumerate(commands):
            if i - released == window:
                receive()
            packet = self.pack(cmd)
            try:
                sent = link.send(packet)
            except TimeoutError:
                LOGGER.warning("Bluetooth batch timeout phase=send kind=%s pending=%d window=%d",
                               request_kind(cmd), len(outstanding), window)
                raise
            if sent != len(packet):
                raise ConnectionError("incomplete send")
            if not isinstance(cmd, bytes) or cmd[0] & 1:
                outstanding.append((i, packet[:8]))
        while outstanding:
            receive()
        if released != len(commands):
            raise ValueError("incomplete fragment group")
        return replies

    def request(self, link, cmd):
        packet = self.pack(cmd)
        phase = "send"
        try:
            if link.send(packet) != len(packet):
                raise ConnectionError("incomplete send")
            phase = "receive"
            return self.unpack(link.recv(240))
        except TimeoutError:
            # Do not log command arguments, package names, IDs or payloads.
            LOGGER.warning("Bluetooth timeout phase=%s kind=%s", phase, request_kind(cmd))
            raise


def request_kind(command):
    if isinstance(command, bytes):
        return "binary-transfer"
    routed = ROUTED.fullmatch(command) is not None
    name = (command[11:] if routed else command).split(" ", 1)[0]
    kind = {"top": "top", "cpu": "cpu", "procs": "procs", "ps": "tasks",
            "@wait": "foreground-wait", "@intr": "interrupt", "@time": "clock",
            "@poll": "network-poll", "@pkgpoll": "package-poll", "@pkg": "package-transfer",
            "@data": "network-reply", "@open": "terminal-open", "@close": "terminal-close",
            "@reset-ttys": "terminal-reset"}.get(name, "command")
    return ("private-" if routed else "") + kind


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
    if re.fullmatch(r"echo:[a-z]{1,80}", name):
        return name[5:]
    page = re.fullmatch(r"pkg:list(?::([1-9][0-9]{0,2}))?", name)
    if page:
        return listing() if page[1] in (None, "1") else "(empty)"
    if name.startswith("ping:"):
        return ping(name[5:])
    if name == "gsm:status":
        device = gsm_device()
        return "Linux GSM: " + (
            "unavailable" if device == "" else device or "no active interface"
        )
    iface = os.getenv("PIOS_IFACE")
    if name.startswith("gsm:"):
        iface = gsm_device()
        if not iface:
            return "GSM: ENETDOWN"
        name = name[4:]
    elif name.startswith("get:"):
        name = name[4:]
    else:
        return "EACCES"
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


def wire_reply(ticket, body):
    if not re.fullmatch(r"[0-9a-f]{8}", ticket):
        raise ValueError("invalid network ticket")
    # The encrypted envelope carries 111 printable command bytes, including the ID.
    body = "".join(c if " " <= c <= "~" else " " for c in body)[:96]
    return f"@data {ticket} {body or 'empty'}"


class NetPump:
    """Only the main loop uses the authenticated transport. Host I/O runs off-thread."""
    def __init__(self, pool):
        self.pool, self.ticket, self.job, self.due = pool, "", None, 0
        self.packages = PackagePump(pool)

    def tick(self, command):
        self.packages.tick(command)
        now = time.monotonic()
        if self.job:
            if not self.job.done():
                return
            try:
                body = self.job.result()
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                fault("gateway worker", error)
                body = "EHOSTUNREACH"
            reply = command(wire_reply(self.ticket, body))
            # ENOENT is a late completion after cancellation, timeout or process exit.
            if reply not in ("OK", "ENOENT"):
                LOGGER.warning("network completion: %s", reply)
            self.job = None
            self.due = 0
        if now >= self.due:
            poll = command("@poll")
            self.due = now + 0.5
            if poll:
                match = re.fullmatch(r"([0-9a-f]{8}) ([a-zA-Z0-9:.-]+)", poll)
                if not match:
                    LOGGER.warning("incompatible network poll; update both ends")
                    return
                self.ticket, name = match.groups()
                self.job = self.pool.submit(fetch, name)


class Radio:
    def __init__(self, session, link):
        self.session, self.link = session, link
        # SOL_L2CAP / L2CAP_OPTIONS starts with the negotiated outgoing MTU.
        try:
            self.mtu = int.from_bytes(link.getsockopt(6, 1, 12)[:2], "little")
        except OSError:
            self.mtu = 240
        self.window, self.chunk = 4, 80
        self.package_limit = peer_limit(session.request(link, "@pkgmax"))
        caps = session.request(link, "@burst")
        if caps in ("16 448", "32 448"):
            self.window = int(caps.split()[0])
            self.chunk = min(448, self.mtu - 31)
            if self.chunk < 80:
                raise ConnectionError("insufficient outbound MTU")
        LOGGER.info("Bluetooth mtu=%d window=%d payload=%d", self.mtu, self.window, self.chunk)

        self.active_window = min(16, self.window)
        self.active_chunk = self.chunk

    def bench(self, raw):
        if self.window < 16:
            return "ENOSYS"
        if raw == b"info":
            return (f"mtu={self.mtu} window={self.active_window} payload={self.active_chunk} "
                    + self.session.request(self.link, "@btinfo"))
        apply = raw.startswith(b"apply ")
        if apply:
            raw = raw[6:]
        if not re.fullmatch(rb"[0-9]{1,2} [0-9]{1,3} [0-9]{1,6} [0-9]{1,2}", raw):
            return "EINVAL"
        window, chunk, size, step = map(int, raw.split())
        if not (1 <= window <= self.window and 32 <= chunk <= self.chunk
                and step <= window and chunk <= size <= min(262144, chunk * min(1024, 48 * window))):
            return "EINVAL"
        if apply and (step or window < 4 or chunk < 80):
            return "EINVAL"
        result = stream(self.session, self.link, window, chunk, size, step)
        if apply and result.startswith("bytes="):
            self.active_window, self.active_chunk = window, chunk
            LOGGER.info("Applied Bluetooth window=%d payload=%d", window, chunk)
        return result


class LinkPump:
    """Plan independent work for the shared authenticated connection."""
    def __init__(self, pool):
        self.pool = pool
        self.jobs = {}
        self.packages = BinaryPump(pool)
        self.clock_due = self.poll_due = 0
        self.busy = False

    def _dispatch(self, reply):
        if not reply:
            return
        match = re.fullmatch(r"([0-9a-f]{8}) ([a-zA-Z0-9:.-]+)", reply)
        if not match:
            raise ConnectionError("invalid gateway poll")
        ticket, name = match.groups()
        if ticket in self.jobs:
            raise ConnectionError("duplicate gateway ticket")
        self.jobs[ticket] = self.pool.submit(fetch, name)
        self.busy = True
        self.poll_due = 0

    @staticmethod
    def _completed(reply):
        if reply not in ("OK", "ENOENT"):
            LOGGER.warning("gateway completion rejected")

    def plan(self, window):
        now = time.monotonic()
        # Put contiguous binary groups first so their cumulative ACK always
        # falls inside the window. Console and network progress every pass.
        work = self.packages.plan(now, window)
        if now >= self.clock_due:
            work.append((clock_request(), lambda reply: None))
            self.clock_due = now + 60
        for ticket, job in list(self.jobs.items()):
            if not job.done():
                continue
            del self.jobs[ticket]
            try:
                body = job.result()
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                fault("gateway worker", error)
                body = "EHOSTUNREACH"
            work.append((wire_reply(ticket, body), self._completed))
            self.poll_due = 0
        window = min(4, window)  # Worker pool capacity is independent of radio credits.
        if now >= self.poll_due and len(self.jobs) < window:
            # Probe once when idle. Fill the remaining worker slots under load.
            count = window - len(self.jobs) if self.busy else 1
            work.extend([("@next", self._dispatch)] * count)
            self.busy = False
            self.poll_due = now + 0.25
        return work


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
        if not command_allowed(cmd):
            raise ValueError("reserved command")
        reply = session.request(link, cmd)
    except ValueError:
        reply = "EINVAL"
    try:
        client.sendall((reply + "\n").encode())
    except OSError as error:
        fault("console send", error)


INCIDENT = re.compile(
    r"BT#(\d+) (\d+)/(\d+) reason=\d+ state=\d+\n"
    r"\d+ ms idle=\d+ gap=\d+\nrx=\d+ tx=\d+ done=\d+\nqueued=\d+ flight=\d+/\d+\nmax=(?:none|bt|tty1|lcd|net|remoted|copy|disk|proc) \d+ ms"
)


def save_incident(request):
    """Only accept the bounded numeric schema from the authenticated device."""
    incident = None
    for index in range(20):
        report = request(f"@incident {index}")
        match = INCIDENT.fullmatch(report)
        if not match or int(match[2]) != index + 1:
            return
        if index and match[1] != incident:
            return
        incident = match[1]
        LOGGER.info("VITA %s", report.replace("\n", " "))
        if index + 1 >= int(match[3]):
            return


def serve(listener, key):
    session = Session(key)
    CONTROL.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
    with ThreadPoolExecutor(4) as pool, socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as control:
        CONTROL.unlink(missing_ok=True)
        control.bind(str(CONTROL))
        CONTROL.chmod(0o600)
        control.listen(128)
        terminals = Terminals(control)
        reconnect = False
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
                    # An authenticated new link never inherits a dead bridge's tabs.
                    session.request(link, "@reset-ttys")
                    print(session.request(link, "uname"), flush=True)
                    LOGGER.info("Bluetooth authenticated")
                    if reconnect:
                        save_incident(lambda command: session.request(link, command))
                    reconnect = True
                    advertised = session.request(link, "@window")
                    window = 4 if advertised == "4" else 1
                    LOGGER.info("Bluetooth request window=%d", window)
                    fast = window == 4 and session.request(link, "@features") == "pipeline-v1"
                    LOGGER.info("Bluetooth pipeline=%s", fast)
                    pipeline = LinkPump(pool) if fast else None
                    if pipeline:
                        radio = Radio(session, link)
                        terminals.benchmark = radio.bench
                        window = radio.active_window
                        pipeline.packages.chunk = radio.chunk
                        pipeline.packages.credit = window
                        pipeline.packages.limit = radio.package_limit
                        pipeline.packages.pipeline = radio.window >= 16
                    sync_at = 0
                    pump = NetPump(pool)
                    while True:
                        if pipeline:
                            if window != radio.active_window or pipeline.packages.chunk != radio.active_chunk:
                                window = radio.active_window
                                pipeline.packages.chunk = radio.active_chunk
                                pipeline.packages.credit = window
                            work = pipeline.plan(window)
                            pause = 0 if work else (0.01 if pipeline.jobs else 0.05)
                            terminals.poll(lambda cmd: session.request(link, cmd), pause,
                                           batch=lambda cmds: session.batch(link, cmds, window),
                                           batch_limit=window * 3, work=work)
                            continue
                        if time.monotonic() >= sync_at:
                            session.request(link, clock_request())
                            sync_at = time.monotonic() + 60
                        pump.tick(lambda cmd: session.request(link, cmd))
                        terminals.poll(lambda cmd: session.request(link, cmd),
                                       0.01 if pump.packages.stream else 0.1,
                                       batch=lambda cmds: session.batch(link, cmds, window),
                                       batch_limit=window)
                except (OSError, CryptoError) as error:
                    fault("bluetooth", error)
                    print("Bluetooth disconnected", error, flush=True)
                finally:
                    terminals.benchmark = None
                    terminals.clear()
