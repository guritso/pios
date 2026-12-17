"""Desktop front end. The LCD and command responses come from build/pios.bin."""

import os
import textwrap
from concurrent.futures import ThreadPoolExecutor
from functools import lru_cache

import pygame as pg
from arm import Vita
from bridge import clock_request, fetch
from diagnostics import LOGGER, configure
from emu_socket import Console
from storage import default_image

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


def reset():
    global live, due
    live = ""
    due = 0
    global sync_at, commands, depth, saved, release_power
    global caret, saved_caret, mouse_key
    caret = saved_caret = mouse_key = 0
    commands = []
    depth = 0
    saved = ""
    release_power = False
    global vita, start, request, off, last, lcd, remote_focus, draft, log, awaiting_ping
    awaiting_ping = False
    if vita is not None:
        vita.close()
    LOGGER.info("ARM reset, simulated peripherals")
    vita = Vita(sd_path=sd_path)
    start = pg.time.get_ticks()
    sync_at = start + 60000
    request = None
    off = False
    last = -1
    lcd = None
    remote_focus = True
    draft = ""
    log = []
    send("tty")


def send(command, repeat=False):
    global live, due
    if live and not repeat:
        return
    global off, awaiting_ping, depth
    if not commands or commands[-1] != command:
        commands.append(command)
        del commands[:-16]
    depth = 0
    if command == "top":
        log.clear()
    if not repeat or command == "top":
        log.extend(
            (row, green)
            for row in textwrap.wrap("$ " + command, 46, drop_whitespace=False)
        )
    reply = "EINVAL" if command.startswith("@") else vita.command(command)
    if reply == "\x1b[2J\x1b[H":
        log.clear()
        return
    awaiting_ping = (
        command == "ping" or command.startswith("ping ")
    ) and reply == "queued: ping status"
    if (
        repeat
        and command in ("df", "df -h")
        and log
        and log[-1][0].startswith("SD scan ")
    ):
        log.pop()
    if (
        awaiting_ping
        or (command == "top" and reply.startswith("top "))
        or (command in ("df", "df -h") and reply.startswith("SD scan "))
    ):
        live = command
        due = pg.time.get_ticks() + 1000
    else:
        live = ""
    if awaiting_ping:
        return
    for part in reply.splitlines():
        log.extend((row, fg) for row in textwrap.wrap(part, 46, drop_whitespace=False))
    del log[:-20]
    off = bool(vita.cpu.mem_read(vita.addr["shutdown_pending"], 1)[0])


def tick():
    global request, off, awaiting_ping, sync_at, release_power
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
    if request and request.done():
        vita.command("@data " + request.result())
        request = None
        if awaiting_ping:
            status = vita.command("ping status")
            if status != "pending":
                log.extend((row, fg) for row in textwrap.wrap(status, 46))
                del log[:-20]
                awaiting_ping = False
    if live and not awaiting_ping and pg.time.get_ticks() >= due:
        send(live, True)
    if awaiting_ping and not vita.cpu.mem_read(vita.addr["fetch"], 1)[0]:
        log.append((vita.command("ping status"), fg))
        del log[:-20]
        awaiting_ping = False
    if not request and vita.cpu.mem_read(vita.addr["fetch"], 1)[0]:
        name = vita.command("@poll")
        if name:
            request = pool.submit(fetch, name)


def display():
    global last, lcd
    screen.fill(bg)
    label(28, 16, "PiOS", green, 25, False, True)
    label(105, 25, "VITA IV   /   tty1", fg, 14, True)
    box((303, 16, 85, 34), "#263447")
    label(318, 23, "Restart", fg, 13)
    label(434, 24, "Emulated ARM  ·  Linux bridge", blue, 14)
    label(706, 24, "Tab   Switch terminal", muted, 14, True)
    box((28, 72, 360, 632), panel, 18)
    label(48, 86, "LCD    160 × 128", muted, 13, True)
    label(243, 86, "F2  " + ("RGB565" if native else "Smooth"), blue, 13, True)
    box((44, 114, 328, 264), "#03070b")
    if not off:
        if last != vita.frames:
            last = vita.frames
            if native:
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
    label(428, 88, "Remote terminal", fg, 17, False, True)
    label(790, 92, "remote", blue, 14, True)
    box((424, 130, 470, 476), "#090f17")
    for i, (row, color) in enumerate(log):
        label(438, 144 + i * 20, row, color, 15, True)
    first = max(0, min(len(draft) - 43, caret - 5))
    prompt = "$ " + draft[first : first + 43]
    if live:
        prompt = "Ctrl+C to stop"
    label(438, 570, prompt if not off else "Disconnected", green, 15, True)
    if remote_focus and not live and not off and pg.time.get_ticks() % 1000 < 500:
        x = 438 + font(15, True, False).size(prompt[: 2 + caret - first])[0]
        pg.draw.rect(screen, green, (x, 573, 2, 16))
    label(
        428,
        617,
        "Keyboard active in " + ("remote" if remote_focus else "tty1"),
        muted,
        14,
    )
    for i, cmd in enumerate(["help", "ps", "ls /", "ping", "dmesg"]):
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
        "← →  Edit    ↑ ↓  History" if remote_focus else "OK: edit  Tab: Ctrl",
        muted,
        14,
        True,
    )
    pg.display.flip()
    return buttons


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
            if event.key == pg.K_TAB:
                remote_focus = not remote_focus
                continue
            ctrl_mod = bool(event.mod & pg.KMOD_CTRL)
            if remote_focus and live:
                if ctrl_mod and event.key == pg.K_c:
                    live = ""
                    awaiting_ping = False
                    log.append(("^C", green))
                    del log[:-20]
                continue
            if event.key in (pg.K_HOME, pg.K_END) or (
                ctrl_mod and event.key in CTRL_CODES
            ):
                if remote_focus:
                    if event.key in (pg.K_a, pg.K_HOME):
                        caret = 0
                    elif event.key in (pg.K_e, pg.K_END):
                        caret = len(draft)
                    elif event.key == pg.K_LEFT:
                        caret = word_left(draft, caret)
                    elif event.key == pg.K_RIGHT:
                        caret = word_right(draft, caret)
                    elif event.key in (pg.K_w, pg.K_BACKSPACE):
                        pos = word_left(draft, caret)
                        draft = draft[:pos] + draft[caret:]
                        caret = pos
                    elif event.key == pg.K_u:
                        draft = draft[caret:]
                        caret = 0
                    elif event.key == pg.K_k:
                        draft = draft[:caret]
                    elif event.key == pg.K_c:
                        depth = 0
                        draft = ""
                        caret = 0
                    elif event.key == pg.K_l:
                        log.clear()
                else:
                    vita.events.append(CTRL_CODES[event.key])
                continue
            if event.key in (pg.K_UP, pg.K_DOWN):
                up = event.key == pg.K_UP
                if not remote_focus:
                    # Pygame handles repeat for the PC keyboard.
                    code = 4 if up else 5
                    vita.events.extend([code, -code])
                elif up and depth < len(commands):
                    if not depth:
                        saved = draft
                        saved_caret = caret
                    depth += 1
                    draft = commands[-depth]
                    caret = len(draft)
                elif not up and depth:
                    depth -= 1
                    draft = commands[-depth] if depth else saved
                    caret = len(draft) if depth else saved_caret
                continue
            if event.key in (pg.K_LEFT, pg.K_RIGHT):
                left = event.key == pg.K_LEFT
                if remote_focus:
                    caret = max(0, min(len(draft), caret + (-1 if left else 1)))
                else:
                    vita.events.append(6 if left else 7)
                continue
            if remote_focus:
                if event.key in (pg.K_RETURN, pg.K_KP_ENTER) and draft.strip():
                    send(draft.strip())
                    draft = ""
                    caret = 0
                elif event.key == pg.K_BACKSPACE:
                    if caret:
                        draft = draft[: caret - 1] + draft[caret:]
                        caret -= 1
                elif event.key == pg.K_ESCAPE:
                    depth = 0
                    draft = ""
                    caret = 0
                elif (
                    not ctrl_mod
                    and len(event.unicode) == 1
                    and 32 <= ord(event.unicode) < 127
                    and len(draft) < 111
                ):
                    draft = draft[:caret] + event.unicode + draft[caret:]
                    caret += 1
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
