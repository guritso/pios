"""Actual PiOS fd path: local simulation has no sensor, remote is denied.
The physical driver shares the tested model and never fabricates frames.
"""
import os
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita

v=Vita(build=os.environ.get("PIOS_ARM_BUILD","build"),native_clock=False)
try:
    v.call("schedule",1)
    local=v.call("proc_by_pid",1)
    assert local and v.call("tty_local_control",local)
    v.cpu.mem_write(v.buffer,b"/dev/video0\0")
    assert v.call("fd_open",local,v.buffer,0)==2**32-19
    assert v.call("fd_open",local,v.buffer,1)==2**32-22
    remote_pid=v.call("tty_session_exec",0,0)
    assert 0<remote_pid<2**31
    remote=v.call("proc_by_pid",remote_pid)
    assert remote and not v.call("tty_local_control",remote)
    v.cpu.mem_write(v.buffer,b"/dev/video0\0")
    assert v.call("fd_open",remote,v.buffer,0)==2**32-13
finally:
    v.close()
print("ARM video fd: no simulated frame, flags and remote open denial PASS")
