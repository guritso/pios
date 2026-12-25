"""Persistent four-way policy and resident console reflow on actual ARM."""
import os,struct,subprocess,sys,tempfile
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita

def info(v):
    v.call("display_info_read",v.buffer)
    return struct.unpack("<10I",v.cpu.mem_read(v.buffer,40))
def orientation(v,degrees):
    i=info(v)
    dims=(160,128) if degrees in (90,270) else (128,160)
    assert i[1:6]==(128,160,*dims,degrees),i
def check_bounds(v,degrees):
    width,height=(160,128) if degrees in (90,270) else (128,160)
    for x,y,text,color in v.lines:
        assert x>=0 and y>=0 and x+len(text)*6<=width and y+12<=height,(x,y,text,color,degrees)
    assert any(y==height-14 and "$" in txt for x,y,txt,c in v.lines),v.lines

with tempfile.TemporaryDirectory(dir="build") as d:
    card=Path(d)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as f:
        f.makedir("/root");f.makedirs("/etc/pios")
        f.writebytes("/etc/pios/display.conf",b"dim=0\noff=0\nrotation=0\n")
        f.writebytes("/etc/motd",b"Welcome portrait fixture")
    v=Vita(card);now=0
    def step(event=None):
        global now
        if event is not None:v.events.append(event)
        now+=40;v.call("schedule",now)
    def cmd(text):
        for ch in text:step(256+ord(ch))
        step(13);step(-13)
        for _ in range(20):step()
        v.call("refresh")
    try:
        v.call("fstab_boot")
        for _ in range(10):step()
        v.call("refresh")
        orientation(v,0);check_bounds(v,0)
        cmd("echo ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")
        assert "ABCDEFGHIJKLMNOPQRSTU" in [row[2] for row in v.lines],v.lines
        assert "VWXYZ0123456789" in [row[2] for row in v.lines],v.lines
        v.call("display_rotation_request",90);v.call("refresh")
        orientation(v,90);check_bounds(v,90)
        assert "ABCDEFGHIJKLMNOPQRSTUVWXYZ" in [row[2] for row in v.lines],v.lines
        assert "0123456789" in [row[2] for row in v.lines],v.lines
        for degrees in (270,180,0,90,180):
            cmd("display rotation "+str(degrees))
            orientation(v,degrees);check_bounds(v,degrees)
        cmd("display rotation 45")
        orientation(v,180)
    finally:v.close()
    with PyFatFS(str(card)) as f:
        assert b"rotation=180\n" in f.readbytes("/etc/pios/display.conf")
    v=Vita(card)
    try:
        v.call("fstab_boot");v.call("schedule",100);v.call("refresh")
        orientation(v,180);check_bounds(v,180)
    finally:v.close()
print("PASS persistent four-way policy, invalid angles rejected, native TTY reflow/prompt bounds and reboot")
