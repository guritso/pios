"""Prepare credentials on the mounted PiOS card without replacing existing files."""
import argparse
import getpass
import hashlib
import os
from pathlib import Path
import subprocess


def credentials(password):
    salt = os.urandom(16)
    key = subprocess.check_output(["openssl", "ecparam", "-name", "prime256v1",
                                   "-genkey", "-noout", "-outform", "DER"])
    return {"host.der": key, "ssh.pwd": salt + hashlib.pbkdf2_hmac(
        "sha256", password.encode(), salt, 10000, dklen=32)}


def setup_record(addr, password):
    keys = credentials(password)
    if len(addr) != 6 or not any(addr) or len(keys["host.der"]) != 121:
        raise ValueError("Invalid PAN address or unexpected P-256 format")
    return b"PAN1" + addr + keys["ssh.pwd"] + keys["host.der"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mount", type=Path)
    parser.add_argument("address", nargs="?", help="Bluetooth Classic address of the tethering device")
    args = parser.parse_args()
    addr = bytes.fromhex(args.address.replace(":", "")) if args.address else None
    if not args.mount.is_dir() or (addr is not None and (len(addr) != 6 or not any(addr))):
        parser.error("invalid address or mount")
    os.umask(0o077)
    folder = args.mount / "etc"
    folder.mkdir(exist_ok=True)
    (args.mount / "root").mkdir(exist_ok=True)
    files = {}
    if not (folder / "motd").exists():
        files["motd"] = b"Welcome to PiOS.\n"
    if not (folder / "profile").exists():
        files["profile"] = (b"# PiOS login shell defaults\n"
                            b"# Uncomment to disable the status-colored prompt:\n"
                            b"# PROMPT_STATUS_COLOR=0\n")
    if not (folder / "host.der").exists() and not (folder / "ssh.pwd").exists():
        password = getpass.getpass("New SSH password for root: ")
        if not 1 <= len(password.encode()) <= 256 or password != getpass.getpass("Repeat: "):
            parser.error("invalid or mismatched password")
        files.update(credentials(password))
    elif not all((folder / name).is_file() for name in ("host.der", "ssh.pwd")):
        parser.error("incomplete SSH credentials")
    if addr is not None and (folder / "nap.mac").exists():
        if (folder / "nap.mac").read_bytes() != addr:
            parser.error("move the old etc/nap.mac aside before changing peers")
    elif addr is not None:
        files["nap.mac"] = addr
    for name, data in files.items():
        with (folder / name).open("xb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())


if __name__ == "__main__":
    main()
