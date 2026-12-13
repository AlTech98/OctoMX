# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/release/check-deb-depends.py: are the dependencies of the .deb installable on a release?

    python3 -I tools/release/check-deb-depends.py dist/octomx_6.00_amd64.deb \\
        "Ubuntu 24.04=idx/noble/Packages.xz,idx/noble-updates/Packages.xz" "Debian 13=idx/trixie/Packages.xz" ...

Each argument after the .deb is "<name>=<Packages file>[,<Packages file>...]" (plain, .gz or .xz: the
main/binary-amd64 index of the release and of its -updates suite, downloaded from the distribution's
own server; see docs/RELEASE.md). For every clause of Depends (alternatives "a | b") it prints the
package and version each release has, and whether the version relation holds (dpkg's version
comparison, written out below). Exit 0 when every clause is satisfiable on every release given with
"=" and 1 otherwise; a release given with "!=" instead of "=" is one where the package must NOT be
installable (an older release apt has to refuse: Ubuntu 22.04, Debian 12), and the clauses that fail
there are printed. Python 3 standard library and dpkg-deb only.
"""
import gzip
import lzma
import re
import subprocess
import sys


def order(c):
    if c == "~":
        return -1
    if c.isdigit():
        return 0
    if c.isalpha():
        return ord(c)
    return ord(c) + 256


def cmp_part(a, b):
    i = j = 0
    while i < len(a) or j < len(b):
        diff = 0
        while (i < len(a) and not a[i].isdigit()) or (j < len(b) and not b[j].isdigit()):
            ac = order(a[i]) if i < len(a) else 0
            bc = order(b[j]) if j < len(b) else 0
            if ac != bc:
                return ac - bc
            i += 1
            j += 1
        while i < len(a) and a[i] == "0":
            i += 1
        while j < len(b) and b[j] == "0":
            j += 1
        while i < len(a) and a[i].isdigit() and j < len(b) and b[j].isdigit():
            if not diff:
                diff = ord(a[i]) - ord(b[j])
            i += 1
            j += 1
        if i < len(a) and a[i].isdigit():
            return 1
        if j < len(b) and b[j].isdigit():
            return -1
        if diff:
            return diff
    return 0


def split(v):
    epoch, _, rest = v.rpartition(":") if ":" in v else ("0", "", v)
    up, _, rev = rest.rpartition("-") if "-" in rest else (rest, "", "")
    return int(epoch or 0), up, rev


def vcmp(a, b):
    ea, ua, ra = split(a)
    eb, ub, rb = split(b)
    if ea != eb:
        return ea - eb
    return cmp_part(ua, ub) or cmp_part(ra, rb)


def satisfies(have, op, want):
    c = vcmp(have, want)
    return {">=": c >= 0, "<=": c <= 0, ">>": c > 0, "<<": c < 0, "=": c == 0}[op]


def read_index(path):
    raw = open(path, "rb").read()
    if path.endswith(".xz"):
        raw = lzma.decompress(raw)
    elif path.endswith(".gz"):
        raw = gzip.decompress(raw)
    pkgs = {}
    for block in raw.decode("utf-8", "replace").split("\n\n"):
        f = dict(re.findall(r"^(Package|Version|Architecture|Provides): (.*)$", block, re.M))
        if "Package" not in f or f.get("Architecture") not in ("amd64", "all"):
            continue
        pkgs.setdefault(f["Package"], []).append(f["Version"])
        for prov in f.get("Provides", "").split(","):
            m = re.match(r"\s*([^\s(]+)(?:\s*\(\s*=\s*([^)\s]+)\))?", prov)
            if m and m.group(1):
                pkgs.setdefault(m.group(1), []).append(m.group(2) or "provided")
    return pkgs


def main():
    if len(sys.argv) < 3:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    depends = subprocess.run(["dpkg-deb", "-f", sys.argv[1], "Depends"], capture_output=True, check=True).stdout.decode().strip()
    clauses = [c.strip() for c in depends.split(",") if c.strip()]
    releases = []
    for arg in sys.argv[2:]:
        neg = "!=" in arg
        name, files = arg.split("!=" if neg else "=", 1)
        idx = {}
        for f in files.split(","):
            for k, v in read_index(f).items():
                idx.setdefault(k, []).extend(v)
        releases.append((name, neg, idx))
    ok = True
    print(f"Depends of {sys.argv[1].rsplit('/', 1)[-1]}:")
    for name, neg, idx in releases:
        failed = []
        for clause in clauses:
            found = []
            good = False
            for alt in clause.split("|"):
                m = re.match(r"\s*([^\s(]+)\s*(?:\(\s*(>=|<=|>>|<<|=)\s*([^)\s]+)\s*\))?", alt)
                pkg, op, want = m.group(1), m.group(2), m.group(3)
                versions = idx.get(pkg, [])
                real = [v for v in versions if v != "provided"]
                best = None
                if real:
                    best = real[0]
                    for v in real[1:]:
                        if vcmp(v, best) > 0:
                            best = v
                if not op and versions:
                    good = True
                elif op and best and satisfies(best, op, want):
                    good = True
                found.append(f"{pkg} {best or ('(virtual)' if versions else 'MISSING')}")
            if not good:
                failed.append(f"{clause}: has {', '.join(found)}")
            print(f"  {name:<14} {'ok  ' if good else 'NO  '} {clause:<28} {', '.join(found)}")
        if neg:
            if failed:
                print(f"{name}: not installable, as it must be ({len(failed)} clause(s) fail): " + "; ".join(failed))
            else:
                print(f"{name}: FAIL: every clause is satisfiable, but this release must be refused")
                ok = False
        elif failed:
            print(f"{name}: FAIL: " + "; ".join(failed))
            ok = False
        else:
            print(f"{name}: every dependency is satisfiable")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
