#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/release/check-assets.py <dist dir> <version x.y.z> [--partial]   [ver-1]

Checks the release assets (the files listed in <dist>/SHA256SUMS) the way the updater of every 5.x
(5.2 ... 5.15) will see them, so that a 5.x copy can update itself straight to this release:

  * v5.15.0 src/api/update_download.cpp:80-88: it asks for the asset "OctoMX-<major>.<minor>-<platform>.<ext>"
    with plain numbers (6.0.0 -> OctoMX-6.0-win64.zip), and when there is none it takes the FIRST
    asset whose name matches ^OctoMX-[0-9.]+-<platform>\\.(zip|tar\\.xz)$ (zip for win64 and macOS,
    tar.xz for Linux; isPackageArchiveName(), v5.15.0 src/api/update_install.cpp:645-651). From 6.00
    on the files are named with the shown version (OctoMX-6.00-win64.zip), so the fallback decides:
    exactly one asset per platform may match.
  * v5.15.0 src/api/update_install.cpp:637-643 and 827-847: the archive must hold exactly one top
    folder "OctoMX-<major>.<minor>-<platform>" with plain numbers (OctoMX-6.0-win64), whose
    MANIFEST.txt has "version <x.y.z>" and "platform <platform>". The macOS archive, which no 5.x
    installs (v5.15.0 src/ui/update_ui.cpp:577-583), holds the folder named as the file
    (OctoMX-6.00-macos-universal, tools/mac/package.sh).

Every platform: at most one matching asset, named as tools/release/mxversion.py says, with that one
folder and manifest. win64 and linux-x86_64 must be there (unless --partial: a test release with one
platform); macOS (fetched from CI) is checked when present. Exit 0 when all holds.
"""
import re
import sys
import tarfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mxversion  # noqa: E402

PLATFORMS = {"win64": "zip", "linux-x86_64": "tar.xz", "macos-universal": "zip"}
REQUIRED = ("win64", "linux-x86_64")


def pattern_5x(platform):
    ext = r"\.zip" if PLATFORMS[platform] == "zip" else r"\.tar\.xz"
    return re.compile(r"^OctoMX-[0-9.]+-" + re.escape(platform) + ext + r"$")


def archive_names(path):
    if path.name.endswith(".zip"):
        with zipfile.ZipFile(path) as z:
            return [(n, z.read(n).decode("utf-8", "replace") if n.endswith("/MANIFEST.txt") and n.count("/") == 1 else None)
                    for n in z.namelist()]
    out = []
    with tarfile.open(path, "r:xz") as t:
        for m in t:
            text = None
            if m.isfile() and m.name.count("/") == 1 and m.name.endswith("/MANIFEST.txt"):
                text = t.extractfile(m).read().decode("utf-8", "replace")
            out.append((m.name, text))
    return out


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--")]
    partial = "--partial" in argv
    if len(args) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    dist, full = Path(args[0]), args[1]
    shown, folder = mxversion.shown(full), mxversion.folder(full)
    sums = dist / "SHA256SUMS"
    if not sums.is_file():
        print(f"FAIL no {sums}")
        return 1
    assets = [line.split(None, 1)[1].lstrip("*").strip() for line in sums.read_text(encoding="utf-8").splitlines() if line.strip()]
    bad = 0
    for platform, ext in PLATFORMS.items():
        rx = pattern_5x(platform)
        hits = [a for a in assets if rx.match(a)]
        want_file = f"OctoMX-{shown}-{platform}.{ext}"
        # Windows and Linux: the plain numbers a 5.x installs; macOS: no 5.x installs there (v5.15.0
        # src/ui/update_ui.cpp:577-583, it names the file), the folder is named as the file (tools/mac/package.sh)
        want_dir = f"OctoMX-{shown if platform.startswith('macos') else folder}-{platform}"
        if not hits:
            if platform in REQUIRED and not partial:
                print(f"FAIL {platform}: no asset matches the 5.x pattern {rx.pattern}")
                bad += 1
            else:
                print(f"INFO {platform}: no asset (not part of this run)")
            continue
        if len(hits) > 1:
            print(f"FAIL {platform}: {len(hits)} assets match the 5.x pattern, a 5.x takes the first one: {', '.join(hits)}")
            bad += 1
            continue
        name = hits[0]
        if name != want_file:
            print(f"FAIL {platform}: the asset is {name}, this version's name is {want_file}")
            bad += 1
            continue
        entries = archive_names(dist / name)
        tops = sorted({n.split("/", 1)[0] for n, _ in entries if n.strip("/")})
        if tops != [want_dir]:
            print(f"FAIL {platform}: {name} holds {', '.join(tops) or 'nothing'} at the top, a 5.x wants exactly the folder {want_dir}")
            bad += 1
            continue
        manifest = next((text for n, text in entries if text is not None), None)
        lines = (manifest or "").splitlines()   # (macOS: MANIFEST.txt beside OctoMX.app, tools/mac/manifest.sh)
        if f"version {full}" not in lines or f"platform {platform}" not in lines:
            print(f"FAIL {platform}: {want_dir}/MANIFEST.txt does not say version {full} and platform {platform}")
            bad += 1
            continue
        print(f"OK   {platform}: {name}, the only asset of the 5.x pattern, one folder {want_dir}, MANIFEST.txt version {full}")
    others = [a for a in assets if not any(pattern_5x(p).match(a) for p in PLATFORMS)]
    for a in others:
        print(f"INFO other asset: {a} (no 5.x takes it)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
