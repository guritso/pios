"""Run an isolated RAM probe with exclusive USB ownership, never the boot queue."""
import os
import hashlib
from pathlib import Path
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


class CaptureStream:
    """Receive private hex chunks, reject wrong size/order before persistence."""
    SIZE=240*320*2
    def __init__(self):
        self.data=bytearray()

    def accept(self,line):
        items=line.split()
        if len(items)!=4 or items[:2]!=[b'CAMERA',b'chunk']:
            raise RuntimeError('Malformed camera chunk')
        try:
            offset=int(items[2]); chunk=bytes.fromhex(items[3].decode('ascii'))
        except (ValueError,UnicodeError) as exc:
            raise RuntimeError('Invalid camera chunk') from exc
        if offset!=len(self.data) or len(chunk)!=256 or offset+256>self.SIZE:
            raise RuntimeError('Incomplete/out-of-order camera chunk')
        self.data.extend(chunk)


def capture_result(data,build,fields):
    n=int(fields[b'bytes'])
    if n != 240*320*2:
        raise RuntimeError('Unexpected capture size')
    value=2166136261
    for byte in data:
        value=((value^byte)*16777619)&0xffffffff
    if len(data)!=n or value!=int(fields[b'sum'],16):
        raise RuntimeError('Incomplete or mismatched USB camera frame')
    dest=Path(tempfile.mkdtemp(prefix='capture-',dir=build))
    raw=dest/'frame.yuv';raw.write_bytes(data);raw.chmod(0o600)
    # Luma only, avoids assuming chroma order before physical validation.
    pgm=dest/'frame.pgm';pgm.write_bytes(b'P5\n240 320\n255\n'+data[:n//2]);pgm.chmod(0o600)
    print(f'CAMERA verified host frame {raw} bytes={len(data)} sha256={hashlib.sha256(data).hexdigest()}',flush=True)
    print(f'CAMERA grayscale preview {pgm}',flush=True)
    return raw


def probe(tools, watchdog, build, *, fm=False, camera=False, capture_camera=False):
    survey = Survey() if fm else None
    frame=CaptureStream() if capture_camera else None
    image=(build/'probe.bin').resolve(strict=True)
    with usb_lock(), tempfile.TemporaryDirectory(dir='/dev/shm') as folder:
        if devices():
            raise SystemExit('Disconnect the handset before starting')
        upload_ram(tools,image)
        start=time.monotonic()
        cmd=['timeout','-k','3','90','stdbuf','-oL',tools/'servidor',
             '--wait','10','--','--bright','55','fm' if fm else 'capture-camera' if capture_camera else 'camera' if camera else 'wdg60' if watchdog else 'read']
        capture_fields=None
        with subprocess.Popen(cmd,cwd=folder,env=dict(os.environ,VITA_CAPTURAS=folder),
                              stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as server:
            for line in server.stdout:
                if capture_camera and b'CAMERA chunk ' in line:
                    # Do not disclose bytes to logs; keep in host memory.
                    frame.accept(line[line.index(b'CAMERA chunk '):])
                    continue
                print(f'{time.monotonic()-start:.3f}',line.decode(errors='replace').rstrip(),flush=True)
                if fm and b'FM request=' in line:
                    survey.accept(line)
                if fm and b'PROBE FM end rc=' in line:
                    server.terminate()
                    if not line.strip().endswith(b'rc=0'):
                        raise RuntimeError('FM survey failed')
                    survey.report()
                    return
                if capture_camera and b'CAMERA stream bytes=' in line:
                    capture_fields=dict(item.split(b'=',1) for item in line.split() if b'=' in item)
                if (camera or capture_camera) and b'PROBE CAMERA end rc=' in line:
                    server.terminate()
                    fields=dict(item.split(b'=',1) for item in line.split() if b'=' in item)
                    if int(fields[b'rc']) or int(fields[b'restore']):
                        raise RuntimeError('Camera probe or restoration failed')
                    if capture_camera:
                        if not capture_fields:
                            raise RuntimeError('No capture file confirmation')
                        capture_result(frame.data,build,capture_fields)
                    return
                if not camera and not capture_camera and not fm and not watchdog and b'PROBE read complete' in line:
                    server.terminate()
                    return
        print(f'USB server exited after {time.monotonic()-start:.3f}s, status {server.returncode}')
    if not watchdog:
        raise RuntimeError('Diagnostic ended without read completion')
    if server.returncode:
        raise SystemExit(server.returncode)
