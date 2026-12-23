"""Send actual ARM ELF writes through an admitted remote exec session."""
import tempfile
import struct
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS
from local_session import Boot, card_create

with tempfile.TemporaryDirectory(dir='build') as tmp:
    card, pub = card_create(Path(tmp), b'/bin/desktop --session\n', packages=True)
    with PyFatFS(str(card)) as fs:
        fs.writebytes('/keytap.elf', Path('build/keytap.elf').read_bytes())
        fs.writebytes('/uinputprobe.elf', Path('build/uinputprobe.elf').read_bytes())
        fs.writebytes('/etc/pios/display.conf',b'dim=1\noff=2\n')
        fs.writebytes('/payload.txt', b'echo '+b'Z'*300+b' > /sd/keyfile.txt')
    boot = Boot(card, pub)
    v = boot.v
    ptr = v.call('malloc', 8192)
    assert ptr
    def remote(command, expected=0, stdin=None):
        # Match the first free terminal index chosen by new_tab().
        tty, tab = 2, boot.u32('tabs')
        while tab:
            nxt, index = struct.unpack('<Ii',v.cpu.mem_read(tab,8))
            if index != tty: break
            tty += 1
            tab = nxt
        v.cpu.mem_write(ptr, command.encode()+b'\0')
        peer = ptr + 256
        pid = v.call('tty_session_exec', ptr, peer)
        assert 0 < pid < 2**31, pid
        if stdin is not None:
            v.cpu.mem_write(ptr+1024,stdin)
            assert v.call('pipe_end_write',peer,ptr+1024,len(stdin))==len(stdin)
            v.call('pipe_end_close',peer)
        output = bytearray()
        for _ in range(500):
            boot.step(2)
            for channel in (1, 2):
                while True:
                    n = v.call('pipe_end_read', peer + 4*channel, ptr+512, 256)
                    if n in (0, 2**32-11): break
                    assert n <= 256, n
                    output.extend(v.cpu.mem_read(ptr+512,n))
            rc = v.call('tty_session_result', tty)
            if rc != 0xffffffff: break
        assert rc == expected, (command,rc,output)
        for i in range(int(stdin is not None),3): v.call('pipe_end_close',peer+4*i)
        v.call('tty_session_close',tty)
        boot.step(8)
        return bytes(output)
    def pixel_data(): return bytes(v.display_pixels())
    def tap(key): remote('/sd/keytap.elf '+key)
    try:
        boot.wait(lambda: boot.u32('wm_owner') and v.frames)
        boot.step(15)
        server = boot.u32('wm_owner')
        assert server == boot.u32('input_owner') == boot.u32('fb_owner')
        original = pixel_data()
        remote('/sd/uinputprobe.elf')
        # Virtual activity is opt-in; normal input does not touch the idle clock.
        boot.step(120)
        assert v.light==0
        tap('right')
        assert v.light==0
        remote('/sd/keytap.elf --wake')
        assert v.light>0
        boot.step(55)
        assert 0<v.light<boot.u32('light')
        remote('/sd/keytap.elf --wake left')
        assert v.light==boot.u32('light')
        boot.step(55)
        assert 0<v.light<boot.u32('light')
        remote('/sd/keytap.elf --no-wake right')
        boot.step(60)
        assert v.light==0
        remote('/sd/uinputprobe.elf idle-off')
        old=boot.u32('light')
        tap('fn+up')
        assert boot.u32('light')==min(old+10,100)
        tap('fn+down')
        assert boot.u32('light')==max(min(old+10,100)-10,1)
        tap('left') # Restore the original home selection after idle tests.
        original = pixel_data()
        remote('/sd/keytap.elf seq --delay 0 "right invalid"',2)
        tap('right')
        boot.wait(lambda: pixel_data() != original)
        assert boot.u32('wm_owner') == server and not boot.u32('focused')
        tap('ok')
        assert not boot.u32('focused'), 'settings is compositor UI'
        # One remote exec: return home, wait for focus, select the real client.
        remote('/sd/keytap.elf seq --delay 150 "back ok"')
        boot.wait(lambda: boot.u32('focused') != 0)
        assert boot.u32('focused') != server
        boot.step(35)
        remote('/sd/uinputprobe.elf')
        # Neither form submits a command by itself. The paced mode uses the
        # same text events as fast mode, not the keypad's multitap state.
        remote('/sd/keytap.elf type "echo typed-text > /sd/keytext.txt"')
        assert b'keytext.txt' not in remote('ls /sd').lower()
        tap('ok')
        boot.step(20)
        assert b'typed-text' in remote('cat /sd/keytext.txt')
        long='ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'*3
        remote('/sd/keytap.elf text "echo '+long+' > /sd/keylong.txt"')
        assert b'keylong.txt' not in remote('ls /sd').lower()
        tap('ok');boot.step(20)
        assert long.encode() in remote('cat /sd/keylong.txt')
        remote('/sd/keytap.elf text --file /sd/payload.txt')
        assert b'keyfile.txt' not in remote('ls /sd').lower()
        tap('ok');boot.step(30)
        assert b'Z'*300 in remote('cat /sd/keyfile.txt')
        remote('/sd/keytap.elf text --stdin',stdin=b'echo stream-input > /sd/keystdin.txt')
        tap('ok');boot.step(20)
        assert b'stream-input' in remote('cat /sd/keystdin.txt')
        tap('red')
        boot.wait(lambda: not boot.u32('focused'))
        # Lock via physical SOS+#: remote tap cannot bypass it.
        boot.step(event=0x2b);boot.step(event=ord('#'))
        boot.step(event=-ord('#'));boot.step(event=-0x2b)
        boot.step(8)
        assert b'EBUSY' in remote('/sd/keytap.elf ok',1)
        boot.step(event=0x2b);boot.step(event=ord('#'))
        boot.step(event=-ord('#'));boot.step(event=-0x2b)
        boot.step(8)
        # Physically escape to the local tty; virtual input cannot target the hidden desktop.
        boot.step(event=0x2b);boot.step(event=13)
        boot.step(event=-13);boot.step(event=-0x2b)
        boot.step(10)
        assert b'ENODEV' in remote('/sd/keytap.elf ok',1)
        print('ARM: keytap navigation, real Terminal typed and fast text, explicit Enter, invalid controls, stale focus, lock and hidden desktop validated.')
    finally:
        v.call('free',ptr);boot.close()
