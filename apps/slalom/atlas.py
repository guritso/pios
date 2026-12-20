"""Bake original hand-directed course terrain, flat-shaded materials and horizons."""
import math
import struct
import sys
from pathlib import Path

W, H, ROWS, LANES = 256, 64, 832, 14
OFF = [-208,-124,-82,-55,-36,-23,-14,14,23,36,55,82,124,208]
# name / sky zenith / horizon / mountain / grass / ridge / asphalt / gate
THEMES = [
    ("SOLSTICE",(23,26,77),(255,158,101),(91,72,126),(87,135,131),(180,116,110),(57,55,91),(111,255,219)),
    ("AZURE",(24,68,120),(153,239,236),(74,128,165),(64,136,121),(116,172,170),(49,66,89),(255,204,90)),
    ("EMBER",(52,23,66),(255,116,68),(146,68,78),(160,84,67),(224,142,79),(72,48,64),(92,250,236)),
    ("CIRRUS",(47,70,133),(217,242,255),(116,145,184),(125,167,174),(214,224,222),(67,78,107),(255,150,70)),
    ("ORBIT",(10,12,43),(103,80,157),(58,54,108),(78,76,130),(135,107,167),(49,41,78),(112,255,195)),
    ("VERDANT",(29,61,92),(231,217,158),(104,133,135),(78,137,92),(146,158,113),(50,65,75),(255,164,98))]
TILE = struct.Struct("<hhhBB14h14H")
FOOT = struct.Struct("<4sHHIIII")
SKY = W*H*2
BLOCK = SKY+ROWS*TILE.size

def rgb(c):
    r,g,b = (max(0,min(255,round(x))) for x in c)
    return (r>>3)<<11 | (g>>2)<<5 | b>>3

def mix(a,b,t):
    return tuple(x+(y-x)*t for x,y in zip(a,b))

def tint(c,s):
    return tuple(x*s for x in c)

def wrapdist(a,b):
    return min((a-b)%W,(b-a)%W)

def sky(theme):
    name,top,base,ridge,*_ = THEMES[theme]
    out=bytearray()
    sx=(47+theme*31)%W; sy=(14,16,22,12,18,20)[theme]
    stars={(int((i*83+5*theme)%W),int((i*47+13*theme)%33)) for i in range(43)}
    for y in range(H):
        for x in range(W):
            angle=x*2*math.pi/W
            dye=((x&1)^((y&1)<<1))*.27
            c=mix(top,base,(y/H)**.78)
            dx=wrapdist(x,sx); dy=y-sy
            if (x,y) in stars and theme in (0,4): c=mix(c,(242,240,211),.55)
            if dx*dx+dy*dy < (9+(theme%3))**2:
                c=mix((255,241,183),(255,151,104), max(0,min(1,(dy+10)/20)))
                if theme==4: c=mix((175,180,242),(227,124,174),(dy+10)/22)
            if theme==4 and abs(y-sy-(x-sx)*.23)<1.2 and abs(x-sx)<20:
                c=(215,164,217)
            for layer in range(3):
                q=angle+.61*theme+.54*layer
                height=(43+layer*6
                    +math.sin(q*3+theme)*4+math.sin(q*5+.31*layer)*2.4
                    -abs(math.sin(q*(5+layer)+.59))*6
                    -abs(math.sin(q*(9-layer)))*2)
                if y>=height:
                    c=mix(ridge,base,.57-.17*layer)
            out+=struct.pack("<H",rgb(tuple(a+dye for a in c)))
    return out

def road(i,t):
    q=i/64
    return round(30*math.sin(q*(.63+t*.06)+.5*t)+16*math.sin(q*1.51+.9*t)+6*math.sin(q*2.7)), round(3*math.sin(q*1.86+t)+6*math.sin(q*.74+t/2))

def track(t):
    out=bytearray(); th=THEMES[t]; sp=(34,31,29,27,26,24)[t]
    for i in range(ROWS):
        center,y=road(i,t)
        # The gate sequence forms three intentional manoeuvres per phrase:
        # alternating chicanes, a held outside line, and a two-sided switch.
        n=i//sp; q=n%12
        pattern=(-4,5,-8,8, 9,9,4,-2, -10,8,2,-7)
        g=pattern[(q+2*t)%len(pattern)]
        # A nearby first gate immediately shows the line through the canyon.
        isgate=(i==12 or (i>=sp and i%sp==0 and i<ROWS-18))
        # Provide scenic gates before the start and after the finish only as road.
        half=9-t//2
        hs=[]
        for j,x in enumerate(OFF):
            side=1 if x>0 else -1; d=abs(x); f=max(0,(d-23)/175)
            phase=i/23+side*1.7+.75*t
            ridg=(8+22*abs(math.sin(phase*.16+side))+
                  15*abs(math.sin(phase*.51+.82*j))+7*math.cos(phase*1.19+side*j))
            h=y+round(f**.72*ridg + max(0,(d-78)/160)*9)
            if d in (14,23): h=y
            hs.append(h)
        cols=[]
        for j in range(13):
            distance=(abs(OFF[j])+abs(OFF[j+1]))*.5
            d=hs[j+1]-hs[j]
            if j==6: base=th[6]
            elif j in (5,7): base=mix(th[4],th[6],.46)
            elif distance>60: base=th[5]
            else: base=th[4]
            s=1 + .07*math.sin(i*.082+j*.68+t) - .013*d + .04*math.sin(i*.021+t*5+j)
            cols.append(rgb(tint(base,max(.57,min(1.31,s)))))
        cols.append(rgb(mix(th[7],(250,245,230),.2+.2*math.sin(i*.09))))
        out+=TILE.pack(center,y,g,half,int(isgate),*hs,*cols)
    return out

def make(engine):
    out=bytearray(engine); at=len(out)
    for t in range(len(THEMES)):
        out+=sky(t)
        out+=track(t)
    return out+FOOT.pack(b"SLM3",1,len(THEMES),ROWS,BLOCK,at,SKY)

def check(data):
    magic,version,nt,n,block,at,skybytes=FOOT.unpack_from(data,len(data)-FOOT.size)
    assert (magic,version,nt,n,block,skybytes)==(b"SLM3",1,len(THEMES),ROWS,BLOCK,SKY)
    assert len(data)==at+block*nt+FOOT.size and data[:4]==b"\x7fELF"
    for i in range(nt):
        p=at+i*block
        # Every block is a real RGB565 panorama or complete traversable geometry.
        assert len(set(struct.iter_unpack("<H",data[p:p+SKY])))>48
        rows=list(TILE.iter_unpack(data[p+SKY:p+block]))
        assert len(rows)==ROWS and sum(bool(r[4]) for r in rows)>=23
        assert all(r[3] >=6 and min(r[5:19]) >= -10 and max(r[5:19])<110 for r in rows)
    print(f"{nt} complete courses; {nt*ROWS} terrain cross-sections; {nt*SKY} bytes of sky, {nt*ROWS*TILE.size} bytes of geometry/materials, {at} bytes ELF; package {len(data)} bytes")

if __name__=="__main__":
    mode=sys.argv[1]
    if mode=="reciprocal":
        Path(sys.argv[2]).write_text("static const unsigned short inv[2048] = {\n"+",\n".join(",".join(str(32768//n if n else 0) for n in range(i,i+16)) for i in range(0,2048,16))+"\n};\n")
    elif mode=="pack":
        data=make(Path(sys.argv[2]).read_bytes()); check(data); Path(sys.argv[3]).write_bytes(data)
    elif mode=="check": check(Path(sys.argv[2]).read_bytes())
    else: raise SystemExit(2)
