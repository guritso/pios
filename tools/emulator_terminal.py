"""Run OpenSSH in a local PTY and render its byte stream as a VT terminal."""

import errno
import fcntl
import os
import pty
import signal
import struct
import subprocess
import termios

import pyte


class TerminalScreen:
    """Keep xterm's primary and alternate buffers separate."""

    def __init__(self, cols, rows):
        self.cols, self.rows = cols, rows
        self.primary = pyte.HistoryScreen(cols, rows, history=1000)
        self.alternate = pyte.Screen(cols, rows)
        self.active = self.primary

    def __getattr__(self, event):
        # pyte caches bound event callbacks, so resolve the buffer at dispatch.
        getattr(self.primary, event)

        def dispatch(*args, **kwargs):
            return getattr(self.active, event)(*args, **kwargs)

        return dispatch

    def set_mode(self, *modes, private=False):
        if private and any(mode in (47, 1047, 1049) for mode in modes):
            if self.active is self.primary:
                self.alternate.reset()
                self.active = self.alternate
            modes = tuple(mode for mode in modes if mode not in (47, 1047, 1049))
        self.active.set_mode(*modes, private=private)

    def reset_mode(self, *modes, private=False):
        if private and any(mode in (47, 1047, 1049) for mode in modes):
            self.active = self.primary
            modes = tuple(mode for mode in modes if mode not in (47, 1047, 1049))
        self.active.reset_mode(*modes, private=private)

    def resize(self, cols, rows):
        self.cols, self.rows = cols, rows
        for screen in (self.primary, self.alternate):
            screen.resize(lines=rows, columns=cols)


class EmbeddedSSH:
    def __init__(self, config, askpass, cols, rows):
        self.screen = TerminalScreen(cols, rows)
        self.stream = pyte.ByteStream(self.screen)
        self.pending = b""
        self.master, slave = pty.openpty()
        self.process = None
        try:
            self._set_size(slave, cols, rows)
            env = dict(os.environ, TERM="xterm-256color", SSH_ASKPASS=str(askpass),
                       SSH_ASKPASS_REQUIRE="force")
            self.process = subprocess.Popen(
                ["ssh", "-F", str(config), "-tt", "-o", "NumberOfPasswordPrompts=1",
                 "pios-emulator"],
                stdin=slave, stdout=slave, stderr=slave, env=env,
                start_new_session=True,
            )
            os.set_blocking(self.master, False)
        except BaseException:
            self.close()
            raise
        finally:
            os.close(slave)

    @staticmethod
    def _set_size(fd, cols, rows):
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def resize(self, cols, rows):
        if (cols, rows) == (self.screen.cols, self.screen.rows):
            return
        self.screen.resize(cols, rows)
        if self.master is not None:
            self._set_size(self.master, cols, rows)
        if self.process and self.process.poll() is None:
            try:
                self.process.send_signal(signal.SIGWINCH)
            except ProcessLookupError:
                pass

    def send(self, data):
        if self.process and self.process.poll() is None:
            # Keep a stalled client from accumulating unbounded keyboard input.
            self.pending = (self.pending + data)[:8192]

    def poll(self):
        if self.master is None:
            return
        try:
            if self.pending:
                try:
                    count = os.write(self.master, self.pending)
                    self.pending = self.pending[count:]
                except BlockingIOError:
                    pass
            for _ in range(8):
                try:
                    data = os.read(self.master, 8192)
                except BlockingIOError:
                    break
                if not data:
                    break
                self.stream.feed(data)
        except OSError as exc:
            if exc.errno != errno.EIO:
                raise

    def close(self):
        if self.master is not None:
            os.close(self.master)
            self.master = None
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
