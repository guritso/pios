"""PiOS USB console. All write operations require an explicit interactive confirmation."""
import argparse
import hashlib
import types
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import time

import boot
import nor_v2 as v
import usb_image
import usb_watch
import vita_probe
import vita_recovery_read as reader
from vita_nor import STOCK

ROOT = Path(__file__).resolve().parents[1]
HOME = Path.home()
STATE = Path(os.getenv('XDG_STATE_HOME', HOME/'.local/state'))/'pios'
QUEUE = STATE/'usb/queued.bin'
BIN = Path(os.getenv('PIOS_USB_BIN', HOME/'VITA-IV/projetos/02-monitor-pc/bin')).resolve()
UF = Path(os.getenv('PIOS_UNIFLASH', HOME/'.local/share/pios/uf-8a52e5c')).resolve()
PUBLIC = Path(os.getenv('PIOS_AB_PUBLIC', STATE/'nor/pub'))
ACTIONS = {
    'status': 'Show device, USB port, monitor and queue',
    'boot': 'Boot PiOS in RAM once',
    'queue': 'Replace queued RAM image',
    'image': 'Build provisioned RAM image',
    'watch': 'Run queued boot monitor until Ctrl+C',
    'probe': 'Run board diagnostics in RAM',
    'backup': 'Read NOR twice into a private directory',
    'verify': 'Compare two NOR reads with an image',
    'kernel': 'Install signed A/B trial in inactive bank',
    'loader': 'Replace bootloader (full NOR write)',
    'install': 'Install layout 2 image (full NOR write)',
    'restore': 'Restore stock or layout 2 backup (full NOR write)',
}
FULL = ('install', 'loader', 'restore')
RAM = ('boot', 'queue')
IMAGES = (*RAM, 'verify', 'kernel', *FULL)


ADAPTER = '6922630f04bdb2910caf7d75264cc59249151a5884179f686d52a8420c66f56f'


def digest(data):
    return hashlib.sha256(data).hexdigest()


def adapter(path, uf):
    code = path.read_bytes()
    if digest(code) != ADAPTER:
        raise ValueError('unexpected LoS-OS loader.py')
    module = types.ModuleType('losos_loader')
    exec(compile(code, str(path), 'exec'), module.__dict__)
    cmd, stages = module.dependencies(uf)
    return module, cmd, stages


def queue(image):
    data = image.read_bytes()
    require(0 < len(data) < v.TOTAL, 'Invalid RAM image size')
    QUEUE.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    with tempfile.TemporaryDirectory(dir=QUEUE.parent) as tmp:
        pending = Path(tmp)/'image'
        save(pending, data)
        pending.replace(QUEUE)
    print(digest(data), QUEUE)


def require(ok, error):
    if not ok:
        raise ValueError(error)


def run(*args):
    subprocess.run(args, cwd=ROOT, check=True)


def stock():
    path = os.getenv('VITA_BACKUP')
    if path:
        return Path(path).resolve()
    for folder in [ROOT/'backup', *sorted((HOME/'VITA-IV').glob('*/'))]:
        file = folder/'leitura1.bin'
        if file.is_file() and digest(file.read_bytes()) == STOCK:
            return folder
    raise ValueError('Set VITA_BACKUP to the original backup directory')


def geometry(data, key):
    require(20 < len(data) <= v.NV-v.STAGE and key in data and
            struct.unpack_from('<4I', data, 4) == (v.TAG, v.BASE, v.BANK, v.NV),
            'Loader geometry or public key mismatch')


def inspect(image, key, *, allow_trial=False):
    require(len(image) == v.TOTAL and struct.unpack_from('<I', image)[0] == 0xe59ff01c
            and struct.unpack_from('<I', image, 36)[0] == v.STAGE, 'Invalid layout 2 reset')
    geometry(image[v.STAGE:v.NV], key)
    versions = []
    pending = None
    for index in range(2):
        start = v.BASE + index*v.BANK
        bank = image[start:start+v.BANK]
        if bank == b'\xff'*v.BANK:
            continue
        _, version, n, _ = v.ab.HEADER.unpack_from(bank)
        payload = bank[:v.ab.START+n]
        if allow_trial and bank == v.slot(payload,key,False):
            require(pending is None, 'More than one pending trial')
            pending = version
            continue
        require(v.slot(payload, key, True) == bank,
                'Unconfirmed or noncanonical bank ' + 'AB'[index])
        versions.append((version, index))
    require(versions, 'No confirmed bank')
    stable = max(versions, key=lambda entry: entry[0])
    require(pending is None or pending > stable[0], 'Trial must be newer than fallback')
    return stable


class Trial:
    def __init__(self, data, key):
        v.slot(data, key, False)
        self.data, self.key = data, key

    def validate(self, base):
        version, stable = inspect(base, self.key)
        require(v.ab.HEADER.unpack_from(self.data)[1] > version, 'Kernel must be newer')
        self.target = 1-stable

    def send(self, transport):
        def expect(n):
            require(transport.read_exact(8) == struct.pack('<II', 0x32494241, n),
                    'Missing installer acknowledgement. Check slots before retrying')
        expect(0)
        transport.send(struct.pack('<II', 0x32494241, len(self.data)))
        for off in range(0, len(self.data), reader.BLOCK):
            chunk = self.data[off:off+reader.BLOCK]
            transport.send(chunk)
            end = off + len(chunk)
            expect(end)
            if end % 65536 == 0 or end == len(self.data):
                print(f'Transferred {end}/{len(self.data)} bytes')
        print('Checking signature, programming and verifying slot', 'AB'[self.target],
              '- do not disconnect')
        transport.timeout = 180000
        transport.send(b'CMIT')
        expect(0xab000000+self.target)
        print('Trial pending. Disconnect USB and boot on battery to test.')


def compose(action, base, data, key, original):
    require(len(base) == v.TOTAL and digest(original) == STOCK, 'Wrong reference NOR')
    prefix = bytearray(original[:v.BASE])
    struct.pack_into('<I', prefix, 36, v.STAGE)
    require(base[:v.BASE] in (original[:v.BASE], prefix) and
            base[v.NV:0x3afc00] == original[v.NV:0x3afc00], 'Wrong board or factory data')
    if action == 'loader':
        inspect(base, key)
        geometry(data, key)
        return base[:v.STAGE]+data.ljust(v.NV-v.STAGE, b'\xff')+base[v.NV:]
    if action == 'restore' and digest(data) == STOCK:
        return data
    inspect(data, key, allow_trial=action == "install")
    require(data[:v.BASE] == prefix and data[v.NV:0x3afc00] == base[v.NV:0x3afc00],
            'Reset or factory records differ')
    return data if action == 'restore' else data[:v.NV]+base[v.NV:]


def save(path, data):
    with path.open('xb') as f:
        require(f.write(data) == len(data), 'Short host write')
        f.flush()
        os.fsync(f.fileno())
    require(path.read_bytes() == data, 'Host readback failed')


def full_write(link, port, out, action, data, key, original, base_sha=None):
    out.mkdir(mode=0o700)
    print('Backup pass 1/2')
    base = link.dump()
    require(len(base) == v.TOTAL, 'Short first read')
    save(out/'before1.bin', base)
    print('Backup pass 2/2')
    second = link.dump()
    save(out/'before2.bin', second)
    require(base == second, 'Backups differ')
    if base_sha:
        require(digest(base)==base_sha, 'Live NOR differs from approved base')
    target = compose(action, base, data, key, original)
    require(target != base, 'Already installed')
    expected = out/'expected.bin'
    save(expected, target)
    for folder in (out, out.parent):
        fd = os.open(folder, os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)
    print('Full NOR target', digest(target), '- keep USB connected')
    try:
        link.send(0x10000000, target, 4096)
    finally:
        print('Write unverified. If automatic verification fails, only repeat verification:')
        print(f'pios-usb verify "{expected}" --port {port}')


def flash(port, *args):
    import usb.core
    import usb.util
    module, cmd, stages = adapter(UF/'loader.py', UF)
    with boot.usb_lock():
        require(not boot.devices(), 'Disconnect before starting')
        print('FDL2 - the phone screen stays black. Follow progress here.')
        print('Keep USB and battery connected until the numbered verification steps.')
        print('Phone OFF, battery installed. ' + boot.BOOT_KEY + ' and connect USB now.')
        for i, (address, payload) in enumerate(stages):
            deadline = time.monotonic()+150
            while time.monotonic() < deadline:
                devices = list(usb.core.find(find_all=True, idVendor=0x1782, idProduct=0x4d00))
                if devices:
                    break
                time.sleep(.08)
            require(len(devices) == 1, 'Expected exactly one USB device')
            dev = devices[0]
            try:
                require(dev.port_numbers and f'{dev.bus}-'+'.'.join(map(str,dev.port_numbers)) == port,
                        'USB port mismatch')
                link = module.Loader(dev, cmd, bool(i))
                link.stage(address, payload)
                if i == 1:
                    full_write(link, port, *args)
            finally:
                usb.util.dispose_resources(dev)
            time.sleep(.5)


def menu():
    print('PiOS  /  USB recovery\n')
    for i, (action, title) in enumerate(ACTIONS.items(), 1):
        print(f'{i:2}  {action:8}  {title}')
    choice = input('\nSelect operation (Enter to quit) > ').strip()
    if not choice:
        sys.exit()
    if choice.isdecimal() and 1 <= int(choice) <= len(ACTIONS):
        choice = list(ACTIONS)[int(choice)-1]
    args = [choice]
    if choice in IMAGES:
        image = input('Image path' + (' [build/pios-usb.bin]' if choice in RAM else '') + ' > ').strip()
        if image:
            args.append(str(Path(image).expanduser()))
    return args


def main(argv):
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='action', required=True)
    for name, title in ACTIONS.items():
        p = commands.add_parser(name, help=title, description=title)
        if name in ('boot','watch'):
            p.add_argument('--ab', type=Path, nargs=2, metavar=('SLOTS','PUBLIC_KEY'),
                           help='use host-side signed RAM slots')
            p.add_argument('--bridge', action='store_true', help='legacy Bluetooth bridge')
        if name == 'boot':
            p.add_argument('--connected', help=argparse.SUPPRESS)
            p.add_argument('--server-timeout', type=int, default=25, choices=range(1,181), metavar='SECONDS')
        if name in ('probe','image'):
            p.add_argument('--stock', action='store_true', help='handset still has factory firmware')
        if name == 'probe':
            mode=p.add_mutually_exclusive_group()
            mode.add_argument('--fm', action='store_true', help='survey FM in RAM, muted with receiver calibration')
            mode.add_argument('--camera', action='store_true', help='identify fixed VITA camera sensor candidates in RAM')
            mode.add_argument('--capture-camera', action='store_true', help='capture one GC6153 frame from RAM to the host')
            mode.add_argument('--watchdog', action='store_true', help='run 60-second reset test')
        if name in RAM:
            p.add_argument('image', type=Path, nargs='?')
        elif name in IMAGES:
            p.add_argument('image', type=Path)
        if name in ('verify', 'backup', 'kernel', *FULL):
            p.add_argument('--port', default=os.getenv('PIOS_USB_PORT'))
            p.add_argument('--out', type=Path, help='new private directory outside checkout')
        if name in ('backup','verify'):
            p.add_argument('--connected', help='exact current device ID from status (read only)')
            p.add_argument('--agent-sha256', help='pin a previously reviewed recovery build')
        if name in FULL:
            p.add_argument('--base-sha256', help='require this digest of both live reads before writing')
        if name in (*FULL, 'kernel'):
            p.add_argument('--check', type=Path, metavar='NOR', help='offline preflight with a saved NOR')
    a = parser.parse_args(argv or menu())
    op = a.action
    if op == 'status':
        print('USB:', ', '.join(map(boot.device_id, boot.devices())) or 'disconnected')
        print('Queue:', QUEUE, digest(QUEUE.read_bytes()) if QUEUE.exists() else 'empty')
        print('Tools:', BIN, 'OK' if (BIN/'spd_dump').is_file() else 'missing')
        print('Monitor:', subprocess.run(['systemctl','--user','is-active','pios-usb.service'],
              stdout=subprocess.PIPE, text=True).stdout.strip() or 'unknown')
        return
    if op == 'image':
        os.chdir(ROOT)
        run('make', '-s', 'arm' if a.stock else 'usb-v2', f'VITA_BACKUP={stock()}')
        usb_image.prepare(ROOT/('build' if a.stock else 'build-usb-v2'))
        print('USB RAM image:', ROOT/'build/pios-usb.bin')
        return
    if op != 'queue' and not getattr(a, 'check', None) and os.getenv('PIOS_USB_SERVICE') != '1':
        active = subprocess.run(['systemctl','--user','is-active','--quiet','pios-usb.service'])
        require(active.returncode != 0, 'Stop the background monitor first: systemctl --user stop pios-usb.service')
    if op in RAM and not getattr(a, 'ab', None):
        a.image = (a.image or ROOT/'build/pios-usb.bin').resolve(strict=True)
        require(0 < a.image.stat().st_size < v.TOTAL, 'Invalid RAM image size')
    if op == 'queue':
        return queue(a.image)
    if op in ('boot', 'watch'):
        require(not (a.ab and a.bridge), 'Host A/B requires direct boot')
        if op == 'watch':
            a.image = None if a.ab else QUEUE
            require(a.ab or QUEUE.is_file(), 'Queue a RAM image first')
            return usb_watch.loop(a)
        if a.ab:
            require(not a.image, 'Host A/B requires direct boot without an image')
            a.image = ROOT/'build/pios.bin'
        a.fphelper = Path(os.getenv('FPHELPER', HOME/'.local/libexec/pi-os/fphelper')).resolve()
        a.backup, a.bin, a.direct = stock(), BIN, not a.bridge
        return boot.run(a)
    if op == 'probe':
        if a.capture_camera and a.stock:
            raise SystemExit('Capture requires the paired-read VITA V2 diagnostic')
        run('make', '-s', 'vita-probe' if a.stock else 'usb-probe-v2', f'VITA_BACKUP={stock()}')
        os.chdir(ROOT)
        return vita_probe.probe(BIN, a.watchdog, ROOT/('build-probe' if a.stock else 'build-probe-v2'), fm=a.fm, camera=a.camera, capture_camera=a.capture_camera)

    data = a.image.read_bytes() if op in IMAGES else None
    if op in ('verify','install','restore'):
        require(len(data) == v.TOTAL, 'Expected 4 MiB image')
    trial = None
    if op in (*FULL, 'kernel'):
        original = (stock()/'leitura1.bin').read_bytes() if op in FULL else None
        run('make', '-s', 'build/libpios-ab.so')
        key = PUBLIC.read_bytes()
        require(len(key)==32 and any(key) and key != v.ab.keys(bytes(range(32)))[1], 'Production key required')
        if op == 'kernel':
            trial = Trial(data, key)
        elif op == 'loader':
            geometry(data, key)
        elif op != 'restore' or digest(data) != STOCK:
            inspect(data, key, allow_trial=op == "install")
        print('Input SHA256', digest(data))
        if a.check:
            base = a.check.read_bytes()
            if trial:
                trial.validate(base)
                print('Trial target', 'AB'[trial.target])
            else:
                print('Target SHA256', digest(compose(op,base,data,key,original)))
            print('Offline checks passed. No device access.')
            return
    port = a.port
    if op in FULL or trial:
        port = port or input('Physical USB port (e.g. 3-1) > ').strip()
    if port is not None:
        require(re.fullmatch(r'[0-9]+-[0-9]+(?:\.[0-9]+)*',port), 'Invalid port')
    out = (a.out or HOME/time.strftime('pios-usb-%Y%m%d-%H%M%S')).resolve()
    require(not out.is_relative_to(ROOT) and out.parent.is_dir() and not out.exists(),
            'Need a new output directory outside checkout')
    print('Private backup:', out)
    if op in (*FULL, 'kernel'):
        print('Inactive slot only.' if trial else
              'FDL2 may change protection. Rewrites all 4 MiB. Interrupting can prevent boot.')
        require(input(f'Type {op.upper()} to proceed > ') == op.upper(), 'Cancelled')
    with tempfile.TemporaryDirectory() as tmp:
        build = Path(tmp)
        target = 'vita-usb-installer' if trial else 'vita-recovery-readonly'
        run('make', '-s', target, f'RECOVERY_OUT={tmp}', f'AB_PUBLIC={PUBLIC.resolve()}')
        agent = build/('install.bin' if trial else 'recovery.bin')
        binary = agent.read_bytes()
        if trial:
            require(key in binary, 'Wrong installer key')
        reference = data if op == 'verify' else None
        if op in FULL:
            flash(port, out, op, data, key, original, a.base_sha256)
            reference = (out/'expected.bin').read_bytes()
            out = out/'verification'
            print('Preparing verification. Keep USB connected until prompted.')
        expected = getattr(a, 'agent_sha256', None) or digest(binary)
        reader.physical(out, agent, expected, port, reference=reference, install=trial,
                        connected=getattr(a, "connected", None), after_flash=op in FULL)


if __name__ == '__main__':
    try:
        main(sys.argv[1:])
    except (KeyboardInterrupt, EOFError):
        sys.exit('Interrupted. Verify any pending write before retrying.')
    except (ValueError, RuntimeError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(f'pios-usb: {exc}')
