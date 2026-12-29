"""Signed VITA IV A/B images. Host storage backend, shared ARM selector."""
import argparse
import ctypes as C
import fcntl
import hashlib
import os
from pathlib import Path
import secrets
import struct
import subprocess
import tempfile
from contextlib import contextmanager

SIZE = 1024 * 1024
PAGE = 512
END = SIZE - 3 * PAGE
HEADER = struct.Struct("<8sII32s")
START = HEADER.size + 64
ZERO = bytes(PAGE)
EMPTY = b"\xff" * SIZE
LIB = Path(__file__).resolve().parents[1] / "build/libpios-ab.so"


def library():
    lib = C.CDLL(str(LIB))
    p, u = C.c_void_p, C.c_uint32
    lib.ab_choose.argtypes = [p, p, u, p, C.c_int]
    lib.ab_verify.argtypes = [p, u, p]
    lib.crypto_eddsa_key_pair.argtypes = [p, p, p]
    lib.crypto_eddsa_key_pair.restype = None
    lib.crypto_eddsa_sign.argtypes = [p, p, p, C.c_size_t]
    lib.crypto_eddsa_sign.restype = None
    return lib


def bounded(path, limit):
    with path.open("rb") as f:
        data = f.read(limit + 1)
    if not data or len(data) > limit:
        raise ValueError(f"invalid size: {path}")
    return data


def keys(seed):
    if len(seed) != 32:
        raise ValueError("expected a 32-byte signing seed")
    private, public = C.create_string_buffer(64), C.create_string_buffer(32)
    library().crypto_eddsa_key_pair(private, public, C.create_string_buffer(seed))
    return private, public.raw


def release_id(text):
    """Map the catalog version to the loader's signed monotonic ID."""
    parts = text.split(".")
    if len(parts) == 1:
        parts += ["0", "0"]
    if (len(parts) != 3 or len(text) > 9 or
            any(not x.isascii() or not x.isdigit() or str(int(x)) != x for x in parts)):
        raise ValueError("expected MAJOR.MINOR.PATCH")
    major, minor, patch = map(int, parts)
    if 1 <= major <= 12 and not (minor or patch):
        return major
    if not (12 <= major <= 32767 and minor <= 255 and patch <= 255):
        raise ValueError("unsupported kernel version")
    return 0x80000000 | major << 16 | minor << 8 | patch


def sign(payload, release, seed):
    if not 0 < release < 2**32 or not 0 < len(payload) <= END - START:
        raise ValueError("invalid release or kernel size")
    if payload[4:12]==b"VITA4AB2":
        raise ValueError("refusing to label a layout 2 kernel as layout 1")
    return _sign_payload(b"VITA4AB1",payload,release,seed)


def _sign_payload(magic,payload,release,seed):
    digest = hashlib.blake2b(payload, digest_size=32).digest()
    message = HEADER.pack(magic, release, len(payload), digest)
    signature = C.create_string_buffer(64)
    private, _ = keys(seed)
    library().crypto_eddsa_sign(signature, private, message, len(message))
    return message + signature.raw + payload


def version(slot):
    return HEADER.unpack_from(slot)[1]


def payload(slot):
    return slot[START:START + HEADER.unpack_from(slot)[2]]


def save(path, data, *, replace=False):
    # New files and state transitions survive a process crash as old or new.
    fd, tmp = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        if replace:
            os.replace(tmp, path)
        else:
            os.link(tmp, path)
        directory = os.open(path.parent, os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        Path(tmp).unlink(missing_ok=True)


class Slots:
    def __init__(self, root, key):
        if len(key) != 32 or not any(key):
            raise ValueError("invalid public key")
        self.paths = [root / "A.slot", root / "B.slot"]
        self.key = key
        self.lib = library()

    def read(self, i):
        try:
            with self.paths[i].open("rb") as f:
                data = f.read(SIZE + 1)
        except FileNotFoundError:
            return EMPTY
        return data if len(data) == SIZE else EMPTY

    def choose(self, confirmed=False):
        slots = [self.read(i) for i in range(2)]
        i = self.lib.ab_choose(*slots, SIZE, self.key, confirmed)
        return (i, slots[i] if i >= 0 else None)

    def install(self, image, initial=False):
        if len(image) > END or not self.lib.ab_verify(image, len(image), self.key):
            raise ValueError("invalid VITA image or signature")
        active, old = self.choose(True)
        if initial:
            if any(p.exists() for p in self.paths):
                raise ValueError("initialization requires empty slots")
            target = 0
        else:
            if active < 0:
                raise ValueError("no confirmed kernel")
            if version(image) <= version(old):
                raise ValueError("release must exceed confirmed version")
            if self.choose()[0] != active:
                raise ValueError("pending trial already present")
            target = 1 - active
        markers = ZERO * 3 if initial else ZERO + EMPTY[:2*PAGE]
        slot = image.ljust(END, b"\xff") + markers
        save(self.paths[target], slot, replace=not initial)
        if self.choose() != (target, slot):
            raise OSError("slot readback failed")

    def boot(self, load):
        active, _ = self.choose(True)
        target, slot = self.choose()
        if target < 0:
            raise ValueError("no verified kernel: use USB recovery")
        print(f"Boot {'AB'[target]} release {version(slot)}", flush=True)
        if target != active:
            trial = slot[:END+PAGE] + ZERO + EMPTY[:PAGE]
            save(self.paths[target], trial, replace=True)
            if self.read(target) != trial:
                raise OSError("trial readback failed")
        # Only a successful USB handshake AND PiOS USB done, BT=1 qualify.
        load(payload(slot))
        if target != active:
            if self.read(target) != trial:
                raise OSError("trial changed during boot")
            save(self.paths[target], trial[:-PAGE] + ZERO, replace=True)
            if self.choose(True)[0] != target:
                raise OSError("confirmation failed")


@contextmanager
def locked(root, public):
    root.mkdir(mode=0o700, parents=True, exist_ok=True)
    with (root / ".lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        yield Slots(root, bounded(public, 32))


def pan_options(host):
    if not host or host.startswith("-") or any(c in host for c in ":/ \n"):
        raise ValueError("use an SSH host alias")
    return ["-oStrictHostKeyChecking=yes", "-oBatchMode=yes", host]


def send_pan(host, image):
    """Stage on SD, verify on the handset. Never replace an existing inbox."""
    options = pan_options(host)
    name = "p" + secrets.token_hex(3)
    with tempfile.TemporaryDirectory() as folder:
        save(Path(folder)/name, image)
        subprocess.run(["sftp", "-b", "-", *options], cwd=folder, check=True,
                       input=f"put {name} /sd/{name}\n".encode(), timeout=180)
    # PiOS mv rejects an existing destination. Leave partial uploads for
    # inspection on failure, never change boot selection on a failed check.
    subprocess.run(["ssh", *options, f"mv /sd/{name} /sd/update.pab"],
                   check=True, timeout=30)
    subprocess.run(["ssh", *options, "/sd/abverify"], check=True, timeout=180)


def fetch_pan(host):
    # Fixed path and batch, strict OpenSSH host authentication. Bound the
    # downloaded signed bundle even if the sender misreports its length.
    import resource
    def limit():
        resource.setrlimit(resource.RLIMIT_FSIZE, (END, END))
    with tempfile.TemporaryDirectory() as folder:
        subprocess.run(["sftp", "-b", "-", *pan_options(host)], cwd=folder, check=True,
                       input=b"get /sd/update.pab update.pab\n", timeout=180,
                       preexec_fn=limit)
        return bounded(Path(folder)/"update.pab", END)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="op", required=True)
    p = sub.add_parser("keygen")
    p.add_argument("seed", type=Path)
    p.add_argument("public", type=Path)
    p = sub.add_parser("sign")
    p.add_argument("seed", type=Path)
    p.add_argument("release", type=release_id)
    p.add_argument("kernel", type=Path)
    p.add_argument("output", type=Path)
    p = sub.add_parser("push-pan")
    p.add_argument("host")
    p.add_argument("image", type=Path)
    for op in ("init", "install", "pull-pan", "status"):
        p = sub.add_parser(op)
        p.add_argument("root", type=Path)
        p.add_argument("public", type=Path)
        if op == "pull-pan":
            p.add_argument("host")
        elif op != "status":
            p.add_argument("image", type=Path)
    args = parser.parse_args()
    if args.op == "keygen":
        seed = secrets.token_bytes(32)
        save(args.seed, seed)
        save(args.public, keys(seed)[1])
    elif args.op == "push-pan":
        send_pan(args.host, bounded(args.image, END))
    elif args.op == "sign":
        save(args.output, sign(bounded(args.kernel, END-START), args.release,
                               bounded(args.seed, 32)))
    else:
        image = fetch_pan(args.host) if args.op == "pull-pan" else None
        with locked(args.root, args.public) as slots:
            if args.op != "status":
                slots.install(image or bounded(args.image, END), args.op == "init")
            for confirmed, name in ((True, "confirmed"), (False, "next")):
                i, slot = slots.choose(confirmed)
                print(name, "recovery" if i < 0 else f"{'AB'[i]} release {version(slot)}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error))
