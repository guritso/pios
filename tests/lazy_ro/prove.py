import os,sys,struct,subprocess,tempfile,logging
from pathlib import Path
sys.path[:0]=['tests','tools']
from fault_vita import PageFaultVita as Vita
import arm;arm.Vita=Vita
from pyfatfs.PyFatFS import PyFatFS
base=Path(os.environ.get("PIOS_LAZY_PROBES", "build/lazy-ro-tests")).resolve()
logging.basicConfig(level=logging.INFO)
kernel=sys.argv[1]; mode=sys.argv[2]
signed=mode in ('signed','signed-remove','signed-tamper')
tamper=mode in ('tamper','signed-tamper')
large=mode in ('large','large-swap','baseline')
elf=(base/('probe.elf' if large else 'small.elf')).read_bytes()
with tempfile.TemporaryDirectory() as td:
    path=Path(td)/'card.img'
    pub=None
    if signed:
        from local_session import card_create
        os.environ['PIOS_DESKTOP_ELF']=str(base/'small.elf')
        path,pub=card_create(Path(td),None,packages=True)
    else:
        subprocess.run(['mkfs.fat','-C','-F','16',str(path),'16384'],check=True,capture_output=True)
        with PyFatFS(str(path)) as f: f.writebytes('/PROBE.ELF',elf)
    v=Vita(path,build=kernel,block_clock=True)
    try:
        if pub:
            v.cpu.mem_write(v.addr['repo_source'],struct.pack('<81s32s3xI',b'http://offline.invalid',pub,1))
            assert v.call('tmp_mount_sd',instruction_limit=100000000)==0
            # Mount exact signed package fixture without unrelated services.
        start=v.call('page_free_count');p=v.call('malloc',1024)
        assert p
        def wr(s):v.cpu.mem_write(p,s.encode()+b'\0')
        def word(adr):return int.from_bytes(v.cpu.mem_read(adr,4),'little')
        if mode=='large-swap':
            wr('/sd/VMTEST.SWP');assert v.call('swap_enable_sd',p,1024)==0
        held=[]
        target=36 if large else 128
        while v.call('page_free_count')>target:held.append(v.call('page_alloc'))
        def helper(source):
            from proc import compile_user
            code,entry=compile_user(source)
            buf=v.call('malloc',len(code));assert buf
            v.cpu.mem_write(buf,code)
            pid=v.call('proc_create_user',buf,len(code),2,entry)
            v.call('free',buf)
            assert 0<pid<2**31
            return pid
        remover=None
        if mode=='signed-remove':
            remover=helper(r'''void _start(void) {
                char out[208]; static const char name[]="desktop";
                register uint32_t r0 __asm__("r0")=1,r1 __asm__("r1")=(uintptr_t)name,
                    r2 __asm__("r2")=(uintptr_t)out,r3 __asm__("r3")=sizeof out,
                    r7 __asm__("r7")=43;
                __asm__ volatile("svc #0":"+r"(r0):"r"(r1),"r"(r2),"r"(r3),"r"(r7):"memory");
                sys_exit((int)r0<0);
            }''')
        wr('/bin/desktop' if pub else '/sd/PROBE.ELF')
        pid=v.call('proc_spawn_path',p,2,-1,0,instruction_limit=100000000)
        if mode=='baseline':
            assert pid>=2**31,(pid,'unexpected eager allocation success')
            for h in held:v.call('page_free',h)
            assert v.call('page_free_count')==start
            print('EAGER baseline refused ~1.2MiB ELF at 36 frames, teardown intact')
            sys.exit(0)
        assert 0<pid<2**31,pid
        dp=v.call('proc_by_pid',pid);assert dp
        count=word(dp+40);pages=word(dp+36)
        initial_resident=sum(word(pages+i*12)!=0 for i in range(count))
        print(mode,'spawn free',v.call('page_free_count'),'logical pages',count,'resident',initial_resident,flush=True)
        assert initial_resident<count
        assert initial_resident<10
        from unicorn import UC_HOOK_MEM_WRITE
        from unicorn.arm_const import UC_ARM_REG_CPSR,UC_ARM_REG_SP
        top=word(dp+24)+4096
        stack_low=[top]
        def watch_stack(cpu,access,addr,size,value,user):
            if cpu.reg_read(UC_ARM_REG_CPSR)&31!=0x13 or word(v.addr['current'])!=dp: return
            sp=cpu.reg_read(UC_ARM_REG_SP)
            if top-8192<sp<=top and addr>=sp-64:
                stack_low[0]=min(stack_low[0],addr)
                assert addr>=top-3968,('stack safety',top-addr)
        stack_hook=None
        if not large or os.getenv('STACK_GUARD')=='1':
            stack_hook=v.cpu.hook_add(UC_HOOK_MEM_WRITE,watch_stack,None,top-8192,top-1)
        if not signed:
            # A real FAT write or unlink of the pinned executable must fail.
            wr('/sd/PROBE.ELF')
            assert v.call('fd_open',dp,p,1|8)>=2**31,'open-for-truncate was not locked'
            assert v.call('vfs_unlink',dp,p,0)>=2**31,'unlink was not locked'
            assert v.call('eject_sd')!=0,'eject accepted pinned image'
        if tamper:
            fd=v.card.fd;raw=os.pread(fd,os.fstat(fd).st_size,0)
            at=raw.find(elf[:4096]);assert at>=0 and raw[at:at+len(elf)]==elf
            # Alter a future read-only page after load-time digest creation.
            pos=at+0x2000
            os.pwrite(fd,bytes([raw[pos]^1]),pos)
            os.fdatasync(fd)
        v.irq_every=128 if large else 256
        code=None;low=1<<30
        for i in range(750 if large else 120):
            v.call('proc_run',instruction_limit=50000000)
            low=min(low,v.call('page_free_count'))
            rc=v.call('proc_wait',pid,p)
            if rc==pid:code=word(p);break
            if remover and v.call('proc_wait',remover,p)==remover:
                assert word(p)==0,'remover returned error';remover=None
        if remover:
            assert v.call('proc_wait',remover,p)==remover and word(p)==0
        if mode=='signed-remove':
            wr('/bin/desktop')
            rc=v.call('proc_spawn_path',p,2,-1,0)
            assert rc>=2**31,'removed package still opens'
        if stack_hook is not None: v.cpu.hook_del(stack_hook)
        v.call('swap_stats',p)
        swap=struct.unpack('<5I',v.cpu.mem_read(p,20))
        final_p=dp # may be freed; don't inspect.
        assert code==(139 if tamper else 0),(code,tamper,'failed guest')
        assert v.pf>0
        if large:
            assert low>=8,(low,'reserve');assert swap[1]==swap[3]==0,swap
        for h in held:v.call('page_free',h)
        end=v.call('page_free_count')
        assert end==start,(end,start)
        if mode=='large-swap':
            off=helper('void _start(void){sys_exit(svc3(39,2,0,0)!=0);}')
            v.call('proc_run'); assert v.call('proc_wait',off,p)==off and word(p)==0
            assert v.call('page_free_count')==start
        if not signed:
            wr('/sd/PROBE.ELF')
            assert v.call('eject_sd')==0,'pinned volume did not detach after exit'
        if stack_hook is not None:
            assert stack_low[0]<top
            print(f'kernel stack spare={4096-(top-stack_low[0])} bytes')
        print(f'{mode}: exit={code}, PABT={v.pf}, DABT={v.df}, low={low}, swap={swap}, free={start}->{end}; lock and teardown PASS',flush=True)
    finally:v.close()
    assert subprocess.run(['fsck.fat','-n',str(path)],capture_output=True).returncode==0
