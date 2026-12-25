"""Verify foreground framebuffer keep-awake leases on the actual ARM scheduler."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from pyfatfs.PyFatFS import PyFatFS
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
with tempfile.TemporaryDirectory(dir="build") as td:
    card=Path(td)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as f:
        f.writebytes("/idleprobe.elf",Path("build/idleprobe.elf").read_bytes())
        f.makedir("/root");f.makedirs("/etc/pios")
        f.writebytes("/etc/pios/display.conf",b"dim=1\noff=3\n")
    v=Vita(card,build=os.getenv("PIOS_ARM_BUILD","build"),block_clock=True)
    def get(name):return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    now=0
    def step():
        global now
        now+=8; v.call("schedule",now); v.call("proc_run")
    try:
        v.call("fstab_boot")
        for _ in range(25):step()
        baseline=v.call("page_free_count")
        for k in "/sd/idleprobe.elf":v.events.extend([256+ord(k),-(256+ord(k))]);step();step()
        v.events.extend([13,-13])
        acquired=False
        for _ in range(5000):
            step()
            if get("wm_owner"):acquired=True
            if acquired and not get("wm_owner") and get("proc_count")==1:break
        for _ in range(15):step()
        assert acquired, v.lines[-16:]
        remaining=v.call("page_free_count")
    finally:v.close()
    with PyFatFS(str(card), read_only=True) as f:
        names=f.listdir("/")
        result_path=next((n for n in names if n.casefold()=="idleresult"),None)
        assert result_path,(names,v.lines[-16:],baseline,remaining)
        result=f.readbytes("/"+result_path).decode()
        assert f.readbytes("/etc/pios/display.conf")==b"dim=1\noff=3\n"
    assert result.endswith("PASS\n"), (result, v.lines[-16:])
    assert remaining==baseline,(baseline,remaining)
    print(result+"All physical pages reclaimed:",baseline)
