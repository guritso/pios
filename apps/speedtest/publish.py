"""Keep existing catalog entries, including other standalone applications."""
import json
import os
from pathlib import Path
from packages import catalog, publish

root = Path(os.environ.get("PIOS_APP_CATALOG") or "build/catalog")
entries = []
if (root / "catalog.json").exists():
    catalog(folder=root)
    for name, entry in json.loads((root / "catalog.json").read_text()).items():
        if name not in ("speedtest", "linkdata"):
            catalog(name, root)
            entries.append(f"{name}={root}/{name}-{entry['digest']}.elf")
# The ELF loader ignores the test vector after the executable. The package
# digest covers the whole file, and linkdata can check the vector on demand.
elf = Path("build/linkdata.elf").read_bytes()
if len(elf) > 8192:
    raise ValueError("linkdata ELF overlaps the calibration pattern")
vector = bytes((i + b) & 255 for b in range(96) for i in range(256))
Path("build/linkdata.pkg").write_bytes(elf.ljust(8192, bytes(1)) + vector)
publish(root, entries + ["speedtest=build/speedtest.elf", "linkdata=build/linkdata.pkg"])
print(catalog(folder=root))
