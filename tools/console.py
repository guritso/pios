#!/usr/bin/env python3
"""PiOS terminal client. Each query runs in the remote shell."""

import socket
import sys
import time
from pathlib import Path

import views
from emu_socket import ADDRESS, same_user


def query(control, line):
    if not line.isascii() or not line.isprintable() or len(line) > 111:
        raise ValueError("Use up to 111 printable ASCII characters")
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as s:
        s.settimeout(12)
        s.connect(str(control))
        if not same_user(s):
            raise OSError("Unexpected user")
        s.sendall(line.encode())
        result = s.recv(256)
        if not result:
            raise OSError("No response")
        if result.startswith(b"ENOTCONN: Bluetooth offline"):
            raise ConnectionError("Bluetooth offline")
        return result.decode().removesuffix("\n")


def run(control, line, once):
    screen = False
    has_cpu = line == "top" and "cpu" in query(control, "help").split()
    sent = received = 0
    try:
        while True:
            start = time.monotonic()
            result = query(control, line)
            if line == "lsblk" and result.startswith("NAME SIZE MOUNT"):
                result = views.lsblk(result, query(control, "mount"))
            if line == "top" and result.startswith("top "):
                cpu = query(control, "cpu") if has_cpu else ""
                result = views.top(
                    result, query(control, "procs"), query(control, "ps"), cpu
                )
            if once:
                print(result)
                return
            if line in ("df", "df -h") and result.startswith("SD scan "):
                if sys.stderr.isatty():
                    print("\r\033[K" + result, end="", file=sys.stderr, flush=True)
                time.sleep(0.5)
                continue
            if line in ("df", "df -h") and sys.stderr.isatty():
                print("\r\033[K", end="", file=sys.stderr, flush=True)
            if line == "top" and result.startswith("top "):
                if sys.stdout.isatty():
                    if not screen:
                        print("\033[?1049h\033[?25l", end="")
                        screen = True
                    print("\033[H\033[2J", end="")
                print(result, flush=True)
            elif (
                line == "ping" or line.startswith("ping ")
            ) and result == "queued: ping status":
                sent += 1
                while True:
                    time.sleep(0.2)
                    status = query(control, "ping status")
                    if status != "pending":
                        break
                    if time.monotonic() - start > 32:
                        raise TimeoutError("ping timed out")
                received += status.startswith(("gateway pong", "Linux ICMP: OK "))
                print(f"[{sent}] {status}", flush=True)
            elif result == "EBUSY" and sent:
                pass
            else:
                print(result)
                return
            time.sleep(max(0, start + 1 - time.monotonic()))
    finally:
        if screen:
            print("\033[?25h\033[?1049l", end="", flush=True)
        if sent:
            print(f"\n{sent} requests sent, {received} replies received")


def terminal(control):
    import readline

    choices = []

    def complete(text, state):
        if state == 0:
            choices.clear()
            if readline.get_begidx() == 0:
                names = (
                    query(control, "help").replace("stop/start", "stop start").split()
                )
                choices.extend(
                    n + " "
                    for n in names + ["help", "exit", "logs"]
                    if n.isalpha() and n.islower() and n.startswith(text)
                )
            else:
                folder, _, prefix = text.rpartition("/")
                path = folder + "/" if "/" in text else ""
                for name in query(control, "ls " + (path or ".")).splitlines():
                    if name.startswith(prefix) and not name.startswith(("[", "(")):
                        choices.append(path + name)
        return choices[state] if state < len(choices) else None

    readline.set_completer_delims(" ")
    readline.set_completer(complete)
    readline.parse_and_bind("tab: complete")


def main(args):
    control = Path.home() / ".local/state/pios/console.sock"
    if args[:1] == ["--emu"]:
        control, args = ADDRESS, args[1:]
    once = args[:1] == ["--once"]
    if once:
        args = args[1:]
    interactive = not args and sys.stdin.isatty()
    if interactive:
        terminal(control)
    while True:
        try:
            line = (
                " ".join(args)
                if args
                else input(
                    "vita:" + query(control, "pwd") + "$ " if interactive else ""
                )
            )
            if line == "exit":
                return
            if line.strip():
                run(control, line.strip(), once)
            if args:
                return
        except KeyboardInterrupt:
            if args:
                return 130
            print()
        except EOFError:
            return
        except ValueError as exc:
            if not interactive:
                raise SystemExit(str(exc)) from exc
            print(exc, file=sys.stderr)
        except OSError as exc:
            raise SystemExit(f"PiOS: {exc}") from exc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
