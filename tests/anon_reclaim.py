"""Test SYS_ALLOC_PAGE reserve/reclaim under pressure on a real ARM guest.
Disposable FAT16 in TMPDIR. No network, attached device or persistent card.
Run from repo root with PIOS_ARM_BUILD.
"""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

from proc import compile_user

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


DONOR = r"""
void _start(void) {
    volatile uint32_t *p[6];
    for (unsigned j=0; j<6; j++) {
        int va=svc3(61,0,0,0);
        if (va<0) sys_exit(90);
        p[j]=(volatile uint32_t *)(uintptr_t)va;
        for (unsigned i=0;i<1024;i++) p[j][i]=0x22220000u+j*9+i%8;
    }
    svc3(53,2000,0,0);
    for (unsigned j=0;j<6;j++)
        for (unsigned i=0;i<1024;i++)
            if (p[j][i]!=0x22220000u+j*9+i%8) sys_exit(91);
    sys_exit(0);
}
"""
REQUESTER = r"""
void _start(void) {
    volatile uint32_t *p[6];
    unsigned j=0;
    for (;j<6;j++) {
        int va=svc3(61,0,0,0);
        if (va==-12) break;
        if (va<0) sys_exit(92);
        p[j]=(volatile uint32_t *)(uintptr_t)va;
        for (unsigned i=0;i<1024;i++) {
            if (p[j][i]) sys_exit(93);
            p[j][i]=0x33330000u+j+i;
        }
    }
    svc3(53,1000,0,0); /* Observe free/resident counters while still alive. */
    for (unsigned k=0;k<j;k++)
        for (unsigned i=0;i<1024;i++)
            if (p[k][i]!=0x33330000u+k+i) sys_exit(94);
    sys_exit((int)j);
}
"""
OFF = r"""void _start(void) { sys_exit(svc3(39,2,0,0) != 0); }"""


class AnonymousReclaim(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.probes = tuple(compile_user(source) for source in (DONOR, REQUESTER, OFF))

    def pressure(self, tier=None, donor=False, reserve=8):
        # All mapped/process frames belong to guest code; only MMIO and storage backing
        # are simulated. Temporary held frames produce exact pressure deterministically.
        with tempfile.TemporaryDirectory() as folder:
            card = Path(folder) / "sd.img"
            subprocess.run(["mkfs.fat","-C","-F","16",str(card),"16384"],
                           check=True, capture_output=True)
            v = Vita(card, build=os.environ.get("PIOS_ARM_BUILD", "build"),
                     block_clock=True, native_clock=False, legacy_session=False)
            self.addCleanup(v.close)
            v.irq_every = 0
            mem = v.call("malloc", 8192)
            def put32(name, n):
                v.cpu.mem_write(v.addr[name], struct.pack("<I", n))
            def spawn(probe):
                blob, entry = self.probes[probe]
                self.assertLess(len(blob),8192)
                v.cpu.mem_write(mem, blob)
                pid = v.call("proc_create_user", mem, len(blob), 1, entry)
                self.assertLess(pid, 0x80000000)
                self.assertGreater(pid, 0)
                return pid
            def wait(pid):
                self.assertEqual(v.call("proc_wait", pid, mem), pid)
                return struct.unpack("<I", v.cpu.mem_read(mem,4))[0]
            if tier == "sd":
                v.cpu.mem_write(mem,b"/sd/PGTEST.SWP\0")
                self.assertEqual(v.call("swap_enable_sd",mem,128),0)
            elif tier == "ram":
                self.assertEqual(v.call("swap_enable_ram",128),0)
            elif tier == "full":
                # One 4 KiB slot: subsequent requests must stop, not spend reserve.
                v.cpu.mem_write(mem,b"/sd/PGTEST.SWP\0")
                self.assertEqual(v.call("swap_enable_sd",mem,4),0)
            put32("uptime_ms",0)
            baseline = v.call("page_free_count")
            if donor:
                d = spawn(0)
                v.call("proc_run")
            c = spawn(1)
            held = []
            while v.call("page_free_count") > reserve:
                pa = v.call("page_alloc")
                self.assertNotEqual(pa,0)
                held.append(pa)
            self.assertEqual(v.call("page_free_count"),reserve)
            v.call("proc_run")
            self.assertEqual(v.call("page_free_count"),reserve)
            v.call("swap_stats",mem)
            stats = struct.unpack("<5I",v.cpu.mem_read(mem,20))
            expected = (1 if tier == "full" else 6) if tier and donor else 0
            self.assertEqual(stats[0]+stats[3],4*expected)
            if tier == "ram": self.assertEqual(stats[3],0)
            if tier in ("sd","full"): self.assertEqual(stats[0],0)
            for pa in held:
                v.call("page_free",pa)
            put32("uptime_ms",1000)
            v.call("proc_run")
            self.assertEqual(wait(c),expected)
            if tier:
                # Explicit swapoff pages the donor back in, exercising stored payload
                # and slot lifecycle independent of Unicorn CP15 abort syndrome support.
                off = spawn(2)
                v.call("proc_run")
                self.assertEqual(wait(off),0)
                v.call("swap_stats",mem)
                self.assertEqual(struct.unpack("<5I",v.cpu.mem_read(mem,20)),(0,0,0,0,0))
            if donor:
                put32("uptime_ms",2000)
                v.call("proc_run")
                self.assertEqual(wait(d),0)
            self.assertEqual(v.call("page_free_count"),baseline)
            if tier in ("sd","full"):
                result=subprocess.run(["fsck.fat","-n",str(card)],capture_output=True)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            print(f"tier={tier or 'none'} donor={donor} reserve={reserve} "
                  f"granted={expected} swap_KiB={stats[0]+stats[3]} "
                  f"free={baseline}->{reserve}->{baseline}",flush=True)

    def test_refault_second_chance(self):
        # The last anonymous page is the first swap candidate. Touch it
        # between two allocations while an older anonymous page stays idle.
        donor = compile_user(r"""
        void _start(void) {
            volatile unsigned *cold=(void *)svc3(61,0,0,0);
            volatile unsigned *hot=(void *)svc3(61,0,0,0);
            *cold=7; *hot=42;
            for(int i=0;i<2;i++){
                svc3(53,200,0,0);
                if(*hot!=42)sys_exit(91);
            }
            sys_exit(0);
        }""")
        requester = compile_user(r"""
        void _start(void) {
            if(svc3(61,0,0,0)<0)sys_exit(92);
            svc3(53,300,0,0);
            if(svc3(61,0,0,0)<0)sys_exit(93);
            svc3(53,300,0,0);
            sys_exit(0);
        }""")
        v = Vita(build=os.environ.get("PIOS_ARM_BUILD","build"),
                 block_clock=True, native_clock=False, legacy_session=False)
        self.addCleanup(v.close)
        v.irq_every = 0
        mem = v.call("malloc",8192)
        self.assertEqual(v.call("swap_enable_ram",128),0)
        def run(ms):
            v.cpu.mem_write(v.addr["uptime_ms"],struct.pack("<I",ms))
            v.call("proc_run")
        def spawn(probe):
            blob, entry = probe
            v.cpu.mem_write(mem,blob)
            pid = v.call("proc_create_user",mem,len(blob),1,entry)
            self.assertTrue(0 < pid < 0x80000000)
            return pid
        d = spawn(donor)
        run(0)
        c = spawn(requester)
        held = []
        while v.call("page_free_count") > 8:
            held.append(v.call("page_alloc"))
        run(0)
        run(200)
        self.assertGreater(v.df,0)
        faults = v.df
        run(300)
        run(400)
        self.assertEqual(v.df,faults)
        for pa in held: v.call("page_free",pa)
        run(600)
        for pid in (d,c):
            self.assertEqual(v.call("proc_wait",pid,mem),pid)
            self.assertEqual(struct.unpack("<I",v.cpu.mem_read(mem,4))[0],0)

    def test_oom_fault_retry(self):
        # A full SD swap and a fully occupied frame pool leave no victim
        # for ordinary eviction. Wake the swapped process to fault it back in.
        with tempfile.TemporaryDirectory() as folder:
            card = Path(folder) / "sd.img"
            subprocess.run(["mkfs.fat","-C","-F","16",str(card),"16384"],
                           check=True, capture_output=True)
            v = Vita(card, build=os.environ.get("PIOS_ARM_BUILD", "build"),
                     block_clock=True, native_clock=False, legacy_session=False)
            self.addCleanup(v.close)
            v.irq_every = 0
            mem = v.call("malloc",8192)
            v.cpu.mem_write(mem,b"/sd/OOM.SWP\0")
            self.assertEqual(v.call("swap_enable_sd",mem,24),0)
            baseline = v.call("page_free_count")
            def spawn(probe):
                blob, entry = self.probes[probe]
                v.cpu.mem_write(mem,blob)
                pid = v.call("proc_create_user",mem,len(blob),1,entry)
                self.assertTrue(0 < pid < 0x80000000)
                return pid
            donor = spawn(0)
            v.call("proc_run")
            v.cpu.mem_write(v.addr["uptime_ms"],struct.pack("<I",1500))
            requester = spawn(1)
            held = []
            while v.call("page_free_count") > 8:
                held.append(v.call("page_alloc"))
            v.call("proc_run")
            v.call("swap_stats",mem)
            self.assertEqual(struct.unpack("<5I", v.cpu.mem_read(mem,20))[3],24)
            while v.call("page_free_count"):
                held.append(v.call("page_alloc"))
            # Wake only the donor, keeping the requester asleep.
            v.cpu.mem_write(v.addr["uptime_ms"],struct.pack("<I",2000))
            v.call("proc_run")
            for pid, expected in ((donor,0),(requester,137)):
                self.assertEqual(v.call("proc_wait",pid,mem),pid)
                self.assertEqual(struct.unpack("<I",v.cpu.mem_read(mem,4))[0],expected)
            self.assertGreater(v.df,0)
            for pa in held: v.call("page_free",pa)
            self.assertEqual(v.call("page_free_count"),baseline)

    def test_no_swap(self): self.pressure(donor=True)
    def test_no_eligible_victim(self): self.pressure("ram")
    def test_ram_reclaim(self): self.pressure("ram",True)
    def test_sd_reclaim(self): self.pressure("sd",True)
    def test_full_swap_preserves_reserve(self): self.pressure("full",True)
    def test_below_reserve_never_worsens(self): self.pressure("sd",True,5)

if __name__ == "__main__":
    unittest.main()
