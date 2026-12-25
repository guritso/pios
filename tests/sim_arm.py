"""ARM applet and status ABI on Unicorn; no physical SIM emulation/claim."""
import os
import sys
from pathlib import Path
from unicorn import UC_HOOK_MEM_WRITE

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from tty_wire import foreground_id

v = Vita(build=os.environ.get("PIOS_ARM_BUILD", "build-legacy"))
try:
    writes = []
    def write(cpu, access, addr, size, value, user):
        writes.append((addr, value))
    v.cpu.hook_add(UC_HOOK_MEM_WRITE, write, None, 0x89000000, 0x89000040)
    def cmd(line):
        reply = v.command(line)
        token = foreground_id(reply)
        if not token:
            return reply
        for _ in range(100):
            reply = v.command("@wait " + token)
            if reply.startswith("done"):
                return reply.partition("\n")[2]
        raise AssertionError((line, reply))
    assert "sim" in cmd("sim --help")
    assert "unsupported here" in cmd("sim status"), cmd("sim status")
    assert cmd("sim pin") == "EINVAL"
    assert not writes, writes
    print("ARM SIM applet/status ABI: unsupported platform and rejected commands PASS")
finally:
    v.close()
