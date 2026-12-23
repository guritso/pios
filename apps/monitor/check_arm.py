"""Actual Monitor ELF, signed local install, disposable FAT16 card."""
from pathlib import Path
import ctypes
import hashlib
import struct
import subprocess
import tempfile
import zlib

from pyfatfs.PyFatFS import PyFatFS
from arm import Vita

BUILD = Path("build")


def png(data, target):
    rows = bytearray()
    for y in range(128):
        rows.append(0)
        for x in range(160):
            c = struct.unpack_from("<H", data, 2 * (y * 160 + x))[0]
            rows.extend(((c >> 11) * 255 // 31, ((c >> 5) & 63) * 255 // 63,
                         (c & 31) * 255 // 31))
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind+body))
    target.write_bytes(b"\x89PNG\r\n\x1a\n" +
                       chunk(b"IHDR", struct.pack(">IIBBBBB",160,128,8,2,0,0,0)) +
                       chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def fixture(folder):
    library = folder / "sign.so"
    subprocess.run(["cc", "-shared", "-fPIC", "crypto/monocypher.c", "-o", library], check=True)
    signer = ctypes.CDLL(str(library))
    key, public, sig = (ctypes.create_string_buffer(n) for n in (64,32,64))
    signer.crypto_eddsa_key_pair(key,public,ctypes.create_string_buffer(bytes(range(32))))
    card = folder / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],check=True,capture_output=True)
    data = (BUILD / "monitor.elf").read_bytes()
    digest = hashlib.blake2b(data,digest_size=32).digest()
    index = struct.pack("<8sII", b"PIOSIDX2", 1, 1) + struct.pack(
        "<61s10sxI32s4x", b"monitor", b"1.0.0", len(data), digest)
    signer.crypto_eddsa_sign(sig,key,index,len(index))
    registry = struct.pack("<III",0x31474b50,1,1)+struct.pack("<II61s3x",1,1,b"monitor")
    with PyFatFS(str(card)) as f:
        f.makedirs("/PIOS-TMP/PKG")
        f.writebytes("/PIOS-TMP/OWNER.PIO",b"PiOS temporary volume v1\r\n")
        f.writebytes("/PIOS-TMP/PKG/00000001.ELF",data)
        f.writebytes("/PIOS-TMP/PKG/00000001.IDX",index+sig.raw)
        f.writebytes("/PIOS-TMP/PKG/STATE1.DB",registry+hashlib.blake2b(registry,digest_size=32).digest())
    return card, public.raw


def exercise(light, folder):
    card, public = fixture(folder)
    v = Vita(card, block_clock=True)
    v.cpu.mem_write(v.addr["repo_source"], struct.pack("<81s32s3xI", b"http://offline.invalid", public,1))
    v.call("fstab_boot")
    now = 0
    def pump(n=25):
        nonlocal now
        for _ in range(n):
            now+=20
            v.call("schedule", now)
    def tap(k,n=25):
        v.events.extend([k,-k]); pump(n)
    def capture():
        assert v.call("display_capture",ptr)==0
        return bytes(v.cpu.mem_read(ptr,40960))
    def owner(name):
        return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    def pix(data,x,y):
        return struct.unpack_from("<H",data,2*(y*160+x))[0]
    ptr=v.call("malloc",40960)
    assert ptr
    try:
        pump()
        command=f"DISPLAY=:0 /bin/monitor {'--light' if light else '--dark'}"
        v.cpu.mem_write(v.buffer,command.encode()+b"\0")
        pid=v.call("tty_session_exec",v.buffer,0)
        assert 0<pid<0x80000000,pid
        pump(80)
        initial=capture()
        assert owner("fb_owner") and owner("fb_owner")==owner("input_owner")
        accent=0x046e if light else 0x5e9c
        assert pix(initial,3,15)==accent,(hex(pix(initial,3,15)),v.lines[-10:])
        assert pix(initial,0,0)==(0xe75d if light else 0x0844)
        png(initial,BUILD/f"monitor-{'light' if light else 'dark'}.png")
        tap(ord("6")); tasks=capture()
        assert tasks!=initial and pix(tasks,60,15)==accent
        png(tasks,BUILD/f"monitor-tasks-{'light' if light else 'dark'}.png")
        pump(80)
        assert owner("fb_owner")
        tap(ord("6")); disks=capture()
        assert disks!=tasks and pix(disks,105,15)==accent
        png(disks,BUILD/f"monitor-storage-{'light' if light else 'dark'}.png")
        tap(ord("4")); assert pix(capture(),60,15)==accent
        tap(9);pump(35)
        assert owner("fb_owner")==0 and owner("input_owner")==0,v.lines[-10:]
        assert v.call("tty_session_result",2)==0
    finally:
        v.call("tty_session_close",2);v.call("free",ptr);v.close()


for light in (False, True):
    with tempfile.TemporaryDirectory(dir=BUILD) as td:
        exercise(light,Path(td))
print("ARM Monitor: signed install, real process/memory/disk syscalls, dark/light themes, tabs, periodic refresh, seat release")
