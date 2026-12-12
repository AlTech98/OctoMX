#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/bench-theme-1.sh: [theme-1] the time of a full repaint of the Transfers page with 5,000
# downloads (demo core, offscreen), to compare a program before and after themes and the themes with
# each other. Each repaint is a grab of the whole main window (every visible widget painted, the list
# with all its visible rows, and writing it as an uncompressed BMP, the same for every program); the
# time between two marks in the log divided by N.
#
#   tools/bench-theme-1.sh <work-dir> <octomx program> [theme id] [grabs, default 40] [runs, default 3]
#
# Prints the best and the median of the runs in milliseconds per repaint. Nothing is written outside <work-dir>.
set -uo pipefail
WORK=$(realpath -m "${1:?usage: tools/bench-theme-1.sh <work-dir> <octomx> [theme] [grabs] [runs]}")
EXE=$(realpath "${2:?octomx program}")
THEME=${3:-}
N=${4:-40}
RUNS=${5:-3}
rm -rf "$WORK"; mkdir -p "$WORK/home" "$WORK/osroot" "$WORK/shots"
export LC_ALL=C.UTF-8 MX_OS_INTEGRATION=fake MX_FAKE_TRAY=1 MX_OVERLAY_DISCOVERY=0 MX_PORT_MAPPING=0 MX_UI_SCALE=100
export MX_OS_ROOT=$WORK/osroot XDG_RUNTIME_DIR=$WORK HOME=$WORK/home QT_QPA_PLATFORM=offscreen
# 5,000 demo downloads: magnet links of the open film Big Buck Bunny, one made-up info-hash each
LINKS=()
for i in $(seq 1 5000); do
    h=$(printf 'bbb-%05d' "$i" | sha1sum | cut -c1-40)
    LINKS+=("magnet:?xt=urn:btih:$h&dn=Big.Buck.Bunny.part.$i.mkv")
done
# the script marks the start and the end of the grabs in the log (Qt's message pattern gives the time)
{
    echo "page transfers"
    echo "wait 3000"
    echo "echo BENCH-START"
    for i in $(seq 1 "$N"); do echo "shot $WORK/shots/g$((i % 4)).bmp"; done
    echo "echo BENCH-END"
    echo "quit"
} > "$WORK/script.txt"
export QT_MESSAGE_PATTERN='%{time process} %{message}'
run() {   # prints ms per repaint of one run
    local prof=$WORK/prof
    rm -rf "$prof"; mkdir -p "$prof"
    local theme=""
    [ -n "$THEME" ] && theme=",\"ui/theme\":\"$THEME\""
    echo "{\"ui/chatWarningDisabled\":true,\"transfers/incomingDir\":\"$WORK/in\"$theme}" > "$prof/settings.json"
    timeout 600 "$EXE" --profile "$prof" --demo-frozen --no-wizard --size 1024x689 --script "$WORK/script.txt" "${LINKS[@]}" \
        > "$WORK/run.log" 2>&1
    awk -v n="$N" '/BENCH-START/ { a = $1 } /BENCH-END/ { b = $1 } END { if (a == "" || b == "") print "failed"; else printf "%.2f\n", (b - a) * 1000 / n }' "$WORK/run.log"
}
all=()
for r in $(seq 1 "$RUNS"); do
    per=$(run)
    echo "run $r: $per ms per repaint" >&2
    all+=("$per")
done
printf '%s\n' "${all[@]}" | sort -n | awk -v t="${THEME:-default}" '{ v[NR] = $1 } END { printf "%s: best %.2f ms, median %.2f ms per full repaint (%d runs)\n", t, v[1], v[int((NR + 1) / 2)], NR }'
