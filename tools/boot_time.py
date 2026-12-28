"""Time a VITA boot externally. No connection to the device is required."""
import argparse
import math
from pathlib import Path
import re
import time


def timing(logo, desktop, log=''):
    if not (0 < logo < desktop and math.isfinite(desktop)):
        raise ValueError('expected 0 < logo < desktop in seconds')
    yield f'Power to logo: {logo:.2f} s'
    yield f'Logo to desktop: {desktop-logo:.2f} s'
    yield f'Power to desktop: {desktop:.2f} s'
    if not log:
        return
    if len(re.findall(r'^0 kernel boot NOR [AB]$', log, re.M)) != 1:
        raise ValueError('need one complete NOR boot log from the same run')
    for label, pattern in (
        ('Stage to splash complete', r'boot loader splash=(\d+) ms rc=0'),
        ('Stage to kernel handoff', r'boot loader stage to handoff (\d+) ms'),
        ('Kernel log start to first framebuffer open', r'^(\d+) fb0 open '),
        ('Kernel log start to confirmation', r'^(\d+) boot handoff confirmed'),
    ):
        match = re.search(pattern, log, re.M)
        yield f'{label}: {match[1]+" ms" if match else "unavailable"}'


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--laps', nargs=2, type=float, metavar=('LOGO', 'DESKTOP'),
                   help='cumulative stopwatch readings in seconds from power press')
    p.add_argument('--log', type=Path, help='same-boot dmesg --all output')
    args = p.parse_args()
    if not args.laps:
        print('Press Enter at power press, first visible logo, then first desktop frame.')
        marks = []
        for _ in range(3):
            input()
            marks.append(time.monotonic_ns())
        args.laps = [(t-marks[0])/1e9 for t in marks[1:]]
    try:
        log = args.log.read_text() if args.log else ''
        for line in timing(*args.laps, log=log):
            print(line)
    except (ValueError, OSError) as error:
        p.error(str(error))


if __name__ == '__main__':
    main()
