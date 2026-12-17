"""Sector-level emulation only. All FAT operations run in the ARM guest."""

import fcntl
import os
import stat
import subprocess
import tempfile
from pathlib import Path

SECTOR = 512


def default_image():
    """Publish a newly formatted private card without ever formatting an existing file."""
    folder = Path.home() / ".local/state/pios"
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    directory = folder.lstat()
    if (
        not stat.S_ISDIR(directory.st_mode)
        or directory.st_uid != os.getuid()
        or directory.st_mode & 0o022
    ):
        raise PermissionError("Unsafe image directory")
    image = folder / "microsd.img"
    if not os.path.lexists(image):
        with tempfile.NamedTemporaryFile(dir=folder) as tmp:
            tmp.truncate(64 << 20)
            tmp.flush()
            subprocess.run(["mkfs.fat", "-F", "32", "-n", "PIOS", tmp.name], check=True)
            os.fsync(tmp.fileno())
            os.link(tmp.name, image)
    return image


class Card:
    def __init__(self, path=None):
        self.path = path
        self.fd = None
        self.sectors = 0

    def open(self):
        if self.fd is not None or self.path is None:
            return self.sectors
        # O_PATH pins the inode without opening a device, FIFO, or symlink for I/O.
        handle = os.open(self.path, os.O_PATH | os.O_NOFOLLOW)
        try:
            info = os.fstat(handle)
            if (
                not stat.S_ISREG(info.st_mode)
                or info.st_nlink != 1
                or info.st_uid != os.getuid()
                or info.st_size % SECTOR
                or not 0 < info.st_size // SECTOR <= 0xFFFFFFFF
            ):
                raise ValueError("Invalid SD card image")
            fd = os.open(f"/proc/self/fd/{handle}", os.O_RDWR)
        finally:
            os.close(handle)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            if os.pread(fd, 2, 510) != b"\x55\xaa":
                raise ValueError("Invalid disk signature")
        except (ValueError, OSError):
            os.close(fd)
            raise
        self.fd = fd
        self.sectors = info.st_size // SECTOR
        return self.sectors

    def close(self):
        if self.fd is not None:
            fd, self.fd, self.sectors = self.fd, None, 0
            os.close(fd)

    def check(self, lba):
        if (
            not 0 <= lba < self.sectors
            or os.fstat(self.fd).st_size != self.sectors * SECTOR
        ):
            raise ValueError("Sector unavailable")

    def read(self, lba):
        self.check(lba)
        data = os.pread(self.fd, SECTOR, lba * SECTOR)
        if len(data) != SECTOR:
            raise OSError("Incomplete read")
        return data

    def write(self, lba, data):
        self.check(lba)
        if len(data) != SECTOR or os.pwrite(self.fd, data, lba * SECTOR) != SECTOR:
            raise OSError("Incomplete write")
        os.fdatasync(self.fd)
