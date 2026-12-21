#!/usr/bin/env python3
"""Make the menu font atlas: 16x6 cells for ASCII 32..127, 8-bit alpha, followed by 96 advance widths.
usage: make_font_atlas.py font.ttf [out.raw]     (the app expects CW=52, CH=64 exactly)
File layout: CW*16 x CH*6 alpha bytes, then 96 bytes (one advance, in atlas pixels, per glyph)."""
import sys, math
from PIL import Image, ImageDraw, ImageFont
CW, CH, COLS, ROWS = 52, 64, 16, 6
src = sys.argv[1]
out = sys.argv[2] if len(sys.argv) > 2 else 'platform/ios9/fonts/font_atlas.raw'
CAP = 44                                              # wanted capital height in the 64 px cell
size = 80
font = ImageFont.truetype(src, size)
while True:                                           # find the size whose capitals are CAP px tall
    x0, y0, x1, y1 = font.getbbox('H', anchor='ls')
    if -y0 <= CAP or size <= 8: break
    size -= 1; font = ImageFont.truetype(src, size)
cap = -y0
base = (CH + cap) // 2                                # baseline row inside the cell: caps centred
atlas = Image.new('L', (CW * COLS, CH * ROWS), 0)
d = ImageDraw.Draw(atlas)
adv = []
worst = 0
for i in range(96):
    ch = chr(32 + i); c, r = i % COLS, i // COLS
    a = font.getlength(ch)
    bx0, by0, bx1, by1 = font.getbbox(ch, anchor='ls') if ch != ' ' else (0, 0, 0, 0)
    worst = max(worst, bx1)
    d.text((c * CW + 2, r * CH + base), ch, font=font, fill=255, anchor='ls')
    adv.append(min(255, int(math.ceil(a)) + 3))       # 3 px of spacing
assert worst + 2 <= CW, 'a glyph is wider than its cell: %d' % worst
adv[0] = int(font.getlength('H')) // 2 + 4            # space
open(out, 'wb').write(atlas.tobytes() + bytes(adv))
atlas.save(out + '.preview.png')
print('font', src.split('/')[-1], 'size', size, 'cap', cap, 'widest glyph', worst, 'advances', min(adv), '..', max(adv), 'file', CW*COLS*CH*ROWS + 96, 'bytes')
