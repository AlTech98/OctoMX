#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# [theme-1] Compare two folders of PNG pictures pixel by pixel (the same file names in both).
#   same.py <before-dir> <after-dir> [--diff <dir>]
# Prints one line per picture that differs (size or the number of differing pixels and their bounding
# box), the pictures that exist in only one folder, and a summary. Exit code 0 when every common
# picture is identical. --diff writes a mask (differing pixels red on gray) per differing picture.
import os
import sys

from PIL import Image, ImageChops


def main(argv):
    if len(argv) < 3:
        print(__doc__ or "usage: same.py <before> <after> [--diff <dir>]")
        return 2
    a_dir, b_dir = argv[1], argv[2]
    diff_dir = argv[argv.index("--diff") + 1] if "--diff" in argv else None
    if diff_dir:
        os.makedirs(diff_dir, exist_ok=True)
    a = {f for f in os.listdir(a_dir) if f.endswith(".png")}
    b = {f for f in os.listdir(b_dir) if f.endswith(".png")}
    same = differ = 0
    for name in sorted(a & b):
        ia = Image.open(os.path.join(a_dir, name)).convert("RGBA")
        ib = Image.open(os.path.join(b_dir, name)).convert("RGBA")
        if ia.size != ib.size:
            print(f"DIFFERENT SIZE {name}: {ia.size} -> {ib.size}")
            differ += 1
            continue
        if ia.tobytes() == ib.tobytes():
            same += 1
            continue
        # every channel counts (getbbox() of an RGBA picture looks at the alpha channel only)
        d = ImageChops.difference(ia, ib)
        box = ImageChops.add(ImageChops.add(*d.split()[:2]), ImageChops.add(*d.split()[2:])).getbbox()
        n = sum(1 for px in (d.get_flattened_data() if hasattr(d, "get_flattened_data") else d.getdata()) if px != (0, 0, 0, 0))
        print(f"DIFFERENT {name}: {n} pixels in {box}")
        differ += 1
        if diff_dir:
            mask = ia.convert("L").convert("RGB")
            px = mask.load()
            dd = d.load()
            for y in range(box[1], box[3]):
                for x in range(box[0], box[2]):
                    if dd[x, y] != (0, 0, 0, 0):
                        px[x, y] = (255, 0, 0)
            mask.save(os.path.join(diff_dir, name))
    for name in sorted(a - b):
        print(f"ONLY BEFORE {name}")
    for name in sorted(b - a):
        print(f"ONLY AFTER {name}")
    print(f"{same} identical, {differ} different, {len(a - b)} only before, {len(b - a)} only after")
    return 0 if differ == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
