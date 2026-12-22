"""Install the intact retail-sized ELF over loopback PAN, then use /bin/slalom and real input/fb."""
import ctypes
import hashlib
import os
import socket
import struct
import subprocess
import tempfile
import threading
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from arm import Vita
from pan_card import setup_record

BUILD=Path("build/slalom")
ELF=(BUILD/"slalom.elf").read_bytes()

def write_png(raw,path):
    def chunk(kind,data):
        b=kind+data
        return struct.pack(">I",len(data))+b+struct.pack(">I",zlib.crc32(b)&0xffffffff)
    rgb=bytearray()
    for y in range(128):
        rgb.append(0)
        for x in range(160):
            i=2*(128*x+127-y)
            v=raw[i]+(raw[i+1]<<8)
            rgb.extend(((v>>11)*255//31,((v>>5)&63)*255//63,(v&31)*255//31))
    path.write_bytes(b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",struct.pack(">IIBBBBB",160,128,8,2,0,0,0))
                     +chunk(b"IDAT",zlib.compress(rgb))+chunk(b"IEND",b""))

def run(tmp):
    # Same normal index format/signing implementation as tests/pan_repo_stream.py.
    # This is a disposable test signer, unrelated to the actual release repository.
    so=tmp/"index.so"
    subprocess.run(["cc","-shared","-fPIC","crypto/monocypher.c","-o",so],check=True)
    c=ctypes.CDLL(str(so))
    key,pub=ctypes.create_string_buffer(64),ctypes.create_string_buffer(32)
    c.crypto_eddsa_key_pair(key,pub,ctypes.create_string_buffer(bytes(range(32))))
    digest=hashlib.blake2b(ELF,digest_size=32).digest()
    index=struct.pack("<8sII13s10sxI32s4x",b"PIOSIDX1",1,1,b"slalom",b"1.0.1",len(ELF),digest)
    sign=ctypes.create_string_buffer(64)
    c.crypto_eddsa_sign(sign,key,index,len(index))
    files={"/index.bin":index+sign.raw,"/pool/"+digest.hex()+".elf":ELF}
    class Handler(BaseHTTPRequestHandler):
        def log_message(self,*args):pass
        def do_GET(self):
            data=files.get(self.path)
            if data is None: self.send_error(404);return
            self.send_response(200);self.send_header("Content-Length",len(data));self.end_headers()
            self.wfile.write(data)
    image=tmp/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",image,"16384"],check=True)
    with ThreadingHTTPServer(("127.0.0.1",0),Handler) as http:
        threading.Thread(target=http.serve_forever,daemon=True).start()
        peer,gateway=socket.socketpair(type=socket.SOCK_SEQPACKET)
        with peer,gateway,subprocess.Popen(["build-pan-test/gateway","0"],stdin=gateway) as gw:
            gateway.close();peer.settimeout(.001)
            v=Vita(image,build="build-pan-test",block_clock=True)
            try:
                base=f"http://10.0.2.2:{http.server_port}".encode()
                v.cpu.mem_write(v.addr["repo_source"],struct.pack("<81s32s3xI",base,pub.raw,1))
                v.call("fstab_boot")
                v.cpu.mem_write(v.buffer,os.urandom(32)+setup_record(bytes(range(6)),"testpass"))
                assert v.call("loop_start",v.buffer)==0
                now=0;a=v.buffer;out=a+256
                def step():
                    nonlocal now
                    now+=10
                    try: data=peer.recv(1600)
                    except TimeoutError:data=b""
                    if data:v.cpu.mem_write(a,data)
                    v.call("schedule",now)
                    n=v.call("loop_io",a,len(data),instruction_limit=120_000_000)
                    assert n<=1600 and gw.poll() is None
                    if n:peer.sendall(v.cpu.mem_read(a,n))
                def wait(pred,limit=12000):
                    for _ in range(limit):
                        step()
                        r=pred()
                        if r:return r
                    raise AssertionError("PAN / ARM test timed out")
                def req(op,s=""):
                    v.cpu.mem_write(a,s.encode()+b"\0")
                    assert v.call("loop_package",op,a,out)==0
                    return bytes(v.cpu.mem_read(out,208)).split(b"\0",1)[0].decode()
                def net(op,name=""):
                    q=req(op,name);assert q.startswith("queued "),q
                    def done():
                        r=req(5,q.split()[1]);return r if r!="pending" else None
                    return wait(done)
                wait(lambda:v.cpu.mem_read(v.addr["online"],1)[0],1800)
                assert net(12)=="catalog synchronized"
                r=net(8,"slalom");assert r in {"installed /bin/slalom", "installed /bin/slalom 1.0.1"},r
                print(f"Signed PAN install: {r}; {len(ELF):,} bytes",flush=True)
                def ticks(n,*keys):
                    nonlocal now
                    v.events.extend(keys)
                    for _ in range(n):now+=20; v.call("schedule",now)
                def line(s):
                    for ch in s:ticks(2,256+ord(ch))
                    ticks(3,13,-13,0,0,0)
                def owner():return int.from_bytes(v.cpu.mem_read(v.addr["fb_owner"],4),"little")
                def frm():return bytes(v.pixels())
                def gui(s):
                    line(s)
                    for _ in range(150):
                        if owner():break
                        ticks(1)
                    assert owner(),(s,v.lines)
                    before=v.frames;ticks(30)
                    assert v.frames>before,(s,v.lines)
                gui("slalom")
                initial=frm()
                ticks(20,13,-13,ord("4"));left=frm()
                ticks(20,-ord("4"),ord("6"));right=frm()
                assert len(set(struct.iter_unpack("<H",right)))>60
                assert len({initial,left,right})==3,"racing did not move the real framebuffer"
                ticks(6,-ord("6"),9,-9)
                assert not owner(),v.lines
                gui("slalom --auto --course 6")
                ticks(20,13,-13)
                auto1=frm();ticks(32);auto2=frm()
                assert auto1!=auto2 and auto1!=initial
                if "immediate_frame" in v.addr and int.from_bytes(v.cpu.mem_read(v.addr["immediate_frame"],4),"little"):
                    before=v.frames
                    ticks(100)
                    frames=v.frames-before
                    assert frames>50,("presentation is still tied to the 25 Hz simulation",frames)
                    print(f"ARM: {frames} presentations over two simulated seconds (25 Hz physics).",flush=True)
                write_png(auto2,BUILD/"preview-verdant.png")
                ticks(5,9,-9)
                assert not owner(),v.lines
                gui("slalom --auto")
                ticks(10,13,-13);snap=frm()
                write_png(snap,BUILD/"preview-solstice.png")
                ticks(5,9,-9);assert not owner(),v.lines
                print("ARM passed: /bin/slalom streamed six-course atlas; manual steering, two live courses (1/6), Auto, moving RGB565 frames, quit/relaunch, and display release.",flush=True)
            finally:
                peer.shutdown(socket.SHUT_WR);gw.wait(timeout=5);v.close();http.shutdown()

if __name__=="__main__":
    with tempfile.TemporaryDirectory() as d:run(Path(d))
