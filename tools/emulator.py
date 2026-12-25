"""Desktop front end for the emulated ARM handset and local SSH client."""

import argparse
import os
import re
import textwrap
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from functools import lru_cache, partial
from itertools import groupby

import pygame as pg
from arm import Vita
from bridge import NetPump, clock_request
from diagnostics import LOGGER, configure
from emu_socket import Console
from emulator_ssh import EmulatorSSH
from emulator_worker import PreviewWorker,preview_rotation
from storage import default_image
from term_sessions import OPENED
from tty_wire import foreground_id, foreground_output, pending_status
from views import process_table, top as format_top

if not os.getenv("PIOS_PREVIEW"):
    configure("emulator")
pg.display.init()
pg.font.init()
pg.display.set_caption("PiOS   /   Multilaser VITA IV")
screen = pg.display.set_mode((940, 724))
clock = pg.time.Clock()
native = False
fg, muted, green, blue = "#e9f0f9", "#9baec2", "#83f8bc", "#80cffa"
panel, bg = "#16202d", "#0d141e"
pool = ThreadPoolExecutor(1)
console = None
ssh = None
worker = None
frame = None
announced_port = 0
pg.key.set_repeat(420, 55)
CTRL_CODES = {
    pg.K_a: 0x101,
    pg.K_HOME: 0x101,
    pg.K_c: 0x103,
    pg.K_d: 0x104,
    pg.K_z: 0x11A,
    pg.K_e: 0x105,
    pg.K_END: 0x105,
    pg.K_k: 0x10B,
    pg.K_l: 0x10C,
    pg.K_u: 0x115,
    pg.K_w: 0x117,
    pg.K_BACKSPACE: 0x117,
    pg.K_LEFT: 0x11C,
    pg.K_RIGHT: 0x11D,
}
vita = None
sd_path = None


@lru_cache(None)
def font(size, mono, bold):
    name = "NotoSans" + ("Mono" if mono else "") + ("-Bold" if bold else "-Regular")
    path = "/usr/share/fonts/noto/" + name + ".ttf"
    return pg.font.Font(path if os.path.exists(path) else None, size)


@lru_cache(maxsize=256)
def rendered_label(s, color, size, mono, bold):
    return font(size, mono, bold).render(s, True, color)


def label(x, y, s, color=fg, size=14, mono=False, bold=False, *, target=None):
    (screen if target is None else target).blit(
        rendered_label(s, color, size, mono, bold), (x, y))


def box(rect, color, r=10, *, target=None):
    pg.draw.rect(screen if target is None else target, color, rect, border_radius=r)


def word_left(text, pos):
    while pos and text[pos - 1] == " ":
        pos -= 1
    while pos and text[pos - 1] != " ":
        pos -= 1
    return pos


def word_right(text, pos):
    n = len(text)
    while pos < n and text[pos] != " ":
        pos += 1
    while pos < n and text[pos] == " ":
        pos += 1
    return pos


@dataclass
class TerminalTab:
    sid: str
    label: str
    live: str = ""
    due: int = 0
    drain_at: int = 0
    commands: list = field(default_factory=list)
    depth: int = 0
    saved: str = ""
    saved_caret: int = 0
    caret: int = 0
    draft: str = ""
    log: list = field(default_factory=list)
    foreground: str | None = None
    progress: str = ""
    scroll_row: int | None = None


tabs = []
selected = 0
empty_tab = TerminalTab("", "")
tab_notice = ""
TABS_PER_PAGE = 3  # How many labels fit the window, not an allocation limit.
PRIVATE_TTY = re.compile(r"pts[1-9][0-9]*\Z")
PANE_ROWS = 19
STREAM_SCROLLBACK = 512  # Append-only streams, not rows in a full-screen sample.


def active_tab():
    return tabs[selected] if tabs else empty_tab


def rpc(tab, command):
    return vita.command(f"@s{tab.sid}:{command}")


def open_tab():
    global selected, tab_notice
    if off:
        return
    reply = vita.command("@open")
    match = OPENED.fullmatch(reply)
    if not match:
        tab_notice = f"Could not open terminal: {reply}"
        return
    tab = TerminalTab(match[1], "")
    tab.label = rpc(tab, "tty")
    if not PRIVATE_TTY.fullmatch(tab.label):
        rpc(tab, "@close")
        tab_notice = "Could not allocate a private ARM terminal"
        return
    tabs.append(tab)
    selected = len(tabs) - 1
    tab_notice = ""
    tab.log.append((f"Private terminal {tab.label}", muted))


def close_tab(index):
    global selected, tab_notice
    if not 0 <= index < len(tabs):
        return
    tab = tabs.pop(index)
    if not off:
        rpc(tab, "@close")
    selected = min(selected - (index < selected), max(0, len(tabs) - 1))
    tab_notice = ""


def reset():
    global sync_at, release_power, mouse_key, selected, tab_notice
    global vita, start, request, off, last, lcd, remote_focus, frame
    release_power = False
    mouse_key = 0
    tabs.clear()
    selected = 0
    tab_notice = ""
    if worker:
        ssh.close_terminal()
        worker.reset()
        frame = worker.read()
    else:
        if vita is not None:
            vita.close()
        LOGGER.info("ARM reset, simulated peripherals")
        vita = ssh.boot() if ssh else Vita(sd_path=sd_path, auto_tmp=sd_path is not None)
    start = pg.time.get_ticks()
    sync_at = start + 60000
    request = NetPump(pool)
    off = False
    last = -1
    lcd = None
    remote_focus = True
    if not ssh:
        for _ in range(2):
            open_tab()
    selected = 0


def view_start(tab):
    bottom = max(0, len(tab.log) - PANE_ROWS)
    if not tab.live or tab.scroll_row is None:
        return bottom
    tab.scroll_row = min(max(tab.scroll_row, 0), bottom)
    return tab.scroll_row


def scroll_live(tab, delta):
    if not tab.live:
        return False
    bottom = max(0, len(tab.log) - PANE_ROWS)
    row = max(0, min(bottom, view_start(tab) + delta))
    # A snapshot keeps its top row across refresh; a stream may follow its tail.
    tab.scroll_row = None if row == bottom and tab.live != "top" else row
    return True


def top_frame(tab, raw):
    # The ARM's first reply is a compact sample; read the same real tables as
    # the host terminal rather than filling the preview with simulated rows.
    cpu = rpc(tab, "cpu")
    procs, partial = process_table(lambda cmd: rpc(tab, cmd))
    tasks = rpc(tab, "ps")
    if not procs.startswith("PID ") or not tasks.startswith("TID "):
        return raw
    frame = format_top(raw, procs, tasks, cpu if cpu.startswith("CPU ") else "", partial=partial)
    # The shared console formatter highlights headers on a TTY; Pygame draws text.
    return re.sub(r"\x1b\[[0-9;]*m", "", frame)


def add_output(tab, reply, *, snapshot=False):
    for part in reply.splitlines():
        tab.log.extend((row, fg) for row in textwrap.wrap(part.rstrip(), 46, drop_whitespace=False) or [""])
    if not snapshot:
        excess = len(tab.log) - (STREAM_SCROLLBACK if tab.live else PANE_ROWS + 1)
        if excess > 0:
            del tab.log[:excess]
            if tab.scroll_row is not None:
                tab.scroll_row = max(0, tab.scroll_row - excess)


def send(command, repeat=False, tab=None):
    global off
    tab = active_tab() if tab is None else tab
    if not tab.sid or (tab.live and not repeat):
        return
    if command == "exit":
        close_tab(tabs.index(tab))
        return
    if not tab.commands or tab.commands[-1] != command:
        tab.commands.append(command)
        del tab.commands[:-16]
    tab.depth = 0
    if command == "top":
        tab.log.clear()
        if not repeat:
            tab.scroll_row = 0
    elif not repeat:
        tab.scroll_row = None
    if not repeat or command == "top":
        tab.log.extend(
            (row, green)
            for row in textwrap.wrap("$ " + command, 46, drop_whitespace=False)
        )
    reply = "EINVAL" if command.startswith("@") else rpc(tab, command)
    if reply == "\x1b[2J\x1b[H":
        tab.log.clear()
        return
    tab.foreground = foreground_id(reply)
    if (
        repeat
        and command in ("df", "df -h")
        and tab.log
        and tab.log[-1][0].startswith("SD scan ")
    ):
        tab.log.pop()
    show_reply(tab, command, reply)
    off = bool(vita.cpu.mem_read(vita.addr["shutdown_pending"], 1)[0])


def watch(tab, command, reply):
    if (
        tab.foreground
        or (command == "top" and reply.startswith("top "))
        or (command in ("df", "df -h") and reply.startswith("SD scan "))
        or ((command == "ping" or command.startswith("ping "))
            and reply.startswith(("gateway pong", "Linux ICMP:")))
    ):
        tab.live = command
        tab.due = pg.time.get_ticks() + (200 if tab.foreground else 1000)
    else:
        tab.live = ""


def show_reply(tab, command, reply):
    watch(tab, command, reply)
    if tab.foreground:
        return
    if command in ("df", "df -h") and reply.startswith("SD scan "):
        tab.log[:] = [("$ " + command, green)]
    snapshot = command == "top" and reply.startswith("top ")
    add_output(tab, top_frame(tab, reply) if snapshot else reply, snapshot=snapshot)


def tick():
    global off, sync_at, release_power, frame, announced_port
    if worker:
        frame = worker.read()
        off = frame.off
        if frame.port and frame.port != announced_port:
            print(f"PiOS SSH on 127.0.0.1:{frame.port}. Run make emu-console.", flush=True)
            announced_port = frame.port
        if off:
            ssh.close_terminal()
        elif frame.online:
            cols, rows = terminal_size()
            if ssh.terminal is None:
                ssh.open_terminal(cols, rows)
            ssh.terminal.resize(cols, rows)
            ssh.terminal.poll()
        return
    if off:
        return
    now = pg.time.get_ticks() - start
    if ssh:
        ssh.step(vita, now)
    else:
        vita.call("schedule", now)
    if release_power:
        vita.power_pressed = False
        release_power = False
    if ssh:
        off = bool(vita.cpu.mem_read(vita.addr["shutdown_pending"], 1)[0])
        if off:
            ssh.stop()
        elif vita.cpu.mem_read(vita.addr["online"], 1)[0]:
            cols, rows = terminal_size()
            if ssh.terminal is None:
                ssh.open_terminal(cols, rows)
            ssh.terminal.resize(cols, rows)
            ssh.terminal.poll()
        return
    if pg.time.get_ticks() >= sync_at:
        vita.command(clock_request())
        sync_at = pg.time.get_ticks() + 60000
    if console:
        console.poll(vita)
    off = bool(vita.cpu.mem_read(vita.addr["shutdown_pending"], 1)[0])
    if off:
        return
    request.tick(vita.command)
    for tab in tabs:
        if tab.sid and pg.time.get_ticks() >= tab.drain_at:
            tab.drain_at = pg.time.get_ticks() + 250
            data = rpc(tab, "@drain")
            if data and re.fullmatch(r"(?:[0-9a-f]{2})+", data):
                add_output(tab, bytes.fromhex(data).decode(errors="replace"))
        if not tab.live or pg.time.get_ticks() < tab.due:
            continue
        if not tab.foreground:
            send(tab.live, True, tab)
            continue
        status = rpc(tab, "@wait " + tab.foreground)
        info = pending_status(status)
        if info is not None:
            if info.startswith("\x1ehex "):
                info = "\x1elog " + bytes.fromhex(info[5:]).decode("utf-8", "replace")
            if info.startswith("\x1elog "):
                if info[5:]:
                    add_output(tab, info[5:])
                tab.progress = ""
            else:
                tab.progress = " | ".join(info.splitlines())
            tab.due = pg.time.get_ticks() + (0 if info.startswith("\x1elog ") else 200)
        else:
            reply = foreground_output(status)
            tab.progress = ""
            tab.foreground = None
            show_reply(tab, tab.live, reply)


PHONE = pg.Rect(28, 72, 360, 632)
PHONE_LCD = pg.Rect(48, 118, 320, 256)
PHONE_MODE = pg.Rect(240, 80, 120, 32)
MIN_WINDOW = (940, 724)
PHONE_GAP = 18
TERMINAL_MIN_WIDTH = 506
phone_surface = pg.Surface(PHONE.bottomright)
phone_crop = phone_surface.subsurface(PHONE)


@dataclass
class EmulatorLayout:
    phone: pg.Rect
    terminal: pg.Rect

    @classmethod
    def for_window(cls, size, responsive):
        if not responsive:
            return cls(PHONE.copy(), pg.Rect(406, 72, 506, 632))
        width, height = size
        phone_max_width = width - PHONE.left - PHONE_GAP - TERMINAL_MIN_WIDTH - 28
        scale = max(1, min((height - 92) / PHONE.h, phone_max_width / PHONE.w))
        phone = pg.Rect(PHONE.topleft, (round(PHONE.w * scale), round(PHONE.h * scale)))
        term_left = phone.right + PHONE_GAP
        return cls(phone, pg.Rect(term_left, PHONE.top, width - term_left - 28, height - 92))

    def phone_rect(self, logical):
        x = self.phone.x + round((logical.x - PHONE.x) * self.phone.w / PHONE.w)
        y = self.phone.y + round((logical.y - PHONE.y) * self.phone.h / PHONE.h)
        right = self.phone.x + round((logical.right - PHONE.x) * self.phone.w / PHONE.w)
        bottom = self.phone.y + round((logical.bottom - PHONE.y) * self.phone.h / PHONE.h)
        return pg.Rect(x, y, right - x, bottom - y)

    @property
    def terminal_body(self):
        t = self.terminal
        return pg.Rect(t.x + 10, t.y + 76, t.w - 18, t.h - 119)

    @property
    def terminal_origin(self):
        return self.terminal.x + 18, self.terminal.y + 86


def window_layout():
    return EmulatorLayout.for_window(screen.get_size(), bool(ssh))


ANSI_COLORS = {
    "black": "#0b1018", "red": "#fd7772", "green": "#83f8bc",
    "brown": "#e7c477", "blue": "#75acff", "magenta": "#ed9af4",
    "cyan": "#80cffa", "white": "#e9f0f9", "brightblack": "#6d8099",
    "brightred": "#ff9994", "brightgreen": "#a5ffca", "brightbrown": "#f4dd91",
    "brightblue": "#9cc4ff", "brightmagenta": "#f5b4fa", "brightcyan": "#a3ebff",
    "brightwhite": "#ffffff",
}
SSH_KEYS = {
    pg.K_RETURN: b"\r", pg.K_KP_ENTER: b"\r", pg.K_TAB: b"\t",
    pg.K_ESCAPE: b"\x1b", pg.K_BACKSPACE: b"\x7f", pg.K_DELETE: b"\x1b[3~",
    pg.K_UP: b"\x1b[A", pg.K_DOWN: b"\x1b[B", pg.K_RIGHT: b"\x1b[C",
    pg.K_LEFT: b"\x1b[D", pg.K_HOME: b"\x1b[H", pg.K_END: b"\x1b[F",
    pg.K_PAGEUP: b"\x1b[5~", pg.K_PAGEDOWN: b"\x1b[6~",
}


def terminal_cell():
    face = font(15, True, False)
    return face.size("M")[0], face.get_linesize() + 1


def terminal_size():
    w, h = terminal_cell()
    t = window_layout().terminal
    cols = min(240, max(22, (t.w - 33) // w))
    rows = min(100, max(8, (t.h - 145) // h))
    return cols, rows


def terminal_color(value, default):
    if value == "default":
        return default
    if value in ANSI_COLORS:
        return ANSI_COLORS[value]
    if len(value) == 6 and all(c in "0123456789abcdefABCDEF" for c in value):
        return "#" + value
    return default


def terminal_display(layout):
    term_x, term_y = layout.terminal_origin
    terminal = ssh.terminal
    if terminal is None:
        message = "Starting the guest network…" if not off else "Guest turned off"
        if frame and frame.error:
            message = "Guest stopped. See console log."
        label(term_x + 8, term_y + 8, message, muted, 15)
        return
    view = terminal.screen.active
    cell_w, cell_h = terminal_cell()
    def style(cell):
        return cell.fg, cell.bg, cell.bold, cell.reverse, cell.underscore

    for y, line in view.buffer.items():
        if not 0 <= y < terminal.screen.rows:
            continue
        x = 0
        for (fore, back, bold, reverse, underline), cells in groupby(
                (line[i] for i in range(terminal.screen.cols)), style):
            cells = list(cells)
            fore, back = terminal_color(fore, fg), terminal_color(back, "#101923")
            if reverse:
                fore, back = back, fore
            px, py = term_x + x * cell_w, term_y + y * cell_h
            if back != "#101923":
                pg.draw.rect(screen, back, (px, py, len(cells) * cell_w, cell_h))
            text = "".join(cell.data for cell in cells)
            if text.strip():
                label(px, py, text, fore, 15, True, bold)
            if underline:
                pg.draw.line(screen, fore, (px, py + cell_h - 2), (px + len(cells) * cell_w - 1, py + cell_h - 2))
            x += len(cells)
    if remote_focus and not view.cursor.hidden and terminal.process.poll() is None:
        px = term_x + min(view.cursor.x, terminal.screen.cols - 1) * cell_w
        py = term_y + view.cursor.y * cell_h
        pg.draw.line(screen, blue, (px, py + cell_h - 2), (px + cell_w - 1, py + cell_h - 2), 2)


def terminal_input(event):
    if ssh.terminal is None:
        return
    ctrl = event.mod & pg.KMOD_CTRL
    if ctrl and pg.K_a <= event.key <= pg.K_z:
        key = bytes((event.key - pg.K_a + 1,))
    else:
        key = SSH_KEYS.get(event.key) or event.unicode.encode()
        if event.mod & pg.KMOD_ALT and event.unicode:
            key = b"\x1b" + key
    if key:
        ssh.terminal.send(key)


def display_phone(layout):
    global last, lcd
    paint_label = partial(label, target=phone_surface)
    paint_box = partial(box, target=phone_surface)
    phone_surface.fill(bg, PHONE)
    paint_box(PHONE, panel, 18)
    number=(frame.generation,frame.number) if frame else getattr(vita,"frames",-1)
    rotation=frame.rotation if frame else preview_rotation(vita)
    if last==number and lcd is not None:
        width,height=lcd.get_width()//2,lcd.get_height()//2
    else:
        width,height=(160,128) if rotation&1 else (128,160)
    paint_label(48,86,f"LCD    {width} × {height}",muted,13,True)
    lcd_target=pg.Rect(0,0,width,height).fit(PHONE_LCD)
    paint_label(243, 86, "F2  " + ("RGB565" if native else "Smooth"), blue, 13, True)
    paint_box((44, 114, 328, 264), "#03070b")
    if not off and (frame is None or frame.number >= 0):
        if last != number:
            last = number
            graphics = frame.graphics if frame else any(vita.cpu.mem_read(vita.addr["fb_owner"], 4))
            if native or graphics:
                raw = pg.Surface((128, 160), depth=16, masks=(0xF800, 0x7E0, 0x1F, 0))
                raw.get_buffer().write(frame.pixels if frame else bytes(vita.display_pixels()))
                lcd = pg.transform.scale(
                    pg.transform.rotate(raw,90*rotation), (2*width,2*height)
                ).convert()
            else:
                lcd = pg.Surface((2*width,2*height))
                face = font(18, True, False)
                for x, y, text, rgb in (frame.lines if frame else vita.lines):
                    color = (
                        (rgb >> 11) * 255 // 31,
                        ((rgb >> 5) & 63) * 255 // 63,
                        (rgb & 31) * 255 // 31,
                    )
                    for i, ch in enumerate(text):
                        glyph = face.render(ch, True, color)
                        lcd.blit(glyph, (2 * x + 12 * i, 2 * y - 1))
                cursor = frame.cursor if frame else vita.cursor_x
                if cursor >= 0:
                    pg.draw.rect(lcd, (255, 255, 255), (2*cursor,2*(height-14)+2,2,20))
        light = frame.light if frame else vita.light
        lcd.set_alpha(36 + int(219 * (light / 100) ** 0.4))
        if not native or layout.phone.size == PHONE.size:
            phone_surface.blit(pg.transform.scale(lcd,lcd_target.size) if native else pg.transform.smoothscale(lcd,lcd_target.size),lcd_target)
    else:
        paint_label(135, 225, "Powered off" if off else "Starting…", muted, 20)
    buttons = []
    # The central rocker is one physical group with separate matrix codes.
    mouse = pg.mouse.get_pos()
    for x, y, code, caption, color in (
        (48, 389, 8, "Ctrl", fg),
        (266, 389, 9, "Delete", fg),
        (48, 437, 1, "Tab", green),
        (266, 437, 2, "Cancel", "#ff9494"),
    ):
        rect = pg.Rect(x, y, 102, 42)
        paint_box(rect, "#384b62" if layout.phone_rect(rect).collidepoint(mouse) else "#223044")
        if code in (8, 9):
            pg.draw.line(phone_surface, color, (x + 40, y + 9), (x + 62, y + 9), 2)
        else:
            pg.draw.arc(phone_surface, color, (x + 41, y + 8, 20, 10), 0.2, 2.95, 3)
        paint_label(
            x + 51 - font(13, False, False).size(caption)[0] // 2,
            y + 16,
            caption,
            color,
            13,
        )
        buttons.append((layout.phone_rect(rect), code))
    paint_box((157, 389, 102, 90), "#223044", 15)
    for i, code in enumerate((4, 13, 5)):
        rect = pg.Rect(158, 390 + 30 * i, 100, 29)
        if layout.phone_rect(rect).collidepoint(mouse) or code == 13:
            paint_box(rect, "#384b62" if layout.phone_rect(rect).collidepoint(mouse) else "#101923", 12)
        if code == 13:
            paint_label(199, 424, "OK", fg, 14, True, True)
        else:
            y = rect.centery
            direction = 1 if code == 4 else -1
            pg.draw.lines(
                phone_surface,
                blue,
                False,
                [
                    (197, y + 4 * direction),
                    (208, y - 3 * direction),
                    (219, y + 4 * direction),
                ],
                3,
            )
        buttons.append((layout.phone_rect(rect), code))
    for i, desc in enumerate(
        [
            "./-",
            "abc",
            "def",
            "ghi",
            "jkl",
            "mno",
            "pqrs",
            "tuv",
            "wxyz",
            "shift",
            "space",
            "text/nav",
        ]
    ):
        x, y = 48 + i % 3 * 109, 490 + i // 3 * 51
        rect = pg.Rect(x, y, 102, 44)
        key = "123456789*0#"[i]
        paint_box(rect, "#384b62" if layout.phone_rect(rect).collidepoint(mouse) else "#223044")
        paint_label(x + 12, y + 8, key, green if i == 11 else fg, 19, True, True)
        paint_label(x + 35, y + 12, desc, muted, 13)
        buttons.append((layout.phone_rect(rect), ord(key)))
    if layout.phone.size == PHONE.size:
        screen.blit(phone_crop, layout.phone)
    else:
        pg.transform.smoothscale(phone_crop, layout.phone.size, screen.subsurface(layout.phone))
        if native and not off and lcd is not None:
            lcd_rect=layout.phone_rect(lcd_target)
            screen.blit(pg.transform.scale(lcd, lcd_rect.size), lcd_rect)
    return buttons


def display():
    tab = active_tab()
    screen.fill(bg)
    label(28, 16, "PiOS", green, 25, False, True)
    label(105, 25, "VITA IV   /   tty1", fg, 14, True)
    box((303, 16, 85, 34), "#263447")
    label(318, 23, "Restart", fg, 13)
    layout = window_layout()
    label(layout.terminal.x + 28, 24, "Emulated ARM  ·  SSH" if ssh else "Emulated ARM  ·  Linux bridge", blue, 14)
    if not ssh:
        label(682, 24, "Tab: LCD   Ctrl+Tab: tabs", muted, 14, True)
    buttons = display_phone(layout)
    t = layout.terminal
    box(t, panel, 18)
    if ssh:
        label(t.x + 22, t.y + 15, "PiOS SSH", fg, 17, False, True)
        label(t.x + 22, t.y + 44, "F6: switch keyboard focus", muted, 14)
        port = frame.port if frame else ssh.port
        if port:
            label(t.right - 172, t.y + 44, f"127.0.0.1:{port}", blue, 14, True)
        box(layout.terminal_body, "#101923")
        terminal_display(layout)
        if ssh.terminal is not None and ssh.terminal.process.poll() is not None:
            label(t.x + 22, t.bottom - 32, "Session ended. F5 to connect again.", muted, 14)
        else:
            label(t.x + 22, t.bottom - 32, "External: make emu-console", muted, 14)
        label(t.right - 223, t.bottom - 32, f"Password: {ssh.password}", muted, 13)
        if not off:
            focus = t if remote_focus else layout.phone
            pg.draw.rect(screen, green, focus, 2, border_radius=18)
        pg.display.flip()
        return buttons
    label(428, 87, "Remote terminals", fg, 17, False, True)
    first = selected // TABS_PER_PAGE * TABS_PER_PAGE
    stop = min(first + TABS_PER_PAGE, len(tabs))
    summary = f"{first + 1}–{stop} of {len(tabs)}" if tabs else "0 sessions"
    label(892 - font(13, True, False).size(summary)[0], 89, summary, muted, 13, True)
    for i in range(first, stop):
        terminal = tabs[i]
        x = 464 + (i - first) * 118
        rect = pg.Rect(x, 113, 114, 30)
        close = pg.Rect(x + 88, 114, 24, 28)
        box(rect, "#324659" if i == selected else "#223044", 7)
        size = 14
        while size > 9 and font(size, True, False).size(terminal.label)[0] > 79:
            size -= 1
        label(x + 7, 120, terminal.label, green if i == selected else fg, size, True)
        label(x + 95, 120, "×", muted, 14, True)
        buttons.extend(((close, ("close", i)), (rect, ("tab", i))))
    for x, glyph, action, index, enabled in (
        (426, "‹", "page", first - TABS_PER_PAGE, first > 0),
        (822, "›", "page", stop, stop < len(tabs)),
        (860, "+", "add", 0, not off),
    ):
        rect = pg.Rect(x, 113, 34, 30)
        box(rect, "#223044" if enabled else "#192533", 7)
        label(x + 12, 118, glyph, blue if enabled else "#596779", 17, True)
        if enabled:
            buttons.append((rect, (action, index)))
    note = tab_notice or tab.progress
    if note:
        label(428, 148, note, blue, 13, True)
    box((424, 167, 470, 439), "#090f17")
    row_start = view_start(tab)
    for i, (row, color) in enumerate(tab.log[row_start:row_start + PANE_ROWS]):
        label(438, 177 + i * 20, row, color, 15, True)
    first = max(0, min(len(tab.draft) - 43, tab.caret - 5))
    prompt = "$ " + tab.draft[first : first + 43]
    if tab.live:
        prompt = "Ctrl+C to stop"
    label(438, 570, "Disconnected" if off else prompt if tab.sid else "Click + to open a terminal", green, 15, True)
    if remote_focus and tab.sid and not tab.live and not off and pg.time.get_ticks() % 1000 < 500:
        x = 438 + font(15, True, False).size(prompt[: 2 + tab.caret - first])[0]
        pg.draw.rect(screen, green, (x, 573, 2, 16))
    label(
        428,
        617,
        "Keyboard active in " + ((tab.label or "remote") if remote_focus else "tty1"),
        muted,
        14,
    )
    for i, cmd in enumerate(["help", "top", "ps", "pkg list", "dmesg"]):
        x = 426 + i * 84
        rect = pg.Rect(x, 650, 136 if i == 4 else 76, 36)
        box(rect, "#33475c" if rect.collidepoint(pg.mouse.get_pos()) else "#223044")
        label(x + 13, 658, cmd, blue, 14, True)
        buttons.append((rect, cmd))
    focus = (406, 72, 506, 632) if remote_focus else (28, 72, 360, 632)
    if not off:
        pg.draw.rect(screen, green, focus, 2, border_radius=18)
    label(
        633,
        617,
        (f"↑ ↓  Scroll   {row_start + 1}–{min(len(tab.log), row_start + PANE_ROWS)}/{len(tab.log)}"
         if tab.live and tab.log else "← →  Edit    ↑ ↓  History") if remote_focus else "OK: edit  Tab: Ctrl",
        muted,
        14,
        True,
    )
    pg.display.flip()
    return buttons


def phone_keys(*keys):
    if worker:
        worker.keys(*keys)
    else:
        vita.events.extend(keys)


def run_window():
    global native, last, mouse_key, release_power, remote_focus, selected, screen
    fn_pc = False
    while True:
        tick()
        buttons = display()
        layout = window_layout()
        if os.getenv("PIOS_PREVIEW"):
            pg.image.save(screen, "build/emulator.png")
            native = True
            last = -1
            display()
            pg.image.save(pg.transform.scale(lcd,(lcd.get_width()//2,lcd.get_height()//2)),"build/lcd.png")
            break
        for event in pg.event.get():
            tab = active_tab()
            if event.type == pg.QUIT:
                return
            if event.type == pg.WINDOWFOCUSLOST and fn_pc:
                fn_pc = False
                phone_keys(-0x2b)
            if event.type == pg.KEYUP and event.key == pg.K_F8 and fn_pc:
                fn_pc = False
                phone_keys(-0x2b)
                continue
            if ssh and event.type == pg.VIDEORESIZE:
                width, height = MIN_WINDOW
                if event.w < width or event.h < height:
                    screen = pg.display.set_mode((max(width, event.w), max(height, event.h)), pg.RESIZABLE)
                layout = window_layout()
                buttons = display()
                continue
            if (ssh and event.type == pg.MOUSEWHEEL and remote_focus and ssh.terminal
                    and layout.terminal.collidepoint(pg.mouse.get_pos())):
                view = ssh.terminal.screen
                if view.active is view.primary:
                    for _ in range(min(abs(event.y), 5)):
                        (view.primary.prev_page if event.y > 0 else view.primary.next_page)()
                continue
            if (event.type == pg.KEYDOWN and event.key == pg.K_F2) or (
                event.type == pg.MOUSEBUTTONDOWN
                and event.button == 1
                and layout.phone_rect(PHONE_MODE).collidepoint(event.pos)
            ):
                native = not native
                last = -1
                continue
            if event.type == pg.WINDOWFOCUSLOST or (
                event.type == pg.MOUSEBUTTONUP and event.button == 1
            ):
                if worker:
                    worker.power(False)
                else:
                    release_power = True
                if mouse_key:
                    if event.type == pg.WINDOWFOCUSLOST:
                        # Losing focus must never submit a pending OK or trigger Tab.
                        phone_keys(0)
                    phone_keys(-mouse_key)
                    mouse_key = 0
            if event.type == pg.MOUSEBUTTONDOWN and event.button == 1:
                if pg.Rect(303, 16, 85, 34).collidepoint(event.pos):
                    reset()
                elif not off:
                    if layout.phone.collidepoint(event.pos):
                        remote_focus = False
                    elif layout.terminal.collidepoint(event.pos):
                        remote_focus = True
                    for rect, cmd in buttons:
                        if rect.collidepoint(event.pos):
                            if isinstance(cmd, tuple):
                                action, index = cmd
                                if action == "add":
                                    open_tab()
                                elif action == "close":
                                    close_tab(index)
                                else:
                                    selected = index
                                break
                            if cmd == 2:
                                if worker:
                                    worker.power(True)
                                else:
                                    release_power = False
                                    vita.power_pressed = True
                            elif isinstance(cmd, int):
                                mouse_key = cmd
                                phone_keys(cmd)
                            else:
                                send(cmd)
            if event.type == pg.KEYDOWN and not off:
                ctrl_mod = bool(event.mod & pg.KMOD_CTRL)
                if not remote_focus and event.key == pg.K_F8:
                    if not fn_pc: phone_keys(0x2b)
                    fn_pc = True
                    continue
                if fn_pc and event.unicode in tuple("0123456789#"):
                    code = ord(event.unicode)
                    phone_keys(code, -code)
                    continue
                if ssh and event.key == pg.K_F6:
                    remote_focus = not remote_focus
                    continue
                if ssh and event.key == pg.K_F5:
                    if ssh.terminal and ssh.terminal.process.poll() is not None:
                        ssh.open_terminal(*terminal_size())
                    continue
                if ssh and remote_focus:
                    terminal_input(event)
                    continue
                if event.key == pg.K_TAB:
                    if ssh:
                        phone_keys(1, -1)
                        continue
                    if ctrl_mod and tabs:
                        step = -1 if event.mod & pg.KMOD_SHIFT else 1
                        selected = (selected + step) % len(tabs)
                        remote_focus = True
                    else:
                        remote_focus = not remote_focus
                    continue
                if remote_focus and not tab.sid:
                    continue
                if remote_focus and tab.live:
                    if event.key in (pg.K_UP, pg.K_DOWN, pg.K_PAGEUP, pg.K_PAGEDOWN):
                        delta = {pg.K_UP: -1, pg.K_DOWN: 1, pg.K_PAGEUP: -PANE_ROWS,
                                 pg.K_PAGEDOWN: PANE_ROWS}[event.key]
                        scroll_live(tab, delta)
                    elif ctrl_mod and event.key == pg.K_z and tab.foreground:
                        rpc(tab, "@stop " + tab.foreground)
                    elif ctrl_mod and event.key == pg.K_c:
                        tab.live = ""
                        if tab.foreground:
                            rpc(tab, "@intr " + tab.foreground)
                        tab.foreground = None
                        tab.progress = ""
                        tab.log.append(("^C", green))
                        del tab.log[:-20]
                    continue
                if event.key in (pg.K_HOME, pg.K_END) or (
                    ctrl_mod and event.key in CTRL_CODES
                ):
                    if remote_focus:
                        if event.key in (pg.K_a, pg.K_HOME):
                            tab.caret = 0
                        elif event.key in (pg.K_e, pg.K_END):
                            tab.caret = len(tab.draft)
                        elif event.key == pg.K_LEFT:
                            tab.caret = word_left(tab.draft, tab.caret)
                        elif event.key == pg.K_RIGHT:
                            tab.caret = word_right(tab.draft, tab.caret)
                        elif event.key in (pg.K_w, pg.K_BACKSPACE):
                            pos = word_left(tab.draft, tab.caret)
                            tab.draft = tab.draft[:pos] + tab.draft[tab.caret:]
                            tab.caret = pos
                        elif event.key == pg.K_u:
                            tab.draft = tab.draft[tab.caret:]
                            tab.caret = 0
                        elif event.key == pg.K_k:
                            tab.draft = tab.draft[:tab.caret]
                        elif event.key == pg.K_c:
                            tab.depth = 0
                            tab.draft = ""
                            tab.caret = 0
                        elif event.key == pg.K_l:
                            tab.log.clear()
                    else:
                        phone_keys(CTRL_CODES[event.key])
                    continue
                if event.key in (pg.K_UP, pg.K_DOWN):
                    up = event.key == pg.K_UP
                    if not remote_focus:
                        # Pygame handles repeat for the PC keyboard.
                        code = 4 if up else 5
                        phone_keys(code, -code)
                    elif up and tab.depth < len(tab.commands):
                        if not tab.depth:
                            tab.saved = tab.draft
                            tab.saved_caret = tab.caret
                        tab.depth += 1
                        tab.draft = tab.commands[-tab.depth]
                        tab.caret = len(tab.draft)
                    elif not up and tab.depth:
                        tab.depth -= 1
                        tab.draft = tab.commands[-tab.depth] if tab.depth else tab.saved
                        tab.caret = len(tab.draft) if tab.depth else tab.saved_caret
                    continue
                if event.key in (pg.K_LEFT, pg.K_RIGHT):
                    left = event.key == pg.K_LEFT
                    if remote_focus:
                        tab.caret = max(0, min(len(tab.draft), tab.caret + (-1 if left else 1)))
                    else:
                        phone_keys(6 if left else 7)
                    continue
                if remote_focus:
                    if event.key in (pg.K_RETURN, pg.K_KP_ENTER) and tab.draft.strip():
                        send(tab.draft.strip())
                        tab.draft = ""
                        tab.caret = 0
                    elif event.key == pg.K_BACKSPACE:
                        if tab.caret:
                            tab.draft = tab.draft[: tab.caret - 1] + tab.draft[tab.caret:]
                            tab.caret -= 1
                    elif event.key == pg.K_ESCAPE:
                        tab.depth = 0
                        tab.draft = ""
                        tab.caret = 0
                    elif (
                        not ctrl_mod
                        and len(event.unicode) == 1
                        and 32 <= ord(event.unicode) < 127
                        and len(tab.draft) < 111
                    ):
                        tab.draft = tab.draft[:tab.caret] + event.unicode + tab.draft[tab.caret:]
                        tab.caret += 1
                    continue
                if event.key in (pg.K_RETURN, pg.K_KP_ENTER):
                    phone_keys(13, -13)
                elif event.key == pg.K_F1:
                    phone_keys(8, -8)
                elif event.key == pg.K_BACKSPACE:
                    phone_keys(9, -9)
                elif (
                    not ctrl_mod
                    and len(event.unicode) == 1
                    and 32 <= ord(event.unicode) < 127
                ):
                    phone_keys(0x100 + ord(event.unicode))
        # Two 20 ms preview turns align with the guest's 40 ms game tick.
        # A 30 Hz poll rounds that tick up to ~67 ms even on a fast host.
        clock.tick(50 if ssh else 30)


def main():
    global ssh, console, sd_path, screen, worker
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ssh", action="store_true", help="open a local OpenSSH endpoint")
    parser.add_argument("--ssh-port", type=int, default=0)
    parser.add_argument("--ssh-card", help="clone a 16 MiB virtual SD image")
    args = parser.parse_args()
    if not 0 <= args.ssh_port <= 65535 or (args.ssh_port and not args.ssh):
        parser.error("--ssh-port requires --ssh and a valid TCP port")
    if args.ssh_card and not args.ssh:
        parser.error("--ssh-card requires --ssh")
    try:
        if args.ssh:
            ssh = EmulatorSSH(args.ssh_port, card_image=args.ssh_card)
            screen = pg.display.set_mode(MIN_WINDOW, pg.RESIZABLE)
            worker = PreviewWorker(ssh)
        elif not os.getenv("PIOS_PREVIEW"):
            console = Console()
            sd_path = default_image()
        reset()
        run_window()
    finally:
        try:
            if worker:
                pg.display.quit()
                try:
                    ssh.close_terminal()
                finally:
                    worker.close()
            elif vita is not None:
                vita.close()
        finally:
            if ssh:
                ssh.close()
            LOGGER.info("emulator stopped")


if __name__ == "__main__":
    main()
