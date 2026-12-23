"""Standalone signed terminal PKG, actual PTY, framebuffer, keypad and direct-seat mode.
The compositor/launcher path is covered separately by apps/desktop/check_arm.py."""
from pathlib import Path
import ctypes
import hashlib
import struct
import subprocess
import tempfile
import zlib
from pyfatfs.PyFatFS import PyFatFS
from arm import Vita
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_PC

BUILD=Path("build")


def png(data, target):
    rows=bytearray()
    for y in range(128):
        rows.append(0)
        for x in range(160):
            c=struct.unpack_from("<H",data,2*(y*160+x))[0]
            rows.extend(((c>>11)*255//31,((c>>5)&63)*255//63,(c&31)*255//31))
    def chunk(kind,body):
        return struct.pack(">I",len(body))+kind+body+struct.pack(">I",zlib.crc32(kind+body))
    target.write_bytes(b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",struct.pack(">IIBBBBB",160,128,8,2,0,0,0))+
                       chunk(b"IDAT",zlib.compress(rows))+chunk(b"IEND",b""))


def fixture(folder):
    lib=folder/"sign.so"
    subprocess.run(["cc","-shared","-fPIC","crypto/monocypher.c","-o",lib],check=True)
    signer=ctypes.CDLL(str(lib))
    key=ctypes.create_string_buffer(64)
    public=ctypes.create_string_buffer(32)
    # Test-only key, unrelated to the live repository.
    signer.crypto_eddsa_key_pair(key,public,ctypes.create_string_buffer(bytes(range(32))))
    serial=1
    apps=(("terminal","1.2.1"),)
    raw=struct.pack("<8sII",b"PIOSIDX2",serial,len(apps))
    rows=[]
    card=folder/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as f:
        f.makedir("/PIOS-TMP")
        f.makedir("/PIOS-TMP/PKG")
        f.writebytes("/PIOS-TMP/OWNER.PIO",b"PiOS temporary volume v1\r\n")
        for i,(name,version) in enumerate(apps,1):
            data=(BUILD/(name+".elf")).read_bytes()
            raw+=struct.pack("<61s10sxI32s4x",name.encode(),version.encode(),len(data),
                             hashlib.blake2b(data,digest_size=32).digest())
            f.writebytes(f"/PIOS-TMP/PKG/{i:08X}.ELF",data)
            rows.append(struct.pack("<II61s3x",i,serial,name.encode()))
        sig=ctypes.create_string_buffer(64)
        signer.crypto_eddsa_sign(sig,key,raw,len(raw))
        f.writebytes(f"/PIOS-TMP/PKG/{serial:08X}.IDX",raw+sig.raw)
        registry=struct.pack("<III",0x31474b50,1,len(rows))+b"".join(rows)
        f.writebytes("/PIOS-TMP/PKG/STATE1.DB",registry+hashlib.blake2b(registry,digest_size=32).digest())
    return card,public.raw


def exercise(light,folder):
    card,public=fixture(folder)
    if light:
        with PyFatFS(str(card)) as f:
            f.makedir("/etc")
            f.makedir("/etc/pios")
            f.writebytes("/etc/pios/wm.conf",b"theme=light\n")
    v=Vita(card,auto_tmp=False,block_clock=True)
    v.cpu.mem_write(v.addr["repo_source"],struct.pack("<81s32s3xI",b"http://10.0.2.2:8080",public,1))
    v.call("fstab_boot")
    now=0

    # The physical CPU timer starts before the scheduler's uptime epoch.
    # Model a large epoch difference while keeping the virtual devices active.
    # INPUTIO_POLL must not mix this clock with uptime-based key timestamps.
    def cpu_clock(cpu, pc, size, data):
        cpu.reg_write(UC_ARM_REG_R0, (now + 60000) & 0xffffffff)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))
    clock=v.addr['cpu_now']
    v.cpu.hook_add(UC_HOOK_CODE,cpu_clock,None,clock,clock)

    def pump(steps=25):
        nonlocal now
        for _ in range(steps):
            now+=20
            v.call("schedule",now)

    def tap(key,steps=10):
        v.events.extend([key,-key])
        pump(steps)

    def type_line(s):
        v.events.extend(k for c in s for k in (0x100+ord(c),-(0x100+ord(c))))
        pump(len(s)*2+45)
        tap(13,50)

    def capture():
        assert v.call("display_capture",ptr)==0
        return bytes(v.cpu.mem_read(ptr,40960))

    def owner(name):
        return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")

    pump(35)
    ptr=v.call("malloc",40960)
    assert ptr
    try:
        v.cpu.mem_write(v.buffer,b"DISPLAY=:0 /bin/terminal\0")
        pid=v.call("tty_session_exec",v.buffer,0)
        assert 0<pid<0x80000000,pid
        pump(60)
        initial=capture()
        terminal=owner("fb_owner")
        assert terminal and terminal==owner("input_owner")
        def text_keys(s):
            v.events.extend(k for c in s for k in (0x100+ord(c),-(0x100+ord(c))))
            pump(len(s)*2+45)
        def timed_key(k,steps):
            v.events.append(k);pump(steps)
            v.events.append(-k);pump(10)
        text_keys('echo ab')
        timed_key(9,5)  # short Backspace: erase b, not the word
        timed_key(ord('2'),5)  # short tap: a, not 2
        pump(40)
        timed_key(ord('2'),35)  # long hold: 2
        text_keys(' > /sd/key-clock')
        tap(13,50)
        text_keys('echo ')
        timed_key(ord('2'),5)
        pump(15)  # 500 ms between short taps, no longer a composition cycle
        timed_key(ord('2'),5)
        text_keys(' > /sd/key-tap')
        tap(13,50)
        # Multitap types p, w, d; OK commits the pending character.
        tap(ord("7"));tap(ord("9"));tap(ord("3"));tap(13,60)
        assert capture()!=initial
        type_line("echo terminal-ok > /sd/terminal-proof")
        type_line("stty size")
        prompt=capture()
        png(prompt,BUILD/("terminal-light.png" if light else "terminal-dark.png"))
        type_line("top")
        top=capture()
        assert top!=prompt
        png(top,BUILD/("terminal-top-light.png" if light else "terminal-top-dark.png"))
        tap(ord("#"))
        tap(ord("2"))
        tap(ord("#"))
        tap(0x100+ord("q"),60)
        assert owner("fb_owner")==terminal
        # Ctrl+C must signal the foreground PTY, not the terminal process.
        type_line("cat")
        v.power_pressed=True;pump(3)
        v.power_pressed=False;pump(50)
        assert owner("fb_owner")==terminal
        type_line("exit")
        pump(80)
        assert owner("fb_owner")==0 and owner("input_owner")==0
        assert capture()!=initial
        assert v.call("tty_session_result",2)==0
    finally:
        v.call("tty_session_close",2)
        v.call("free",ptr)
        v.close()
    with PyFatFS(str(card)) as f:
        assert b"terminal-ok" in f.readbytes("/terminal-proof")
        assert f.readbytes('/key-clock')==b'aa2\n',f.readbytes('/key-clock')
        names={name.casefold():name for name in f.listdir('/')}
        assert f.readbytes('/'+names['key-tap'])==b'aa\n'


for light in (False,True):
    with tempfile.TemporaryDirectory(dir=BUILD) as td:
        exercise(light,Path(td))
print("ARM standalone terminal: independent PTY, real sh/stty/top, Ctrl+C, themes, direct seat release")
