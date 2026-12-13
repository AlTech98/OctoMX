#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/site/build.sh: build the static octomx.com site from website/ and a release folder.
#
#   tools/site/build.sh <release dir> --out <dir> [--mirrors <file>] [--date YYYY-MM-DD]
#                       [--tag vX.Y.Z] [--notes <release notes .md>] [--force-https]
#                       [--ed2k-web-source] [--gtm <id>] [--apt <repository dir>] [--no-check]
#
#   <release dir>  a folder with the three archives (and, since 6.00, octomx_<X.YY>_amd64.deb),
#                  SHA256SUMS and SHA256SUMS.sig, for example
#                  build/published-5.14. Version, file names, sizes and checksums come from there
#                  (every archive is hashed and must match SHA256SUMS); the archives are never copied.
#   --out          the folder for the site (emptied first; it must be empty or a site built before)
#   --mirrors      the download sources (default website/mirrors.json, format in tools/site/build.py)
#   --date         the release date; without it `gh release view <tag>` is asked
#   --tag          the release tag (default v<version>.0)
#   --notes        the release notes; their "In this release" list becomes "What is new". Default:
#                  <release dir>/../release-notes/<tag>.md when it exists
#   --force-https  turn on the http to https redirect in .htaccess (once the certificate is live)
#   --ed2k-web-source  the eD2k links carry |s=<GitHub address>| (default: the plain link)
#   --gtm          the Google Tag Manager id of the Google tag on both pages (default: "gtm" in
#                  website/site.json), loaded by js/consent.js: in Europe only after "Accept" in the
#                  cookie panel. --gtm "" builds the site without any tag and without the panel: then
#                  the strict Content-Security-Policy and the footer line that the site sets no cookies
#   --apt          the APT repository made by tools/release/apt-repo.py for this release: served as
#                  https://octomx.com/apt/, and the download section shows how to add it
#   --no-check     do not run tools/site/check.sh on the result
#
# Besides the site: <out>/../release-links.md, the links of every package for the GitHub release
# page (GitHub download, torrent, magnet, eD2k, SHA-256). The torrents are made by
# tools/site/make-torrent.py, the eD2k links by tools/site/ed2k-link.py.
#
# Needs python3 (3.9 or newer) with Pillow. Nothing is downloaded. Example:
#   tools/site/build.sh build/published-5.14 --date 2026-12-10 --out build/site
set -euo pipefail
export PYTHONDONTWRITEBYTECODE=1   # no __pycache__ next to the scripts
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
[ $# -ge 1 ] || { sed -n '3,34p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
CHECK=1
ARGS=()
RELEASE=""
OUT=""
while [ $# -gt 0 ]; do
  case "$1" in
    --no-check) CHECK=0 ;;
    --out) OUT=${2:?--out needs a folder}; ARGS+=("$1" "$2"); shift ;;
    --mirrors|--date|--tag|--notes|--apt) ARGS+=("$1" "${2:?$1 needs a value}"); shift ;;
    --force-https|--ed2k-web-source) ARGS+=("$1") ;;
    --gtm) [ $# -ge 2 ] || { echo "build.sh: --gtm needs a value (\"\" for no tag)" >&2; exit 2; }
           ARGS+=("--gtm=$2"); shift ;;
    -h|--help) sed -n '3,34p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    -*) echo "build.sh: unknown option $1" >&2; exit 2 ;;
    *) [ -z "$RELEASE" ] || { echo "build.sh: one release folder only" >&2; exit 2; }; RELEASE=$1 ;;
  esac
  shift
done
[ -n "$RELEASE" ] || { echo "build.sh: no release folder given" >&2; exit 2; }
[ -n "$OUT" ] || { echo "build.sh: --out <dir> is required" >&2; exit 2; }
command -v python3 >/dev/null || { echo "build.sh: python3 is needed" >&2; exit 1; }
python3 -c 'import sys; assert sys.version_info >= (3, 9)' 2>/dev/null || { echo "build.sh: python3 3.9 or newer is needed" >&2; exit 1; }
python3 -c 'import PIL' 2>/dev/null || { echo "build.sh: Pillow is needed (Debian/Ubuntu: apt install python3-pil)" >&2; exit 1; }
python3 "$HERE/build.py" "$RELEASE" "${ARGS[@]}"
if [ $CHECK = 1 ]; then
  "$HERE/check.sh" "$OUT" --release "$RELEASE"
fi
