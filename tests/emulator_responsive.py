"""Exercise the real SSH GUI entrypoint while guest crypto occupies Unicorn."""

import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

os.environ["SDL_VIDEODRIVER"] = "dummy"
os.environ["PIOS_PREVIEW"] = "1"
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import emulator as gui

del os.environ["PIOS_PREVIEW"]
pg = gui.pg


def event(kind, **fields):
    pg.event.post(pg.event.Event(kind, **fields))


def key(code, text=""):
    event(pg.KEYDOWN, key=code, unicode=text, mod=0)


def line(command):
    for char in command:
        key(ord(char), char)
    key(pg.K_RETURN, "\r")


def visible():
    terminal = gui.ssh.terminal
    return "\n".join(terminal.screen.active.display) if terminal else ""


def run(root, game):
    os.environ["XDG_RUNTIME_DIR"] = str(root)
    card = root / "base.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", str(card), "16384"],
                   capture_output=True, check=True)
    with PyFatFS(str(card)) as fs:
        fs.writebytes("break.elf", game.read_bytes())

    now = time.monotonic
    began = now()
    stage = "auth"
    auth_samples = []
    input_at = frame_at = ground = blank = None
    generation = None
    render = gui.display

    def watch():
        nonlocal stage, input_at, frame_at, ground, blank, generation
        t = now()
        assert t - began < 185, (stage, visible())
        buttons = render()
        frame = gui.frame
        if frame and frame.error:
            raise AssertionError(frame.error)
        output = visible()
        if stage == "auth" and gui.ssh.terminal is not None:
            # Actual OpenSSH process is active. Before it has a shell, force
            # focus switches and redraw LCD in RGB565 via the event queue.
            assert "~ $" not in output
            generation = frame.generation
            event(pg.VIDEORESIZE, w=800, h=600)
            key(pg.K_F2)
            key(pg.K_F6)
            input_at = t
            stage = "focus"
        if stage in ("focus", "login") and "~ $" not in output:
            auth_samples.append(t)
        if stage == "focus" and not gui.remote_focus and gui.native:
            assert t - input_at < 0.4, "window stopped processing events during OpenSSH login"
            assert gui.screen.get_size() == gui.MIN_WINDOW
            key(pg.K_F6)
            stage = "login"
        elif stage == "login" and "~ $" in output:
            assert len(auth_samples) >= 5
            longest = max(b - a for a, b in zip(auth_samples, auth_samples[1:]))
            assert longest < 0.4, f"maximum UI gap during SSH: {longest:.3f}s"
            print(f"First window events serviced in {(auth_samples[1]-input_at)*1000:.0f} ms; "
                  f"{len(auth_samples)} redraw samples, max gap {longest*1000:.0f} ms", flush=True)
            assert gui.remote_focus
            line("DISPLAY=:0 /sd/break.elf --auto")
            stage = "game"
        elif stage == "game" and frame.graphics:
            ground = frame.pixels
            frame_at = frame.number
            stage = "play"
        elif stage == "play" and frame.number >= frame_at + 3 and frame.pixels != ground:
            phone = gui.window_layout().phone
            event(pg.MOUSEBUTTONDOWN, button=1, pos=phone.topleft)
            key(pg.K_BACKSPACE, "\x7f")
            stage = "quit-game"
        elif stage == "quit-game" and not frame.graphics:
            assert not gui.remote_focus
            event(pg.MOUSEBUTTONDOWN, button=1, pos=(344, 32))
            stage = "resetting"
        elif stage == "resetting" and frame.generation > generation:
            assert gui.remote_focus
            blank = now()
            stage = "reset-login"
        elif stage == "reset-login" and "~ $" in output:
            assert now() > blank
            stage = "done"
            event(pg.QUIT)
        return buttons

    gui.display = watch
    sys.argv = ["emulator.py", "--ssh", "--ssh-port", "0", "--ssh-card", str(card)]
    gui.main()
    assert stage == "done"
    assert not gui.worker.thread.is_alive()
    assert not gui.ssh.config.exists()
    listen = subprocess.check_output(["ss", "-Hln", "sport", "=", f":{gui.frame.port}"], text=True)
    assert not listen.strip(), listen


with tempfile.TemporaryDirectory() as path:
    run(Path(path), Path(sys.argv[1] if len(sys.argv) > 1 else "build/breakout.elf"))
print("Actual SSH GUI entrypoint, responsive auth, game/input, reset and listener cleanup OK")
