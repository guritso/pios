"""Exercise real ARM geometry, retained surfaces, partial page presents and capture."""
import os, struct, sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita

v=Vita()
c=v.cpu
N=20480
FB_BYTES=N*2
LEGACY=(160,128)
PORTRAIT=(128,160)
def call(name,*args):
    n=v.call(name,*args,instruction_limit=120000000)
    return n-2**32 if n>=2**31 else n
def word(name):return int.from_bytes(c.mem_read(v.addr[name],4),"little")
def array(p):return list(struct.unpack("<20480H",c.mem_read(p,FB_BYTES)))
def pixels(w,h):return [1+((x*37+y*153+y*x*7)%65534) for y in range(h) for x in range(w)]
def write(p,data):c.mem_write(p,struct.pack("<20480H",*data))
def packed(w,h):return w<<16|h
def actual(r):return LEGACY if r&1 else PORTRAIT
def pos(r,x,y):
    if r==0:return y*128+x
    if r==1:return x*128+127-y
    if r==2:return 20479-y*128-x
    return (159-x)*128+y
def fit(src,sw,sh,dw,dh):
    w,h=dw,dh
    if dw*sh>dh*sw:w=dh*sw//sh
    elif dw*sh<dh*sw:h=dw*sh//sw
    ox,oy=(dw-w)//2,(dh-h)//2
    out=[0]*(dw*dh)
    for y in range(h):
        for x in range(w):
            out[(y+oy)*dw+x+ox]=src[(y*sh//h)*sw+x*sw//w]
    return out
def physical(src,w,h,r):
    out=[0]*N
    for y in range(h):
        for x in range(w):out[pos(r,x,y)]=src[y*w+x]
    return out
def check(src,sw,sh,r):
    dw,dh=actual(r)
    expected=fit(src,sw,sh,dw,dh)
    assert call("display_capture_native",out,1+r)==0
    assert array(out)==expected,("native capture",r,sw,sh)
    assert list(struct.unpack("<20480H",v.display_source))==physical(expected,dw,dh,r),("physical",r,sw,sh)
    assert call("display_capture",out)==0
    assert array(out)==fit(expected,dw,dh,*LEGACY),("legacy capture",r,sw,sh)
    assert call("display_capture_native",out,1+(r+1)%4)==-11
    call("display_info_read",v.buffer)
    info=struct.unpack("<10I",c.mem_read(v.buffer,40))
    assert info[:7]==(1,128,160,dw,dh,r*90,1),info

try:
    ptr=call("malloc",FB_BYTES);out=call("malloc",FB_BYTES)
    assert ptr and out
    assert call("fb_open",900)==0
    assert call("fb_get_geometry")==packed(*LEGACY)
    assert call("fb_set_geometry",packed(128,128))==-22
    call("refresh")
    src=pixels(*LEGACY);write(ptr,src)
    assert call("fb_write",ptr,FB_BYTES)==FB_BYTES
    call("refresh")
    for r in (1,0,2,3,1):
        call("display_rotation_request",r*90);call("refresh")
        check(src,*LEGACY,r)
    assert call("fb_get_geometry")==packed(*LEGACY)
    assert call("fb_set_geometry",packed(*PORTRAIT))==0
    portrait=pixels(*PORTRAIT);write(ptr,portrait)
    call("display_rotation_request",0);call("refresh")
    assert call("fb_write",ptr,FB_BYTES)==FB_BYTES;call("refresh")
    for r in (0,2,1,3,0):
        call("display_rotation_request",r*90);call("refresh")
        check(portrait,*PORTRAIT,r)
    # Exact native overlay coordinates and stale version handling.
    packet=struct.pack("<6HI",2,1,126,158,2,2,1)+struct.pack("<4H",0xff00,0xf800,0x07e0,0xf81f)
    c.mem_write(v.buffer,packet);assert call("overlay_open",901)==0
    assert call("overlay_write",v.buffer,len(packet))==len(packet);call("refresh")
    assert call("display_capture_native",out,1)==0
    overlay=portrait[:];overlay[158*128+126:158*128+128]=[0xff00,0xf800]
    overlay[159*128+126:159*128+128]=[0x07e0,0xf81f]
    assert array(out)==overlay
    call("display_rotation_request",180);call("refresh")
    assert call("overlay_write",v.buffer,len(packet))==-11
    check(portrait,*PORTRAIT,2)
    # Legacy overlay follows the same exact viewport sample mapping.
    call("display_rotation_request",0);call("refresh")
    packet=struct.pack("<6HI",1,1,77,62,4,3,0)+struct.pack("<12H",*range(0x7800,0x780c))
    c.mem_write(v.buffer,packet)
    assert call("overlay_write",v.buffer,len(packet))==len(packet);call("refresh")
    assert call("display_capture_native",out,1)==0
    expected=portrait[:];vp=fit([0 if not (77<=x<81 and 62<=y<65) else 0x7800+(y-62)*4+x-77 for y in range(128) for x in range(160)],160,128,128,160)
    for i,p in enumerate(vp):
        if p:expected[i]=p
    assert array(out)==expected
    call("overlay_close");call("refresh")
    check(portrait,*PORTRAIT,0)
    # Page-backed direct path: both axes, mismatch and nonadjacent rows.
    pages=[call("malloc",4096) for _ in range(10)]
    assert all(pages)
    table=call("malloc",40);rows=call("malloc",20)
    c.mem_write(table,struct.pack("<10I",*pages))
    for r,geometry in [(0,PORTRAIT),(2,PORTRAIT),(1,LEGACY),(3,LEGACY),(0,LEGACY),(1,PORTRAIT)]:
        call("display_rotation_request",r*90);call("refresh")
        sw,sh=geometry;src=pixels(sw,sh)
        data=struct.pack("<20480H",*src)
        for i,page in enumerate(pages):c.mem_write(page,data[i*4096:(i+1)*4096])
        c.mem_write(rows,struct.pack("<5I",*(0xffffffff for _ in range(5))))
        assert call("fb_write_pages",table,rows,packed(sw,sh))==0;call("refresh")
        check(src,sw,sh,r)
        dirty=[0]*5
        for y in (0,13,77,sh-1):
            dirty[y>>5]|=1<<(y&31)
            for x in (0,17,sw-1):src[y*sw+x]^=0xffff
        data=struct.pack("<20480H",*src)
        for i,page in enumerate(pages):c.mem_write(page,data[i*4096:(i+1)*4096])
        c.mem_write(rows,struct.pack("<5I",*dirty))
        assert call("fb_write_pages",table,rows,packed(sw,sh))==0;call("refresh")
        check(src,sw,sh,r)
    print("PASS four orientations native and legacy, precise physical/capture pixels, lossless retained source, stale overlay flags, legacy overlay fit, geometry bounds, page-backed partial updates")
finally:v.close()
