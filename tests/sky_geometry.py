"""Verify the real optional Sky ELF in all native output orientations."""
import os, struct, subprocess, tempfile
from pathlib import Path
from arm import Vita
from pyfatfs.PyFatFS import PyFatFS

with tempfile.TemporaryDirectory() as d:
    card=Path(d)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as fs:
        fs.writebytes("sky.elf",Path("build/sky.elf").read_bytes())
    v=Vita(card,auto_tmp=True,block_clock=True)
    now=0
    def step(n,*keys):
        global now
        v.events.extend(keys)
        for _ in range(n):
            now+=10
            v.call("schedule",now)
    def word(name): return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    def command(line):
        v.cpu.mem_write(v.buffer,line.encode()+b"\0")
        v.call("shell_service",0,v.buffer,v.buffer+256)
    def pixel(raw,r,x,y):
        i=(y*128+x if r==0 else x*128+127-y if r==1 else
           20479-y*128-x if r==2 else (159-x)*128+y)
        return struct.unpack_from("<H",raw,2*i)[0]
    try:
        step(30)
        for deg in (0,90,180,270):
            r=deg//90; w,h=(160,128) if r&1 else (128,160)
            command("display rotation "+str(deg));step(15)
            assert word("rotation")==r
            command("DISPLAY=:0 /sd/sky.elf");step(140)
            assert word("fb_owner") and word("input_owner")
            raw=bytes(v.display_pixels())
            sun=(w*107+80)//160
            assert pixel(raw,r,sun,36)==0xffb0,(deg,pixel(raw,r,sun,36),word("fb_owner"),v.lines[-10:])
            assert pixel(raw,r,0,h-1)==0x194c
            step(15,ord("2"),-ord("2"))
            assert word("fb_owner")
            step(15,13,-13)
            assert not word("fb_owner") and not word("input_owner")
            print(f"PASS Sky native {deg} degrees {w}x{h}, exact sun and water pixels, owner cleanup")
    finally:v.close()
