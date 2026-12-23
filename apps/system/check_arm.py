"""Actual System ELF, signed local install, disposable FAT16 card."""
from pathlib import Path
import os
import sys
import ctypes
import hashlib
import struct
import subprocess
import tempfile
import zlib

from pyfatfs.PyFatFS import PyFatFS
from arm import Vita

BUILD = Path(os.environ.get("PIOS_SYSTEM_BUILD", "build"))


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
    data = (BUILD / "system.elf").read_bytes()
    digest = hashlib.blake2b(data,digest_size=32).digest()
    index = struct.pack("<8sII", b"PIOSIDX2", 1, 1) + struct.pack(
        "<61s10sxI32s4x", b"system", b"2.1.0", len(data), digest)
    signer.crypto_eddsa_sign(sig,key,index,len(index))
    registry = struct.pack("<III",0x31474b50,1,1)+struct.pack("<II61s3x",1,1,b"system")
    with PyFatFS(str(card)) as f:
        f.makedirs("/PIOS-TMP/PKG")
        f.writebytes("/PIOS-TMP/OWNER.PIO",b"PiOS temporary volume v1\r\n")
        f.writebytes("/PIOS-TMP/PKG/00000001.ELF",data)
        f.writebytes("/PIOS-TMP/PKG/00000001.IDX",index+sig.raw)
        f.writebytes("/PIOS-TMP/PKG/STATE1.DB",registry+hashlib.blake2b(registry,digest_size=32).digest())
    return card, public.raw



def exercise(light, folder):
    card,public=fixture(folder)
    v=Vita(card,block_clock=True)
    v.cpu.mem_write(v.addr["repo_source"],struct.pack("<81s32s3xI",b"http://offline.invalid",public,1))
    v.call("fstab_boot")
    now=0
    def pump(n=25):
        nonlocal now
        for _ in range(n):
            now+=20
            v.call("schedule",now)
    def tap(k,n=25):
        v.events.extend([k,-k]);pump(n)
    def capture():
        assert v.call("display_capture",ptr)==0
        return bytes(v.cpu.mem_read(ptr,40960))
    def owner(name):
        return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    ptr=v.call("malloc",40960)
    assert ptr
    try:
        pump()
        command=f"DISPLAY=:0 /bin/system {'--light' if light else '--dark'}"
        v.cpu.mem_write(v.buffer,command.encode()+b"\0")
        assert 0<v.call("tty_session_exec",v.buffer,0)<0x80000000
        pump(80)
        home=capture()
        assert owner("fb_owner") and owner("fb_owner")==owner("input_owner")
        assert struct.unpack_from("<H",home,2*18*160)[0]==(0xe75d if light else 0x0844)
        tag="light" if light else "dark"
        png(home,BUILD/f"system-{tag}.png")
        pages = ("about","bluetooth","battery","memory","storage","lights","clock",
                 "network","services","logs","power")
        previous_home = home
        for index,name in enumerate(pages):
            if index:
                tap(5)
                active_home=capture()
                assert active_home!=previous_home,name
                previous_home=active_home
            tap(13)
            screen=capture()
            assert screen!=previous_home,name
            png(screen,BUILD/f"system-{name}-{tag}.png")
            if name=="bluetooth":
                tap(5);tap(13) # saved peers (read only)
                saved_screen=capture()
                assert saved_screen!=screen
                png(saved_screen,BUILD/f"system-saved-{tag}.png")
                tap(9)
                tap(5);tap(13) # discovery menu, don't start inquiry
                scan_screen=capture()
                assert scan_screen!=saved_screen
                png(scan_screen,BUILD/f"system-discovery-{tag}.png")
                tap(9)
                tap(5);tap(13) # connection controls
                link_screen=capture()
                tap(5);tap(13) # disconnect confirm, cancel by default
                pending=capture()
                assert pending!=link_screen
                png(pending,BUILD/f"system-bluetooth-confirm-{tag}.png")
                tap(13)
                assert capture()!=pending
                tap(9)
                tap(5);tap(13) # diagnostics
                diag=capture()
                assert diag!=link_screen
                tap(13)
                assert capture()!=diag
                tap(9);tap(9)
            if name=="lights":
                tap(5);tap(5);tap(13)
                timeout_screen=capture()
                assert timeout_screen!=screen
                png(timeout_screen,BUILD/f"system-timeout-{tag}.png")
                tap(9) # Back preserves the Display selection.
                assert capture()!=timeout_screen
            if name=="power":
                tap(13)
                pending=capture()
                assert pending!=screen
                png(pending,BUILD/f"system-confirm-{tag}.png")
                tap(13)
                assert capture()!=pending
            tap(9)
            assert capture()==previous_home,name
        tap(9)
        assert not owner("fb_owner") and not owner("input_owner")
    finally:
        v.call("free",ptr);v.close()

def exercise_idle(folder):
    """Real signed System, real SYS_LIGHT calls, guarded microSD, physical key
       gestures and observed brightness at the existing ARM board hook."""
    card,public=fixture(folder)
    v=Vita(card,block_clock=True)
    v.cpu.mem_write(v.addr["repo_source"],struct.pack("<81s32s3xI",b"http://offline.invalid",public,1))
    v.call("fstab_boot")
    ptr=v.call("malloc",40960)
    now=0
    def step(dt=20,event=None):
        nonlocal now
        if event is not None:v.events.append(event)
        now+=dt;v.call("schedule",now)
    def pump(n=25):
        for _ in range(n):step()
    def tap(k):
        step(event=k);step(event=-k);pump()
    def owner(name):return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    def capture():
        assert v.call("display_capture",ptr)==0
        return bytes(v.cpu.mem_read(ptr,40960))
    try:
        pump()
        v.cpu.mem_write(v.buffer,b"DISPLAY=:0 /bin/system --dark\0")
        assert 0<v.call("tty_session_exec",v.buffer,0)<0x80000000
        pump(80)
        pid=owner("fb_owner")
        assert pid and pid==owner("input_owner")
        for _ in range(5):tap(5)
        tap(13) # Display
        tap(7) # right: real manual backlight increment
        requested=owner("light")
        assert requested==60 and v.light==requested,(requested,v.light)
        tap(5);tap(5);tap(13) # timeout editor
        tap(7);tap(7) # dim 30s
        tap(5);tap(7) # off 15s (invalid)
        tap(5);tap(13)
        step(32000)
        assert v.light==requested, "rejected timeout unexpectedly applied"
        # Correct staged values to 15s, 30s and explicitly save.
        tap(4);tap(4);tap(6) # dim 30 -> 15
        tap(5);tap(7) # off 15 -> 30
        tap(5);tap(13)
        before=capture()
        png(before,BUILD/"system-timeout-saved-dark.png")
        step(16000)
        assert v.light==30 and owner("light")==requested,(v.light,owner("light"))
        assert owner("fb_owner")==pid and owner("input_owner")==pid
        tap(4) # First actual key is wake only, not menu movement.
        assert v.light==requested and capture()==before
        tap(4) # Subsequent key is delivered to the actual System page.
        after=capture()
        assert after!=before
        step(31000)
        assert v.light==0 and owner("light")==requested
        assert owner("fb_owner")==pid and owner("input_owner")==pid
        # A held physical red button must wake, without triggering its modal.
        v.power_pressed=True;step();assert v.light==requested
        step(1000);v.power_pressed=False;step();pump()
        assert owner("fb_owner")==pid and capture()==after
        # A whole SOS+OK chord is swallowed when its first key woke the screen.
        step(31000);assert v.light==0
        step(event=0x2b);step(event=13);step(event=-13);step(event=-0x2b);pump()
        assert v.light==requested and owner("fb_owner")==pid and capture()==after
        tap(4);assert capture()!=after
        # Focus is now the dim row. Never for dim must leave the
        # full backlight active until the independently enabled off timeout.
        tap(6);tap(5);tap(5);tap(13) # dim=Never, off=30
        step(16000);assert v.light==requested
        step(16000);assert v.light==0
        # A deliberate brightness command from another authenticated session
        # updates the requested level but must not wake the blanked screen.
        v.cpu.mem_write(v.buffer,b"light 75\0")
        assert 0<v.call("tty_session_exec",v.buffer,0)<0x80000000
        pump(60)
        requested=owner("light")
        assert requested==75 and v.light==0,(requested,v.light)
        tap(4);assert v.light==75
        tap(4) # now focus on screen-off row
        tap(6);tap(6) # off=Never
        tap(4);tap(7) # dim=15
        tap(5);tap(5);tap(13)
        step(16000);assert v.light==38
        step(32000);assert v.light==38 and owner("light")==75
        tap(4);assert v.light==75
        tap(4);tap(7);tap(7) # off=30 again
        tap(5);tap(13) # final persistent dim 15 / off 30
    finally:
        v.call("free",ptr);v.close()
    with PyFatFS(str(card),read_only=True) as fs:
        # FatFs creates upper-case 8.3 directory names on disk; PyFatFS
        # is case sensitive, unlike the actual Vita filesystem.
        def case_path(parent,name):
            matches=[entry for entry in fs.listdir(parent) if entry.lower()==name.lower()]
            assert len(matches)==1,(parent,name,fs.listdir(parent))
            return parent.rstrip("/")+"/"+matches[0]
        etc=case_path("/","etc");pios=case_path(etc,"pios")
        assert fs.readbytes(case_path(pios,"display.conf"))==b"dim=15\noff=30\n"
        assert not any(entry.lower() in ("display.bak","display.new") for entry in fs.listdir(pios))
    # Same persistent card, fresh ARM kernel/console and default brightness.
    v=Vita(card,block_clock=True)
    try:
        v.call("fstab_boot")
        v.call("schedule",20)
        v.call("schedule",16020)
        expected=(int.from_bytes(v.cpu.mem_read(v.addr["light"],4),"little")+1)//2
        assert v.light==expected and expected>0,(v.light,expected)
        v.call("schedule",31020)
        assert v.light==0
        v.events.extend([ord("2"),-ord("2")])
        v.call("schedule",31040);v.call("schedule",31060)
        assert v.light==int.from_bytes(v.cpu.mem_read(v.addr["light"],4),"little")
    finally:v.close()
    print("ARM idle: invalid order rejected, real save/readback+reboot, dim/off, requested brightness preserved, complete key/red/SOS wake gestures swallowed, independent Never stages, remote brightness preserved")


if "--idle-only" not in sys.argv:
    for light in (False,True):
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            exercise(light,Path(tmp))
    print("ARM System: signed install, all eleven pages, Bluetooth peers/discovery/diagnostics, both themes, cancel disconnect and shutdown, retained menu focus, seat release")

with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
    exercise_idle(Path(tmp))
