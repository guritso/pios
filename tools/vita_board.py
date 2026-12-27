"""Build the controller payload from this handset's two verified NOR reads."""
import argparse
from pathlib import Path

from bluetooth_probe import load_images
from bt_packet import board_config

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('fphelper', type=Path)
parser.add_argument('out', type=Path)
parser.add_argument('--backup', type=Path, default=Path('backup'))
args = parser.parse_args()
rom, init, iram, psram = load_images(args)
data = b'VBT1' + iram + psram + board_config(rom, init)
if len(data) != 4 + 0x37d4 + 0x326c8 + 0x110:
    raise ValueError('wrong controller payload')
args.out.write_bytes(data)
