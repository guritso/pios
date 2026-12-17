"""Disposable FAT images only. Exercise the guest via its authenticated shell."""

import hashlib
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

    def boot(self):
        if self.v:
            self.v.close()
        self.v = Vita(self.path)
        self.cmd = self.v.command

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
        self.assertEqual(self.cmd("ls /sd"), "(empty)")

    def test_nv_overlay(self):
        self.format_image(16)
        self.boot()
        self.ok(
            "mkdir /internal/piostest",
            "write /internal/piostest/x hi",
            "cp /internal/piostest/x /sd/fromnv",
            "mv /internal/piostest/x /internal/piostest/y",
        )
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
