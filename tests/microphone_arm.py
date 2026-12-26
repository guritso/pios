"""Real ARM capture driver on simulated ADC/DMA MMIO.
Numeric register sentinels remain in memory; no hardware/audio device.
Test explicit local control, no capture on open, ADC-only route, DMA/cache
ownership, settling, gain, overflow, stop/revocation and failure rollback.
"""
import os,sys,struct
from pathlib import Path
from unicorn import UC_HOOK_CODE,UC_HOOK_MEM_WRITE,UC_HOOK_MEM_READ
from unicorn.arm_const import UC_ARM_REG_R0,UC_ARM_REG_PC,UC_ARM_REG_LR
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
from proc import compile_user_elf

VBC=0x82003000; DAC=0x8a002000; APB=0x8b000000; DMAC=0x20100000
CH=DMAC+0x1100; REQ=DMAC+0x2020; GATE=0x20500080

def run(case):
    v=Vita(build=os.environ.get("PIOS_ARM_BUILD","build"),native_clock=False)
    try:
        v.call("schedule",1)
        def info():
            assert v.call('mic_control',0x4120,0,v.buffer)==0
            return struct.unpack('<6IiI',v.cpu.mem_read(v.buffer,32))
        def ctl(op,arg):return v.call('mic_control',op,arg,0)
        def err(n):return 2**32-n
        assert info()[0:4]==(1,0,0,8000)
        assert info()[6]==-19
        assert ctl(0x4121,1)==err(19)
        v.put(v.addr['platform'],0);v.put(v.addr['audio_pmu_boot'],2)
        for base,size in ((0x82000000,0x4000),(APB,0x3000),(DAC,0x1000),
                          (DMAC,0x3000),(GATE&~0xfff,0x3000),(0x8d200000,0x1000)):
            v.cpu.mem_map(base,size)
        v.put(0x82000004,1<<21)
        regs={0x408:0xbf,0x40c:0xe7,0x380:0,0x390:0,0x398:0x40,
              0x39c:0,0x3a0:0,0x2b0:0,0x3d4:0x1400}
        if case=='cal-timeout':regs[0x3d4]=0
        if case=='pa-active':regs[0x3a0]=0x820
        init=dict(regs)
        writes=[]; now=[0]; status=[0]; armed=[False]; pause=[False]
        arm_times=[]; dma_dst=[]; transfer_count=[0]; pending=[False]
        word=lambda a:struct.unpack('<I',v.cpu.mem_read(a,4))[0]
        def write(cpu,access,a,size,val,data):
            writes.append((a,val))
            if a==0x82000008:
                v.put(0x8200000c,(val<<16)|(regs.get(val,0)&0xffff))
            elif 0x82001000<=a<0x82001600:
                off=a-0x82001000
                assert (0x380<=off<=0x3d4 or off in (0x2b0,0x2b8,0x408,0x40c,0x414)),hex(a)
                regs[off]=val
                if off==0x3a0:
                    assert not val&0x0ba5,("output enabled",hex(val))
                    if val&2:
                        assert word(APB+0x1c4)&0x18==0x18
                        assert regs[0x398]&0x3f==0x12
                        assert regs[0x380]&0x580==0x580 and regs[0x39c]&0x3823==0x1800
                        assert regs[0x390]&0x580==0x580 and regs[0x2b0]&0x3c==0x3c and val==0x1002
                if off==0x39c:assert not val&0x2023
            elif a==DAC:assert val&15 in (0,15)
            elif a in (VBC,VBC+4):assert val==0
            elif a==GATE+0x1000:v.put(GATE,word(GATE)|val)
            elif a==GATE+0x2000:v.put(GATE,word(GATE)&~val)
            elif a==CH+8:
                armed[0]=bool(val&1)
                if armed[0]:
                    assert val==0x20001 and word(REQ)==5 and word(CH+16)==VBC+8
                    dst=word(CH+20)
                    assert dst==v.addr['mic_dma_samples'] and dst%32==0
                    assert word(CH+24)==0x50100140 and word(CH+28)==320
                    arm_times.append(now[0]);dma_dst.append(dst)
            elif a==CH+12:status[0]&=~((val>>16)&0x1f00)
            elif a==CH:pause[0]=bool(val&1)
        def read(cpu,access,a,size,val,data):
            if a==CH+12:v.put(a,status[0])
            elif a==CH:v.put(a,0x10001 if pause[0] and case!='dma-stop-fault' else 0)
        for start,end in ((0x82000000,0x82003fff),(DAC,DAC+0xfff),
                          (DMAC,DMAC+0x2fff),(GATE,GATE+0x2000),
                          (APB,APB+0x2fff),(0x8d200000,0x8d200fff)):
            v.cpu.hook_add(UC_HOOK_MEM_WRITE,write,None,start,end)
        v.cpu.hook_add(UC_HOOK_MEM_READ,read,None,CH,CH+0x3f)
        def timer(cpu,pc,size,data):
            cpu.reg_write(UC_ARM_REG_R0,now[0]);cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
        v.cpu.hook_add(UC_HOOK_CODE,timer,None,v.addr['sys_timer_ms'],v.addr['sys_timer_ms'])
        def tick(ms):
            now[0]=ms;v.call('mic_poll')
        def transfer(ms):
            # Synthetic peripheral model writes fixed numeric sentinels
            # to the actual kernel DMA target, then sets hardware completion.
            now[0]=ms
            assert armed[0] and word(VBC+0x18)&0x8800==0x8800 and word(DAC)&15==15
            assert regs[0x3a0]&2 and not regs[0x3a0]&0x0ba5
            v.cpu.mem_write(dma_dst[-1],struct.pack('<160h',*([300,-200,100,0]*40)))
            armed[0]=False;status[0]|=0x300;v.put(CH+8,word(CH+8)&~1)
            transfer_count[0]+=1;tick(ms)
        pid=1
        assert v.call('tty_local_control',v.call('proc_by_pid',pid))==1
        n=len(writes)
        assert v.call('mic_open',pid)==err(13)
        assert ctl(0x4121,2)==err(22) and ctl(0x4122,8)==err(22)
        assert ctl(0x4121,1)==0 and info()[4]==7
        assert v.call('mic_open',pid)==0 and v.call('mic_open',2)==err(16)
        assert not info()[2] and v.call('mic_read',pid,v.buffer,0)==0
        assert v.call('mic_read',pid,v.buffer,1)==err(22)
        assert v.call('mic_read',2,v.buffer,2)==err(9)
        assert v.call('mic_set_rate',pid,44100)==err(22)
        assert v.call('mic_set_channels',pid,2)==err(22)
        assert v.call('audio_open',pid)==err(16)
        assert not len(writes)-n,("control/open powered mic",writes[n:])
        requested=int(case[4:]) if case.startswith('rate') else 16000
        assert v.call('mic_set_rate',pid,requested)==0
        if case=='foreign-dma':v.put(DMAC+0x2000,5)
        assert v.call('mic_set_lane',pid,2)==err(22)
        lane=0 if case=='rate8000' else 1
        if not lane:assert v.call('mic_set_lane',pid,lane)==0
        rc=v.call('mic_read',pid,v.buffer,2)
        if case in ('foreign-dma','pa-active'):
            assert rc==err(16) and info()[2]==0
            assert not arm_times and not (regs[0x3a0]&2)
            if case=='foreign-dma':assert word(DMAC+0x2000)==5
            else:assert regs[0x3a0]==0x820
            v.call('mic_close',pid)
            print('PASS',case,'foreign ownership preserved')
            return
        assert rc==err(11) and info()[2]==1
        assert v.call('mic_set_rate',pid,12000 if requested==8000 else 8000)==err(16)
        tick(5)
        if case=='cal-timeout':
            tick(15);tick(25);tick(150)
            assert info()[6]==-110 and info()[2]==0 and not arm_times
            assert not regs[0x3a0]&2 and not word(VBC+0x18)&0x8800
            v.call('mic_close',pid)
            print('PASS calibration timeout: no capture and rollback')
            return
        tick(10)
        assert word(VBC+0x18)&0xfe00==0x8800 and word(DAC)&15==15
        gates=[val&0x18 for addr,val in writes if addr==APB+0x1c4]
        assert gates==[0,0x18],gates
        assert word(DAC+0x18)&15==requested//4000 and word(VBC+0x80)&0x3f==lane
        assert v.call("mic_set_lane",pid,1-lane)==err(16)
        assert regs[0x3a0]&2 and regs[0x398]==0x1d2
        if case.startswith('rate'):
            nblocks=(requested//8)//160+2
            for i in range(1,nblocks+1):
                transfer(10+(i*160000+requested-1)//requested)
            assert v.call('mic_read',pid,v.buffer,2)==2
            v.call('mic_close',pid)
            assert not regs[0x3a0]&2 and not info()[2] and word(REQ)==0
            print('PASS ADC rate',requested,'mode',requested//4000,'actual DMA read')
            return
        if case=='dma-stop-fault':
            assert ctl(0x4121,0)==err(5)
            assert not word(VBC+0x18)&0x8800 and not word(DAC)&0xa and not regs[0x3a0]&2
            assert v.call('mic_read',pid,v.buffer,2)==err(13) and ctl(0x4121,1)==err(5)
            v.call('mic_close',pid);assert v.call('audio_open',pid)==err(16)
            print('PASS failed DMA stop: ADC cut, destination quarantined, no reopen')
            return
        if case=='no-dma':
            tick(261)
            assert info()[6]==-110 and info()[2]==0 and not regs[0x3a0]&2
            v.call('mic_close',pid)
            print('PASS no ADC DMA completion: timeout and restore')
            return
        for i in range(1,13):
            transfer(10+i*10)
            assert v.call('mic_read',pid,v.buffer,32)==err(11)
        transfer(140)
        assert v.call('mic_read',pid,v.buffer,160)==160
        assert any(v.cpu.mem_read(v.buffer,160))
        assert v.call('mic_read',pid,v.buffer,2)==err(11)
        for t in range(150,260,10):transfer(t)
        assert info()[7]>0
        assert ctl(0x4122,0)==0 and (regs[0x398]&0x1c0)==0
        assert v.call('mic_read',pid,v.buffer,2)==err(11)
        assert ctl(0x4121,0)==0 and not info()[2]
        assert not regs[0x3a0]&2 and not word(VBC+0x18)&0x8800 and not word(DAC)&0xa
        assert word(REQ)==0 and word(GATE)==0 and not armed[0]
        assert all(regs[k]==init[k] for k in (0x380,0x390,0x398,0x39c,0x3a0,0x2b0)) and word(APB+0x1c4)&0x18==0
        assert not any(v.cpu.mem_read(v.addr['mic_dma_samples'],320))
        assert v.call('mic_read',pid,v.buffer,2)==err(13)
        n=len(writes)
        assert ctl(0x4121,1)==0 and v.call('mic_read',pid,v.buffer,2)==err(13)
        assert len(writes)==n
        v.call('mic_close',pid)
        assert v.call('mic_open',pid)==0
        v.call('mic_close',pid)
        assert info()[5]==0 and not info()[2]
        # ABI 90 is SYS_AUDIO_CONTROL. 84 is SYS_GETUID on current kernels.
        # Actual local ARM user syscall: enable, reserve, ioctl, read
        # EAGAIN (not blocked), close, then disable. No DMA is modeled
        # during the user process; it cannot observe synthetic mic data.
        elf=compile_user_elf(r'''
            void _start(void) {
                static uint32_t state[8];
                static uint16_t b[2];
                if(svc3(90,0x4121,0,0)!=0)sys_exit(1);
                if(sys_open("/dev/audioin0",0)!=-13)sys_exit(2);
                if(svc3(90,0x4120,(uintptr_t)state,32)!=0 || state[1]||state[2])sys_exit(3);
                if(svc3(90,0x4121,1,0)!=0)sys_exit(4);
                int fd=sys_open("/dev/audioin0",0);
                if(fd<0)sys_exit(5);
                if(svc3(90,0x4120,(uintptr_t)state,32)!=0 || state[2])sys_exit(6);
                if(svc3(52,fd,0x4103,8000)!=0)sys_exit(7);
                if(svc3(48,fd,-1,0)!=-22)sys_exit(12);
                if(svc3(68,fd,2,0)!=-13)sys_exit(13); /* F_SETFD */
                if(svc3(67,0,0,0)!=-16)sys_exit(14); /* exclusive device */
                if(sys_read(fd,b,4)!=-11)sys_exit(8);
                if(svc3(90,0x4120,(uintptr_t)state,32)!=0 || !state[2])sys_exit(9);
                if(svc3(90,0x4121,0,0)!=0 || sys_read(fd,b,4)!=-13)sys_exit(10);
                if(sys_close(fd)!=0)sys_exit(11);
                sys_exit(0);
            }
        ''')
        name=b'mic-svc\0';p=v.call('malloc',len(elf)+len(name));assert p
        v.cpu.mem_write(p,elf+name)
        mpid=v.call('proc_create_elf_mem',p,len(elf),2,0,p+len(elf))
        v.call('free',p);assert 0<mpid<2**31
        for _ in range(40):
            v.call('proc_run')
            if v.call('proc_wait',mpid,v.buffer)==mpid:
                assert word(v.buffer)==0,word(v.buffer)
                break
        else:raise AssertionError('mic syscall blocked')
        assert not info()[1] and not info()[2] and not regs[0x3a0]&2
        # Fresh remote session is a real nonlocal TTY. Even while the
        # local owner has enabled the mic, remote syscalls cannot set
        # controls or reserve the microphone. Read-only GET is harmless.
        assert ctl(0x4121,1)==0
        remote_pid=v.call('tty_session_exec',0,0)
        assert 0<remote_pid<2**31
        remote=v.call('proc_by_pid',remote_pid)
        assert remote and not v.call('tty_local_control',remote)
        v.cpu.mem_write(v.buffer,b'/dev/audioin0\0')
        assert v.call('fd_open',remote,v.buffer,0)==err(13)
        assert not info()[2]
        remote_elf=compile_user_elf(r"""
            void _start(void) {
                static uint32_t state[8];
                if(svc3(90,0x4120,(uintptr_t)state,32)!=0 || !state[1])sys_exit(21);
                if(svc3(90,0x4121,0,0)!=-13 || svc3(90,0x4122,7,0)!=-13)sys_exit(22);
                if(sys_open("/dev/audioin0",0)!=-13)sys_exit(23);
                sys_exit(0);
            }
        """)
        remote_tty=next(t for t in range(2,6) if v.call('tty_session_result',t)==0xffffffff)
        name=b'mic-remote-svc\0';p=v.call('malloc',len(remote_elf)+len(name));assert p
        v.cpu.mem_write(p,remote_elf+name)
        rpid=v.call('proc_create_elf_mem',p,len(remote_elf),2,remote_tty,p+len(remote_elf))
        v.call('free',p);assert 0<rpid<2**31
        for _ in range(60):
            v.call('proc_run')
            if v.call('proc_wait',rpid,v.buffer)==rpid:
                assert word(v.buffer)==0,word(v.buffer)
                break
        else:raise AssertionError('remote mic SVC blocked')
        assert ctl(0x4121,0)==0
        print('PASS local explicit capture, gain/settling, bounded queue, revoke, absent remote authorization, exclusive fd, SVC nonblocking')
    finally:v.close()
for case in ('capture','foreign-dma','pa-active','cal-timeout','no-dma','dma-stop-fault','rate8000','rate12000','rate16000','rate24000','rate32000','rate48000'):
    run(case)
