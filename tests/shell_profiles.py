"""ARM: real login and source files, not a separate profile parser."""
import subprocess
import sys
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from tty_wire import foreground_id


with tempfile.TemporaryDirectory() as folder:
    card = Path(folder) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                   check=True, capture_output=True)
    with PyFatFS(str(card)) as fs:
        fs.makedir("/root")
        fs.makedir("/etc")
        fs.writebytes("/etc/profile", b"# common settings\nORDER=system\n")
        fs.writebytes("/root/.profile",
                      b"ORDER=$ORDER-user # ignored\nexport ENV='$HOME/.shrc'\n")
        fs.writebytes("/root/.shrc", b"ORDER=$ORDER-env\n")
        fs.writebytes("/settings.sh", b"cd /sd\nMARK='a # b'\nexport PASS=ok\n")
        fs.writebytes("/bad.sh", b"touch /tmp/source-unsafe" + b" " * 520 + b"x\n")
        fs.writebytes("/loop.sh", b". /sd/loop.sh\n")
        fs.writebytes("/status.sh", b"missing_command\nSAVED_STATUS=$?\n")
    before = card.read_bytes()
    v = Vita(card)
    try:
        def invoke(fn, tty, text, *args):
            v.cpu.mem_write(v.buffer, text.encode() + b"\0")
            dest = v.buffer + 256
            v.cpu.mem_write(dest, b"\0" * 208)
            v.call(fn, tty, v.buffer, *args, dest)
            return bytes(v.cpu.mem_read(dest, 208)).split(b"\0", 1)[0].decode()

        def cmd(tty, line):
            result = invoke("shell_service", tty, line)
            ticket = foreground_id(result)
            if ticket:
                output = ""
                for _ in range(100):
                    result = invoke("tty_foreground", tty, ticket, 0)
                    if result.startswith("done\n"):
                        return output + result[5:]
                    if result.startswith("pending\n\x1elog "):
                        output += result.split("log ", 1)[1]
                    elif result.startswith("pending\n\x1ehex "):
                        output += bytes.fromhex(result.split("hex ", 1)[1]).decode()
                raise AssertionError((line, result))
            return result

        a, b = [v.call("tty_vt_prepare", i) for i in range(2)]
        assert cmd(a, "echo $ORDER") == "system-user-env"
        assert cmd(b, "echo $ORDER") == "system-user-env"
        assert cmd(a, "echo $PROMPT_STATUS_COLOR") == "1"
        assert cmd(b, "PROMPT_STATUS_COLOR=0") == ""
        assert cmd(b, "sh -c 'echo $PROMPT_STATUS_COLOR'") == "0"
        assert cmd(a, "sh -c 'echo $ORDER'") == ""
        # Startup variables are not accidentally executed on legacy RPC.
        if v.session is not None:
            assert v.command("echo $ORDER") == ""
        assert cmd(a, ". /sd/settings.sh") == ""
        assert cmd(a, "pwd") == "/sd"
        assert cmd(a, "echo $MARK") == "a # b"
        assert cmd(a, "sh -c 'echo $PASS'") == "ok"
        assert cmd(b, "echo $MARK") == ""
        assert cmd(b, "PATH=/sd:/bin") == ""
        assert cmd(b, ". settings.sh") == ""
        assert cmd(b, "echo $MARK") == "a # b"
        assert "E2BIG" in cmd(a, ". /sd/bad.sh")
        assert "ENOENT" in cmd(a, "cat /tmp/source-unsafe")
        status = cmd(a, ". /sd/status.sh")
        assert "command not found" in status, status
        assert cmd(a, "echo $SAVED_STATUS") == "127"
        loop = cmd(a, ". /sd/loop.sh")
        assert "E2BIG" in loop, loop
        assert cmd(a, "echo alive") == "alive"
    finally:
        v.close()
    assert card.read_bytes() == before, "reading startup files changed the card"

print("ARM shell login profiles, ENV and dot: order, isolation, noninteractive behavior and errors passed")
