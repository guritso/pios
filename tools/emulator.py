"""Desktop front end. The LCD and command responses come from build/pios.bin."""

import os
import re
import textwrap
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from functools import lru_cache

import pygame as pg
from arm import Vita
from bridge import NetPump, clock_request
from diagnostics import LOGGER, configure
from emu_socket import Console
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
console = None if os.getenv("PIOS_PREVIEW") else Console()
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
sd_path = default_image() if console else None


@lru_cache(None)
def font(size, mono, bold):
    name = "NotoSans" + ("Mono" if mono else "") + ("-Bold" if bold else "-Regular")
    path = "/usr/share/fonts/noto/" + name + ".ttf"
    return pg.font.Font(path if os.path.exists(path) else None, size)


def label(x, y, s, color=fg, size=14, mono=False, bold=False):
    screen.blit(font(size, mono, bold).render(s, True, color), (x, y))


def box(rect, color, r=10):
    pg.draw.rect(screen, color, rect, border_radius=r)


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
    global vita, start, request, off, last, lcd, remote_focus
    release_power = False
    mouse_key = 0
    tabs.clear()
    selected = 0
    tab_notice = ""
    if vita is not None:
        vita.close()
    LOGGER.info("ARM reset, simulated peripherals")
    vita = Vita(sd_path=sd_path, auto_tmp=sd_path is not None)
    start = pg.time.get_ticks()
    sync_at = start + 60000
    request = NetPump(pool)
    off = False
    last = -1
    lcd = None
    remote_focus = True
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
    global off, sync_at, release_power
    if off:
        return
    vita.call("schedule", pg.time.get_ticks() - start)
    if release_power:
        vita.power_pressed = False
        release_power = False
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


def display():
    global last, lcd
    tab = active_tab()
    screen.fill(bg)
    label(28, 16, "PiOS", green, 25, False, True)
    label(105, 25, "VITA IV   /   tty1", fg, 14, True)
    box((303, 16, 85, 34), "#263447")
    label(318, 23, "Restart", fg, 13)
    label(434, 24, "Emulated ARM  ·  Linux bridge", blue, 14)
    label(682, 24, "Tab: LCD   Ctrl+Tab: tabs", muted, 14, True)
    box((28, 72, 360, 632), panel, 18)
    label(48, 86, "LCD    160 × 128", muted, 13, True)
    label(243, 86, "F2  " + ("RGB565" if native else "Smooth"), blue, 13, True)
    box((44, 114, 328, 264), "#03070b")
    if not off:
        if last != vita.frames:
            last = vita.frames
            if native or any(vita.cpu.mem_read(vita.addr["fb_owner"], 4)):
                raw = pg.Surface((128, 160), depth=16, masks=(0xF800, 0x7E0, 0x1F, 0))
                raw.get_buffer().write(bytes(vita.pixels()))
                lcd = pg.transform.scale(
                    pg.transform.rotate(raw, 90), (320, 256)
                ).convert()
            else:
                lcd = pg.Surface((320, 256))
                face = font(18, True, False)
                for x, y, text, rgb in vita.lines:
                    color = (
                        (rgb >> 11) * 255 // 31,
                        ((rgb >> 5) & 63) * 255 // 63,
                        (rgb & 31) * 255 // 31,
                    )
                    for i, ch in enumerate(text):
                        glyph = face.render(ch, True, color)
                        lcd.blit(glyph, (2 * x + 12 * i, 2 * y - 1))
                if vita.cursor_x >= 0:
                    pg.draw.rect(lcd, (74, 251, 0), (2 * vita.cursor_x, 230, 2, 20))
        lcd.set_alpha(36 + int(219 * (vita.light / 100) ** 0.4))
        screen.blit(lcd, (48, 118))
    else:
        label(135, 225, "Powered off", muted, 20)
    buttons = []
    # The central rocker is one physical group with separate matrix codes.
    mouse = pg.mouse.get_pos()
    for x, y, code, caption, color in (
        (48, 389, 8, "Scroll", fg),
        (266, 389, 9, "Delete", fg),
        (48, 437, 1, "Tab", green),
        (266, 437, 2, "Cancel", "#ff9494"),
    ):
        rect = pg.Rect(x, y, 102, 42)
        box(rect, "#384b62" if rect.collidepoint(mouse) else "#223044")
        if code in (8, 9):
            pg.draw.line(screen, color, (x + 40, y + 9), (x + 62, y + 9), 2)
        else:
            pg.draw.arc(screen, color, (x + 41, y + 8, 20, 10), 0.2, 2.95, 3)
        label(
            x + 51 - font(13, False, False).size(caption)[0] // 2,
            y + 16,
            caption,
            color,
            13,
        )
        buttons.append((rect, code))
    box((157, 389, 102, 90), "#223044", 15)
    for i, code in enumerate((4, 13, 5)):
        rect = pg.Rect(158, 390 + 30 * i, 100, 29)
        if rect.collidepoint(mouse) or code == 13:
            box(rect, "#384b62" if rect.collidepoint(mouse) else "#101923", 12)
        if code == 13:
            label(199, 424, "OK", fg, 14, True, True)
        else:
            y = rect.centery
            direction = 1 if code == 4 else -1
            pg.draw.lines(
                screen,
                blue,
                False,
                [
                    (197, y + 4 * direction),
                    (208, y - 3 * direction),
                    (219, y + 4 * direction),
                ],
                3,
            )
        buttons.append((rect, code))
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
            "delete",
            "space",
            "send",
        ]
    ):
        x, y = 48 + i % 3 * 109, 490 + i // 3 * 51
        rect = pg.Rect(x, y, 102, 44)
        key = "123456789*0#"[i]
        box(rect, "#384b62" if rect.collidepoint(pg.mouse.get_pos()) else "#223044")
        label(x + 12, y + 8, key, green if i == 11 else fg, 19, True, True)
        label(x + 35, y + 12, desc, muted, 13)
        buttons.append((rect, ord(key)))
    box((406, 72, 506, 632), panel, 18)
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


def main():
    global native, last, mouse_key, release_power, remote_focus, selected
    reset()
    while True:
        tick()
        buttons = display()
        if os.getenv("PIOS_PREVIEW"):
            pg.image.save(screen, "build/emulator.png")
            native = True
            last = -1
            display()
            pg.image.save(pg.transform.scale(lcd, (160, 128)), "build/lcd.png")
            break
        for event in pg.event.get():
            tab = active_tab()
            if event.type == pg.QUIT:
                vita.close()
                LOGGER.info("emulator stopped")
                raise SystemExit
            if (event.type == pg.KEYDOWN and event.key == pg.K_F2) or (
                event.type == pg.MOUSEBUTTONDOWN
                and event.button == 1
                and pg.Rect(240, 80, 120, 32).collidepoint(event.pos)
            ):
                native = not native
                last = -1
                continue
            if event.type == pg.WINDOWFOCUSLOST or (
                event.type == pg.MOUSEBUTTONUP and event.button == 1
            ):
                release_power = True
                if mouse_key:
                    if event.type == pg.WINDOWFOCUSLOST and mouse_key in (1, 13):
                        # Losing focus must never submit a pending OK or trigger Tab.
                        vita.events.append(0)
                    vita.events.append(-mouse_key)
                    mouse_key = 0
            if event.type == pg.MOUSEBUTTONDOWN and event.button == 1:
                if pg.Rect(303, 16, 85, 34).collidepoint(event.pos):
                    reset()
                elif not off:
                    if pg.Rect(28, 72, 360, 632).collidepoint(event.pos):
                        remote_focus = False
                    elif pg.Rect(406, 72, 506, 632).collidepoint(event.pos):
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
                                release_power = False
                                vita.power_pressed = True
                            elif isinstance(cmd, int):
                                if cmd in (1, 4, 5, 13):
                                    mouse_key = cmd
                                vita.events.append(cmd)
                            else:
                                send(cmd)
            if event.type == pg.KEYDOWN and not off:
                ctrl_mod = bool(event.mod & pg.KMOD_CTRL)
                if event.key == pg.K_TAB:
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
                        vita.events.append(CTRL_CODES[event.key])
                    continue
                if event.key in (pg.K_UP, pg.K_DOWN):
                    up = event.key == pg.K_UP
                    if not remote_focus:
                        # Pygame handles repeat for the PC keyboard.
                        code = 4 if up else 5
                        vita.events.extend([code, -code])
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
                        vita.events.append(6 if left else 7)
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
                    vita.events.append(ord("#"))
                elif event.key == pg.K_F1:
                    vita.events.append(8)
                elif event.key == pg.K_BACKSPACE:
                    vita.events.append(9)
                elif (
                    not ctrl_mod
                    and len(event.unicode) == 1
                    and 32 <= ord(event.unicode) < 127
                ):
                    vita.events.append(0x100 + ord(event.unicode))
        clock.tick(30)


if __name__ == "__main__":
    main()
