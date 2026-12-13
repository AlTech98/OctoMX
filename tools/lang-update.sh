#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/lang-update.sh: bring the translation files up to date with the source (lang-1).
#
#   tools/lang-update.sh [--build <dir>] [--add <lang>]
#
#   --build  a Linux build tree with the program mx_langdump (default build/linux; it is built if needed)
#   --add    start a new language: translations/octomx_<lang>.ts (lang as Qt names it: de, pt_BR, ru ...)
#
# 1. tools/lang/collect.py: the texts of the lower layers (MX_TR, mx/ui_text.h) and of the settings schema
#    into src/ui/kit/core_texts_gen.h and schema_texts_gen.h
# 2. lupdate: every tr() text of src/ui and src/app (and the two files above) into every
#    translations/octomx_<lang>.ts: new texts come as "unfinished", texts gone from the source are removed
# 3. the English plural forms in octomx_en.ts ("%n file(s)" -> "%n file" / "%n files")
# 4. tools/lang/check_ts.py --summary: what is left to translate in each language
# Then translate (Qt Linguist or a text editor, docs/TRANSLATING.md) and build: the .ts files are compiled
# into the program. The ctest lang_checks (tools/lang/check_all.sh, also run by tools/release.sh) fails while a shipped language is not complete.
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT/toolchain/env.sh"
BUILD=$ROOT/build/linux
ADD=
while [ $# -gt 0 ]; do
    case "$1" in
        --build) BUILD=$(realpath -m "$2"); shift 2 ;;
        --add) ADD=$2; shift 2 ;;
        -h|--help) sed -n 3,19p "$0"; exit 0 ;;
        *) echo "unknown option $1 (see --help)" >&2; exit 2 ;;
    esac
done
cd "$ROOT"
# Qt 6's lupdate (a Qt 5 one may come first on PATH)
lupdate() { if [ -x "${QT_LINUX_DIR:-}/bin/lupdate" ]; then "$QT_LINUX_DIR/bin/lupdate" "$@"; else command lupdate "$@"; fi; }
ninja -C "$BUILD" mx_langdump > /dev/null
TMPF=$(mktemp)
trap 'rm -f "$TMPF"' EXIT
"$BUILD/bin/mx_langdump" > "$TMPF"
python3 tools/lang/collect.py --schema "$TMPF"

TS=()
for f in translations/octomx_*.ts; do [ -e "$f" ] && TS+=("$f"); done
if [ -n "$ADD" ]; then
    [ -e "translations/octomx_$ADD.ts" ] && { echo "translations/octomx_$ADD.ts exists already" >&2; exit 1; }
    lupdate -silent -locations none -no-obsolete -target-language "$ADD" -I src -I src/api src/ui src/app -ts "translations/octomx_$ADD.ts"
fi
[ -e translations/octomx_en.ts ] || lupdate -silent -locations none -target-language en -I src -I src/api src/ui src/app -ts translations/octomx_en.ts
TS=()
for f in translations/octomx_*.ts; do TS+=("$f"); done
lupdate -silent -locations none -no-obsolete -I src -I src/api src/ui src/app -ts "${TS[@]}"
python3 tools/lang/check_ts.py --fill-english --lang en > /dev/null || true
lupdate -silent -locations none -no-obsolete -I src -I src/api src/ui src/app -ts translations/octomx_en.ts
python3 tools/lang/check_ts.py --summary --max-problems 0 || true
