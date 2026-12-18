"""Prepare a USB image with local repository settings, leaving test builds intact."""
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
from urllib.parse import urlsplit

SOURCE = struct.Struct("<81s32s3xI")


def provision(image, config, elf):
    url = config["url"]
    key = bytes.fromhex(config["public_key"])
    floor = config.get("min_serial", 1)
    if (not re.fullmatch(r"https?://[A-Za-z0-9._:/-]+", url) or url.endswith("/")
            or not urlsplit(url).hostname or len(url) > 80 or len(key) != 32
            or not any(key) or type(floor) is not int or not 1 <= floor <= 0xffffffff):
        raise ValueError("invalid PiOS repository settings")
    table = subprocess.check_output(["llvm-nm", "-S", "--defined-only", elf], text=True)
    symbols = {}
    for line in table.splitlines():
        fields = line.split()
        if len(fields) == 4 and fields[3] in ("repo_source", "_start"):
            symbols[fields[3]] = (int(fields[0], 16), int(fields[1], 16))
    address, size = symbols["repo_source"]
    offset = address - symbols["_start"][0]
    with tempfile.TemporaryDirectory() as tmp:
        raw = Path(tmp) / "text.bin"
        subprocess.run(["llvm-objcopy", "-O", "binary", "-j", ".text", elf, raw], check=True)
        text = raw.read_bytes()
    if size != SOURCE.size or offset < 0 or offset + size > len(text) or not image.startswith(text):
        raise ValueError("USB binary and repository symbol layout do not match")
    old = image[offset:offset + size]
    new = SOURCE.pack(url.encode("ascii"), key, floor)
    if old not in (SOURCE.pack(b"", bytes(32), 1), new):
        raise ValueError("compiled repository conflicts with USB configuration")
    return image[:offset] + new + image[offset + size:]


def main():
    folder = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config")
    config = folder / "pios" / "repository.json"
    image = Path("build/pios.bin").read_bytes()
    if config.exists():
        image = provision(image, json.loads(config.read_text()), Path("build/arm/pios.elf"))
        print(f"USB repository settings from {config}")
    with tempfile.NamedTemporaryFile(dir="build", delete=False) as tmp:
        tmp.write(image)
    os.replace(tmp.name, "build/pios-usb.bin")


if __name__ == "__main__":
    main()
