"""Launch a real server and clients on the local seat of a disposable ARM machine."""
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
    with PyFatFS(str(card)) as f: f.writebytes("/wmprobe.elf",Path("build/wmprobe.elf").read_bytes())
    v=Vita(card,build=os.getenv("PIOS_ARM_BUILD","build"),block_clock=True)
    def get(name):return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    now=0
    def step():
        global now
        now+=8; v.call("schedule",now); v.call("proc_run")
    try:
        for _ in range(25):step()
        baseline=v.call("page_free_count")
        for k in "/sd/wmprobe.elf":v.events.extend([256+ord(k),-(256+ord(k))]);step();step()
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
        result_path=next((n for n in names if n.casefold()=="wmresult"),None)
        assert result_path,(names,v.lines[-16:],baseline,remaining)
        result=f.readbytes("/"+result_path).decode()
    assert result.endswith("PASS\n"), (result, v.lines[-16:])
    assert remaining==baseline,(baseline,remaining)
    print(result+"All physical pages reclaimed:",baseline)
