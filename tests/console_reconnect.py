"""Run the real vita client against an isolated Unix terminal bridge."""
import os
import pty
import readline
import select
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

CLIENT = Path(__file__).resolve().parents[1] / "tools" / "console.py"


class ReconnectTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.env = dict(os.environ, HOME=temp.name)
        self.addr = Path(temp.name) / ".local/state/pios/console.sock"
        self.addr.parent.mkdir(parents=True)

    def launch(self):
        fd, slave = pty.openpty()
        self.addCleanup(os.close, fd)
        cli = subprocess.Popen([sys.executable, "-B", CLIENT], stdin=slave, stdout=slave,
                               stderr=slave, env=self.env)
        os.close(slave)
        def reap():
            if cli.poll() is None:
                cli.kill()
            cli.wait(timeout=3)
        self.addCleanup(reap)
        return cli, fd

    def output(self, fd, marker):
        seen = b""
        deadline = time.monotonic() + 6
        while marker not in seen and time.monotonic() < deadline:
            if select.select([fd], [], [], .1)[0]:
                seen += os.read(fd, 4096)
        self.assertIn(marker, seen)
        return seen

    def attach(self, listener):
        link, _ = listener.accept()
        link.settimeout(4)
        self.assertEqual(link.recv(128), b"@open-tty/1")
        link.sendall(b"tty 00000001\n")
        self.assertEqual(link.recv(128), b"/bin/pwd")
        link.sendall(b"/\n")
        self.assertEqual(link.recv(128), b"@drain")
        link.sendall(b"\n")
        return link

    def test_delayed_connection_then_drop_does_not_replay(self):
        cli, fd = self.launch()
        self.output(fd, b"waiting for a connection")
        with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener:
            listener.bind(str(self.addr))
            listener.listen()
            listener.settimeout(5)
            with self.attach(listener) as link:
                self.output(fd, b"vita:/$ ")
                # libedit does not invoke GNU Readline's pre-input hook.
                if "libedit" not in readline.__doc__:
                    self.assertEqual(link.recv(128), b"@drain")
                    link.sendall(b"62670a\n")
                    self.output(fd, b"bg")
                os.write(fd, b"echo once\n")
                self.assertEqual(link.recv(128), b"echo once")
                # Close without a reply: the client must not run it again.
            self.output(fd, b"connection lost")
            with self.attach(listener) as link:
                self.output(fd, b"vita:/$ ")
                os.write(fd, b"exit\n")
                self.assertEqual(link.recv(128), b"@close-tty/1")
                link.sendall(b"OK\n")
            self.assertEqual(cli.wait(timeout=4), 0)

    def test_wait_can_be_canceled(self):
        cli, fd = self.launch()
        self.output(fd, b"waiting for a connection")
        cli.send_signal(signal.SIGINT)
        self.assertEqual(cli.wait(timeout=3), 130)

    def test_once_still_fails_without_waiting(self):
        cli = subprocess.run([sys.executable, "-B", CLIENT, "--once", "uname"],
                             env=self.env, capture_output=True, timeout=3)
        self.assertNotEqual(cli.returncode, 0)
        self.assertNotIn(b"waiting for a connection", cli.stderr)


if __name__ == "__main__":
    unittest.main()
