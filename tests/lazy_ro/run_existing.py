"""Run an existing ARM regression with the test-only CP15 adapter.

This is needed by Unicorn with demand-paged SD executables; it does not
modify firmware or synthesize any guest-visible page contents.
"""
from pathlib import Path
import runpy
import sys
root = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(root / 'tools'), str(root / 'tests')]
import arm
from fault_vita import PageFaultVita
arm.Vita = PageFaultVita
if len(sys.argv) < 2:
    raise SystemExit("usage: run_existing.py TEST.py [args...]")
sys.argv = sys.argv[1:]
sys.path.insert(0, str(Path(sys.argv[0]).resolve().parent))
runpy.run_path(sys.argv[0], run_name='__main__')
