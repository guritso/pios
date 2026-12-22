"""Real ARM applet/driver with explicitly simulated RTC registers, not a physical Vita."""
import os
import sys
from datetime import date
from pathlib import Path
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_PC

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from tty_wire import foreground_id

v = Vita(build=os.environ.get("PIOS_ARM_BUILD", "build-legacy"))
try:
    assert v.command("date") == "ENODEV"
    assert "YYYY-MM-DD HH:MM:SS" in v.command("date --help")
    v.put(v.addr["platform"], 0)
    v.cpu.mem_map(0x82000000, 0x2000)
    v.put(0x82000004, 1 << 21)
    epoch = date(1980,1,1)
    day = lambda y,m,d: (date(y,m,d)-epoch).days
    reg = {0x408: 0x82, 0x410: 3, 0x180: 59, 0x184: 59, 0x188: 23,
           0x18c: day(2028,2,28), 0x1b4: 0x5011}
    fault = set()
    model = {"roll": False, "polls": 0, "ack": True}
    writes = []
    def adi(cpu, access, addr, sz, value, _):
        if addr == 0x82000008:
            x = reg[value]
            if model["roll"] and value==0x180:
                reg.update({0x180: 0, 0x184: 0, 0x188: 0, 0x18c: day(2028,2,29)})
                model["roll"]=False
            if value==0x1b4 and model["polls"] and model["ack"]:
                model["polls"]-=1
                if not model["polls"]:
                    for base in (0x180,0x184,0x188,0x18c): reg[base]=reg[base+0x10]
                    x=reg[value]=x|0xf00
            v.put(0x8200000c, ((value ^ (4 if value in fault else 0))<<16)|x)
        elif 0x82001000<=addr<0x82002000:
            off=addr-0x82001000
            assert off in (0x190,0x194,0x198,0x19c,0x1b8),hex(off)
            writes.append((off,value))
            if off==0x1b8:
                assert value==0xf00
                reg[0x1b4] &= ~value
            else:
                reg[off]=value
                if off==0x19c: model["polls"]=3
    v.cpu.hook_add(UC_HOOK_MEM_WRITE,adi,None,0x82000000,0x82001fff)
    def timer(cpu,pc,size,user):
        cpu.reg_write(UC_ARM_REG_R0,int.from_bytes(cpu.mem_read(v.addr["uptime_ms"],4),"little"))
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    adr=v.addr["sys_timer_ms"]
    v.cpu.hook_add(UC_HOOK_CODE,timer,None,adr,adr)
    def cmd(line):
        reply=v.command(line)
        token=foreground_id(reply)
        if not token: return reply
        for _ in range(160):
            now=int.from_bytes(v.cpu.mem_read(v.addr["uptime_ms"],4),"little")
            v.put(v.addr["uptime_ms"],(now+16)&0xffffffff)
            reply=v.command("@wait "+token)
            if reply.startswith("done"):
                return reply.partition("\n")[2]
        raise AssertionError(("timed out",line,reply))
    assert cmd("date")=="2028-02-28 23:59:59"
    model["roll"]=True
    assert cmd("date")=="2028-02-29 00:00:00"
    for val in ("2100-01-01 00:00:00","2026-02-29 00:00:00","2028-04-31 12:00:00",
                "2026-12-22 24:00:00","2026-01-01 x0:00:00","2026-01-01 00:00:60"):
        assert cmd("date -s "+val)=="EINVAL",val
    assert not writes
    assert cmd("date -s 2000-02-29 23:59:59")=="2000-02-29 23:59:59"
    assert reg[0x18c]==day(2000,2,29) and reg[0x1b4]==0x5011
    assert cmd("date -s '2026-12-22 12:34:55'")=="2026-12-22 12:34:55"
    fat=((2026-1980)<<25)|(12<<21)|(22<<16)|(12<<11)|(34<<5)|27
    assert v.call("get_fattime")==fat
    assert cmd("date -s 2099-12-31T23:59:59")=="2099-12-31 23:59:59"
    reg[0x410]=1
    assert cmd("date")=="ENODEV"
    reg[0x410]=3; fault.add(0x188)
    assert cmd("date")=="EIO"
    fault.clear(); reg[0x184]=62
    assert cmd("date")=="ENODATA: clock"
    reg[0x184]=59; model["ack"]=False
    assert cmd("date -s 2026-12-22 16:17:18")=="ETIMEDOUT"
    v.put(0x82000004,0)
    assert cmd("date")=="ETIMEDOUT"
    print("ARM RTC (simulated ADI): local date CLI, hardware set/readback, leap/rollover, FAT, gates, timeouts and alarm preservation OK")
finally:
    v.close()
