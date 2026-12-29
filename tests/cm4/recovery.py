"""Run the shared physical workload with this checkout’s SSH settings."""
from pathlib import Path
import runpy

if __name__ == "__main__":
    runpy.run_path(str(Path(__file__).resolve().parents[1] / "net-next" / "recovery.py"), run_name="__main__")
