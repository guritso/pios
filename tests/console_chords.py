"""Hardware-event integration for the physical seat; only a disposable card is used."""
import subprocess
import sys
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from proc import compile_user_elf
from tty_wire import foreground_id

SOS, UP, DOWN, OK, GREEN, BACK = 0x2b, 4, 5, 13, 1, 9

# Check bytes read by a real raw-mode program, not decoded key names.
probe = compile_user_elf(r'''
void _start(void) {
    struct term { unsigned iflag, oflag, lflag; unsigned char cc[8]; } t; unsigned saved;
    if (svc3(52, 0, 0x5401, (uint32_t)(uintptr_t)&t)) sys_exit(41);
    saved = t.lflag; t.lflag &= ~10u;
    if (svc3(52, 0, 0x5402, (uint32_t)(uintptr_t)&t)) sys_exit(42);
    static const char want[] = "\033[A\033[D\033[C\033[B\033[H\033[F\033[5~\033[6~\na2";
    int ok = 1;
    for (unsigned i = 0; i < sizeof(want)-1; i++) {
        char c;
        if (sys_read(0, &c, 1) != 1 || c != want[i]) { ok = 0; break; }
    }
    t.lflag = saved; svc3(52, 0, 0x5402, (uint32_t)(uintptr_t)&t);
    const char *msg = ok ? "raw bytes OK" : "raw bytes BAD";
    sys_write(1, msg, ok ? 12 : 13);
    sys_exit(!ok);
}
''')

def run(v):
    now = 0
    def step(dt=40, event=None):
        nonlocal now
        if event is not None:
            v.events.append(event)
        now += dt
        v.call("schedule", now)

    def tap(k):
        if isinstance(k, str):
            k = ord(k)
        step(event=k)
        step(event=-k)

    def type_text(text):
        for c in text:
            step(event=256+ord(c))

    def chord(k):
        step(event=SOS)
        tap(k)
        step(event=-SOS)

    def display():
        v.call("refresh")
        return [text for _, _, text, _ in v.lines]

    def journal():
        reply = v.command("cat /proc/console-actions")
        ticket = foreground_id(reply)
        if ticket:
            for _ in range(50):
                reply = v.command("@wait "+ticket)
                if reply.startswith("done\n"):
                    reply = reply[5:]
                    break
        return reply.strip().splitlines()

    step()
    assert display()[-1] == "~ $ ", display()
    type_text("echo $HOME"); tap(OK)
    assert display()[-2:] == ["/root", "~ $ "], display()
    type_text("cd /sd"); tap(OK)
    assert display()[-2:] == ["~ $ cd /sd", "/sd $ "], display()
    assert v.lines[-1][1] - v.lines[-2][1] == 16, v.lines
    type_text("cd"); tap(OK)
    assert display()[-2:] == ["/sd $ cd", "~ $ "], display()
    assert journal() == ["v1 0"]
    tap("0"); tap("0")
    assert "  " in display(), display()
    step(event=0x103)
    step(event=ord("*")); step(600); step(event=-ord("*"))
    assert any(line.startswith("Symbol 1/") for line in display()), display()
    tap(DOWN); tap("6"); tap(OK)
    assert "-" in display(), display()
    step(event=0x103)
    type_text("draft-one")
    chord("2")
    assert "draft-one" not in display()
    type_text("tty"); tap(OK)
    assert "tty2" in display(), display()
    type_text("draft-two")
    chord("3"); type_text("tty"); tap(OK)
    assert "tty3" in display(), display()
    chord("4"); type_text("tty"); tap(OK)
    assert "tty4" in display(), display()
    chord("2")
    assert "draft-two" in display(), display()
    chord(OK)
    assert "draft-one" in display(), display()
    chord("#")
    type_text("nothere")
    chord("#")
    assert "draft-one" in display() and "nothere" not in "".join(display())
    chord(DOWN); assert v.light == 45
    chord(UP); assert v.light == 55
    chord("0")
    chord("5")
    for key in [OK, "4", "6", UP, DOWN]:
        tap(key)
    tap(BACK)
    assert journal() == ["v1 5", "1 play-pause", "2 previous",
                         "3 next", "4 volume-up", "5 volume-down"], journal()
    # Green can act as one-shot Fn even on matrices that cannot chord.
    step(event=GREEN); step(600); step(event=-GREEN)
    tap("0")
    assert journal()[-1] == "5 volume-down"
    assert "screenshot: not installed" in display(), display()
    assert "draft-one" in display()
    step(event=0x103)
    type_text("/sd/probe"); tap(OK)
    for _ in range(8):
        step()
    assert v.call("tty_keypad_reading", 0) == 2, display()
    tap("#")
    for c in "246817395":
        tap(c)
    tap("#")
    tap("2")
    step(710)
    step(event=ord("2")); step(600); step(event=-ord("2"))
    for _ in range(12):
        step()
    assert "raw bytes OK" in display(), display()

with tempfile.TemporaryDirectory() as tmp:
    card = Path(tmp)/"test.img"
    subprocess.run(["mkfs.fat","-C","-F","16",str(card),"16384"], check=True, capture_output=True)
    with PyFatFS(str(card)) as fs:
        fs.makedir("/root")
        fs.writebytes("/probe",probe)
    v = Vita(card)
    try:
        run(v)
    finally:
        v.close()
print("Physical-seat ARM gestures: VTs, lock, Fn fallback, local screenshot binding, five media actions and raw terminal bytes passed")
