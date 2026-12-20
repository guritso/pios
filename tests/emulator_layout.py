"""Assert responsive handset geometry and real mouse hit regions with SDL dummy."""

import os
import sys
from pathlib import Path
from types import SimpleNamespace

os.environ["SDL_VIDEODRIVER"] = "dummy"
os.environ["PIOS_PREVIEW"] = "1"
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

import emulator as gui

pg = gui.pg
gui.ssh = SimpleNamespace(port=2222, password="fixture", terminal=None)
gui.off = False
gui.remote_focus = True
gui.native = True
gui.last = 1
gui.lcd = pg.Surface(gui.PHONE_LCD.size)
gui.lcd.fill("gold")
gui.vita = SimpleNamespace(frames=1, light=100, events=[])
gui.tick = lambda: None
del os.environ["PIOS_PREVIEW"]


def click(pos):
    pg.event.clear()
    pg.event.post(pg.event.Event(pg.MOUSEBUTTONDOWN, pos=pos, button=1))
    pg.event.post(pg.event.Event(pg.QUIT))
    gui.run_window()


def check_window(size):
    gui.screen = pg.display.set_mode(size)
    layout = gui.window_layout()
    phone, terminal = layout.phone, layout.terminal
    assert phone.right + 18 == terminal.left
    assert pg.Rect((0, 0), size).contains(terminal)
    assert terminal.width >= 506
    assert abs(phone.width / phone.height - 360 / 632) < .002
    body = layout.terminal_body
    x, y = layout.terminal_origin
    cols, rows = gui.terminal_size()
    cw, ch = gui.terminal_cell()
    assert body.contains(pg.Rect(x, y, cols * cw, rows * ch))

    buttons = gui.display()
    assert len(buttons) == 19
    lcd = layout.phone_rect(gui.PHONE_LCD)
    assert phone.contains(lcd) and gui.screen.get_at(lcd.center)[:3] == (255, 215, 0)
    assert abs(lcd.width / lcd.height - 1.25) < .007
    for rect, code in buttons:
        assert phone.contains(rect) and not rect.colliderect(lcd)
        assert [candidate for hit, candidate in buttons if hit.collidepoint(rect.center)] == [code]
    click(dict((code, rect.center) for rect, code in buttons)[ord("5")])
    assert gui.vita.events.pop() == ord("5") and not gui.remote_focus
    click(terminal.center)
    assert gui.remote_focus and not gui.vita.events
    return layout


small = check_window(gui.MIN_WINDOW)
assert small.phone.size == (360, 632)
large = check_window((1912, 1028))
assert large.phone.size == (533, 936)
assert large.phone_rect(gui.PHONE_LCD).width > 460
assert large.terminal.width > large.phone.width
lg = gui.EmulatorLayout.for_window((1200, 1400), True)
assert lg.terminal.width >= 506
assert lg.phone.width > small.phone.width

print("Phone, LCD and all keypad hit regions scale; SSH viewport and click focus remain correct")
