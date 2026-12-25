"""Real ARM compositor and real client, counting completed distinct transfers."""
import ctypes,hashlib,os,struct,subprocess,tempfile
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS
from arm import Vita
from unicorn import UC_HOOK_CODE, UC_HOOK_BLOCK
from unicorn.arm_const import UC_ARM_REG_R0,UC_ARM_REG_LR,UC_ARM_REG_PC,UC_ARM_REG_CPSR
build=Path(os.environ.get("PIOS_ARM_BUILD","build"))
desktop=Path(os.environ.get("PIOS_DESKTOP_ELF","build/desktop.elf"))
cap=int(os.environ.get("PIOS_TEST_FPS","0"))
rotation=int(os.environ.get("PIOS_TEST_ROT","90"))
old=os.environ.get("PIOS_OLD","0")=="1"
with tempfile.TemporaryDirectory(dir="build") as td:
    folder=Path(td); card=folder/"card.img"; so=folder/"sign.so"
    subprocess.run(["cc","-shared","-fPIC","crypto/monocypher.c","-o",so],check=True)
    signer=ctypes.CDLL(str(so))
    key,pub,sig=(ctypes.create_string_buffer(n) for n in (64,32,64))
    signer.crypto_eddsa_key_pair(key,pub,ctypes.create_string_buffer(bytes(range(32))))
    probe=Path("build/wm-present.elf").read_bytes()
    digest=hashlib.blake2b(probe,digest_size=32).digest()
    index=struct.pack("<8sII",b"PIOSIDX2",1,1)+struct.pack("<61s10sxI32s4x",b"torus",b"1.0.0",len(probe),digest)
    signer.crypto_eddsa_sign(sig,key,index,len(index))
    registry=struct.pack("<III",0x31474b50,1,1)+struct.pack("<II61s3x",1,1,b"torus")
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as f:
        f.writebytes("/desktop.elf",desktop.read_bytes());f.makedirs("/etc/pios")
        config=b"dim=0\noff=0\n"
        if cap:config+=f"fps={cap}\n".encode()
        if rotation!=90:config+=f"rotation={rotation}\n".encode()
        f.writebytes("/etc/pios/display.conf",config)
        f.makedirs("/PIOS-TMP/PKG")
        f.writebytes("/PIOS-TMP/OWNER.PIO",b"PiOS temporary volume v1\r\n")
        f.writebytes("/PIOS-TMP/PKG/00000001.ELF",probe)
        f.writebytes("/PIOS-TMP/PKG/00000001.IDX",index+sig.raw)
        f.writebytes("/PIOS-TMP/PKG/STATE1.DB",registry+hashlib.blake2b(registry,digest_size=32).digest())
    v=Vita(card,build=build,block_clock=True)
    now=0
    try:
        v.cpu.mem_write(v.addr["repo_source"],struct.pack("<81s32s3xI",b"http://offline.invalid",pub.raw,1))
        v.call("fstab_boot")
        def clock(cpu,pc,size,data):
            cpu.reg_write(UC_ARM_REG_R0,(now+60000)&0xffffffff)
            cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
        a=v.addr["cpu_now"]; v.cpu.hook_add(UC_HOOK_CODE,clock,None,a,a)
        def pump(ms=100,step=5):
            global now
            for _ in range(ms//step):
                now+=step;v.call("schedule",now,instruction_limit=120000000)
        def tap(key):
            v.events.extend([key,-key]);pump(200)
        def symbol(n):return int.from_bytes(v.cpu.mem_read(v.addr[n],4),"little")
        ptr=v.call("malloc",40960);assert ptr
        def capture():
            assert v.call("display_capture",ptr)==0
            return bytes(v.cpu.mem_read(ptr,40960))
        def counts():
            v.call("display_status_read",v.buffer)
            s=struct.unpack("<7I",v.cpu.mem_read(v.buffer,28))
            return(v.frames,s[2],s[3])
        pump(500)
        for ch in "/sd/desktop.elf":
            v.events.extend([256+ord(ch),-(256+ord(ch))]);pump(40)
        tap(13);pump(2000)
        owner=symbol("fb_owner")
        assert owner and owner==symbol("wm_owner"),(owner,v.lines[-10:],v.fix_count if hasattr(v,"fix_count") else None)
        tap(ord("6"));tap(13);pump(1000)
        assert symbol("focused") and symbol("focused")!=owner,(v.lines[-10:],symbol("focused"),now)
        direct="direct_pid" in v.addr and symbol("direct_pid")==symbol("focused")
        if old:assert not direct,"expected COPY fallback"
        elif "direct_pid" in v.addr:assert direct,"expected direct lease"
        stats={"desktop_copy":0,"desktop_write":0,"desktop_io":0,"kernel_words":0,"user_words":0}
        def io(cpu,pc,size,data):
            p=symbol("current")
            if not p or int.from_bytes(cpu.mem_read(p+4,4),"little")!=owner:return
            r=struct.unpack("<8I",cpu.mem_read(cpu.reg_read(UC_ARM_REG_R0),32))
            stats["desktop_io"]+=1
            if r[7]==52 and r[1]==0x5704:stats["desktop_copy"]+=1
            if r[7]==4 and r[2]==40960:stats["desktop_write"]+=1
        a=v.addr["handle_io_syscall"]; h=v.cpu.hook_add(UC_HOOK_CODE,io,None,a,a)
        def block(cpu,pc,size,data):
            cpsr=cpu.reg_read(UC_ARM_REG_CPSR)
            stats["user_words" if cpsr&31==16 else "kernel_words"]+=size//(2 if cpsr&32 else 4)
        bh=v.cpu.hook_add(UC_HOOK_BLOCK,block,None,1,0)
        v.cpu.ctl_flush_tb()
        start=counts();times=[]
        for i in range(40):
            before=v.frames;pump(5)
            if v.frames!=before:times.append(now)
        v.cpu.hook_del(h);v.cpu.hook_del(bh)
        end=counts(); draws=end[0]-start[0];scenes=end[1]-start[1]
        assert scenes==draws and draws>0,(start,end,draws)
        print(f"old={old}, cap={cap}, rotation={rotation}: {draws} PIO completions / 200 simulated ms, {scenes} scene counter, reported fps sample {end[2]}; minimum gap {min(b-a for a,b in zip(times,times[1:]))}ms",flush=True)
        print(f"direct={direct}, counters={stats}, approx executed instructions per presented frame={(stats['kernel_words']+stats['user_words'])/draws:.0f}",flush=True)
        if direct:assert stats["desktop_copy"]==stats["desktop_write"]==0,stats
        else:assert stats["desktop_copy"]==stats["desktop_write"]==draws,stats
        assert draws==40,draws
        frame=capture()
        assert struct.unpack_from("<H",frame,2)[0]==0xf800
        assert struct.unpack_from("<H",frame,320)[0]==0x07e0
        assert struct.unpack_from("<H",frame,322)[0]==0x001f
        if rotation==270:
            physical=v.display_source
            assert struct.unpack_from("<H",physical,2*(158*128))[0]==0xf800
            assert struct.unpack_from("<H",physical,2*(159*128+1))[0]==0x07e0
        tap(ord("5"));pump(600);quiet=counts()
        pump(1400);after=counts()
        assert quiet[:2]==after[:2],(quiet,after)
        print("Static fullscreen: 1400ms, zero transfers and scene counts; logical orientation/markers intact.",flush=True)
        if hasattr(v,"unknown"):
            assert v.unknown==0
            print(f"Translation-fault adapter {v.fix_count} faults; unknown=0.",flush=True)
    finally:v.close()
