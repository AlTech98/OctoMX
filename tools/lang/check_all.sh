#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/lang/check_all.sh: [lang-1] every check of the translations, in one command. The ctest lang_checks and
# tools/release.sh both run it, so a release can never ship what the tests would refuse.
#
#   tools/lang/check_all.sh --dump <mx_langdump program> [--lupdate <Qt 6 lupdate> | --no-current] [--root <checkout>]
#
# 1. collect.py --check: src/ui/kit/core_texts_gen.h (every MX_TR text of the lower layers, the kinds of their
#    places) and schema_texts_gen.h (the settings' labels, written by mx_langdump) are current with the source,
#    and the texts follow the collector's rules (tools/lang/collect.py)
# 2. check_ts.py: every translation complete (places, plural forms, accelerators, docs/TRANSLATING.md)
# 3. check_current.py: lupdate on a copy of each .ts brings nothing new, unfinished or obsolete
# 4. check_literals.py: no interface text without tr(), no tr() in a lower layer
# 5. check_core_sinks.py: no status / error / diagnosis text of a lower layer reaches the screen without coreText()
# 6. check_contexts.py: [lang-4] every context of the .ts files is one the program looks texts up in (a QT_TR_NOOP
#    in a table read with QObject::tr() is filed under the namespace: translated, never shown)
# The fix for 1 and 3 is tools/lang-update.sh. mx_langdump: ninja -C <a build tree> mx_langdump.
set -uo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
DUMP=
LUPDATE=
NOCURRENT=0
while [ $# -gt 0 ]; do
    case "$1" in
        --dump) DUMP=$2; shift 2 ;;
        --lupdate) LUPDATE=$2; shift 2 ;;
        --no-current) NOCURRENT=1; shift ;;
        --root) ROOT=$(cd "$2" && pwd); shift 2 ;;
        -h|--help) sed -n 3,16p "$0"; exit 0 ;;
        *) echo "check_all.sh: unknown option $1" >&2; exit 2 ;;
    esac
done
[ -n "$DUMP" ] && [ -x "$DUMP" ] || { echo "check_all.sh: --dump <mx_langdump> is needed (ninja -C <build tree> mx_langdump)" >&2; exit 2; }
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fail=0
run() { # <name> <command...>
    local name=$1; shift
    if "$@" > "$TMP/$name.log" 2>&1; then
        echo "ok      $name: $(tail -n 1 "$TMP/$name.log")"
    else
        echo "FAILED  $name"
        tail -n 30 "$TMP/$name.log" | sed 's/^/        /'
        fail=1
    fi
}
if "$DUMP" > "$TMP/schema.txt" 2> "$TMP/dump.log"; then
    run catalogs python3 "$ROOT/tools/lang/collect.py" --root "$ROOT" --check --schema "$TMP/schema.txt"
else
    echo "FAILED  catalogs: $DUMP did not run"; cat "$TMP/dump.log"; fail=1
fi
run complete python3 "$ROOT/tools/lang/check_ts.py" --root "$ROOT" --summary --self-test
if [ $NOCURRENT = 1 ]; then
    echo "skipped current: no lupdate in this Qt (--no-current; tools/release.sh runs it)"
elif [ -n "$LUPDATE" ]; then
    run current python3 "$ROOT/tools/lang/check_current.py" --root "$ROOT" --lupdate "$LUPDATE"
else
    run current python3 "$ROOT/tools/lang/check_current.py" --root "$ROOT"
fi
run literals python3 "$ROOT/tools/lang/check_literals.py" --root "$ROOT" --self-test
run sinks python3 "$ROOT/tools/lang/check_core_sinks.py" --root "$ROOT" --self-test
run contexts python3 "$ROOT/tools/lang/check_contexts.py" --root "$ROOT" --self-test
[ $fail = 0 ] && echo "check_all.sh: every translation check passed" || echo "check_all.sh: a translation check failed (see above)"
exit $fail
