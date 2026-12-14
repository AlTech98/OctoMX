#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# [ed3k-12] tools/release/refresh-ed3k-nodes.sh <nodes.ed3knod> [--build <dir>]
#
# Replaces the ed3k node list built into OctoMX (src/net/ed3k/res/nodes.ed3knod, ed3k bootstrap.md 1 source 5)
# with a newer one, after checking it with the program's own reader (ed3k_nodelist_check: the signature by the key
# in the file, that key the one the built-in list is signed with (kShippedListKeyHex in src/net/ed3k/ed3k_kad.h, with
# where it comes from), the public network's tag, not made in the future, at least one entry the program would dial).
# The usual file is the one eMuleQt publishes with its releases (data/config/nodes.ed3knod); see NOTICE.
# Run it before each release (docs/RELEASE.md), then build: the list is compiled into the program.
#   --build  a Linux build tree (default build/linux; ed3k_nodelist_check is built there if needed)
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD=$ROOT/build/linux
FILE=
while [ $# -gt 0 ]; do
    case "$1" in
        --build) BUILD=$(realpath -m "$2"); shift 2 ;;
        -h|--help) sed -n 3,12p "$0"; exit 0 ;;
        -*) echo "unknown option $1 (see --help)" >&2; exit 2 ;;
        *) FILE=$(realpath -m "$1"); shift ;;
    esac
done
[ -n "$FILE" ] || { echo "usage: $0 <nodes.ed3knod> [--build <dir>]" >&2; exit 2; }
[ -f "$FILE" ] || { echo "no such file: $FILE" >&2; exit 2; }
source "$ROOT/toolchain/env.sh"
ninja -C "$BUILD" ed3k_nodelist_check > /dev/null
DEST=$ROOT/src/net/ed3k/res/nodes.ed3knod
echo "now:"
"$BUILD/bin/ed3k_nodelist_check" "$DEST" || true
echo "new:"
if ! "$BUILD/bin/ed3k_nodelist_check" "$FILE"; then
    echo "refused: the program would not use this list; the built-in one is unchanged" >&2
    exit 1
fi
if cmp -s "$FILE" "$DEST"; then
    echo "the same file as the built-in one: nothing to do"
    exit 0
fi
cp "$FILE" "$DEST.new"
mv "$DEST.new" "$DEST"
echo "replaced $DEST; build again so that the program carries it, and commit it with the release"
