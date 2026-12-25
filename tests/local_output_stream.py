"""Actual applets, all local VTs, exact foreground streaming and log ring."""
import os,re,subprocess,sys,tempfile
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
from tty_wire import foreground_id

with tempfile.TemporaryDirectory(dir="build") as td:
    card=Path(td)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    text=b"".join(f"{i:03d} local output stream test\n".encode() for i in range(120))
    data=bytes(range(256))*4
    with PyFatFS(str(card)) as fs:
        fs.writebytes("long.txt",text)
        fs.writebytes("binary.dat",data)
        fs.makedir("many")
        for i in range(40):fs.writebytes(f"many/f{i:02d}",b"")
    v=Vita(card,auto_tmp=True,block_clock=True,build=os.environ.get("PIOS_ARM_BUILD","build-legacy"))
    try:
        def call_text(fn,tty,command,*args):
            v.cpu.mem_write(v.buffer,command.encode()+b"\0")
            dst=v.buffer+256
            v.cpu.mem_write(dst,b"\0"*208)
            v.call(fn,tty,v.buffer,*args,dst)
            return bytes(v.cpu.mem_read(dst,208)).split(b"\0",1)[0]
        def cmd(tty,command):
            ans=call_text("shell_service",tty,command)
            ticket=foreground_id(ans.decode("ascii",errors="replace"))
            if not ticket:return ans
            output=bytearray()
            for _ in range(1000):
                ans=call_text("tty_foreground",tty,ticket,0)
                if ans.startswith(b"pending\n\x1elog "):output.extend(ans[len(b"pending\n\x1elog "):])
                elif ans.startswith(b"pending\n\x1ehex "):output.extend(bytes.fromhex(ans[len(b"pending\n\x1ehex "):].decode()))
                elif ans.startswith(b"done\n"):
                    output.extend(ans[5:]);return bytes(output)
                elif not ans.startswith(b"pending"):raise AssertionError(ans)
            raise AssertionError((command,output[-200:],ans))
        ttys=[v.call("tty_vt_prepare",i) for i in range(4)]
        for tty in ttys: assert cmd(tty,"echo ready")==b"ready"
        for i,tty in enumerate(ttys):
            got=cmd(tty,"cat /sd/long.txt")
            assert got==text,(i,len(got),len(text),got[:100],got[-100:])
            assert cmd(tty,"cat /sd/long.txt 190")==text[190:]
            assert cmd(tty,"cat /sd/binary.dat")==data
            ls=cmd(tty,"ls /sd/many").splitlines()
            assert set(ls)=={f"f{n:02d}".encode() for n in range(40)},ls
            help=cmd(tty,"help")
            assert b"[offset" not in help and b"cat" in help.split() and b"uptime" in help.split(),help
            for app in ("ps","procs"):
                table=cmd(tty,app)
                assert len(table)>208 and table.count(b" sh")>=4 and b"omitted" not in table,table
            for n in range(70):
                v.cpu.mem_write(v.buffer,f"{n} test local-output OK\0".encode())
                v.call("log_commit",v.buffer)
            log=cmd(tty,"dmesg")
            nums=[int(n) for n in re.findall(rb"^(\d+) test local-output OK$",log,re.M)]
            assert nums==list(range(6,70)),(i,nums,log[-240:])
            assert cmd(tty,"cat /proc/kmsg")==log
            assert cmd(tty,"dmesg --all")==log
            print(f"PASS tty{i+1}: {len(text)} text bytes, {len(data)} binary bytes, 40 files, help, 64 log records")
    finally:v.close()
