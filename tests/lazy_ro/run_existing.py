"""Compatibility launcher for ARM regressions, also used by external apps.

The normal Vita now reconstructs missing CP15 abort metadata during its
exception entry; no alternate CPU or test monkey patch is required.
"""
from pathlib import Path
import runpy
import sys
root = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(root / 'tools'), str(root / 'tests')]
if len(sys.argv) < 2:
    raise SystemExit("usage: run_existing.py TEST.py [args...]")
sys.argv = sys.argv[1:]
sys.path.insert(0, str(Path(sys.argv[0]).resolve().parent))
runpy.run_path(sys.argv[0], run_name='__main__')
