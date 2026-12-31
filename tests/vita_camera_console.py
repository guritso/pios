import sys
import tempfile
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from vita_probe import CaptureStream,capture_result

n=240*320*2
with tempfile.TemporaryDirectory() as td:
    d=Path(td); data=bytes(i&255 for i in range(n)); stream=CaptureStream()
    checksum=2166136261
    for b in data: checksum=((checksum^b)*16777619)&0xffffffff
    fields={b'bytes':str(n).encode(),b'sum':f'{checksum:08x}'.encode()}
    for off in range(0,n,256):
        stream.accept(f'CAMERA chunk {off} {data[off:off+256].hex()}'.encode())
    output=capture_result(stream.data,d,fields)
    assert output.read_bytes()==data and output.stat().st_mode&0o777==0o600
    assert (output.parent/'frame.pgm').read_bytes()==b'P5\n240 320\n255\n'+data[:n//2]
    for bad in (data[:-1],data[:-1]+b'\x00'):
        try: capture_result(bad,d,fields)
        except RuntimeError: pass
        else: raise AssertionError('accepted incomplete/corrupt transfer')
    for bad in (b'CAMERA chunk 256 '+b'00'*256,b'CAMERA chunk 0 00',b'CAMERA chunk 0 xx',b'junks'):
        try: CaptureStream().accept(bad)
        except RuntimeError: pass
        else: raise AssertionError('accepted invalid packet')
print('Camera USB file verification: checks size, checksum, preview, permissions PASS')
