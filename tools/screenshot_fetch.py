#!/usr/bin/env python3
"""Fetch PiOS screenshots using an ordinary authenticated OpenSSH shell."""

import argparse
import base64
import binascii
import os
from pathlib import Path
import re
import selectors
import subprocess
import sys
import tempfile
import time
import zlib

# Never put arbitrary remote output back into the PTY as a command. Standard
# named/numeric homes, root and the historical directory are supported.
COMPONENT = r"[A-Za-z0-9_-][A-Za-z0-9_.-]*"
PREFIX = rf"(?:/(?:root|home/{COMPONENT})(?:/{COMPONENT})*/Pictures/Screenshots/|/sd/pictures/screenshot/)"
FILENAME = r"shot-[0-9a-f]{8}-[0-9]{3}\.png"
REMOTE_PATH = re.compile(PREFIX + FILENAME + r"\Z", re.ASCII)
SAVED = re.compile(rb"Saved (" + (PREFIX + FILENAME).encode() + rb")\Z")
BEGIN = re.compile(rb"PIOS-PNG BEGIN ([0-9]{1,6})\Z")
END = re.compile(rb"PIOS-PNG END ([0-9a-f]{8})\Z")
PNG = b"\x89PNG\r\n\x1a\n"
MAX_BYTES = 128 * 1024


class RemoteError(Exception):
    pass


def is_shell_prompt(buf):
    """Match complete PiOS PTY prompts, including the optional failed-status dollar."""
    return buf.endswith((b" $ ", b" # ", b" \x1b[31m$\x1b[0m "))


def fetch(destination, path, port=None, config=None, timeout=180, *, ssh_options=()):
    if path and not REMOTE_PATH.fullmatch(path):
        raise RemoteError("expected a screenshot path reported by PiOS")
    command = ["ssh", *ssh_options, "-tt"]
    if config is not None:
        command += ["-F", str(config)]
    if port is not None:
        command += ["-p", str(port)]
    command += ["--", destination]
    # Do not supply an SSH exec command. The PiOS server handles PTY/shell
    # requests; OpenSSH's normal credential prompts retain its own /dev/tty.
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          bufsize=0) as ssh, selectors.DefaultSelector() as selector:
        selector.register(ssh.stdout, selectors.EVENT_READ)
        deadline = time.monotonic() + timeout
        pending = bytearray()
        image = bytearray()
        size = None
        recent = []
        queued = f"screenshot --base64 {path}" if path else "screenshot"

        def send(line):
            try:
                ssh.stdin.write(line.encode("ascii") + b"\r")
                ssh.stdin.flush()
            except BrokenPipeError as exc:
                raise RemoteError("SSH closed before PiOS accepted the command") from exc

        try:
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0 or not selector.select(remaining):
                    snippet = " | ".join(recent[-3:])
                    raise RemoteError(f"timed out waiting for the screenshot. {snippet}".strip())
                data = os.read(ssh.stdout.fileno(), 4096)
                if not data:
                    snippet = " | ".join(recent[-3:])
                    raise RemoteError(f"SSH ended before the screenshot transfer. {snippet}".strip())
                pending.extend(data)
                if len(pending) > 8192:
                    raise RemoteError("unexpected output from the remote shell")
                while (eol := pending.find(b"\n")) >= 0:
                    line = bytes(pending[:eol]).removesuffix(b"\r")
                    del pending[:eol + 1]
                    if not path and (match := SAVED.fullmatch(line)):
                        path = match[1].decode("ascii")
                        queued = f"screenshot --base64 {path}"
                    elif size is None and (match := BEGIN.fullmatch(line)):
                        size = int(match[1])
                        if not path or not 8 <= size <= MAX_BYTES:
                            raise RemoteError("invalid screenshot transfer size")
                    elif size is not None:
                        if match := END.fullmatch(line):
                            if len(image) != size or (zlib.crc32(image) & 0xffffffff) != int(match[1], 16):
                                raise RemoteError("incomplete screenshot or checksum mismatch")
                            if not image.startswith(PNG):
                                raise RemoteError("the transferred file is not a PNG")
                            return path, bytes(image)
                        try:
                            block = base64.b64decode(line, validate=True)
                        except binascii.Error as exc:
                            raise RemoteError("invalid Base64 in the screenshot transfer") from exc
                        if not block or len(block) > 48 or len(image) + len(block) > size:
                            raise RemoteError("invalid screenshot data length")
                        image.extend(block)
                    elif line.strip():
                        diag = line[-240:].decode(errors="replace")
                        recent = (recent + [diag])[-8:]
                        if re.fullmatch(rb"(?:screenshot: .+|E[A-Z0-9]+|.*command not found.*)", line):
                            raise RemoteError(diag)
                # Do not send before the attached shell is ready, or while
                # the previous foreground command still owns the PTY.
                if is_shell_prompt(pending):
                    if queued:
                        send(queued)
                        queued = None
                        pending.clear()
                    elif size is None:
                        snippet = " | ".join(recent[-3:])
                        raise RemoteError(f"PiOS returned without the screenshot. {snippet}".strip())
        finally:
            if ssh.poll() is None:
                try:
                    send("exit")
                    ssh.stdin.close()
                    ssh.wait(timeout=2)
                except (RemoteError, subprocess.TimeoutExpired, OSError):
                    ssh.terminate()
                    try:
                        ssh.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        ssh.kill()
                        ssh.wait()


def save_exclusive(path, contents):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".pios-screenshot-", delete=False) as out:
            temporary = out.name
            out.write(contents)
        os.link(temporary, path)
    finally:
        if temporary:
            os.unlink(temporary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", help="SSH destination, for example root@vita")
    parser.add_argument("path", nargs="?", help="existing screenshot path; omit to take a fresh screenshot")
    parser.add_argument("-p", "--port", type=int)
    parser.add_argument("-F", "--ssh-config", type=Path, help="OpenSSH configuration file")
    parser.add_argument("-o", "--output", type=Path, help="local PNG filename (never overwritten)")
    args = parser.parse_args()
    if not args.destination or args.destination.startswith("-") or any(
        ord(c) < 33 or ord(c) == 127 for c in args.destination
    ):
        parser.error("invalid SSH destination")
    if args.port is not None and not 1 <= args.port <= 65535:
        parser.error("invalid SSH port")
    if args.path and not REMOTE_PATH.fullmatch(args.path):
        parser.error("expected a screenshot path reported by PiOS")
    if args.output and args.output.exists():
        parser.error(f"output already exists: {args.output}")
    try:
        remote, data = fetch(args.destination, args.path, args.port, args.ssh_config)
        local = args.output or Path(remote.rsplit("/", 1)[1])
        save_exclusive(local, data)
        print(f"Saved {local}")
    except (RemoteError, OSError) as exc:
        print(f"screenshot_fetch: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
