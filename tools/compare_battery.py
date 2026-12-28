"""Replay recorded ADC medians through this VITA's stock Thumb code, offline."""
import argparse
import csv
import hashlib
import sys
import struct
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB
from unicorn.arm_const import (UC_CPU_ARM_926, UC_ARM_REG_R0, UC_ARM_REG_R1,
                               UC_ARM_REG_R2, UC_ARM_REG_LR, UC_ARM_REG_PC,
                               UC_ARM_REG_SP)


def checked(path, digest):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Unsupported image: {path}")
    return data


def setup(root):
    flash = checked(root / 'dumps/leitura1.bin',
                    '3c537da769b559d5fa03e8eef280b660c99e952023e579251697312bd4f01f81')
    ram = checked(root / 'dumps/stock-assert-20261223-153904/psram.bin',
                  '0d6ba6cb60c493859ab4f85c773cb04fb4dd14853a0a11b704dd55dcc5d5eb34')
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    cpu.ctl_set_cpu_model(UC_CPU_ARM_926)
    cpu.mem_map(0, 0x400000)
    cpu.mem_write(0, flash)
    cpu.mem_map(0x04000000, 0x400000)
    cpu.mem_write(0x04050000, flash[0x9b7f0:0x9b7f0+23620])
    cpu.mem_write(0x042b38d0, ram[0x2b38d0:0x2b39a0])
    return cpu


def call(cpu, entry, value):
    cpu.reg_write(UC_ARM_REG_SP, 0x043ff000)
    cpu.reg_write(UC_ARM_REG_LR, 0x100001)
    cpu.reg_write(UC_ARM_REG_R0, value)
    cpu.reg_write(UC_ARM_REG_R1, 0)
    cpu.reg_write(UC_ARM_REG_R2, 0)
    cpu.emu_start(entry | 1, 0x100000, count=2000)
    if cpu.reg_read(UC_ARM_REG_PC) != 0x100000:
        raise RuntimeError("Stock routine did not return")
    return cpu.reg_read(UC_ARM_REG_R0)


def replay(cpu, adc):
    if not 0 <= adc <= 4095:
        raise ValueError(adc)
    mv = call(cpu, 0x2b204, adc)
    # Reset previous percentage for an instantaneous curve lookup.
    cpu.mem_write(0x042b38dc, b'\xff\xff')
    return mv, call(cpu, 0x2b2cc, mv)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock', type=Path, required=True)
    parser.add_argument('trace', type=Path, nargs='?')
    parser.add_argument('--header', action='store_true')
    args = parser.parse_args()
    cpu = setup(args.stock)
    if args.header:
        if args.trace:
            parser.error("choose trace or --header")
        codes = struct.unpack('<5I', cpu.mem_read(0x042b3900, 20))
        if codes != (3288, 4200, 1271, 1000, 2):
            raise ValueError("Unexpected stock calibration")
        for raw in range(1, 4095):
            expected = max(0, codes[1] + int((raw - codes[0]) * codes[2] / codes[3]))
            if call(cpu, 0x2b204, raw) != expected:
                raise ValueError(f"Mismatch at {raw}")
        for name, value in zip(('ZERO', 'MV', 'NUM', 'DEN'), codes):
            print(f'#define STOCK_ADC_{name} {value}')
        return
    if not args.trace:
        parser.error("trace required")
    out = csv.writer(sys.stdout)
    out.writerow(['time', 'external', 'cv_low', 'adc', 'pios_mV', 'stock_mV', 'curve_pct'])
    with args.trace.open(newline='') as stream:
        for row in csv.DictReader(stream):
            if row['result'] == 'ok' and row['adc'].isdigit():
                out.writerow([row[k] for k in ('time', 'external', 'cv_low', 'adc', 'mV')]
                             + list(replay(cpu, int(row['adc']))))


if __name__ == '__main__':
    main()
