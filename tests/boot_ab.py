import sys
import subprocess
import io
import tempfile
import unittest
import struct
from pathlib import Path
from unittest.mock import patch

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_INTR
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R7, UC_ARM_REG_R3, UC_ARM_REG_LR, UC_ARM_REG_SP,
                               UC_ARM_REG_PC)
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import boot_ab as ab
import nor_v2
import boot


def arm_choose(a, b, key):
    elf = Path("build/ab-arm.elf").read_bytes()
    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    cpu.mem_map(0x10000, 0x300000)
    entry, phoff = struct.unpack_from("<II", elf, 24)
    stride, count = struct.unpack_from("<HH", elf, 42)
    for i in range(count):
        kind, offset, addr, _, size = struct.unpack_from("<5I", elf, phoff+i*stride)
        if kind == 1:
            cpu.mem_write(addr, elf[offset:offset+size])
    cpu.mem_write(0x100000, a)
    cpu.mem_write(0x200000, b)
    cpu.mem_write(0x40000, key)
    cpu.mem_write(0x80000, bytes(4))
    for reg, val in ((UC_ARM_REG_R0, 0x100000), (UC_ARM_REG_R1, 0x200000),
                     (UC_ARM_REG_R2, ab.SIZE), (UC_ARM_REG_R3, 0x40000),
                     (UC_ARM_REG_SP, 0x80000), (UC_ARM_REG_LR, 0x90000)):
        cpu.reg_write(reg, val)
    cpu.emu_start(entry, 0x90000, timeout=15000000)
    assert cpu.reg_read(UC_ARM_REG_PC) == 0x90000
    return cpu.reg_read(UC_ARM_REG_R0)


class BootTest(unittest.TestCase):
    def test_public_epoch(self):
        encode = nor_v2.public_release_id
        self.assertEqual(encode("1.0.0"), 0xc0010000)
        ids = [ab.release_id("12.5.0")] + [encode(v) for v in
               ("1.0.0", "1.0.1", "1.0.255", "1.1.0", "2.0.0", "16383.0.0")]
        self.assertEqual(ids, sorted(set(ids)))
        for bad in ("0.0.0", "1", "01.0.0", "1.256.0", "1.0.256", "16384.0.0"):
            with self.assertRaises(ValueError):
                encode(bad)

    def test_component_order(self):
        versions = ["11", "12.0.0", "12.0.1", "12.0.10", "12.1.0", "13.0.0"]
        ids = [ab.release_id(x) for x in versions]
        self.assertEqual(ids, sorted(set(ids)))
        self.assertEqual(ids[:3], [11, 12, 0x800c0001])
        for malformed in ("11.1.0", "12.0.256", "12.00.1", "12.0", "0", "32768.0.0"):
            with self.assertRaises(ValueError):
                ab.release_id(malformed)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.seed = bytes(range(32))
        self.key = ab.keys(self.seed)[1]
        self.slots = ab.Slots(self.root, self.key)
        self.a = ab.sign(b"stable", 1, self.seed)
        self.b = ab.sign(b"trial", 2, self.seed)
        self.slots.install(self.a, True)

    def test_mapped_flash(self):
        import ctypes as c
        u, p = c.c_uint32, c.c_void_p
        erase = c.CFUNCTYPE(c.c_int, u)
        program = c.CFUNCTYPE(c.c_int, u, u, p, u)

        class Device(c.Structure):
            _fields_ = [('slots', p*2), ('key', c.c_char_p), ('cap', u),
                        ('erase', erase), ('program', program)]

        stable = self.slots.read(0)
        banks = [c.create_string_buffer(stable), c.create_string_buffer(ab.EMPTY)]
        addresses = (p*2)(*map(c.addressof, banks))
        fail = None

        @erase
        def clear(i):
            c.memset(addresses[i], 255, ab.SIZE)
            return 0

        @program
        def write(i, off, src, n):
            if i != 1 or off+n > ab.SIZE:
                return -1
            c.memmove(addresses[i]+off, src, n//2 if off == fail else n)
            return -1 if off == fail else 0

        d = c.byref(Device(addresses, self.key, ab.SIZE, clear, write))
        lib = self.slots.lib
        ram, version = c.create_string_buffer(32), u()

        def load():
            return lib.ab_load(d, ram, len(ram), c.byref(version))

        # Exercise the entire slot and every page boundary. A different
        # second read must never publish an unauthenticated bundle.
        source = ab.sign(b"x" * (ab.END - ab.START), 2, self.seed)
        read_at = c.CFUNCTYPE(c.c_int, p, u, p, u)
        for fault in ("missing", "corrupt", "changed", "interrupted", None):
            clear(1)
            c.memset(addresses[1], 0x77, 1)
            reads = []
            passes = 0

            @read_at
            def read(_, offset, dst, n):
                nonlocal passes
                if offset == ab.START:
                    passes += 1
                reads.append(n)
                if (fault == "missing" and offset > 1024 or
                        fault == "interrupted" and passes == 2 and offset > 1024):
                    return -1
                c.memmove(dst, source[offset:offset+n], n)
                if offset == ab.START and (fault == "corrupt" or
                        fault == "changed" and passes == 2):
                    c.memset(dst, 0, 1)
                return 0

            result = lib.ab_install_stream(d, read, None, len(source))
            self.assertEqual(result, -1 if fault else 1)
            self.assertLessEqual(max(reads), ab.PAGE)
            if fault in ("missing", "corrupt"):
                self.assertEqual(banks[1][0], b"w")
            self.assertEqual(lib.ab_choose(stable, banks[1], ab.SIZE, self.key, 0),
                             0 if fault else 1)
            self.assertEqual(banks[0].raw[:ab.SIZE], stable)

        for fail in (0, ab.END, ab.END+ab.PAGE, ab.END+2*ab.PAGE, None):
            clear(1)
            rc = lib.ab_install(d, self.b, len(self.b))
            if fail in (0, ab.END):
                self.assertEqual(rc, -1)
            else:
                self.assertEqual(rc, 1)
            selected = load()
            if selected == 1:
                self.assertEqual((ram.raw[:5], version.value), (b'trial', 2))
                self.assertEqual(load(), 0)
                self.assertEqual(ram.value, b'stable')
            else:
                self.assertIsNotNone(fail)
                self.assertEqual(selected, 0)
            self.assertEqual(banks[0].raw[:ab.SIZE], stable)

        for fail in (ab.END+2*ab.PAGE, None):
            clear(1)
            self.assertEqual(lib.ab_install(d, self.b, len(self.b)), 1)
            self.assertEqual(load(), 1)
            self.assertEqual(lib.ab_confirm(d, 1, 99), -1)
            self.assertEqual(lib.ab_confirm(d, 1, 2), -1 if fail else 0)
            self.assertEqual(load(), 0 if fail else 1)


    def test_trial_and_rollback(self):
        s = self.slots
        s.install(self.b)
        with self.assertRaises(ValueError):
            s.install(self.b)
        def crash(data):
            self.assertEqual(data, b"trial")
            self.assertEqual(s.choose()[0], 0)
            raise SystemExit(75)
        with self.assertRaises(SystemExit):
            s.boot(crash)
        reboot = ab.Slots(self.root, self.key)
        reboot.boot(lambda data: self.assertEqual(data, b"stable"))
        reboot.install(self.b)
        reboot.boot(lambda data: self.assertEqual(data, b"trial"))
        self.assertEqual(s.choose(True)[0], 1)
        with self.assertRaises(ValueError):
            s.install(self.a)
        s.install(ab.sign(b"third", 3, self.seed))
        self.assertEqual(s.choose()[0], 0)
        self.assertEqual(s.choose(True)[0], 1)

    def test_invalid(self):
        s = self.slots
        for i in (0, 8, 12, 16, 48, 112):
            data = bytearray(self.b)
            data[i] ^= 1
            with self.assertRaises(ValueError):
                s.install(bytes(data))
        for data in (self.b[:-1], self.b+b"x", ab.sign(b"x", 3, bytes(32))):
            with self.assertRaises(ValueError):
                s.install(data)
        self.assertFalse(s.paths[1].exists())
        s.paths[0].write_bytes(b"broken")
        with self.assertRaises(ValueError):
            s.boot(self.fail)

    def test_torn_markers_and_arm(self):
        s = self.slots
        s.install(self.b)
        a, b = s.read(0), s.read(1)
        self.assertEqual(arm_choose(a,b,self.key), 1)
        for phase in range(3):
            for n in (1, 256, 511):
                k = ab.END + phase*ab.PAGE+n
                torn = b[:ab.END] + bytes(k-ab.END) + ab.EMPTY[k:]
                self.assertEqual(s.lib.ab_choose(a,torn,ab.SIZE,self.key,0), 0)
        self.assertEqual(arm_choose(a,torn,self.key), 0)
        s.boot(lambda data: None)
        s.paths[1].write_bytes(b"bad"+s.read(1)[3:])
        self.assertEqual(s.choose()[0], 0)

    def test_arm_verifier(self):
        key = self.root/"pub"
        key.write_bytes(self.key)
        subprocess.run(["make", "ab-verifier", f"AB_PUBLIC={key}",
                        f"AB_OUT={self.root}"], check=True)
        elf = (self.root/"abverify.elf").read_bytes()
        data = ab.sign(bytes(range(256))*45, 4, self.seed)
        for blob, expected in ((data,0), (data[:-1]+b"x",1), (data[:-1],1)):
            source = io.BytesIO(blob)
            exits = []
            def syscall(cpu, number, _):
                self.assertEqual(number, 2)
                op = cpu.reg_read(UC_ARM_REG_R7)
                fd, ptr, size = [cpu.reg_read(r) for r in
                                 (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2)]
                if op == 9:
                    self.assertEqual(cpu.mem_read(fd,15), b"/sd/update.pab\0")
                    result = 3
                elif op == 19:
                    result = source.seek(ptr,size)
                elif op == 8:
                    buf = source.read(min(size,73))
                    if buf:
                        cpu.mem_write(ptr,buf)
                    result = len(buf)
                elif op in (10,4):
                    result = 0 if op == 10 else size
                elif op == 1:
                    exits.append(fd)
                    cpu.emu_stop()
                    return
                else:
                    self.fail(f"unexpected syscall {op}")
                cpu.reg_write(UC_ARM_REG_R0,result)

            cpu = Uc(UC_ARCH_ARM,UC_MODE_ARM)
            cpu.mem_map(0x400000,0x20000)
            entry, offset = struct.unpack_from("<II",elf,24)
            stride,count = struct.unpack_from("<HH",elf,42)
            for i in range(count):
                kind, pos, addr, _, length = struct.unpack_from("<5I",elf,offset+i*stride)
                if kind==1 and length:
                    cpu.mem_write(addr,elf[pos:pos+length])
            cpu.reg_write(UC_ARM_REG_SP,0x420000)
            cpu.hook_add(UC_HOOK_INTR,syscall)
            cpu.emu_start(entry,0,timeout=10000000)
            self.assertEqual(exits,[expected])

    def test_pan_staging(self):
        inbox = {}
        def transport(args, **kwargs):
            self.assertIn("-oStrictHostKeyChecking=yes",args)
            if args[0] == "sftp":
                op, src, dst = kwargs["input"].decode().split()
                if op == "put":
                    inbox[dst] = (Path(kwargs["cwd"])/src).read_bytes()
                else:
                    (Path(kwargs["cwd"])/dst).write_bytes(inbox[src])
            elif args[-1].startswith("mv "):
                _, src, dst = args[-1].split()
                inbox[dst] = inbox.pop(src)
            else:
                self.assertEqual(args[-1],"/sd/abverify")
        with patch.object(ab.subprocess,"run",side_effect=transport):
            ab.send_pan("vita",self.b)
            self.slots.install(ab.fetch_pan("vita"))
            self.assertEqual(self.slots.choose()[0],1)
            inbox["/sd/update.pab"] = self.b[:-1]
            with self.assertRaises(ValueError):
                self.slots.install(ab.fetch_pan("vita"))
            with self.assertRaises(ValueError):
                ab.fetch_pan("-oInvalid")

    def test_usb_dispatch(self):
        key = self.root/"pub"
        key.write_bytes(self.key)
        self.slots.install(self.b)
        with patch.object(boot,"USB_LOCK",self.root/"usb.lock"), \
             patch.object(sys,"argv",["boot","fp","--backup",".","--bin",".",
                                      "--connected","test","--ab",str(self.root),str(key)]), \
             patch.object(boot,"configure"), patch.object(boot,"boot_image") as run:
            with boot.usb_lock(), self.assertRaisesRegex(SystemExit,"another monitor"):
                boot.main()
            run.assert_not_called()
            self.assertEqual(self.slots.choose()[0],1)
            boot.main()
            self.assertEqual(run.call_args.args[1:], (b"trial",True))
        self.assertEqual(self.slots.choose(True)[0],1)


if __name__ == "__main__":
    unittest.main()
