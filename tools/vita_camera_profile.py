"""Generate GC6153 mode 0 pairs privately from the verified stock NOR.
The table is not committed or linked into the normal kernel.
"""
import hashlib
import struct
import sys
from pathlib import Path
from vita_nor import STOCK


def profile(a,b):
    if a != b or hashlib.sha256(a).hexdigest() != STOCK:
        raise ValueError('need paired verified factory reads')
    raw = a[0x9afec:0x9afec+132*4]
    if hashlib.sha256(raw).hexdigest() != '35dbbdfe00372d6fd4c8848a326f609e6af637f39a8e2afcb5394f0250a1af1a':
        raise ValueError('GC6153 mode 0 table hash')
    pairs = list(struct.iter_unpack('<HH',raw))
    if len(pairs) != 132 or any(reg>255 or val>255 for reg,val in pairs):
        raise ValueError('GC6153 mode 0 table shape')
    return 'static const uint8_t gc6153_mode0[132][2]={' + ','.join('{%u,%u}' % p for p in pairs) + '};\n'


if __name__=='__main__':
    Path(sys.argv[1]).write_text(profile(*((Path(sys.argv[2])/f'leitura{i}.bin').read_bytes() for i in (1,2))))
