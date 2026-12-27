"""Copy a legacy package store on an offline FAT partition image. Keep originals."""
import argparse
import ctypes
import hashlib
import json
import os
import subprocess
from pathlib import Path
import re
import struct

OLD = '/PIOS-TMP/PKG/'
DB = '/var/lib/pkg/'
MARK = DB + 'V2.READY'
DIRS = 'usr/bin usr/share usr/lib var/lib/pkg var/cache/pkg var/log home boot mnt'


def digest(data):
    return hashlib.blake2b(data, digest_size=32).digest()


def plan(fs, key):
    check = ctypes.CDLL(str(Path('build/libpios-ab.so').resolve())).crypto_eddsa_check
    check.argtypes = [ctypes.c_char_p] * 3 + [ctypes.c_size_t]
    if len(key) != 32 or fs.exists(MARK):
        raise ValueError('invalid key or layout already active')
    copies, catalogs, states = {}, {}, {}
    for name in fs.listdir(OLD):
        name = name.upper()
        if not re.fullmatch(r'(STATE[01]\.DB|[0-9A-F]{8}\.IDX)', name):
            continue
        data = fs.readbytes(OLD + name)
        copies[DB + name] = data
        if name.endswith('.DB'):
            magic, gen, count = struct.unpack_from('<III', data)
            if (magic != 0x31474b50 or not gen or gen % 2 != int(name[5])
                    or len(data) != 44 + count * 72 or digest(data[:-32]) != data[-32:]):
                raise ValueError(name)
            states[gen] = data[12:-32]
        else:
            magic, serial, count = struct.unpack_from('<8sII', data)
            step = {b'PIOSIDX1': 64, b'PIOSIDX2': 112}[magic]
            if (serial != int(name[:8], 16) or len(data) != 80 + count * step
                    or check(data[-64:], key, data[:-64], len(data)-64)):
                raise ValueError(name)
            catalogs[serial] = {
                row[:step-51].split(b'\0')[0]: row[-40:-4]
                for row in (data[i:i+step] for i in range(16, len(data)-64, step))}
    names = set()
    for obj, serial, raw in struct.iter_unpack('<II61s3x', states[max(states)]):
        name = raw.split(b'\0')[0]
        if not re.fullmatch(rb'[a-z][a-z0-9-]{0,59}', name) or name.lower() in names:
            raise ValueError('invalid or conflicting package name')
        names.add(name.lower())
        data = fs.readbytes(OLD + f'{obj:08X}.ELF')
        if struct.pack('<I', len(data)) + digest(data) != catalogs[serial][name]:
            raise ValueError(name)
        copies['/usr/bin/' + name.decode('ascii')] = data
    for path, data in copies.items():
        if fs.exists(path) and fs.readbytes(path) != data:
            raise FileExistsError(path)
    if fs.exists(DB):
        for name in fs.listdir(DB):
            if DB + name.upper() not in copies:
                raise FileExistsError(name)
    return copies


def main():
    from pyfatfs.PyFatFS import PyFatFS
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('--apply', action='store_true')
    parser.add_argument('--config', type=Path, default=Path.home()/'.config/pios/repository.json')
    parser.add_argument('--mount', type=Path, help='apply to mounted FAT after matching backup')
    args = parser.parse_args()
    if not args.image.is_file():
        parser.error('use a disposable partition image')
    key = bytes.fromhex(json.loads(args.config.read_text())['public_key'])
    with PyFatFS(str(args.image), read_only=True) as fs:
        copies = plan(fs, key)
        print('Verified', len(copies), 'files', sum(k.startswith('/usr/') for k in copies), 'apps')
    if not args.apply:
        return
    if args.mount:
        from fs.osfs import OSFS
        root = args.mount.resolve()
        if not root.is_mount() or subprocess.check_output(
                ['findmnt', '-no', 'FSTYPE', '-M', root]).strip() != b'vfat':
            parser.error('expected FAT mount point')
        with OSFS(str(root)) as fs:
            if plan(fs, key) != copies:
                raise ValueError('package set changed since backup')
        for directory in DIRS.split():
            (root / directory).mkdir(parents=True, exist_ok=True)
        for name, data in [*copies.items(), (MARK, b'PIOSPKG2')]:
            path = root / name.lstrip('/')
            if name == MARK:
                os.sync()
            if not path.exists():
                with path.open('xb') as out:
                    out.write(data)
                    out.flush()
                    os.fsync(out.fileno())
            if path.read_bytes() != data:
                raise IOError(name)
        os.sync()
        return
    with PyFatFS(str(args.image)) as fs:
        for directory in DIRS.split():
            fs.makedirs(directory, recreate=True)
        for path, data in copies.items():
            if not fs.exists(path):
                fs.writebytes(path, data)
    with PyFatFS(str(args.image)) as fs:
        for path, data in copies.items():
            if fs.readbytes(path) != data:
                raise IOError(path)
        fs.writebytes(MARK, b'PIOSPKG2')
    # PyFatFS leaves FAT32 FSInfo stale. Only repair disposable images.
    subprocess.run(['fsck.fat', '-a', args.image], check=False)
    subprocess.run(['fsck.fat', '-n', args.image], check=True)


if __name__ == '__main__':
    main()
