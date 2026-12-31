import contextlib
import hashlib
import io
from pathlib import Path
import tempfile
import zlib
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
import vita_recovery_read as host

# Only synthetic bytes, no live device or production dump.
data=bytes(range(256))*(host.BLOCK//256)
class Fake:
    def __init__(self,fault=None):
        self.fault=fault;self.buf=bytearray();self.sent=[]
        self.buf+=host.FRAME.pack(host.MAGIC,0,host.SIZE,0)
        for phase in (1,2):
            for off in range(0,host.SIZE,host.BLOCK):
                body=data
                if fault=='mismatch' and phase==2 and off==0:body=bytes(host.BLOCK)
                crc=zlib.crc32(body)
                if fault=='crc' and phase==1 and off==0:crc^=1
                pos=off+1 if fault=='offset' and phase==1 and off==0 else off
                self.buf+=host.FRAME.pack(host.MAGIC,phase,pos,crc)+body
        self.buf+=host.FRAME.pack(host.MAGIC,3,host.SIZE,0)
        self.buf+=host.FRAME.pack(host.MAGIC,4,host.SIZE,0)
    def read_exact(self,n):
        if len(self.buf)<n:raise IOError('truncated')
        b=bytes(self.buf[:n]);del self.buf[:n];return b
    def send(self,b):self.sent.append(b)
with tempfile.TemporaryDirectory() as temp, contextlib.redirect_stdout(io.StringIO()):
    base=Path(temp)
    f=Fake()
    assert host.transfer(f,base/'success')==hashlib.sha256(data*(host.SIZE//host.BLOCK)).hexdigest()
    assert len(f.sent)==1+1+2*(host.SIZE//host.BLOCK)+1
    assert f.sent[-1]==host.REPLY.pack(host.ACK,3,host.SIZE)
    for mode in ('crc','offset','mismatch'):
        f=Fake(mode)
        try:host.transfer(f,base/mode)
        except ValueError:pass
        else:raise AssertionError(mode)
        assert f.sent[-1]==host.REPLY.pack(0,0,0)
        assert host.REPLY.pack(host.ACK,3,host.SIZE) not in f.sent
print('Host 4/4: two exact synthetic 4 MiB reads, bad CRC, wrong offset, unequal passes; no premature final ACK')

# Reproduce a rebuild while waiting for a device. The uploader must receive
# the original bytes even if the build pathname changes or disappears.
import os
import subprocess
with tempfile.TemporaryDirectory() as folder:
    path = Path(folder) / 'agent.bin'
    path.write_bytes(data)
    expected = hashlib.sha256(data).hexdigest()
    with host.sealed_agent(path.read_bytes(), expected) as (pinned, fd):
        path.write_bytes(b'rebuilt')
        assert subprocess.check_output(['cat', pinned], pass_fds=(fd,)) == data
        try:
            os.pwrite(fd, b'x', 0)
        except PermissionError:
            pass
        else:
            raise AssertionError('agent was mutable')
    try:
        with host.sealed_agent(path.read_bytes(), expected):
            raise AssertionError('accepted wrong digest')
    except ValueError:
        pass
print('Sealed agent: replacement ignored, writes and wrong digest rejected')

with tempfile.TemporaryDirectory() as temp, contextlib.redirect_stdout(io.StringIO()):
    f = Fake()
    try:
        host.transfer(f, Path(temp)/'wrong-reference', bytes(host.SIZE))
    except ValueError as exc:
        assert 'expected image' in str(exc)
    else:
        raise AssertionError('accepted mismatching reference')
    assert host.REPLY.pack(host.ACK,3,host.SIZE) not in f.sent
