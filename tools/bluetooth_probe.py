"""Offline SC6531E firmware check. Run with uv run --with unicorn."""

import argparse
import hashlib
import subprocess
import tempfile
from pathlib import Path
from struct import pack, unpack_from

from unicorn import UC_ARCH_ARM, UC_MODE_THUMB, Uc


def word(data, offset):
    return unpack_from("<I", data, offset)[0]


def require(ok, message):
    if not ok:
        raise ValueError(message)


def emulate(code, base):
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    cpu.mem_map(base, (len(code) + 4095) & ~4095)
    cpu.mem_write(base, code)
    return cpu


def block(rom, user, veneer):
    require(word(rom, veneer) == 0xE51FF004, "Unexpected ARM veneer")
    address = word(rom, veneer + 4)
    require(address & 1, "Expected Thumb accessor")
    base = 0x08000000
    entry = address - base - 1
    require(
        user[entry : entry + 8] == bytes.fromhex("0349016003487047"),
        "Unexpected block accessor",
    )
    source = word(user, entry + 4 + 12) - base
    size = word(user, entry + 20)
    data = user[source : source + size]
    require(source >= 0 and len(data) == size, "Block outside user image")
    return source, data


def check_handshake(rom, controller, init):
    init_base = 0x042B1844
    state = word(rom, 0x384FC)
    shared = word(init, state + 8 - init_base)
    require(shared == 0x30100000, "Unexpected shared page")
    region, length = unpack_from("<II", init, 0x042B1868 - init_base)
    require((region, length) == (0x04374000, 0x3C000), "Unexpected BT PSRAM")
    print(f"Stock BT PSRAM reservation [{region:#x}, {region + length:#x})")
    base = 0x10000000
    core = emulate(controller, base)
    core.mem_map(0x2000, 4096)
    core.mem_write(0x2078, pack("<I", shared))
    core.mem_map(shared, 4096)
    core.emu_start(base + 0xCCCF, base + 0xCD02, count=32)
    page = bytes(core.mem_read(shared, 4096))
    require(page[0x320] == 1, "Controller did not signal ready")
    print("Controller ready, version", page[0x322:0x32A].rstrip(b"\0").decode("ascii"))

    # Skip the two stock OS timer calls around the polling loop.
    host = emulate(rom[:0x40000], 0)
    host.mem_map(init_base & ~4095, 0x10000)
    host.mem_write(init_base, init)
    host.mem_map(shared, 4096)
    host.mem_write(shared, page)
    host.emu_start(0x383BF, 0x383DE, count=32)
    require(host.mem_read(shared + 0x320, 1) == b"\0", "Missing acknowledgement")
    print("Host cleared ready flag on simulated shared page")

    core.emu_start(base + 0x2C475, base + 0x2C488, count=16)
    tx, rx, end, tx_len, rx_len = unpack_from("<5I", core.mem_read(base + 0x1378, 20))
    require(
        (tx, rx, end, tx_len, rx_len)
        == (
            word(rom, 0x273A8),
            word(rom, 0x27354),
            shared + 0x7E8,
            shared + 0x3FC,
            shared + 0x3F8,
        ),
        "Unexpected buffer layout",
    )
    descriptor = unpack_from("<9I", init, 0x042B380C - init_base)
    require(
        descriptor == (tx, rx, tx_len, rx_len, 30, 0x272BD, 29, 0x272DF, rx - tx),
        "Host descriptor and controller disagree",
    )
    print(
        f"Host to controller {tx:#x}, controller to host {rx:#x}, strides {rx - tx}/{end - rx}"
    )


def load_images(args=None):
    if args is None:
        parser = argparse.ArgumentParser()
        parser.add_argument("fphelper", type=Path)
        parser.add_argument("--backup", type=Path, default=Path("backup"))
        args = parser.parse_args()
    image = (args.backup / "leitura1.bin").resolve()
    rom = image.read_bytes()
    require(
        len(rom) == 4 << 20 and rom == (args.backup / "leitura2.bin").read_bytes(),
        "Expected matching 4 MiB reads",
    )
    require(
        hashlib.sha256(rom).hexdigest() in (args.backup / "SHA256SUMS").read_text(),
        "Checksum missing from manifest",
    )
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(
            [args.fphelper.resolve(), image, "unpack"],
            cwd=tmp,
            check=True,
            stdout=subprocess.DEVNULL,
        )
        user = (Path(tmp) / "user.bin").read_bytes()
        init = (Path(tmp) / "init_042b1844.bin").read_bytes()
    offset, iram = block(rom, user, 0x88868)
    other, psram = block(rom, user, 0x88870)
    require(
        (offset, len(iram), other, len(psram)) == (0x1A0366, 0x37D4, 0x1A3B3A, 0x326C8),
        "Different firmware layout",
    )
    require(word(iram, 4) == 0x1000B109, "Unexpected reset vector")
    print(f"BT IRAM {len(iram)} bytes, BT PSRAM {len(psram)} bytes")
    check_handshake(rom, psram, init)
    return rom, init, iram, psram


if __name__ == "__main__":
    load_images()
