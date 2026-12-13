#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/site/check.sh: check a built octomx.com site before it is uploaded.
#
#   tools/site/check.sh <built dir> [--release <release dir>]
#
# Fails (exit 1, one line per problem) when
#   * a page loads anything from another host (only <a href> links the visitor clicks may leave
#     octomx.com; canonical and Open Graph addresses must be https://octomx.com/...), or a script
#     could make a request or store something. The one exception, in a build with a tag id:
#     js/consent.<hash>.js, loaded as a plain script in <head> of every page, may add the gtm.js
#     script with the built id (no page has a script element for another host), keep the one value
#     "octomx-consent" in localStorage and remove the Google Analytics cookies; every page then has
#     the cookie panel (<template id="consent-tpl">) and Cookie settings, and the Privacy section says
#     who is asked, what is stored and how to change it. Without a tag id none of it may be there;
#   * a referenced file or #anchor is missing, a required file (404, .htaccess, robots.txt, sitemap,
#     icons, Open Graph picture 1200 x 630, font licence) is missing;
#   * a page does not parse cleanly (unclosed or crossed elements, duplicate ids or attributes), or
#     breaks the Content-Security-Policy (inline script or style);
#   * the site is larger than 5 MB or holds an archive;
#   * with --release: version, file names or SHA-256 in the page differ from the release dir (the one
#     other version allowed: "OctoMX <x> and newer" with x not newer than the release);
#   * a torrent of the release does not parse, its info is not exactly name / length / piece length /
#     pieces, name, length or pieces (re-hashed from the archive, with --release) do not match, its
#     first web seed is not the GitHub release address, or the magnet link in the page carries
#     another infohash. Other .torrent files in torrents/ (older releases, which deploy.sh never
#     deletes) only have to parse;
#   * the facts table of index.html (section id="facts") and the one in README.md (between
#     <!-- facts:begin and <!-- facts:end -->) differ in a group, a row or a cell;
#   * a text breaks the rules of tools/check-no-dashes.sh, check-names.sh or check-content.sh (on
#     the built files), or those three scripts fail on the repository.
set -euo pipefail
export PYTHONDONTWRITEBYTECODE=1   # no __pycache__ next to the scripts
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
[ $# -ge 1 ] || { sed -n '3,31p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
rc=0
python3 "$HERE/check.py" "$@" || rc=1
for s in check-no-dashes.sh check-names.sh check-content.sh; do
  if ! out=$("$ROOT/tools/$s" "$ROOT" 2>&1); then
    echo "$out" | tail -n 20
    echo "check: tools/$s fails on the repository" >&2
    rc=1
  fi
done
[ $rc = 0 ] && echo "check: all checks passed"
exit $rc
