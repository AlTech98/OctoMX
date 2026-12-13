#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""[lang-1] Compare two folders of pictures (the fit detector's --shots): which differ, how many pixels.

  compare_shots.py <before dir> <after dir> [--diff <dir>]

Prints one line per picture that differs (size or pixels) and a summary; --diff writes a picture per
difference with the changed pixels in red. Needs Pillow (toolchain/venv).
"""
import os
import sys
from PIL import Image, ImageChops


def main():
    a, b = sys.argv[1], sys.argv[2]
    diffdir = sys.argv[sys.argv.index("--diff") + 1] if "--diff" in sys.argv else None
    same = differ = missing = 0
    for name in sorted(set(os.listdir(a)) | set(os.listdir(b))):
        if not name.endswith(".png"):
            continue
        pa, pb = os.path.join(a, name), os.path.join(b, name)
        if not (os.path.exists(pa) and os.path.exists(pb)):
            print("only in %s: %s" % (a if os.path.exists(pa) else b, name))
            missing += 1
            continue
        ia, ib = Image.open(pa).convert("RGB"), Image.open(pb).convert("RGB")
        if ia.size != ib.size:
            print("size %s -> %s: %s" % (ia.size, ib.size, name))
            differ += 1
            continue
        d = ImageChops.difference(ia, ib)
        box = d.getbbox()
        if not box:
            same += 1
            continue
        n = sum(1 for p in d.getdata() if p != (0, 0, 0))
        print("%6d pixels differ in %s (box %s)" % (n, name, box))
        differ += 1
        if diffdir:
            os.makedirs(diffdir, exist_ok=True)
            out = ib.copy()
            px = out.load()
            for y in range(box[1], box[3]):
                for x in range(box[0], box[2]):
                    if d.getpixel((x, y)) != (0, 0, 0):
                        px[x, y] = (255, 0, 0)
            out.save(os.path.join(diffdir, name))
    print("%d identical, %d differ, %d only in one folder" % (same, differ, missing))
    return 1 if differ or missing else 0


if __name__ == "__main__":
    sys.exit(main())
