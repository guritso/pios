"""Compose a private, offline VITA NOR test fixture. No hardware access."""
import argparse
import hashlib
from pathlib import Path
import struct
import boot_ab as ab

STAGE = 0x381000
NV = 0x3a8000
STOCK = '3c537da769b559d5fa03e8eef280b660c99e952023e579251697312bd4f01f81'


def compose(stock, loader, a, b):
    if len(stock) != 4 << 20 or hashlib.sha256(stock).hexdigest() != STOCK:
        raise ValueError('not the verified VITA IV baseline')
    if not loader or len(loader) > NV-STAGE or stock[STAGE:NV] != b'\xff'*(NV-STAGE):
        raise ValueError('loader would overwrite stock records')
    if len(a) != ab.SIZE or len(b) != ab.SIZE:
        raise ValueError('wrong slot geometry')
    image = bytearray(stock)
    # The existing ARM vector uses LDR pc,[pc,#0x1c]. Keep its opcode.
    struct.pack_into('<I',image,0x24,STAGE)
    image[STAGE:STAGE+len(loader)] = loader
    image[ab.SIZE:2*ab.SIZE] = a
    image[2*ab.SIZE:3*ab.SIZE] = b
    return bytes(image)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('out',type=Path)
    parser.add_argument('--release',type=ab.release_id,required=True)
    parser.add_argument('--seed',type=Path,required=True)
    args = parser.parse_args()
    seed = args.seed.read_bytes()
    root = Path('build-vita')
    public = ab.keys(seed)[1]
    loader = (root/'loader.bin').read_bytes()
    if public not in loader:
        parser.error('loader key differs from signing key')
    kernel = (root/'zImage').read_bytes()
    image = ab.sign(kernel,args.release,seed)
    a = image.ljust(ab.END,b'\xff') + ab.ZERO*3
    if ab.library().ab_choose(a,ab.EMPTY,ab.SIZE,public,1)!=0:
        parser.error('no verified baseline')
    stock = Path('backup/leitura1.bin').read_bytes()
    if stock != Path('backup/leitura2.bin').read_bytes():
        parser.error('original dumps differ')
    ab.save(args.out,compose(stock,loader,a,ab.EMPTY))
    print(f'Offline fixture only. Slot A release {args.release}, {len(kernel)} kernel bytes.')


if __name__=='__main__':
    main()
