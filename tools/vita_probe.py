"""Run an isolated RAM probe with exclusive USB ownership, never the boot queue."""
import os
from pathlib import Path
import subprocess
import tempfile
import time
from boot import devices, usb_lock, upload_ram


def probe(tools, watchdog=False):
    image=Path('build-probe/probe.bin').resolve(strict=True)
    with usb_lock(), tempfile.TemporaryDirectory(dir='/dev/shm') as folder:
        if devices():
            raise SystemExit('Disconnect the handset before starting')
        upload_ram(tools,image)
        start=time.monotonic()
        cmd=['timeout','-k','3','90','stdbuf','-oL',tools/'servidor',
             '--wait','10','--','--bright','55','wdg60' if watchdog else 'read']
        with subprocess.Popen(cmd,cwd=folder,env=dict(os.environ,VITA_CAPTURAS=folder),
                              stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as server:
            for line in server.stdout:
                print(f'{time.monotonic()-start:.3f}',line.decode(errors='replace').rstrip(),flush=True)
        print(f'USB server exited after {time.monotonic()-start:.3f}s, status {server.returncode}')
    if server.returncode:
        raise SystemExit(server.returncode)
