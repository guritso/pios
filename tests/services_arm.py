"""Real ARM user supervisor and external ELF services through the service CLI."""
import os,re,struct,tempfile,subprocess
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS
from local_session import Boot, card_create

def fixture(folder):
    card,_=card_create(folder,None)
    with PyFatFS(str(card)) as fs:
        fs.makedirs('/etc/services')
        fs.writebytes('/worker.elf',Path('build/serviceprobe.elf').read_bytes())
        common=b'exec=/sd/worker.elf\n'
        fs.writebytes('/etc/services/auto.conf',common+b'arg=group\nlog=/sd/worker.log\n')
        fs.writebytes('/etc/services/auto.enable',b'')
        fs.writebytes('/etc/services/manual.conf',common+b'arg=loop\n')
        fs.writebytes('/etc/services/crash.conf',common+b'arg=crash\nrestart=on-failure\nrestart_ms=500\n')
        fs.writebytes('/etc/services/bad.conf',b'exec=/sd/nope.elf\n')
    return card

def run(card,reboot=False):
    boot=Boot(card);v=boot.v
    ptr=v.call('malloc',4096)
    assert ptr
    v.cpu.mem_write(ptr,b'/bin/serviced\0')
    supervisor=v.call('proc_spawn_path',ptr,2,0xfffffffe,0)
    assert 0<supervisor<2**31,supervisor
    def remote(command,expected=0):
        tty=2;tab=boot.u32('tabs')
        while tab:
            nxt,index=struct.unpack('<Ii',v.cpu.mem_read(tab,8))
            if index!=tty:break
            tty+=1;tab=nxt
        peer=ptr+256;v.cpu.mem_write(ptr,command.encode()+b'\0')
        pid=v.call('tty_session_exec',ptr,peer)
        assert 0<pid<2**31,pid
        out=bytearray()
        for _ in range(500):
            boot.step(2)
            for channel in (1,2):
                while True:
                    n=v.call('pipe_end_read',peer+4*channel,ptr+512,256)
                    if n in (0,2**32-11):break
                    assert n<=256,n
                    out.extend(v.cpu.mem_read(ptr+512,n))
            rc=v.call('tty_session_result',tty)
            if rc!=0xffffffff:break
        assert rc==expected,(command,rc,out)
        for i in range(3):v.call('pipe_end_close',peer+4*i)
        v.call('tty_session_close',tty);boot.step(8)
        return bytes(out).decode()
    def status(name):return remote('service '+name+' status')
    def active(name):
        s=status(name);m=re.search(r'active pid=(\d+)',s)
        assert m,s
        return int(m[1])
    try:
        boot.step(80)
        listing=remote('service --status-all')
        assert 'auto active pid=' in listing,listing
        if reboot:
            assert 'manual active pid=' in listing,listing
            print('Reboot: enabled services started independently of tty',flush=True)
            return
        assert 'manual inactive' in listing and 'crash inactive' in listing,listing
        auto=active('auto')
        assert 'worker.elf' in remote('ps')
        # Real command requests from remote root, not a kernel-only fixture.
        remote('service manual start');pid=active('manual')
        remote('service manual start');assert active('manual')==pid
        remote('service manual restart');boot.step(25);assert active('manual')!=pid
        remote('service manual stop');boot.step(25);assert 'inactive' in status('manual')
        remote('service auto stop');boot.step(25);assert 'inactive' in status('auto')
        assert 'worker started' in remote('cat /sd/worker.log')
        assert 'worker.elf' not in remote('ps'),remote('ps')
        remote('service auto disable')
        remote('service auto enable')
        remote('service manual enable')
        remote('service bad start');boot.step(15);assert 'failed' in status('bad')
        remote('service crash start');boot.step(20)
        assert 'backoff' in status('crash') or 'active' in status('crash')
        before=len(remote('cat /sd/crashes').strip())
        boot.step(100);assert len(remote('cat /sd/crashes').strip())>before, 'no real restart'
        remote('service crash stop');boot.step(40);assert 'inactive' in status('crash')
        stopped=remote('cat /sd/crashes');boot.step(100);assert remote('cat /sd/crashes')==stopped
        # A newly-installed definition is registered on request, no reboot.
        remote('write /etc/services/new.conf "exec=/sd/worker.elf"')
        remote('service new start');assert active('new')>0
        remote('service new stop');boot.step(20);assert 'inactive' in status('new')
        print('Actual CLI: boot/enable, start, idempotency, restart, group stop, logs, failed exec, crash backoff, dynamic unit',flush=True)
        # Supervisor failure must stop owned workers, and cannot affect other terminals.
        remote('service manual start');assert active('manual')>0
        remote('kill '+str(supervisor));boot.step(25)
        assert 'worker.elf' not in remote('ps'),remote('ps')
        print('Supervisor exit: service processes reclaimed',flush=True)
    finally:v.call('free',ptr);boot.close()

with tempfile.TemporaryDirectory(dir='build') as tmp:
    card=fixture(Path(tmp))
    run(card)
    run(card,True)
