#!/usr/bin/env python3
"""Receive PiOS keypad shortcuts on a trusted Arch desktop over Bluetooth PAN/SSH."""

import argparse
import contextlib
import os
from pathlib import Path
import re
import selectors
import shutil
import subprocess
import sys
import time

import screenshot_fetch

MASK = 0xffffffff
RING = 16
ACTIONS = {"shot", "play-pause", "previous", "next", "volume-up", "volume-down"}
MPRIS = {"play-pause": "PlayPause", "previous": "Previous", "next": "Next"}
SNAPSHOT = b"cat /proc/console-actions\r"


def snapshot(body):
    """Read the v1 trailing snapshot, ignoring the terminal's command echo."""
    lines = body.replace(b"\r\n", b"\n").split(b"\n")
    # Data before the header includes the echoed command. The last partial
    # line is the shell prompt. Do not interpret either as an action.
    header = next((i for i, line in enumerate(lines[:-1])
                   if re.fullmatch(rb"v1 [0-9]{1,10}", line)), None)
    if header is None:
        raise ValueError("No /proc/console-actions v1 snapshot; check the Vita build")
    head = int(lines[header][3:])
    records = lines[header + 1:-1]
    # The interactive sh adds a separate newline after the foreground job.
    while records and not records[-1]:
        records.pop()
    if head > MASK or len(records) > RING:
        raise ValueError("Invalid console-actions header or record count")
    verbs = []
    for i, line in enumerate(records):
        m = re.fullmatch(rb"([0-9]{1,10}) ([a-z][a-z0-9-]{0,23})", line)
        seq = (head - len(records) + 1 + i) & MASK
        if not m or int(m[1]) != seq:
            raise ValueError("Invalid console-actions record sequence")
        verbs.append(m[2].decode("ascii"))
    return head, verbs


def advance(previous, head, verbs):
    """Skip preexisting, overwritten or reset sequences; never replay a burst."""
    if previous is None:
        return []
    count = (head - previous) & MASK
    if not count:
        return []
    if count > len(verbs):
        print("Console action history changed or overflowed; resynchronized", file=sys.stderr)
        return []
    return [v for v in verbs[-count:] if v in ACTIONS]


def prompt(proc, selector, timeout=30):
    response = bytearray()
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if not selector.select(max(0, end - time.monotonic())):
            break
        block = os.read(proc.stdout.fileno(), 4096)
        if not block:
            raise ConnectionError("SSH session ended")
        response.extend(block)
        if len(response) > 32768:
            raise ValueError("Unexpectedly large SSH console reply")
        if screenshot_fetch.is_shell_prompt(response):
            return bytes(response)
    raise ConnectionError("Timed out waiting for the PiOS shell")


@contextlib.contextmanager
def session(options, destination):
    args = ["ssh", *options, "-tt", "--", destination]
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          bufsize=0) as proc, selectors.DefaultSelector() as selector:
        selector.register(proc.stdout, selectors.EVENT_READ)
        try:
            prompt(proc, selector)
            yield proc, selector
        finally:
            if proc.poll() is None:
                try:
                    proc.stdin.write(b"exit\r")
                    proc.stdin.close()
                    proc.wait(timeout=2)
                except (OSError, subprocess.TimeoutExpired):
                    proc.terminate()
                    try:
                        proc.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        proc.kill()


def observe(args, options):
    # Do not multiplex independent channels through PiOS's one-channel-per-
    # transport server. One PTY remains open for polling; screenshots alone
    # use an additional, short-lived authenticated session.
    with session(options, args.destination) as (proc, selector):
        previous = None
        while True:
            proc.stdin.write(SNAPSHOT)
            head, verb_list = snapshot(prompt(proc, selector))
            pending = advance(previous, head, verb_list)
            if previous is None:
                print("Listening for new Vita shortcuts. Ctrl+C to stop.", flush=True)
            previous = head
            for action in pending:
                try:
                    if action == "shot":
                        remote, data = screenshot_fetch.fetch(
                            args.destination, None, ssh_options=options)
                        args.output.mkdir(mode=0o700, parents=True, exist_ok=True)
                        local = args.output / Path(remote).name
                        screenshot_fetch.save_exclusive(local, data)
                        print(f"Saved {local}", flush=True)
                    else:
                        media(action)
                except (OSError, ValueError, subprocess.SubprocessError,
                        screenshot_fetch.RemoteError) as e:
                    print(f"{action}: {e}", file=sys.stderr)
            time.sleep(args.interval)


def media(action):
    if action in ("volume-up", "volume-down"):
        if not shutil.which("wpctl"):
            raise FileNotFoundError("wpctl is needed for PipeWire volume control")
        amount = "5%+" if action == "volume-up" else "5%-"
        command = ["wpctl", "set-volume", "--limit", "1", "@DEFAULT_AUDIO_SINK@", amount]
    elif action in MPRIS:
        if shutil.which("playerctl"):
            command = ["playerctl", action]
        else:
            # Fixed MPRIS methods only. The service name comes from the local
            # D-Bus, not from the remote handset or its snapshot text.
            if not shutil.which("busctl"):
                raise FileNotFoundError("install playerctl or use a desktop with busctl")
            ls = subprocess.run(["busctl", "--user", "--no-legend", "--no-pager", "list"],
                                check=True, capture_output=True, timeout=3).stdout
            players = sorted(fields[0] for line in ls.splitlines() if (fields := line.split())
                             and re.fullmatch(rb"org\.mpris\.MediaPlayer2\.[\w.-]+", fields[0]))
            if not players:
                raise ValueError("no media player available on the desktop")
            command = ["busctl", "--user", "call", players[0].decode("ascii"),
                       "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", MPRIS[action]]
    else:
        raise ValueError("unknown media action")
    subprocess.run(command, check=True, timeout=5, stdin=subprocess.DEVNULL)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", help="trusted SSH host alias or root@VITA_IP")
    parser.add_argument("-i", "--identity", type=Path, help="existing SSH identity file")
    parser.add_argument("-F", "--ssh-config", type=Path, help="OpenSSH config for this Vita")
    parser.add_argument("-p", "--port", type=int)
    parser.add_argument("-o", "--output", type=Path,
                        default=Path.home() / "Pictures/pios-screen",
                        help="local PNG directory (default: ~/Pictures/pios-screen)")
    parser.add_argument("--interval", type=float, default=1.0,
                        help="seconds between event snapshots (default: 1)")
    args = parser.parse_args()
    if not args.destination or args.destination.startswith("-") or any(
        ord(c) < 33 or ord(c) == 127 for c in args.destination
    ):
        parser.error("invalid destination")
    if args.port is not None and not 1 <= args.port <= 65535:
        parser.error("invalid port")
    if not 0.1 <= args.interval <= 60:
        parser.error("interval must be between 0.1 and 60 seconds")
    options = ["-o", "StrictHostKeyChecking=yes", "-o", "BatchMode=yes",
               "-o", "ForwardAgent=no", "-o", "ForwardX11=no", "-o", "ClearAllForwardings=yes",
               "-o", "ControlPath=none", "-o", "ConnectTimeout=8", "-o", "EscapeChar=none"]
    if args.identity is not None:
        options += ["-o", "IdentitiesOnly=yes", "-i", str(args.identity)]
    if args.ssh_config is not None:
        options += ["-F", str(args.ssh_config)]
    if args.port is not None:
        options += ["-p", str(args.port)]
    try:
        observe(args, options)
    except KeyboardInterrupt:
        return 0
    except (OSError, ValueError, subprocess.SubprocessError) as e:
        print(f"console-companion: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
