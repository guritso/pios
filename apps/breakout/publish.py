"""Add Breakout while keeping all existing applications."""
import json
import os
from pathlib import Path
from packages import MAX_ENTRIES, catalog, publish, write_atomic

root = Path(os.environ.get("PIOS_APP_CATALOG") or "build/catalog")
manifest = root / "catalog.json"
entries = []
if manifest.exists():
    catalog(folder=root)
    before = manifest.read_bytes()
    live = json.loads(before)
    if ("breakout" not in live and "linkdata" in live
            and len(live) - ("pkg" in live) >= MAX_ENTRIES
            and os.environ.get("PIOS_REPLACE_LINKDATA") == "1"):
        backup = root / "catalog.before-breakout.json"
        if not backup.exists():
            write_atomic(backup, before)
        del live["linkdata"]  # Bandwidth fixture; keep its ELF for rollback.
    for name, entry in live.items():
        if name != "breakout":
            catalog(name, root)
            entries.append(f"{name}={root}/{name}-{entry['digest']}.elf")
publish(root, entries + ["breakout=build/breakout.elf"])
print(catalog(folder=root))
