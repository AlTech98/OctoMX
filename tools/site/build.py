# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/site/build.py: makes the static octomx.com site from website/ and a release folder.

Called by tools/site/build.sh (read that file for the options). Python 3.9+ standard library and
Pillow (for the favicon PNGs and the Open Graph picture). Everything about the release (version,
file names, sizes, SHA-256, date) comes from the release folder and the options: nothing about a
version is typed in website/. The archives are never copied into the output.

mirrors file (website/mirrors.json is the one that ships):
  {
    "mirrors": [
      {"id": "github", "name": "GitHub", "webseed": true,
       "url": "https://github.com/robtacconelli/OctoMX/releases/download/{tag}/{file}"},
      {"id": "example", "name": "Example mirror", "url": "https://mirror.example/octomx/{version}/{file}",
       "webseed": true,                           # optional: also a web seed of the torrents
       "versions": ["6.00"]}                      # optional: only for these versions
    ]
  }
  Placeholders in "url": {version} (6.00), {tag} (v6.0.0), {file}. Only https:// URLs. An entry
  "github" is required and comes first: it is the main source (the big button, SHA256SUMS and
  SHA256SUMS.sig) and the first web seed; the other entries are listed as "Also from".

Google tag: website/site.json {"gtm": "GTM-XXXXXXX"} (or --gtm <id>, which wins; "" for none). With
an id, both pages load /js/consent.<hash>.js (website/js/consent.js with the id in the address
https://www.googletagmanager.com/gtm.js?id=<id>) as a plain script in <head>: it asks a visitor in
Europe first, in the panel of <template id="consent-tpl"> at the end of the page, and adds the gtm.js
script element only when the tag may load (no page has a script element for a Google host). .htaccess
gets the Content-Security-Policy of the block "csp-google-tag" instead of "csp-strict", the footer says
that the site counts visits with Google Analytics (in Europe only after "Accept") and has "Cookie
settings", and the page has the Privacy section. Without an id the site has no tag, no panel, the strict
policy and the line that it sets no cookies.

Debian and Ubuntu: when SHA256SUMS lists octomx_<version>_amd64.deb (tools/release/pack-deb.sh), the
download section has a Debian / Ubuntu block with its link and the apt command; with --apt <folder> (a
repository made by tools/release/apt-repo.py for the same version) the folder is copied to /apt/
(https://octomx.com/apt/, with its own .htaccess: the redirect of the .deb to the GitHub release, cache
and types) and the block also shows how to add the repository, with the key's fingerprint.

torrents: one single-file BitTorrent v1 torrent per archive (tools/site/make-torrent.py), served as
/torrents/<archive>.torrent, with the web seeds above in url-list and a magnet link next to it.
"""
import argparse
import datetime as dt
import hashlib
import html
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "release"))
import mxversion  # noqa: E402  [ver-1] the names of a version: shown 6.00, folder 6.0, tag v6.0.0, deb 6.00

ROOT = Path(__file__).resolve().parents[2]
WEB = ROOT / "website"
BASE_URL = "https://octomx.com/"
REPO = "https://github.com/robtacconelli/OctoMX"

# Trackers of the torrents: the first three of the program's own default list "Extra trackers added
# to magnet links" (bt::ExtraTrackers in src/api/settings_schema.cpp). They are outside the info
# dictionary, so they do not change the infohash; a torrent also works with its web seed and DHT alone.
TRACKERS = [
    "udp://tracker.opentrackr.org:1337/announce",
    "udp://open.stealth.si:80/announce",
    "udp://tracker.torrent.eu.org:451/announce",
]
PLATFORM_NAMES = {"windows": "Windows 10/11, 64-bit", "linux": "Linux x86_64",
                  "macos": "macOS 14.4 or newer, Apple Silicon and Intel"}

PLATFORMS = [
    # key, archive suffix, label, requirement line, short label for the hero button
    ("windows", "win64.zip", "Windows", "10 and 11, 64-bit", "Windows"),
    ("linux", "linux-x86_64.tar.xz", "Linux", "x86_64, glibc 2.38 or newer", "Linux"),
    ("macos", "macos-universal.zip", "macOS", "14.4 or newer, Apple Silicon and Intel", "macOS"),
]


def die(msg):
    print("build: " + msg, file=sys.stderr)
    sys.exit(1)


def esc(s):
    return html.escape(str(s), quote=True)


def sha256_file(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


# ------------------------------------------------------------------------------------------------
# release folder

def read_release(rdir, tag_opt):
    rdir = Path(rdir)
    if not rdir.is_dir():
        die(f"no release folder {rdir}")
    sums_p = rdir / "SHA256SUMS"
    if not sums_p.is_file():
        die(f"{rdir} has no SHA256SUMS")
    if not (rdir / "SHA256SUMS.sig").is_file():
        die(f"{rdir} has no SHA256SUMS.sig")
    sums = {}
    for line in sums_p.read_text(encoding="utf-8").splitlines():
        if not line.strip():
            continue
        m = re.fullmatch(r"([0-9a-f]{64}) [ *]?(\S+)", line.strip())
        if not m:
            die(f"SHA256SUMS: line not understood: {line!r}")
        sums[m.group(2)] = m.group(1)
    version = None
    pkgs = []
    for key, suffix, label, req, short in PLATFORMS:
        found = [f for f in sums if re.fullmatch(r"OctoMX-(\d+\.\d+(?:\.\d+)?)-" + re.escape(suffix), f)]
        if len(found) != 1:
            die(f"SHA256SUMS must list exactly one OctoMX-<version>-{suffix} (found {found})")
        name = found[0]
        v = re.match(r"OctoMX-([^-]+)-", name).group(1)
        if version is None:
            version = v
        elif v != version:
            die(f"two versions in one release folder: {version} and {v}")
        p = rdir / name
        if not p.is_file():
            die(f"{name} is listed in SHA256SUMS but not in {rdir}")
        digest = sha256_file(p)
        if digest != sums[name]:
            die(f"{name}: SHA-256 of the file differs from SHA256SUMS")
        pkgs.append({"key": key, "file": name, "sha256": digest, "size": p.stat().st_size,
                     "label": label, "req": req, "short": short})
    # [ver-1] the file names carry the shown version (6.00, tools/release/mxversion.py); the tag is the
    # full one (v6.0.0, or --tag for a patch release v6.0.1, whose files are still named 6.00)
    nums = [int(x) for x in version.split(".")] + [0]
    full = tag_opt[1:] if tag_opt else f"{nums[0]}.{nums[1]}.{nums[2] if len(nums) > 3 else 0}"
    try:
        if mxversion.shown(full) != version:
            die(f"the tag v{full} is version {mxversion.shown(full)}, the archives are named {version}")
    except ValueError as e:
        die(f"--tag {tag_opt}: {e}")
    tag = mxversion.tag(full)
    # [pkg-1] the Debian package, one more line of SHA256SUMS since 6.00 (optional)
    deb = None
    debs = [f for f in sums if re.fullmatch(r"octomx_\d+\.\d+(?:[.+]\d+)?_amd64\.deb", f)]
    if len(debs) > 1:
        die(f"SHA256SUMS lists more than one .deb: {debs}")
    if debs:
        name = debs[0]
        if name != f"octomx_{mxversion.deb(full)}_amd64.deb":
            die(f"{name} is not the package of version {full} (octomx_{mxversion.deb(full)}_amd64.deb)")
        p = rdir / name
        if not p.is_file():
            die(f"{name} is listed in SHA256SUMS but not in {rdir}")
        digest = sha256_file(p)
        if digest != sums[name]:
            die(f"{name}: SHA-256 of the file differs from SHA256SUMS")
        deb = {"file": name, "sha256": digest, "size": p.stat().st_size}
    return {"version": version, "tag": tag, "packages": pkgs, "deb": deb,
            "folder": mxversion.folder(full), "deb_version": mxversion.deb(full)}


def read_apt(adir, rel):
    """[pkg-1] the repository folder of tools/release/apt-repo.py: repo.json, the signed indexes and the
    public key, for the version of the release folder"""
    adir = Path(adir)
    try:
        info = json.loads((adir / "repo.json").read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        die(f"--apt {adir}: no repo.json from tools/release/apt-repo.py ({e})")
    for n in ("dists/stable/InRelease", "dists/stable/Release", "dists/stable/Release.gpg",
              "dists/stable/main/binary-amd64/Packages", "octomx-archive-keyring.gpg", "octomx.sources", ".htaccess"):
        if not (adir / n).is_file():
            die(f"--apt {adir}: {n} is missing")
    if info.get("version") != rel["deb_version"]:
        die(f"--apt {adir}: the repository has octomx {info.get('version')}, the release folder {rel['deb_version']}")
    if not re.fullmatch(r"[0-9A-F]{40}", info.get("fingerprint", "")):
        die(f"--apt {adir}: repo.json has no key fingerprint")
    if rel["deb"] and (info.get("file") != rel["deb"]["file"] or info.get("sha256") != rel["deb"]["sha256"]):
        die(f"--apt {adir}: the repository lists another {info.get('file')} than the release folder")
    big = [f for f in adir.rglob("*") if f.is_file() and f.stat().st_size > 1_000_000]
    if big and info.get("pool_mode") != "copy":
        die(f"--apt {adir}: large files in a repository whose .deb redirects: {big}")
    return info


def release_date(tag, date_opt):
    if date_opt:
        try:
            return dt.date.fromisoformat(date_opt)
        except ValueError:
            die(f"--date {date_opt!r} is not YYYY-MM-DD")
    if shutil.which("gh"):
        try:
            out = subprocess.run(["gh", "release", "view", tag, "--repo", "robtacconelli/OctoMX",
                                  "--json", "publishedAt", "--jq", ".publishedAt"],
                                 capture_output=True, text=True, timeout=30)
            if out.returncode == 0 and out.stdout.strip():
                return dt.date.fromisoformat(out.stdout.strip()[:10])
        except (OSError, subprocess.TimeoutExpired, ValueError):
            pass
    die(f"no release date: give --date YYYY-MM-DD (gh release view {tag} did not answer)")


def human_date(d):
    return f"{d.day} {d.strftime('%B')} {d.year}"


def human_size(n):
    mb = n / (1024 * 1024)
    return f"{mb:.1f} MB"


# ------------------------------------------------------------------------------------------------
# mirrors

def read_mirrors(path, rel):
    path = Path(path)
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        die(f"mirrors file {path}: {e}")
    mirrors = data.get("mirrors")
    if not isinstance(mirrors, list) or not mirrors:
        die(f"{path}: \"mirrors\" must be a list with at least one entry")
    unknown = set(data) - {"mirrors"}
    if unknown:
        die(f"{path}: unknown key(s) {sorted(unknown)}")
    ids = set()
    use = []
    for m in mirrors:
        for k in ("id", "name", "url"):
            if not isinstance(m.get(k), str) or not m[k].strip():
                die(f"{path}: every mirror needs a text \"{k}\"")
        bad = set(m) - {"id", "name", "url", "webseed", "versions"}
        if bad:
            die(f"{path}: mirror {m['id']}: unknown key(s) {sorted(bad)}")
        if not re.fullmatch(r"[a-z0-9][a-z0-9-]*", m["id"]) or m["id"] in ids:
            die(f"{path}: mirror id {m['id']!r} must be unique, lower case letters, digits and -")
        ids.add(m["id"])
        if not m["url"].startswith("https://") or "{file}" not in m["url"]:
            die(f"{path}: mirror {m['id']}: url must start with https:// and contain {{file}}")
        if not isinstance(m.get("webseed", False), bool):
            die(f"{path}: mirror {m['id']}: webseed is true or false")
        vs = m.get("versions")
        if vs is not None and rel["version"] not in vs:
            continue
        use.append(m)
    if not use or use[0]["id"] != "github":
        die(f"{path}: the first mirror must be the \"github\" entry")
    return use


def mirror_url(m, rel, fname):
    return (m["url"].replace("{version}", rel["version"]).replace("{tag}", rel["tag"])
            .replace("{file}", fname))


def webseeds(mirrors, rel, fname):
    """GitHub first, then every other mirror marked as a web seed."""
    return [mirror_url(m, rel, fname) for m in mirrors if m["id"] == "github" or m.get("webseed")]


def load_tool(name):
    import importlib.util
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), Path(__file__).with_name(name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def load_make_torrent():
    return load_tool("make-torrent")


def make_ed2k_links(rel, mirrors, rdir, web_source):
    """eD2k link per archive; with web_source the GitHub address goes in as |s=...| (read by OctoMX
    only if its engine uses it: see the build option --ed2k-web-source)."""
    ek = load_tool("ed2k-link")
    for p in rel["packages"]:
        d = ek.ed2k_hash(str(Path(rdir) / p["file"]))
        p["ed2k_hash"] = d.hex().upper()
        p["ed2k"] = ek.ed2k_link(p["file"], p["size"], d,
                                 [mirror_url(mirrors[0], rel, p["file"])] if web_source else [])


def make_torrents(rel, date, mirrors, rdir, out):
    mt = load_make_torrent()
    (out / "torrents").mkdir()
    for p in rel["packages"]:
        ws = webseeds(mirrors, rel, p["file"])
        data, ih, info = mt.make(str(Path(rdir) / p["file"]), ws, date,
                                 f"OctoMX {rel['version']} for {PLATFORM_NAMES[p['key']]}, {BASE_URL}",
                                 TRACKERS)
        (out / "torrents" / (p["file"] + ".torrent")).write_bytes(data)
        p["infohash"] = ih
        p["torrent"] = "/torrents/" + p["file"] + ".torrent"
        p["magnet"] = mt.magnet(ih, p["file"], p["size"], ws)


# ------------------------------------------------------------------------------------------------
# pixel art (website/pixel-art.txt) to inline SVG

def read_pixel_art():
    arts = {}
    cur = None
    for raw in (WEB / "pixel-art.txt").read_text(encoding="utf-8").splitlines():
        line = raw.rstrip()
        if line.startswith("#") and cur is None:
            continue
        if line.startswith("== "):
            cur = {"name": line[3:].strip(), "pal": {}, "rows": []}
            arts[cur["name"]] = cur
            continue
        if cur is None:
            continue
        if not line:
            cur = None
            continue
        if line.startswith("= "):
            ch, col = line[2:].split()
            cur["pal"][ch] = col
            continue
        cur["rows"].append(line)
    for a in arts.values():
        w = max(len(r) for r in a["rows"])
        a["w"], a["h"] = w, len(a["rows"])
        for r in a["rows"]:
            for ch in r:
                if ch != "." and ch not in a["pal"]:
                    die(f"pixel-art {a['name']}: colour {ch!r} has no palette line")
    return arts


def art_paths(a, dx=0, dy=0, colour_map=None):
    by_col = {}
    for y, r in enumerate(a["rows"]):
        x = 0
        while x < len(r):
            ch = r[x]
            if ch == ".":
                x += 1
                continue
            x0 = x
            while x < len(r) and r[x] == ch:
                x += 1
            col = a["pal"][ch]
            if colour_map:
                col = colour_map.get(col, col)
            by_col.setdefault(col, []).append(f"M{x0 + dx} {y + dy}h{x - x0}v1h-{x - x0}z")
    return "".join(f'<path fill="{c}" d="{"".join(d)}"/>' for c, d in by_col.items())


def art_svg(a, size=None, cls="px", label=None):
    w, h = a["w"], a["h"]
    scale = size / max(w, h) if size else 1
    aria = f' role="img" aria-label="{esc(label)}"' if label else ' aria-hidden="true" focusable="false"'
    return (f'<svg class="{cls}" viewBox="0 0 {w} {h}" width="{w * scale:g}" height="{h * scale:g}" '
            f'shape-rendering="crispEdges"{aria}>{art_paths(a)}</svg>')


def wordmark_svg(arts):
    """The name in pixel letters: "Octo" pink, "MX" green as on the badge, with a 3-D edge."""
    parts = [("O", "pink"), ("c", "pink"), ("t", "pink"), ("o", "pink"), ("M", "green"), ("X", "green")]
    colours = {"pink": ("#f2559f", "#b0246c", "#ff9fd0"), "green": ("#00ff00", "#008000", "#9cff9c")}
    x = 0
    face, edge = [], []
    gap = 1
    for ch, c in parts:
        a = arts["glyph-" + ch]
        f, e, hi = colours[c]
        top = 9 - a["h"]
        edge.append(art_paths(a, x + 0.5, top + 0.5, {"#000000": e}))
        face.append(art_paths(a, x, top, {"#000000": f}))
        x += a["w"] + gap
        if ch == "o":
            x += 1
    w = x - gap + 0.5
    h = 9.5
    return (f'<svg class="wordmark" viewBox="0 0 {w} {h}" shape-rendering="crispEdges" aria-hidden="true" '
            f'focusable="false">{"".join(edge)}{"".join(face)}</svg>')


# ------------------------------------------------------------------------------------------------
# release notes ("In this release" list)

def inline_md(s):
    s = esc(s)
    s = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", s)
    s = re.sub(r"`(.+?)`", r"<code>\1</code>", s)
    s = re.sub(r"\(issue #(\d+)\)",
               lambda m: f'(<a href="{REPO}/issues/{m.group(1)}">issue #{m.group(1)}</a>)', s)
    return s


def release_notes(path):
    if not path:
        return None
    text = Path(path).read_text(encoding="utf-8")
    m = re.search(r"^## In this release\s*\n(.*?)(?=^## |\Z)", text, re.S | re.M)
    if not m:
        return None
    items = [l[2:].strip() for l in m.group(1).splitlines() if l.startswith("- ")]
    intro = text.split("\n\n")[1].strip() if text.count("\n\n") >= 1 else ""
    if intro.startswith("#") or intro.startswith("- "):
        intro = ""
    lis = "\n".join(f"<li>{inline_md(i)}</li>" for i in items)
    return (f'<p class="notes-intro">{inline_md(intro)}</p>\n' if intro else "") + f'<ul class="notes">\n{lis}\n</ul>'


# ------------------------------------------------------------------------------------------------
# download section (generated: it depends on the release and the mirrors)

PKG_NOTE = "The same file over BitTorrent or eD2k, with the same SHA-256."
ED2K_NOTE = ("<b>Torrent, magnet and eD2k</b> links lead to the same files, with the same SHA-256: open them in "
             "OctoMX or in any client of that network (with the recommended settings of its Setup Wizard, "
             "OctoMX opens them itself). The torrent, and the magnet link in OctoMX, also fetch from GitHub "
             "when nobody shares the file yet; the eD2k link needs somebody who shares it on eD2k or Kad.")
ED2K_NOTE_WEB = ("<b>Torrent, magnet and eD2k</b> links lead to the same files, with the same SHA-256: open them in "
                 "OctoMX or in any client of that network (with the recommended settings of its Setup Wizard, "
                 "OctoMX opens them itself). The torrent, and the magnet link in OctoMX, also fetch from GitHub "
                 "when nobody shares the file yet. The eD2k link names GitHub as a web source too: OctoMX 5.15 and "
                 "newer fetch from it; other eD2k clients may need somebody who shares the file on eD2k or Kad.")


def downloads_html(rel, date, mirrors, arts, ed2k_web=False):
    out = []
    first = mirrors[0]
    for p in rel["packages"]:
        f = p["file"]
        srcs = [(m, mirror_url(m, rel, f)) for m in mirrors]
        main_url = srcs[0][1]
        sha = p["sha256"]
        steps = START_STEPS[p["key"]](rel, f)
        more = ""
        alt = [f'<li><a class="src" href="{esc(u)}" data-src="{esc(m["id"])}">{esc(m["name"])}</a></li>'
               for m, u in srcs[1:]]
        if alt:
            more = (f'<div class="sources"><span class="sources-h" id="src-{p["key"]}">Also from</span>'
                    f'<ul aria-labelledby="src-{p["key"]}">{"".join(alt)}</ul></div>')
        sha_lines = "<wbr>".join(sha[i:i + 16] for i in range(0, 64, 16))
        out.append(f'''
<section class="pkg" id="dl-{p['key']}" aria-labelledby="h-{p['key']}" data-os="{p['key']}">
  <div class="pkg-head">
    {art_svg(arts['os-' + p['key']], 32)}
    <div>
      <h3 id="h-{p['key']}">{esc(p['label'])}</h3>
      <p class="pkg-req">{esc(p['req'])}</p>
    </div>
  </div>
  <p class="pkg-file"><code>{esc(f)}</code> <span class="pkg-size" title="{p['size']:,} bytes">{human_size(p['size'])}</span></p>
  <a class="btn95 btn-dl" href="{esc(main_url)}" data-src="{esc(first['id'])}" data-file="{esc(f)}">
    <span class="btn-in">{art_svg(arts['arrow-down'], 16)}Download from {esc(first['name'])}</span></a>
  {more}
  <div class="bt">
    <a class="bt-link" href="{esc(p['torrent'])}" download type="application/x-bittorrent">{art_svg(arts['torrent'], 16)}Torrent</a>
    <a class="bt-link" href="{esc(p['magnet'])}" data-infohash="{p['infohash']}">{art_svg(arts['magnet'], 16)}Magnet</a>
    <a class="bt-link" href="{esc(p['ed2k'])}">{art_svg(arts['ed2k'], 16)}eD2k</a>
  </div>
  <p class="bt-note">{PKG_NOTE}</p>
  <div class="sha">
    <span class="sha-label" id="sha-{p['key']}">SHA-256</span>
    <div class="sha-row">
      <code class="field sha-value" aria-labelledby="sha-{p['key']}" data-sha="{sha}" tabindex="0">{sha_lines}</code>
      <button class="btn95 btn-copy" type="button" data-copy="{sha}" hidden><span class="btn-in">Copy</span></button>
    </div>
  </div>
  <details class="howto">
    <summary>How to start it</summary>
    <ol>
{steps}
    </ol>
  </details>
</section>''')
    out.append(f'<p class="bt-all">{art_svg(arts["info"], 16)}<span>{ED2K_NOTE_WEB if ed2k_web else ED2K_NOTE}</span></p>')
    return "\n".join(out)


def _li(items):
    return "\n".join(f"      <li>{i}</li>" for i in items)


START_STEPS = {
    "windows": lambda v, f: _li([
        f"Unzip <code>{esc(f)}</code> anywhere and double-click <code>octomx.exe</code>. Nothing is installed.",
        "The program is not code-signed: an antivirus or SmartScreen may ask at the first start.",
        "Windows Firewall may ask whether OctoMX may accept connections.",
    ]),
    "linux": lambda v, f: _li([
        # [ver-1] the folder inside keeps the plain numbers (OctoMX-6.0-..., what a 5.x installs)
        f"<code>tar xf {esc(f)}</code> and run <code>OctoMX-{esc(v['folder'])}-linux-x86_64/octomx</code>. "
        "Qt does not need to be installed.",
        "Run <code>./install-desktop-entry.sh</code> once for a menu entry and icon.",
        "Needs glibc 2.38 or newer and a libstdc++ from GCC 14 or newer (for example Ubuntu 24.04, "
        "Debian 13, Fedora 40 and later), the normal desktop libraries and OpenSSL 3 for HTTPS. It uses X11; "
        "on Wayland desktops it runs through XWayland.",
    ]),
    "macos": lambda v, f: _li([
        f"Unzip <code>{esc(f)}</code> (one app for Apple Silicon and Intel Macs) and drag "
        "<code>OctoMX.app</code> into Applications.",
        "The first time on macOS 14: right-click <code>OctoMX.app</code>, choose <b>Open</b>, then "
        "<b>Open</b> again. On macOS 15 and newer: try to open it once, then System Settings &gt; "
        "Privacy &amp; Security &gt; <b>Open Anyway</b>. The app has no Apple Developer ID signature.",
        "<code>README-mac.txt</code> in the archive has the details.",
    ]),
}


def fingerprint_groups(fpr):
    return " ".join(fpr[i:i + 4] for i in range(0, len(fpr), 4))


def cmd_box(cmd, label):
    """[pkg-1] commands to type, with a Copy button (the script shows it; the text stays selectable)"""
    return (f'<div class="cmd-row"><pre class="field cmd-value" aria-label="{esc(label)}" tabindex="0">{esc(cmd)}</pre>'
            f'<button class="btn95 btn-copy" type="button" data-copy="{esc(cmd)}" hidden><span class="btn-in">Copy</span></button></div>')


APT_SOURCES = "/etc/apt/sources.list.d/octomx.sources"


def deb_html(rel, mirrors, apt, arts):
    """[pkg-1] the Debian / Ubuntu block: (a) the .deb of the release with apt install, (b) the
    repository; empty when the release has no .deb"""
    deb = rel["deb"]
    if not deb:
        return ""
    url = mirror_url(mirrors[0], rel, deb["file"])
    sha_lines = "<wbr>".join(deb["sha256"][i:i + 16] for i in range(0, 64, 16))
    parts = [f'''
<section class="pkg-deb" id="dl-deb" aria-labelledby="h-deb">
  <div class="pkg-head">
    {art_svg(arts['os-linux'], 32)}
    <div>
      <h3 id="h-deb">Debian and Ubuntu</h3>
      <p class="pkg-req">Ubuntu 24.04 or newer, Debian 13 or newer, x86_64. The same program as the Linux archive, installed in
      <code>/opt/octomx</code> with a menu entry, and updated by the system with the other packages.</p>
    </div>
  </div>
  <div class="deb-ways">
  <div class="deb-way">
    <h4>Install the package</h4>
    <p class="pkg-file"><a href="{esc(url)}" data-file="{esc(deb['file'])}"><code>{esc(deb['file'])}</code></a>
      <span class="pkg-size" title="{deb['size']:,} bytes">{human_size(deb['size'])}</span>
      <span class="deb-sha">SHA-256 <code>{sha_lines}</code></span></p>
    <p>In a terminal, in the folder of the download:</p>
    {cmd_box(f"sudo apt install ./{deb['file']}", "Command that installs the package")}
    <p>{"The package also adds the OctoMX repository, so the next versions come with the system&#39;s updates." if apt else "Install a newer version the same way."}
      apt may end with a notice that the download was not sandboxed (the file is in your home folder): the package is installed.</p>
  </div>''']
    if apt:
        base = BASE_URL + "apt/"
        add = (f"sudo wget -qO {APT_SOURCES} {base}octomx.sources\n"
               "sudo apt update\nsudo apt install octomx")
        parts.append(f'''
  <div class="deb-way">
    <h4>Or add the repository and install from it</h4>
    {cmd_box(add, "Commands that add the OctoMX repository and install the package")}
    <p><a href="/apt/octomx.sources">octomx.sources</a> is the file the package installs: the address of the repository and
      its key (<a href="/apt/octomx-archive-keyring.asc">the key alone</a>), fingerprint
      <code class="fpr">{fingerprint_groups(apt["fingerprint"])}</code>. The key signs the repository's index only.</p>
  </div>''')
    parts.append('''
  </div>
  <p class="deb-note">Start it from the menu or with <code>octomx</code>. In the package, OctoMX tells you about a new version and the
    system installs it. <code>sudo apt remove octomx</code> removes the program; <code>sudo apt purge octomx</code> also removes the
    repository entry. Your settings and downloads in your home folder stay.</p>
</section>''')
    return "".join(parts)


def hero_download(rel, mirrors, arts):
    """Without JavaScript the button goes to #download; the script turns it into the direct link for
    the visitor's system with the data below."""
    data = " ".join(
        f'data-{p["key"]}-url="{esc(mirror_url(mirrors[0], rel, p["file"]))}" '
        f'data-{p["key"]}-size="{human_size(p["size"])}"' for p in rel["packages"])
    return (f'<a class="cta" id="hero-dl" href="#download" data-version="{esc(rel["version"])}" {data}>'
            f'{art_svg(arts["arrow-down"], 20)}<span class="cta-text">Download OctoMX {esc(rel["version"])}</span>'
            f'<span class="cta-sub">Windows, Linux, macOS</span></a>')


def write_release_links(rel, date, mirrors, path):
    """Markdown for the GitHub release page: per package the ways to the file and its SHA-256."""
    def cell(t):
        return t.replace("|", "\\|")

    lines = [f"## Downloads of OctoMX {rel['version']}", ""]
    for p in rel["packages"]:
        lines += [f"### {p['label']} ({p['req']}): `{p['file']}`", "",
                  "| | |", "|---|---|",
                  f"| GitHub | [{p['file']}]({mirror_url(mirrors[0], rel, p['file'])}) |",
                  f"| Torrent | [{BASE_URL}torrents/{p['file']}.torrent]({BASE_URL}torrents/{p['file']}.torrent) |",
                  f"| Magnet | `{cell(p['magnet'])}` |",
                  f"| eD2k | `{cell(p['ed2k'])}` |",
                  f"| SHA-256 | `{p['sha256']}` |", ""]
    if rel["deb"]:
        d = rel["deb"]
        lines += [f"### Debian and Ubuntu (Ubuntu 24.04 or newer, Debian 13): `{d['file']}`", "",
                  f"`sudo apt install ./{d['file']}`, or from the repository: see {BASE_URL}#dl-deb", "",
                  f"SHA-256 `{d['sha256']}`", ""]
    lines += [f"`SHA256SUMS` has the checksums of all {'four' if rel['deb'] else 'three'} and `SHA256SUMS.sig` is its signature. "
              "Torrent, magnet and eD2k links lead to the same files, with the same checksums.", ""]
    path.write_text("\n".join(lines), encoding="utf-8")


def check_cmds(rel):
    by = {p["key"]: p["file"] for p in rel["packages"]}
    return {
        "CHECK_WIN": esc(f"certutil -hashfile {by['windows']} SHA256"),
        "CHECK_MAC": esc(f"shasum -a 256 {by['macos']}"),
        "CHECK_LINUX": esc(f"sha256sum -c --ignore-missing SHA256SUMS"),
    }


# ------------------------------------------------------------------------------------------------
# assets

class Assets:
    def __init__(self, out):
        self.out = out
        self.map = {}

    def add_bytes(self, rel_path, data, fingerprint=True):
        p = Path(rel_path)
        if fingerprint:
            h = hashlib.sha256(data).hexdigest()[:10]
            name = f"{p.stem}.{h}{p.suffix}"
            dest = p.with_name(name)
        else:
            dest = p
        full = self.out / dest
        full.parent.mkdir(parents=True, exist_ok=True)
        full.write_bytes(data)
        url = "/" + dest.as_posix()
        self.map[rel_path] = url
        return url

    def add_file(self, rel_path, src, fingerprint=True):
        return self.add_bytes(rel_path, Path(src).read_bytes(), fingerprint)

    def url(self, rel_path):
        if rel_path not in self.map:
            die(f"asset {rel_path} was not added")
        return self.map[rel_path]


def make_images(assets, out):
    try:
        from PIL import Image, ImageDraw, ImageFilter, ImageFont
    except ImportError:
        die("Pillow (python3-pil) is needed for the icons and the Open Graph picture")
    import io

    def png_bytes(im):
        b = io.BytesIO()
        im.save(b, "PNG", optimize=True)
        return b.getvalue()

    logo512 = Image.open(ROOT / "docs/logo-512.png").convert("RGBA")
    # the logo as it is (pixel art: 256 is the drawing, 512 its exact 2x)
    assets.add_file("img/logo-256.png", ROOT / "docs/logo.png")
    assets.add_file("img/logo-512.png", ROOT / "docs/logo-512.png")
    assets.add_file("img/icon-48.png", ROOT / "src/app/res/octomx-48.png")
    for name in ("networks", "search", "transfers", "transfers-light", "bandwidth", "chat",
                 "connection-test", "wizard"):
        assets.add_file(f"img/shot-{name}.png", ROOT / f"docs/screenshots/{name}.png")
    # favicon.ico: the program's own icon file; touch and manifest icons from the logo
    ico = Image.open(ROOT / "src/app/res/octomx.ico")
    frames = []
    for n in (16, 32, 48):
        ico.size = (n, n)
        frames.append(ico.convert("RGBA").copy())
    frames[-1].save(out / "favicon.ico", format="ICO", sizes=[(16, 16), (32, 32), (48, 48)],
                    append_images=frames[:-1])
    ink = (11, 13, 16, 255)

    def on_ink(size, pad):
        bg = Image.new("RGBA", (size, size), ink)
        inner = size - 2 * pad
        lg = logo512.resize((inner, inner), Image.LANCZOS)
        bg.alpha_composite(lg, (pad, pad))
        return bg.convert("RGB")

    (out / "apple-touch-icon.png").write_bytes(png_bytes(on_ink(180, 10)))
    assets.add_bytes("img/icon-192.png", png_bytes(on_ink(192, 12)))
    assets.add_bytes("img/icon-512.png", png_bytes(on_ink(512, 32)))
    assets.add_bytes("img/favicon-32.png", png_bytes(Image.open(ROOT / "src/app/res/octomx-256.png")
                                                     .convert("RGBA").resize((32, 32), Image.LANCZOS)))

    # Open Graph / Twitter card, 1200 x 630
    W, H = 1200, 630
    og = Image.new("RGBA", (W, H), ink)
    glow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    gd.ellipse((560, 40, 1320, 720), fill=(10, 36, 106, 170))
    gd.ellipse((-120, 80, 520, 640), fill=(242, 85, 159, 60))
    glow = glow.filter(ImageFilter.GaussianBlur(110))
    og.alpha_composite(glow)
    # dot grid
    dots = ImageDraw.Draw(og)
    for y in range(0, H, 12):
        for x in range(0, W, 12):
            dots.point((x, y), fill=(255, 255, 255, 14))
    shot = Image.open(ROOT / "docs/screenshots/search.png").convert("RGBA")
    crop = shot.crop((0, 0, 700, 470))
    sh = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    ImageDraw.Draw(sh).rectangle((600, 150, 600 + 700, 150 + 470), fill=(0, 0, 0, 200))
    sh = sh.filter(ImageFilter.GaussianBlur(24))
    og.alpha_composite(sh)
    og.alpha_composite(crop, (590, 118))
    lg = logo512.resize((256, 256), Image.NEAREST)
    og.alpha_composite(lg, (64, 64))
    d = ImageDraw.Draw(og)
    bold = ImageFont.truetype(str(ROOT / "third_party/fonts/tahomabd.ttf"), 64)
    reg = ImageFont.truetype(str(ROOT / "third_party/fonts/tahoma.ttf"), 30)
    d.text((70, 350), "OctoMX", font=bold, fill=(255, 255, 255, 255))
    d.text((72, 436), "Looks like 2001.", font=reg, fill=(200, 205, 212, 255))
    d.text((72, 476), "Runs on 2026.", font=reg, fill=(0, 255, 0, 255))
    d.text((72, 548), "octomx.com", font=reg, fill=(160, 167, 177, 255))
    (out / "og.png").write_bytes(png_bytes(og.convert("RGB")))


# ------------------------------------------------------------------------------------------------

GTM_RE = re.compile(r"GTM-[A-Z0-9]{4,12}")

FOOT_NOTE_PLAIN = ("This site sets no cookies and stores nothing about you, so there is no banner to click. "
                   "Every file comes from octomx.com; downloads come from the sources named next to them.")
FOOT_NOTE_TAG = ("This site counts visits with Google Analytics (through Google Tag Manager), which sets cookies; "
                 "in Europe only after you accept (<a href=\"#privacy\">Privacy</a>). Everything else comes from "
                 "octomx.com; downloads come from the sources named next to them.")
PRIVACY_TAG = """    <section class="privacy" id="privacy" aria-labelledby="privacy-h">
      <h2 id="privacy-h">Privacy</h2>
      <p>The pages of octomx.com can count visits with Google Analytics, started by Google Tag Manager. In
      Europe (the European Union and the EEA, the United Kingdom and Switzerland) the site asks first, in a
      small "OctoMX - Cookies" panel, and loads nothing of Google until you choose Accept. Your browser
      decides from its time zone whether you are asked: the site makes no request to find out where you
      are, and a browser that gives no time zone is asked too. Elsewhere the counting starts when a page
      opens, without a question.</p>
      <p>When visits are counted, your browser sends Google the address of the page, the time, the page it
      came from, the language and the size of the screen, and Google Analytics sets cookies (_ga and
      _ga_ followed by an id) to tell one visit from another. It also counts scrolling to the end of the
      page and clicks on links that lead away from the site, the download buttons included. The site gets
      only the statistics: how many visits, from which countries, which pages and links. The data is
      collected and kept by Google:
      <a href="https://policies.google.com/technologies/partner-sites">how Google uses it</a>.</p>
      <p>Your choice is the one value the site itself stores: "octomx-consent" in the local storage of
      your browser, with the choice and its date. It never leaves your browser and is kept for 6 months;
      then the panel asks again. A No thanks is remembered the same way.
      <a href="#privacy" data-consent="open">Cookie settings</a>, at the bottom of every page, opens the
      panel again, in Europe and elsewhere. No thanks there removes the Google Analytics cookies of
      octomx.com, tells the tag that consent is withdrawn and switches Google Analytics off for the rest of
      the visit; from the next page on nothing of Google is loaded. If your browser sends Global Privacy
      Control or Do Not Track, the site takes that as No thanks everywhere, without asking. Without
      JavaScript nothing of Google is loaded and nothing is asked.</p>
      <p>Nothing else is collected: the site has no accounts and no forms. The downloads come from GitHub
      (or the sources named next to them), and the torrent, magnet and eD2k links go to the networks
      themselves; none of them pass through octomx.com. A content blocker or the browser's tracking
      protection stops the counting; the site and the downloads work the same.</p>
    </section>
"""
E404_NOTE_TAG = ('  <p class="e404-note">This site counts visits with Google Analytics, which sets cookies; in Europe '
                 'only after you accept: <a href="/#privacy">Privacy</a>, '
                 '<a href="/#privacy" data-consent="open">Cookie settings</a>.</p>\n')


def consent_template(assets, arts, privacy):
    """The panel that js/consent.js shows (cloned from the template: inert without JavaScript). A
    classic dialog with two buttons of equal weight; the close box and the OK button are for the panel
    opened again from "Cookie settings"."""
    return (
        '<template id="consent-tpl">\n'
        '<div class="win95 consent" role="dialog" aria-modal="false" aria-labelledby="consent-h" '
        'aria-describedby="consent-text consent-now" tabindex="-1">\n'
        f'  <div class="w-title"><img src="{assets.url("img/icon-48.png")}" width="16" height="16" alt="">'
        '<span id="consent-h">OctoMX - Cookies</span>'
        f'<button type="button" class="consent-x" data-consent="close" aria-label="Close" hidden>{art_svg(arts["cap-close"], 8)}</button></div>\n'
        '  <div class="w-body">\n'
        '    <p id="consent-text">This site would like to count visits with Google Analytics, which sets cookies; '
        f'nothing of Google is loaded unless you accept. <a href="{privacy}">Privacy</a></p>\n'
        '    <p class="consent-now" id="consent-now" hidden></p>\n'
        '    <div class="consent-btns">'
        '<button type="button" class="btn95" data-consent="accept"><span class="btn-in">Accept</span></button>'
        '<button type="button" class="btn95" data-consent="decline"><span class="btn-in">No thanks</span></button>'
        '<button type="button" class="btn95 consent-ok" data-consent="close" hidden><span class="btn-in">OK</span></button>'
        '</div>\n'
        '  </div>\n'
        '</div>\n'
        '</template>\n')


def read_gtm(opt):
    """The tag id: --gtm when given (empty: no tag), else website/site.json, else none."""
    if opt is not None:
        gid = opt.strip()
    else:
        p = WEB / "site.json"
        try:
            gid = (json.loads(p.read_text(encoding="utf-8")).get("gtm") or "").strip() if p.is_file() else ""
        except ValueError:
            die("website/site.json is not JSON")
    if gid and not GTM_RE.fullmatch(gid):
        die(f"{gid!r} is not a Google Tag Manager id (GTM-XXXXXXX)")
    return gid


def htaccess_csp(ht, gtm):
    """Keep one of the two Content-Security-Policy blocks of website/htaccess: csp-google-tag
    (uncommented) with a tag id, csp-strict without. The other block is left out."""
    blocks = {}
    for name in ("csp-strict", "csp-google-tag"):
        m = re.search(rf"^  # BEGIN {name}\n(.*?)^  # END {name}\n", ht, re.S | re.M)
        if not m:
            die(f"website/htaccess has no {name} block")
        blocks[name] = m
    keep, drop = ("csp-google-tag", "csp-strict") if gtm else ("csp-strict", "csp-google-tag")
    body = blocks[keep].group(1)
    if keep == "csp-google-tag":
        body = "".join(re.sub(r"^  # (Header )", r"  \1", l) + "\n" for l in body.splitlines())
    out = ht
    for name, m in sorted(blocks.items(), key=lambda kv: -kv[1].start()):
        out = out[:m.start()] + (body if name == keep else "") + out[m.end():]
    return out


def render(template, tokens, assets, arts):
    def rep(m):
        key = m.group(1)
        if key.startswith("ASSET:"):
            return assets.url(key[6:])
        if key.startswith("PX:"):
            _, name, size = key.split(":")
            if name not in arts:
                die(f"pixel art {name} not found")
            return art_svg(arts[name], int(size))
        if key not in tokens:
            die(f"template token {{{{{key}}}}} has no value")
        return tokens[key]
    return re.sub(r"\{\{([A-Za-z0-9_:./-]+)\}\}", rep, template)


def main():
    ap = argparse.ArgumentParser(description="build the octomx.com site")
    ap.add_argument("release_dir")
    ap.add_argument("--out", required=True)
    ap.add_argument("--mirrors", default=str(WEB / "mirrors.json"))
    ap.add_argument("--date")
    ap.add_argument("--tag")
    ap.add_argument("--notes")
    ap.add_argument("--force-https", action="store_true")
    ap.add_argument("--ed2k-web-source", action="store_true")
    ap.add_argument("--gtm", help="Google Tag Manager id (default: website/site.json; empty: no tag)")
    ap.add_argument("--apt", help="the APT repository folder of tools/release/apt-repo.py: served as /apt/")
    args = ap.parse_args()
    gtm = read_gtm(args.gtm)

    rel = read_release(args.release_dir, args.tag)
    apt = read_apt(args.apt, rel) if args.apt else None
    if apt and not rel["deb"]:
        die("--apt needs the .deb in the release folder (SHA256SUMS lists octomx_<version>_amd64.deb)")
    date = release_date(rel["tag"], args.date)
    mirrors = read_mirrors(args.mirrors, rel)
    notes_p = args.notes
    if not notes_p:
        guess = Path(args.release_dir).resolve().parent / "release-notes" / f"{rel['tag']}.md"
        notes_p = str(guess) if guess.is_file() else None
    notes = release_notes(notes_p)

    out = Path(args.out).resolve()
    if out == ROOT or ROOT.is_relative_to(out) or out == Path(args.release_dir).resolve():
        die(f"refusing to write into {out}")
    if out.exists():
        if not (out / ".octomx-site").is_file() and any(out.iterdir()):
            die(f"{out} exists, is not empty and is not a built site: refusing to empty it")
        shutil.rmtree(out)
    out.mkdir(parents=True)
    (out / ".octomx-site").write_text("made by tools/site/build.sh; the folder is emptied by the next build\n")

    arts = read_pixel_art()
    assets = Assets(out)
    make_images(assets, out)
    # fonts: Wine's Tahoma (LGPL-2.1-or-later) for the classic window parts, with its licence
    fonts = ROOT / "third_party/fonts"
    assets.add_file("fonts/tahoma.ttf", fonts / "tahoma.ttf")
    assets.add_file("fonts/tahomabd.ttf", fonts / "tahomabd.ttf")
    (out / "fonts").mkdir(exist_ok=True)
    shutil.copyfile(fonts / "COPYING.LGPL-2.1", out / "fonts/COPYING.LGPL-2.1.txt")
    shutil.copyfile(WEB / "fonts-README.txt", out / "fonts/README.txt")
    # torrents of this release (small files, served from the site itself)
    make_torrents(rel, date, mirrors, args.release_dir, out)
    make_ed2k_links(rel, mirrors, args.release_dir, args.ed2k_web_source)
    if apt:   # [pkg-1] the repository as it is (signed indexes, key, its .htaccess)
        shutil.copytree(Path(args.apt), out / "apt")

    css = (WEB / "css/site.css").read_text(encoding="utf-8")
    css = css.replace("url(../fonts/tahoma.ttf)", f"url({assets.url('fonts/tahoma.ttf')})")
    css = css.replace("url(../fonts/tahomabd.ttf)", f"url({assets.url('fonts/tahomabd.ttf')})")
    if "url(../" in css:
        die("site.css has a url(../...) the build does not know")
    assets.add_bytes("css/site.css", css.encode("utf-8"))
    assets.add_file("js/site.js", WEB / "js/site.js")
    if gtm:
        js = (WEB / "js/consent.js").read_text(encoding="utf-8")
        if js.count("{{GTM}}") != 1:
            die("website/js/consent.js must hold {{GTM}} once (the place of the tag id)")
        assets.add_bytes("js/consent.js", js.replace("{{GTM}}", gtm).encode("utf-8"))
        gtag_html = f'<script src="{assets.url("js/consent.js")}"></script>\n'
    else:
        gtag_html = ""
    manifest = (WEB / "site.webmanifest").read_text(encoding="utf-8")
    manifest = manifest.replace("{{ASSET:img/icon-192.png}}", assets.url("img/icon-192.png"))
    manifest = manifest.replace("{{ASSET:img/icon-512.png}}", assets.url("img/icon-512.png"))
    (out / "site.webmanifest").write_text(manifest, encoding="utf-8")

    pk = {p["key"]: p for p in rel["packages"]}
    sums_list = rel["packages"] + ([rel["deb"]] if rel["deb"] else [])
    sums_url = mirror_url(mirrors[0], rel, "SHA256SUMS")
    sig_url = mirror_url(mirrors[0], rel, "SHA256SUMS.sig")
    tokens = {
        "VERSION": esc(rel["version"]),
        "TAG": esc(rel["tag"]),
        "DATE_ISO": date.isoformat(),
        "DATE_HUMAN": esc(human_date(date)),
        "YEAR": str(date.year),
        "WORDMARK": wordmark_svg(arts),
        "HERO_DL": hero_download(rel, mirrors, arts),
        "DOWNLOADS": downloads_html(rel, date, mirrors, arts, args.ed2k_web_source),
        "NOTES": notes or "",
        "NOTES_CLASS": "" if notes else " hidden-notes",
        "SUMS_URL": esc(sums_url),
        "SIG_URL": esc(sig_url),
        "SUMS_TEXT": esc("\n".join(f"{p['sha256']}  {p['file']}" for p in sums_list)),
        "SUMS_WHAT": "all three archives and of the Debian package" if rel["deb"] else "all three archives",
        "DEB": deb_html(rel, mirrors, apt, arts),
        "RELEASE_URL": esc(f"{REPO}/releases/tag/{rel['tag']}"),
        "MAIN_SOURCE": esc(mirrors[0]["name"]),
        "SOURCES_NOTE": esc("GitHub or a mirror" if len(mirrors) > 1 else mirrors[0]["name"]),
        "BASE_URL": BASE_URL,
        "OG_IMAGE": BASE_URL + "og.png",
        "GTAG": gtag_html,
        "FOOT_NOTE": FOOT_NOTE_TAG if gtm else FOOT_NOTE_PLAIN,
        "PRIVACY": PRIVACY_TAG if gtm else "",
        "PRIVACY_LINK": ('\n      <li><a href="#privacy">Privacy</a></li>'
                         '\n      <li><a href="#privacy" data-consent="open">Cookie settings</a></li>') if gtm else "",
        "E404_NOTE": E404_NOTE_TAG if gtm else "",
    }
    tokens.update(check_cmds(rel))
    for name, privacy in (("index.html", "#privacy"), ("404.html", "/#privacy")):
        tokens["CONSENT"] = consent_template(assets, arts, privacy) if gtm else ""
        t = (WEB / name).read_text(encoding="utf-8")
        (out / name).write_text(render(t, tokens, assets, arts), encoding="utf-8")
    (out / "robots.txt").write_text((WEB / "robots.txt").read_text(encoding="utf-8"), encoding="utf-8")
    (out / "sitemap.xml").write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n'
        f'  <url><loc>{BASE_URL}</loc><lastmod>{date.isoformat()}</lastmod></url>\n'
        '</urlset>\n', encoding="utf-8")
    ht = (WEB / "htaccess").read_text(encoding="utf-8")
    m = re.search(r"^# BEGIN https-redirect\n(.*?)^# END https-redirect\n", ht, re.S | re.M)
    if not m:
        die("website/htaccess has no https-redirect block")
    if args.force_https:
        block = "".join(l[2:] + "\n" if l.startswith("# ") else l + "\n" for l in m.group(1).splitlines())
        ht = ht[:m.start(1)] + block + ht[m.end(1):]
    ht = htaccess_csp(ht, gtm)
    (out / ".htaccess").write_text(ht, encoding="utf-8")
    # what the build was made from (read by check.sh; no machine paths)
    (out / "release.json").write_text(json.dumps({
        "version": rel["version"], "tag": rel["tag"], "date": date.isoformat(),
        "packages": [{"file": p["file"], "size": p["size"], "sha256": p["sha256"], "infohash": p["infohash"],
                      "torrent": p["torrent"], "webseeds": webseeds(mirrors, rel, p["file"]),
                      "ed2k": p["ed2k_hash"]}
                     for p in rel["packages"]],
        "sources": [m["id"] for m in mirrors],
        "force_https": bool(args.force_https),
        "ed2k_web_source": bool(args.ed2k_web_source),
        "gtm": gtm,
        "deb": rel["deb"],
        "apt": {k: apt[k] for k in ("version", "file", "size", "sha256", "fingerprint", "pool_mode", "date")} if apt else None,
    }, indent=1) + "\n", encoding="utf-8")
    write_release_links(rel, date, mirrors, out.parent / "release-links.md")
    total = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
    nfiles = sum(1 for f in out.rglob("*") if f.is_file())
    print(f"build: OctoMX {rel['version']} ({date.isoformat()}), {len(mirrors)} source(s), "
          f"{'with the APT repository, ' if apt else ('with the .deb, ' if rel['deb'] else '')}"
          f"{nfiles} files, {total:,} bytes, {'Google tag ' + gtm if gtm else 'no tag'}, in {out}")


if __name__ == "__main__":
    main()
