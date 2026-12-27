"""First installation and recovery only. FDL2 itself may change NOR status."""
import argparse
import hashlib
from pathlib import Path
import time
import types

import boot_ab as ab
import vita_nor as nor

ADAPTER = '6922630f04bdb2910caf7d75264cc59249151a5884179f686d52a8420c66f56f'
SIZE = 4 * ab.SIZE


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


def template(stock, loader, kernel, public, image):
    if len(public) != 32 or public == ab.keys(bytes(range(32)))[1] or public not in loader:
        raise ValueError('missing production key or test key')
    a = image[ab.SIZE:2*ab.SIZE]
    if (len(a) != ab.SIZE or a[ab.END:] != ab.ZERO*3 or
            ab.library().ab_choose(a, ab.EMPTY, ab.SIZE, public, 1) != 0 or
            a[ab.START+len(kernel):ab.END] != b"\xff"*(ab.END-ab.START-len(kernel)) or
            ab.payload(a) != kernel or image != nor.compose(stock, loader, a, ab.EMPTY)):
        raise ValueError('image differs from the signed local baseline')
    return image


def transaction(link, out, stock, image, action):
    if action not in ('backup','verify','restore','install'):
        raise ValueError('unknown transaction')
    out.mkdir(mode=0o700)
    live = link.dump()
    if len(live) != SIZE:
        raise ValueError('short backup')
    ab.save(out/'before.bin', live)
    if (out/'before.bin').read_bytes() != live or link.dump() != live:
        raise ValueError('unstable backup')
    print('Backup SHA256', digest(live), flush=True)
    if action == 'backup':
        print('Firmware before NV matches baseline:', live[:nor.NV] == stock[:nor.NV])
        return
    if action == 'verify':
        if live != image:
            raise ValueError('verification mismatch')
        return
    if action == 'install':
        if live[:nor.NV] != stock[:nor.NV]:
            raise ValueError('unexpected live firmware')
        image = image[:nor.NV] + live[nor.NV:]
    if len(image) != SIZE or image[nor.NV:] != live[nor.NV:]:
        raise ValueError('size or factory data mismatch')
    ab.save(out/'expected.bin', image)
    print('Target SHA256', digest(image), flush=True)
    link.send(0x10000000, image, 4096)
    actual = link.dump()
    ab.save(out/'after.bin', actual)
    if actual != image:
        raise RuntimeError('readback mismatch, reset withheld')


def run(args):
    import usb.core
    import usb.util
    from boot import usb_lock
    module, cmd, stages = adapter(args.adapter, args.uniflash)
    stock = Path('backup/leitura1.bin').read_bytes()
    if digest(stock) != nor.STOCK or stock != Path('backup/leitura2.bin').read_bytes():
        raise ValueError('stock backups disagree')
    image = None
    if args.action != 'backup':
        if not args.image or not args.sha256:
            raise ValueError('image and SHA256 required')
        image = ab.bounded(args.image, SIZE)
    if args.out.exists() or (image is not None and
                             (digest(image) != args.sha256 or len(image) != SIZE)):
        raise ValueError('check input digest, image length and new output directory')
    if args.action == 'install':
        root = Path('build-vita')
        template(stock, (root/'loader.bin').read_bytes(), (root/'pios.bin').read_bytes(),
                 args.public.read_bytes(), image)
    if args.action == 'restore' and image[:nor.NV] != stock[:nor.NV]:
        raise ValueError('restore requires an original backup')
    with usb_lock():
        print("Waiting for BootROM with key 1", flush=True)
        port = None
        for i, (addr, data) in enumerate(stages):
            deadline = time.monotonic() + 90
            while True:
                devices = list(usb.core.find(find_all=True, idVendor=0x1782, idProduct=0x4d00))
                if devices or time.monotonic() >= deadline:
                    break
                time.sleep(.1)
            if len(devices) != 1:
                raise RuntimeError('expected exactly one USB handset')
            dev = devices[0]
            try:
                here = dev.bus, dev.port_numbers
                if not here[1] or (port and here != port):
                    raise RuntimeError('cannot verify USB port')
                port = here
                link = module.Loader(dev, cmd, bool(i))
                link.stage(addr, data)
                if i == 1:
                    transaction(link, args.out, stock, image, args.action)
                    print('Full readback verified', flush=True)
                    link.exchange(cmd.cmd_reset())
            finally:
                usb.util.dispose_resources(dev)
            time.sleep(.5)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['backup', 'install', 'restore', 'verify'])
    for name in ('adapter', 'uniflash', 'out'):
        parser.add_argument('--'+name, type=Path, required=True)
    parser.add_argument('--public', type=Path, default=Path.home()/'.local/state/pios/nor/pub')
    parser.add_argument('--image', type=Path)
    parser.add_argument('--sha256')
    run(parser.parse_args())
