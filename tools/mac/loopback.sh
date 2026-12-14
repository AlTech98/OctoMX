#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/mac/loopback.sh: the extra loopback addresses of the macOS test runs (macOS has only 127.0.0.1 on lo0;
# a test that binds another 127.x address is skipped without it). Run as root (sudo).
#
#   tools/mac/loopback.sh add|remove base      127.0.0.2 (every part: several tests use it)
#   tools/mac/loopback.sh add|remove extra     the addresses of the part marked setup=loopback (tools/mac/test-parts.txt)
#   tools/mac/loopback.sh count                how many 127.x addresses lo0 has
#
# extra:
#   tst_soulseek_review hK and hM: hundreds of users, each at an address of his own (127.1.0.1 on, 1000 of them;
#   127.2.0.1 on, 160); gF, hJ: 127.0.9.1; hN: 127.0.0.16 to 21.
#   [ed3k-pkg] tst_ed3k_router and tst_ed3k_network: nodes on hosts and sites (/24) of their own: 127.0.0.3 to 20,
#   127.0.1.1 to 127.0.5.1, 127.0.10.1 to 127.0.19.1, 127.0.10.2 to 127.0.13.2, 127.0.20.1 to 8, 127.0.30.1,
#   127.0.40.1 to 127.0.43.2, 127.0.50.1 (55 addresses, 5 of them shared with the Soulseek list).
# With the 1,167 Soulseek addresses the system resolver of the arm64 runners stops answering (every name, localhost
# too): the workflow removes them after the offscreen tests, before anything that needs a name.
set -u

extra_list() {
    i=1; while [ $i -le 1000 ]; do echo "127.1.$((i / 256)).$((i % 256))"; i=$((i + 1)); done
    i=1; while [ $i -le 160 ]; do echo "127.2.0.$i"; i=$((i + 1)); done
    echo 127.0.9.1
    # 127.0.0.3 to 21: ed3k 3 to 20, Soulseek 16 to 21
    i=3; while [ $i -le 21 ]; do echo "127.0.0.$i"; i=$((i + 1)); done
    for s in 1 2 3 4 5 10 11 12 13 14 15 16 17 18 19 30 50; do echo "127.0.$s.1"; done
    for s in 10 11 12 13; do echo "127.0.$s.2"; done
    i=1; while [ $i -le 8 ]; do echo "127.0.20.$i"; i=$((i + 1)); done
    for s in 40 41 42 43; do echo "127.0.$s.1"; echo "127.0.$s.2"; done
}

case "${1:-} ${2:-}" in
    "add base") ifconfig lo0 alias 127.0.0.2 up ;;
    "remove base") ifconfig lo0 -alias 127.0.0.2 2>/dev/null; true ;;
    "add extra") extra_list | while read -r a; do ifconfig lo0 alias "$a" up; done ;;
    "remove extra") extra_list | while read -r a; do ifconfig lo0 -alias "$a" 2>/dev/null; done; true ;;
    "count "*) ifconfig lo0 | grep -c 'inet 127\.' ;;
    *) sed -n 3,9p "$0" >&2; exit 2 ;;
esac
