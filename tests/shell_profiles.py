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
        fs.writebytes("/teste.sh", b'echo "hello world"\n')
        fs.writebytes("/child.sh", b'#!/bin/sh\ncd /sd\nCHILD=only\necho "$1 $2 $#"\nexit 7\n')
        fs.writebytes("/binary.sh", b"echo unsafe\n\x00\xff")
        fs.writebytes("/badutf8.sh", b"echo unsafe\n\xff")
        fs.writebytes("/badelf", b"\x7fELF\x01\x01\x01\x00")
        fs.writebytes("/other.sh", b"#!/bin/other\necho unsupported\n")
        # A full file with a torn final line must roll over without
        # executing input or joining the suffix to a new command.
        tail = b"\necho seed\necho torn"
        fs.writebytes("/root/.sh_history", b"x"*(32768-len(tail))+tail)
        def snapshot():
            return {p: fs.readbytes(p) for p in fs.walk.files() if p != "/root/.sh_history"}
        before = snapshot()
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
        assert cmd(a, "./teste.sh").strip() == "hello world"
        assert cmd(a, "sh /sd/teste.sh").strip() == "hello world"
        assert cmd(b, "cd /root") == ""
        assert cmd(b, "/sd/child.sh one two").strip() == "one two 2"
        assert cmd(b, "echo $?") == "7"
        assert cmd(b, "pwd") == "/root"
        assert cmd(b, "echo $CHILD") == ""
        assert cmd(a, "./teste.sh | wc -c").strip() == "12"
        assert "unsafe" not in cmd(a, "./binary.sh")
        assert "unsafe" not in cmd(a, "sh /sd/binary.sh")
        assert "unsafe" not in cmd(a, "./badutf8.sh")
        assert cmd(a, "echo $?") != "0"
        assert "EINVAL" in cmd(a, "./badelf")
        assert "unsupported" not in cmd(a, "./other.sh")
        if v.session is not None:
            sid = v.command("@open").split()[1]
            def rpc(line):
                return v.command("@s" + sid + ":" + line)
            def send(data, until):
                received = bytearray()
                for _ in range(150):
                    reply = rpc("@io" + data[:54].hex())
                    assert reply[0] in "+-", reply
                    ack = int(reply[1:3], 16)
                    data = data[ack:]
                    received.extend(bytes.fromhex(reply[3:]))
                    if not data and until in received: return bytes(received)
                raise AssertionError(received)
            assert rpc("@pty 00180050") == "OK"
            send(b"", b"/tmp $ ")
            assert b"hello world\r\n" in send(b"/sd/teste.sh\r", b"/tmp $ ")
            assert b"hello world\r\n" in send(b"sh /sd/teste.sh\r", b"/tmp $ ")
            send(b"echo persist\r", b"/tmp $ ")
            send(b" echo private\r", b"/tmp $ ")
            assert cmd(b, "echo shared") == "shared"
            sid = v.command("@open").split()[1]
            assert rpc("@pty 00180050") == "OK"
            send(b"", b"/tmp $ ")
            assert b"echo shared" in send(b"\x1b[A", b"echo shared")
            assert b"echo persist" in send(b"\x1b[A", b"echo persist")
    finally:
        v.close()
    with PyFatFS(str(card)) as fs:
        assert snapshot() == before, "startup files or unrelated files changed"
        history = fs.readbytes("/root/.sh_history")
        assert len(history) < 32768 and b"echo seed\n" in history, history[-300:]
        assert b"echo torn" not in history and b"echo private" not in history
        assert b"ORDER=system" not in history and b"CHILD=only" not in history
        if v.session is not None:
            assert history.endswith(b"echo persist\necho shared\n"), history[-300:]
        # Edited or copied in above the cap: still loads, and the next
        # command brings it back under the cap instead of being dropped.
        fs.writebytes("/root/.sh_history", b"echo old\n" * 5000 + b"echo recent\necho torn")
    v = Vita(card)
    try:
        if v.session is not None:
            sid = v.command("@open").split()[1]
            assert rpc("@pty 00180050") == "OK"
            send(b"", b"$ ")
            # Up steps over a repeated command once.
            send(b"echo twice\r", b"$ ")
            send(b"echo twice\r", b"$ ")
            assert b"echo twice" in send(b"\x1b[A", b"echo twice")
            assert b"echo recent" in send(b"\x1b[A", b"echo recent")
        a = v.call("tty_vt_prepare", 0)
        # Consecutive repeats are stored once; a shared suffix is not a repeat.
        for word in ("rolled", "rolled", "x echo rolled", "rolled", "rolled"):
            assert cmd(a, "echo " + word) == word
    finally:
        v.close()
    with PyFatFS(str(card)) as fs:
        history = fs.readbytes("/root/.sh_history")
        assert len(history) < 32768, len(history)
        assert history.startswith(b"echo old\n"), history[:60]
        assert history.endswith(b"echo old\necho recent\n"
                                + (b"echo twice\n" if v.session is not None else b"")
                                + b"echo rolled\necho x echo rolled\necho rolled\n"), history[-90:]

print("ARM shell login profiles, ENV, dot, script child mode and format fallback passed")
