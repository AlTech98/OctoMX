#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/site/deploy.sh: upload a built octomx.com site over SFTP with curl.
#
#   tools/site/deploy.sh <built dir> --host <host> --hostkey <SHA256 fingerprint>
#                        (--netrc <file> | --user <name> --key <key file>)
#                        [--port 22] [--remote-dir www] [--dry-run]
#
#   --host        the SFTP server
#   --hostkey     the SHA-256 fingerprint of its host key, as ssh-keygen -lf prints it
#                 ("SHA256:abc..." or the base64 part alone); curl refuses any other server
#   --netrc       a netrc file with "machine <host> login <user> password <password>": the password
#                 is read by curl from there and never appears on a command line or in the output
#   --user/--key  key login instead (used for the local test)
#   --remote-dir  the web root on the server, relative to the login folder or absolute; its last
#                 component must be "www" (default www). Nothing outside it is ever touched.
#   --dry-run     show what would be uploaded and deleted, change nothing
#
# What it does: reads <remote-dir>/.deploy-manifest (SHA-256, size and path of every file the last
# deploy put there; .htaccess denies dot files to the web), uploads the files that are new or
# changed (fingerprinted assets first, then the pages, .htaccess and the manifest last, so a page
# never points to a file that is not there yet), and deletes the files of the old manifest that left
# the site, except anything under torrents/: the torrents of older releases stay reachable (only
# added, never deleted). Files the manifest does not list (put there by hand) are never deleted.
# [pkg-1] The APT repository (apt/, tools/site/build.py --apt): apt/.htaccess is uploaded like the
# site's (it has the redirect of the .deb); InRelease, Release and Release.gpg go up last, after the
# Packages files and .htaccess they name, and the by-hash copies of earlier indexes are never deleted
# (an apt that read the previous InRelease a moment before still finds the Packages it names).
# Run tools/site/check.sh first; this script refuses a folder without the build's marker.
set -euo pipefail
usage() { sed -n '3,27p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
[ $# -ge 1 ] || usage
SITE="" HOST="" HOSTKEY="" NETRC="" USERNAME="" KEY="" PORT=22 RDIR=www DRY=0
while [ $# -gt 0 ]; do
  case "$1" in
    --host) HOST=${2:?}; shift ;;
    --hostkey) HOSTKEY=${2:?}; shift ;;
    --netrc) NETRC=${2:?}; shift ;;
    --user) USERNAME=${2:?}; shift ;;
    --key) KEY=${2:?}; shift ;;
    --port) PORT=${2:?}; shift ;;
    --remote-dir) RDIR=${2:?}; shift ;;
    --dry-run) DRY=1 ;;
    -h|--help) usage ;;
    -*) echo "deploy: unknown option $1" >&2; exit 2 ;;
    *) [ -z "$SITE" ] || { echo "deploy: one folder only" >&2; exit 2; }; SITE=$1 ;;
  esac
  shift
done
[ -n "$SITE" ] && [ -n "$HOST" ] && [ -n "$HOSTKEY" ] || usage
SITE=$(cd "$SITE" && pwd)
[ -f "$SITE/.octomx-site" ] && [ -f "$SITE/index.html" ] || { echo "deploy: $SITE is not a site made by tools/site/build.sh" >&2; exit 1; }
[[ $HOST =~ ^[A-Za-z0-9.-]+$ ]] || { echo "deploy: bad host name" >&2; exit 1; }
[[ $PORT =~ ^[0-9]+$ ]] || { echo "deploy: bad port" >&2; exit 1; }
RDIR=${RDIR%/}
[ "${RDIR##*/}" = www ] || { echo "deploy: --remote-dir must end in www (got $RDIR)" >&2; exit 1; }
case "/${RDIR#/}/" in */../*|*/./*|*//*) echo "deploy: --remote-dir must be a plain path" >&2; exit 1 ;; esac
[[ $RDIR =~ ^[A-Za-z0-9._/-]+$ ]] || { echo "deploy: --remote-dir has odd characters" >&2; exit 1; }
FP=${HOSTKEY#SHA256:}
while [ $(( ${#FP} % 4 )) -ne 0 ]; do FP="$FP="; done
[[ $FP =~ ^[A-Za-z0-9+/]{43}=$ ]] || { echo "deploy: --hostkey is not a SHA-256 fingerprint" >&2; exit 1; }

AUTH=()
if [ -n "$NETRC" ]; then
  [ -r "$NETRC" ] || { echo "deploy: cannot read the netrc file" >&2; exit 1; }
  AUTH=(--netrc-file "$NETRC")
elif [ -n "$KEY" ] && [ -n "$USERNAME" ]; then
  AUTH=(--user "$USERNAME:" --key "$KEY")
  [ -f "$KEY.pub" ] && AUTH+=(--pubkey "$KEY.pub")
else
  echo "deploy: give --netrc <file>, or --user and --key" >&2; exit 1
fi
# sftp://host/~/www/ is relative to the login folder, sftp://host/abs/www/ is absolute; the SFTP
# commands (rm) take the path the same way
if [ "${RDIR:0:1}" = / ]; then BASEURL="sftp://$HOST:$PORT$RDIR"; QPATH=$RDIR
else BASEURL="sftp://$HOST:$PORT/~/$RDIR"; QPATH=$RDIR; fi
CURL=(curl -sS --fail --hostpubsha256 "$FP" "${AUTH[@]}" --connect-timeout 30 --retry 2)

WORK=$(mktemp -d "${TMPDIR:-/tmp}/octomx-deploy.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
# local manifest: sha256 size path (no dot files but .htaccess, no build marker)
( cd "$SITE" && find . -type f ! -name .octomx-site ! -name .deploy-manifest -print0 | sort -z |
  while IFS= read -r -d '' f; do
    f=${f#./}
    case "$f" in .*/*|*/.*) [ "$f" = .htaccess ] || [ "$f" = apt/.htaccess ] || continue ;; esac
    [[ $f =~ ^[A-Za-z0-9._/-]+$ ]] || { echo "deploy: file name with odd characters: $f" >&2; exit 1; }
    printf '%s %s %s\n' "$(sha256sum "$f" | cut -c1-64)" "$(stat -c %s "$f")" "$f"
  done ) > "$WORK/local"
# remote manifest (none on the first deploy)
if "${CURL[@]}" -o "$WORK/remote" "$BASEURL/.deploy-manifest" 2>"$WORK/err"; then :; else
  if grep -q -i -E "no such file|not found|\(78\)" "$WORK/err"; then : > "$WORK/remote"
  else echo "deploy: cannot read the remote manifest:" >&2; sed 's/^/  /' "$WORK/err" >&2; exit 1; fi
fi
python3 - "$WORK/local" "$WORK/remote" "$WORK" <<'PY'
import sys
def read(p):
    out = {}
    for line in open(p, encoding="utf-8"):
        parts = line.rstrip("\n").split(" ", 2)
        if len(parts) == 3:
            out[parts[2]] = parts[0]
    return out
loc, rem, work = read(sys.argv[1]), read(sys.argv[2]), sys.argv[3]
changed = [p for p in sorted(loc) if rem.get(p) != loc[p]]
signed = ("apt/dists/stable/InRelease", "apt/dists/stable/Release", "apt/dists/stable/Release.gpg")
late = lambda p: p.endswith(".html") or p in (".htaccess", "apt/.htaccess", "robots.txt", "sitemap.xml",
                                               "site.webmanifest", "release.json") + signed
stays = lambda p: p.startswith("torrents/") or "/by-hash/" in p
first = [p for p in changed if not late(p)]
last = [p for p in changed if late(p) and p not in signed] + [p for p in changed if p in signed]
gone = [p for p in sorted(rem) if p not in loc and not stays(p)]
kept = [p for p in sorted(rem) if p not in loc and stays(p)]
for name, lst in (("up1", first), ("up2", last), ("gone", gone), ("kept", kept)):
    open(f"{work}/{name}", "w").write("".join(p + "\n" for p in lst))
PY
n1=$(wc -l < "$WORK/up1"); n2=$(wc -l < "$WORK/up2"); ng=$(wc -l < "$WORK/gone"); nk=$(wc -l < "$WORK/kept")
echo "deploy: $HOST:$RDIR: $((n1 + n2)) file(s) to upload, $ng to delete, $nk torrent(s) and APT by-hash file(s) of earlier releases kept"
if [ $DRY = 1 ]; then
  sed 's/^/  upload /' "$WORK/up1" "$WORK/up2"; sed 's/^/  delete /' "$WORK/gone"; sed 's/^/  keep   /' "$WORK/kept"
  exit 0
fi
upload() { # <list file>: one curl run, one connection
  [ -s "$1" ] || return 0
  local cfg=$WORK/cfg; : > "$cfg"
  while IFS= read -r f; do
    printf 'upload-file = "%s"\nurl = "%s/%s"\n' "$SITE/$f" "$BASEURL" "$f" >> "$cfg"
  done < "$1"
  "${CURL[@]}" --ftp-create-dirs -K "$cfg" -o /dev/null
}
upload "$WORK/up1"
upload "$WORK/up2"
if [ -s "$WORK/gone" ]; then
  Q=()
  while IFS= read -r f; do Q+=(-Q "*rm $QPATH/$f"); done < "$WORK/gone"   # "*": a file already gone is no error
  "${CURL[@]}" "${Q[@]}" -o /dev/null "$BASEURL/"
fi
# the new manifest: what is there now (with the torrents of earlier releases, so they stay listed)
cat "$WORK/local" > "$WORK/manifest"
if [ -s "$WORK/kept" ]; then grep -F -f "$WORK/kept" "$WORK/remote" | while IFS= read -r l; do
  p=${l#* }; p=${p#* }; grep -qxF "$p" "$WORK/kept" && echo "$l"; done >> "$WORK/manifest"; fi
"${CURL[@]}" -T "$WORK/manifest" "$BASEURL/.deploy-manifest" -o /dev/null
echo "deploy: done ($((n1 + n2)) uploaded, $ng deleted)"
