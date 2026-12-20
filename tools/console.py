#!/usr/bin/env python3
"""PiOS terminal client. A private shell and tty for each live link."""

import errno
import os
import re
import select
import shutil
import signal
import socket
import sys
import termios
from contextlib import ExitStack, contextmanager, nullcontext
import time
from pathlib import Path

import views
from emu_socket import ADDRESS
from term_sessions import CLOSE, OPEN, OPENED, same_user
from tty_wire import foreground_id, foreground_output, pending_status


def exchange(sock, data):
    sock.sendall(data)
    packet = sock.recv(256)
    if not packet:
        raise ConnectionError("terminal disconnected")
    result = packet.decode().removesuffix("\n")
    if result.startswith("ENOTCONN:"):
        raise ConnectionError(result)
    return result


@contextmanager
def session_at(address, require_private=False):
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as sock:
        sock.settimeout(12)
        sock.connect(str(address))
        if not same_user(sock):
            raise OSError("unexpected bridge user")
        opened = exchange(sock, OPEN)
        if not OPENED.fullmatch(opened):
            if opened == "EINVAL":
                if require_private:
                    raise OSError("per-tab terminals require an updated bridge and PiOS image")
                # The reserved, printable probe is rejected locally by older
                # bridges. Old images remain usable during this upgrade.
                sock.close()
                print("PiOS: old bridge or image; using the shared terminal until both "
                      "are updated (tabs are not isolated).", file=sys.stderr)
                yield address
                return
            raise OSError("cannot allocate an ARM terminal: " + opened)
        disconnected = False
        try:
            yield sock
        except OSError as exc:
            disconnected = connection_lost(exc)
            raise
        finally:
            if not disconnected:
                try:
                    exchange(sock, CLOSE)
                except OSError:
                    pass  # EOF or loss of the authenticated link also releases this tty.


def query(control, line):
    if not line.isascii() or not line.isprintable() or len(line) > 111:
        raise ValueError("Use up to 111 printable ASCII characters")
    if isinstance(control, socket.socket):
        # Complete this single request/reply before delivering Ctrl+C. Otherwise
        # a canceled recv could be mistaken for the reply to the next command.
        oldmask = signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGINT})
        result = None
        try:
            result = exchange(control, line.encode())
        finally:
            try:
                signal.pthread_sigmask(signal.SIG_SETMASK, oldmask)
            except KeyboardInterrupt:
                ticket = foreground_id(result) if result else None
                if ticket:
                    exchange(control, ("@intr " + ticket).encode())
                raise
        return result
    # Explicit legacy client: the old shared terminal is still wire-compatible.
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as sock:
        sock.settimeout(12)
        sock.connect(str(control))
        if not same_user(sock):
            raise OSError("unexpected bridge user")
        return exchange(sock, line.encode())

BUSY = "EBUSY: foreground"


def monitor_log(event, detail):
    """Bounded host diagnostics; never record terminal commands or replies."""
    directory = Path(os.environ.get("XDG_STATE_HOME") or Path.home() / ".local/state") / "pios/log"
    path = directory / "console.log"
    fd = None
    try:
        directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        if path.stat().st_size >= 128 * 1024:
            path.replace(path.with_suffix(".log.1"))
    except OSError:
        pass
    try:
        flags = os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_NOFOLLOW
        fd = os.open(path, flags, 0o600)
        line = f"{time.strftime('%Y-%m-%d %H:%M:%S')} pid={os.getpid()} top {event} {detail}\n"
        os.write(fd, line.encode("ascii"))
    except OSError:
        pass
    finally:
        if fd is not None:
            os.close(fd)


class MonitorBusy(Exception):
    """The shared remote tty is serving a foreground job."""


class MonitorSampleError(ValueError):
    """A monitor probe returned an invalid or oversized reply."""


def monitor_query(control, line):
    reply = query(control, line)
    ticket = foreground_id(reply)
    if ticket:
        output = bytearray()
        try:
            deadline = time.monotonic() + 12
            while True:
                reply = query(control, "@wait " + ticket)
                status = pending_status(reply)
                # @wait consumes output. Progress messages are not stdout.
                if status is None:
                    ticket = None
                    output.extend(foreground_output(reply).encode())
                elif status.startswith("\x1elog "):
                    output.extend(status[5:].encode())
                elif status.startswith("\x1ehex "):
                    try:
                        output.extend(bytes.fromhex(status[5:]))
                    except ValueError:
                        raise MonitorSampleError("invalid-encoding") from None
                else:
                    if time.monotonic() >= deadline:
                        raise TimeoutError("monitor sample timed out")
                    time.sleep(0.02)
                    continue
                if len(output) > 65536:
                    raise MonitorSampleError("reply-too-large")
                if ticket is None:
                    reply = output.decode()
                    break
                if time.monotonic() >= deadline:
                    raise TimeoutError("monitor sample timed out")
        finally:
            if ticket:
                try:
                    query(control, "@intr " + ticket)
                except OSError:
                    pass  # Preserve the original failure when the link is gone.
    if reply == BUSY:
        raise MonitorBusy
    return reply


_ARROWS = {
    b"\x1b[A": -1, b"\x1bOA": -1,
    b"\x1b[B": 1, b"\x1bOB": 1,
}
_SGR = re.compile(r"(\x1b\[[0-9;]*m)")


def _fit(line, width):
    """PiOS monitor text is ASCII; host-generated SGR occupies no columns."""
    if "\x1b" not in line:
        return line[:width]
    parts = _SGR.split(line)
    for i in range(0, len(parts), 2):
        parts[i] = parts[i][:width]
        width -= len(parts[i])
    return "".join(parts)


class Fullscreen:
    """One scroll position and input decoder per foreground view, never per TTY."""

    def __init__(self, input_fd=None):
        self.input_fd = input_fd
        self.lines = []
        self.target = 0
        self.pending = b""
        self.exit_reason = "quit-key"

    def layout(self):
        cols, height = shutil.get_terminal_size()
        height = max(1, height)
        hint = self.input_fd is not None and len(self.lines) > height and height > 1
        rows = height - int(hint)
        last = max(0, len(self.lines) - rows)
        return max(1, cols), rows, min(self.target, last), last, hint

    def draw(self):
        width, rows, first, _, hint = self.layout()
        lines = [_fit(line, width) for line in self.lines[first:first + rows]]
        if hint:
            lines.append(f"{first + 1}-{first + rows}/{len(self.lines)}  Up/Down  q: back"[:width])
        # No final newline: writing the bottom row must not scroll the page.
        print("\033[H\033[2J" + "\r\n".join(lines), end="", flush=True)

    def keys(self, data):
        data = self.pending + data
        before = self.target
        while data:
            key = next((k for k in _ARROWS if data.startswith(k)), None)
            if key:
                _, _, first, last, _ = self.layout()
                self.target = max(0, min(last, first + _ARROWS[key]))
                data = data[len(key):]
            elif any(k.startswith(data) for k in _ARROWS):
                break  # ESC, '[' and 'B' can arrive in separate reads.
            elif data[0] in (ord("q"), 4):
                self.exit_reason = "quit-key" if data[0] == ord("q") else "ctrl-d"
                return False
            else:
                data = data[1:]
        self.pending = data
        if before != self.target:
            self.draw()
        return True

    def wait(self, until):
        while True:
            # A slow Bluetooth sample can already exceed one second. Even then
            # drain available keys before requesting the next sample.
            delay = max(0, until - time.monotonic())
            if self.input_fd is None:
                time.sleep(delay)
                break
            if not select.select([self.input_fd], [], [], delay)[0]:
                break
            data = os.read(self.input_fd, 128)
            if not data:
                self.exit_reason = "input-eof"
                return False
            if not self.keys(data):
                return False
            if time.monotonic() >= until:
                break
        return True


@contextmanager
def fullscreen():
    fd = sys.stdin.fileno() if sys.stdin.isatty() else None
    with ExitStack() as restore:
        if fd is not None:
            old = termios.tcgetattr(fd)
            raw = old.copy()
            raw[6] = old[6].copy()
            raw[3] &= ~(termios.ICANON | termios.ECHO)
            raw[6][termios.VMIN], raw[6][termios.VTIME] = 1, 0
            # Keep signals enabled: the shell already handles Ctrl+C.
            restore.callback(termios.tcsetattr, fd, termios.TCSANOW, old)
            termios.tcsetattr(fd, termios.TCSANOW, raw)
        restore.callback(print, "\033[?25h\033[?1049l", end="", flush=True)
        print("\033[?1049h\033[?25l", end="", flush=True)
        yield Fullscreen(fd)


def run_top(control, once):
    """Observe the shared tty. Only a complete set of samples replaces a frame."""
    last_frame = ""
    has_cpu = None
    paged_cpu = None
    previous_cpu = {}
    paused = None
    screen = None
    phase = "setup"

    def sample(command):
        nonlocal phase
        phase = command.split()[0]  # Only fixed monitor probes, never argv.
        return monitor_query(control, command)

    with ExitStack() as restore:
        while True:
            start = time.monotonic()
            try:
                if has_cpu is None:
                    has_cpu = "cpu" in command_names(control, read=lambda _, cmd: sample(cmd))
                raw = sample("top")
                if not raw.startswith("top "):
                    code = raw.split(None, 1)[0].rstrip(":") if raw.strip() else ""
                    known = {"EAGAIN", "EBUSY", "EINVAL", "EIO", "ENOENT", "ENOMEM",
                             "ENOSPC", "ENOSYS", "ESRCH", "EINTR", "ETIMEDOUT"}
                    raise MonitorSampleError(code if code in known else "invalid-reply")
                cpu = sample("cpu") if has_cpu else ""
                procs, partial = views.process_table(sample)
                tasks = sample("ps")
                counters = None
                if cpu.startswith(("CPU sampling", "CPU proc ")):
                    if paged_cpu is not False:
                        current_cpu = views.cpu_counters(sample)
                        paged_cpu = current_cpu is not None
                        if paged_cpu:
                            counters = views.counter_usage(previous_cpu, current_cpu)
                            previous_cpu = current_cpu
                frame = views.top(raw, procs, tasks, cpu, partial=partial, counters=counters)
                last_frame = frame
                if paused and paused != "busy":
                    monitor_log("resumed", "sample-ok")
                paused = None
            except (MonitorBusy, MonitorSampleError) as exc:
                reason = "busy" if isinstance(exc, MonitorBusy) else str(exc)
                if reason != "busy" and paused != reason:
                    monitor_log("sample-failed", f"phase={phase} reason={reason}")
                if once:
                    if reason == "busy":
                        print(BUSY)
                        return
                    print(f"top: {reason}", file=sys.stderr)
                    return 1
                frame = None
                if paused != reason:
                    text = "remote terminal busy" if reason == "busy" else f"sample failed: {reason}"
                    frame = f"top paused: {text}"
                    if last_frame and sys.stdout.isatty():
                        frame += " (last sample below)\n" + last_frame
                paused = reason
            except OSError as exc:
                monitor_log("closed", f"phase={phase} error={type(exc).__name__} errno={exc.errno}")
                raise
            except UnicodeError:
                monitor_log("closed", f"phase={phase} error=decode")
                raise ConnectionError("invalid terminal encoding") from None

            if not once and sys.stdout.isatty():
                if screen is None:
                    screen = restore.enter_context(fullscreen())
                if frame is not None:
                    screen.lines = frame.splitlines()
                screen.draw()
                if not screen.wait(start + 1):
                    monitor_log("close", f"reason={screen.exit_reason}")
                    return
                continue
            if frame is not None:
                print(frame, flush=True)
            if once:
                return
            time.sleep(max(0, start + 1 - time.monotonic()))


def run(control, line, once):
    if line == "top":
        if not once:
            monitor_log("open", "remote")
        try:
            return run_top(control, once)
        except KeyboardInterrupt:
            if not once:
                monitor_log("close", "reason=ctrl-c")
            raise
    ping = line == "ping" or line.startswith("ping ")
    sent = received = 0
    ticket = None
    progress_seen = None
    progress_bucket = -2
    streamed = False
    suspend = False
    previous = None
    next_drain = 0

    def request_stop(*_):
        nonlocal suspend
        suspend = True
    try:
        while True:
            start = time.monotonic()
            result = query(control, line)
            ticket = foreground_id(result)
            if ticket:
                # The guest runs the owning app while the bridge pumps data.
                deadline = start + 910
                if sys.stdin.isatty() and previous is None:
                    previous = signal.signal(signal.SIGTSTP, request_stop)
                while True:
                    operation = "@stop " if suspend else "@wait "
                    suspend = False
                    result = query(control, operation + ticket)
                    status = pending_status(result)
                    if status is None:
                        result = foreground_output(result)
                        ticket = None
                        break
                    if isinstance(control, socket.socket) and time.monotonic() >= next_drain:
                        drain_output(control)
                        next_drain = time.monotonic() + 1
                    if not status:
                        deadline = time.monotonic() + 910
                    if status.startswith("\x1ehex "):
                        data = bytes.fromhex(status[5:])
                        sys.stdout.buffer.write(data)
                        sys.stdout.buffer.flush()
                        streamed = True
                        deadline = time.monotonic() + 910
                        continue
                    if status.startswith("\x1elog "):
                        streamed = True
                        print(status[5:], end="", flush=True)
                        deadline = time.monotonic() + 910
                    elif status and status != progress_seen:
                        summary = " | ".join(status.splitlines())
                        measured = re.search(r"(\d+)/(\d+) B", summary)
                        if measured and line.split()[:1] == ["speedtest"]:
                            elapsed = time.monotonic() - start
                            if elapsed > 0:
                                rate = int(int(measured[1]) / elapsed)
                                summary += f" | {rate} B/s | {elapsed:.1f}s"
                        if sys.stderr.isatty():
                            print("\r\033[K" + summary, end="", file=sys.stderr, flush=True)
                        else:
                            match = re.search(r"\(([0-9]+)%\)\Z", status)
                            bucket = int(match[1]) // 10 if match else -1
                            if bucket != progress_bucket:
                                print(summary, file=sys.stderr, flush=True)
                                progress_bucket = bucket
                        progress_seen = status
                    if time.monotonic() >= deadline:
                        raise TimeoutError("foreground command timed out")
                    if not status.startswith("\x1elog "):
                        time.sleep(0.2)
                if progress_seen is not None:
                    if sys.stderr.isatty():
                        print("\r\033[K", end="", file=sys.stderr, flush=True)
                    progress_seen = None
                    progress_bucket = -2
                if ping and not once:
                    sent += 1
                    received += result.startswith(("gateway pong", "Linux ICMP: OK "))
                    print(f"[{sent}] {result}", flush=True)
                    if result.startswith(("ENETDOWN", "ENOENT", "EINVAL")):
                        return
                    time.sleep(max(0, start + 1 - time.monotonic()))
                    continue
            if streamed:
                if result:
                    print(result, end="", flush=True)
                return
            if line == "lsblk" and result.startswith("NAME SIZE MOUNT"):
                result = views.lsblk(result, monitor_query(control, "mount"))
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
            print(result)
            return
    finally:
        if previous is not None:
            signal.signal(signal.SIGTSTP, previous)
        if progress_seen is not None and sys.stderr.isatty():
            print("\r\033[K", end="", file=sys.stderr, flush=True)
        if ticket:
            try:
                query(control, "@intr " + ticket)
            except OSError:
                pass
        if sent:
            print(f"\n{sent} requests sent, {received} replies received")


def command_names(control, *, read=None):
    read = monitor_query if read is None else read
    names, offset = [], 0
    result = read(control, "help")
    while result:
        page, _, cursor = result.partition("\n[offset ")
        names.extend(page.split())
        if not cursor.endswith("]") or not cursor[:-1].isdecimal() or int(cursor[:-1]) <= offset:
            break
        offset = int(cursor[:-1])
        result = read(control, "help " + str(offset))
    return names


def terminal(control):
    import readline

    choices = []

    def complete(text, state):
        if state == 0:
            choices.clear()
            if readline.get_begidx() == 0:
                choices.extend(n + " " for n in command_names(control) if n.startswith(text))
            else:
                folder, _, prefix = text.rpartition("/")
                path = folder + "/" if "/" in text else ""
                for name in monitor_query(control, "ls " + (path or ".")).splitlines():
                    if name.startswith(prefix) and not name.startswith(("[", "(")):
                        choices.append(path + name)
        return choices[state] if state < len(choices) else None

    readline.set_completer_delims(" ")
    readline.set_completer(complete)
    readline.parse_and_bind("tab: complete")


def command_line(args):
    # Keep the existing one-string interface while preserving separate CLI arguments.
    if len(args) == 1:
        return args[0]
    words = []
    for arg in args:
        if not arg or arg[0] in "\"'" or any(c.isspace() for c in arg):
            quote = '"' if '"' not in arg else "'"
            if quote in arg:
                raise ValueError("Arguments with spaces cannot contain both quote styles")
            arg = quote + arg + quote
        words.append(arg)
    return " ".join(words)


def connection_lost(exc):
    return isinstance(exc, (ConnectionError, TimeoutError)) or exc.errno in {
        errno.ENOENT, errno.ECONNREFUSED, errno.ENOTCONN,
    }


def main(args):
    control = Path.home() / ".local/state/pios/console.sock"
    if args[:1] == ["--emu"]:
        control, args = ADDRESS, args[1:]
    shared = args[:1] == ["--shared"]
    required = args[:1] == ["--require-private"]
    if shared or required:
        args = args[1:]
    interactive = not args and sys.stdin.isatty()
    waiting = False
    had_session = False
    try:
        while True:
            try:
                with (nullcontext(control) if shared else session_at(control, required)) as connection:
                    # Request/reply recovery uses a fresh guest shell. Never
                    # replay a command whose result may have been lost.
                    def on_prompt():
                        nonlocal waiting, had_session
                        if waiting:
                            print("PiOS: connected.", file=sys.stderr, flush=True)
                        waiting, had_session = False, True
                    return shell_loop(connection, args, on_prompt=on_prompt)
            except OSError as exc:
                if not interactive or not connection_lost(exc):
                    raise SystemExit(f"PiOS: {exc}") from exc
                if not waiting:
                    if had_session:
                        print("PiOS: connection lost. Waiting to reconnect (Ctrl+C to quit).",
                              file=sys.stderr, flush=True)
                    else:
                        print("PiOS: waiting for a connection (Ctrl+C to quit).",
                              file=sys.stderr, flush=True)
                    waiting = True
                time.sleep(1)
    except KeyboardInterrupt:
        return 130


def drain_output(control, prompt=""):
    """Drain at most one kernel queue per turn so input stays responsive."""
    collected = bytearray()
    for _ in range(3):
        data = query(control, "@drain")
        if not data or data == "EINVAL":
            break
        collected.extend(bytes.fromhex(data))
        if len(data) < 206:  # 103 bytes per full RS-free reply
            break
    if collected:
        if prompt:
            sys.stdout.write("\r\033[K")
            sys.stdout.flush()
        sys.stdout.buffer.write(collected)
        sys.stdout.buffer.flush()
        if prompt:
            print(prompt, end="", flush=True)


def read_command(control, prefix):
    if not isinstance(control, socket.socket) or not sys.stdin.isatty():
        return input(prefix)
    import readline

    def idle():
        # Readline has put the tty in character mode. Leave the editor alone
        # as soon as a key arrives, including history, completion and paste.
        while not select.select([sys.stdin, control], [], [], 1)[0]:
            drain_output(control, prefix)

    readline.set_pre_input_hook(idle)
    try:
        return input(prefix)
    finally:
        readline.set_pre_input_hook(None)


def shell_loop(control, args, *, on_prompt=None):
    once = args[:1] == ["--once"]
    if once:
        args = args[1:]
    interactive = not args and sys.stdin.isatty()
    if interactive:
        terminal(control)
    while True:
        try:
            prefix = ""
            if interactive:
                try:
                    cwd = monitor_query(control, "/bin/pwd" if isinstance(control, socket.socket) else "pwd")
                except MonitorBusy:
                    # A legacy shared terminal may still be finishing a signal.
                    time.sleep(0.1)
                    continue
                if isinstance(control, socket.socket):
                    drain_output(control)
                if cwd == "/root" or cwd.startswith("/root/"):
                    cwd = "~" + cwd[5:]
                prefix = cwd + " $ "
                if on_prompt is not None:
                    on_prompt()
            line = command_line(args) if args else read_command(control, prefix)
            if line == "exit":
                return
            if line.strip():
                result = run(control, line.strip(), once)
                if args:
                    return result
            if args:
                return
        except KeyboardInterrupt:
            if args:
                return 130
            print()
        except MonitorBusy:
            if args: return 1
            print(BUSY, file=sys.stderr)
        except EOFError:
            return
        except ValueError as exc:
            if not interactive:
                raise SystemExit(str(exc)) from exc
            print(exc, file=sys.stderr)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
