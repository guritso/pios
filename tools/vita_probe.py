"""Run an isolated RAM probe with exclusive USB ownership, never the boot queue."""
import os
import subprocess
import tempfile
import time
from boot import devices, usb_lock, upload_ram


class Survey:
    """Reject missing, stale and out-of-order samples from the USB console."""
    def __init__(self):
        self.values = []

    def accept(self, line):
        fields = dict(item.split(b'=', 1) for item in line.split() if b'=' in item)
        expected = 87500 + len(self.values) * 100
        if (int(fields[b'rc']) or int(fields[b'request']) != expected or
                int(fields[b'actual']) != expected or expected > 108000):
            raise RuntimeError(f'FM survey failed at {expected} kHz')
        status = int(fields[b'status'], 16)
        self.values.append(status & 255)

    def report(self):
        if len(self.values) != 206:
            raise RuntimeError(f'Incomplete FM survey ({len(self.values)}/206)')
        low, high = min(self.values), max(self.values)
        scale = ' .:-=+*#%@'
        print(f'Raw RSSI range {low}..{high}, raw units (not dBm)')
        for i in range(0, len(self.values), 50):
            bars = ''.join(scale[(v-low)*9//max(1,high-low)] for v in self.values[i:i+50])
            print(f'{87.5+i/10:5.1f} MHz |{bars}|')


def probe(tools, watchdog, build, *, fm=False, camera=False):
    survey = Survey() if fm else None
    image=(build/'probe.bin').resolve(strict=True)
    with usb_lock(), tempfile.TemporaryDirectory(dir='/dev/shm') as folder:
        if devices():
            raise SystemExit('Disconnect the handset before starting')
        upload_ram(tools,image)
        start=time.monotonic()
        cmd=['timeout','-k','3','90','stdbuf','-oL',tools/'servidor',
             '--wait','10','--','--bright','55','fm' if fm else 'camera' if camera else 'wdg60' if watchdog else 'read']
        with subprocess.Popen(cmd,cwd=folder,env=dict(os.environ,VITA_CAPTURAS=folder),
                              stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as server:
            for line in server.stdout:
                print(f'{time.monotonic()-start:.3f}',line.decode(errors='replace').rstrip(),flush=True)
                if fm and b'FM request=' in line:
                    survey.accept(line)
                if fm and b'PROBE FM end rc=' in line:
                    server.terminate()
                    if not line.strip().endswith(b'rc=0'):
                        raise RuntimeError('FM survey failed')
                    survey.report()
                    return
                if camera and b'PROBE CAMERA end rc=' in line:
                    server.terminate()
                    fields=dict(item.split(b'=',1) for item in line.split() if b'=' in item)
                    if int(fields[b'rc']) or int(fields[b'restore']):
                        raise RuntimeError('Camera probe or restoration failed')
                    return
                if not camera and not fm and not watchdog and b'PROBE read complete' in line:
                    server.terminate()
                    return
        print(f'USB server exited after {time.monotonic()-start:.3f}s, status {server.returncode}')
    if not watchdog:
        raise RuntimeError('Diagnostic ended without read completion')
    if server.returncode:
        raise SystemExit(server.returncode)
