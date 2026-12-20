"""Exercise the embedded GUI with its real OpenSSH process and PiOS ARM kernel."""

import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["SDL_VIDEODRIVER"] = "dummy"
os.environ["PIOS_PREVIEW"] = "1"
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

import emulator as gui
from emulator_ssh import EmulatorSSH


def pump_until(condition, what):
    deadline = time.monotonic() + 120  # Emulated password verification is slow.
    while not condition():
        assert time.monotonic() < deadline, what
        gui.tick()
        time.sleep(0.01)


def key(code, value="", modifiers=0):
    gui.terminal_input(gui.pg.event.Event(gui.pg.KEYDOWN, key=code, unicode=value, mod=modifiers))


def line(contents):
    for char in contents:
        key(ord(char), char)
    key(gui.pg.K_RETURN, "\r")


def interactive(client, test_top=True):
    def visible():
        return "\n".join(client.terminal.screen.active.display) if client.terminal else ""

    try:
        pump_until(lambda: "~ $" in visible(), "The embedded SSH terminal did not auto-connect")
    except AssertionError as e:
        raise AssertionError(visible().strip()) from e
    gui.display()
    assert gui.vita.frames and not gui.tabs and gui.remote_focus
    line("pwd")
    pump_until(lambda: "\n/root" in visible(), "OpenSSH did not produce /root")
    if test_top:
        line("top")
        pump_until(lambda: client.terminal.screen.active is client.terminal.screen.alternate
                   and "PPID" in visible(), "top did not enter the alternate screen")
        key(gui.pg.K_DOWN)
        key(gui.pg.K_UP)
        key(gui.pg.K_q, "q")
        pump_until(lambda: client.terminal.screen.active is client.terminal.screen.primary
                   and "~ $" in visible(), "q did not restore the shell")
        assert "PPID" not in visible()
        gui.screen = gui.pg.display.set_mode((1100, 800))
        gui.tick()
        assert client.terminal.screen.cols > 55
        new_cols = client.terminal.screen.cols
        assert os.get_terminal_size(client.terminal.master).columns == new_cols
        line("stty size")
        expected = f"\n{client.terminal.screen.rows} {new_cols}"
        pump_until(lambda: expected in visible(), "resize did not reach PiOS over SSH")
        line("ping 10.0.2.2")
        pump_until(lambda: "time=" in visible(), "ping did not start")
        key(gui.pg.K_c, modifiers=gui.pg.KMOD_CTRL)
        pump_until(lambda: visible().rstrip().endswith("~ $"), "Ctrl+C did not return to the shell")
        key(gui.pg.K_d, modifiers=gui.pg.KMOD_CTRL)
        pump_until(lambda: client.terminal.process.poll() is not None, "Ctrl+D did not close the shell")
    print("Embedded OpenSSH auto-login and pwd OK", flush=True)


with tempfile.TemporaryDirectory() as path:
    root = Path(path)
    gui.ssh = EmulatorSSH(state=root / "state")
    try:
        gui.reset()
        client = gui.ssh
        listen = subprocess.check_output(
            ["ss", "-Hln", "sport", "=", f":{client.port}"], text=True,
        )
        assert f"127.0.0.1:{client.port}" in listen and f"0.0.0.0:{client.port}" not in listen
        assert "StrictHostKeyChecking yes" in client.config.read_text()
        assert client.askpass.stat().st_mode & 0o077 == 0
        interactive(client)
        gui.reset()
        interactive(client, test_top=False)
        port = client.port
    finally:
        gui.vita.close()
        gui.ssh.close()
    assert not client.config.exists()
    remaining = subprocess.check_output(["ss", "-Hln", "sport", "=", f":{port}"], text=True)
    assert not remaining.strip(), remaining

print("LCD, loopback, pinned OpenSSH, top/q, resize, reset and socket cleanup OK")
