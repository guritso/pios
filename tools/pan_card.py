"""Prepare credentials on the mounted PiOS card without replacing existing files."""
import argparse
import getpass
import hashlib
import os
from pathlib import Path
import subprocess
from syscfg_schema import provision_paths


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
    try:
        paths = provision_paths(args.mount)
    except ValueError as err:
        parser.error(str(err))
    folder = args.mount / "etc"
    folder.mkdir(exist_ok=True)
    (args.mount / "root").mkdir(exist_ok=True)
    files = {}
    if not (folder / "profile").exists():
        files[folder / "profile"] = (b"# PiOS login shell defaults\n"
                                     b"# Uncomment to disable the status-colored prompt:\n"
                                     b"# PROMPT_STATUS_COLOR=0\n")
    host, verifier, target = (paths[key] for key in ("host", "password", "target"))
    if not host.exists() and not verifier.exists():
        password = getpass.getpass("New SSH password for root: ")
        if not 1 <= len(password.encode()) <= 256 or password != getpass.getpass("Repeat: "):
            parser.error("invalid or mismatched password")
        generated = credentials(password)
        files.update({host: generated["host.der"], verifier: generated["ssh.pwd"]})
    elif not (host.is_file() and verifier.is_file()):
        parser.error("incomplete SSH credentials; restore the missing original")
    if addr is not None and target.exists():
        if not target.is_file() or target.stat().st_size != 6 or target.read_bytes() != addr:
            parser.error("the saved peer differs; change it with the PiOS Bluetooth controls")
    elif addr is not None:
        files[target] = addr
    for path, data in files.items():
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())


if __name__ == "__main__":
    main()
