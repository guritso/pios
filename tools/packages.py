"""Local, explicitly published PiOS packages. No network or package execution."""
from http_bytes import GET, fetch_bytes
import argparse
import hashlib
import json
import os
import re
import stat
import tempfile
import time
from pathlib import Path

LEGACY_BYTES, MAX_BYTES, MAX_ENTRIES = 32768, 128 * 1024, 4
NAME = re.compile(r"[a-z][a-z0-9-]{0,11}")
HASH = re.compile(r"[0-9a-f]{64}")
ROOT = Path(__file__).resolve().parents[1]
RESERVED = {"sh", "cd", "exit", "help", "run"} | set(
    re.findall(r"^APP\(([a-z0-9-]+)\)$",
               (ROOT / "include/pios/applets.def").read_text(), re.MULTILINE)
)


def valid_name(name):
    return isinstance(name, str) and NAME.fullmatch(name) and (name == "pkg" or name not in RESERVED)


def digest(data):
    return hashlib.blake2b(data, digest_size=32).hexdigest()


def peer_limit(reply):
    match = re.fullmatch(r"([1-9][0-9]{0,9}) off32", reply)
    return min(int(match[1]), 0x7fffffff) if match else LEGACY_BYTES


def bounded(root, name, limit):
    # Open a regular leaf relative to the same directory FD; reject symlinks/devices/FIFOs.
    fd = os.open(name, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=root)
    with os.fdopen(fd, "rb") as f:
        st = os.fstat(f.fileno())
        if not stat.S_ISREG(st.st_mode) or st.st_size > limit:
            raise ValueError("invalid catalog file")
        b = f.read(limit + 1)
        if len(b) > limit:
            raise ValueError("file grew beyond the transfer limit")
        return b


def catalog(name=None, folder=None, *, limit=MAX_BYTES):
    folder = Path(folder or os.environ.get("PIOS_APP_CATALOG") or ROOT / "build" / "catalog")
    root = os.open(folder, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        raw = json.loads(bounded(root, "catalog.json", 8192))
        if not isinstance(raw, dict) or len(raw) - ("pkg" in raw) > MAX_ENTRIES:
            raise ValueError("invalid catalog")
        for n, d in raw.items():
            if not valid_name(n) or not isinstance(d, dict) or set(d) != {"size", "digest"}:
                raise ValueError("invalid package entry")
            if type(d["size"]) is not int or not 52 <= d["size"] <= MAX_BYTES:
                raise ValueError("invalid package length")
            if not isinstance(d["digest"], str) or not HASH.fullmatch(d["digest"]):
                raise ValueError("invalid package digest")
        if name is None:
            # A reply has 96 ASCII bytes. Five entries need at most 95
            # with seven digest digits. Transfers still use the full digest.
            width = 7 if sum(len(n) + 10 for n in raw) - 1 > 96 else 8
            return " ".join(f"{n}@{d['digest'][:width]}" for n, d in sorted(raw.items())) or "(empty)"
        if not valid_name(name) or name not in raw:
            raise FileNotFoundError("not in catalog")
        entry = raw[name]
        if entry["size"] > limit:
            raise ValueError("package exceeds the connected handset's limit")
        data = bounded(root, f"{name}-{entry['digest']}.elf", MAX_BYTES)
        if len(data) != entry["size"] or digest(data) != entry["digest"]:
            raise ValueError("digest/length mismatch")
        return data
    finally:
        os.close(root)


def error_code(e):
    if isinstance(e, FileNotFoundError):
        return "not-found"
    if isinstance(e, PermissionError):
        return "denied"
    if isinstance(e, (ValueError, UnicodeError)):
        return "invalid"
    return "io-error"


def listing():
    try:
        return catalog()
    except (OSError, ValueError) as e:
        return {"not-found": "ENOENT", "denied": "EACCES", "invalid": "EINVAL", "io-error": "EIO"}[error_code(e)]


def packet_stream(ticket, data):
    prefix = f"@pkg {ticket} "
    yield prefix + f"begin {len(data)} {digest(data)}"
    for start in range(0, len(data), 40):
        yield prefix + f"part {start} {data[start:start + 40].hex()}"
    yield prefix + "end"


class PackagePump:
    """One authenticated fragment per tick. Normal network polls and console still run."""
    def __init__(self, pool=None):
        self.pool, self.pending = pool, None
        self.stream = None
        self.due = 0
        self.limit = None

    def tick(self, command):
        if self.pending:
            ticket, job = self.pending
            if not job.done():
                return
            self.pending = None
            try:
                self.stream = packet_stream(ticket, job.result())
            except (OSError, ValueError) as e:
                command(f"@pkg {ticket} {error_code(e)}")
                return
        if self.stream is None:
            now = time.monotonic()
            if now < self.due:
                return
            self.due = now + 1
            reply = command("@pkgpoll")
            if not reply:
                return
            request = GET.fullmatch(reply)
            if request and self.pool:
                self.limit = peer_limit(command("@pkgmax"))
                self.pending = request[1], self.pool.submit(fetch_bytes, request[2], self.limit)
                return
            match = re.fullmatch(r"([0-9a-f]{8}) pkg:(?:install|update):([a-z][a-z0-9-]{0,11})", reply)
            if not match:
                return
            ticket, name = match.groups()
            try:
                if self.limit is None:
                    self.limit = peer_limit(command("@pkgmax"))
                self.stream = packet_stream(ticket, catalog(name, limit=self.limit))
            except (OSError, ValueError) as e:
                command(f"@pkg {ticket} {error_code(e)}")
                return
        packet = next(self.stream, None)
        if packet is None or command(packet) != "OK":
            self.stream = None
            self.due = 0


def publish(folder, entries):
    """Build immutable digest-named artifacts first; switch the manifest last."""
    folder.mkdir(parents=True, exist_ok=True)
    manifest = {}
    if sum(not entry.startswith("pkg=") for entry in entries) > MAX_ENTRIES:
        raise ValueError("catalog is limited to four applications plus pkg")
    for specification in entries:
        name, sep, path = specification.partition("=")
        if not sep or not valid_name(name) or name in manifest:
            raise ValueError("expected a unique NAME=PATH (an app or pkg)")
        with Path(path).open("rb") as f:
            data = f.read(MAX_BYTES + 1)
        if not 52 <= len(data) <= MAX_BYTES or data[:7] != b"\x7fELF\x01\x01\x01" or data[16:20] != bytes((2, 0, 40, 0)):
            raise ValueError("expected a bounded freestanding ELF32 ARM executable")
        h = digest(data)
        write_atomic(folder / f"{name}-{h}.elf", data)
        manifest[name] = {"size": len(data), "digest": h}
    write_atomic(folder / "catalog.json", (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode())


def write_atomic(path, data):
    fd, tmp = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        os.replace(tmp, path)
    finally:
        Path(tmp).unlink(missing_ok=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("apps", nargs="+", metavar="NAME=ELF")
    args = parser.parse_args()
    publish(args.out, args.apps)


class BinaryPump:
    """One in-order download. Only the last packet of a group requests an ACK."""
    def __init__(self, pool=None):
        self.pool, self.job = pool, None
        self.due = 0
        self.ticket = None
        self.data = None
        self.offset = 0
        self.pipeline = False
        self.chunk = 80
        self.limit = LEGACY_BYTES
        self.credit = 4
        self.control = None

    def _polled(self, reply):
        request = GET.fullmatch(reply)
        if request and self.pool:
            self.ticket = request[1]
            self.job = self.pool.submit(fetch_bytes, request[2], self.limit)
            return
        match = re.fullmatch(r"([0-9a-f]{8}) pkg:(?:install|update):([a-z][a-z0-9-]{0,11})", reply)
        if not match:
            return
        self.ticket, name = match.groups()
        try:
            self.data = catalog(name, limit=self.limit)
            self.control = f"begin {len(self.data)} {digest(self.data)}"
        except (OSError, ValueError) as e:
            self.control = error_code(e)

    def _done(self, reply):
        self.ticket = self.data = self.control = None
        self.offset = self.due = 0

    def _started(self, reply):
        if reply != "OK":
            self._done(reply)
        else:
            self.control = None

    def plan(self, now, window):
        if self.ticket is None:
            if now < self.due:
                return []
            self.due = now + 1
            return [("@pkgpoll", self._polled)]
        if self.job:
            if not self.job.done():
                return []
            job, self.job = self.job, None
            try:
                self.data = job.result()
                self.control = f"begin {len(self.data)} {digest(self.data)}"
            except (OSError, ValueError) as e:
                self.control = error_code(e)
        if self.control:
            return [(f"@pkg {self.ticket} {self.control}", self._started if self.data else self._done)]
        if self.offset == len(self.data):
            return [(f"@pkg {self.ticket} end", self._done)]
        credit = min(window, self.credit)
        # Multiple cumulative ACKs let the bridge refill the window without
        # a full stop. Bound each dispatch so terminals still make progress.
        packets = 3 * window if self.pipeline and credit == window else credit
        interval = max(1, window // 2) if packets > window else packets
        wide = len(self.data) > 65536
        chunk = self.chunk - 2 if wide else self.chunk
        stop = min(len(self.data), self.offset + packets * chunk)
        started = time.monotonic()
        def ack(reply):
            if self.ticket is not None and reply == f"ack {stop}":
                self.offset = stop
                # Yield more often if storage, the link or other work slows.
                elapsed = time.monotonic() - started
                if elapsed > 0.5:
                    self.credit = max(1, self.credit // 2)
                elif elapsed < 0.2:
                    self.credit = min(window, self.credit + 1)
            else:
                self._done(reply)
        def check(expected, reply):
            if reply != f"ack {expected}":
                self._done(reply)

        frames = []
        for pos in range(self.offset, stop, chunk):
            callback = None
            if pos + chunk >= stop:
                callback = ack
            elif (len(frames) + 1) % interval == 0:
                callback = lambda reply, end=pos + chunk: check(end, reply)
            flag = (4 if wide else 0) | int(callback is not None)
            header = bytes([flag]) + int(self.ticket, 16).to_bytes(4, 'little') + pos.to_bytes(4 if wide else 2, 'little')
            frames.append((header + self.data[pos:pos + chunk], callback))
        return frames
