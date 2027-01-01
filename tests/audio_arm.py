"""Run the PiOS ARM audio and keypad code on explicitly simulated SC6531E MMIO."""
import os
import struct
import sys
from pathlib import Path
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_R0

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from proc import compile_user_elf
from keypad_matrix import setup as matrix_setup, sample as matrix_sample

VBC, DAC, RAW = 0x82003000, 0x8a002000, 0x80001004
DMAC, GATE = 0x20100000, 0x20500080
channels = (DMAC+0x1080, DMAC+0x10c0)
requests = (DMAC+0x202c, DMAC+0x2028)
v = Vita(build=os.environ.get("PIOS_ARM_BUILD", "build"))
word = lambda a: int.from_bytes(v.cpu.mem_read(a,4),"little")
try:
    if v.session is not None:
        assert 'audio0' in v.command('ls /dev').split()
    assert v.call('audio_open',7) == 2**32-19  # no real backend in preview
    v.put(v.addr['platform'],0)
    # PMU boot transaction is covered separately by audio_pmu_boot_arm.py.
    # Retain historical modeled per-stream reset/restore baselines here.
    v.put(v.addr['audio_pmu_boot'],2)
    v.cpu.mem_map(0x82000000,0x4000)
    v.cpu.mem_map(DMAC,0x3000)
    v.cpu.mem_map(GATE&~0xfff,0x3000)
    v.cpu.mem_map(DAC,0x1000)
    v.cpu.mem_map(0x8b000000,0x3000)
    v.cpu.mem_map(0x8d200000,0x1000)
    v.cpu.mem_map(0x8c000000,0x1000)
    v.put(0x82000004,1<<21)
    regs={0x408:0x82,0x40c:0x60,0x380:0x20}
    bad=set()
    pa_writes=[]
    idle_writes=[]
    stuck_idle=[False]
    stuck_profile=[False]
    samples=[[],[]]
    now=[0]
    stuck_irq=[False]
    dma_status=[0,0]
    armed=[False,False]
    allow_transfer=[True,True]
    dirty_pause=[False,False]
    control_history=[]
    cpu_nonzero=[]
    submitted=[]
    offsets=[0,0]
    enables=[0,0]
    cursor=[0]
    def dma_write(cpu,access,a,size,val,data):
        if a==GATE+0x1000: v.put(GATE,word(GATE)|val)
        elif a==GATE+0x2000: v.put(GATE,word(GATE)&~val)
        for i,ch in enumerate(channels):
            if a==ch+8:
                armed[i]=bool(val&1)
                if armed[i]:
                    offsets[i]=0
                    addr=word(ch+16)
                    assert 0x14000000<=addr and addr+320<=0x14374000 and addr%32==0,hex(addr)
                    assert (word(ch+20),word(ch+24))==(VBC+(4 if i==0 else 0),0x50300140)
                    assert word(ch+28) in (320,640,960,1280)
                    assert enables[i]==0x12
                    assert val==0x30001 and word(requests[i])==3+i and word(GATE)&1
                    submitted.append((i,addr))
            elif a==ch+12:
                enables[i]=val&0x13
                dma_status[i]&=~((val>>16)&0x1f00)
            elif a==ch: dirty_pause[i]=bool(val&1)
    def dma_read(cpu,access,a,size,val,data):
        for i,ch in enumerate(channels):
            if a==ch+12: v.put(a,dma_status[i])
            elif a==ch: v.put(a,0x10001 if dirty_pause[i] else 0)
    v.cpu.hook_add(UC_HOOK_MEM_WRITE,dma_write,None,DMAC,DMAC+0x2fff)
    v.cpu.hook_add(UC_HOOK_MEM_READ,dma_read,None,DMAC,DMAC+0x2fff)
    v.cpu.hook_add(UC_HOOK_MEM_WRITE,dma_write,None,GATE,GATE+0x2000)
    def device_transfers():
        for i,ch in enumerate(channels):
            if not armed[i] or not allow_transfer[i]: continue
            assert word(ch+8)&1 and word(VBC+0x18)&0xe000==0xe000
            addr=word(ch+16)+offsets[i]
            samples[(word(ch+20)-VBC)//4].extend(struct.unpack('<160H',v.cpu.mem_read(addr,320)))
            offsets[i]+=320
            if offsets[i]<word(ch+28): continue
            armed[i]=False
            dma_status[i]|=0x300
            v.put(ch+8,word(ch+8)&~1)
            if enables[i]&2:
                v.put(0x80000000,1<<31)
                assert v.call('audio_dma_irq')==1
                v.put(0x80000000,0)
                assert not (enables[i]&2 and dma_status[i]&512)
    def write(cpu,access,a,size,val,data):
        if a==VBC+0x18 or a==0x82001414:
            control_history.append((a,val))
        if a==0x82000008:
            tag=val ^ (4 if val in bad else 0)
            v.put(0x8200000c,(tag<<16)|regs.get(val,0))
        elif 0x82001000<=a<0x82002000:
            reg=a-0x82001000
            assert (0x380<=reg<=0x3d4 or reg in (0x2b0,0x2b8,0x408,0x40c,0x414,0x548)),hex(a)
            regs[reg]=(val|0x40) if reg==0x3a4 and stuck_profile[0] else val
            if reg==0x3a4: pa_writes.append(regs[reg])
            if reg==0x3a8:
                if stuck_idle[0]: regs[reg] |= 0x40
                idle_writes.append(regs[reg])
        elif a in (VBC,VBC+4):
            samples[(a-VBC)//4].append(val)
            if val: cpu_nonzero.append((a,val))
        elif a==VBC+0x1c8:
            assert val in (2,3)
            if not stuck_irq[0]: v.put(RAW,word(RAW)&~4)
    v.cpu.hook_add(UC_HOOK_MEM_WRITE,write,None,0x82000000,0x82003fff)
    def clock(cpu,pc,size,data):
        cpu.reg_write(UC_ARM_REG_R0,now[0])
        cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    timer=v.addr['sys_timer_ms']
    v.cpu.hook_add(UC_HOOK_CODE,clock,None,timer,timer)
    def poll(ms):
        now[0]=ms
        v.call('audio_poll')
        curr=word(VBC+0x20)&255
        if curr<cursor[0]: device_transfers()
        cursor[0]=curr
    def press(k):
        matrix_sample(v, [18] if k > 0 else [], now[0], 1 if k > 0 else 16)
    def abort_stream():
        v.call('audio_close')
        v.call('local_pcm_abort')
    def ready():
        v.put(RAW,4)
    def pos(sample):
        v.put(VBC+0x20,sample|(sample<<8))
    def start():
        now[0]=0
        pos(0)
        assert v.call('audio_open',7)==0
        assert v.call('audio_open',9)==2**32-16
    # No ADI echo => no codec enable, proper rollback of shared gates.
    bad.add(0x40c); assert v.call('audio_open',7)==2**32-5
    assert word(0x8b0001c4)==0 and word(0x8b0000a8)==0
    bad.clear()
    # A future peripheral or another owner must not lose its request route.
    v.put(DMAC+0x2000,3)
    assert v.call('audio_open',7)==2**32-16
    assert word(DMAC+0x2000)==3 and word(requests[0])==0 and word(requests[1])==0
    assert word(GATE)==0 and not submitted
    v.put(DMAC+0x2000,0); start()
    # The chip, not elapsed time alone, must acknowledge factory calibration.
    poll(5); poll(15); poll(25); poll(145)
    assert v.call('audio_write',v.buffer,2)==2**32-110
    assert word(DAC)&5==0 and regs[0x380]==0x20 and regs[0x408]==0x82
    abort_stream()
    # Independent run with hardware calibration completion injected.
    regs[0x3d4]=0
    # Nonzero prior settings from another profile. Preserve unrelated top
    # bits but clear all four real gain fields and both SDM soft resets.
    regs[0x3a4]=0x4044; regs[0x398]=0x1c0
    # Physical reset state here is unknown. In the original backup run
    # a controlled 0x0840 seed converges to zero before calibration. Use
    # two unrelated preserved bits to detect an erroneous whole-word write.
    regs[0x3a8]=0x1844; idle_writes.clear()
    v.put(DAC,0x20); v.put(DAC+0x14,0x308); v.put(DAC+0x1c,1)
    start(); poll(5); poll(15)
    vbon=[i for i,(a,w) in enumerate(control_history) if a==VBC+0x18 and w&0x8000][-1]
    rst=[i for i,(a,w) in enumerate(control_history) if a==0x82001414 and w&0x40][-1]
    assert vbon<rst and not any(armed),control_history[-20:]
    assert regs[0x3d4]==0xe006
    regs[0x3d4]|=0x1400; poll(25); poll(30)
    assert word(DAC)&5==5 and word(DAC+12)&15==10
    assert pa_writes[-6:]==[0x4f44,0x6f44,0x6044,0x6004,0x6000,0x6f00],pa_writes
    assert regs[0x3a4]==0x6f00 and regs[0x398]==0x12
    assert idle_writes==[0x1804,0x1004,0x40,0x1004] and regs[0x3a8]==0x1004,idle_writes
    assert (word(DAC),word(DAC+0x14),word(DAC+0x1c))==(5,8,0)
    assert word(VBC+0x18)&0xe000==0xe000 and word(VBC+0x1c4)&3==2
    assert word(DAC+8)&0x198==0x180 and word(VBC+0x48)&0xfff==0x17f
    samples[0].clear(); samples[1].clear()
    pcm=[32767,-32768,1,-1]
    v.cpu.mem_write(v.buffer,struct.pack('<4h',*pcm))
    assert v.call('audio_write',v.buffer,8)==8
    ready()
    pos(80); poll(40); poll(40); assert not samples[0]
    pos(152); poll(49); assert not samples[0]
    pos(0); poll(50)
    expected=[32767,32768,1,65535]+[0]*156
    assert samples[0]==samples[1]==expected
    # The actual physical console dispatcher consumes a held # without
    # repeats. Its release must not leak, including when the owner exits.
    matrix_setup(v, {18: 35})
    v.put(v.addr['fb_owner'],7); v.put(v.addr['input_owner'],7)
    press(35); press(35); assert word(DAC+12)&0x4000
    assert v.call('audio_write',v.buffer,8)==8
    press(-35); press(35); assert not word(DAC+12)&0x4000
    v.put(v.addr['fb_owner'],0); v.put(v.addr['input_owner'],0); press(-35)
    samples[0].clear(); samples[1].clear()
    pos(120); poll(65); assert not samples[0]
    pos(0); poll(70); assert samples[0]==samples[1]==[0]*160
    # Terminal # does not mute the speaker. A second tap restores text mode.
    press(35); press(-35); press(35); press(-35)
    assert not word(DAC+12)&0x4000
    # A stuck global IRQ must not drain software PCM or overwrite banks.
    stuck_irq[0]=True; ready()
    before=len(samples[0])
    for ms in range(71,320,2):
        poll(ms); poll(ms)
    assert len(samples[0])==before
    poll(320); assert v.call('audio_write',v.buffer,2)==2**32-110
    abort_stream()
    assert not word(VBC+0x18)&0x8000 and not word(DAC)&5
    assert regs[0x380]==0x20 and regs[0x408]==0x82 and regs[0x40c]==0x60
    assert regs[0x3a4]==0x4044 and regs[0x398]==0x1c0
    assert regs[0x3a8]==0x1844,hex(regs[0x3a8])
    assert (word(DAC),word(DAC+0x14),word(DAC+0x1c))==(0x20,0x308,1)
    # A wrong hardware clock must not be papered over by a 20 ms timer.
    regs[0x3d4]=0x1400
    # This setup must not touch a live path or begin a transfer if the
    # factory-idle mask is rejected; do not generalize it to jack sensing.
    regs[0x39c]=0x2001; idle_writes.clear(); nsub=len(submitted)
    assert v.call('audio_open',7)==2**32-16 and not idle_writes and regs[0x39c]==0x2001
    regs[0x39c]=0; stuck_idle[0]=True
    assert v.call('audio_open',7)==2**32-5 and len(submitted)==nsub and regs[0x3a8]==0x1844
    stuck_idle[0]=False
    # If both bits already match, this path neither writes nor restores
    # the register. Separate calibration is skipped by the ready fixture.
    regs[0x3a8]=0x1004; idle_writes.clear()
    start(); poll(5); poll(10); samples[0].clear(); samples[1].clear()
    for ms in range(1,251):
        pos((ms*40)%160); poll(10+ms)  # real wraps, but every 4 ms
    assert not samples[0] and v.call('audio_write',v.buffer,2)==2**32-110
    abort_stream()
    assert not idle_writes and regs[0x3a8]==0x1004
    # Same stuck IRQ, independent read cursor at a genuine 8 kHz.
    start(); poll(5); poll(10); samples[0].clear(); samples[1].clear()
    v.cpu.mem_write(v.buffer,struct.pack('<160h',*([1000]*160)))
    total=0
    for delta in range(0,721,5):
        v.put(DAC+0x20,2 if delta==20 else 0)  # controlled mute-status fixture
        pos((8*delta)%160); poll(10+delta); poll(10+delta)
        if total<5760:
            rc=v.call('audio_write',v.buffer,2*min(160,5760-total))
            if rc!=2**32-11: total+=rc//2
        assert len(samples[0])==len(samples[1])==(delta//20)*160
    assert total==5760 and samples[0]==samples[1]==[1000]*5760
    assert not cpu_nonzero and submitted[-1][1]==submitted[-2][1]
    abort_stream()
    assert word(GATE)==0 and not any(map(word,requests))
    v.put(v.addr['platform'],1)
    if v.session is not None:
        report=v.command('cat /proc/audio')
        while '\n[offset ' in report:   # legacy framed cat paginates; normal PTY streams
            head, off=report.rsplit('\n[offset ',1)
            report=head+v.command('cat /proc/audio '+off.rstrip(']'))
        assert 'blocks=36' in report and 'sent=5760' in report and 'wraps=36' in report,report
        assert 'dt_ms=20 irq_before=1 after=1' in report,report
        assert 'dma=36/36 nz=5760 peak=1000' in report,report
        assert 'pa=6f00' in report and 'before=4044/1c0 mix=12' in report,report
        assert 'sdm1=8 adloop=0 mute_hw=0 seen=5' in report,report
        assert 'board_idle13a8 before=1004 after=1004 play=1004 reads=7' in report,report
    v.put(v.addr['platform'],0)
    # A route that refuses a profile bit must not start playing.
    nsub=len(submitted); stuck_profile[0]=True
    start(); poll(5); poll(10); assert v.call('audio_write',v.buffer,2)==2**32-5
    assert len(submitted)==nsub and not word(VBC+0x18)&0x8000
    abort_stream(); stuck_profile[0]=False
    assert word(GATE)==0 and not any(map(word,requests)) and regs[0x3a4]==0x4044
    # Hardware endpoint separation, not analogue LR guesswork: feed four
    # distinct frames through the real ARM driver and verify both DMA lanes.
    start(); poll(5); poll(10)
    assert v.call('audio_set_channels',7,2)==0
    v.cpu.mem_write(v.buffer,struct.pack('<8h',1200,0,0,-800,400,400,600,-600))
    assert v.call('audio_write',v.buffer,16)==16
    assert v.call('audio_set_channels',7,1)==2**32-16
    pos(128); poll(26); pos(0); poll(30)
    assert samples[0][-160:]==[1200,0,400,600]+[0]*156
    assert samples[1][-160:]==[0,(-800)&65535,400,(-600)&65535]+[0]*156
    assert submitted[-1][1]!=submitted[-2][1]
    abort_stream()
    # All documented shared PCM API rates. Bypass remains identical to
    # the physically verified 8 kHz route; no experimental EQ or clock writes.
    for rate, mode in [(8000,10),(16000,6),(22050,5),(32000,3),(44100,2),(48000,1)]:
        start()
        assert v.call('audio_set_rate',9,rate)==2**32-9
        assert v.call('audio_set_rate',7,12000)==2**32-22
        assert v.call('audio_set_rate',7,rate)==0
        assert v.call('audio_set_channels',7,2)==0
        poll(5); poll(10)
        assert word(DAC+12)&15==mode
        assert word(VBC+0x48)&0xfff==0x17f
        samples[0].clear(); samples[1].clear()
        pcm=v.call('malloc',640); assert pcm
        v.cpu.mem_write(pcm,struct.pack('<320h',*([800,1200]*160)))
        frames=0
        for delta in range(0,201):
            pos((rate*delta//1000)%160); poll(10+delta); poll(10+delta)
            rc=v.call('audio_write',pcm,640)
            assert rc==2**32-11 or rc>0
            if rc!=2**32-11:frames+=rc//4
        # 200 ms, one block per observed hardware wrap; all user PCM
        # reaches the right lane and left lane independently.
        expected=rate*200//(160*1000)
        assert len(samples[0])==len(samples[1])==expected*160,(rate,expected,len(samples[0]))
        assert samples[0]==[800]*(expected*160) and samples[1]==[1200]*(expected*160)
        assert frames>=expected*160
        assert v.call('audio_set_rate',7,8000 if rate!=8000 else 16000)==2**32-16
        abort_stream();v.call('free',pcm)
        assert word(GATE)==0 and not any(map(word,requests))
    print('ARM: all six documented rates, actual stereo DMA fragments and rate lock.')

    # Two complete periods without a scheduler pass. Only DMA IRQs run
    # between requests. Distinct PCM detects a stale or overwritten bank.
    free=v.call('page_free_count')
    start()
    assert v.call('audio_set_rate',7,48000)==0
    poll(5);poll(10)
    pcm=v.call('malloc',8192);assert pcm
    waves=list(range(4096))
    v.cpu.mem_write(pcm,struct.pack('<4096h',*waves))
    assert v.call('audio_write',pcm,8192)==8192
    assert v.call('page_free_count')==free-4
    samples[0].clear();samples[1].clear()
    pos(144);poll(13);pos(32);poll(14)
    first=word(channels[0]+16)
    for _ in range(7): device_transfers()
    assert samples[0]==samples[1]==waves[:1280]
    assert word(channels[0]+16)!=first
    pos(144);poll(39);pos(32);poll(40)
    assert word(channels[0]+16)==first
    abort_stream();v.call('free',pcm)
    assert v.call('page_free_count')==free
    print('PASS ARM: IRQ-only period switch, cyclic reuse and audio page release.')

    # Exhaust the real page allocator at each acquisition boundary.
    # A partial allocation must not leak a page or leave a channel owned.
    held=[]
    while v.call('page_free_count')>1:
        held.append(v.call('page_alloc'))
    assert v.call('audio_open',7)==2**32-12
    assert v.call('page_free_count')==1 and not any(map(word,requests))
    for _ in range(2): v.call('page_free',held.pop())
    start()
    assert v.call('audio_set_rate',7,48000)==0
    assert v.call('audio_write',v.buffer,320)==2**32-12
    assert v.call('page_free_count')==1
    v.call('page_free',held.pop())
    assert v.call('audio_write',v.buffer,320)==320
    abort_stream()
    for page in held: v.call('page_free',page)
    assert v.call('page_free_count')==free
    print('PASS ARM: allocation failure, retry and release under pressure.')

    # FM capture uses a three-slot IRQ-driven ring of 4 hardware fragments.
    # Verify that no app read is required to rearm; model real completion,
    # partial reads, overrun accounting, poll fallback and restoration.
    fm_buffer=v.call('malloc',1280);assert fm_buffer
    free=v.call('page_free_count')
    start();poll(5);poll(10)
    rx=DMAC+0x1100
    old_mux=word(VBC+0x3c)
    assert v.call('local_fm_period',9,fm_buffer,1280)==2**32-9
    assert v.call('local_fm_period',7,fm_buffer,1280)==2**32-11
    assert word(VBC+0x3c)&3==1 and word(VBC+0x18)&0xe800==0xe800
    assert word(rx+16)==VBC+8 and word(rx+24)==0x50100140 and word(rx+28)==1280
    ring_base=word(rx+20)
    def capture(value,ms,irq=True):
        addr=word(rx+20)
        assert addr in range(ring_base,ring_base+6*1280,1280)
        v.cpu.mem_write(addr,struct.pack('<640h',*([value]*640)))
        now[0]=ms
        v.put(rx+8,0);v.put(rx+12,512)
        if irq:
            v.put(0x80000000,1<<31)
            assert v.call('audio_dma_irq')==1
            v.put(0x80000000,0)
            assert word(rx+20)!=addr and word(rx+8)&1
    def fm_read(n,value):
        assert v.call('local_fm_period',7,fm_buffer,n*2)==n*2
        assert bytes(v.cpu.mem_read(fm_buffer,n*2))==struct.pack('<%dh'%n,*([value]*n))
    def fm_stats():
        v.call('local_fm_status',v.buffer)
        return struct.unpack('<12Ii',v.cpu.mem_read(v.buffer,52))
    capture(123,24)
    fm_read(160,123)
    capture(234,37)
    capture(345,50)
    capture(346,63)
    capture(347,76)
    assert fm_stats()[5]==0
    capture(348,89)  # drop the unread 480 samples from first slot
    fm_read(640,234)
    for value in range(345,349):fm_read(640,value)
    assert v.call('local_fm_period',7,fm_buffer,1280)==2**32-11
    capture(456,103,False)
    fm_read(640,456)
    stats=fm_stats()
    assert stats[:8]==(1,1,7,4480,4000,480,6,1),stats
    assert stats[8:12]==(79,13,14,0),stats
    v.put(rx+8,0);v.put(rx+12,512)
    abort_stream()
    assert word(VBC+0x3c)==old_mux and not word(VBC+0x18)&0x800
    assert not word(DMAC+0x2020)
    assert v.call('page_free_count')==free
    print('PASS ARM: FM IRQ/poll capture, bounded ring and exact overrun accounting, mux restoration')
    start();poll(5);poll(10)
    assert v.call('local_fm_period',7,fm_buffer,1280)==2**32-11
    # Hardware idle with no completion: bounded timeout and full cleanup.
    v.put(rx+8,0);v.put(rx+12,0)
    now[0]=271
    assert v.call('local_fm_period',7,fm_buffer,1280)==2**32-110
    assert fm_stats()[-1]==-110 and not word(VBC+0x18)&0x800
    assert not word(DMAC+0x2020)
    abort_stream()
    assert v.call('page_free_count')==free
    print('PASS ARM: FM timeout cleanup')

    v.call('free',fm_buffer)

    # Close drains queued PCM, plus two zero banks for the hardware tail.
    start();poll(5);poll(10)
    v.cpu.mem_write(v.buffer,struct.pack('<160h',*([800]*160)))
    assert v.call('audio_write',v.buffer,320)==320
    samples[0].clear();samples[1].clear()
    v.call('audio_close')
    assert v.call('audio_open',9)==2**32-16
    for delta in range(0,81,5):
        pos(8*delta%160);poll(10+delta)
    assert samples[0]==samples[1]==[800]*160+[0]*320
    assert not word(VBC+0x18)&0x8000 and word(GATE)==0
    assert v.call('audio_open',9)==0
    v.call('audio_close')
    assert not word(VBC+0x18)&0x8000
    # A blocked DMA may never hold route ownership indefinitely on close.
    start();poll(5);poll(10);assert v.call('audio_write',v.buffer,320)==320
    v.call('audio_close');poll(511)
    assert not word(VBC+0x18)&0x8000 and word(GATE)==0

    # Partial completion cannot overwrite a retained DMA source.
    start();poll(5);poll(10)
    v.cpu.mem_write(v.buffer,struct.pack('<160h',*([800]*160)))
    assert v.call('audio_write',v.buffer,320)==320
    allow_transfer[1]=False;nsub=len(submitted)
    for delta in range(0,281,5):
        pos((8*delta)%160);poll(10+delta)
    assert len(submitted)==nsub+2 and v.call('audio_write',v.buffer,2)==2**32-110
    abort_stream();allow_transfer[1]=True
    assert not any(armed) and word(GATE)==0 and not any(map(word,requests))
    print('ARM: paired-completion guard, bounded drain and restoration.')
    # Actual SVC fd path, full PCM queue must never block game graphics/input.
    elf=compile_user_elf(r'''
        static uint16_t pixels[160*128];
        static void check(int cond,int code) { if (!cond) sys_exit(code); }
        void _start(void) {
            int fb=sys_open("/dev/fb0",1), keys=sys_open("/dev/input0",0);
            int fd=sys_open("/dev/audio0",1);
            check(fb>=0 && keys>=0 && fd>=0,11);
            check(svc3(52,fd,0x4101,3)==-22 && svc3(52,fd,0x4101,2)==0,18);
            check(svc3(52,fd,0x4104,1)==-22,19);
            check(sys_write(fd,pixels,1920)==1920,12);
            check(sys_write(fd,pixels,256)==128,13);
            for (unsigned n=0;n<5;++n) {
                check(sys_write(fd,pixels,4)==-11,14);
                unsigned event[3]={0};
                check(svc3(52,keys,0x4901,(uint32_t)(uintptr_t)event)>=0,15);
                pixels[0]=(uint16_t)(0x2000+n);
                check(sys_write(fb,pixels,sizeof pixels)==sizeof pixels,16);
            }
            int info=sys_open("/proc/audio",0);
            check(info>=0,20);
            char report[64];
            check(sys_read(info,report,sizeof report)>20 && report[0]=='r' &&
                  report[6]=='s',21); /* route=speaker */
            check(sys_close(info)==0,22);
            check(sys_close(fd)==0,17);
            sys_exit(0);
        }
    ''')
    name=b'audio-svc-test\0'
    alloc=v.call('malloc',len(elf)+len(name));assert alloc
    v.cpu.mem_write(alloc,elf+name)
    pid=v.call('proc_create_elf_mem',alloc,len(elf),2,0,alloc+len(elf))
    v.call('free',alloc);assert 0<pid<0x80000000,hex(pid)
    for _ in range(20):
        v.call('proc_run')
        if v.call('proc_wait',pid,v.buffer)==pid:
            assert word(v.buffer)==0,('audio syscall fixture',word(v.buffer))
            break
    else: raise AssertionError("game blocked on full PCM queue without DAC event")
    poll(now[0]+501)
    v.put(v.addr['platform'],1)
    if v.session is not None:
        report=v.command('cat /proc/audio')
        assert 'full=5' in report and 'in=512' in report,report
        assert 'sent=0' in report and 'discarded=512' in report,report
        assert 'audio' in v.command('ls /proc').split()
    report_addr=v.call('malloc',2048);assert report_addr
    n=v.call('audio_snapshot',report_addr,2048);assert 0<n<2048
    report=bytes(v.cpu.mem_read(report_addr,n)).decode()
    assert 'route=none' in report and 'full=5' in report and 'discarded=512' in report and 'PMU-BOOT PASS' in report,report
    v.call('free',report_addr)
    print('PASS ARM: protected startup/calibration, stock normal output, exact DMA samples, mute, timeout, exclusive routing and nonblocking SVC.')
finally:
    v.close()
