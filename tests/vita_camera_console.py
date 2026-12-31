import sys
import tempfile
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from vita_probe import capture_result

n=240*320*2
with tempfile.TemporaryDirectory() as td:
    d=Path(td); file=d/'camera-frame.yuv'; data=bytes(i&255 for i in range(n))
    checksum=2166136261
    for b in data: checksum=((checksum^b)*16777619)&0xffffffff
    fields={b'bytes':str(n).encode(),b'sum':f'{checksum:08x}'.encode()}
    file.write_bytes(data)
    output=capture_result(d,d,fields)
    assert output.read_bytes()==data and output.stat().st_mode&0o777==0o600
    assert (output.parent/'frame.pgm').read_bytes()==b'P5\n240 320\n255\n'+data[:n//2]
    for bad in (data[:-1],data[:-1]+b'\x00'):
        file.write_bytes(bad)
        try: capture_result(d,d,fields)
        except RuntimeError: pass
        else: raise AssertionError('accepted incomplete/corrupt transfer')
print('Camera USB file verification: checks size, checksum, preview, permissions PASS')
