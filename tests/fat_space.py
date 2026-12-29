"""Exercise the ARM allocator and counts on disposable FAT volumes only."""
import struct
import subprocess
import unittest

from fhs_runtime import CardFixture, PyFatFS, foreground_id


class Space(CardFixture):
    def fragmented(self, bits):
        self.format(bits)
        # A staging file must cross the occupied run, even though most of
        # the volume is free. Use nonzero data to detect gaps or replays.
        data = (bytes(range(251)) * 3400)[:841600]
        with PyFatFS(str(self.path)) as card:
            card.writebytes("GAP", bytes(580 * 1024))
            card.writebytes("DATA", data)
            card.remove("GAP")
        if bits == 32:
            # PyFatFS does not maintain the FSInfo counter.
            result = subprocess.run(["fsck.fat", "-a", self.path], capture_output=True)
            self.assertIn(result.returncode, (0, 1), result.stdout)
            subprocess.run(["fsck.fat", "-n", self.path], check=True, capture_output=True)
        self.boot()
        self.assertIn("/sd/tmp/T0000000", self.cmd("mount"))
        return data

    def test_fat16_queued_copy(self):
        data = self.fragmented(16)
        self.assertIn("queued", self.cmd("cp /sd/DATA /tmp/TEST"))
        self.ticks(1800)
        self.assertEqual(self.cmd("jobs"), f"OK {len(data)}/{len(data)}")
        self.stop()
        with PyFatFS(str(self.path), read_only=True) as card:
            self.assertEqual(card.readbytes("TMP/T0000000/TEST"), data)

    def test_fat32_synchronous_stage(self):
        data = self.fragmented(32)
        # Same FatFs path as the package stream. No idle ticks to prefetch.
        v = self.v
        handle = v.call("malloc", 8192)
        self.assertTrue(handle)
        buf, count = handle + 4096, handle + 2048
        v.cpu.mem_write(buf, b"1:/tmp/T0000000/STAGE\0")
        self.assertEqual(v.call("f_open", handle, buf, 0x06), 0)  # CREATE_NEW | WRITE
        for offset in range(0, len(data), 4096):
            chunk = data[offset:offset + 4096]
            v.cpu.mem_write(buf, chunk)
            self.assertEqual(v.call("f_write", handle, buf, len(chunk), count), 0)
            self.assertEqual(int.from_bytes(v.cpu.mem_read(count, 4), "little"), len(chunk), offset)
        self.assertEqual(v.call("f_close", handle), 0)
        v.call("free", handle)
        self.stop()
        with PyFatFS(str(self.path), read_only=True) as card:
            self.assertEqual(card.readbytes("TMP/T0000000/STAGE"), data)

    def check_df(self):
        row = next(row for row in self.cmd("df").splitlines() if row.startswith("/ "))
        self.stop()
        with self.path.open("rb") as card:
            bpb = card.read(512)
            reserved = struct.unpack_from("<H", bpb, 14)[0]
            size, fat = struct.unpack_from("<II", bpb, 32)
            sectors = bpb[13]
            clusters = (size - reserved - bpb[16] * fat) // sectors
            card.seek(512 * reserved + 8)
            entries = struct.iter_unpack("<I", card.read(clusters * 4))
            free = sum((value & 0x0fffffff) == 0 for value, in entries)
        self.assertEqual(row, f"/ {clusters * sectors} {(clusters-free) * sectors} {free * sectors}")

    def test_redirected_df_waits_for_count(self):
        self.format(32)
        self.boot()
        self.assertTrue(foreground_id(self.v.command("df -h > /tmp/report")))
        self.ticks(100)
        report = self.cmd("cat /tmp/report")
        self.assertIn("FS Size Used Free", report)
        self.assertNotIn("SD scan", report)

    def test_df_during_copy(self):
        self.fragmented(32)
        self.assertIn("SD scan", self.cmd("df"))
        self.assertIn("queued", self.cmd("cp /sd/DATA /tmp/TEST"))
        self.ticks(90)
        self.assertIn("copy ", self.cmd("jobs"))
        during = self.cmd("df -h")
        self.ticks(1800)
        self.assertIn("OK ", self.cmd("jobs"))
        self.assertIn("FS Size Used Free", during)
        self.check_df()

    def test_df_during_allocations_and_frees(self):
        self.format(32)
        self.boot()
        self.ok("write /tmp/old data")
        self.assertIn("SD scan", self.cmd("df"))
        self.ticks(4)
        self.ok("rm /tmp/old", "write /sd/keep a", "write /tmp/new b")
        for i in range(12):
            self.ticks(6)
            self.ok("write /sd/churn a", "rm /sd/churn")
        self.check_df()

    def test_fat32_zero_fsinfo(self):
        self.format(32)
        with self.path.open("r+b") as card:
            card.seek(512 + 488)
            card.write(struct.pack("<I", 0))
        self.boot()
        self.assertIn("/tmp FAT32", self.cmd("mount"))
        self.ok("write /sd/persistent data", "write /tmp/temporary data")


if __name__ == "__main__":
    unittest.main()
