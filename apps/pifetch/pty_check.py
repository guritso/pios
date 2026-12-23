"""Exercise the packaged ELF through real PiOS ARM PTYs, independent of SSH."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

from arm import Vita
from pyfatfs.PyFatFS import PyFatFS


def check(v):
    sid = v.command("@open").split()[1]

    def rpc(s):
        return v.command("@s" + sid + ":" + s)

    def exchange(data=b""):
        collected = bytearray()
        for _ in range(300):
            rep = rpc("@io" + data[:54].hex())
            assert rep[0] in "+-", rep
            data = data[int(rep[1:3], 16):]
            collected.extend(bytes.fromhex(rep[3:]))
            if not data and collected.endswith(b" $ "):
                return bytes(collected).replace(b"\r", b"")
        raise AssertionError(collected)

    for cols in (26, 80):
        assert rpc(f"@pty 0018{cols:04x}") == "OK"
        if cols == 26:
            exchange()
        data = exchange(b"/sd/pifetch.elf\r")
        assert b"\x1b[36m" in data and b"Unicorn (emu)" in data, data
        lines = re.sub(rb"\x1b\[[\d;]*m", b"", data).splitlines()[1:-1]
        assert lines and all(len(row) <= cols for row in lines), (cols, lines)
        assert (b"  .'___" in b"\n".join(lines)) == (cols == 80), lines
        print(f"ARM remote PTY, {cols}x24:\n" + b"\n".join(lines).decode())
    exchange(b"export NO_COLOR=1\r")
    raw = exchange(b"/sd/pifetch.elf\r")
    assert b"Unicorn" in raw and b"\x1b[" not in raw, raw


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        card = Path(temp) / "card.img"
        subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True, capture_output=True)
        with PyFatFS(str(card)) as fs:
            fs.writebytes("/pifetch.elf", Path("build/pifetch.elf").read_bytes())
        vita = Vita(card, auto_tmp=True, block_clock=True,
                    build=os.environ.get("PIOS_PTY_TEST_BUILD", "build-legacy"))
        try:
            check(vita)
        finally:
            vita.close()
