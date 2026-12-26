"""Check FAT file filters beyond the pipe buffering limit on ARM."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from tty_wire import foreground_id, pending_status

with tempfile.TemporaryDirectory() as temp:
    card = Path(temp) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
    # Needle straddles a 512-byte read, line straddles 4096. Also test
    # another long matching line at EOF, and no matches across newlines.
    matched = b"a" * 501 + b"NEEDLE-ACROSS" + b"x" * 4200 + b"\n"
    final = b"q" * 4200 + b"NEEDLE-ACROSS" + b"tail"
    head = b"ignored\n"
    other = b"s" * 4400 + b"\nNEEDLE-\nACROSS\n"
    src = head + matched + other + final
    terminated = b"first\n" + b"x" * 4400 + b"\nsecond\n\n"
    empty_arg = b"a\0b\n\nc"
    forward = b"start\nsecond\n" + b"l" * (33 * 1024)
    expected = {
        "grep": matched + final,
        "tail": b"ACROSS\n" + final,
        "term": b"second\n\n",
        "all": terminated,
        "none": b"",
        "empty": empty_arg,
        "long": forward[len(b"start\n"):],
        "blank": b"\n",
    }
    with PyFatFS(str(card)) as fs:
        for name, data in (("src", src), ("lf", terminated), ("emptypat", empty_arg),
                           ("forward", forward), ("blankline", b"\n")):
            fs.writebytes(name, data)

    vita = Vita(card, build=os.getenv("PIOS_TEST_BUILD", os.getenv("PIOS_ARM_BUILD", "build-legacy")))
    try:
        def run(command):
            reply = vita.command(command)
            ticket = foreground_id(reply)
            if ticket:
                for tick in range(1, 2000):
                    if tick % 10 == 0:
                        now = int.from_bytes(vita.cpu.mem_read(vita.addr["uptime_ms"], 4), "little")
                        vita.call("schedule", now + 20)
                    reply = vita.command("@wait " + ticket)
                    if pending_status(reply) is None:
                        break
                else:
                    raise AssertionError((command, "not finished"))
            assert reply.rstrip() in ("", "OK", "done"), (command, reply)

        assert vita.command("mount /sd") == "OK"
        run("grep -F NEEDLE-ACROSS /sd/src >/sd/grep")
        run("tail -n 2 /sd/src >/sd/tail")
        run("tail -2 /sd/lf >/sd/term")
        run("tail -100 /sd/lf >/sd/all")
        run("tail -0 /sd/lf >/sd/none")
        run("grep '' /sd/emptypat >/sd/empty")
        run("tail -n 2 /sd/forward >/sd/long")
        run("tail -1 /sd/blankline >/sd/blank")
    finally:
        vita.close()
    with PyFatFS(str(card)) as fs:
        entries = {name.lower(): name for name in fs.listdir("/")}
        for name, wanted in expected.items():
            assert fs.readbytes(entries[name]) == wanted, name
    subprocess.run(["fsck.fat", "-n", card], check=True)
print("ARM FAT grep/tail long files, matches across read boundaries, empty lines, binary bytes, EOF and fallback OK")
