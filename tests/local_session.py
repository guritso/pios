"""Boot the real ARM local login with optional, literal session configuration."""
import ctypes
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from arm import Vita


class BootFrames(Vita):
    def __init__(self, *args, **kwargs):
        self.boot_frames = []
        super().__init__(*args, **kwargs)

    def device(self, cpu, pc, size, name):
        previous = self.frames
        super().device(cpu, pc, size, name)
        if self.frames != previous:
            owner = int.from_bytes(cpu.mem_read(self.addr['fb_owner'], 4), 'little')
            self.boot_frames.append((owner, tuple(self.lines), bool(self.display_source and any(self.display_source))))


def card_create(folder, config, packages=False, pending=0, package_files=None, *, fat32=False):
    card = folder / 'card.img'
    subprocess.run(['mkfs.fat', '-C', '-F', '32' if fat32 else '16', card, '65536' if fat32 else '16384'],
                   check=True, capture_output=True)
    pub = None
    with PyFatFS(str(card)) as fs:
        fs.makedir('/root')
        fs.makedirs('/etc/pios')
        if config is not None:
            fs.writebytes('/etc/pios/session.conf', config)
        if packages or package_files is not None:
            fs.makedirs('/PIOS-TMP/PKG')
            fs.makedir("/TMP")
            fs.writebytes('/TMP/OWNER.PIO', b'PiOS temporary volume v1\r\n')
            for number in range(pending):
                fs.makedir(f'/TMP/T{number:07X}')
            rows, records = [], []
            sources = package_files if package_files is not None else (
                ('desktop', os.getenv('PIOS_DESKTOP_ELF', 'build/desktop.elf')),
                ('terminal', 'build/terminal.elf'))
            for i, (name, path) in enumerate(sources, 1):
                elf = Path(path).read_bytes()
                version = re.search(rb'PIOSV:([0-9.]+)\0', elf).group(1)
                digest = hashlib.blake2b(elf, digest_size=32).digest()
                records.append(struct.pack('<13s10sxI32s4x', name.encode(), version,
                                           len(elf), digest))
                rows.append(struct.pack('<II61s3x', i, 1, name.encode()))
                fs.writebytes(f'/PIOS-TMP/PKG/{i:08X}.ELF', elf)
            manifest = struct.pack('<8sII', b'PIOSIDX1', 1, len(rows)) + b''.join(records)
            library = folder / 'sign.so'
            subprocess.run(['cc', '-shared', '-fPIC', 'crypto/monocypher.c', '-o', library], check=True)
            signer = ctypes.CDLL(str(library))
            key, pub, sig = (ctypes.create_string_buffer(n) for n in (64, 32, 64))
            signer.crypto_eddsa_key_pair(key, pub, ctypes.create_string_buffer(bytes(range(32))))
            signer.crypto_eddsa_sign(sig, key, manifest, len(manifest))
            fs.writebytes('/PIOS-TMP/PKG/00000001.IDX', manifest + sig.raw)
            registry = struct.pack('<III', 0x31474b50, 1, len(rows)) + b''.join(rows)
            fs.writebytes('/PIOS-TMP/PKG/STATE1.DB', registry + hashlib.blake2b(registry, digest_size=32).digest())
    return card, pub.raw if pub else None


class Boot:
    def __init__(self, card, pub=None, record_frames=False):
        self.v = (BootFrames if record_frames else Vita)(card, block_clock=True)
        self.now = self.u32('uptime_ms')
        if pub:
            self.v.cpu.mem_write(self.v.addr['repo_source'],
                                 struct.pack('<81s32s3xI', b'http://offline.invalid', pub, 1))
        self.v.call('fstab_boot')

    def u32(self, symbol):
        return int.from_bytes(self.v.cpu.mem_read(self.v.addr[symbol], 4), 'little')

    def step(self, n=1, event=None):
        if event is not None:
            self.v.events.append(event)
        for _ in range(n):
            self.now += 20
            self.v.call('schedule', self.now)

    def key(self, key):
        self.step(event=key)
        self.step(8, event=-key)

    def command(self, command):
        for c in command:
            self.step(2, event=256 + ord(c))
        self.key(13)

    def wait(self, condition):
        for _ in range(450):
            if condition():
                return
            self.step()
        raise AssertionError((self.u32('proc_count'), self.u32('wm_owner'), self.v.lines))

    def text(self):
        return '\n'.join(row[2] for row in self.v.lines)

    def has_prompt(self):
        return '$' in self.text()

    def close(self):
        self.v.close()


def text_boot(config, expected=None, not_expected=None, *, missing_card=False):
    with tempfile.TemporaryDirectory(dir='build') as td:
        card = Path(td)/"absent.img" if missing_card else card_create(Path(td), config)[0]
        boot = Boot(card)
        try:
            boot.step(60)
            boot.wait(lambda: boot.has_prompt() and boot.u32('proc_count') == 1)
            if expected:
                assert expected in boot.text(), boot.text()
            if not_expected:
                assert not_expected not in boot.text(), boot.text()
            if missing_card:
                boot.command('ls /')
                boot.wait(lambda: 'bin/' in boot.text())
                boot.command('echo recovery > /tmp/check')
                boot.wait(boot.has_prompt)
                boot.command('cat /tmp/check')
                boot.wait(lambda: any(row[2]=='recovery' for row in boot.v.lines))
            boot.command('echo usable')
            boot.wait(lambda: any(row[2] == 'usable' for row in boot.v.lines))
            assert not boot.u32('wm_owner')
        finally:
            boot.close()


def desktop_boot():
    with tempfile.TemporaryDirectory(dir='build') as td:
        card, pub = card_create(Path(td), None, packages=True, pending=256)
        # The documented command writes configuration through the real shell.
        boot = Boot(card, pub)
        try:
            boot.step(60)
            boot.wait(boot.has_prompt)
            boot.command('echo /bin/desktop --session > /etc/pios/session.conf')
            boot.step(60)
            assert not boot.u32('wm_owner')
        finally:
            boot.close()
        with PyFatFS(str(card), read_only=True) as fs:
            assert fs.readbytes('/etc/pios/session.conf').rstrip(b'\r\n') == b'/bin/desktop --session'

        boot = Boot(card, pub, record_frames=True)
        try:
            assert boot.u32('tmp_scanning') == 1
            boot.step(3)
            assert boot.u32('tmp_scanning') == 1 and not boot.u32('wm_owner')
            boot.wait(lambda: boot.u32('wm_owner') and boot.u32('fb_owner'))
            assert not boot.u32('tmp_scanning')
            owner = boot.u32('wm_owner')
            assert boot.u32('input_owner') == owner
            boot.wait(lambda: any(pid == owner and not rows and pixels for pid, rows, pixels in boot.v.boot_frames))
            frames = boot.v.boot_frames
            assert any(rows for _, rows, _ in frames), 'real boot status never rendered'
            for pid, rows, pixels in frames:
                text = '\n'.join(row[2] for row in rows)
                assert '$' not in text and 'Welcome to PiOS.' not in text, ('TTY flashed before desktop', text)
                if pid == owner and not rows and pixels:
                    break
                assert rows, 'unexpected blank frame before graphical session'
            print('ARM boot handoff: real startup frames, then desktop pixels; no TTY flash')
            # This is the packaged desktop, not synthesized kernel graphics.
            boot.key(13)  # first tile: graphical terminal
            boot.wait(lambda: boot.u32('focused') and boot.u32('proc_count') >= 4)
            boot.step(50)
            boot.command('echo PTYOK > /sd/session-pty')
            boot.step(60)
            boot.command('bt audio off > /sd/session-bt')
            boot.step(60)
            assert boot.u32('wm_owner') == owner
            # The graphical PTY must not recursively start another compositor.
            assert boot.u32('proc_count') == 4
            # SOS+OK suspends the foreground job, using real keypad events.
            boot.v.events.extend([0x2b, 13, -13, -0x2b])
            boot.step(50)
            boot.command('echo RECOVERED > /sd/session-local')
            boot.step(60)
            boot.command('kill ' + str(owner))
            boot.step(20)
            boot.command('fg')
            boot.wait(lambda: not boot.u32('wm_owner') and not boot.u32('fb_owner'))
            boot.step(50)
            assert boot.u32('proc_count') == 1 and boot.has_prompt()
            # It must not re-launch after the child exits, nor on tty2 login.
            boot.v.events.extend([0x2b, ord('2'), -ord('2'), -0x2b])
            boot.step(80)
            assert not boot.u32('wm_owner') and boot.u32('proc_count') == 2
            boot.command('echo SECOND > /sd/session-vt2')
            boot.step(60)
            assert not boot.u32('wm_owner')
            boot.command('rm /etc/pios/session.conf')
            boot.step(40)
        finally:
            boot.close()
        with PyFatFS(str(card), read_only=True) as fs:
            for name, value in (('session-pty', b'PTYOK\n'),
                                ('session-local', b'RECOVERED'),
                                ('session-vt2', b'SECOND')):
                witness = fs.readbytes('/' + name)
                assert witness == value, (name, witness)
            assert not fs.exists('/etc/pios/session.conf')
            assert b'Audio disconnect requested' in fs.readbytes('/session-bt')
        boot = Boot(card, pub)
        try:
            boot.step(60)
            assert boot.has_prompt() and not boot.u32('wm_owner') and boot.u32('proc_count') == 1
        finally:
            boot.close()


def cancelled_storage():
    with tempfile.TemporaryDirectory(dir='build') as td:
        card, pub = card_create(Path(td), b'/bin/desktop --session', packages=True, pending=256)
        boot = Boot(card, pub)
        try:
            boot.step(3)
            assert boot.u32('tmp_scanning') and not boot.u32('wm_owner')
            # Long Red remains available before a graphical frame is ready.
            boot.v.power_pressed = True
            boot.step()
            boot.now += 1000
            boot.step()
            boot.v.call('refresh')
            assert 'Power off?' in boot.text(), boot.text()
            boot.v.power_pressed = False
            boot.step()
            boot.key(9)  # Back closes the power dialog without shutting down.
            assert boot.v.call('tmp_umount') == 0
            boot.wait(lambda: 'session.conf: ENOENT' in boot.text() and boot.has_prompt())
            boot.command('echo usable')
            boot.wait(lambda: any(row[2] == 'usable' for row in boot.v.lines))
        finally:
            boot.close()


def remote_boot():
    # The same legacy ARM shell exposes its real authenticated remote PTY to
    # the emulator; the production PAN variant uses the same login/PTY code.
    with tempfile.TemporaryDirectory(dir='build') as td:
        card, _ = card_create(Path(td), b'/bin/echo session-ready\n')
        boot = Boot(card)
        try:
            if boot.v.session is None:
                return False
            boot.wait(lambda: 'session-ready' in boot.text() and boot.has_prompt())
            sid = boot.v.command('@open').split()[1]
            def rpc(cmd):
                return boot.v.command('@s' + sid + ':' + cmd)
            assert rpc('@pty 00180050') == 'OK'
            def exchange(data=b'', until=b' $ '):
                out = bytearray()
                for _ in range(200):
                    reply = rpc('@io' + data.hex())
                    assert reply[0] in '+-', reply
                    data = data[int(reply[1:3], 16):]
                    out.extend(bytes.fromhex(reply[3:]))
                    if not data and until in out:
                        return bytes(out)
                    boot.step()
                raise AssertionError(out)
            greeting = exchange()
            assert b'session-ready' not in greeting, greeting
            assert b'remote-ok\r\n' in exchange(b'echo remote-ok\r')
            boot.v.call('tty_sessions_reset')
            print('ARM remote login/PTY: configured local command not executed')
            return True
        finally:
            boot.close()


if __name__ == '__main__':
    if sys.argv[1:] == ['--remote-only']:
        assert remote_boot(), 'Remote PTY fixture needs the legacy ARM transport'
        sys.exit(0)
    text_boot(None, missing_card=True)
    text_boot(None, not_expected='session.conf:')
    text_boot(b'# disabled\n\r\n', not_expected='session.conf:')
    text_boot(b'\r\n# comment\r\n/bin/echo session-ready # comment\r\n', 'session-ready')
    text_boot(b'/bin/echo ' + b'x' * 125 + b' ' + b'x' * 134 + b' tail-marker\n', 'tail-marker')
    text_boot(b'/bin/missing-program\n', 'session.conf: ENOENT')
    text_boot(b'/bin/echo NOTEXECUTED\n/bin/echo second\n', 'session.conf: EINVAL', 'NOTEXECUTED')
    text_boot(b'/bin/echo NOTEXECUTED &\n', 'session.conf: EINVAL', 'NOTEXECUTED')
    text_boot(b'/bin/echo NOTEXECUTED ' + b' ' * 512, 'session.conf: E2BIG', 'NOTEXECUTED')
    text_boot(b'/bin/echo NOTEXECUTED\0\n', 'session.conf: EINVAL', 'NOTEXECUTED')
    text_boot(b'/bin/cat /missing\n', 'session: exit ')
    print('ARM local login: unset, disabled, valid, invalid, missing and exiting sessions use normal shell')
    desktop_boot()
    cancelled_storage()
    print('ARM signed desktop boot: graphical PTY, SOS+OK, kill/fg, no respawn, separate tty2 passed')
    if not remote_boot():
        print('Remote PTY fixture runs with the ARM legacy transport; run check-local-session for both variants')
