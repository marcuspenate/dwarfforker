#!/usr/bin/env python3
"""Makes the Steam Workshop preview image: the title and the measured freeze, normal vs background.

Usage: tools/workshop-preview.py OUT.png   (1600x900, under Steam's 1 MB preview limit)
"""
import io
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

W, H = 1600, 900
BG, TITLE, TEXT, DIM = (28, 24, 20), (240, 160, 48), (230, 225, 215), (150, 140, 128)
FROZEN, RUNNING = (200, 70, 60), (90, 170, 90)
LIMIT = 1_000_000


def font(size, bold=False):
    pattern = 'DejaVu Sans:bold' if bold else 'DejaVu Sans'
    try:
        path = subprocess.run(['fc-match', '-f', '%{file}', pattern], capture_output=True,
                              text=True, check=True).stdout.strip()
        return ImageFont.truetype(path, size)
    except (OSError, subprocess.CalledProcessError):
        return ImageFont.load_default(size)


def centred(d, y, text, f, fill):
    d.text(((W - d.textlength(text, font=f)) // 2, y), text, font=f, fill=fill)


def main(out):
    img = Image.new('RGB', (W, H), BG)
    d = ImageDraw.Draw(img)
    centred(d, 70, 'dwarfforker', font(130, True), TITLE)
    centred(d, 235, 'Dwarf Fortress autosaves without stopping the game', font(48), TEXT)

    # the measured freeze of one autosave of a 28 MB fort, to scale: 29 s vs about 0.1 s
    left, right, label_w = 150, W - 150, 0
    lf, vf = font(40, True), font(40)
    rows = [('normal autosave', 29.0, FROZEN, 'game frozen 29 s'),
            ('dwarfforker', 0.1, RUNNING, 'frozen about 0.1 s, then keeps running')]
    label_w = max(d.textlength(r[0], font=lf) for r in rows) + 40
    bar_l, bar_r = left + label_w, right
    y = 400
    for label, secs, colour, value in rows:
        d.text((left, y + 8), label, font=lf, fill=TEXT)
        x1 = bar_l + max(8, round((bar_r - bar_l) * secs / 29.0))
        d.rectangle((bar_l, y, x1, y + 64), fill=colour)
        vx = x1 + 24 if x1 + 24 + d.textlength(value, font=vf) < bar_r else bar_l + 24
        d.text((vx, y + 10), value, font=vf, fill=BG if vx < x1 else TEXT)
        y += 130
    centred(d, 690, 'one autosave of a 28 MB fort', font(34), DIM)
    centred(d, 780, 'Linux only  ·  DFHack  ·  test version, testers wanted', font(44, True), TITLE)

    for colours in (None, 256, 128):
        im = img if colours is None else img.quantize(colours, method=Image.Quantize.MEDIANCUT)
        buf = io.BytesIO()
        im.save(buf, 'PNG', optimize=True)
        if buf.tell() < LIMIT:
            Path(out).write_bytes(buf.getvalue())
            return
    sys.exit(f'preview stays over {LIMIT} bytes')


if __name__ == '__main__':
    main(sys.argv[1])
