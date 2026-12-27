"""Persistent USB RAM loader. Never touch a device already present at startup."""
import argparse
import os
import selectors
import signal
import subprocess
import sys
import time
from pathlib import Path

from boot import device_id, devices


class Gate:
    """Arm after a stable absence; retry early failures on the same USB node."""

    def __init__(self, cooldown=1., max_attempts=3, debounce=.7):
        self.cooldown, self.max_attempts, self.debounce = cooldown, max_attempts, debounce
        self.absent = None
        self.armed, self.retry = False, False
        self.identity, self.attempts, self.next_try = None, 0, 0.

    def notify(self, code, now):
        self.retry = code == 75 and self.attempts < self.max_attempts
        self.next_try = now + self.cooldown * self.attempts

    def observe(self, nodes, now):
        if not nodes:
            if self.absent is None:
                self.absent = now
            if now - self.absent >= self.debounce:
                self.armed, self.retry, self.attempts = True, False, 0
            return None
        self.absent = None
        if len(nodes) != 1:
            return None
        identity = nodes[0]
        if self.armed:
            self.armed, self.retry = False, False
            self.identity, self.attempts = identity, 1
            return identity
        if self.retry and identity == self.identity and now >= self.next_try:
            self.retry = False
            self.attempts += 1
            return identity
        return None


def usb_identities():
    try:
        return tuple(device_id(node) for node in devices())
    except OSError:
        return ("enumerating", "enumerating")


def stop(proc):
    if not proc or proc.poll() is not None:
        return
    try:
        os.killpg(proc.pid, signal.SIGTERM)
        proc.wait(timeout=3)
    except ProcessLookupError:
        pass
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, signal.SIGKILL)
        proc.wait()


def loop(args):
    gate = Gate()
    child, loaded, pending = None, False, b""
    print("USB watcher ready. Power off, then plug in holding 1.", flush=True)
    with selectors.DefaultSelector() as sel:
        try:
            while True:
                if child:
                    for key, _ in sel.select(.20):
                        chunk = os.read(key.fd, 4096)
                        if not chunk:
                            sel.unregister(key.fileobj)
                        else:
                            pending += chunk
                            while b"\n" in pending:
                                line, pending = pending.split(b"\n", 1)
                                print(line.decode(errors="replace"), flush=True)
                                if line == b"PiOS USB boot confirmed":
                                    loaded = True
                    if child.poll() is not None:
                        # If stdout is still registered, drain the last bytes.
                        # This keeps the decisive error in the journal.
                        if sel.get_map():
                            continue
                        if pending:
                            print(pending.decode(errors="replace"), flush=True)
                        code = child.returncode
                        child.stdout.close()
                        child, loaded, pending = None, False, b""
                        gate.notify(code, time.monotonic())
                        if gate.retry:
                            print("Retrying USB handshake on this attachment", flush=True)
                        else:
                            print("Waiting for the next USB attachment", flush=True)
                else:
                    time.sleep(.20)

                # Ignore the USB re-enumeration during a successful upload.
                # When the bridge is running, continue watching for the next boot.
                if child and not loaded:
                    continue
                identity = gate.observe(usb_identities(), time.monotonic())
                if identity is None:
                    continue
                if child:
                    stop(child)
                    if sel.get_map():
                        sel.unregister(child.stdout)
                    child.stdout.close()
                    child, loaded, pending = None, False, b""
                if not args.ab and not args.image.is_file():
                    print(f"Queue file missing: {args.image}; waiting for next attachment", flush=True)
                    continue
                print(f"USB attempt {gate.attempts}/{gate.max_attempts}: {identity}", flush=True)
                child = subprocess.Popen(
                    [sys.executable, "-u", "-B", str(Path(__file__).with_name("boot.py")),
                     str(args.fphelper), "--backup", str(args.backup), "--bin", str(args.bin),
                     "--connected", identity,
                     *(["--ab", *map(str, args.ab)] if args.ab else
                       ["--image", str(args.image)])],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True,
                )
                sel.register(child.stdout, selectors.EVENT_READ)
        finally:
            stop(child)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("fphelper", type=Path)
    parser.add_argument("--backup", type=Path, required=True)
    parser.add_argument("--bin", type=Path, required=True)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--image", type=Path)
    source.add_argument("--ab", type=Path, nargs=2, metavar=("SLOTS", "PUBLIC_KEY"))
    loop(parser.parse_args())


if __name__ == "__main__":
    main()
