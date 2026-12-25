"""Actual ARM kernel boot PMU control routine with synthetic MMIO.
No audio generation, no hardware access. Tests only documented masked
writes, bounded ramp timing, readback, early STOP and old audio gating."""
import os,sys,struct
from pathlib import Path
from unicorn import UC_HOOK_MEM_WRITE, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_MEM_WRITE, UC_MEM_READ
from unicorn.arm_const import UC_ARM_REG_R0,UC_ARM_REG_PC,UC_ARM_REG_LR
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
A=0x82001000; APB=0x8b000000; VBC=0x82003000; DAC=0x8a002000
flds=[0x408,0x40c,0x410,0x534,0x51c,0x4c4,0x478]
cold={0x408:0x82,0x40c:0x60,0x410:0x03,0x534:0x232,0x51c:0,0x4c4:0x5000,0x478:0x3c,
      0x048:0,0x39c:0,0x3a0:0}
def test(variant):
    v=Vita(build=os.environ.get("PIOS_ARM_BUILD","build"),native_clock=False)
    writes=[]; reads=[]; now=[0]; steps=[]; regs=dict(cold)
    if variant=="physical-cold":regs.update({0x408:0x8a,0x40c:0,0x410:0xb})
    if variant=="warm":regs.update(dict(zip(flds,[0xbf,0xe7,0xf,0x132,0x20,0x4000,0x4b])))
    if variant=="trim-off":regs[0x4c4]=0x105a
    if variant=="partial-ramp":regs[0x478]=0x45
    if variant=="under":regs[0x478]=0x3b
    if variant=="over":regs[0x478]=0x4c
    if variant=="clock-source":regs[0x51c]=1
    if variant=="xtl-wait":regs[0x534]=0x231
    if variant=="pa-active":regs[0x3a0]=0x820
    if variant=="wdg-active":regs[0x048]=2
    if variant=="wdg-mismatch":regs[0x410]|=4
    if variant=="preserve":regs.update({0x408:0xc2,0x410:0x13,0x534:0x832,0x4c4:0x5073})
    init=dict(regs)
    try:
        v.put(v.addr['platform'],0)
        v.cpu.mem_map(0x82000000,0x4000)
        v.cpu.mem_map(APB,0x3000)
        v.cpu.mem_map(DAC,0x1000)
        v.put(0x82000004,1<<21)
        if variant=="efuse-active":v.put(APB+0xa8,1<<27)
        if variant=="vbc-active":v.put(VBC+0x18,0x8000)
        def hook(cpu,access,addr,size,val,data):
            assert size==4,(hex(addr),size)
            if addr==0x82000008 and access==UC_MEM_WRITE:
                reads.append(val)
                tag=val^4 if variant=="read-echo" and val==0x478 else val
                r=regs.get(val,0)
                if variant=="wdg-after-gate" and val==0x048 and regs[0x408]&4:r=2
                v.put(0x8200000c,(tag<<16)|r)
            elif A<=addr<A+0x600 and access==UC_MEM_WRITE:
                off=addr-A
                assert off in flds,("unsafe write",hex(addr),hex(val))
                writes.append((off,val,now[0]))
                if variant=="gate-ignored" and off==0x408:return
                if variant=="ldo-ignored" and off==0x478:return
                if off==0x478:
                    assert 0x3c<=regs[off]<val<=0x4b and val==regs[off]+1
                    steps.append((now[0],val))
                if off==0x4c4:assert val==regs[off]|0x4000 and val&0x4000
                regs[off]=val
            elif access==UC_MEM_WRITE:raise AssertionError(("unapproved write",hex(addr),hex(val)))
        v.cpu.hook_add(UC_HOOK_MEM_WRITE,hook,None,0x82000000,0x82002fff)
        # Hook all MMIO writes in APB/VBC/DAC: boot block must never write.
        for lo,hi in ((APB,APB+0x2fff),(DAC,DAC+0xfff),(VBC,VBC+0xfff)):
            v.cpu.hook_add(UC_HOOK_MEM_WRITE,hook,None,lo,hi)
        def timer(cpu,pc,size,data):
            if variant!="timer-stall":now[0]+=1
            cpu.reg_write(UC_ARM_REG_R0,now[0]);cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
        v.cpu.hook_add(UC_HOOK_CODE,timer,None,v.addr['sys_timer_ms'],v.addr['sys_timer_ms'])
        v.call('boot_pmu_run',instruction_limit=20_000_000)
        addr=v.addr['audio_pmu_boot'];state,error,nw,nr,vb,va,failed,wb,wa=struct.unpack('<9I',v.cpu.mem_read(addr,36))
        before,after=struct.unpack('<7H',v.cpu.mem_read(addr+36,14)),struct.unpack('<7H',v.cpu.mem_read(addr+50,14))
        print(variant, 'state',state,'err',error,'addr',hex(failed),'writes',nw,'steps',nr,'valid',hex(vb),hex(va),
              'before',list(map(hex,before)),'after',list(map(hex,after)),flush=True)
        good=variant in ("cold","physical-cold","warm","trim-off","partial-ramp","preserve")
        if good:
            assert state==2 and error==0 and vb==va==0x7f,(state,error)
            expected=(init[0x408]|0xbf,init[0x40c]|0xe7,init[0x410]|0xe,
                      (init[0x534]&~0x300)|0x100,init[0x51c]|0x20,init[0x4c4]|0x4000,0x4b)
            assert tuple(after)==expected and tuple(before)==tuple(init[k] for k in flds),after
            assert nr==0x4b-init[0x478] and nw==len(writes)
            assert all(steps[i][0]-steps[i-1][0]>=2 for i in range(1,len(steps)))
            if variant=="warm":assert not writes
            if variant=="trim-off":assert regs[0x4c4]==0x505a
        else:
            assert state==3 and error!=0,(state,error)
            if variant in ("under","over","clock-source","xtl-wait","pa-active","wdg-active","wdg-mismatch","efuse-active","vbc-active","read-echo"):
                assert not writes,(variant,writes)
            if variant=="ldo-ignored":assert nr==0 and writes[-1][:2]==(0x478,0x3d)
            if variant=="timer-stall":assert nr==1 and len(steps)==1 and writes[-1][:2]==(0x478,0x3d)
            if variant=="gate-ignored":assert len(writes)==1
            if variant=="wdg-after-gate":assert len(writes)==1 and (regs[0x410]&4)==0
            # No playback route/DMA/PA writes when PMU validation failed.
            count=len(writes)
            assert v.call('audio_open',7)==2**32-5
            assert len(writes)==count
        # Boot initializer is one-shot even on failure.
        count=len(writes);v.call('boot_pmu_run');assert count==len(writes)
    finally:v.close()
for variant in ('cold','physical-cold','warm','trim-off','partial-ramp','preserve','under','over','clock-source','xtl-wait','pa-active',
                'wdg-active','wdg-mismatch','efuse-active','vbc-active','read-echo','gate-ignored','wdg-after-gate',
                'ldo-ignored','timer-stall'):
    test(variant)
print("PASS boot PMU: masked stock fields, physical-style stable readback, bounded 2ms DCXO ramp, all failure paths STOP without PA/DSP/RF/flash or retry.")
