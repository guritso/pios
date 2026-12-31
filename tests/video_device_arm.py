"""Actual PiOS fd path: local simulation has no sensor, remote is denied.
The physical driver shares the tested model and never fabricates frames.
"""
import os
import struct
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0,UC_ARM_REG_PC,UC_ARM_REG_LR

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
    # In V2, exercise the real descriptor/controller state machine up to
    # the first scheduler MMIO step. Model only a visible input target;
    # no simulated camera registers or image are introduced.
    if "video_control" in v.addr:
        # Model a timer only; camera registers are intentionally unmapped.
        def timer(cpu,pc,size,data):
            cpu.reg_write(UC_ARM_REG_R0,0x12345678)
            cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
        timer_addr=v.addr["sys_timer_ms"]
        v.cpu.hook_add(UC_HOOK_CODE,timer,None,timer_addr,timer_addr)
        v.put(v.addr["platform"],0)
        fd=v.call("fd_open",local,v.buffer,0)
        assert 0<=fd<16
        pages=v.call("page_free_count")
        assert v.call("fd_open",local,v.buffer,0)==2**32-16
        v.put(v.addr["input_owner"],1)
        v.put(v.addr["locked"],1)
        assert v.call("video_control",1,0x5602,0,0)==2**32-11
        assert v.call("page_free_count")==pages
        v.put(v.addr["locked"],0)
        assert v.call("video_control",1,0x5602,0,0)==0
        assert v.call("page_free_count")==pages-76
        assert v.call("video_control",1,0x5601,0,v.buffer)==0
        info=struct.unpack("<8Ii2I",v.cpu.mem_read(v.buffer,44))
        assert info[:6]==(1,240,320,0x59565955,153600,1)
        assert v.call("fd_read",local,fd,v.buffer,4)==2**32-11
        v.put(v.addr["locked"],1)
        assert v.call("fd_read",local,fd,v.buffer,4)==2**32-13
        assert v.call("video_control",1,0x5604,0,0)==0
        assert v.call("page_free_count")==pages
        assert v.call("fd_close",local,fd)==0
        print("ARM V2 video: exclusive, modeled focus/lock, nonblocking, ABI size, 76-page reserve/release PASS")
finally:
    v.close()
print("ARM video fd: no simulated frame, flags and remote open denial PASS")
