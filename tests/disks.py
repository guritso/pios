"""Disposable FAT images only. Exercise the guest via its authenticated shell."""

import hashlib
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


def compile_elf(source):
    header = r"""
#include <stdint.h>
static inline int sys_write(int fd, const void *buf, uint32_t len) {
    register uint32_t r0 __asm__("r0") = (uint32_t)fd;
    register uint32_t r1 __asm__("r1") = (uint32_t)(uintptr_t)buf;
    register uint32_t r2 __asm__("r2") = len;
    register int r7 __asm__("r7") = 4;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (int)r0;
}
__attribute__((noreturn)) static void sys_exit(int code) {
    register uint32_t r0 __asm__("r0") = (uint32_t)code;
    register int r7 __asm__("r7") = 1;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7) : "memory");
    for (;;);
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "app.c"
        elf = Path(tmp) / "app.elf"
        src.write_text(header + source)
        subprocess.check_call(
            [
                "clang",
                "--target=arm-none-eabi",
                "-fuse-ld=lld",
                "-Oz",
                "-mthumb",
                "-march=armv5te",
                "-ffreestanding",
                "-nostdlib",
                "-fno-asynchronous-unwind-tables",
                "-fno-unwind-tables",
                "-Wl,-T,"
                + str(Path(__file__).resolve().parents[1] / "arch/arm/user.ld"),
                "-Wl,-z,max-page-size=4096",
                "-Wl,-e,_start",
                str(src),
                "-o",
                str(elf),
            ]
        )
        return elf.read_bytes()


class Disks(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "card.img"
        self.rom = Path("backup/leitura1.bin")
        self.hash = hashlib.sha256(self.rom.read_bytes()).digest()
        self.v = None

    def format_image(self, bits=32):
        subprocess.run(
            [
                "mkfs.fat",
                "-C",
                "-F",
                str(bits),
                self.path,
                str({12: 1440, 16: 16384, 32: 65536}[bits]),
            ],
            check=True,
            capture_output=True,
        )

    def boot(self, *, auto_tmp=False):
        if self.v:
            self.v.close()
        self.v = Vita(self.path, auto_tmp=auto_tmp)
        self.v.cpu.mem_write(self.v.addr["repo_source"], b"\0")
        self.cmd = self.v.command

    def test_large_tmp_directory_scans_in_background(self):
        self.format_image(16)
        with PyFatFS(str(self.path)) as fs:
            fs.makedir("/PIOS-TMP")
            fs.writebytes("/PIOS-TMP/OWNER.PIO", b"PiOS temporary volume v1\r\n")
            fs.makedir("/PIOS-TMP/T0000007")
            fs.writebytes("/PIOS-TMP/T0000007/KEEP", b"preserved")
            for i in range(1040):
                fs.create(f"/PIOS-TMP/F{i:07d}")
        self.boot(auto_tmp=True)
        self.assertIn("SD scan pending", self.cmd("mount"))
        self.assertEqual(self.cmd("echo alive"), "alive")
        self.assertEqual(self.cmd("umount /sd"), "EBUSY")
        for tick in range(90):
            self.v.call("schedule", (tick + 1) * 10)
        state = self.cmd("mount")
        self.assertNotIn("SD scan pending", state)
        self.assertIn("/sd/PIOS-TMP/T0000008", state)
        self.assertEqual(self.cmd("cat /sd/PIOS-TMP/T0000007/KEEP"), "preserved")

    def test_long_fat_name_is_streamed_without_alias(self):
        self.format_image(16)
        name = "file-" + "x" * 114 + ".txt"
        with PyFatFS(str(self.path)) as fs:
            fs.writebytes(name, b"data")
        self.boot()
        self.ok("mount /sd")
        reply = self.cmd("ls --all /sd")
        assert name in reply.splitlines(), reply

    def tearDown(self):
        if self.v:
            self.v.close()
        self.assertEqual(hashlib.sha256(self.rom.read_bytes()).digest(), self.hash)
        if self.path.exists():
            check = subprocess.run(
                ["fsck.fat", "-n", self.path],
                check=False,
                capture_output=True,
                text=True,
            )
            self.assertEqual(check.returncode, 0, check.stdout + check.stderr)

    def ok(self, *cmds):
        for cmd in cmds:
            self.assertEqual(self.cmd(cmd), "OK", cmd)

    def hold_tmp(self, path, flags=0):
        from proc import compile_user
        code, entry = compile_user(f"""
            void _start(void) {{
                if (sys_open("{path}", {flags}) < 0) sys_exit(2);
                int pipe[2];
                if (sys_pipe(pipe) < 0) sys_exit(3);
                char c;
                sys_read(pipe[0], &c, 1);
                sys_exit(4);
            }}
        """)
        at = self.v.call("malloc", len(code))
        self.v.cpu.mem_write(at, code)
        pid = self.v.call("proc_create_user", at, len(code), 1, entry)
        self.v.call("free", at)
        self.assertGreater(pid, 0)
        self.v.call("proc_run")
        return pid

    def release_tmp(self, pid):
        self.assertEqual(self.v.call("proc_kill", pid, 9), 0)
        self.v.call("proc_run")
        self.assertEqual(self.v.call("proc_wait", pid, self.v.buffer), pid)

    def test_tmp_sparse_fat12_without_card(self):
        self.boot(auto_tmp=True)
        self.assertEqual(self.v.call("ramdisk_bytes"), 0)
        self.ok("mount /tmp")
        self.assertIn("/tmp FAT12 (sparse RAM)", self.cmd("mount"))
        self.assertEqual(self.cmd("mount /tmp sd"), "ENODEV")
        self.assertEqual(self.v.call("ramdisk_bytes"), 0)
        for i in range(20):
            self.ok(f"write /tmp/a{i} content")
        used = self.v.call("ramdisk_bytes")
        self.assertTrue(8192 < used < 128 * 1024, used)
        for i in range(20):
            self.assertEqual(self.cmd(f"cat /tmp/a{i}"), "content")
            self.ok(f"rm /tmp/a{i}")
        self.assertLessEqual(self.v.call("ramdisk_bytes"), 8192)

    def test_tmp_sd_boot_reboot_and_active_descriptors(self):
        self.format_image(16)
        self.boot(auto_tmp=True)
        self.assertIn("/tmp FAT16 (/sd/PIOS-TMP/T0000000)", self.cmd("mount"))
        self.assertIn("/sd,/tmp", self.cmd("lsblk"))
        self.assertEqual(self.v.call("ramdisk_bytes"), 0)
        self.ok("mkdir /tmp/work", "write /tmp/work/log old", "write /sd/keep saved")
        self.assertEqual(self.cmd("cat /sd/PIOS-TMP/T0000000/work/log"), "old")
        self.assertEqual(self.cmd("mv /sd/keep /tmp"), "EXDEV: use cp")
        self.assertEqual(self.cmd("cat /sd/keep"), "saved")
        for command in ("mkdir /tmp", "rmdir /tmp", "rm /tmp", "mv /tmp /sd/renamed",
                        "touch /tmp", "write /tmp x", "umount /sd"):
            self.assertEqual(self.cmd(command), "EBUSY", command)
        self.assertIn(self.cmd("mv /sd/pios-tmp /sd/active"), ("EAGAIN", "EBUSY"))
        pid = self.hold_tmp("/tmp/work/log")
        self.assertEqual(self.cmd("umount /tmp"), "EBUSY")
        self.release_tmp(pid)
        self.ok("umount /tmp", "mount /tmp")
        self.assertIn("/tmp FAT12 (sparse RAM)", self.cmd("mount"))
        self.assertEqual(self.cmd("ls /tmp"), "..")
        pid = self.hold_tmp("/tmp", 64)
        self.assertEqual(self.cmd("mount /tmp sd"), "EBUSY")
        self.release_tmp(pid)
        self.ok("write /tmp/ram retained")
        self.assertEqual(self.cmd("mount /tmp sd"), "EBUSY")
        self.assertEqual(self.cmd("cat /tmp/ram"), "retained")
        self.ok("rm /tmp/ram", "mount /tmp sd")
        self.assertEqual(self.v.call("ramdisk_bytes"), 0)
        self.assertIn("/sd/PIOS-TMP/T0000001", self.cmd("mount"))
        self.assertEqual(self.cmd("cat /sd/PIOS-TMP/T0000000/work/log"), "old")
        self.boot(auto_tmp=True)
        self.assertIn("/sd/PIOS-TMP/T0000002", self.cmd("mount"))
        self.assertEqual(self.cmd("ls /tmp"), "..")
        self.assertEqual(self.cmd("cat /sd/PIOS-TMP/T0000000/work/log"), "old")
        self.ok("umount /tmp", "umount /sd")

    def test_pkg_sd_remove_with_reader(self):
        from packages import packet_stream

        self.format_image(16)
        self.boot(auto_tmp=True)
        ticket = self.cmd("pkg -S hello").split()[1]
        self.assertEqual(self.cmd("@pkgpoll"), f"{ticket} pkg:install:hello")
        for frame in packet_stream(ticket, Path("build/hello.elf").read_bytes()):
            self.assertEqual(self.cmd(frame), "OK")
        self.assertEqual(self.cmd("@wait " + ticket), "done\ninstalled /bin/hello 1.0.0")
        self.assertEqual(self.cmd("pkg -Q hello"), "hello 1.0.0")
        reader = self.hold_tmp("/bin/hello")
        self.assertEqual(self.cmd("pkg -R hello"), "removed hello")
        self.assertEqual(self.cmd("run /bin/hello"), "ENOENT")
        self.assertIn("P0000001", self.cmd("ls /tmp"))
        self.assertEqual(self.cmd("umount /tmp"), "EBUSY")
        self.release_tmp(reader)
        self.assertNotIn("P0000001", self.cmd("ls /tmp"))
        self.ok("umount /tmp", "umount /sd")

    def test_pkg_sd_generations_and_session_detach(self):
        from packages import packet_stream

        # Exercise SD-backed generations and six-digit text offsets.
        image = Path("build/hello.elf").read_bytes().ljust(100001, bytes(1))
        updated = image.replace(b"Hello from", b"Ready from")
        self.assertNotEqual(image, updated)
        self.format_image(16)
        self.boot(auto_tmp=True)

        def send(action, data, result):
            ticket = self.cmd(f"pkg {action} hello").split()[1]
            self.assertEqual(self.cmd("@pkgpoll"), f"{ticket} pkg:{action}:hello")
            frames = iter(packet_stream(ticket, data))
            self.assertEqual(self.cmd(next(frames)), "OK")
            for frame in frames:
                response = self.cmd(frame)
            self.assertEqual(response, "OK" if result.startswith(("installed", "updated")) else result)
            self.assertEqual(self.cmd("@wait " + ticket), "done\n" + result)

        send("install", image, "installed /bin/hello 1.0.0")
        self.assertEqual(self.cmd("run /bin/hello"), "Hello from /bin/hello!\nexit 0")
        reader = self.hold_tmp("/bin/hello")
        addr = self.v.buffer
        self.v.cpu.mem_write(addr, b"/bin/hello" + bytes(1))
        old = self.v.call("bin_lookup", addr)
        self.assertNotEqual(old, 0)

        send("update", b"X" * 80, "EINVAL")
        self.assertEqual(self.cmd("run /bin/hello"), "Hello from /bin/hello!\nexit 0")
        send("update", updated, "updated /bin/hello 1.0.0 -> 1.0.0")
        self.assertEqual(self.cmd("run /bin/hello"), "Ready from /bin/hello!\nexit 0")
        self.assertEqual(self.cmd("umount /tmp"), "EBUSY")
        offset = image.index(b"Hello from")
        self.assertEqual(self.v.call("bin_read", old, offset, addr + 32, 10), 0)
        self.assertEqual(bytes(self.v.cpu.mem_read(addr + 32, 10)), b"Hello from")
        self.release_tmp(reader)
        self.assertNotIn("P0000001", self.cmd("ls /tmp"))
        # A pathname is not proof of integrity. Even the same-generation
        # pathname must fail closed if the backing file is truncated.
        name = "P0000003"
        self.assertIn(name, self.cmd("ls /tmp"))
        self.ok(f"write /tmp/{name} corrupt")
        self.assertEqual(self.cmd("run /bin/hello"), "EIO")
        self.ok("umount /tmp", "mount /tmp sd")
        self.assertEqual(self.cmd("run /bin/hello"), "ENOENT")
        self.assertEqual(self.cmd("pkg version"), "pkg 1.0.0")
        self.boot(auto_tmp=True)
        self.assertEqual(self.cmd("run /bin/hello"), "ENOENT")

    def test_tmp_foreign_directory_is_never_adopted(self):
        self.format_image(16)
        self.boot()
        self.ok("mkdir /sd/PIOS-TMP", "write /sd/PIOS-TMP/user original", "umount /sd")
        before = self.path.read_bytes()
        self.boot(auto_tmp=True)
        self.ok("mount /tmp")
        self.assertIn("/tmp FAT12 (sparse RAM)", self.cmd("mount"))
        self.assertEqual(self.cmd("mount /tmp sd"), "EEXIST")
        self.assertEqual(self.cmd("cat /sd/PIOS-TMP/user"), "original")
        self.assertEqual(self.path.read_bytes(), before)

    def test_tmp_rejects_conflicting_fat_at_boot(self):
        self.format_image(16)
        good = self.path.read_bytes()
        bpb = good[:512]
        reserved = struct.unpack_from("<H", bpb, 14)[0]
        fatsz = struct.unpack_from("<H", bpb, 22)[0]
        with self.path.open("r+b") as f:
            f.seek((reserved + fatsz) * 512 + 16)
            f.write(b"\x12\x34")
        corrupt = self.path.read_bytes()
        try:
            self.boot(auto_tmp=True)
            self.ok("mount /tmp", "write /tmp/local worked")
            self.assertIn("/tmp FAT12 (sparse RAM)", self.cmd("mount"))
            self.assertEqual(self.cmd("cat /tmp/local"), "worked")
            self.assertEqual(self.cmd("mount /tmp sd"), "EBUSY")
            self.ok("rm /tmp/local")
            self.assertEqual(self.cmd("mount /tmp sd"), "EIO")
            self.assertIn("FAT copies differ", self.cmd("dmesg"))
            self.assertEqual(self.path.read_bytes(), corrupt)
        finally:
            if self.v:
                self.v.close()
            self.path.write_bytes(good)

    def test_swap_command_and_real_arm_reclaim(self):
        self.format_image(16)
        self.boot()
        offset = self.v.call("malloc", 4)
        rows = self.v.call("malloc", 6 * 26)
        def lcd_swap():
            self.v.cpu.mem_write(offset, bytes(4))
            self.v.call("proc_top_page", offset, rows, 6, 26)
            data = bytes(self.v.cpu.mem_read(rows, 6 * 26))
            lines = [data[i:i + 26].split(bytes(1))[0].decode("ascii")
                     for i in range(0, len(data), 26)]
            self.assertEqual(sum(line.startswith("RAM ") for line in lines), 1)
            self.assertRegex(lines[2], r"^RAM [0-9]+T [0-9]+U [0-9]+A KiB$")
            return [line for line in lines if line.startswith(("VRAM ", "Swap SD "))]

        self.assertEqual(lcd_swap(), [])
        self.assertEqual(self.cmd("swapon status"), "swap 0 0 0 0 0")
        self.assertEqual(self.cmd("swapon --show"), "No active swap")
        self.assertIn("swapon ram SIZE", self.cmd("swapon"))
        self.assertEqual(self.cmd("swapon /tmp/BAD.SWP 8M"), "EINVAL")
        self.assertEqual(self.cmd("swapon ram 513K"), "EINVAL")
        self.assertEqual(self.cmd("swapon /sd/TEST.SWP 8mb"), "Swap SD enabled")
        self.assertEqual(self.cmd("swapon /sd/TEST.SWP 8MiB"), "Swap SD enabled")
        self.assertEqual(self.cmd("swapon --show"), "/sd/TEST.SWP 0/8192 KiB")
        self.assertEqual(lcd_swap(), ["Swap SD 0/8192 KiB"])
        self.assertEqual(self.cmd("swapon ram 128K"), "Swap RAM enabled")
        self.assertEqual(self.cmd("swapon --show"), "RAM 0/128 KiB\n/sd/TEST.SWP 0/8192 KiB")
        self.assertRegex(self.cmd("top"), r"swap 0 0 128 0 8192")
        self.assertEqual(lcd_swap(), ["VRAM 0/128 KiB", "Swap SD 0/8192 KiB"])
        self.assertEqual(self.cmd("umount /sd"), "EBUSY")
        buf = self.v.call("malloc", 8192)
        payload = hashlib.shake_256(b"PiOS swap card round trip").digest(4096)
        self.v.cpu.mem_write(buf, payload)
        slot = self.v.call("swap_store", buf)
        self.assertNotEqual(slot, 0)
        self.assertRegex(self.cmd("top"), r"swap 0 0 128 4 8192")
        self.assertEqual(lcd_swap(), ["VRAM 0/128 KiB", "Swap SD 4/8192 KiB"])
        self.assertEqual(self.v.call("swap_load", slot, buf + 4096), 0)
        self.assertEqual(bytes(self.v.cpu.mem_read(buf + 4096, 4096)), payload)
        self.v.call("swap_drop", slot)
        self.v.call("free", buf)
        # Real page frames from the compiled ARM kernel, not synthetic top
        # numbers. Hold free frames until an ordinary spawn must reclaim.
        from proc import compile_user
        code, entry = compile_user(r"""
            __attribute__((naked)) void _start(void) {
                /* A stackless syscall: its user buffer is in the evicted
                 * stack page, restored by the kernel before reading it. */
                __asm__ volatile(
                    "movs r0, #1\n"
                    "ldr r1, =0x004ffffc\n"
                    "movs r2, #4\n"
                    "movs r7, #4\n"
                    "svc #0\n"
                    "cmp r0, #4\n"
                    "bne 1f\n"
                    "movs r0, #37\n"
                    "b 2f\n"
                    "1: movs r0, #1\n"
                    "2: movs r7, #1\n"
                    "svc #0\n"
                    "b .\n");
            }
        """)
        data_code, data_entry = compile_user(r"""
            __attribute__((naked)) void _start(void) {
                __asm__ volatile(
                    "ldr r1, =0x004ffffc\n"
                    "movs r0, #37\n"
                    "str r0, [r1]\n"
                    "ldr r0, [r1]\n"
                    "movs r7, #1\n"
                    "svc #0\n"
                    "b .\n");
            }
        """)
        def spawn(blob, ep, stack_pages=1):
            src = self.v.call("malloc", len(blob))
            self.v.cpu.mem_write(src, blob)
            pid = self.v.call("proc_create_user", src, len(blob), stack_pages, ep)
            self.assertGreater(pid, 0)
            return pid

        # Unicorn raises the real exception on page-table misses, but for
        # these Unicorn ARM926 aborts it leaves CP15 syndrome/address zero.
        # Reconstruct only verified small-page misses at the expected byte
        # access and from the instruction address, never fake the paging.
        import struct
        from unicorn import UC_HOOK_CODE
        from unicorn.arm_const import UC_ARM_REG_R0
        faults = []
        def arm_abort_syndrome(cpu, address, size, unused):
            frame = cpu.reg_read(UC_ARM_REG_R0)
            words = struct.unpack("<20I", bytes(cpu.mem_read(frame, 80)))
            pc, psr, kind, fsr, _ = words[15:20]
            if (psr & 31) != 16 or kind not in (2, 3) or (fsr & 15):
                return
            def readword(addr):
                return int.from_bytes(cpu.mem_read(addr, 4), "little")
            coarse = readword(0x143fc000 + 16)
            if (coarse & 3) != 1 or not 0x00400000 <= pc < 0x00800000:
                return
            def pte(va):
                section = readword(0x143fc000 + (va >> 20)*4)
                if section & 3 != 1: return 0
                return readword((section & ~1023) + ((va >> 12) & 255) * 4)
            va = pc
            if kind == 2:
                pa = pte(pc) & ~4095
                insn = int.from_bytes(cpu.mem_read(pa + (pc & 4095), 2), "little")
                rn = words[(insn >> 3) & 7]
                if insn & 0xf000 == 0x5000:  # Thumb register-offset load/store.
                    va = rn + words[(insn >> 6) & 7]
                elif insn & 0xe000 == 0x6000:  # Thumb word/byte immediate.
                    va = rn + (((insn >> 6) & 31) << (0 if insn & 0x1000 else 2))
                elif insn & 0xf000 == 0x8000:  # Thumb halfword immediate.
                    va = rn + (((insn >> 6) & 31) << 1)
                elif insn & 0xf000 == 0x9000:  # Thumb SP-relative load/store.
                    va = words[13] + ((insn & 255) << 2)
                else:
                    return
            if not 0x00400000 <= va < 0x00800000 or pte(va):
                return
            cpu.mem_write(frame + 72, struct.pack("<II", fsr | 7, va))
            faults.append(kind)
        trap = self.v.addr["trap_dispatch"]
        self.v.cpu.hook_add(UC_HOOK_CODE, arm_abort_syndrome, None, trap, trap)
        a = spawn(data_code, data_entry)
        held = []
        while self.v.call("page_free_count") > 8:
            pa = self.v.call("page_alloc")
            self.assertNotEqual(pa, 0)
            held.append(pa)
        # Reclaim blocked shell pages first, then the ready probe's stack.
        # The shell now spans two executable pages plus data and stack.
        b = spawn(code, entry, stack_pages=5)
        info = self.v.call("malloc", 20)
        self.v.call("swap_stats", info)
        slots = int.from_bytes(self.v.cpu.mem_read(info, 4), "little")
        self.assertGreater(slots, 0)
        for pa in held:
            self.v.call("page_free", pa)
        for _ in range(4):
            self.v.call("proc_run")
        for pid in (a, b):
            self.assertEqual(self.v.call("proc_wait", pid, info), pid)
            self.assertEqual(int.from_bytes(self.v.cpu.mem_read(info, 4), "little"), 37)
        self.assertIn(2, faults)
        self.assertEqual(self.cmd("swapoff"), "Swap disabled")
        self.assertIn(3, faults)
        self.assertEqual(lcd_swap(), [])
        self.assertRegex(self.cmd("top"), r"swap 0 0 0 0 0")
        self.assertEqual(self.cmd("umount /sd"), "OK")

    def test_disk_report(self):
        self.format_image()
        self.boot()
        before = self.path.read_bytes()
        self.assertIn("mmcblk0 64M -", self.cmd("lsblk"))
        self.assertTrue(self.cmd("df -h").startswith("SD scan "))
        self.v.call("schedule", 40)
        self.assertEqual(self.cmd("tty"), "remote")
        self.assertTrue(self.cmd("df").startswith("SD scan "))
        self.ok("umount /sd")
        self.assertTrue(self.cmd("df").startswith("SD scan 0/"))
        for i in range(2, 80):
            self.v.call("schedule", i * 40)
        human = self.cmd("df -h")
        self.assertIn("/internal 60K 30K 30K", human)
        self.assertIn("/stock 60K 30K 30K", human)
        self.assertIn("mmcblk0 64M /sd", self.cmd("lsblk"))
        self.assertEqual(self.cmd("df -x"), "EINVAL")
        self.assertEqual(self.cmd("lsblk -x"), "EINVAL")
        self.assertEqual(before, self.path.read_bytes())

        def counts():
            rows = self.cmd("df").splitlines()
            row = next(r for r in rows if r.startswith("/sd "))
            total, used, free = map(int, row.split()[1:])
            self.assertEqual(total, used + free)
            return used, free

        used, free = counts()
        self.ok("write /sd/space a")
        self.assertEqual(counts(), (used + 1, free - 1))
        self.ok("rm /sd/space")
        self.assertEqual(counts(), (used, free))

    def test_reopen_and_directories(self):
        self.format_image()
        self.boot()
        self.ok(
            "mkdir /sd/notes",
            "cd /sd/notes",
            'write "long file.txt" PiOS',
            'cp "long file.txt" b',
            "mv b ../a",
        )
        self.assertEqual(self.cmd("cp ../a ../a"), "EEXIST")
        self.assertEqual(self.cmd("mv ../a /tmp/a"), "EXDEV: use cp")
        self.assertEqual(self.cmd("rmdir /sd/notes"), "ENOTEMPTY")
        self.assertEqual(self.cmd("rm /sd/notes"), "EISDIR")
        self.ok("mkdir sub", "cd /sd")
        self.assertEqual(self.cmd("mv notes NOTES/sub/nested"), "EINVAL")
        self.ok("mv notes renamed", "umount /sd")
        self.boot()
        self.assertEqual(self.cmd('cat "/sd/renamed/long file.txt"'), "PiOS")
        self.assertEqual(self.cmd("cat /sd/a"), "PiOS")
        self.ok(
            'rm "/sd/renamed/long file.txt"',
            "rmdir /sd/renamed/sub",
            "rmdir /sd/renamed",
            "rm /sd/a",
        )
        self.boot()
        self.assertEqual(self.cmd("ls /sd"), "..")

    def test_nv_overlay(self):
        self.format_image(16)
        self.boot()
        free_before = self.v.call("page_free_count")
        self.ok(
            "mkdir /internal/piostest",
            "write /internal/piostest/x hi",
            "cp /internal/piostest/x /sd/fromnv",
            "mv /internal/piostest/x /internal/piostest/y",
        )
        self.assertLess(self.v.call("page_free_count"), free_before)
        self.assertEqual(self.cmd("cat /internal/piostest/y"), "hi")
        self.assertEqual(self.cmd("cat /stock/piostest/y"), "ENOENT")
        self.assertEqual(self.cmd("mkdir /stock/piostest"), "EROFS")
        self.ok(
            "rm /internal/piostest/y",
            "rmdir /internal/piostest",
            "cp /sd/fromnv /internal/pios.tmp",
        )
        self.assertEqual(self.cmd("cat /internal/pios.tmp"), "hi")
        self.boot()
        self.assertEqual(self.cmd("cat /internal/pios.tmp"), "ENOENT")
        self.assertEqual(self.cmd("cat /sd/fromnv"), "hi")

    def test_cat(self):
        self.format_image(16)
        with PyFatFS(str(self.path)) as fs:
            fs.writebytes("long.txt", b"a" * 184 + b"b\n\x00\xff")
        self.boot()
        self.ok("touch /sd/blank")
        self.assertEqual(self.cmd("cat /sd/blank"), "")
        self.assertEqual(self.cmd("cat /sd/long.txt"), "a" * 184 + "\n[offset 184]")
        self.assertEqual(self.cmd("cat /sd/long.txt 184"), "b\n..")
        self.assertEqual(self.cmd("cat /sd/long.txt 189"), "EINVAL")

    def test_binary(self):
        self.format_image(12)
        data = bytes(range(256)) * 17 + b"\x00final"
        with PyFatFS(str(self.path)) as fs:
            fs.writebytes("original.bin", data)
        self.boot()
        self.assertEqual(self.cmd("cp /sd/original.bin /sd/copy.bin"), "queued: jobs")
        self.assertEqual(self.cmd("umount /sd"), "EBUSY")
        self.assertEqual(self.cmd("rm /sd/original.bin"), "EBUSY")
        self.assertIn("remoted", self.cmd("ps"))
        for now in range(1, 20):
            self.v.call("schedule", now)
        self.assertEqual(self.cmd("jobs"), f"OK {len(data)}/{len(data)}")
        self.ok("umount /sd")
        with PyFatFS(str(self.path), read_only=True) as fs:
            self.assertEqual(
                fs.readbytes(
                    next(n for n in fs.listdir("/") if n.lower() == "copy.bin")
                ),
                data,
            )
            self.assertEqual(
                fs.readbytes(
                    next(n for n in fs.listdir("/") if n.lower() == "original.bin")
                ),
                data,
            )

    def test_fat_time(self):
        self.format_image(16)
        self.boot()
        self.ok(
            "@time 1709210090",
            "write /sd/stamp.txt hello",
            "@time 1709210096",
            "touch /sd/stamp.txt",
            "umount /sd",
        )
        with PyFatFS(str(self.path), read_only=True) as fs:
            self.assertEqual(fs.readbytes("/" + fs.listdir("/")[0]), b"hello")
            entry = fs.fs.root_dir.get_entry(fs.listdir("/")[0])
            self.assertEqual(entry.wrtdate, (44 << 9) | (2 << 5) | 29)
            self.assertEqual(entry.wrttime, (12 << 11) | (34 << 5) | 28)

    def test_touch(self):
        self.format_image()
        self.boot()
        self.ok(
            'touch "/sd/empty file.txt"', "touch /tmp/blank", "touch /internal/empty"
        )
        self.v.call("schedule", 86401000)  # Clock synchronization expired.
        self.assertEqual(self.cmd("touch /tmp/blank"), "ENODATA: clock")
        self.assertEqual(self.cmd("touch /stock/empty"), "EROFS")
        self.assertEqual(self.cmd("touch /sd/missing/x"), "ENOENT")
        self.assertEqual(self.cmd("touch /sd/a b"), "EINVAL")
        self.ok("umount /sd")
        with PyFatFS(str(self.path), read_only=True) as fs:
            self.assertEqual(fs.readbytes("/empty file.txt"), b"")

    def test_elf_from_sd(self):
        # PyFatFS leaves FAT32 FSInfo counts stale; write fixtures to FAT16 so
        # the guest can read them without a host-generated summary mismatch.
        self.format_image(16)
        elf = compile_elf(
            r"""
            static char msg[4];
            void _start(void) {
                if (msg[0]) { sys_write(1, "X", 1); sys_exit(1); }
                msg[0] = 'O'; msg[1] = 'K'; msg[2] = '\n';
                sys_write(1, msg, 3);
                sys_exit(7);
            }
            """
        )
        with PyFatFS(str(self.path)) as fs:
            fs.writebytes("app.elf", elf)
            fs.writebytes("bad.elf", b"not an elf")
        self.boot()
        self.assertEqual(self.cmd("run /sd/app.elf"), "OK\nexit 7")
        self.assertEqual(self.cmd("run /sd/bad.elf"), "EINVAL")
        self.assertEqual(self.cmd("run /sd/missing.elf"), "ENOENT")
        self.assertEqual(self.cmd("cd /sd"), "OK")
        self.assertEqual(self.cmd("run app.elf"), "OK\nexit 7")
        self.assertIn("sh", self.cmd("procs"))
        self.ok("cd /tmp", "umount /sd")

    def test_elf_lookup_path_and_argv(self):
        self.format_image(16)
        elf = compile_elf(
            r"""
            void _start(int argc, char **argv) {
                uintptr_t sp;
                __asm__ volatile("mov %0, sp" : "=r"(sp));
                if ((sp & 7) || argc != 3 || argv[3] ||
                    argv[2][0] != 'x' || argv[2][1]) sys_exit(2);
                unsigned n = 0;
                while (argv[1][n]) n++;
                sys_write(1, argv[1], n);
                sys_write(1, "\n", 1);
                sys_exit(0);
            }
            """
        )
        with PyFatFS(str(self.path)) as fs:
            fs.makedir("cmd")
            fs.writebytes("cmd/localapp", elf)
            fs.writebytes("cmd/spaced app", elf)
        self.boot()
        self.assertEqual(self.cmd("cd /sd/cmd"), "OK")
        self.assertEqual(self.cmd("localapp foo x"), "ENOENT: help")
        self.assertEqual(self.cmd('./localapp "blue  sky" x'), "blue  sky\n")
        self.assertEqual(self.cmd("run localapp foo x"), "foo\nexit 0")
        self.assertEqual(self.cmd('run "spaced app" bar x'), "bar\nexit 0")
        self.assertEqual(self.cmd("PATH=.:/bin"), "EINVAL")
        self.assertEqual(self.cmd("PATH=/sd/cmd:/bin"), "OK")
        self.assertEqual(self.cmd("localapp ok x"), "ok\n")
        self.assertEqual(self.cmd("echo ok"), "ok")
        self.assertEqual(self.cmd("PATH="), "OK")
        self.assertEqual(self.cmd("echo nope"), "ENOENT: help")
        self.assertEqual(self.cmd("/bin/echo okay"), "okay")
        self.ok("PATH=/bin", "cd /tmp", "umount /sd")

    def test_failure_stays_offline(self):
        self.format_image()
        self.boot()
        self.ok("write /sd/a orig")
        with patch.object(self.v.card, "write", side_effect=OSError("injected")) as bad:
            self.assertEqual(self.cmd("mkdir /sd/b"), "EIO")
            self.assertEqual(self.cmd("write /sd/x value"), "ENODEV")
            self.assertEqual(bad.call_count, 1)
            self.assertIn("sd write EIO lba=", self.cmd("dmesg"))
        self.ok("umount /sd")
        self.assertEqual(self.cmd("cat /sd/a"), "orig")


if __name__ == "__main__":
    unittest.main(verbosity=2)
