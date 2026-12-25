"""Real ARM LCDC pending/retirement/rotation with synthetic bus, not panel Hz."""
import sys,struct
from pathlib import Path
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR,UC_ARM_REG_PC
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
v=Vita();c=v.cpu
base,lcm,panel,timer=0x20d00000,0x20800000,0x60000000,0x8100300c
raw=base+0x11c
for a,n in ((base,4096),(lcm,4096),(panel,4096),(panel+0x20000,4096),(0x81003000,4096),(0x20500000,12288)):
    c.mem_map(a,n)
sysdata=v.addr["sys_data"]
v.put(sysdata+4,0x65620001);c.mem_write(sysdata+8,struct.pack("<4H",128,160,128,160))
c.mem_write(sysdata+0x11c,b"\1");v.put(sysdata+0x124,0x7c89f0)
setup=v.addr.get("lcd_setup")
v.put(v.addr["lcd_setup.1"] if setup is None else setup+4,panel)
def clean(cpu,addr,size,data):cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
pc=v.addr["clean_dcache"];c.hook_add(UC_HOOK_CODE,clean,None,pc,pc)
def word(p):return int.from_bytes(c.mem_read(p,4),"little")
def field(n):return word(v.addr[n])
def ms(n):v.put(timer,n);v.put(v.addr["uptime_ms"],n)
def timing():
    v.call("display_timing_read",v.buffer)
    return struct.unpack("<8I",c.mem_read(v.buffer,32))
def scenes():
    v.call("display_status_read",v.buffer)
    return struct.unpack("<7I",c.mem_read(v.buffer,28))[2]
def queue(p):
    target=field("back")
    c.mem_write(writebuf,bytes(p))
    assert v.call("fb_write",writebuf,40960)==40960
    v.call("refresh")
    return target
def retire():
    v.put(lcm,0);v.put(raw,1);v.call("refresh");v.put(raw,0)
def at(frame,i):return struct.unpack_from("<H",frame,2*i)[0]
try:
    v.put(v.addr["platform"],0)
    assert v.call("display_mode",3)==3
    ms(0);v.call("refresh");v.call("refresh")
    assert word(base)&8
    ms(10);retire()
    assert v.call("fb_open",900)==0
    writebuf=v.call("malloc",40960);assert writebuf
    if "console_boot" in v.addr:v.put(v.addr["console_boot"],0)
    v.call("display_set_fps",20)
    a=bytearray(b"\x00\xf8"*20480)
    b=bytearray(b"\xe0\x07"*20480)
    struct.pack_into("<H",b,2,0x001f)
    start=timing();ms(100);src=queue(a)
    assert timing()[2]==start[2]+1 and timing()[3]==start[3]
    assert word(base+0x24)<<2==src and scenes()==0
    old=bytes(c.mem_read(src,40960))
    ms(110);v.put(lcm,2);dest=queue(b)
    assert src!=dest and bytes(c.mem_read(src,40960))==old
    # Request opposite landscape via the same pending field the API sets.
    v.put(v.addr["requested_rotation"],3)
    packet=struct.pack("<6HI",1,1,8,11,2,1,0)+b"\xff\xff\x1f\x00"
    c.mem_write(v.buffer,packet)
    assert v.call("overlay_write",v.buffer,len(packet))==len(packet)
    v.put(raw,1);ms(120);v.call("refresh")
    assert field("rotation")==1 and timing()[3]==start[3]
    assert bytes(c.mem_read(src,40960))==old
    # The completed transfer is retired now, but the global 20fps rule
    # keeps the next scene (and overlay) queued until 150 ms.
    ms(125);retire()
    assert field("rotation")==3 and timing()[3]==start[3]+1
    assert timing()[2]==start[2]+1 and scenes()==1
    ms(149);v.call("refresh");assert timing()[2]==start[2]+1
    ms(150);v.call("refresh")
    assert timing()[2]==start[2]+2 and timing()[3]==start[3]+1
    front=word(base+0x24)<<2
    assert front==dest
    physical=bytes(c.mem_read(front,40960))
    assert at(physical,20479-255)==0x001f
    assert at(physical,(159-8)*128+11)==0xffff
    assert at(physical,(159-9)*128+11)==0x001f
    capture=v.call("malloc",40960);assert capture
    assert v.call("display_capture",capture)==0
    logical=bytes(c.mem_read(capture,40960))
    assert at(logical,1)==0x001f and at(logical,11*160+8)==0xffff
    # Switch from landscape to portrait while an old transfer owns the
    # immutable front. The new native surface must retain exact pixels.
    v.put(lcm,2);ms(155)
    assert v.call("fb_set_geometry",(128<<16)|160)==0
    portrait=bytearray(b"\x34\x12"*20480)
    struct.pack_into("<H",portrait,2*20479,0xf800)
    nextbuf=queue(portrait)
    v.call("display_rotation_request",0)
    v.call("overlay_close")
    v.put(raw,1);v.call("refresh")
    assert field("rotation")==3 and nextbuf!=front
    assert bytes(c.mem_read(front,40960))==physical
    ms(160);retire()
    assert field("rotation")==0 and timing()[3]==start[3]+2 and scenes()==2
    assert timing()[2]==start[2]+2
    ms(199);v.call("refresh");assert timing()[2]==start[2]+2
    ms(200);v.call("refresh")
    assert timing()[2]==start[2]+3
    assert bytes(c.mem_read(word(base+0x24)<<2,40960))==bytes(portrait)
    assert v.call("display_capture_native",capture,1)==0
    assert bytes(c.mem_read(capture,40960))==bytes(portrait)
    ms(210);retire();assert timing()[3]==start[3]+3 and scenes()==3
    print("ARM LCDC: busy DMA preserved old front/rotation, retirement counted exactly, FPS pacing, rotated overlay, cross-aspect native portrait and captures correct")
finally:v.close()
