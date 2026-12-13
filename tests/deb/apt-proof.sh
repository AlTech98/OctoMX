#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tests/deb/apt-proof.sh: the .deb and the APT repository in a real Debian/Ubuntu base system, without
# root (user namespace + chroot) and without the internet during the test (own network namespace).
#
#   tests/deb/apt-proof.sh <base root> <low .deb> <high .deb> <gnupghome> <work dir>
#
#   <base root>  an unpacked Ubuntu (or Debian) base system, e.g. ubuntu-base-24.04.x-base-amd64.tar.gz
#                from cdimage.ubuntu.com, under build/ (it is changed: packages installed, then purged)
#   <low/high>   two packages of different versions (tools/release/pack-deb.sh with a test key)
#   <gnupghome>  the throwaway GnuPG folder with the test repository key (the one in the packages)
#   <work dir>   repositories, certificates, logs (emptied first)
#   APT_PROOF_EXTRA="gpgv-sq"  more packages for the base system (Ubuntu 26.04, apt 3.2.0: apt runs
#                /usr/bin/gpgv-sq, Sequoia, before gpgv when it is there; it did not run sqv. The line
#                "signatures checked by" says which one apt ran)
#   APT_PROOF_REFUSE=1  [pkg-2] for a release the package is not for (Debian 12, Ubuntu 22.04): step 1
#                installs only wget, then way (b) and way (a) must be refused by apt with its message
#                about the dependencies, before anything is downloaded or changed (no package of the
#                base system installed, removed or changed, no /opt/octomx); the rest is not run
#
# 1. with the internet (the base system's own sources): installs what the package depends on, wget
#    and ca-certificates, so that the test needs nothing else; a test CA for the fake hosts
# 2. in a new network namespace (127.0.0.1 only; octomx.com, github.com and
#    release-assets.githubusercontent.com point there; tests/deb/fake_hosts.py on port 443):
#    the user's way (b): wget octomx.sources, apt update, apt install octomx (the .deb comes through
#    the redirect of the site and GitHub's second redirect); a package of another name in the
#    repository is ignored (the pin); the program starts (--version, --verify-manifest, the demo
#    screenshot); the desktop triggers ran; [ver-1] the theme file type (.octotheme) is known to the system
#    and opened by the package's hidden entry, and the program writes no copy of either for the user (one
#    an OctoMX wrote before is removed); a changed conffile survives; wrong bytes from the asset
#    host (one byte, short, long) are refused by apt with its message; the upgrade to the high
#    version; remove (the repository entry stays usable), purge (nothing of the package is left, the
#    profile in the home folder stays); the user's way (a): apt install ./<file>.deb
# Prints PASS/FAIL lines and writes everything apt said into <work dir>/logs.
set -uo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
[ $# = 5 ] || { sed -n '3,34p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
R=$(realpath "$1"); LOW=$(realpath "$2"); HIGH=$(realpath "$3"); GH=$(realpath "$4"); W=$(realpath -m "$5")
case "$R" in "$ROOT"/build/*) ;; *) echo "the base system must be under $ROOT/build" >&2; exit 2;; esac
case "$W" in "$ROOT"/build/*) ;; *) echo "the work dir must be under $ROOT/build" >&2; exit 2;; esac

if [ "${1:-}" != --inner ] && [ -z "${APT_PROOF_INNER:-}" ]; then
  rm -rf "$W"; mkdir -p "$W/logs" "$W/assets" "$W/ca"
  LV=$(dpkg-deb -f "$LOW" Version); HV=$(dpkg-deb -f "$HIGH" Version)
  dpkg --compare-versions "$LV" lt "$HV" || { echo "$LV is not lower than $HV" >&2; exit 2; }
  # ---- the two repositories (the high one is what the next release publishes) and the assets
  # a package of another name, version 99, in the low repository: the pin must keep apt from taking it
  D=$W/dummy; mkdir -p "$D/DEBIAN" "$D/opt/octomx"
  printf 'version 99.0.0\nplatform linux-x86_64\n' > "$D/opt/octomx/MANIFEST.txt"
  printf 'Package: base-files\nVersion: 99\nArchitecture: amd64\nMaintainer: test <test@example.invalid>\nDescription: pin test\n' > "$D/DEBIAN/control"
  dpkg-deb --root-owner-group -Zxz -b "$D" "$W/base-files_99_amd64.deb" > /dev/null
  for v in low high; do
    deb=$LOW; [ $v = high ] && deb=$HIGH
    extra=(); [ $v = low ] && extra=(--deb "$W/base-files_99_amd64.deb")
    python3 -I "$ROOT/tools/release/apt-repo.py" "${extra[@]}" --deb "$deb" --out "$W/site-$v/apt" --gnupghome "$GH" \
      > "$W/logs/apt-repo-$v.log" 2>&1 || { cat "$W/logs/apt-repo-$v.log"; exit 1; }
    full=$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["full_version"])' "$W/site-$v/apt/repo.json")
    mkdir -p "$W/assets/v$full"; ln -f "$deb" "$W/assets/v$full/" 2>/dev/null || cp "$deb" "$W/assets/v$full/"
  done
  gpgconf --homedir "$GH" --kill all 2>/dev/null
  ln -sfn site-low "$W/site"
  # ---- a test CA and one certificate for the three names
  (cd "$W/ca" && openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 2 -subj "/CN=OctoMX apt-proof test CA" \
      -keyout ca.key -out ca.crt 2>/dev/null &&
    openssl req -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -subj "/CN=octomx.com" -keyout host.key -out host.csr 2>/dev/null &&
    printf 'subjectAltName=DNS:octomx.com,DNS:github.com,DNS:release-assets.githubusercontent.com\nextendedKeyUsage=serverAuth\n' > ext &&
    openssl x509 -req -in host.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 2 -extfile ext -out host.crt 2>/dev/null) \
    || { echo "openssl failed" >&2; exit 1; }
  # ---- 1. the base system: dependencies, wget, the CA (with the internet, from its own sources)
  DEPS=$(dpkg-deb -f "$HIGH" Depends | sed 's/([^)]*)//g; s/,/ /g')
  INST="$DEPS wget desktop-file-utils shared-mime-info gtk-update-icon-cache hicolor-icon-theme ${APT_PROOF_EXTRA:-}"
  [ -n "${APT_PROOF_REFUSE:-}" ] && INST="wget ca-certificates"   # the package's dependencies are what is tested
  echo "== installing in the base system: $INST"
  # everything step 1 changes in the base system is undone when this part ends, also after a failure
  cp "$R/etc/hosts" "$W/chroot-hosts.saved" 2>/dev/null || : > "$W/chroot-hosts.saved"
  cp "$R/etc/resolv.conf" "$W/chroot-resolv.saved" 2>/dev/null || : > "$W/chroot-resolv.saved"
  restore_base() {
    for f in "$R"/etc/apt/sources.list.d/*.apt-proof-off "$R"/etc/apt/sources.list.apt-proof-off; do [ -f "$f" ] && mv "$f" "${f%.apt-proof-off}"; done
    cp "$W/chroot-hosts.saved" "$R/etc/hosts"; cp "$W/chroot-resolv.saved" "$R/etc/resolv.conf"
    rm -f "$R/etc/apt/apt.conf.d/99apt-proof" "$R/root/$(basename "$LOW")" "$R/root/$(basename "$HIGH")" "$R/usr/local/sbin/chown" "$R/usr/local/sbin/chgrp"
    if [ -e "$R/usr/local/share/ca-certificates/apt-proof-test-ca.crt" ]; then
      rm -f "$R/usr/local/share/ca-certificates/apt-proof-test-ca.crt"
      "$HERE/chroot.sh" "$R" update-ca-certificates --fresh > /dev/null 2>&1
    fi
  }
  trap restore_base EXIT
  # the user namespace maps uid and gid 0 only: chown/chgrp to another owner fails with EINVAL in the
  # maintainer scripts of other packages (fontconfig-config: root:staff). For the test only, a shim
  # in /usr/local/sbin (first in the PATH of tests/deb/chroot.sh and of the test) lets that pass; the
  # octomx package has no scripts.
  for t in chown chgrp; do
    printf '#!/bin/sh\n# apt-proof.sh test shim (user namespace with uid 0 only)\n/usr/bin/%s "$@" 2>/dev/null || true\n' $t > "$R/usr/local/sbin/$t"
    chmod 755 "$R/usr/local/sbin/$t"
  done
  # only uid 0 exists in the namespace: apt must not drop to its _apt user for downloads (setgroups
  # fails); the base tarball's resolv.conf is empty: the host's for step 1
  printf 'APT::Sandbox::User "root";\n' > "$R/etc/apt/apt.conf.d/99apt-proof"
  [ -s "$R/etc/resolv.conf" ] || { rm -f "$R/etc/resolv.conf"; cat /etc/resolv.conf > "$R/etc/resolv.conf"; }
  "$HERE/chroot.sh" "$R" apt-get update > "$W/logs/0-update-base.log" 2>&1
  "$HERE/chroot.sh" "$R" dpkg --configure -a > "$W/logs/0-configure.log" 2>&1
  "$HERE/chroot.sh" "$R" apt-get install -y --no-install-recommends $INST > "$W/logs/0-deps.log" 2>&1 || { tail "$W/logs/0-deps.log"; exit 1; }
  echo "   $(grep -c '^Setting up' "$W/logs/0-deps.log") packages set up ($(du -sh "$R" | cut -f1) base system)"
  cp "$W/ca/ca.crt" "$R/usr/local/share/ca-certificates/apt-proof-test-ca.crt"
  "$HERE/chroot.sh" "$R" update-ca-certificates > "$W/logs/0-ca.log" 2>&1
  printf '127.0.0.1 localhost octomx.com github.com release-assets.githubusercontent.com\n' > "$R/etc/hosts"
  # the distribution's sources are off during the test (no internet in the namespace); with
  # APT_PROOF_REFUSE they stay with the indexes of step 1, so that apt decides with the whole archive
  # of the release as a user's apt does (only the OctoMX repository is updated in the test)
  if [ -z "${APT_PROOF_REFUSE:-}" ]; then
    for f in "$R"/etc/apt/sources.list.d/*.sources "$R"/etc/apt/sources.list; do [ -f "$f" ] && mv "$f" "$f.apt-proof-off"; done
    rm -rf "$R"/var/lib/apt/lists/*_dists_* 2>/dev/null
  fi
  # a base system used before has the octomx packages of that run in apt's cache: apt would take them
  # from there (no download, so neither the redirects nor the wrong bytes would be tried)
  rm -f "$R"/var/cache/apt/archives/octomx_*.deb "$R"/var/cache/apt/archives/partial/octomx_*
  cp "$LOW" "$HIGH" "$R/root/"
  APT_PROOF_INNER=1 unshare --map-root-user --net --mount --pid --fork --mount-proc "$0" "$@"
  exit $?   # restore_base runs on exit
fi

# =============================== inside the namespaces (root of a user namespace, own network) =====
PASS=0; FAILN=0
pass() { echo "PASS $*"; PASS=$((PASS + 1)); }
fail() { echo "FAIL $*"; FAILN=$((FAILN + 1)); }
step() { echo; echo "== $*"; }
ip link set lo up
mount --rbind /dev "$R/dev"
mount -t proc proc "$R/proc"
c() { chroot "$R" /usr/bin/env -i HOME=/root PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
        LANG=C.UTF-8 DEBIAN_FRONTEND=noninteractive "$@"; }
L=$W/logs
python3 -I "$HERE/fake_hosts.py" --port 443 --cert "$W/ca/host.crt" --key "$W/ca/host.key" --site "$W/site" \
  --assets "$W/assets" --log "$L/hosts.log" --mode-file "$W/mode" > "$L/hosts.out" 2>&1 &
SRV=$!
for _ in $(seq 1 50); do grep -q 'fake hosts' "$L/hosts.out" 2>/dev/null && break; sleep 0.1; done
trap 'kill $SRV 2>/dev/null' EXIT
LV=$(dpkg-deb -f "$LOW" Version); HV=$(dpkg-deb -f "$HIGH" Version)
mark() { echo "---- $*" >> "$L/hosts.log"; }

step "way (b): the repository by hand, then apt install octomx ($LV)"
mark "way b"
c wget -qO /etc/apt/sources.list.d/octomx.sources https://octomx.com/apt/octomx.sources && pass "wget octomx.sources over https (test CA)" || fail "wget octomx.sources"
UPD=(); [ -n "${APT_PROOF_REFUSE:-}" ] && UPD=(-o Dir::Etc::SourceList=/etc/apt/sources.list.d/octomx.sources -o Dir::Etc::SourceParts=/nonexistent -o APT::Get::List-Cleanup=0)
c apt-get update "${UPD[@]}" -o Debug::Acquire::gpgv=1 -o Debug::Acquire::sqv=1 > "$L/1-update.log" 2>&1 && pass "apt-get update: $(grep -E '^(Get|Hit)' "$L/1-update.log" | tr '\n' ' ' | cut -c1-200)" || fail "apt-get update: $(tail -3 "$L/1-update.log")"
grep -E '^(W|E):' "$L/1-update.log" && fail "apt-get update printed warnings or errors" || pass "apt-get update: no warning, no error"
# gpgv or apt-key: "Preparing to exec: <program>"; [pkg-2] sqv (apt 3.0 of Debian 13 depends on it): "Executing <program>"
echo "   $(c apt-get --version | head -1); signatures checked by: $(grep -oE '^(Preparing to exec: +|Executing )[^ ]+' "$L/1-update.log" | awk '{print $NF}' | sort -u | tr '\n' ' ')"
grep -E 'VALIDSIG|GOODSIG|Good signature|Signing key|sqv|Preparing' "$L/1-update.log" | head -6 | sed 's/^/   | /'
c apt-cache policy octomx base-files > "$L/1-policy.log" 2>&1
sed 's/^/   /' "$L/1-policy.log"

if [ -n "${APT_PROOF_REFUSE:-}" ]; then
  # [pkg-2] a release the package is not for: apt says why and changes nothing ("apt", as the website
  # tells users; its warning about the command line interface of scripts goes to the log only)
  refused() { # <name> <log> <command...>
    local name=$1 log=$2; shift 2
    c dpkg-query -W -f '${Package} ${Version} ${Status}\n' > "$L/r-before.txt"
    mark "$name"
    c "$@" > "$log" 2>&1; local rc=$?
    grep -v '^WARNING: apt does not have a stable CLI' "$log" | grep -v '^$' | sed 's/^/   | /'
    [ $rc != 0 ] && pass "$name: apt refused (exit $rc)" || fail "$name: apt installed it (exit 0)"
    grep -qE 'unmet dependencies|Unsatisfied dependencies|Depends: ' "$log" && pass "$name: apt names the dependencies that this release cannot give" || fail "$name: no dependency message"
    c dpkg-query -W -f '${Package} ${Version} ${Status}\n' > "$L/r-after.txt"
    cmp -s "$L/r-before.txt" "$L/r-after.txt" && [ ! -e "$R/opt/octomx" ] && [ ! -e "$R/usr/bin/octomx" ] \
      && pass "$name: nothing installed, removed or changed (dpkg's list is the same, no /opt/octomx)" \
      || fail "$name: the system changed: $(diff "$L/r-before.txt" "$L/r-after.txt" | head -5 | tr '\n' ' ')"
  }
  echo "   the release's own indexes (from step 1) are used as well: $(ls "$R"/var/lib/apt/lists/ | grep -c '_Packages$') Packages files"
  step "this release must refuse the package: apt install octomx (way (b))"
  refused "way (b)" "$L/r-b.log" apt install -y octomx
  sed -n '/^---- way (b)/,$p' "$L/hosts.log" | grep -q 'release-assets' && fail "way (b): the .deb was downloaded" || pass "way (b): nothing downloaded (apt stopped before)"
  step "this release must refuse the package: apt install ./$(basename "$LOW") (way (a))"
  refused "way (a)" "$L/r-a.log" sh -c "cd /root && apt install -y ./$(basename "$LOW")"
  [ ! -e "$R/etc/apt/preferences.d/octomx.pref" ] && pass "way (a): octomx.pref not installed (the package was not unpacked)" || fail "octomx.pref is there"
  c apt-get purge -y octomx > /dev/null 2>&1; rm -f "$R/etc/apt/sources.list.d/octomx.sources"
  echo
  echo "apt-proof (refusal): $PASS passed, $FAILN failed (logs in $L)"
  umount -l "$R/proc" 2>/dev/null; umount -l "$R/dev" 2>/dev/null
  [ $FAILN = 0 ]; exit $?
fi
grep -A1 'Candidate' "$L/1-policy.log" | head -1 | grep -q "$LV" && pass "candidate octomx $LV" || fail "octomx candidate"
awk '/^base-files:/{f=1} f&&/Candidate:/{print; exit}' "$L/1-policy.log" | grep -q ' 99$' && \
  echo "   (before the package is installed there is no pin yet: base-files 99 of the test repository is a candidate)"
c apt-get install -y octomx > "$L/1-install.log" 2>&1 && pass "apt-get install octomx" || fail "apt-get install: $(tail -5 "$L/1-install.log")"
sed -n '/^Get:/p;/^Setting up/p;/Processing triggers/p;/^[WEN]:/p;/onffile/p' "$L/1-install.log" | sed 's/^/   /'
grep -q "Configuration file" "$L/1-install.log" && fail "a conffile prompt (the hand-made octomx.sources differs)" || pass "no conffile question: the hand-made octomx.sources is the package's"
ls "$R"/etc/apt/sources.list.d/ | grep -q 'dpkg-' && fail "dpkg left .dpkg-* files: $(ls "$R"/etc/apt/sources.list.d/)" || pass "no .dpkg-dist/.dpkg-old files"
for t in desktop-file-utils hicolor-icon-theme shared-mime-info; do
  grep -q "Processing triggers for $t" "$L/1-install.log" && pass "trigger ran: $t" || echo "   (no trigger line for $t)"
done
grep -q 'x-scheme-handler/magnet=.*octomx.desktop' "$R/usr/share/applications/mimeinfo.cache" && \
grep -q 'x-scheme-handler/ed2k=.*octomx.desktop' "$R/usr/share/applications/mimeinfo.cache" && \
grep -q 'application/x-bittorrent=.*octomx.desktop' "$R/usr/share/applications/mimeinfo.cache" \
  && pass "mimeinfo.cache (update-desktop-database, by trigger) lists octomx.desktop for magnet, ed2k, .torrent" || fail "mimeinfo.cache: $(grep -i octomx "$R/usr/share/applications/mimeinfo.cache")"
# [ver-1] the theme file type of the package: shared-mime-info's trigger built it into /usr/share/mime,
# update-desktop-database lists the hidden entry for it
[ -f "$R/usr/share/mime/packages/octomx-theme.xml" ] && grep -q '\*\.octotheme' "$R/usr/share/mime/globs2" 2>/dev/null \
  && [ -f "$R/usr/share/mime/application/x-octomx-theme.xml" ] \
  && pass "the theme file type: /usr/share/mime/packages/octomx-theme.xml, *.octotheme in globs2 (update-mime-database, by trigger)" \
  || fail "theme type: $(grep octotheme "$R/usr/share/mime/globs2" 2>&1 | head -2)"
grep -q 'application/x-octomx-theme=octomx-theme.desktop' "$R/usr/share/applications/mimeinfo.cache" \
  && grep -q '^NoDisplay=true' "$R/usr/share/applications/octomx-theme.desktop" \
  && pass "mimeinfo.cache: .octotheme files open with the hidden entry octomx-theme.desktop (not in the menu)" \
  || fail "theme handler: $(grep -i octomx-theme "$R/usr/share/applications/mimeinfo.cache")"
[ "$R/usr/share/icons/hicolor/icon-theme.cache" -nt "$R/opt/octomx/MANIFEST.txt" ] 2>/dev/null && pass "hicolor icon-theme.cache rebuilt after the install" || echo "   (icon cache: $(ls -la "$R/usr/share/icons/hicolor/icon-theme.cache" 2>&1))"
grep -E "release-assets|github.com|pool" "$L/hosts.log" | sed 's/^/   /'
grep -q 'octomx.com GET /apt/pool/main/o/octomx/.* -> 302 https://github.com/' "$L/hosts.log" && \
grep -q 'github.com GET /robtacconelli/OctoMX/releases/download/.* -> 302 https://release-assets.githubusercontent.com/' "$L/hosts.log" && \
grep -q 'release-assets.githubusercontent.com GET .* -> 200' "$L/hosts.log" \
  && pass "apt followed octomx.com -> github.com -> release-assets.githubusercontent.com (https, two redirects)" || fail "redirect chain"
c dpkg-query -W -f '${Package} ${Version} ${Status}\n' octomx | sed 's/^/   /'
c apt-cache policy octomx base-files > "$L/1-policy-after.log" 2>&1
sed 's/^/   /' "$L/1-policy-after.log"
awk '/^base-files:/{f=1} f&&/Candidate:/{print; exit}' "$L/1-policy-after.log" | grep -vq ' 99$' && pass "with the package's octomx.pref, base-files 99 of the OctoMX repository is not the candidate (priority 1)" || fail "the pin lets base-files 99 through"
awk '/^octomx:/{f=1} f&&/Candidate:/{print; exit}' "$L/1-policy-after.log" | grep -q " $LV$" && pass "octomx itself stays the candidate (priority 500)" || fail "octomx candidate after the pin"
c apt-get -s upgrade > "$L/1-sim-upgrade.log" 2>&1; grep -q 'base-files' "$L/1-sim-upgrade.log" && fail "apt-get -s upgrade would take base-files 99" || pass "apt-get -s upgrade: nothing from the OctoMX repository but octomx"
c dpkg-query -W -f '${Conffiles}\n' octomx | sed 's/^/   conffile/'

step "the installed program"
V=$(c env QT_QPA_PLATFORM=offscreen /usr/bin/octomx --version 2>&1 | head -1); [ -n "$V" ] && pass "octomx --version: $V" || fail "--version"
c env LD_BIND_NOW=1 QT_QPA_PLATFORM=offscreen /opt/octomx/bin/octomx --version > "$L/2-bindnow.log" 2>&1 && pass "LD_BIND_NOW=1 --version: every symbol resolves against the base system" || fail "LD_BIND_NOW: $(head -3 "$L/2-bindnow.log")"
c ldd /opt/octomx/bin/octomx > "$L/2-ldd.log" 2>&1; grep -q 'not found' "$L/2-ldd.log" && fail "ldd: $(grep 'not found' "$L/2-ldd.log")" || pass "ldd: no library missing"
for p in /opt/octomx/plugins/platforms/libqxcb.so /opt/octomx/bin/octomx-i2p; do
  [ -e "$R$p" ] || continue
  c ldd "$p" 2>&1 | grep -q 'not found' && fail "ldd $p: $(c ldd "$p" | grep 'not found')" || pass "ldd $p: complete"
done
c /opt/octomx/bin/octomx --verify-manifest /opt/octomx > "$L/2-verify-manifest.log" 2>&1 && pass "--verify-manifest /opt/octomx: $(grep -m1 'version' "$L/2-verify-manifest.log" | cut -c1-120)" || fail "--verify-manifest: $(grep -i fail "$L/2-verify-manifest.log" | head -3)"
printf '{ "synchronousWindowSystemEvents": false, "windowFrameMargins": false, "screens": [ { "name": "shot", "x": 0, "y": 0, "width": 1920, "height": 1200, "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1 } ] }\n' > "$R/tmp/offscreen.json"
c sh -c 'cd /tmp && MX_OVERLAY_DISCOVERY=0 MX_PORT_MAPPING=0 QT_QPA_PLATFORM=offscreen:configfile=/tmp/offscreen.json timeout 60 octomx --demo --profile /tmp/p-demo --size 1024x714 --screenshot /tmp/demo.png' > "$L/2-demo.log" 2>&1
[ -s "$R/tmp/demo.png" ] && cp "$R/tmp/demo.png" "$W/demo-in-chroot.png" && pass "--demo --screenshot in the base system: $W/demo-in-chroot.png ($(stat -c %s "$W/demo-in-chroot.png") bytes)" || fail "screenshot: $(tail -3 "$L/2-demo.log")"
c cat /opt/octomx/system-package.txt | sed 's/^/   marker: /'
# [ver-1] the program with the real XDG integration (MX_OS_INTEGRATION=native) for root: the package's
# theme files are used, none are written to /root/.local/share; the copy a 6.00 unpacked elsewhere
# wrote there before (same text, its own Exec) is taken away so that it cannot hide the package's
mkdir -p "$R/root/.local/share/applications"
printf '[Desktop Entry]\nType=Application\nName=OctoMX\nComment=Install an OctoMX theme\nExec=/home/x/OctoMX-6.0-linux-x86_64/bin/octomx %%U\nIcon=octomx\nTerminal=false\nNoDisplay=true\nMimeType=application/x-octomx-theme;\n' \
  > "$R/root/.local/share/applications/octomx-theme.desktop"
c sh -c 'cd /tmp && MX_OS_INTEGRATION=native MX_OVERLAY_DISCOVERY=0 MX_PORT_MAPPING=0 QT_QPA_PLATFORM=offscreen:configfile=/tmp/offscreen.json timeout 60 octomx --demo --profile /tmp/p-demo2 --size 1024x714 --screenshot /tmp/demo2.png' > "$L/2-theme-type.log" 2>&1
[ -s "$R/tmp/demo2.png" ] && [ ! -e "$R/root/.local/share/applications/octomx-theme.desktop" ] && [ ! -e "$R/root/.local/share/mime/packages/octomx-theme.xml" ] \
  && pass "the program (real XDG integration) wrote no theme type or entry for the user and removed the earlier user entry" \
  || fail "user theme files: $(ls "$R"/root/.local/share/applications "$R"/root/.local/share/mime/packages 2>&1 | tr '\n' ' ')"
grep -i 'theme file type' "$L/2-theme-type.log" | sed 's/^/   log: /'
rm -rf "$R/tmp/p-demo2" "$R/tmp/demo2.png"

step "a changed conffile survives an upgrade"
echo "# a line the administrator added" >> "$R/etc/apt/preferences.d/octomx.pref"

step "wrong bytes from the asset host are refused (the high version is published)"
ln -sfn site-high "$W/site"
c apt-get update > "$L/3-update.log" 2>&1 && pass "apt-get update with the next release's index" || fail "update: $(tail -3 "$L/3-update.log")"
for m in flip short long; do
  echo "$m" > "$W/mode"; mark "mode $m"
  c apt-get install -y --only-upgrade octomx > "$L/3-$m.log" 2>&1; rc=$?
  c rm -f /var/cache/apt/archives/partial/octomx_${HV}_amd64.deb /var/cache/apt/archives/octomx_${HV}_amd64.deb
  inst=$(c dpkg-query -W -f '${Version}' octomx)
  if [ $rc != 0 ] && [ "$inst" = "$LV" ]; then pass "$m: apt refused (exit $rc), $LV stays installed"; else fail "$m: exit $rc, installed $inst"; fi
  grep -E '^(Err|E:|W:|  )|Hash|Size|mismatch' "$L/3-$m.log" | head -14 | sed 's/^/   | /'
done
echo normal > "$W/mode"; mark "mode normal"

step "upgrade $LV -> $HV"
c apt-get upgrade -y > "$L/4-upgrade.log" 2>&1 && pass "apt-get upgrade" || fail "upgrade: $(tail -5 "$L/4-upgrade.log")"
sed -n '/^Get:/p;/^Unpacking/p;/^Setting up/p;/^[WEN]:/p' "$L/4-upgrade.log" | sed 's/^/   /'
[ "$(c dpkg-query -W -f '${Version}' octomx)" = "$HV" ] && pass "octomx $HV installed" || fail "version after upgrade"
c env QT_QPA_PLATFORM=offscreen /usr/bin/octomx --version 2>&1 | head -1 | sed 's/^/   --version: /'
grep -q "a line the administrator added" "$R/etc/apt/preferences.d/octomx.pref" && pass "the changed octomx.pref was kept, without a question" || fail "octomx.pref change lost"
grep -q "Configuration file" "$L/4-upgrade.log" && fail "a conffile question on upgrade" || :

step "remove: the program goes, the repository entry stays usable until purge"
c env QT_QPA_PLATFORM=offscreen MX_OVERLAY_DISCOVERY=0 MX_PORT_MAPPING=0 sh -c 'timeout 20 octomx --version >/dev/null 2>&1; mkdir -p /root/.local/share/OctoMX && echo profile > /root/.local/share/OctoMX/settings.json'
c apt-get remove -y octomx > "$L/5-remove.log" 2>&1 && pass "apt-get remove" || fail "remove: $(tail -3 "$L/5-remove.log")"
[ ! -e "$R/opt/octomx" ] && [ ! -e "$R/usr/bin/octomx" ] && [ ! -e "$R/usr/share/applications/octomx.desktop" ] && pass "/opt/octomx, /usr/bin/octomx and the menu entry are gone" || fail "left after remove: $(ls -d "$R/opt/octomx" "$R/usr/bin/octomx" 2>&1)"
c dpkg-query -W -f '${Status}\n' octomx | sed 's/^/   status: /'
c apt-get update > "$L/5-update.log" 2>&1 && ! grep -qE '^(W|E):' "$L/5-update.log" && pass "apt-get update after remove: no warning or error (the key is in octomx.sources)" || fail "update after remove: $(grep -E '^(W|E):' "$L/5-update.log")"
grep -q 'x-scheme-handler/magnet=.*octomx' "$R/usr/share/applications/mimeinfo.cache" && fail "mimeinfo.cache still names octomx" || pass "mimeinfo.cache no longer names octomx.desktop (trigger on remove)"
# [ver-1] after remove the theme type and its entry are gone for everyone, and the user has no copy
# (the package's program never wrote one): .octotheme files are plain zip files again until a copy of
# OctoMX unpacked elsewhere starts (it registers them for its user)
[ ! -e "$R/usr/share/mime/packages/octomx-theme.xml" ] && ! grep -q octotheme "$R/usr/share/mime/globs2" 2>/dev/null \
  && ! grep -q 'x-octomx-theme' "$R/usr/share/applications/mimeinfo.cache" \
  && [ ! -e "$R/root/.local/share/applications/octomx-theme.desktop" ] && [ ! -e "$R/root/.local/share/mime/packages/octomx-theme.xml" ] \
  && pass "the theme file type and its entry are gone (shared-mime-info and desktop triggers on remove), none in /root" \
  || fail "theme type after remove: $(grep -c octotheme "$R/usr/share/mime/globs2" 2>&1) globs, $(ls "$R"/root/.local/share/applications 2>&1 | tr '\n' ' ')"

step "purge: nothing of the package is left; the profile in the home folder stays"
c apt-get purge -y octomx > "$L/6-purge.log" 2>&1 && pass "apt-get purge" || fail "purge: $(tail -3 "$L/6-purge.log")"
LEFT=$(cd "$R" && find . -xdev \( -path ./proc -o -path ./dev -o -path ./root -o -path ./tmp -o -path ./var/lib/apt/lists -o -path ./var/cache/apt -o -path ./var/log \) -prune -o -iname '*octomx*' -print)
[ -z "$LEFT" ] && pass "no file named octomx left outside /root, /tmp, apt's lists, cache and logs" || fail "left after purge: $LEFT"
[ -f "$R/root/.local/share/OctoMX/settings.json" ] && pass "the profile in /root/.local/share/OctoMX is untouched" || fail "purge touched the profile"
c dpkg-query -W -f '${Status}\n' octomx 2>&1 | sed 's/^/   status: /'

step "way (a): apt install ./$(basename "$HIGH") (the repository comes with it)"
ln -sfn site-high "$W/site"
c sh -c "cd /root && apt-get install -y ./$(basename "$HIGH")" > "$L/7-local.log" 2>&1 && pass "apt-get install ./$(basename "$HIGH")" || fail "local install: $(tail -5 "$L/7-local.log")"
grep -E '^(N|W|E):' "$L/7-local.log" | sed 's/^/   /'
[ -f "$R/etc/apt/sources.list.d/octomx.sources" ] && pass "the package installed /etc/apt/sources.list.d/octomx.sources" || fail "no octomx.sources"
c apt-get update > "$L/7-update.log" 2>&1 && ! grep -qE '^(W|E):' "$L/7-update.log" && pass "apt-get update with the package's own octomx.sources" || fail "update: $(grep -E '^(W|E):' "$L/7-update.log")"
c apt-cache policy octomx | sed 's/^/   /'
c apt-get purge -y octomx > "$L/7-purge.log" 2>&1 && pass "purged again" || fail "purge"
rm -rf "$R/root/.local/share/OctoMX" "$R/tmp/p-demo" "$R/tmp/demo.png" "$R/tmp/offscreen.json"

echo
echo "apt-proof: $PASS passed, $FAILN failed (logs in $L)"
umount -l "$R/proc" 2>/dev/null; umount -l "$R/dev" 2>/dev/null
[ $FAILN = 0 ]
