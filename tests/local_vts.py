"""Exercise independent handset terminals using the actual ARM kernel and shell."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from tty_wire import foreground_id


def main():
    v = Vita()
    try:
        ttys = [v.call("tty_vt_prepare", i) for i in range(4)]
        assert len(set(ttys)) == 4
        assert ttys[0] == 0
        assert v.call("tty_vt_prepare", 4) & 0x80000000
        assert [v.call("tty_vt_prepare", i) for i in range(4)] == ttys

        def call_text(fn, tty, text, *args):
            v.cpu.mem_write(v.buffer, text.encode() + b"\0")
            dest = v.buffer + 256
            v.cpu.mem_write(dest, b"\0" * 208)
            v.call(fn, tty, v.buffer, *args, dest)
            return bytes(v.cpu.mem_read(dest, 208)).split(b"\0", 1)[0].decode()

        def cmd(tty, text):
            result = call_text("shell_service", tty, text)
            ticket = foreground_id(result)
            if ticket:
                for _ in range(100):
                    result = call_text("tty_foreground", tty, ticket, 0)
                    if result.startswith("done\n"):
                        return result[5:]
            return result

        for i, tty in enumerate(ttys, 1):
            assert cmd(tty, "tty") == f"tty{i}"
            assert cmd(tty, "pwd") == "/tmp"
            assert cmd(tty, "echo $HOME") == "/root"
            assert cmd(tty, f"export MARK={i}") == ""
        assert cmd(ttys[1], "cd /") == ""
        assert cmd(ttys[2], "cd /bin") == ""
        assert [cmd(t, "pwd") for t in ttys] == ["/tmp", "/", "/bin", "/tmp"]
        for i, tty in enumerate(ttys, 1):
            assert cmd(tty, "echo $MARK") == str(i)
        assert cmd(ttys[3], "export HOME=/bin") == ""
        assert cmd(ttys[3], "cd") == ""
        assert cmd(ttys[3], "pwd") == "/bin"
        assert cmd(ttys[0], "echo $HOME") == "/root"
        assert cmd(ttys[0], "cd") == "ENODEV"
        assert cmd(ttys[0], "pwd") == "/tmp"

        # A remote tab allocates a different slot and cannot reset the VTs.
        sid = v.command("@open").split()[1]
        assert v.command(f"@s{sid}:tty") == "pts1"
        v.call("tty_sessions_reset")
        assert cmd(ttys[1], "pwd") == "/"
        assert cmd(ttys[2], "echo $MARK") == "3"

        # Foreground tickets and keypad reads are scoped to the proper VT.
        jobs = []
        for tty in ttys[:2]:
            result = call_text("shell_service", tty, "cat")
            ticket = foreground_id(result)
            assert ticket, result
            jobs.append(ticket)
        assert v.call("tty_keypad_reading", ttys[0]) == 1
        assert v.call("tty_keypad_reading", ttys[1]) == 1
        assert v.call("tty_keypad_reading", ttys[2]) == 0
        assert cmd(ttys[2], "echo ready") == "ready"
        assert call_text("tty_foreground", ttys[0], jobs[1], 1) == "ENOENT"
        for i, (tty, job) in enumerate(zip(ttys[:2], jobs)):
            marker = f"vt-input-{i}"
            v.cpu.mem_write(v.buffer, marker.encode() + b"\0")
            v.call("tty_keypad_input", tty, v.buffer, 10)
            for _ in range(10):
                reply = call_text("tty_foreground", tty, job, 0)
                if marker in reply:
                    break
            else:
                raise AssertionError((marker, reply))
            v.cpu.mem_write(v.buffer, b"\0")
            v.call("tty_keypad_input", tty, v.buffer, 4)
            for _ in range(10):
                reply = call_text("tty_foreground", tty, job, 0)
                if reply.startswith("done"):
                    break
            else:
                raise AssertionError(reply)
            assert cmd(tty, "echo after") == "after"
        print("Four independent local VTs: tty names, cwd/env, remote reset and keypad queues passed")
    finally:
        v.close()


if __name__ == "__main__":
    main()
