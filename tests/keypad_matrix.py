"""Exercise the physical SC6531E matrix path with modeled MMIO registers."""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from arm import Vita

BASE = 0x87000000
EMPTY = 0x77777777


def setup(v, keys):
    v.cpu.mem_map(BASE, 0x1000)
    # Non-lighting fixtures model an already manually lit keypad unless
    # they supply their own ADI peripheral (e.g. audio or keylight tests).
    if not any(a <= 0x8200000c <= b for a,b,_ in v.cpu.mem_regions()):
        v.cpu.mem_map(0x82000000, 0x2000)
        v.put(0x82000004, 1 << 21)
        v.put(0x8200000c, (0x540 << 16) | 0x5000)
    table = [0] * 64
    for pos, key in keys.items():
        table[pos] = key
    # sys_data begins with two 32-bit fields and four uint16_t display fields.
    v.cpu.mem_write(v.addr['sys_data'] + 16, struct.pack('<64H', *table))
    v.put(BASE + 0x2c, EMPTY)


def sample(v, positions, ms, pending=0):
    slots = [0x80 | ((pos >> 3) << 4) | (pos & 7) for pos in positions]
    slots += [0x77] * (4 - len(slots))
    v.put(BASE + 0x2c, int.from_bytes(bytes(slots), 'little'))
    v.put(BASE + 8, pending)
    v.put(v.addr['uptime_ms'], ms)
    v.call('keyboard')


if __name__ == '__main__':
    v = Vita()
    try:
        v.call('schedule', 1)
        setup(v, {18: ord('2'), 19: ord('3'), 20: ord('4'), 34: 4, 36: 0x2b})
        v.put(v.addr['platform'], 0)
        v.put(v.addr['input_owner'], 99)
        def events():
            out = []
            while v.call('input_read', v.buffer, 8) == 8:
                typ, key, ms = struct.unpack('<HHI', v.cpu.mem_read(v.buffer, 8))
                if typ in (1, 2):
                    out.append((typ, key, ms))
            return out
        sample(v, [18], 10, 1)
        assert events() == [(1, ord('2'), 10)]
        sample(v, [19, 18], 50, 2)
        assert events() == [(1, ord('3'), 50)]
        sample(v, [19], 90, 0)  # missed IRQ, no old coordinate in current slot
        assert events() == [(2, ord('2'), 90)]
        sample(v, [], 100, 0)
        assert events() == [(2, ord('3'), 100)]
        sample(v, [20], 110, 1)
        assert events() == [(1, ord('4'), 110)]
        sample(v, [20], 800, 0x100)  # long-key flag is not a second press
        assert events() == []
        sample(v, [], 810, 16)
        assert events() == [(2, ord('4'), 810)]
        # When a sample reports SOS and an electrically earlier action
        # at once, SOS is the modifier, not a late independent key.
        initial = v.light
        sample(v, [34, 36], 820, 3)
        assert v.light == min(100, initial + 10)
        assert events() == [(1, 0x2b, 820)]
        sample(v, [], 830, 16)
        assert events() == [(2, 0x2b, 830)]
        v.put(v.addr['input_owner'], 0)
        # Native TTY: a short press must produce a letter even when the
        # release interrupt disappears, while an actual hold produces a digit.
        sample(v, [18], 900, 1)
        sample(v, [], 950, 0)
        sample(v, [19], 1800, 1)
        sample(v, [19], 2400, 0x100)
        sample(v, [], 2410, 0)
        v.put(v.addr['platform'], 1)
        v.call('refresh')
        assert any('a3' in row[2] for row in v.lines), v.lines
        pixels=memoryview(v.pixels()).cast('H')
        assert v.cursor_x>=0
        assert all(pixels[x*128+y]==0xffff
                   for x in range(v.cursor_x,v.cursor_x+6) for y in range(3,13))
        print('SC6531E matrix: short/held keys, lost release, slot moves, and native TTY passed')
    finally:
        v.close()
