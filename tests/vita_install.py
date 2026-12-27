"""Exercise the complete USB transaction without a device."""
import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import vita_install as vi


class Link:
    def __init__(self, live, fault=None):
        self.live=live
        self.fault=fault
        self.calls=self.writes=0

    def dump(self):
        self.calls+=1
        if self.calls==self.fault:
            return bytes([self.live[0]^1])+self.live[1:]
        return self.live

    def send(self, addr, data, block):
        assert (addr,len(data),block)==(0x10000000,vi.SIZE,4096)
        self.writes+=1
        self.live=data


class Install(unittest.TestCase):
    def setUp(self):
        folder=tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out=Path(folder.name)/'session'
        self.stock=Path('backup/leitura1.bin').read_bytes()
        self.live=self.stock[:vi.nor.NV]+b'x'*(vi.SIZE-vi.nor.NV)
        seed=bytes(reversed(range(32)))
        self.key=vi.ab.keys(seed)[1]
        a=vi.ab.sign(b'kernel',1,seed).ljust(vi.ab.END,b'\xff')+vi.ab.ZERO*3
        self.image=vi.nor.compose(self.stock,self.key,a,vi.ab.EMPTY)

    def test_backup_only(self):
        link=Link(self.live)
        vi.transaction(link,self.out,self.stock,None,'backup')
        self.assertEqual((link.calls,link.writes),(2,0))

    def test_signed_template(self):
        for index in (0,0x100200,vi.nor.STAGE):
            bad=bytearray(self.image)
            bad[index]^=1
            with self.assertRaises(ValueError):
                vi.template(self.stock,self.key,b'kernel',self.key,bytes(bad))
        vi.template(self.stock,self.key,b'kernel',self.key,self.image)

    def test_backup_merge_verify_restore(self):
        link=Link(self.live)
        vi.transaction(link,self.out,self.stock,self.image,'install')
        self.assertEqual((self.out/'before.bin').read_bytes(),self.live)
        self.assertEqual(link.live,self.image[:vi.nor.NV]+self.live[vi.nor.NV:])
        vi.transaction(link,self.out/'verify',self.stock,link.live,'verify')
        vi.transaction(link,self.out/'restore',self.stock,self.live,'restore')
        self.assertEqual(link.live,self.live)
        self.assertEqual(link.writes,2)

    def test_unstable_wrong_or_torn(self):
        for n,link in enumerate((Link(self.live,2),Link(self.image),Link(self.live,3))):
            with self.assertRaises((ValueError,RuntimeError)):
                vi.transaction(link,self.out.with_name(str(n)),self.stock,self.image,'install')
            self.assertEqual(link.writes,int(n==2))


if __name__=='__main__':
    unittest.main()
