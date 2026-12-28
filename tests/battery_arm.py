"""ARM battery command, proc ABI and synthetic register-level test; not hardware."""
import os
import sys
from pathlib import Path
from unicorn import UC_HOOK_MEM_WRITE, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_PC
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita

v = Vita(build=os.environ.get("PIOS_ARM_BUILD","build-legacy"))
try:
    profile = "--stock-profile" in sys.argv
    if not profile:
        unknown = v.command("battery")
        assert "present=unknown" in unknown and "mV=unknown" in unknown, unknown
        assert v.command("battery status") == unknown
        # Only the legacy framed cat paginates long output; PTY cat streams.
        page = v.command("cat /proc/battery")
        if "\n[offset " in page:
            head, offset = page.rsplit("\n[offset ",1)
            page = head + v.command("cat /proc/battery " + offset.rstrip("]"))
        assert page == unknown
        assert "battery" in v.command("ls /proc") and "EINVAL" in v.command("battery xx")
        assert "EROFS" in v.command("write /proc/battery nope")
        assert "charger" in v.command("ls /proc")
        assert "mode=observe" in v.command("cat /proc/charger")
        assert "EROFS" in v.command("write /proc/charger nope")
        assert "battery [status]" in v.command("battery --help")

    # Exercise the physical ARM implementation against an explicit MMIO model.
    # The original flash fixture supplies the real per-unit NV bytes.
    v.put(v.addr["platform"], 0)
    v.cpu.mem_map(0x82000000,0x2000)
    v.put(0x82000004,1<<21)
    regs={0x550:0x940,0x554:14,0x558:2,0x564:1<<9,0x55c:0,0x5a4:35,0x534:0x232,0x408:0x82,0x40c:1,
          0x35c:1,0x34c:1} # stale DONE/data inherited from previous boot
    samples=[4095,3173,3173,0,3173,3173,3173]
    sense=[]
    failures=set()
    cold=[False]; ticks=[0]; reset_edges=[]
    def write(cpu, access, addr, size, value, user):
        if addr==0x82000008:
            echo = value ^ (4 if value in failures else 0)
            v.put(0x8200000c, (echo<<16) | regs.get(value,0))
        elif 0x82001000<=addr<0x82002000:
            offset=addr-0x82001000
            assert offset in (0x300,0x304,0x348,0x354,0x408,0x40c,0x414,0x534), hex(offset)
            if offset==0x534: assert (regs[offset]^value)&~0x100==0
            if offset==0x414:
                assert (regs.get(offset,0)^value)&~0x20==0
                reset_edges.append(value)
                if value&0x20:
                    assert regs[0x534]&0x100 and regs[0x408]&0x20 and regs[0x40c]&0x60==0x60
                    regs[0x300]=regs[0x304]=regs[0x348]=0
                elif regs.get(offset,0)&0x20: cold[0]=False
            if offset==0x300 and value&2:
                assert regs[0x304]&0x7f in (0x62,0x64) and regs[0x534]&0x100
                if not cold[0]:
                    regs[0x34c]=(sense if regs[0x304]&31==4 else samples).pop(0); regs[0x35c]=1; value&=~2
            if offset==0x354: regs[0x35c]=0
            else: regs[offset]=value
    v.cpu.hook_add(UC_HOOK_MEM_WRITE,write,None,0x82000000,0x82001fff)
    def clock(cpu, pc, size, user):
        # The test clock advances only if a cold sequencer does not finish.
        if cold[0] and regs.get(0x300,0)&2: ticks[0]+=1
        cpu.reg_write(UC_ARM_REG_R0,ticks[0])
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    timer=v.addr["sys_timer_ms"]
    v.cpu.hook_add(UC_HOOK_CODE,clock,None,timer,timer)
    def snapshot():
        n=v.call("battery_snapshot",v.buffer)
        assert n < 448
        return dict(row.split("=") for row in bytes(v.cpu.mem_read(v.buffer,n)).decode().splitlines())
    s=snapshot()
    assert [s[f"chgr_ctrl{i}"] for i in range(3)]==["0x940","0xe","0x2"]
    if profile:
        assert s["adc_cal"]=="stock-ram"
        for raw,mv in [(2713,3470),(3117,3983),(3182,4066),(3183,4067),(3288,4200),(3450,4405)]:
            samples.extend([raw]*7)
            assert snapshot()["mV"]==str(mv)
        samples.extend([3117]*7)
        v.call("battery_tick")
        regs[0x55c]=0x1c
        samples.extend([3182]*7)
        assert snapshot()["estimated_pct"]=="unknown"
        regs[0x554]=14 | (3<<10)
        history=[]
        for tick in range(1, 12):
            ticks[0]=tick*1000
            raw=1000+10*tick
            sense.extend([raw,4095,raw+1,0,raw,raw-1,raw])
            expected=(4200+int((raw-3288)*1271/1000))*450*241//576000
            history=(history+[expected])[-8:] if history else [expected]*8
            samples.extend([3182]*7)
            v.call("battery_tick")
            assert not samples and not sense and regs[0x304]==0
            v.call("battery_tick")
            for _ in range(2):
                n=v.call("charger_snapshot",v.buffer,384)
                assert 0<n<384
                report=bytes(v.cpu.mem_read(v.buffer,n)).decode()
                assert "trim=37\n" in report and "state=cv-low\n" in report,report
                assert f"cv_count={min(tick,10)}\n" in report,report
                assert f"adc4={raw}\n" in report,report
                assert f"stock_est_mA={expected}\n" in report,report
                assert f"stock_avg_mA={sum(history)//8}\n" in report,report
                assert "reason=unplug" not in report,report
                assert ("request=stop" in report)==(tick>=10),report
        # Live A8 state (CC disabled), a supported 600 mA configuration,
        # clipped input, changed gain and disconnect must not reuse old values.
        for ctrl,code,raw,factor in [(0,0,1100,0), (2,6,1000,600), (2,6,4095,0),
                                    (2,6,1300,600), (2,3,1100,450), (2,4,1200,0),
                                    (2,3,None,0)]:
            ticks[0]+=1000
            regs[0x558]=ctrl
            regs[0x554]=14 | (code<<10)
            if raw is None:
                regs[0x55c]=0
            else:
                sense.extend([raw]*7)
            samples.extend([3182]*7)
            v.call("battery_tick")
            assert not sense and not samples and regs[0x304]==0
            n=v.call("charger_snapshot",v.buffer,448)
            fields=dict(r.split("=") for r in bytes(v.cpu.mem_read(v.buffer,n)).decode().splitlines())
            assert int(fields["adc4"])==(-1 if raw in (None,4095) else raw),fields
            expected=(4200+int((raw-3288)*1271/1000))*factor*241//576000 if factor else -1
            assert int(fields["stock_est_mA"])==int(fields["stock_avg_mA"])==expected,fields
        print("ARM: board profile, ADC4 conversion, invalidation and read-only PMU passed")
        sys.exit(0)
    assert s["adc_cal"]=="nv"
    failures.add(0x554)
    samples.extend([3173]*7)
    failed=snapshot()
    assert failed["chgr_ctrl1"]=="unknown" and failed["mV"]==s["mV"]
    failures.clear()
    assert s["present"]=="1" and s["adc"]=="3173" and s["mV"]=="3800" and s["estimated_pct"]=="40",s
    assert s["drop_count"]=="35" and not samples and regs[0x408]==0x82 and regs[0x40c]==1
    assert (s["adc_status"],s["adc_samples"])==("ok","7")
    assert (s["adc_ref_was_on"],s["adc_reset_retry"])==("0","0") and regs[0x534]==0x232
    # Replace only the SD policy calls. Exercise actual ARM timing, ADC,
    # calibration, failed write, successful retry and restore-default paths.
    stored=[b"4150\n"]
    refuse=[True]
    def policy(cpu, pc, size, user):
        ptr=cpu.reg_read(UC_ARM_REG_R0)
        if pc==v.addr["sd_read_battery_policy"]:
            cpu.mem_write(ptr,stored[0])
            rc=5
        elif refuse[0]:
            rc=-5
        else:
            stored[0]=bytes(cpu.mem_read(ptr,5))
            rc=0
        cpu.reg_write(UC_ARM_REG_R0,rc & 0xffffffff)
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    for op in ("sd_read_battery_policy","sd_write_battery_policy"):
        pos=v.addr[op]
        v.cpu.hook_add(UC_HOOK_CODE,policy,None,pos,pos)
    def sample_tick():
        ticks[0]+=5000
        samples.extend([3438]*7)
        v.call("battery_tick")
        assert not samples
    sample_tick()
    for fail in (True,False):
        refuse[0]=fail
        assert v.call("battery_control",1,0)==0
        for _ in range(13):
            sample_tick()
        assert v.call("battery_control",0,v.buffer)==0
        assert int.from_bytes(v.cpu.mem_read(v.buffer,4),"little")==(4150 if fail else 4120)
        assert int.from_bytes(v.cpu.mem_read(v.buffer+8,4),"little")==(6 if fail else 2)
        assert stored[0]==(b"4150\n" if fail else b"4120\n")
    samples.extend([3438]*7)
    assert snapshot()["estimated_pct"]=="100"
    assert v.call("battery_control",2,0)==0 and stored[0]==b"0000\n"
    samples.extend([3438]*7)
    assert snapshot()["estimated_pct"]=="88"
    regs[0x300]=4; regs[0x350]=regs[0x35c]=0; cold[0]=True; samples.extend([3173]*7)
    s=snapshot()
    assert s["adc"]=="3173" and s["mV"]=="3800" and s["adc_reset_retry"]=="1" and s["adc_samples"]=="7",s
    assert reset_edges==[0x20,0] and regs[0x300]==4 and regs[0x534]==0x232
    regs[0x55c]=0x1c; samples.extend([3504]*7); s=snapshot()
    assert (s["external"],s["vchg_ready"],s["cv_low"],s["mV"],s["estimated_pct"])==("1","1","1","4200","unknown"),s
    regs[0x350]=1; regs[0x35c]=1; s=snapshot()
    assert s["adc"]=="unknown" and s["adc_status"]=="irq-owned" and s["adc_initial_done"]=="0x1",s
    assert s["adc_samples"]=="0" and regs[0x35c]==1
    regs[0x564]=0; s=snapshot(); assert s["present"]=="0" and s["adc"]=="unknown" and s["adc_status"]=="no-pack"
    failures.add(0x564); s=snapshot(); assert s["present"]=="unknown" and s["mV"]=="unknown"
    v.put(0x82000004,0); s=snapshot()
    assert s.pop("adc_status")=="presence-unknown" and s.pop("adc_samples")=="0" and all(x=="unknown" for x in s.values()),s
    print("ARM: battery CLI, read-only /proc/battery, simulated MMIO ADC/calibration, charger and ADI failures OK")
finally:
    v.close()

# Exercise the real FatFs policy path across two emulated boots.
import subprocess
import tempfile
with tempfile.TemporaryDirectory() as tmp:
    card=Path(tmp)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    for first in (True,False):
        v=Vita(card,build=os.environ.get("PIOS_ARM_BUILD","build-legacy"))
        try:
            if first:
                v.cpu.mem_write(v.buffer,b"4120\n")
                assert v.call("sd_write_battery_policy",v.buffer,5)==0
            else:
                assert v.call("sd_read_battery_policy",v.buffer,5)==5
                assert bytes(v.cpu.mem_read(v.buffer,5))==b"4120\n"
        finally:
            v.close()
    print("ARM: battery reference persisted across two boots on disposable FAT16")
