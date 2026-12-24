#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Draws the 90x90 app icon: a terminal prompt on a green tile. usage: make-icon.py OUT.png"""
import sys
from PIL import Image, ImageDraw

S = 8
im = Image.new('RGBA', (90 * S, 90 * S), (0, 0, 0, 0))
d = ImageDraw.Draw(im)
d.rounded_rectangle((4 * S, 4 * S, 86 * S, 86 * S), 18 * S, fill=(46, 184, 114, 255))
d.line([(24 * S, 28 * S), (42 * S, 45 * S), (24 * S, 62 * S)], fill='white', width=8 * S, joint='curve')
for x, y in ((24, 28), (24, 62)):
    d.ellipse(((x - 4) * S, (y - 4) * S, (x + 4) * S, (y + 4) * S), fill='white')
d.rounded_rectangle((46 * S, 58 * S, 68 * S, 66 * S), 4 * S, fill='white')
im.resize((90, 90), Image.LANCZOS).save(sys.argv[1])
