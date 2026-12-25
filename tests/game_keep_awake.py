"""Ensure actual published game ELFs use the generic opt-in ioctl."""
import os,subprocess,tempfile
from pathlib import Path
from arm import Vita
from pyfatfs.PyFatFS import PyFatFS

build=Path(os.environ["PIOS_APP_BUILD"])
with tempfile.TemporaryDirectory(dir="build") as d:
    card=Path(d)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as fs:
        fs.writebytes("breakout.elf",(build/"breakout.elf").read_bytes())
        fs.writebytes("slalom.elf",(build/"slalom/slalom.elf").read_bytes())
        fs.writebytes("torus.elf",(build/"torus.elf").read_bytes())
        fs.makedirs("/etc/pios");fs.writebytes("/etc/pios/display.conf",b"dim=1\noff=3\n")
    v=Vita(card,auto_tmp=True,block_clock=True)
    now=0
    def step(n,*keys):
        global now
        v.events.extend(keys)
        for _ in range(n):
            now+=10;v.call("schedule",now)
    def own(name="fb_owner"):return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    def cmd(s):
        v.cpu.mem_write(v.buffer,s.encode()+b"\0")
        v.call("shell_service",0,v.buffer,v.buffer+256)
    try:
        step(30)
        for app in ("breakout","slalom","torus"):
            for allow in (False,True):
                cmd("DISPLAY=:0 /sd/"+app+".elf"+(" --allow-sleep" if allow else ""))
                step(120)
                owner=own();assert owner and own("input_owner"),(app,allow,v.lines)
                assert v.call("display_idle_inhibitor")== (0 if allow else owner),(app,allow,owner)
                step(350)
                assert own()==owner
                if allow:assert v.light==0,(app,allow,v.light)
                else:assert v.light>0,(app,allow,v.light)
                # Explicitly wake the display for the next intentional key, without inserting text.
                v.call("display_idle_activity")
                step(20,9,-9)
                assert own()==0 and v.call("display_idle_inhibitor")==0,(app,allow,v.lines)
                print(f"PASS {app}: {'normal timeout' if allow else 'foreground keep awake'}, release on exit",flush=True)
    finally:v.close()
