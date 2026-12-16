#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/release/mxversion.py: the version names of an OctoMX release, for the scripts. [ver-1]

    mxversion.py shown  6.0.0    -> 6.00     the version people read: title bar (MX_VERSION_STRING), file
                                             names, website, release title; 5.x kept its names: 5.15.0 ->
                                             5.15. Without the patch, as the file names always were
    mxversion.py deb    6.0.1    -> 6.00.1   with the patch when there is one (displayVersion() of the
                                             program, the .deb version): 6.0.0 -> 6.00
    mxversion.py folder 6.0.0    -> 6.0      the top folder inside the Windows and Linux archives:
                                             OctoMX-<folder>-<platform>. Plain numbers, on purpose and for
                                             every release: the updater of every 5.x installs only an
                                             archive holding exactly that folder (v5.15.0
                                             src/api/update_install.cpp:637-643 and 827-847), and a 5.x
                                             copy may update straight to any later release
    mxversion.py tag    6.0.0    -> v6.0.0   the git tag and GitHub release tag
    mxversion.py project [CMakeLists.txt]    the x.y.z of project(OctoMX VERSION ...)
    mxversion.py check <x.y.z> <shown>       exit 0 when the rule gives <shown> (ctest
                                             mxversion_matches_cmake: CMake's MX_VERSION_SHOWN) and the
                                             table of known names holds
    mxversion.py all    6.0.0    -> full=6.0.0 shown=6.00 deb=6.00 folder=6.0 tag=v6.0.0 (for eval)

The rule of the shown version is the one of CMakeLists.txt (MX_VERSION_SHOWN) and of displayVersion()
in src/api/update_check.cpp; ctest mxversion_matches_cmake checks that this file agrees with CMake.
A patch release 6.0.1: shown 6.00 (file names as 6.0.0), deb 6.00.1, folder 6.0. Standard library only.
"""
import re
import sys
from pathlib import Path

_VERSION = re.compile(r"^v?(\d{1,5})\.(\d{1,5})\.(\d{1,5})$")


def parse(full):
    m = _VERSION.match(full.strip())
    if not m:
        raise ValueError(f"not a version x.y.z: {full!r}")
    return tuple(int(x) for x in m.groups())


def shown(full):
    major, minor, _ = parse(full)
    return f"{major}.{minor:02d}" if major >= 6 else f"{major}.{minor}"


def deb(full):
    patch = parse(full)[2]
    return shown(full) + (f".{patch}" if patch else "")


def folder(full):
    major, minor, _ = parse(full)
    return f"{major}.{minor}"


def tag(full):
    return "v%d.%d.%d" % parse(full)


def project(cmakelists=None):
    p = Path(cmakelists) if cmakelists else Path(__file__).resolve().parents[2] / "CMakeLists.txt"
    m = re.search(r"^project\(OctoMX VERSION (\d+\.\d+\.\d+)", p.read_text(encoding="utf-8"), re.M)
    if not m:
        raise ValueError(f"{p}: no project(OctoMX VERSION x.y.z)")
    return m.group(1)


KNOWN = [("5.9.0", "5.9", "5.9", "5.9"), ("5.15.0", "5.15", "5.15", "5.15"), ("6.0.0", "6.00", "6.00", "6.0"),
         ("6.0.1", "6.00", "6.00.1", "6.0"), ("6.1.0", "6.01", "6.01", "6.1"), ("6.10.0", "6.10", "6.10", "6.10"), ("6.11.0", "6.11", "6.11", "6.11"),
         ("6.12.0", "6.12", "6.12", "6.12"), ("7.0.0", "7.00", "7.00", "7.0"),
         ("6.2.0", "6.02", "6.02", "6.2")]   # [pkg-604] 6.10 follows 6.02


def check(full, want):
    bad = [f"{v}: {shown(v)}/{deb(v)}/{folder(v)}, want {s}/{d}/{f}" for v, s, d, f in KNOWN
           if (shown(v), deb(v), folder(v)) != (s, d, f)]
    if shown(full) != want:
        bad.append(f"{full}: shown {shown(full)}, CMake says {want}")
    for b in bad:
        print(f"mxversion: {b}", file=sys.stderr)
    if not bad:
        print(f"mxversion: {full} is {want} here and in CMake, folder {folder(full)}; {len(KNOWN)} known names hold")
    return 1 if bad else 0


def main(argv):
    if len(argv) < 2 or argv[1] in ("-h", "--help"):
        print(__doc__.strip())
        return 0 if len(argv) >= 2 else 2
    cmd = argv[1]
    try:
        if cmd == "project":
            print(project(argv[2] if len(argv) > 2 else None))
            return 0
        if cmd == "check" and len(argv) == 4:
            return check("%d.%d.%d" % parse(argv[2]), argv[3])
        if len(argv) != 3:
            print(f"mxversion: {cmd} wants one version x.y.z", file=sys.stderr)
            return 2
        full = "%d.%d.%d" % parse(argv[2])
        if cmd == "shown":
            print(shown(full))
        elif cmd == "deb":
            print(deb(full))
        elif cmd == "folder":
            print(folder(full))
        elif cmd == "tag":
            print(tag(full))
        elif cmd == "all":
            print(f"full={full} shown={shown(full)} deb={deb(full)} folder={folder(full)} tag={tag(full)}")
        else:
            print(f"mxversion: unknown command {cmd}", file=sys.stderr)
            return 2
    except ValueError as e:
        print(f"mxversion: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
