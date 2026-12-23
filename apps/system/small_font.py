"""Derive a compact alpha font from PiOS's existing OFL Noto glyph table."""
import re
import sys
from pathlib import Path

source = Path(sys.argv[1]).read_text()
rows = re.findall(r'\{([0-9, ]+)\}', source)
assert len(rows) == 95
print('/* Generated from drivers/video/font.h (Noto Sans Mono, OFL). */')
print('static const uint8_t small_glyphs[95][24] = {')
for row in rows:
    packed = list(map(int, row.split(',')))
    assert len(packed) == 36
    bitmap = []
    for y in range(8):
        line = []
        for x in range(5):
            pixels = []
            for sy in range(y * 12 // 8, (y + 1) * 12 // 8):
                for sx in range(x * 6 // 5, (x + 1) * 6 // 5):
                    p = packed[sy * 3 + sx // 2]
                    pixels.append(p & 15 if sx & 1 else p >> 4)
            line.append(max(pixels))
        line.append(0)
        bitmap.extend(line[i] * 16 + line[i + 1] for i in range(0, 6, 2))
    print('    {' + ','.join(map(str, bitmap)) + '},')
print('};')
