"""Stable PiOS system-file IDs shared with the ARM build; no private data here."""
from pathlib import Path
import re

ROOT = "etc/pios/syscfg3"
MAGIC = b"PIOS-SYSCFG3\n"
READY = ROOT + "/READY"

def records():
    source = Path(__file__).resolve().parents[1]/"include/pios/sysconfig.def"
    pattern = r'SYSCFG\((\w+), "([\w./-]+)", "([\w./-]+)", (\d+)\)'
    rows = [re.fullmatch(pattern, line) for line in source.read_text().splitlines()
            if line.startswith("SYSCFG")]
    if not rows or not all(rows):
        raise ValueError("unsupported system-file schema")
    return {m[1]: (m[2], m[3], int(m[4])) for m in rows}

RECORDS = records()

def provision_paths(mount):
    """Never infer 'fresh identity' from one absent path or a bad marker."""
    control = mount / ROOT
    if control.exists():
        ready = mount / READY
        if (not control.is_dir() or not ready.is_file() or
                ready.stat().st_size != len(MAGIC) or ready.read_bytes() != MAGIC):
            raise ValueError("unfinished or unknown system layout; resume the offline migration")
        version = 1
    else:
        version = 0
    if any((mount / RECORDS[k][1-version]).exists() for k in ("host","password","seed","target")):
        raise ValueError("conflicting layout metadata/files; restore before provisioning")
    return {key: mount / row[version] for key, row in RECORDS.items()}
