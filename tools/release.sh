#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/release.sh: build, package and verify the OctoMX release in one command.
#
#   tools/release.sh [--reuse] [--no-verify] [--skip-linux] [--skip-win] [--xvnc N]
#                    [--out DIR] [--version X.Y.Z] [--src DIR] [--test-hooks]
#
#     --reuse       keep existing build/release-{linux,win} trees (incremental rebuild) instead of
#                   wiping and configuring them fresh (the default; use for iterating on scripts)
#     --no-verify   build + package only (skip the wine / env -i runs and the import/ldd checks)
#     --skip-linux / --skip-win   only do one platform
#     --xvnc N      X display number for the wine runs (default: first free of 91..99)
#     --out DIR     [upd-1] everything under DIR (DIR/linux, DIR/win build trees, DIR/log, DIR/dist)
#                   instead of build/release-{linux,win}, build/release and dist/ (test releases)
#     --version V   [upd-1] build with version V instead of project() (tools/release/version-override.cmake;
#                   the update end-to-end test makes its "newer" package B this way)
#     --test-hooks  [ren-1] packages WITH the test hooks (MX_TEST_HOOKS=ON), never signed or verified,
#                   only for tests/update_e2e/e2e.sh --throwaway-key (needs --out; NEVER publish them)
#     --src DIR     [upd-1] build from this copy of the source (tools/make-source-tree.sh), e.g. a
#                   snapshot taken while other people edit the checkout; packaging files come from here
#
# Produces (version from the top-level CMakeLists project() VERSION; [ver-1] the names come from
# tools/release/mxversion.py: <v> the shown version "6.00", <d> the folder version "6.0"):
#   dist/OctoMX-<d>-win64/            + dist/OctoMX-<v>-win64.zip (holding the folder OctoMX-<d>-win64/)
#   dist/OctoMX-<d>-linux-x86_64/     + dist/OctoMX-<v>-linux-x86_64.tar.xz (holding OctoMX-<d>-linux-x86_64/)
#                                    The folder inside keeps the plain numbers in every release: the
#                                    updater of every 5.x installs only an archive with exactly that
#                                    folder (v5.15.0 src/api/update_install.cpp:637-643, 827-847) and
#                                    finds the archive by the pattern OctoMX-<digits and dots>-<platform>
#                                    (v5.15.0 src/api/update_download.cpp:80-88, update_install.cpp:645-651);
#                                    the step "release assets" checks that exactly one asset per platform
#                                    matches that pattern and holds that folder
#   dist/octomx_<v>_amd64.deb        [pkg-1] Debian / Ubuntu package of the same files (tools/release/pack-deb.sh);
#                                    with tools/release/files/deb/octomx-archive-keyring.asc (or $MX_APT_KEYRING)
#                                    it also sets up the OctoMX APT repository (tools/release/apt-repo.py)
#   dist/SHA256SUMS                  (sha256 of the archives and the .deb)
#   dist/SHA256SUMS.sig              [upd-1] Ed25519 signature of SHA256SUMS (tools/release/sign.sh) with
#                                    keys/release_ed25519.pem or $MX_RELEASE_KEY; without a key the
#                                    release is built UNSIGNED (said loudly) and is never self-installed
#   MANIFEST.txt in each package     [upd-1] sha256, size, path of every file (tools/release/manifest.sh)
#   build/release/symbols/           split debug info of octomx / octomx.exe (not shipped)
#   dist/OctoMX-<v>-symbols/         [crash-1] the same files kept beside the release: tools/crash-names.py
#                                    turns a problem report into function names with them. NEVER upload them
#   build/release/*.log              every step's log; build/release/summary.txt the evidence
# Environment: MX_RELEASE_JOBS (parallel build jobs, default 8), MX_APT_KEYRING (public key of the APT
# repository for the .deb, default tools/release/files/deb/octomx-archive-keyring.asc; a release
# without it fails, unless MX_DEB_NO_REPO=1 builds a .deb that does not add the repository).
# Exit status 0 only when every enabled build, package and verification step passed.
# Details: docs/RELEASE.md.
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT/toolchain/env.sh"
cd "$ROOT"

REUSE=0; VERIFY=1; DO_LINUX=1; DO_WIN=1; XVNC=""; OUT=""; VOVERRIDE=""; SRC=$ROOT; HOOKS=OFF
while [ $# -gt 0 ]; do
  case "$1" in
    --reuse) REUSE=1 ;;
    --no-verify) VERIFY=0 ;;
    --skip-linux) DO_LINUX=0 ;;
    --skip-win) DO_WIN=0 ;;
    --xvnc) XVNC=$2; shift ;;
    --out) OUT=$(realpath -m "$2"); shift ;;
    --version) VOVERRIDE=$2; shift ;;
    --src) SRC=$(realpath "$2"); shift ;;
    --test-hooks) HOOKS=ON; VERIFY=0 ;;
    -h|--help) sed -n 2,49p "$0"; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done

[ $HOOKS = OFF ] || [ -n "$OUT" ] || { echo "--test-hooks needs --out (test packages never go to dist/)" >&2; exit 2; }
VERSION_FULL=$(sed -n 's/^project(OctoMX VERSION \([0-9.]*\).*/\1/p' "$SRC/CMakeLists.txt")
[ -n "$VERSION_FULL" ] || { echo "cannot read the project version from CMakeLists.txt" >&2; exit 1; }
VERSION_ARGS=()
if [ -n "$VOVERRIDE" ]; then
  [[ "$VOVERRIDE" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "--version wants x.y.z" >&2; exit 2; }
  VERSION_FULL=$VOVERRIDE
  VERSION_ARGS=(-DCMAKE_PROJECT_OctoMX_INCLUDE="$ROOT/tools/release/version-override.cmake" -DMX_VERSION_OVERRIDE="$VOVERRIDE")
fi
# [ver-1] the names of this version (one rule, tools/release/mxversion.py): VERSION "6.00" for the file
# names and texts, VDIR "6.0" for the folder inside the archives, DEBV "6.00" (with the patch: 6.00.1)
eval "$(python3 -I "$ROOT/tools/release/mxversion.py" all "$VERSION_FULL" | sed 's/^/MXV_/; s/ / MXV_/g')"
VERSION=$MXV_shown; VDIR=$MXV_folder; DEBV=$MXV_deb
export OCTOMX_RELEASE_FULL=$VERSION_FULL OCTOMX_SOURCE_TAG=${OCTOMX_SOURCE_TAG:-$MXV_tag}
LOG=$ROOT/build/release
DIST=$ROOT/dist
BL=$ROOT/build/release-linux
BW=$ROOT/build/release-win
if [ -n "$OUT" ]; then LOG=$OUT/log; DIST=$OUT/dist; BL=$OUT/linux; BW=$OUT/win; fi
SYM=$LOG/symbols
WIN_NAME=OctoMX-$VDIR-win64            # the folders (and the archives' top folders)
LIN_NAME=OctoMX-$VDIR-linux-x86_64
WIN_ZIP=OctoMX-$VERSION-win64.zip       # the archive files
LIN_TXZ=OctoMX-$VERSION-linux-x86_64.tar.xz
DEB_NAME=octomx_${DEBV}_amd64.deb   # [pkg-1] 6.0.0 -> 6.00, 6.0.1 -> 6.00.1 (tools/release/pack-deb.sh)
H=$ROOT/tools/release
mkdir -p "$LOG" "$SYM" "$DIST"
SUMMARY=$LOG/summary.txt
: > "$SUMMARY"
say() { echo "$*"; echo "$*" >> "$SUMMARY"; }
step() { echo; echo "=== $* ($(date +%T))"; }
fail() { say "FAILED: $*"; exit 1; }

say "OctoMX release $VERSION ($VERSION_FULL, folder $VDIR, tag $MXV_tag), $(date -u +%Y-%m-%dT%H:%MZ)$([ "$SRC" != "$ROOT" ] && echo ", source $SRC")"
# [lang-1] no language ships incomplete or stale: tools/lang/check_all.sh, the same command as the ctest
# lang_checks (the generated catalogs of the core's texts and the settings' labels current with the source,
# every translation complete and current, no interface text without tr()). The settings' labels come from the
# program mx_langdump: a small Linux tree of its own builds it (the release trees build no test programs)
step "Translations"
LANGTREE=$LOG/langdump
# [pkg-1c] a source from before the languages (--src of v5.x, the update e2e's old version) has no check to run
if [ ! -f "$SRC/tools/lang/check_all.sh" ]; then
  say "translations: none in this source (no tools/lang/check_all.sh)"
else
( source "$ROOT/toolchain/env.sh" > /dev/null 2>&1
  "$ROOT/tools/configure-linux.sh" -S "$SRC" "$LANGTREE" -DMX_UI_ONLY=ON -DMX_BUILD_TESTS=OFF > "$LOG/langdump.cmake.log" 2>&1 \
    && ninja -C "$LANGTREE" mx_langdump > "$LOG/langdump.build.log" 2>&1 ) \
  || { tail -n 20 "$LOG/langdump.build.log" "$LOG/langdump.cmake.log" 2>/dev/null; fail "mx_langdump for the translation checks (see $LOG/langdump.*.log)"; }
"$SRC/tools/lang/check_all.sh" --root "$SRC" --dump "$LANGTREE/bin/mx_langdump" > "$LOG/translations.log" 2>&1 \
  || { tail -n 40 "$LOG/translations.log"; fail "a translation check failed (see $LOG/translations.log; the fix is tools/lang-update.sh)"; }
say "translations: complete and current, catalogs current ($(ls "$SRC"/translations/octomx_*.ts | wc -l) files)"
fi
# Optimised build with full debug info (split off below), no tests, no fault-injection hooks.
COMMON_ARGS=(-DCMAKE_BUILD_TYPE=Release
             "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -g -DNDEBUG" "-DCMAKE_C_FLAGS_RELEASE=-O2 -g -DNDEBUG"
             -DMX_BUILD_TESTS=OFF -DMX_TEST_HOOKS=$HOOKS -DMX_UI_ONLY=OFF "-DMX_SKIP_MODULES=" "${VERSION_ARGS[@]}")
# a source copy has no third_party/src (not published): librats from the checkout
[ "$SRC" != "$ROOT" ] && COMMON_ARGS+=("-DMX_LIBRATS_DIR=$ROOT/third_party/src/librats" "-DMX_I2P_DIR=$ROOT/third_party/i2pd")
# [i2p-1] every package has the I2P router (tools/build-i2pd.sh)
[ $DO_LINUX = 0 ] || [ -x "$ROOT/third_party/i2pd/linux/octomx-i2p" ] || fail "no I2P router for Linux: tools/build-i2pd.sh linux"
[ $DO_WIN = 0 ] || [ -f "$ROOT/third_party/i2pd/win/octomx-i2p.exe" ] || fail "no I2P router for Windows: tools/build-i2pd.sh win"

build_tree() { # <configure script> <dir> <tag> [extra cmake args]
  local conf=$1 dir=$2 tag=$3; shift 3
  if [ $REUSE = 0 ]; then rm -rf "$dir"; fi
  "$conf" -S "$SRC" "$dir" "${COMMON_ARGS[@]}" "$@" > "$LOG/$tag.cmake.log" 2>&1 \
    || { tail -n 20 "$LOG/$tag.cmake.log"; fail "$tag configure (see $LOG/$tag.cmake.log)"; }
  ninja -C "$dir" -j"${MX_RELEASE_JOBS:-8}" octomx > "$LOG/$tag.build.log" 2>&1 \
    || { grep -m5 -E 'error|FAILED' "$LOG/$tag.build.log"; fail "$tag build (see $LOG/$tag.build.log)"; }
  grep -q "MX_TEST_HOOKS:BOOL=$HOOKS" "$dir/CMakeCache.txt" || fail "$tag: MX_TEST_HOOKS is not $HOOKS"
  # [pkg-1c] Qt's own texts (standard buttons and dialogs) are embedded beside each language's (src/ui/CMakeLists.txt):
  # without the Qt installation's qtbase_<lang>.qm the configure only warns, a release must not ship like that
  grep -q "Qt's own translation for" "$LOG/$tag.cmake.log" && fail "$tag: $(grep -m1 -o "Qt's own translation for [^ ]*" "$LOG/$tag.cmake.log") is missing (see $LOG/$tag.cmake.log)"
  say "$tag: built $(basename "$dir")/bin/octomx* ($(grep -c 'octomx: using plugin' "$LOG/$tag.cmake.log") network plugin modules)"
}

if [ $DO_LINUX = 1 ]; then
  step "Linux release build"
  # $ORIGIN rpath at link time (no patchelf on this host): bin/octomx finds ../lib/libQt6*.so.6
  build_tree tools/configure-linux.sh "$BL" linux \
    -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON '-DCMAKE_INSTALL_RPATH=$ORIGIN/../lib'
fi
if [ $DO_WIN = 1 ]; then
  step "Windows release build"
  build_tree tools/configure-win.sh "$BW" win
fi

if [ $DO_LINUX = 1 ]; then
  step "Linux package"
  "$H/pack-linux.sh" "$BL" "$DIST/$LIN_NAME" "$SYM" > "$LOG/pack-linux.log" 2>&1 \
    || { tail -n 20 "$LOG/pack-linux.log"; fail "Linux packaging (see $LOG/pack-linux.log)"; }
  "$H/notices.sh" linux "$DIST/$LIN_NAME" > "$LOG/notices-linux.log" 2>&1 || fail "Linux notices"
  "$H/manifest.sh" "$DIST/$LIN_NAME" "$VERSION_FULL" linux-x86_64 > "$LOG/manifest-linux.log" 2>&1 \
    || { cat "$LOG/manifest-linux.log"; fail "Linux manifest"; }
  say "linux: $(cat "$LOG/manifest-linux.log")"
  rm -f "$DIST/$LIN_TXZ"
  tar -C "$DIST" --owner=0 --group=0 --sort=name -cf - "$LIN_NAME" | xz -T4 -9 > "$DIST/$LIN_TXZ"
  say "linux: $LIN_TXZ (folder $LIN_NAME) $(du -h "$DIST/$LIN_TXZ" | cut -f1), $(find "$DIST/$LIN_NAME" -type f | wc -l) files, $(du -sh "$DIST/$LIN_NAME" | cut -f1) unpacked"
  grep -E '^(bundled|plugins|system)' "$LOG/pack-linux.log" | sed 's/^/  /' | tee -a "$SUMMARY"

  step "Debian package"   # [pkg-1] the same files as the tar.xz, under /opt/octomx
  rm -f "$DIST/$DEB_NAME"
  # reproducible: the time of the source's last commit (the same input gives the same .deb)
  SDE=$(git -C "$SRC" log -1 --format=%ct 2>/dev/null || git -C "$ROOT" log -1 --format=%ct)
  KEYARGS=()
  [ -z "${MX_APT_KEYRING:-}" ] || KEYARGS=(--keyring "$MX_APT_KEYRING")
  # a release .deb without the repository would leave its users without updates: only on purpose
  if [ $HOOKS = OFF ] && [ -z "${MX_APT_KEYRING:-}" ] && [ ! -f "$H/files/deb/octomx-archive-keyring.asc" ]; then
    [ "${MX_DEB_NO_REPO:-}" = 1 ] && KEYARGS=(--no-repo) \
      || fail "Debian package: no repository key (tools/release/files/deb/octomx-archive-keyring.asc, see docs/RELEASE.md); MX_DEB_NO_REPO=1 builds the .deb without the repository"
  fi
  SOURCE_DATE_EPOCH=$SDE "$H/pack-deb.sh" "$DIST/$LIN_NAME" "$DIST" "${KEYARGS[@]}" > "$LOG/pack-deb.log" 2>&1 \
    || { tail -n 20 "$LOG/pack-deb.log"; fail "Debian package (see $LOG/pack-deb.log)"; }
  grep -E '^(deb|Depends|floor|repository|WARNING)' "$LOG/pack-deb.log" | sed 's/^/  /' | tee -a "$SUMMARY"
fi
if [ $DO_WIN = 1 ]; then
  step "Windows package"
  "$H/pack-win.sh" "$BW" "$DIST/$WIN_NAME" "$SYM" > "$LOG/pack-win.log" 2>&1 \
    || { tail -n 20 "$LOG/pack-win.log"; fail "Windows packaging (see $LOG/pack-win.log)"; }
  "$H/notices.sh" win "$DIST/$WIN_NAME" > "$LOG/notices-win.log" 2>&1 || fail "Windows notices"
  "$H/manifest.sh" "$DIST/$WIN_NAME" "$VERSION_FULL" win64 > "$LOG/manifest-win.log" 2>&1 \
    || { cat "$LOG/manifest-win.log"; fail "Windows manifest"; }
  say "win: $(cat "$LOG/manifest-win.log")"
  rm -f "$DIST/$WIN_ZIP"
  (cd "$DIST" && 7z a -tzip -mx=9 "$WIN_ZIP" "$WIN_NAME" > "$LOG/zip-win.log")
  say "win: $WIN_ZIP (folder $WIN_NAME) $(du -h "$DIST/$WIN_ZIP" | cut -f1), $(find "$DIST/$WIN_NAME" -type f | wc -l) files, $(du -sh "$DIST/$WIN_NAME" | cut -f1) unpacked"
  grep -E '^(shipped|plugins|system)' "$LOG/pack-win.log" | sed 's/^/  /' | tee -a "$SUMMARY"
fi

if [ $HOOKS = OFF ]; then
  step "Symbol files of this release"   # [crash-1]
  mkdir -p "$DIST/OctoMX-$VERSION-symbols"
  for f in $([ $DO_LINUX = 0 ] || echo octomx.debug) $([ $DO_WIN = 0 ] || echo octomx.exe.debug); do
    cp "$SYM/$f" "$DIST/OctoMX-$VERSION-symbols/$f" || fail "symbol file $f"
  done
  say "symbols (not shipped): $DIST/OctoMX-$VERSION-symbols ($(du -sh "$DIST/OctoMX-$VERSION-symbols" | cut -f1))"
fi

step "SHA256SUMS"
# [mac-1] the macOS package of the same version, fetched before from CI (tools/release/fetch-mac.sh)
# [pkg-1] and the .deb: one more line, which every updater since 5.2 ignores (it looks up its own archive by name)
(cd "$DIST" && rm -f SHA256SUMS && for f in "$WIN_ZIP" "$LIN_TXZ" "$DEB_NAME" "OctoMX-$VERSION"-macos-*.zip; do
   if [ -f "$f" ]; then sha256sum "$f"; fi; done > SHA256SUMS)
sed 's/^/  /' "$DIST/SHA256SUMS" | tee -a "$SUMMARY"

step "release assets (what a 5.x updater finds)"
# [ver-1] the assets are the files of SHA256SUMS (and SHA256SUMS, SHA256SUMS.sig). A 5.x looks first for
# OctoMX-<major.minor as plain numbers>-<platform>.<ext> (never there from 6.00 on: the files say 6.00),
# then takes the FIRST asset of the pattern below: exactly one per platform, and its one top folder must
# be the plain-number spelling, or the 5.x refuses it (tools/release/mxversion.py, docs/RELEASE.md).
python3 -I "$H/check-assets.py" "$DIST" "$VERSION_FULL" $([ $DO_LINUX = 1 ] && [ $DO_WIN = 1 ] || echo --partial) 2>&1 | tee -a "$SUMMARY"
[ "${PIPESTATUS[0]}" = 0 ] || fail "release assets (see above)"

step "SHA256SUMS.sig (release signature)"
UNSIGNED=0
rm -f "$DIST/SHA256SUMS.sig"
if [ $HOOKS = ON ]; then
  UNSIGNED=1
  say "TEST PACKAGES (MX_TEST_HOOKS=ON): not signed; tests/update_e2e/e2e.sh --throwaway-key signs a copy. NEVER PUBLISH."
elif "$H/sign.sh" "$DIST/SHA256SUMS" > "$LOG/sign.log" 2>&1; then
  say "signature: $(tail -n1 "$LOG/sign.log")"
  grep -q 'is NOT in src/api/update_keys.cpp' "$LOG/sign.log" && fail "the signing key is not the one built into the program (see $LOG/sign.log)"
else
  rc=$?
  if [ $rc = 3 ]; then
    UNSIGNED=1
    say "################################################################################"
    say "WARNING: NO RELEASE KEY ($(cat "$LOG/sign.log")): SHA256SUMS IS NOT SIGNED."
    say "WARNING: OctoMX will NOT install this release by itself; users get the download page."
    say "################################################################################"
  else
    cat "$LOG/sign.log"; fail "signing SHA256SUMS (see $LOG/sign.log)"
  fi
fi

if [ $VERIFY = 1 ]; then
  if [ $DO_LINUX = 1 ]; then
    step "Linux verification (env -i, ldd, real core)"
    if "$H/verify-linux.sh" "$DIST/$LIN_TXZ" "$LOG/verify-linux" > "$LOG/verify-linux.log" 2>&1; then
      grep -E '^(OK|INFO|WARN)' "$LOG/verify-linux.log" | sed 's/^/  linux /' | tee -a "$SUMMARY"
    else
      grep -E '^(OK|INFO|WARN|FAIL)' "$LOG/verify-linux.log" | sed 's/^/  linux /' | tee -a "$SUMMARY"
      fail "Linux verification (see $LOG/verify-linux.log)"
    fi
  fi
  if [ $DO_WIN = 1 ]; then
    step "Windows verification (wine, clean PATH, imports)"
    if "$H/verify-win.sh" "$DIST/$WIN_ZIP" "$LOG/verify-win" ${XVNC:+--xvnc "$XVNC"} > "$LOG/verify-win.log" 2>&1; then
      grep -E '^(OK|INFO|WARN)' "$LOG/verify-win.log" | sed 's/^/  win /' | tee -a "$SUMMARY"
    else
      grep -E '^(OK|INFO|WARN|FAIL)' "$LOG/verify-win.log" | sed 's/^/  win /' | tee -a "$SUMMARY"
      fail "Windows verification (see $LOG/verify-win.log)"
    fi
  fi
fi
if [ $HOOKS = ON ]; then say "TEST PACKAGES OK (with test hooks, not a release), $DIST (summary: $SUMMARY)"
elif [ $UNSIGNED = 1 ]; then say "RELEASE OK (UNSIGNED: no release key), $DIST (summary: $SUMMARY)"
else say "RELEASE OK, $DIST (summary: $SUMMARY)"; fi
