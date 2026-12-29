"""Generate the private board profile in the build tree from paired stock reads."""
import hashlib
import struct
import sys
from pathlib import Path
from vita_nor import STOCK, STAGE, NV

def profile(a,b):
    if a!=b or hashlib.sha256(a).hexdigest()!=STOCK:
        raise ValueError("need the two verified factory reads")
    prefix=bytearray(a[:4096])
    struct.pack_into('<I',prefix,36,STAGE)
    pins=struct.unpack_from('<214I',a,0x8c9bc)
    keys=struct.unpack_from('<40h',a,0x905fc)
    audio=struct.unpack_from('<18H',a,0x91330)
    if pins[-2:]!=(0xffffffff,)*2 or any(
            x%4 or x>>12 not in (0x8c000,0x82001) for x in pins[:-2:2]):
        raise ValueError("bad pin table")
    def array(t,name,data):
        return f'const {t} {name}[{len(data)}]={{'+','.join(map(str,data))+'};\n'
    return (array('uint32_t','vita_pins',pins)+array('short','vita_keys',keys)+
            array('uint16_t','vita_audio',audio)+
            array('uint8_t','vita_identity',hashlib.blake2b(prefix+a[NV:0x3afc00],digest_size=32).digest()))

if __name__=='__main__':
    Path(sys.argv[1]).write_text(profile(*((Path(sys.argv[2])/f'leitura{i}.bin').read_bytes() for i in (1,2))))
