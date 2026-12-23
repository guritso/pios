"""Test the actual desktop ELF with simulated /proc/battery snapshots."""
from pathlib import Path
import struct
import subprocess
import tempfile
from pyfatfs.PyFatFS import PyFatFS
from arm import Vita
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_PC

with tempfile.TemporaryDirectory(dir="build") as td:
    card = Path(td) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                   check=True, capture_output=True)
    with PyFatFS(str(card)) as f:
        f.writebytes("/desktop.elf", Path("build/desktop.elf").read_bytes())
    v = Vita(card, block_clock=True)
    v.call("fstab_boot")
    now = 0
    status = dict(present=1, external=1, vchg_ready=1, cv_low=1,
                  vbat_ov=0, vchg_ov=0, estimated_pct="unknown")
    def snapshot(cpu, pc, size, data):
        out = "".join(f"{key}={val}\n" for key,val in status.items()).encode()
        cpu.mem_write(cpu.reg_read(UC_ARM_REG_R0), out+b"\0")
        cpu.reg_write(UC_ARM_REG_R0,len(out))
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    address = v.addr["battery_snapshot"]
    v.cpu.hook_add(UC_HOOK_CODE,snapshot,None,address,address)
    def cpu_clock(cpu,pc,size,data):
        cpu.reg_write(UC_ARM_REG_R0,(now+60000)&0xffffffff)
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    address = v.addr["cpu_now"]
    v.cpu.hook_add(UC_HOOK_CODE,cpu_clock,None,address,address)
    ptr = v.call("malloc",40960)
    assert ptr
    def update(key=0,n=20):
        global now
        if key: v.events.extend([key,-key])
        for _ in range(n):
            now += 20
            v.call("schedule",now)
    def capture():
        assert v.call("display_capture",ptr)==0
        return bytes(v.cpu.mem_read(ptr,40960))
    def pixel(data,x,y):
        return struct.unpack_from("<H",data,2*(y*160+x))[0]
    def bars(data):
        # All four bars exactly fit inside the icon.
        return sum(pixel(data,x,8)==0x5e9c for x in (134,138,142,146))
    def shape(data):
        assert all(pixel(data,x,y)==0x0844 for x in range(152,160) for y in range(15))
        assert pixel(data,140,4)==0x9db6 and pixel(data,140,12)==0x9db6
    try:
        update()
        for c in "/sd/desktop.elf": update(256+ord(c),n=2)
        update(13,n=80)
        assert int.from_bytes(v.cpu.mem_read(v.addr["wm_owner"],4),"little")
        counts=[]
        for _ in range(10):
            data=capture(); shape(data); counts.append(bars(data))
            now+=500; update(n=8)
        assert set(counts)=={0,1,2,3,4},counts
        status.update(external=0,vchg_ready=0,cv_low=0,estimated_pct=60)
        now+=11000; update(n=20)
        data=capture(); shape(data); assert bars(data)==3
        now+=1000; update(n=20); assert bars(capture())==3
        status.update(estimated_pct="unknown")
        now+=11000; update(n=20)
        data=capture(); shape(data)
        assert bars(data)==0 and pixel(data,140,6)==0x9db6
        assert pixel(data,140,10)==0x9db6
        print("ARM desktop battery animation:",counts,"; unplugged 60% = 3 static bars; unknown mark fits")
    finally:
        v.call("free",ptr)
        v.close()
