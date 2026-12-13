#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""[lang-1] Is every shipped translation current with the source?

  check_current.py [--root <checkout>] [--lupdate <path>] [--keep <dir>]

Copies each translations/octomx_<lang>.ts to a temporary folder, runs lupdate on the copy as
tools/lang-update.sh does (lupdate -silent -locations none -I src -I src/api src/ui src/app -ts <copy>, but
without -no-obsolete, so a text gone from the source stays as "obsolete" / "vanished") and compares the copy
with the original. It fails, listing context and source, when the copy has
  - a new message (a text of the source the .ts does not have yet),
  - a message unfinished that the original has finished (lupdate matched a changed text to an old one),
  - an obsolete or vanished message (a text of the .ts the source no longer has),
  - lost a message of the original.
The fix is tools/lang-update.sh, then translating what it brought (tools/lang/check_ts.py lists it).
octomx_en.ts holds only plural forms: its other messages are unfinished on purpose and only a change counts.
The generated catalogs src/ui/kit/core_texts_gen.h and schema_texts_gen.h are inputs of lupdate; that they
are current with src/core and the settings schema is collect.py --check (tools/lang/check_all.sh, the ctest lang_checks).
What it cannot see: a text whose wording changed but that lupdate still maps to the old translation (it
marks those unfinished, which is caught; an unchanged source with a changed meaning is not), and texts
outside src/ui and src/app that do not go through the generated catalogs.
--lupdate: the lupdate to run (default: $QT_LINUX_DIR/bin/lupdate when it exists, else lupdate on PATH).
--keep: write the updated copies there (to look at them) instead of a temporary folder.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


def text_of(el):
    return "".join(el.itertext()) if el is not None else ""


def messages(path):
    """(context, source, comment) -> translation type ('' when finished)"""
    out = {}
    for ctx in ET.parse(path).getroot().iter("context"):
        cname = text_of(ctx.find("name"))
        for msg in ctx.iter("message"):
            tr = msg.find("translation")
            key = (cname, text_of(msg.find("source")), text_of(msg.find("comment")))
            out[key] = (tr.get("type") if tr is not None else "unfinished") or ""
    return out


def compare(orig, new, lang):
    """the problems of one language: list of (kind, context, source, comment)"""
    problems = []
    for key, t in new.items():
        if key not in orig:
            problems.append(("new", ) + key)
        elif t in ("obsolete", "vanished"):
            problems.append((t, ) + key)
        elif t == "unfinished" and (orig[key] != "unfinished" or lang != "en"):
            problems.append(("unfinished", ) + key)
    for key in orig:
        if key not in new:
            problems.append(("lost", ) + key)
    return problems


def default_lupdate():
    qt = os.environ.get("QT_LINUX_DIR")
    if qt and os.access(os.path.join(qt, "bin", "lupdate"), os.X_OK):
        return os.path.join(qt, "bin", "lupdate")
    return shutil.which("lupdate") or "lupdate"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")))
    ap.add_argument("--lupdate", default=None)
    ap.add_argument("--keep")
    ap.add_argument("--ts-dir", help="check the .ts files of this folder instead of <root>/translations (tests)")
    ap.add_argument("--max-problems", type=int, default=60)
    a = ap.parse_args()
    lupdate = a.lupdate or default_lupdate()
    tdir = a.ts_dir or os.path.join(a.root, "translations")
    files = sorted(f for f in os.listdir(tdir) if re.match(r"octomx_.+\.ts$", f))
    if not files:
        print("no translations/octomx_*.ts in %s" % tdir, file=sys.stderr)
        return 1
    with tempfile.TemporaryDirectory(prefix="octomx-ts-") as tmp:
        work = os.path.abspath(a.keep) if a.keep else tmp
        os.makedirs(work, exist_ok=True)
        copies = []
        for f in files:
            shutil.copyfile(os.path.join(tdir, f), os.path.join(work, f))
            copies.append(os.path.join(work, f))
        cmd = [lupdate, "-silent", "-locations", "none", "-I", "src", "-I", "src/api", "src/ui", "src/app", "-ts"] + copies
        r = subprocess.run(cmd, cwd=a.root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
        if r.returncode != 0:
            print("lupdate failed (%d): %s\n%s" % (r.returncode, " ".join(cmd), r.stdout), file=sys.stderr)
            return 1
        failed = False
        for f in files:
            lang = f[len("octomx_"):-3]
            problems = compare(messages(os.path.join(tdir, f)), messages(os.path.join(work, f)), lang)
            print("%-6s %s" % (lang, "current" if not problems else "%d message(s) not current with the source:" % len(problems)))
            for kind, ctx, src, comment in problems[:a.max_problems]:
                print("  %-10s %s: %s%s" % (kind, ctx, src[:90].replace("\n", " "), " (%s)" % comment if comment else ""))
            if len(problems) > a.max_problems:
                print("  ... %d more" % (len(problems) - a.max_problems))
            failed = failed or bool(problems)
    if failed:
        print("run tools/lang-update.sh, then translate what tools/lang/check_ts.py lists")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
