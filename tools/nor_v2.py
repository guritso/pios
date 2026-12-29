"""Offline VITA IV layout v2, independent of all v1 deployment commands."""
from pathlib import Path
import re
import struct
import boot_ab as ab

header=Path(__file__).resolve().parents[1]/'boot/vita/layout2.h'
spec={k:int(n,16) for k,n in re.findall(r'^#define V2_(\w+) (0x\w+)u$',header.read_text(),re.M)}
BASE,BANK,STAGE,NV,TAG=(spec[k] for k in ('BASE','BANK','STAGE','NV','TAG'))
END=BANK-3*ab.PAGE
CAP=END-ab.START
MAGIC=b'VITA4AB2'
TOTAL=4*ab.SIZE

def public_release_id(text):
    parts = text.split(".")
    if len(parts) != 3 or len(text) > 9 or any(
            not x.isascii() or not x.isdigit() or str(int(x)) != x for x in parts):
        raise ValueError("expected MAJOR.MINOR.PATCH")
    major, minor, patch = map(int, parts)
    if not (1 <= major <= 16383 and minor <= 255 and patch <= 255):
        raise ValueError("unsupported public release")
    return 0xc0000000 | major << 16 | minor << 8 | patch


def sign(payload,release,seed):
    if payload[4:12]!=MAGIC or not 12<len(payload)<=CAP or not 0<release<2**32:
        raise ValueError('layout 2 requires a tagged, bounded ARM extractor')
    return ab._sign_payload(MAGIC,payload,release,seed)

def slot(bundle,public,confirmed):
    import ctypes
    import hashlib
    if not ab.START+12<len(bundle)<=END or len(public)!=32:
        raise ValueError('invalid slot input')
    magic,version,n,digest=ab.HEADER.unpack_from(bundle)
    payload=bundle[ab.START:]
    check=ab.library().crypto_eddsa_check
    check.argtypes=[ctypes.c_void_p]*3+[ctypes.c_size_t]
    if (magic!=MAGIC or payload[4:12]!=MAGIC or not version or n!=len(payload)
            or hashlib.blake2b(payload,digest_size=32).digest()!=digest
            or check(bundle[48:112],public,bundle[:48],48)):
        raise ValueError('invalid signed v2 image')
    return bundle.ljust(END,b'\xff')+ab.ZERO+(ab.ZERO*2 if confirmed else b'\xff'*1024)

def compose(original,first,second,loader,public,stable,trial=None):
    """Return a private offline image. Never open a device or substitute old NV."""
    import hashlib
    from vita_nor import STOCK
    if hashlib.sha256(original).hexdigest()!=STOCK or len(first)!=TOTAL or first!=second:
        raise ValueError('require known profile and two identical full reads')
    prefix=bytearray(original[:BASE])
    struct.pack_into('<I',prefix,36,STAGE)
    if first[:BASE]!=prefix or first[NV:0x3afc00]!=original[NV:0x3afc00]:
        raise ValueError('unexpected reset sector or fixed NV')
    if (not 20<len(loader)<=NV-STAGE or public not in loader or
            struct.unpack_from('<4I',loader,4)!=(TAG,BASE,BANK,NV)):
        raise ValueError('wrong loader or geometry')
    a=slot(stable,public,True)
    b=slot(trial,public,False) if trial else b'\xff'*BANK
    if trial and ab.version(b)<=ab.version(a):
        raise ValueError('trial must be newer than fallback')
    return bytes(prefix)+a+b+loader.ljust(NV-STAGE,b'\xff')+first[NV:]


def main():
    import argparse

    cli = argparse.ArgumentParser(description=__doc__)
    sub = cli.add_subparsers(dest="action", required=True)
    signer = sub.add_parser("sign", help="sign a layout 2 extractor offline")
    signer.add_argument("seed", type=Path)
    signer.add_argument("release", type=public_release_id)
    signer.add_argument("kernel", type=Path)
    signer.add_argument("output", type=Path)
    builder = sub.add_parser("compose", help="compose a private 4 MiB test image")
    for name in ("original", "first", "second", "loader", "public", "stable", "output"):
        builder.add_argument(name, type=Path)
    builder.add_argument("--trial", type=Path)
    args = cli.parse_args()
    if args.action == "sign":
        data = sign(ab.bounded(args.kernel, CAP), args.release, ab.bounded(args.seed, 32))
    else:
        data = compose(
            ab.bounded(args.original, TOTAL),
            ab.bounded(args.first, TOTAL),
            ab.bounded(args.second, TOTAL),
            ab.bounded(args.loader, NV - STAGE),
            ab.bounded(args.public, 32),
            ab.bounded(args.stable, END),
            ab.bounded(args.trial, END) if args.trial else None,
        )
    ab.save(args.output, data)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as exc:
        raise SystemExit(str(exc))
