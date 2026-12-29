"""Build an independently bootable, signed-slot-sized ARM self-extractor."""
import ctypes as C
import json
from pathlib import Path
import struct
import subprocess as sp
import sys

from check_ram import check_nor_size

def encode(raw):
    lib = C.CDLL('liblz4.so.1')
    buf = C.create_string_buffer(lib.LZ4_compressBound(len(raw)))
    n = lib.LZ4_compress_HC(raw, buf, len(raw), len(buf), 12)
    restored = C.create_string_buffer(len(raw))
    if n <= 0 or lib.LZ4_decompress_safe(buf, restored, n, len(raw)) != len(raw) or restored.raw != raw:
        raise ValueError("LZ4 round trip failed")
    return buf.raw[:n]

def build(root, v2=False):
    if v2:
        from nor_v2 import CAP
    scratch=0x141c0000 if v2 else 0x14180000
    limit=0x14380000 if v2 else 0x14280000
    stack=0x143b0000 if v2 else 0x14360000
    out = root/'zImage'
    out.unlink(missing_ok=True)
    raw = (root/'pios.bin').read_bytes()
    if not 0 < len(raw) <= scratch-0x14000000:
        raise ValueError("kernel overlaps extraction scratch")
    symbols = {}
    for line in sp.check_output(['llvm-nm','-S',root/'arm/pios.elf'],text=True).splitlines():
        fields = line.split()
        if len(fields)==4:
            addr,size,_,name=fields
            symbols[name]=(int(addr,16)-0x14000000,int(size,16))
    if ('vita_identity' in symbols)!=v2:
        raise ValueError("kernel and extraction layout differ")
    ranges=[]
    for key,label in [('board_data','Bluetooth firmware'),('cm4_load.worker','CM4 worker'),
                      ('sh_elf','Shell'),('apps_elf','Resident utilities')]:
        start,n=symbols[key]
        ranges.append((start,start+n,label))
    ranges.append((symbols['__ssh_slice_begin'][0],symbols['__ssh_slice_end'][0],'wolfCrypt code'))
    if raw[symbols['board_data'][0]:][:symbols['board_data'][1]] != (root/'board.bin').read_bytes():
        raise ValueError('mismatched controller image')
    blocks=bytearray()
    report={}
    def add(label,data):
        if not data: return
        packed=encode(data)
        blocks.extend(struct.pack('<II',len(packed),len(data)))
        blocks.extend(packed)
        row=report.setdefault(label,dict(raw=0,stored=0))
        row['raw']+=len(data)
        row['stored']+=len(packed)+8
    pos=0
    for start,end,label in sorted(ranges):
        if not pos<=start<end<=len(raw): raise ValueError(label)
        add('Remaining kernel and drivers',raw[pos:start])
        add(label,raw[start:end])
        pos=end
    add('Remaining kernel and drivers',raw[pos:])
    (root/'blocks.lz4').write_bytes(blocks)
    (root/'blocks.s').write_text('.section .blocks,"a"\n.incbin "blocks.lz4"\n')
    src=Path('boot/vita/packed').resolve()
    sp.run(['clang','--target=arm-none-eabi','-march=armv5te','-marm','-O2',
            '-Wall','-Wextra','-Werror','-ffreestanding','-nostdlib','-fno-builtin',
            '-fuse-ld=lld', *(['-DPIOS_NOR_V2'] if v2 else []),
            f'-Wl,--defsym=__scratch={scratch},--defsym=__scratch_limit={limit},--defsym=__extract_stack={stack}',
            '-Wl,-T,'+str(src/'link.ld'),'-x','assembler-with-cpp',src/'entry.s','-x','c',src/'unpack.c','-x','assembler',
            'blocks.s','-o','packed.elf'],cwd=root,check=True)
    data=sp.check_output(['llvm-objcopy','-O','binary','-j','.text',root/'packed.elf','-'])
    free=CAP-len(data) if v2 else check_nor_size(len(data))
    if free<0 or not data: raise ValueError("packed image exceeds NOR slot")
    report['Extractor and alignment']=dict(raw=0,stored=len(data)-len(blocks))
    print(f"{'Component':32} {'RAM image':>10} {'Slot bytes':>10}")
    for label,row in report.items():
        print(f"{label:32} {row['raw']:10} {row['stored']:10}")
    print(f"NOR raw {len(raw)}, zImage {len(data)}, spare per slot {free} bytes")
    (root/'nor-size.json').write_text(json.dumps(dict(components=report,raw=len(raw),
        packed=len(data),free=free),indent=2)+'\n')
    out.write_bytes(data)

if __name__=='__main__':
    build(Path(sys.argv[1]), sys.argv[2:]==["--v2"])
