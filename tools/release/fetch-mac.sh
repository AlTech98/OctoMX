#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# [mac-1] tools/release/fetch-mac.sh <run id> [--from arm64|x86_64] [--dist <dir>] [--keep] [--any-commit]
#
# Fetches the macOS package that the "macOS" workflow (.github/workflows/macos.yml) built for a
# release commit, checks it here on Linux, and puts the archive into dist/ (default) so that
# tools/release.sh lists it in SHA256SUMS before signing. Needs the gh CLI (read access).
#   1. the run must be complete and green, and so must EVERY job of it (its latest attempt): for
#      both kinds of Mac the build job and every test part of tools/mac/test-parts.txt [macci-1]
#      (runs before macci-1: the one job per kind of Mac)
#   2. downloads the artifact octomx-macos-package-built-on-<arch> (default: arm64, else x86_64;
#      both runners build the same universal app, each tested on its own kind of Mac; the arm64 one
#      is published: built with the newer Xcode of macos-26, and its live test ran on Apple Silicon)
#   3. the commit the package was built from (package-info.txt) must be HEAD of this checkout
#      (--any-commit: only a warning); the archive must be the one package.sh recorded, and (runs
#      since macci-1) the very archive the live test part of that kind of Mac ran (its SHA-256 in
#      the part's logs); tests that passed only on the second try are listed
#   4. the archive name must carry this checkout's version (OctoMX-<X.YY>-macos-universal.zip, 6.00)
#   5. unpacks it (symbolic links kept), lists the structure, checks every file and link against
#      MANIFEST.txt (tools/mac/check-manifest.py), reads Info.plist back and prints the
#      signature lines that the run recorded (package-info.txt)
# Work files in build/mac-fetch/<run id>/ (deleted unless --keep).
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
RUN=${1:?usage: tools/release/fetch-mac.sh <run id> [--from arm64|x86_64] [--dist dir] [--keep] [--any-commit]}
shift
FROM=""; DIST=$ROOT/dist; KEEP=0; ANY_COMMIT=0
while [ $# -gt 0 ]; do
  case "$1" in
    --from) FROM=$2; shift 2 ;;
    --dist) DIST=$2; shift 2 ;;
    --keep) KEEP=1; shift ;;
    --any-commit) ANY_COMMIT=1; shift ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done
case "$FROM" in ''|arm64|x86_64) ;; *) echo "--from arm64 or x86_64" >&2; exit 2 ;; esac
W=$ROOT/build/mac-fetch/$RUN
rm -rf "$W"; mkdir -p "$W" "$DIST"
VFULL=$(sed -n 's/^project(OctoMX VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
VS=$(python3 -I "$ROOT/tools/release/mxversion.py" shown "$VFULL")   # [ver-1] the file name's version: 6.00
HEAD=$(git -C "$ROOT" rev-parse HEAD)
refuse() { echo "REFUSED: $*" >&2; exit 1; }

# 1. the run and every job of it
gh run view "$RUN" --json status,conclusion,headSha,jobs > "$W/run.json"
read -r STATUS CONCL SHA < <(python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1])); print(d["status"], d["conclusion"] or "-", d["headSha"])' "$W/run.json")
echo "run $RUN: $STATUS / $CONCL, workflow commit $SHA"
[ "$STATUS" = completed ] && [ "$CONCL" = success ] || refuse "the run is not complete and green (a failed job, or one no runner took: gh run rerun $RUN --failed, when it has ended)"
PARTS=$(python3 -I "$ROOT/tools/mac/test-parts.py" parts-json)
LIVE_PART=$(python3 -I - "$ROOT/tools/mac/test-parts.txt" <<'PY'
import sys
for line in open(sys.argv[1], encoding='utf-8'):
    c = line.rstrip('\n').split('\t')
    if c[0] == 'part' and len(c) > 2 and any(t.startswith('run=') and 'live' in t[4:].split(',') for t in c[2].split()):
        print(c[1]); break
PY
)
LAYOUT=$(python3 -I - "$W/run.json" "$PARTS" <<'PY'
import json, re, sys
d = json.load(open(sys.argv[1])); parts = json.loads(sys.argv[2])
jobs = d['jobs']
bad = [j for j in jobs if j.get('conclusion') != 'success']
for j in jobs:
    print('  job %-40s %s' % (j['name'], j.get('conclusion') or j.get('status')), file=sys.stderr)
if bad:
    print('jobs that are not green: ' + ', '.join('%s (%s)' % (j['name'], j.get('conclusion') or j.get('status')) for j in bad), file=sys.stderr)
    print('BAD'); sys.exit()
names = [j['name'] for j in jobs]
new = any(re.match(r'^(arm64|x86_64) / Test part ', n) for n in names)
want = []
for a in ('arm64', 'x86_64'):
    if new:
        want.append('%s / Build, package' % a)
        want += ['%s / Test part %s' % (a, p) for p in parts]
    else:
        want.append('Build (universal) and test on %s' % a)
missing = [w for w in want if w not in names]
if missing:
    print('missing jobs (every part of tools/mac/test-parts.txt must have run on both kinds of Mac): ' + ', '.join(missing), file=sys.stderr)
    print('BAD'); sys.exit()
print('parts' if new else 'single')
PY
)
case "$LAYOUT" in
  parts) echo "every job green: for arm64 and x86_64 the build job and the test parts $(echo "$PARTS" | tr -d '[]"' | tr ',' ' ')" ;;
  single) echo "every job green (a run from before the test parts: one job per kind of Mac)" ;;
  *) refuse "not every job of the run is green, or a job is missing. A job that failed, or was cancelled because no
         runner took it (\"The job was not acquired by Runner\": GitHub had no Mac free), is repeated with
         gh run rerun $RUN --failed; then run this again" ;;
esac

# 2. the artifact
ARTS=$(gh api "repos/{owner}/{repo}/actions/runs/$RUN/artifacts?per_page=100" --paginate --jq '.artifacts[] | select(.expired | not) | .name')
for a in ${FROM:-arm64 x86_64}; do
  if grep -qx "octomx-macos-package-built-on-$a" <<<"$ARTS"; then FROM=$a; break; fi
done
[ -n "$FROM" ] && grep -qx "octomx-macos-package-built-on-$FROM" <<<"$ARTS" || refuse "no package artifact in run $RUN: $(echo $ARTS)"
gh run download "$RUN" -n "octomx-macos-package-built-on-$FROM" -D "$W/art"
ZIP=$(ls "$W"/art/OctoMX-*-macos-*.zip | head -n 1)
NAME=$(basename "$ZIP" .zip)
ZSHA=$(sha256sum "$ZIP" | cut -d' ' -f1)
echo "artifact octomx-macos-package-built-on-$FROM: $(basename "$ZIP"), $(du -h "$ZIP" | cut -f1), sha256 $ZSHA"

# 3. the commit, the archive the build recorded, the archive the live test ran
INFO=$W/art/package-info.txt
BUILT=$(sed -n 's/^commit: //p' "$INFO" 2>/dev/null | head -n 1)
if [ -n "$BUILT" ]; then
  if [ "$BUILT" = "$HEAD" ]; then echo "built from $BUILT = HEAD of this checkout"
  elif [ $ANY_COMMIT = 1 ]; then echo "WARNING: the package was built from $BUILT, this checkout is at $HEAD (--any-commit)"
  else refuse "the package was built from $BUILT, this checkout is at $HEAD (--any-commit to take it anyway)"; fi
else
  [ "$SHA" = "$HEAD" ] && echo "workflow commit = HEAD of this checkout" || echo "WARNING: the run built $SHA, this checkout is at $HEAD (a package from before the commit line)"
fi
RSHA=$(sed -n 's/^sha256: \([0-9a-f]*\) .*/\1/p' "$INFO" 2>/dev/null | head -n 1)
if [ -n "$RSHA" ]; then
  [ "$RSHA" = "$ZSHA" ] && echo "archive = the one package.sh made (package-info.txt)" || refuse "the archive's SHA-256 is not the one in package-info.txt ($RSHA)"
fi
if [ "$LAYOUT" = parts ]; then
  # the logs of the latest attempt of every test part (small): the live test's archive and the retried tests
  gh run download "$RUN" -p "octomx-macos-logs-*-part-*" -D "$W/logs" > /dev/null
  [ -n "$LIVE_PART" ] || refuse "no part of tools/mac/test-parts.txt runs the live test"
  LIVE=$(ls -d "$W/logs/octomx-macos-logs-$FROM-part-$LIVE_PART-attempt"* 2>/dev/null | sed 's/.*-attempt//' | sort -n | tail -n 1)
  [ -n "$LIVE" ] || refuse "no logs of the live test part $LIVE_PART on $FROM"
  T=$(find "$W/logs/octomx-macos-logs-$FROM-part-$LIVE_PART-attempt$LIVE" -name tested-package.txt | head -n 1)
  [ -n "$T" ] || refuse "the live test part $LIVE_PART on $FROM (attempt $LIVE) recorded no tested-package.txt"
  TSHA=$(sed -n 's/^sha256: //p' "$T" | head -n 1)
  [ "$TSHA" = "$ZSHA" ] && echo "archive = the one the live test ran (part $LIVE_PART on $FROM, attempt $LIVE)" \
    || refuse "the live test on $FROM ran another archive ($TSHA)"
  for a in arm64 x86_64; do
    for p in $(echo "$PARTS" | tr -d '[]"' | tr ',' ' '); do
      d=$(ls -d "$W/logs/octomx-macos-logs-$a-part-$p-attempt"* 2>/dev/null | sort -V | tail -n 1)
      [ -n "$d" ] || { echo "note: no logs of part $p on $a"; continue; }
      find "$d" -name 'retried-*.txt' -size +0 -exec cat {} + 2>/dev/null | while IFS=$'\t' read -r t why; do
        echo "PASSED ON THE SECOND TRY: $t (part $p on $a, attempt $(basename "$d" | sed 's/.*-attempt//'); first try: $why)"
      done
    done
  done
fi

# 4. the version
case "$NAME" in OctoMX-$VS-macos-*) echo "version $VS: matches this checkout" ;; *) refuse "the archive is $NAME, this checkout is version $VS" ;; esac

# 5. structure, manifest, Info.plist, signature
python3 -I - "$ZIP" "$W/unpacked" <<'PY'
import os, stat, sys, zipfile
zf, dest = zipfile.ZipFile(sys.argv[1]), sys.argv[2]
links = files = 0
for i in zf.infolist():
    if i.filename.startswith('__MACOSX/'):
        continue
    p = os.path.join(dest, i.filename)
    if os.path.relpath(p, dest).startswith('..'):
        raise SystemExit('unsafe path ' + i.filename)
    mode = i.external_attr >> 16
    if stat.S_ISLNK(mode):
        os.makedirs(os.path.dirname(p), exist_ok=True)
        os.symlink(zf.read(i).decode(), p)
        links += 1
    elif i.is_dir():
        os.makedirs(p, exist_ok=True)
    else:
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'wb') as f:
            f.write(zf.read(i))
        if mode & 0o111:
            os.chmod(p, 0o755)
        files += 1
print('unpacked: %d files, %d symbolic links' % (files, links))
PY
P=$W/unpacked/$NAME
echo "top folder: $(ls "$W/unpacked" | tr '\n' ' ')"
echo "package folder: $(ls "$P" | tr '\n' ' ')"
echo "bundle: $(cd "$P/OctoMX.app/Contents" && ls | tr '\n' ' ')"
echo "frameworks: $(cd "$P/OctoMX.app/Contents/Frameworks" && ls | tr '\n' ' ')"
echo "plugins: $(cd "$P/OctoMX.app/Contents/PlugIns" && find . -type f | sed 's|^\./||' | sort | tr '\n' ' ')"
python3 -I "$ROOT/tools/mac/check-manifest.py" "$P"
python3 -I - "$P/OctoMX.app/Contents/Info.plist" "$VS" "$VFULL" <<'PY' || refuse "Info.plist does not carry this version"
import plistlib, sys
d = plistlib.load(open(sys.argv[1], 'rb'))
# [ver-1] the version people read (6.00) and the full one (6.0.0), as CMake writes them (src/app/res/Info.plist.in)
if (d.get('CFBundleShortVersionString'), d.get('CFBundleVersion')) != (sys.argv[2], sys.argv[3]):
    sys.exit('Info.plist versions %s / %s, this checkout %s / %s' % (d.get('CFBundleShortVersionString'), d.get('CFBundleVersion'), sys.argv[2], sys.argv[3]))
for k in ('CFBundleIdentifier', 'CFBundleName', 'CFBundleExecutable', 'CFBundleShortVersionString', 'CFBundleVersion',
          'LSMinimumSystemVersion', 'NSHighResolutionCapable', 'NSLocalNetworkUsageDescription'):
    print('Info.plist %s = %s' % (k, d.get(k)))
print('Info.plist URL schemes = %s' % [s for t in d.get('CFBundleURLTypes', []) for s in t.get('CFBundleURLSchemes', [])])
print('Info.plist document types = %s' % [c for t in d.get('CFBundleDocumentTypes', []) for c in t.get('LSItemContentTypes', [])])
PY
[ -f "$INFO" ] && sed -n '/^--- codesign --verify/,$p' "$INFO" | head -n 20
cp "$ZIP" "$DIST/"
# [crash-1] the symbol file of this package stays beside the release (tools/crash-names.py), never uploaded
if [ -f "$W/art/octomx.dSYM.zip" ]; then
  mkdir -p "$DIST/OctoMX-$VS-symbols" && cp "$W/art/octomx.dSYM.zip" "$DIST/OctoMX-$VS-symbols/"
fi
echo "copied to $DIST/$(basename "$ZIP"): tools/release.sh lists it in SHA256SUMS (same version), then signs"
[ $KEEP = 1 ] || rm -rf "$W"
