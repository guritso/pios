"""Actual ARM driver against a modeled ADI bus and guarded FAT card, not motor."""
import os, sys, tempfile, subprocess, struct
from pathlib import Path
from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from pyfatfs.PyFatFS import PyFatFS
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita

with tempfile.TemporaryDirectory(dir="build") as td:
    card=Path(td)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as f:
        f.makedir("/root"); f.makedirs("/etc/pios")
        f.writebytes("/etc/pios/vibrate.conf",b"0\n")
        f.writebytes("/etc/pios/display.conf",b"dim=0\noff=0\n")
    def test(reboot=False):
        v=Vita(card,build=os.getenv("PIOS_ARM_BUILD","build"))
        try:
            v.call("fstab_boot")
            def call(op,val=0,arg=0):
                tf=[0]*20
                tf[0],tf[1],tf[2],tf[7]=op,val,arg,91
                v.cpu.mem_write(v.buffer,struct.pack("<20I",*tf))
                v.call("handle_other_syscall",v.buffer)
                return int.from_bytes(v.cpu.mem_read(v.buffer,4),"little",signed=True)
            assert call(0)==-19
            v.cpu.mem_map(0x82000000,0x2000)
            v.put(v.addr["platform"],0)
            v.put(0x82000004,1<<21)
            high=0xA600  # reserved fields and SLP_LDOVIBR_PD preserved
            reg=[high|0xff] # inherited active with stale trim
            writes=[]; reads=[]; state={"reject":False,"echo":0x544,"request":0x544}
            def write(cpu,kind,addr,size,value,_):
                if addr==0x82000008:
                    state["request"]=value
                    if value==0x544:reads.append(value)
                    else:assert 0x400<=value<=0x43f,hex(value) # FAT timestamp RTC read
                elif addr==0x82001544:
                    assert (value&~0x1ff)==high
                    writes.append(value)
                    if not state["reject"]:reg[0]=value
                else: raise AssertionError(hex(addr))
            def read(cpu,kind,addr,size,value,_):
                v.put(addr,(state["echo"]<<16)|reg[0] if state["request"]==0x544 else state["request"]<<16)
            v.cpu.hook_add(UC_HOOK_MEM_WRITE,write,None,0x82000000,0x82001fff)
            v.cpu.hook_add(UC_HOOK_MEM_READ,read,None,0x8200000c,0x8200000c)
            def tick(ms):
                v.put(v.addr["uptime_ms"],ms&0xffffffff);v.call("vibrator_tick")
            v.call("vibrator_init")
            assert reg[0]==high|0x1ff
            assert writes==[high|0x1ff]
            if reboot:
                assert call(0)==1
                return
            assert call(0)==0
            assert call(1,50)==-13
            assert call(1,0)==-22 and call(1,1001)==-22 and call(0,1)==-22 and call(3,2)==-22
            assert len(writes)==1
            assert call(3,1)==0 and call(0)==1
            tick(100)
            assert call(1,300)==0 and call(0)==3
            assert writes[-2:]==[high|0x1b2,high|0xb2]
            n=len(writes);k=len(reads)
            tick(399);assert len(writes)==n and len(reads)==k
            assert call(1,999)==-16
            tick(400);assert reg[0]==high|0x1b2
            assert call(0)==1
            # wrap-safe timeout and off on failed readback
            tick(0xffffff00);assert call(1,500)==0
            tick(243);assert reg[0]==high|0xb2
            state["reject"]=True
            tick(244);assert reg[0]==high|0xb2
            state["reject"]=False
            tick(263);assert reg[0]==high|0xb2
            tick(264);assert reg[0]==high|0x1b2
            assert call(1,50)==0
            assert call(3,0)==0 and call(0)==0 and reg[0]==high|0x1b2
            assert call(3,1)==0
            assert call(1,100)==0
            v.call("vibrator_shutdown");assert reg[0]==high|0x1b2
            print("PASS SYS91, inherited off, stock trim, no idle ADI, bounded pulse/retrigger, wrap, verified retry, disable, shutdown")
        finally:v.close()
    test()
    with PyFatFS(str(card),read_only=True) as f:
        assert f.readbytes("/etc/pios/vibrate.conf")==b"1\n"
        assert f.readbytes("/etc/pios/display.conf")==b"dim=0\noff=0\n"
    test(True)
    print("PASS actual guarded FAT persistence across ARM reboot; display policy unchanged")
