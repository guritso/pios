"""Differential boot-policy and crypto-count tests on synthetic signed banks.
No hardware, production key or real flash. The reference is the pre-optimization
eager policy implemented by the test-only reference oracle."""
import ctypes as c
import itertools
import struct
import sys
import subprocess
import tempfile
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import boot_ab as ab
u,p=c.c_uint32,c.c_void_p
erase_t=c.CFUNCTYPE(c.c_int,u)
program_t=c.CFUNCTYPE(c.c_int,u,u,p,u)
class Device(c.Structure):
    _fields_=[('slots',p*2),('key',c.c_char_p),('cap',u),('erase',erase_t),('program',program_t)]
cap=4096;page=512;end=cap-3*page;empty=b'\xff'*cap
seed=bytes(range(32));key=ab.keys(seed)[1]
def slot(v,data,state='good'):
    signed=ab.sign(data,v,seed)
    markers={'good':bytes(page*3),'pending':bytes(page)+b'\xff'*(page*2),
             'tried':bytes(page*2)+b'\xff'*page,'torn_commit':b'\0'+b'\xff'*(page*3-1),
             'torn_trial':bytes(page+1)+b'\xff'*(page*2-1),
             'torn_confirm':bytes(page*2+1)+b'\xff'*(page-1)}[state]
    return signed.ljust(end,b'\xff')+markers
def mutate(s,off,byte=None):
    x=bytearray(s);x[off]=x[off]^1 if byte is None else byte;return bytes(x)
def corrupt_length(s):
    x=bytearray(s);struct.pack_into('<I',x,12,0xffffffff);return bytes(x)
variants=[empty,slot(1,b'A'*11),slot(2,b'B'*37),slot(5,b'C'*103),slot(5,b'D'*15),
          slot(6,b'E'*21,'pending'),slot(2,b'F'*9,'pending'),slot(7,b'G'*41,'tried'),
          slot(8,b'H'*7,'torn_commit'),slot(8,b'H'*7,'torn_trial'),slot(8,b'H'*7,'torn_confirm'),
          mutate(slot(9,b'bad good'),112),mutate(slot(9,b'bad trial','pending'),112),
          mutate(slot(10,b'bad sig'),48),mutate(slot(10,b'bad magic'),0),
          corrupt_length(slot(11,b'bad length'))]
temp=tempfile.TemporaryDirectory()
shared=Path(temp.name)/'policy.so'
root=Path(__file__).resolve().parents[1]
subprocess.run(['cc','-fPIC','-shared','-O2','-I.', 'boot/ab.c',
                'crypto/monocypher.c','tests/boot_mincrypto_reference.c',
                '-Wl,--wrap=crypto_blake2b','-Wl,--wrap=crypto_eddsa_check',
                '-o',str(shared)], cwd=root, check=True)
lib=c.CDLL(str(shared))
old,new=lib.reference_load_boot,lib.ab_load_boot
for fn in (old,new):
    fn.argtypes=[c.POINTER(Device),p,u,c.POINTER(u),c.POINTER(c.c_int)]
    fn.restype=c.c_int
def execute(fn,a,b,available,fault,unaligned):
    bufs=[c.create_string_buffer(a),c.create_string_buffer(b)]
    addrs=(p*2)(*map(c.addressof,bufs)); writes=[]
    @erase_t
    def erase(i):
        raise AssertionError('boot must never erase')
    @program_t
    def program(i,off,src,n):
        writes.append((i,off,n))
        assert off==end+page and n==page
        amount=n//2 if fault else n
        c.memmove(addrs[i]+off,src,amount)
        return -1 if fault else 0
    d=Device(addrs,key,cap,erase,program)
    ram=c.create_string_buffer(available+4)
    addr=c.addressof(ram)+unaligned
    ver=u(0xfeed);confirmed=c.c_int(-9)
    selected=fn(c.byref(d),addr,available,c.byref(ver),c.byref(confirmed))
    actual=None
    if selected>=0:
        expected=ab.payload((a,b)[selected])
        assert c.string_at(addr,len(expected))==expected
        actual=expected
    return selected,confirmed.value,ver.value,actual,tuple(writes),bytes(bufs[0].raw[:cap]),bytes(bufs[1].raw[:cap])
count=0
for a,b in itertools.product(variants,repeat=2):
    for avail,fail,unaligned in ((2048,False,0),(2048,True,1),(16,False,1),(4,False,0)):
        x=execute(old,a,b,avail,fail,unaligned)
        y=execute(new,a,b,avail,fail,unaligned)
        assert x==y,(variants.index(a),variants.index(b),avail,fail,x[:5],y[:5])
        count+=1
print(f'PASS {count} differential cases: signature/payload corruption, forged high version, torn commit/trial/confirm, equal/reversed release, small/unaligned RAM, failed trial marker, exact fallback bytes and write equivalence')
# Additional adversarial high-version signed header with bad payload and stable below:
stable=slot(5,b'A'*1000)
newer=slot(6,b'B'*1200)
assert execute(new,stable,mutate(newer,112),2048,False,0)[0]==0
assert execute(new,stable,newer,2048,False,0)[0]==1
def count_crypto(fn,a,b):
    counts=[u.in_dll(lib,'signatures'),u.in_dll(lib,'hashes'),c.c_uint64.in_dll(lib,'hashed_bytes')]
    for count in counts:count.value=0
    assert execute(fn,a,b,2048,False,0)[0]==1
    return tuple(count.value for count in counts)
a=slot(1,b'A'*1001);b=slot(5,b'B'*1203)
old_count=count_crypto(old,a,b)
new_count=count_crypto(new,a,b)
assert old_count==(2,3,3407),old_count
assert new_count==(1,1,1203),new_count
print('Confirmed normal boot crypto (signatures, hashes, payload bytes):',old_count,'->',new_count)
