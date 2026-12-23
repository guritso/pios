"""Actual Files ELF, signed local install, disposable FAT16 card."""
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
    data = (BUILD / "files.elf").read_bytes()
    digest = hashlib.blake2b(data,digest_size=32).digest()
    index = struct.pack("<8sII", b"PIOSIDX2", 1, 1) + struct.pack(
        "<61s10sxI32s4x", b"files", b"1.0.1", len(data), digest)
    signer.crypto_eddsa_sign(sig,key,index,len(index))
    registry = struct.pack("<III",0x31474b50,1,1)+struct.pack("<II61s3x",1,1,b"files")
    with PyFatFS(str(card)) as f:
        f.makedirs("/PIOS-TMP/PKG")
        f.writebytes("/PIOS-TMP/OWNER.PIO",b"PiOS temporary volume v1\r\n")
        f.writebytes("/PIOS-TMP/PKG/00000001.ELF",data)
        f.writebytes("/PIOS-TMP/PKG/00000001.IDX",index+sig.raw)
        f.writebytes("/PIOS-TMP/PKG/STATE1.DB",registry+hashlib.blake2b(registry,digest_size=32).digest())
        f.makedir("/Docs")
        f.writebytes("/Docs/A.TXT",b"Hello PiOS!\nThe file stays intact.\n")
        f.makedir("/Docs/Target")
        f.writebytes("/Docs/B.TXT",b"Move this file\n")
        f.writebytes("/Docs/C.TXT",b"Delete this file only on confirmation\n")
        for i in range(10):
            f.writebytes(f"/Docs/Item{i}.TXT",f"Item {i}\n".encode())
        f.makedir("/Docs/Empty")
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
        v.events.extend([k,-k])
        pump(n)
    def capture():
        assert v.call("display_capture",ptr)==0
        return bytes(v.cpu.mem_read(ptr,40960))
    def owner(name):
        return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    def pix(data,x,y):
        return struct.unpack_from("<H",data,2*(y*160+x))[0]
    def action(index, menu_key=ord("*")):
        tap(menu_key)
        for _ in range(index):tap(5)
        tap(13)
    ptr=v.call("malloc",40960)
    assert ptr
    try:
        pump()
        command=f"DISPLAY=:0 /bin/files {'--light' if light else '--dark'} /sd/Docs"
        v.cpu.mem_write(v.buffer,command.encode()+b"\0")
        pid=v.call("tty_session_exec",v.buffer,0)
        assert 0<pid<0x80000000,pid
        pump(80)
        initial=capture()
        assert owner("fb_owner") and owner("fb_owner")==owner("input_owner")
        accent=0x046e if light else 0x5e9c
        assert pix(initial,4,35)==accent,(hex(pix(initial,4,35)),v.lines[-10:])
        assert pix(initial,0,0)==(0xe75d if light else 0x0844)
        png(initial,BUILD/f"files-{'light' if light else 'dark'}.png")
        tap(13) # A.TXT details
        detail=capture()
        assert detail!=initial
        png(detail,BUILD/f"files-info-{'light' if light else 'dark'}.png")
        tap(9)
        assert capture()==initial
        # Physical Menu opens the same action menu as '*', never root.
        tap(8)
        menu=capture()
        assert menu!=initial
        tap(9)
        assert capture()==initial
        tap(ord("*"))
        assert capture()==menu
        tap(9)
        assert capture()==initial
        tap(ord("6")) # second page
        second=capture()
        assert second!=initial and pix(second,4,35)==accent
        tap(ord("4"))
        assert capture()==initial
        action(1,8) # Physical Menu: Copy A.TXT to clipboard
        tap(5);tap(13) # Target
        empty=capture()
        assert empty!=initial
        action(3) # Paste here
        copied=capture()
        assert copied!=empty and pix(copied,4,35)==accent
        action(3) # Existing target must be refused (no overwrite)
        assert capture()!=copied
        tap(9) # return to Docs, restore Target row
        assert pix(capture(),4,49)==accent
        tap(5) # B.TXT
        action(2) # cut
        tap(4) # Target
        tap(13)
        action(3) # paste
        tap(9)
        tap(5) # B was moved; C now next row
        action(4) # Delete confirmation
        confirm=capture()
        png(confirm,BUILD/f"files-confirm-{'light' if light else 'dark'}.png")
        tap(13) # default Cancel
        assert capture()!=confirm
        action(4)
        tap(ord("6"));tap(13) # explicit Delete
        tap(ord("6"));tap(ord("6")) # page to last items
        last=capture()
        assert last!=initial
        # Back to /sd and root, then exit.
        tap(9);tap(9);tap(9)
        pump(35)
        assert owner("fb_owner")==0 and owner("input_owner")==0,v.lines[-10:]
        assert v.call("tty_session_result",2)==0
    finally:
        v.call("tty_session_close",2)
        v.call("free",ptr)
        v.close()
    with PyFatFS(str(card)) as f:
        assert f.readbytes("/Docs/A.TXT")==b"Hello PiOS!\nThe file stays intact.\n"
        names={s.upper() for s in f.listdir("/Docs")}
        assert "B.TXT" not in names and "C.TXT" not in names,names
        assert f.readbytes("/Docs/Target/A.TXT")==b"Hello PiOS!\nThe file stays intact.\n"
        assert f.readbytes("/Docs/Target/B.TXT")==b"Move this file\n"
        for i in range(10):
            assert f.readbytes(f"/Docs/Item{i}.TXT")==f"Item {i}\n".encode()


for light in (False, True):
    with tempfile.TemporaryDirectory(dir=BUILD) as td:
        exercise(light,Path(td))
print("ARM Files: signed install, dark/light themes, Menu/* equivalence, Back cancellation, paging, details, no-overwrite copy, move, cancel/confirm deletion, direct seat release")
