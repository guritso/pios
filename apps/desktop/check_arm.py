"""Exercise the real desktop ELF on a disposable ARM-emulated microSD."""
from pathlib import Path
import os
import hashlib
import ctypes
import struct
import subprocess
import tempfile
import zlib
from pyfatfs.PyFatFS import PyFatFS
from arm import Vita
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_PC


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
    target.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB",160,128,8,2,0,0,0))
                       + chunk(b"IDAT",zlib.compress(rows)) + chunk(b"IEND",b""))


def seed_registry(folder, fs):
    """Actual installed ELF files authenticated by an ephemeral test repository."""
    library = folder / "sign.so"
    subprocess.run(["cc", "-shared", "-fPIC", "crypto/monocypher.c", "-o", library], check=True)
    signer = ctypes.CDLL(str(library))
    key, pub, sig = (ctypes.create_string_buffer(n) for n in (64,32,64))
    signer.crypto_eddsa_key_pair(key,pub,ctypes.create_string_buffer(bytes(range(32))))
    rows, records = [], []
    for i,name in enumerate(sorted(("breakout","files","terminal","viewer","browser","docs")),1):
        source=name if name in ("breakout","files","terminal") else "files"
        elf = Path(f"build/{source}.elf").read_bytes()
        digest = hashlib.blake2b(elf,digest_size=32).digest()
        version=b"1.2.1" if name=="terminal" else b"1.0.0"
        records.append(struct.pack("<13s10sxI32s4x",name.encode(),version,len(elf),digest))
        rows.append(struct.pack("<II61s3x",i,1,name.encode()))
        fs.writebytes(f"/PIOS-TMP/PKG/{i:08X}.ELF",elf)
    index = struct.pack("<8sII",b"PIOSIDX1",1,len(rows))+b"".join(records)
    signer.crypto_eddsa_sign(sig,key,index,len(index))
    fs.writebytes("/PIOS-TMP/PKG/00000001.IDX",index+sig.raw)
    registry = struct.pack("<III",0x31474b50,1,len(rows))+b"".join(rows)
    fs.writebytes("/PIOS-TMP/PKG/STATE1.DB",registry+hashlib.blake2b(registry,digest_size=32).digest())
    return pub.raw


with tempfile.TemporaryDirectory(dir="build") as td:
    folder=Path(td)
    card=folder/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as f:
        f.writebytes("/desktop.elf",Path("build/desktop.elf").read_bytes())
        f.makedir("/Docs")
        f.writebytes("/Docs/hello.txt",b"Hello")
        f.makedir("/etc")
        f.makedir("/etc/pios")
        f.writebytes("/etc/pios/wm.conf",b"bind 7 next\n")
        f.makedir("/etc/pios/launcher")
        for name in ("viewer","browser","docs","missing"):
            f.writebytes("/etc/pios/launcher/"+name,name.title().encode()+b"\n")
        f.makedirs("/PIOS-TMP/PKG")
        f.writebytes("/PIOS-TMP/OWNER.PIO",b"PiOS temporary volume v1\r\n")
        pub=seed_registry(folder,f)
    v=Vita(card,block_clock=True)
    v.cpu.mem_write(v.addr["repo_source"],struct.pack("<81s32s3xI",b"http://offline.invalid",pub,1))
    v.call("fstab_boot")
    now=0
    # Match the handset's distinct uptime and raw CPU timer epochs.
    def cpu_clock(cpu,pc,size,data):
        cpu.reg_write(UC_ARM_REG_R0,(now+60000)&0xffffffff)
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    clock=v.addr['cpu_now']
    v.cpu.hook_add(UC_HOOK_CODE,cpu_clock,None,clock,clock)
    ptr=v.call("malloc",40960)
    assert ptr
    def update(key=0,n=35):
        global now
        if key:v.events.extend([key,-key])
        for _ in range(n):
            now+=20
            v.call("schedule",now)
    def capture():
        assert v.call("display_capture",ptr)==0
        return bytes(v.cpu.mem_read(ptr,40960))
    def pix(data,x,y):
        return struct.unpack_from("<H",data,2*(y*160+x))[0]
    def symbol(name):
        return int.from_bytes(v.cpu.mem_read(v.addr[name],4),"little")
    def red():
        v.power_pressed=True
        update(n=3)
        v.power_pressed=False
        update()
    def switch_windows():
        v.events.extend([0x2b,ord("6"),-ord("6"),-0x2b])
        update()
    def alphabet():
        for digit,letters in zip("23456789",("abc","def","ghi","jkl","mno","pqrs","tuv","wxyz")):
            for taps,_ in enumerate(letters,1):
                for _ in range(taps):update(ord(digit),n=3)
                update(n=40)
    try:
        update()
        for c in "/sd/desktop.elf":update(256+ord(c),n=2)
        update(13,n=80)
        owner=symbol("fb_owner")
        assert owner and symbol("input_owner")==owner
        home=capture()
        png(home,Path("build/desktop-preview.png"))
        assert pix(home,5,35)==0x5e9c and pix(home,57,35)==0x32ac,(hex(pix(home,5,35)),v.lines[-5:])
        # Three explicitly registered graphical packages fill a second page.
        # A declaration for an absent package cannot create a dead tile.
        update(ord("4"))
        extra=capture()
        assert pix(extra,56,65)==0x5e9c and extra!=home # lone tile centred on its page
        png(extra,Path("build/desktop-launcher-page2.png"))
        update(13,n=80)
        assert symbol("focused") and symbol("focused")!=owner
        assert pix(capture(),4,33)==0x5e9c
        update(9)
        assert symbol("focused")==0 and pix(capture(),5,35)==0x5e9c
        update(ord("7"))
        second=capture()
        assert pix(second,57,35)==0x5e9c and second!=home
        update(13)
        files=capture()
        assert files!=second
        assert symbol("focused") and symbol("focused")!=owner
        png(files,Path("build/desktop-files.png"))
        update(9)
        assert pix(capture(),5,35)==0x5e9c
        update(ord("6"));update(ord("6"));update(13)
        settings=capture()
        assert settings!=home
        update(13)
        light=capture()
        assert pix(light,0,0)==0xe75d
        png(light,Path("build/desktop-settings.png"))
        update(9)
        png(capture(),Path("build/desktop-preview-light.png"))
        assert pix(capture(),5,35)==0x046e
        # HOME -> standalone Files. It must get the selected light theme.
        update(ord("6"));update(13,n=80)
        files=capture()
        files_pid=symbol("focused")
        assert files_pid and files_pid!=owner
        assert pix(files,4,33)==0x046e,(hex(pix(files,4,33)),v.lines[-10:])
        assert symbol("fb_owner")==symbol("input_owner")==owner
        png(files,Path("build/desktop-files-light.png"))
        switch_windows() # explicit SOS+6 switcher, Files remains alive
        switcher=capture()
        assert switcher!=files
        png(switcher,Path("build/desktop-windows.png"))
        update(8) # left softkey: launcher
        update(ord("8")) # down: Breakout
        update(13)
        breakout=capture()
        assert breakout!=files and breakout!=switcher
        breakout_pid=symbol("focused")
        assert breakout_pid and breakout_pid not in (files_pid,owner)
        assert symbol("fb_owner")==symbol("input_owner")==owner
        png(breakout,Path("build/desktop-breakout.png"))
        # Breakout receives Up and Down; Files must not receive these while hidden.
        for _ in range(5):update(4,n=3)
        switch_windows()
        update(4) # previous (Files)
        update(13)
        assert symbol("focused")==files_pid and capture()==files,"Hidden Files received keys dispatched to Breakout"
        update(5) # Down delivered only after Files regains focus
        moved=capture()
        assert moved!=files
        red() # close focused Files only
        assert symbol("fb_owner")==symbol("input_owner")==owner
        after_red=capture()
        assert after_red!=moved and pix(after_red,5,35)==0x046e
        assert symbol("focused")==0
        switch_windows() # Running apps is explicit, never an auto-open on close.
        update(13)
        resumed=capture()
        png(resumed,Path("build/desktop-breakout-resumed.png"))
        assert symbol("focused")==breakout_pid,"Breakout must survive close of Files"
        assert resumed!=after_red and resumed!=moved
        switch_windows();update(8);update(13) # Switcher -> Home -> graphical Terminal
        term=capture()
        assert term!=breakout and term!=after_red
        term_pid=symbol("focused")
        if not term_pid or term_pid in (owner,files_pid,breakout_pid):
            png(term,Path("build/desktop-terminal-focus-error.png"))
        assert term_pid and term_pid not in (owner,files_pid,breakout_pid),(term_pid,owner,files_pid,breakout_pid,v.lines[-10:])
        assert symbol("fb_owner")==symbol("input_owner")==owner
        for c in "echo WMOK > /sd/wm-proof.txt":update(256+ord(c),n=3)
        update(13,n=100)
        typed=capture()
        assert typed!=term,"Graphical PTY must receive and render actual typing"
        png(typed,Path("build/desktop-terminal.png"))
        for c in 'echo ab':update(256+ord(c),n=3)
        v.events.append(9);update(n=5);v.events.append(-9);update(n=10)
        v.events.append(ord('2'));update(n=5);v.events.append(-ord('2'));update(n=40)
        v.events.append(ord('2'));update(n=35);v.events.append(-ord('2'));update(n=10)
        for c in ' > /sd/wm-key-clock':update(256+ord(c),n=3)
        update(13,n=100)
        # Real keypad digits are long presses, not synthesized ASCII keys.
        for c in "echo ":update(256+ord(c),n=3)
        for c in "0123456789":
            v.events.append(ord(c));update(n=40)
            v.events.append(-ord(c));update(n=10)
        for c in " > /sd/wm-digits.txt":update(256+ord(c),n=3)
        update(13,n=100)
        png(capture(),Path("build/desktop-terminal-digits.png"))
        # Green is a normal Tab within the terminal, not a WM shortcut.
        for c in "ech":update(256+ord(c),n=3)
        update(1)
        assert symbol("focused")==term_pid
        for c in "tabok > /sd/wm-tab.txt":update(256+ord(c),n=3)
        update(13,n=100)
        for c in "echo ":update(256+ord(c),n=3)
        alphabet()
        for c in " > /sd/wm-letters.txt":update(256+ord(c),n=3)
        update(13,n=100)
        for c in "echo one two":update(256+ord(c),n=3)
        update(8);update(9) # Ctrl+Backspace erases the previous word.
        for c in "three > /sd/wm-edit.txt":update(256+ord(c),n=3)
        update(13,n=100)
        for c in "echo abc def":update(256+ord(c),n=3)
        update(8);update(ord("4")) # Ctrl+Left: beginning of previous word.
        update(256+ord("X"),n=3)
        update(8);update(ord("6")) # Ctrl+Right: word end.
        update(8);update(ord("0")) # Clear display without losing the command.
        for c in " > /sd/wm-words.txt":update(256+ord(c),n=3)
        update(13,n=100)
        red() # close terminal + its PTY; Breakout is unaffected
        assert symbol("fb_owner")==symbol("input_owner")==owner
        assert symbol("focused")==0 and pix(capture(),5,35)==0x046e
        switch_windows()
        update(13)
        assert symbol("focused")==breakout_pid
        red() # close Breakout
        assert symbol("fb_owner")==symbol("input_owner")==owner
        assert symbol("focused")==0 and pix(capture(),5,35)==0x046e
        # A client exiting itself must also return to Home, not the switcher.
        update(ord("6"));update(13)
        assert symbol("focused")
        update(9) # Files exits on Back at root.
        assert symbol("focused")==0 and pix(capture(),5,35)==0x046e
        update(8);update(9);red() # Back and Red on Home must not end the default session.
        assert symbol("fb_owner")==symbol("input_owner")==owner
        # SOS+OK suspends the compositor and exposes the real local shell.
        # A stopped process handles a pending TERM when fg resumes it.
        v.events.extend([0x2b,13,-13,-0x2b]);update(n=50)
        assert symbol("fb_owner")==owner
        for command in ("echo recovery > /sd/wm-recovery", "kill "+str(owner), "fg"):
            for c in command:update(256+ord(c),n=2)
            update(13,n=50)
        assert not symbol("wm_owner")
        assert not symbol("fb_owner") and not symbol("input_owner")
        for c in "echo ":update(256+ord(c),n=3)
        alphabet()
        for c in " > /sd/tty-letters.txt":update(256+ord(c),n=3)
        update(13,n=100)
        # The persisted theme is read by a fresh, independent session.
        for c in "/sd/desktop.elf --transient":update(256+ord(c),n=2)
        update(13,n=80)
        assert symbol("wm_owner") and pix(capture(),0,0)==0xe75d
        update(9)
        assert not symbol("wm_owner")
        # Direct apps still acquire physical devices when the server is absent.
        for c in "/bin/files":update(256+ord(c),n=2)
        update(13,n=80)
        assert symbol("fb_owner") and symbol("input_owner")==symbol("fb_owner")
        update(9)
        assert not symbol("fb_owner") and not symbol("input_owner")
        # PAN needs no lease; the legacy test harness has an in-memory
        # authenticated bridge which initializes online without a socket.
        if v.session is None:assert not symbol("online")
    finally:
        v.call("free",ptr)
        v.close()
    with PyFatFS(str(card),read_only=True) as fs:
        # FAT short names may be emitted in uppercase without a separate LFN.
        entries={n.casefold():n for n in fs.listdir("/")}
        assert fs.readbytes("/"+entries["wm-proof.txt"])==b"WMOK\n","Real shell redirection from graphical PTY"
        assert fs.readbytes('/'+entries['wm-key-clock'])==b'aa2\n','Short Backspace and multitap with different CPU clock epoch'
        assert fs.readbytes("/"+entries["wm-digits.txt"])==b"0123456789\n","All ten physical long-press digits"
        assert fs.readbytes("/"+entries["wm-tab.txt"])==b"tabok\n","Green Tab under compositor"
        assert fs.readbytes("/"+entries["wm-letters.txt"])==b"abcdefghijklmnopqrstuvwxyz\n","Graphical multitap alphabet"
        assert fs.readbytes("/"+entries["wm-edit.txt"])==b"one three\n","PTY Ctrl+Backspace"
        assert fs.readbytes("/"+entries["wm-words.txt"])==b"abc Xdef\n","PTY word movement and clear"
        assert fs.readbytes("/"+entries["tty-letters.txt"])==b"abcdefghijklmnopqrstuvwxyz","Native multitap alphabet"
        # The physical-console echo path does not append LF, unlike PTY echo.
        assert fs.readbytes("/"+entries["wm-recovery"])==b"recovery","Real local shell after SOS+OK"
        print("FAT witness:",entries["wm-proof.txt"],"= WMOK + newline")
print("ARM desktop: real PTY, full physical alphabet and digits, Tab, Ctrl word editing, SOS switcher, focus isolation, Red and TTY fallback")
