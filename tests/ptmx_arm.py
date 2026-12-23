"""Real ARM userspace master, unmodified shell, top, wait and teardown."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita

with tempfile.TemporaryDirectory(dir="build") as td:
    sd=Path(td)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",sd,"16384"],check=True,capture_output=True)
    with PyFatFS(str(sd)) as f:
        f.writebytes("/ptyprobe.elf",Path("build/ptyprobe.elf").read_bytes())
    v=Vita(sd,auto_tmp=True,block_clock=True)
    ptr=v.call("malloc",8192); assert ptr
    def advance(n):
        global now
        for _ in range(n):
            now+=5
            v.call("schedule",now); v.call("proc_run")
    now=0
    try:
        advance(15)
        baseline=v.call("page_free_count")
        v.cpu.mem_write(ptr,b"/sd/ptyprobe.elf\0")
        peer=ptr+128
        assert 0<v.call("tty_session_exec",ptr,peer)<2**31
        output=bytearray()
        private=None
        for i in range(2400):
            advance(2)
            for channel in (1,2):
                while True:
                    n=v.call("pipe_end_read",peer+4*channel,ptr+512,256)
                    if n in (0,2**32-11):break
                    assert n<=256,n
                    output.extend(v.cpu.mem_read(ptr+512,n))
            if private is None and (m:=re.search(rb"PRIVATE-PTY:(\d+)\n",output)):
                private=int(m[1])
                if v.session is not None:
                    assert v.command(f"@s{private:08x}:tty")=="ENOTCONN: terminal closed"
                else:
                    # Outer transport is pts slot 2; the probe is the sole
                    # creator of a second terminal in this fresh kernel.
                    assert v.call("tty_master_io",3,0,ptr+64,0,0,ptr+68)==2**32-22
            rc=v.call("tty_session_result",2)
            if rc!=0xffffffff:break
        assert private and rc==0 and b"PTMX-PASS" in output,(rc,bytes(output[-1200:]))
        for i in range(3): v.call("pipe_end_close",peer+i*4)
        v.call("tty_session_close",2)
        advance(5)
        assert v.call("page_free_count")==baseline, (baseline,v.call("page_free_count"))
        print("ARM PTMX: owned non-inherited master, login sh, pipeline, winsize,"
              " top quit/ISIG, output backpressure, EOF/wait, distinct PGID,"
              " waitpid(any/nohang), transport isolation, owner exit and pages OK")
    finally:
        v.call("free",ptr);v.close()
