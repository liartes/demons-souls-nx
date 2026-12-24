#!/usr/bin/env python3
"""Makes src/platform/nx_screen_font.h: DejaVu Sans Mono (Bitstream Vera licence: free to embed) as 8-bit coverage
bitmaps, ASCII 32-126, at two sizes, for the start's screen (nx_screen.c). python3 tools/police_ecran.py [ttf]"""
import sys
from PIL import Image, ImageDraw, ImageFont
ttf = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
out = ["/* nx_screen_font.h -- made by tools/police_ecran.py from DejaVu Sans Mono (Bitstream Vera licence). */",
       "#pragma once", "#include <stdint.h>"]
for name, px in (("big", 44), ("small", 28)):
    f = ImageFont.truetype(ttf, px)
    asc, desc = f.getmetrics()
    w = int(round(f.getlength("M"))); h = asc + desc
    data = bytearray()
    for c in range(32, 127):
        im = Image.new("L", (w, h), 0)
        ImageDraw.Draw(im).text((0, 0), chr(c), font=f, fill=255)
        data += im.tobytes()
    out.append("#define NX_FONT_%s_W %d\n#define NX_FONT_%s_H %d" % (name.upper(), w, name.upper(), h))
    out.append("static const uint8_t k_font_%s[95 * %d * %d] = {" % (name, w, h))
    for i in range(0, len(data), 32): out.append("    " + ",".join(str(b) for b in data[i:i + 32]) + ",")
    out.append("};")
open("src/platform/nx_screen_font.h", "w").write("\n".join(out) + "\n")
