"""Exact manager release fixtures, compiled with the real standalone CLI."""
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
RESIDENT = re.search(
    r'^#define PIOS_PKG_VERSION "([0-9]+\.[0-9]+\.[0-9]+)"$',
    (ROOT / "include/pios/pkg_version.h").read_text(), re.M
)[1]
major, minor, patch = map(int, RESIDENT.split("."))
FIRST = f"{major}.{minor}.{patch + 1}"
SECOND = f"{major}.{minor}.{patch + 2}"


def compiled_manager(version):
    assert len(version) < 10 and re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version)
    target = f"build/test-pkg-{version}.elf"
    subprocess.run(["make", "-s", target], cwd=ROOT, check=True)
    data = (ROOT / target).read_bytes()
    record = ("PIOSV:" + version).encode().ljust(16, bytes(1))
    assert data.count(record) == 1, "standalone metadata must match requested version"
    return data
