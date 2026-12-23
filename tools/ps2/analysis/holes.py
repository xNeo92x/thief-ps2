#!/usr/bin/env python3
"""holes.py PNG...: single pixels that do not fit their eight neighbours (gaps between
polygons) in pictures taken with gsshot.sh. Needs numpy and pillow."""
import sys
import numpy as np
from PIL import Image

if len(sys.argv) < 2: sys.exit(__doc__)
for f in sys.argv[1:]:
    a = np.asarray(Image.open(f).convert('RGB')).astype(int).sum(2)[:424]   # without the status bar
    h, w = a.shape; p = np.pad(a, 2, mode='edge')
    near = np.stack([p[2 + y:2 + y + h, 2 + x:2 + x + w] for y in (-1, 0, 1) for x in (-1, 0, 1) if x or y]); lo, hi = near.min(0), near.max(0)
    for name, hit, ref in (('dark', (a < lo * 0.35) & (lo - a > 25), lo), ('bright', (a > hi * 1.9) & (a - hi > 14), hi)):
        ys, xs = np.nonzero(hit); print(f, name, len(ys), 'at x,y (brightness, neighbours):', ' '.join('%d,%d (%d, %d)' % (x, y, a[y, x], ref[y, x]) for y, x in zip(ys[:14], xs[:14])))
