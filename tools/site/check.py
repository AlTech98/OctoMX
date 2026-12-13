# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/site/check.py: checks a built octomx.com site. Called by tools/site/check.sh (see there).
Exit 1 with one line per problem. Standard library only."""
import argparse
import hashlib
import html
import html.parser
import importlib.util
import json
import re
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit

ROOT = Path(__file__).resolve().parents[2]
OWN_HOST = "octomx.com"
REPO = "https://github.com/robtacconelli/OctoMX"
LIMIT = 5_000_000
VOID = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"}
SVG_VOID_OK = {"path", "rect", "circle", "use"}  # may be written <path/> inside svg
TEXT_EXT = {".html", ".css", ".js", ".txt", ".xml", ".json", ".webmanifest", ".htaccess", ""}

problems = []

# The Google tag (a build with a tag id, release.json "gtm"): js/consent.<hash>.js is the one file that
# may hold the address of gtm.js (with the built id) and add that script, the one file that may use
# the browser's storage (localStorage, for the key CONSENT_KEY only) and cookies (to remove the Google
# Analytics ones); no page has a script element for another host. The Content-Security-Policy names
# the hosts of Google's guide for the Google tag with Google Analytics 4. A build without a tag id has
# no consent script, no panel and allows no other host at all.
GTM_RE = re.compile(r"GTM-[A-Z0-9]{4,12}")
GTM_SCRIPT = "https://www.googletagmanager.com/gtm.js?id={id}"
CONSENT_JS = re.compile(r"/js/consent\.[0-9a-f]{10}\.js")
CONSENT_KEY = "octomx-consent"
NO_REQUEST = ("fetch(", "XMLHttpRequest", "WebSocket", "EventSource", "sendBeacon", "import(", "sessionStorage",
              "indexedDB", "openDatabase", "caches.", "serviceWorker", "window.open", "location.href =",
              "location.assign", "new Image", ".cookie")
# texts the Privacy section of a tagged build must have (who is asked, what is stored, how to change it)
PRIVACY_NEEDS = ("Europe", "time zone", "octomx-consent", "6 months", "Cookie settings", "No thanks",
                 "Global Privacy Control", "Do Not Track", "Without JavaScript")
CSP_BASE = {"default-src": ["'self'"], "script-src": ["'self'"], "style-src": ["'self'"], "img-src": ["'self'"],
            "font-src": ["'self'"], "connect-src": ["'self'"], "manifest-src": ["'self'"], "object-src": ["'none'"],
            "base-uri": ["'self'"], "form-action": ["'none'"], "frame-ancestors": ["'none'"]}
CSP_TAG_ADD = {"script-src": ["https://*.googletagmanager.com"],
               "img-src": ["https://*.google-analytics.com", "https://*.googletagmanager.com"],
               "connect-src": ["https://*.google-analytics.com", "https://*.analytics.google.com",
                               "https://*.googletagmanager.com"]}


def bad(msg):
    problems.append(msg)


# [small-1] every "OctoMX <version>" on index.html is the release's version. The one other mention
# allowed is an older version followed by "and newer" (the eD2k note of a build with --ed2k-web-source,
# tools/site/build.py ED2K_NOTE_WEB: "OctoMX 5.15 and newer fetch from it"): the version must not be
# newer than the release. Versions compare as numbers (5.9 < 5.15 < 6.00 < 6.01 < 6.10).
VERSION_MENTION = re.compile(r"OctoMX (?:v)?(\d+\.\d+(?:\.\d+)?)(\s+and\s+newer\b)?")


def version_key(v):
    return tuple(int(x) for x in v.split("."))


def version_mentions(index, version):
    """The problems of the "OctoMX <version>" mentions in index against the release version."""
    out = []
    for v, newer in sorted(set(VERSION_MENTION.findall(index))):
        if v == version:
            continue
        if newer and re.fullmatch(r"\d+\.\d+(?:\.\d+)?", version) and version_key(v) <= version_key(version):
            continue
        what = f"OctoMX {v} and newer" if newer else f"OctoMX {v}"
        out.append(f"index.html names {what}, the release is {version}")
    return out


def self_test():
    """--self-test: the version rule on known good and bad pages."""
    note = "The eD2k link names GitHub as a web source too: OctoMX 5.15 and newer fetch from it"
    cases = [  # (page, release, problems expected)
        (f"<h1>OctoMX 6.00</h1><p>{note}</p>", "6.00", 0),
        (f"<h1>OctoMX 6.00</h1><p>The eD2k link: OctoMX 5.15 and\n  newer fetch from it</p>", "6.00", 0),
        ("<h1>OctoMX 6.00</h1><p>OctoMX 6.00 and newer</p>", "6.00", 0),
        ("<h1>OctoMX 6.10</h1><p>OctoMX 6.01 and newer; OctoMX 5.9 and newer</p>", "6.10", 0),
        (f"<h1>OctoMX 6.00</h1><p>{note}</p><p>Download OctoMX 5.15</p>", "6.00", 1),
        ("<h1>OctoMX 6.00</h1><p>OctoMX 7.00 and newer fetch from it</p>", "6.00", 1),
        ("<h1>OctoMX 6.00</h1><p>OctoMX 6.01 and newer</p>", "6.00", 1),
        ("<h1>OctoMX 5.15</h1><p>OctoMX 5.9 and newer</p><p>OctoMX 5.15.1</p>", "5.15", 1),
        ("<h1>OctoMX 6.00</h1><p>OctoMX 5.15 and older</p>", "6.00", 1),
        ("<h1>OctoMX 6.00</h1><p>OctoMX 5.15 and newerish</p>", "6.00", 1),
    ]
    fails = 0
    for page, release, want in cases:
        got = version_mentions(page, release)
        if len(got) != want:
            fails += 1
            print(f"check.py self-test: release {release}, {page!r}: {len(got)} problem(s), want {want}: {got}")
    print(f"check.py self-test: {len(cases) - fails} of {len(cases)} cases right")
    return 1 if fails else 0


def load_ed2k():
    spec = importlib.util.spec_from_file_location("ed2k_link", Path(__file__).with_name("ed2k-link.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def load_make_torrent():
    spec = importlib.util.spec_from_file_location("make_torrent", Path(__file__).with_name("make-torrent.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class Page(html.parser.HTMLParser):
    def __init__(self, name):
        super().__init__(convert_charrefs=True)
        self.name = name
        self.stack = []
        self.ids = set()
        self.refs = []      # (kind, url, tag)
        self.in_script = False
        self.texts = []
        self.scripts = []   # (attributes, inside <head>)
        self.consent_openers = []   # href of every element with data-consent="open"
        self.consent_buttons = []   # data-consent of every <button>
        self.cookie_settings = False

    def handle_starttag(self, tag, attrs):
        self._start(tag, attrs, closed=False)

    def handle_startendtag(self, tag, attrs):
        self._start(tag, attrs, closed=True)

    def _start(self, tag, attrs, closed):
        a = {}
        for k, v in attrs:
            if k in a:
                bad(f"{self.name}: <{tag}> has the attribute {k} twice")
            a[k] = v if v is not None else ""
        if "id" in a:
            if a["id"] in self.ids:
                bad(f"{self.name}: id {a['id']!r} twice")
            self.ids.add(a["id"])
        if "style" in a:
            bad(f"{self.name}: <{tag} style=...>: the Content-Security-Policy forbids inline styles")
        for k in a:
            if k.startswith("on"):
                bad(f"{self.name}: <{tag} {k}=...>: the Content-Security-Policy forbids inline handlers")
        if tag == "style":
            bad(f"{self.name}: <style> element: the Content-Security-Policy forbids inline styles")
        if a.get("data-consent") == "open":
            self.consent_openers.append(a.get("href", ""))
        if tag == "button" and "data-consent" in a:
            self.consent_buttons.append(a["data-consent"])
        if tag == "script":
            if "src" not in a:
                bad(f"{self.name}: inline <script>: the Content-Security-Policy forbids it")
            self.scripts.append((a, self.stack == ["html", "head"]))
            self.in_script = True
        if tag in ("iframe", "object", "embed", "frame", "form"):
            bad(f"{self.name}: <{tag}> is not expected on this site")
        for k in ("src", "poster", "data", "action", "formaction", "background"):
            if k in a:
                self.refs.append(("res", a[k], tag))
        if "srcset" in a:
            for part in a["srcset"].split(","):
                u = part.strip().split()[0] if part.strip() else ""
                if u:
                    self.refs.append(("res", u, tag))
        if "href" in a:
            if tag == "a":
                self.refs.append(("link", a["href"], tag))
            elif tag == "link":
                rel = a.get("rel", "")
                self.refs.append(("canon" if rel == "canonical" else "res", a["href"], tag))
            else:
                self.refs.append(("res", a["href"], tag))
        if tag == "meta" and a.get("property", a.get("name", "")) in ("og:image", "twitter:image", "og:url"):
            self.refs.append(("canon", a.get("content", ""), tag))
        if tag in VOID or closed:
            if closed and tag not in VOID and not (self.stack and "svg" in self.stack):
                bad(f"{self.name}: <{tag}/> outside svg")
            return
        self.stack.append(tag)

    def handle_endtag(self, tag):
        if tag in VOID:
            bad(f"{self.name}: </{tag}> for a void element")
            return
        if tag == "script":
            self.in_script = False
        if not self.stack or self.stack[-1] != tag:
            bad(f"{self.name}: </{tag}> does not close <{self.stack[-1] if self.stack else 'nothing'}> "
                f"(line {self.getpos()[0]})")
            if tag in self.stack:
                while self.stack and self.stack.pop() != tag:
                    pass
            return
        self.stack.pop()

    def handle_data(self, data):
        if self.in_script and data.strip():
            bad(f"{self.name}: script content in the page")
        if "Cookie settings" in data:
            self.cookie_settings = True
        self.texts.append(data)


def is_external(u):
    s = urlsplit(u)
    return bool(s.scheme or s.netloc)


# [site-2] the facts table (issue #35) is written twice: as the section id="facts" of index.html and as
# the Markdown tables between <!-- facts:begin and <!-- facts:end --> in README.md. Both must have the
# same groups, rows and cells, in the same order (compared as plain text: tags, ** and ` left out).
def facts_plain(s):
    s = html.unescape(re.sub(r"<[^>]+>", "", s)).replace("\\|", "|")
    return " ".join(s.replace("**", "").replace("`", "").split())


class FactsTables(html.parser.HTMLParser):
    """[(caption, [[cell, ...], ...]), ...] of the tables inside the element with id="facts"."""
    def __init__(self):
        super().__init__(convert_charrefs=False)
        self.depth = 0          # > 0 inside the facts section
        self.tables = []
        self.cell = None        # text parts of the cell or caption being read
        self.where = None       # "caption" or "cell"
        self.row = None

    def handle_starttag(self, tag, attrs):
        if self.depth == 0:
            if dict(attrs).get("id") == "facts":
                self.depth = 1
            return
        if tag not in VOID:
            self.depth += 1
        if tag == "table":
            self.tables.append(["", []])
        elif tag == "caption":
            self.cell, self.where = [], "caption"
        elif tag == "tr":
            self.row = []
        elif tag in ("th", "td"):
            self.cell, self.where = [], "cell"

    def handle_endtag(self, tag):
        if self.depth == 0:
            return
        self.depth -= 1
        if tag == "caption" and self.where == "caption":
            self.tables[-1][0] = facts_plain("".join(self.cell))
            self.cell = self.where = None
        elif tag in ("th", "td") and self.where == "cell":
            self.row.append(facts_plain("".join(self.cell)))
            self.cell = self.where = None
        elif tag == "tr" and self.row is not None:
            if any(self.row):
                self.tables[-1][1].append(self.row)
            self.row = None

    def handle_data(self, data):
        if self.cell is not None:
            self.cell.append(data)

    def handle_entityref(self, name):
        self.handle_data(f"&{name};")

    def handle_charref(self, name):
        self.handle_data(f"&#{name};")


def readme_facts(text):
    m = re.search(r"<!-- facts:begin.*?-->(.*?)<!-- facts:end -->", text, re.S)
    if not m:
        return None
    tables, caption, in_table = [], "", False
    for line in m.group(1).splitlines():
        line = line.strip()
        c = re.fullmatch(r"\*\*(.+)\*\*", line)
        if c:
            caption, in_table = facts_plain(c.group(1)), False
        elif line.startswith("|"):
            if not in_table:
                tables.append([caption, []])
                in_table = True
            if re.fullmatch(r"\|(\s*:?-+:?\s*\|)+", line):
                continue
            cells = [facts_plain(x) for x in re.split(r"(?<!\\)\|", line.strip("|"))]
            if any(cells):
                tables[-1][1].append(cells)
        elif line:
            in_table = False
    return tables


def check_facts(site):
    page = site / "index.html"
    readme = ROOT / "README.md"
    if not page.is_file() or not readme.is_file():
        return
    p = FactsTables()
    p.feed(page.read_text(encoding="utf-8"))
    site_t = p.tables
    md_t = readme_facts(readme.read_text(encoding="utf-8"))
    if not site_t:
        bad("index.html: no facts table (a section with id=\"facts\" holding tables)")
    if md_t is None:
        bad("README.md: no facts table (<!-- facts:begin ... --> ... <!-- facts:end -->)")
    if not site_t or md_t is None:
        return
    if [c for c, _ in site_t] != [c for c, _ in md_t]:
        bad(f"facts table: the groups differ: site {[c for c, _ in site_t]}, README {[c for c, _ in md_t]}")
        return
    for (cap, srows), (_, mrows) in zip(site_t, md_t):
        for i in range(max(len(srows), len(mrows))):
            a = srows[i] if i < len(srows) else None
            b = mrows[i] if i < len(mrows) else None
            if a != b:
                bad(f"facts table, {cap}, row {i + 1}: site {a!r}, README {b!r}")


def check_text_rules(site):
    """The rules of tools/check-no-dashes.sh, check-names.sh and check-content.sh, applied to the
    built files (the repository scripts only look at the sources)."""
    em, en, ell = chr(0x2014), chr(0x2013), chr(0x2026)
    old = "win" + "mx"   # the old name, written so that this file does not contain it
    allowed_mx = re.compile(r"original WinMX|classic WinMX-style|WinMX is named only")
    words = []
    for raw in (ROOT / "tools/content-denylist.txt").read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        p = re.escape(line)
        p = re.sub(r"(\\?[\s._-])+", "[\\\\s._-]*", p)
        words.append((line, p))
    deny = re.compile(r"(^|[^0-9A-Za-z])(" + "|".join(p for _, p in words) + r")([^0-9A-Za-z]|$)", re.I)
    for f in sorted(site.rglob("*")):
        if not f.is_file() or f.suffix not in TEXT_EXT or f.name.startswith("COPYING"):
            continue
        rel = f.relative_to(site).as_posix()
        if old in rel.lower():
            bad(f"{rel}: the old name in a file name")
        try:
            text = f.read_text(encoding="utf-8")
        except UnicodeDecodeError:
            continue
        for n, line in enumerate(text.splitlines(), 1):
            if em in line or en in line or ell in line:
                bad(f"{rel}:{n}: em dash, en dash or ellipsis character")
            if old in line.lower():
                rest = allowed_mx.sub("", line)
                if old in rest.lower():
                    bad(f"{rel}:{n}: the old name outside the allowed phrases: {line.strip()[:120]}")
            m = deny.search(line)
            if m:
                bad(f"{rel}:{n}: name of a real commercial work: {m.group(2)}")
            if f.suffix in (".html", ".css", ".js"):
                if re.search(r"[\w.+-]+@[\w-]+\.[\w.-]+", line) and "@media" not in line and "@font-face" not in line \
                        and "@keyframes" not in line:
                    bad(f"{rel}:{n}: looks like an e-mail address")
                for ip in re.findall(r"\b\d{1,3}(?:\.\d{1,3}){3}\b", line):
                    if ip != "127.0.0.1":
                        bad(f"{rel}:{n}: an IP address ({ip})")


def check_consent_js(rel, text, gtm):
    """js/consent.<hash>.js: the one address is gtm.js with the built id; storage only for the key
    CONSENT_KEY; nothing else that makes a request; consent mode before the 'js' command."""
    if not gtm:
        bad(f"{rel}: the consent script in a build without a tag id")
        return
    url = GTM_SCRIPT.format(id=gtm)
    code = "\n".join(l for l in text.splitlines() if not l.lstrip().startswith("//"))
    if code.count(f'"{url}"') != 1:
        bad(f"{rel}: does not hold the address {url} exactly once")
    rest = code.replace(f'"{url}"', '""')
    if "://" in rest or "googletagmanager" in rest or "google-analytics" in rest:
        bad(f"{rel}: holds another address than {url}")
    if re.findall(r"GTM-[A-Z0-9]+", code) != [gtm]:
        bad(f"{rel}: names another tag id than {gtm}")
    if len(re.findall(r"\bvar TAG = ", code)) != 1 or len(re.findall(r"\bTAG\b", code)) != 2 \
            or ".src = TAG;" not in code or code.count('createElement("script")') != 1:
        bad(f"{rel}: the tag address must be used in one place only (the src of the one script it adds)")
    if re.findall(r'\bvar KEY = "([^"]*)";', code) != [CONSENT_KEY] or len(re.findall(r"\bKEY\s*=", code)) != 1:
        bad(f"{rel}: the storage key must be KEY = \"{CONSENT_KEY}\", set once")
    uses = re.findall(r"localStorage[^;]*", code)
    if not uses or any(not re.match(r"localStorage\.(getItem|removeItem)\(KEY\)|localStorage\.setItem\(KEY, ", u)
                       for u in uses):
        bad(f"{rel}: localStorage is used for something else than getItem, setItem or removeItem of KEY")
    for pat in NO_REQUEST[:-1]:
        if pat in code:
            bad(f"{rel}: contains {pat!r}")
    for m in re.finditer(r"document\.cookie\s*=(?!=)([^\n]*)", code):
        if "max-age=0" not in m.group(1):
            bad(f"{rel}: writes a cookie (it may only remove them, with max-age=0)")
    if re.search(r"(?<!document)\.cookie\b", code):
        bad(f"{rel}: uses .cookie other than as document.cookie")
    order = [code.find(s) for s in ("dataLayer = ", 'gtag("consent", "default"', 'gtag("js", new Date());',
                                    'createElement("script")')]
    if min(order) < 0 or order != sorted(order):
        bad(f"{rel}: dataLayer, the consent default and the 'js' command must come first, in that order")


def png_size(p):
    b = p.read_bytes()[:24]
    if b[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    return struct.unpack(">II", b[16:24])


def release_fields(text):
    """the fields of a Release file; SHA256 as {path: (hash, size)}"""
    fields, sums, cur = {}, {}, None
    for line in text.splitlines():
        if line.startswith(" ") and cur == "SHA256":
            h, size, path = line.split()
            sums[path] = (h, int(size))
        elif ":" in line and not line.startswith(" "):
            cur, _, v = line.partition(":")
            fields[cur] = v.strip()
    return fields, sums


def check_apt(site, info, index):
    """[pkg-1] apt/: the repository of tools/release/apt-repo.py, as build.py --apt copied it. The signed
    indexes agree with the files, the package with the release, the redirect with the GitHub release,
    and (with gpgv on the machine) both signatures verify with the key the page and the package name."""
    apt = site / "apt"
    meta = info.get("apt") or {}
    if not meta:
        bad("apt/ is there, but release.json has no \"apt\" (not made by build.py --apt)")
        return
    deb = info.get("deb") or {}
    d = apt / "dists/stable"
    need = ["dists/stable/InRelease", "dists/stable/Release", "dists/stable/Release.gpg", "dists/stable/main/binary-amd64/Packages",
            "dists/stable/main/binary-amd64/Packages.gz", "dists/stable/main/binary-amd64/Packages.xz",
            "dists/stable/main/binary-amd64/Release", "octomx-archive-keyring.gpg", "octomx-archive-keyring.asc",
            "octomx.sources", ".htaccess"]
    for n in need:
        if not (apt / n).is_file():
            bad(f"apt/{n} is missing")
    if not (d / "Release").is_file() or not (d / "InRelease").is_file():
        return
    release = (d / "Release").read_text(encoding="utf-8")
    fields, sums = release_fields(release)
    for k, v in (("Origin", "OctoMX"), ("Label", "OctoMX"), ("Suite", "stable"), ("Codename", "stable"),
                 ("Architectures", "amd64"), ("Components", "main"), ("Acquire-By-Hash", "yes")):
        if fields.get(k) != v:
            bad(f"apt Release: {k} is {fields.get(k)!r}, not {v!r}")
    if "Date" not in fields:
        bad("apt Release: no Date")
    if "Valid-Until" in fields:
        bad("apt Release: Valid-Until (the repository is signed once per release, see docs/RELEASE.md)")
    for n in ("main/binary-amd64/Packages", "main/binary-amd64/Packages.gz", "main/binary-amd64/Packages.xz",
              "main/binary-amd64/Release"):
        if n not in sums:
            bad(f"apt Release: {n} is not listed")
    for n, (h, size) in sums.items():
        p = d / n
        if not p.is_file():
            bad(f"apt Release lists {n}, which is missing")
            continue
        data = p.read_bytes()
        if len(data) != size or hashlib.sha256(data).hexdigest() != h:
            bad(f"apt Release: size or SHA-256 of {n} differs from the file")
        if n.startswith("main/binary-amd64/Packages") and not (d / "main/binary-amd64/by-hash/SHA256" / h).is_file():
            bad(f"apt: no by-hash copy of {n}")
    # InRelease is the same Release, clear-signed
    m = re.fullmatch(r"-----BEGIN PGP SIGNED MESSAGE-----\nHash: SHA512\n\n(.*)\n-----BEGIN PGP SIGNATURE-----\n.*"
                     r"-----END PGP SIGNATURE-----\n", (d / "InRelease").read_text(encoding="utf-8"), re.S)
    if not m:
        bad("apt InRelease is not a SHA512 clear-signed text")
    elif re.sub(r"^- ", "", m.group(1), flags=re.M) + "\n" != release:
        bad("apt InRelease does not hold the text of Release")
    # the package: the release's .deb, at the pool path, with its size and SHA-256
    pk = (d / "main/binary-amd64/Packages").read_text(encoding="utf-8") if (d / "main/binary-amd64/Packages").is_file() else ""
    stanzas = [dict(re.findall(r"^([A-Za-z0-9-]+): (.*)$", b, re.M)) for b in pk.split("\n\n") if b.strip()]
    mine = [x for x in stanzas if x.get("Package") == "octomx" and x.get("Version") == meta.get("version")]
    if len(mine) != 1:
        bad(f"apt Packages: {len(mine)} entries of octomx {meta.get('version')}, expected 1")
    else:
        x = mine[0]
        want_file = f"pool/main/o/octomx/{meta.get('file')}"
        if x.get("Filename") != want_file:
            bad(f"apt Packages: Filename {x.get('Filename')}, expected {want_file}")
        if x.get("SHA256") != meta.get("sha256") or x.get("Size") != str(meta.get("size")):
            bad("apt Packages: size or SHA-256 differs from repo.json")
        if deb and (x.get("SHA256") != deb.get("sha256") or x.get("Size") != str(deb.get("size"))):
            bad("apt Packages: the .deb is not the one of SHA256SUMS")
        if x.get("Architecture") != "amd64" or "libc6 (>= " not in x.get("Depends", ""):
            bad("apt Packages: Architecture or Depends look wrong")
        ht = (apt / ".htaccess").read_text(encoding="utf-8") if (apt / ".htaccess").is_file() else ""
        gh = f"{REPO}/releases/download/{info.get('tag')}/{meta.get('file')}"
        if meta.get("pool_mode") == "copy":
            p = apt / want_file
            if not p.is_file() or hashlib.sha256(p.read_bytes()).hexdigest() != meta.get("sha256"):
                bad(f"apt/{want_file}: missing or not the package of the index (--pool copy)")
        elif not re.search(r"^\s*Redirect 302 /apt/" + re.escape(want_file) + r" " + re.escape(gh) + r"$", ht, re.M):
            bad(f"apt/.htaccess: no redirect of /apt/{want_file} to {gh}")
        for need in ("ExpiresActive Off", "RemoveEncoding .gz .xz", "no-gzip", "no-cache", "immutable"):
            if need not in ht:
                bad(f"apt/.htaccess lacks {need!r}")
    # octomx.sources: the package's (apt-repo.py takes it from the .deb), its key the published keyring
    src = (apt / "octomx.sources").read_text(encoding="utf-8") if (apt / "octomx.sources").is_file() else ""
    for need in ("Enabled: yes", "URIs: https://octomx.com/apt", "Suites: stable", "Components: main",
                 "Architectures: amd64", "Signed-By:\n -----BEGIN PGP PUBLIC KEY BLOCK-----"):
        if need not in src:
            bad(f"apt/octomx.sources lacks {need.splitlines()[0]!r}")
    m = re.search(r"^Signed-By:\n((?: .*\n)+)", src, re.M)
    if m and (apt / "octomx-archive-keyring.asc").is_file():
        block = "".join(("\n" if l == " ." else l[1:] + "\n") for l in m.group(1).splitlines())
        if block != (apt / "octomx-archive-keyring.asc").read_text(encoding="utf-8"):
            bad("apt/octomx-archive-keyring.asc is not the key in apt/octomx.sources")
    fpr = meta.get("fingerprint", "")
    if " ".join(fpr[i:i + 4] for i in range(0, len(fpr), 4)) not in index:
        bad("index.html does not show the fingerprint of the repository key")
    for need in ("/etc/apt/sources.list.d/octomx.sources", "https://octomx.com/apt/octomx.sources",
                 "sudo apt install octomx", f"sudo apt install ./{meta.get('file')}"):
        if html.escape(need, quote=True) not in index and need not in index:
            bad(f"index.html: the Debian and Ubuntu block lacks {need!r}")
    # the signatures, when gpgv is there (in an empty GnuPG folder of its own; nothing else is read)
    gpgv = shutil.which("gpgv")
    if not gpgv:
        print("check: gpgv not found: the signatures of apt/ are not verified")
        return
    with tempfile.TemporaryDirectory() as home:
        env = dict(os.environ, GNUPGHOME=home)
        kr = str((apt / "octomx-archive-keyring.gpg").resolve())
        for args in ([str(d / "InRelease")], [str(d / "Release.gpg"), str(d / "Release")]):
            r = subprocess.run([gpgv, "--status-fd", "1", "--keyring", kr] + args, capture_output=True, env=env)
            if r.returncode != 0 or f"VALIDSIG {fpr}" not in r.stdout.decode(errors="replace"):
                bad(f"apt: {Path(args[0]).name} does not verify with apt/octomx-archive-keyring.gpg ({fpr})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("site", nargs="?")
    ap.add_argument("--release")
    ap.add_argument("--self-test", action="store_true", help="check the version rule on known pages and stop")
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    if not a.site:
        ap.error("the built site folder is needed")
    site = Path(a.site).resolve()
    if not (site / "index.html").is_file():
        print(f"check: {site} has no index.html", file=sys.stderr)
        return 1

    # ---- files that must be there
    for n in ("index.html", "404.html", ".htaccess", "robots.txt", "sitemap.xml", "favicon.ico",
              "apple-touch-icon.png", "og.png", "site.webmanifest", "release.json",
              "fonts/COPYING.LGPL-2.1.txt", "fonts/README.txt"):
        if not (site / n).is_file():
            bad(f"missing file: {n}")
    if (site / "og.png").is_file() and png_size(site / "og.png") != (1200, 630):
        bad("og.png is not a 1200 x 630 PNG")
    files = [f for f in site.rglob("*") if f.is_file()]
    # [pkg-1] the APT repository's compressed indexes and, with apt-repo.py --pool copy, its .deb
    # (the fallback when the redirect to GitHub is not wanted) are allowed in apt/ and not counted
    apt_dir = site / "apt"
    pool_copy = False
    try:
        pool_copy = (json.loads((site / "release.json").read_text(encoding="utf-8")).get("apt") or {}).get("pool_mode") == "copy"
    except (OSError, ValueError):
        pass

    def apt_allowed(f):
        r = f.relative_to(site).as_posix()
        if re.fullmatch(r"apt/dists/stable/main/binary-amd64/(Packages\.(gz|xz)|by-hash/SHA256/[0-9a-f]{64})", r):
            return f.stat().st_size < 1_000_000
        return pool_copy and re.fullmatch(r"apt/pool/main/o/octomx/octomx_[0-9.+]+_amd64\.deb", r) is not None
    total = sum(f.stat().st_size for f in files if not apt_allowed(f))
    if total > LIMIT:
        bad(f"the site is {total:,} bytes, more than {LIMIT:,}")
    for f in files:
        if apt_allowed(f):
            continue
        if f.suffix in (".zip", ".xz", ".gz", ".dmg", ".exe", ".7z", ".deb") or f.stat().st_size > 1_000_000:
            bad(f"{f.relative_to(site)}: an archive or a large file in the site")

    # ---- the Google tag of the build (release.json "gtm"; empty or missing: no tag)
    gtm = ""
    try:
        gtm = json.loads((site / "release.json").read_text(encoding="utf-8")).get("gtm") or ""
    except (OSError, ValueError):
        pass
    if gtm and not GTM_RE.fullmatch(gtm):
        bad(f"release.json: {gtm!r} is not a Google Tag Manager id")
        gtm = ""
    gtm_url = GTM_SCRIPT.format(id=gtm) if gtm else None

    # ---- pages: parse, references
    pages = {}
    for f in sorted(site.rglob("*.html")):
        rel = f.relative_to(site).as_posix()
        p = Page(rel)
        p.feed(f.read_text(encoding="utf-8"))
        p.close()
        if p.stack:
            bad(f"{rel}: elements left open at the end: {p.stack}")
        pages[rel] = p
    css_refs = []
    for f in site.rglob("*.css"):
        t = f.read_text(encoding="utf-8")
        for u in re.findall(r"url\(\s*['\"]?([^'\")]+)", t):
            css_refs.append((f, u))
        if "@import" in t:
            bad(f"{f.relative_to(site)}: @import")
    consent_js = sorted(site.glob("js/consent.*.js"))
    for f in site.rglob("*.js"):
        t = f.read_text(encoding="utf-8")
        rel = f.relative_to(site).as_posix()
        if f in consent_js:
            check_consent_js(rel, t, gtm)
            continue
        for pat in ("://", "localStorage", "document.cookie", "googletagmanager", "gtm.js", "dataLayer") + NO_REQUEST:
            if pat in t:
                bad(f"{rel}: contains {pat!r}")
    if gtm and len(consent_js) != 1:
        bad(f"js/: {len(consent_js)} consent.<hash>.js files, expected 1")
    if not gtm and consent_js:
        bad("js/consent.<hash>.js in a build without a tag id")
    if gtm_url:
        # the address of the tag (or its id) only in the consent script and in release.json
        for f in sorted(site.rglob("*")):
            if not f.is_file() or f.suffix not in TEXT_EXT or f in consent_js or f.name == "release.json":
                continue
            try:
                t = f.read_text(encoding="utf-8")
            except UnicodeDecodeError:
                continue
            if "gtm.js" in t or gtm in t or "googletagmanager.com/" in t:
                bad(f"{f.relative_to(site).as_posix()}: names the tag (gtm.js, {gtm} or a googletagmanager.com "
                    "address); only js/consent.<hash>.js may")
    manifest = site / "site.webmanifest"
    if manifest.is_file():
        try:
            for ic in json.loads(manifest.read_text(encoding="utf-8")).get("icons", []):
                css_refs.append((manifest, ic.get("src", "")))
        except ValueError:
            bad("site.webmanifest is not JSON")

    def local_target(base, u):
        path = unquote(urlsplit(u).path)
        if not path:
            return None
        t = (site / path.lstrip("/")) if path.startswith("/") else (base.parent / path)
        if t.is_dir() or path.endswith("/"):
            t = t / "index.html"
        return t

    for name, p in pages.items():
        base = site / name
        for kind, u, tag in p.refs:
            if not u:
                bad(f"{name}: empty address in <{tag}>")
                continue
            s = urlsplit(u)
            if kind == "link":
                if s.scheme in ("http", "https", "magnet", "mailto", "ed2k"):
                    if s.scheme == "mailto":
                        bad(f"{name}: an e-mail link")
                    if s.scheme == "http" and s.hostname not in ("127.0.0.1",):
                        bad(f"{name}: a link with http:// ({u})")
                    continue
                if s.scheme:
                    bad(f"{name}: a link with the scheme {s.scheme}: ({u})")
                    continue
                if not s.path and s.fragment:
                    if s.fragment not in p.ids:
                        bad(f"{name}: #{s.fragment} has no element with that id")
                    continue
                t = local_target(base, u)
                if t is not None and not t.is_file():
                    bad(f"{name}: link to a missing file {u}")
                if s.fragment and t is not None and t.suffix == ".html":
                    other = pages.get(t.relative_to(site).as_posix())
                    if other and s.fragment not in other.ids:
                        bad(f"{name}: {u}: no element with that id")
                continue
            if kind == "canon":
                if not u.startswith(f"https://{OWN_HOST}/"):
                    bad(f"{name}: {u} in <{tag}> is not an address of https://{OWN_HOST}/")
                continue
            if is_external(u):
                bad(f"{name}: <{tag}> loads from another host: {u}")
                continue
            t = local_target(base, u)
            if t is None or not t.is_file():
                bad(f"{name}: <{tag}> needs {u}, which is missing")
        # the tag: with an id, each page has /js/consent.<hash>.js once, as a plain script in <head> (it
        # runs before the parser goes on), the panel's <template id="consent-tpl"> and a "Cookie
        # settings" opener; no page has a script element for a Google host (the consent script adds
        # gtm.js when the tag may load). Without an id: none of it.
        own_tag = [(sa, head) for sa, head in p.scripts if CONSENT_JS.fullmatch(sa.get("src", ""))]
        has_tpl = "consent-tpl" in p.ids
        openers = p.consent_openers
        if not gtm:
            if own_tag or has_tpl or openers or p.cookie_settings:
                bad(f"{name}: has the consent script, its panel or Cookie settings, but the build has no tag id")
            continue
        if len(own_tag) != 1:
            bad(f"{name}: {len(own_tag)} /js/consent.<hash>.js scripts, expected 1")
        for sa, head in own_tag:
            if not head or "async" in sa or "defer" in sa or set(sa) != {"src"}:
                bad(f"{name}: /js/consent.<hash>.js must be a plain script in <head> (no async, no defer)")
        if not has_tpl:
            bad(f"{name}: no <template id=\"consent-tpl\"> (the cookie panel)")
        if not openers:
            bad(f"{name}: no Cookie settings link (data-consent=\"open\")")
        for want in ("accept", "decline"):
            if p.consent_buttons.count(want) != 1:
                bad(f"{name}: the cookie panel needs one <button data-consent=\"{want}\">")
    for f, u in css_refs:
        if is_external(u) or u.startswith("//"):
            bad(f"{f.relative_to(site)}: loads from another host: {u}")
            continue
        if u.startswith("data:"):
            continue
        t = local_target(f, u)
        if t is None or not t.is_file():
            bad(f"{f.relative_to(site)}: needs {u}, which is missing")

    # ---- .htaccess
    ht = (site / ".htaccess").read_text(encoding="utf-8") if (site / ".htaccess").is_file() else ""
    for need in ("ErrorDocument 404 /404.html", "Content-Security-Policy \"default-src 'self'", "nosniff",
                 "Referrer-Policy", "frame-ancestors 'none'", "AddDefaultCharset utf-8", "mod_deflate",
                 "immutable", "application/x-bittorrent"):
        if need not in ht:
            bad(f".htaccess lacks {need!r}")
    redirect_on = bool(re.search(r"^\s*RewriteRule \^ https://", ht, re.M))
    csps = re.findall(r'^\s*Header always set Content-Security-Policy "([^"]*)"', ht, re.M)
    if len(csps) != 1:
        bad(f".htaccess: {len(csps)} Content-Security-Policy lines in force, expected 1")
    else:
        want = {k: list(v) for k, v in CSP_BASE.items()}
        if gtm:
            for k, v in CSP_TAG_ADD.items():
                want[k] += v
        got = {}
        for part in csps[0].split(";"):
            w = part.split()
            if w:
                got[w[0]] = w[1:]
        if got != want:
            bad(f".htaccess: the Content-Security-Policy is not the one of a build "
                f"{'with the Google tag' if gtm else 'without a tag'}: {csps[0]}")
    if "unsafe-" in " ".join(csps):
        bad(".htaccess: 'unsafe-...' in the Content-Security-Policy")

    # ---- the release: version, checksums, torrents
    info = {}
    try:
        info = json.loads((site / "release.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        bad("release.json is missing or not JSON")
    if info and redirect_on != bool(info.get("force_https")):
        bad(".htaccess: the https redirect does not match the --force-https of the build")
    index = (site / "index.html").read_text(encoding="utf-8") if (site / "index.html").is_file() else ""
    # the footer must say what the build does: Google Analytics with a tag, no cookies without
    for name in ("index.html", "404.html"):
        t = (site / name).read_text(encoding="utf-8") if (site / name).is_file() else ""
        says_none = bool(re.search(r"no cookies|stores nothing|no analytics|every file comes from", t, re.I))
        says_ga = "Google Analytics" in t
        if gtm and (says_none or not says_ga):
            bad(f"{name}: the build has the Google tag, but the page does not say it counts visits with "
                f"Google Analytics, or still says it sets no cookies")
        if not gtm and says_ga:
            bad(f"{name}: names Google Analytics, but the build has no tag")
    if gtm and 'id="privacy"' not in index:
        bad("index.html: no Privacy section (id=privacy) in a build with the Google tag")
    if gtm:
        m = re.search(r'<section class="privacy" id="privacy".*?</section>', index, re.S)
        priv = " ".join(m.group(0).split()) if m else ""
        for need in PRIVACY_NEEDS:
            if need not in priv:
                bad(f"index.html: the Privacy section does not say {need!r}")
    if not gtm and re.search(r"Cookie settings|consent", index + (site / "404.html").read_text(encoding="utf-8")
                             if (site / "404.html").is_file() else index):
        bad("a page has the cookie panel or Cookie settings, but the build has no tag id")
    mt = load_make_torrent()
    ek = load_ed2k()
    rel_pkgs = {}
    if a.release:
        rd = Path(a.release)
        sums = {}
        for line in (rd / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
            m = re.fullmatch(r"([0-9a-f]{64}) [ *]?(\S+)", line.strip())
            if m:
                sums[m.group(2)] = m.group(1)
        versions = {re.match(r"OctoMX-([^-]+)-", f).group(1) for f in sums if f.startswith("OctoMX-")}
        if len(versions) != 1:
            bad(f"release dir: versions {versions}")
        version = versions.pop() if versions else "?"
        if info.get("version") != version:
            bad(f"the site is for version {info.get('version')}, the release dir for {version}")
        for f, h in sums.items():
            rel_pkgs[f] = {"sha256": h, "size": (rd / f).stat().st_size, "path": rd / f}
        for f, d in rel_pkgs.items():
            if d["sha256"] not in index:
                bad(f"index.html lacks the SHA-256 of {f}")
            if f not in index:
                bad(f"index.html lacks the file name {f}")
        for h in set(re.findall(r"(?<![0-9a-f])[0-9a-f]{64}(?![0-9a-f])", index)):
            if h not in sums.values():
                bad(f"index.html has a SHA-256 that is not in SHA256SUMS: {h}")
        for msg in version_mentions(index, version):
            bad(msg)
        if f"OctoMX {version}" not in index:
            bad(f"index.html does not name OctoMX {version}")
    else:
        print("check: no --release given: the comparison with the release dir and the piece hashes are skipped")

    tag = info.get("tag", "")
    magnets = {}
    for u in re.findall(r'href="(magnet:[^"]+)"', index):
        q = parse_qs(urlsplit(u.replace("&amp;", "&")).query)
        dn = (q.get("dn") or [""])[0]
        magnets[dn] = q
    torrents_dir = site / "torrents"
    own = set()
    for p in info.get("packages", []):
        f = p["file"]
        tp = torrents_dir / (f + ".torrent")
        own.add(tp.name)
        if not tp.is_file():
            bad(f"missing torrent {tp.relative_to(site)}")
            continue
        try:
            t, raw_info = mt.bdecode(tp.read_bytes())
        except (ValueError, IndexError) as e:
            bad(f"{tp.name}: does not parse ({e})")
            continue
        ti = t.get(b"info", {})
        ih = hashlib.sha1(raw_info).hexdigest()
        if set(ti) != {b"name", b"length", b"piece length", b"pieces"}:
            bad(f"{tp.name}: info has {sorted(k.decode() for k in ti)}, not exactly name, length, piece length, pieces")
        if ti.get(b"name") != f.encode():
            bad(f"{tp.name}: name {ti.get(b'name')!r} is not {f}")
        if p.get("infohash") != ih:
            bad(f"{tp.name}: infohash {ih} differs from release.json")
        if ti.get(b"piece length") != mt.PIECE:
            bad(f"{tp.name}: piece length is not {mt.PIECE}")
        gh = f"{REPO}/releases/download/{tag}/{f}"
        ul = t.get(b"url-list")
        ul = [ul] if isinstance(ul, bytes) else (ul or [])
        if not ul or ul[0] != gh.encode():
            bad(f"{tp.name}: the first url-list address is not {gh}")
        if a.release:
            d = rel_pkgs.get(f)
            if not d:
                bad(f"{tp.name}: {f} is not in the release dir")
            else:
                if ti.get(b"length") != d["size"]:
                    bad(f"{tp.name}: length {ti.get(b'length')} is not the size of {f} ({d['size']})")
                if ti.get(b"pieces") != mt.pieces_of(d["path"]):
                    bad(f"{tp.name}: the piece hashes do not match {f}")
        q = magnets.get(f)
        if not q:
            bad(f"index.html has no magnet link for {f}")
        else:
            if q.get("xt") != [f"urn:btih:{ih}"]:
                bad(f"magnet of {f}: xt {q.get('xt')} is not urn:btih:{ih}")
            if q.get("xl") != [str(ti.get(b"length"))]:
                bad(f"magnet of {f}: xl differs from the torrent's length")
            if gh not in q.get("ws", []):
                bad(f"magnet of {f}: no ws={gh}")
        # the eD2k link: name, size and hash (recomputed from the archive with --release)
        eds = [html.unescape(u) for u in re.findall(r'href="(ed2k://[^"]+)"', index)]
        mine = [u for u in eds if u.split("|")[2:3] == [f]]
        if len(mine) != 1:
            bad(f"index.html has {len(mine)} eD2k links for {f}, not one")
        else:
            parts = mine[0].split("|")
            if not re.fullmatch(r"ed2k://\|file\|[^|]+\|\d+\|[0-9A-F]{32}\|(s=https://[^|]+\|)*/", mine[0]):
                bad(f"eD2k link of {f} is not of the form ed2k://|file|name|size|HASH|/: {mine[0]}")
            if parts[3] != str(p.get("size")):
                bad(f"eD2k link of {f}: size {parts[3]} is not {p.get('size')}")
            if parts[4] != p.get("ed2k"):
                bad(f"eD2k link of {f}: hash differs from release.json")
            ws = [x[2:] for x in parts[5:] if x.startswith("s=")]
            if bool(ws) != bool(info.get("ed2k_web_source")):
                bad(f"eD2k link of {f}: web source present = {bool(ws)}, build option says {info.get('ed2k_web_source')}")
            if ws and ws != [gh]:
                bad(f"eD2k link of {f}: web source {ws} is not {gh}")
            if a.release and rel_pkgs.get(f):
                if parts[4] != ek.ed2k_hash(rel_pkgs[f]["path"]).hex().upper():
                    bad(f"eD2k link of {f}: the hash does not match the archive")
        if f'href="/torrents/{f}.torrent"' not in index:
            bad(f"index.html does not link /torrents/{f}.torrent")
    # torrents of older releases may stay in torrents/ (deploy.sh never deletes there): they only
    # have to parse
    if torrents_dir.is_dir():
        for tp in torrents_dir.iterdir():
            if tp.name in own:
                continue
            try:
                mt.bdecode(tp.read_bytes())
            except (ValueError, IndexError) as e:
                bad(f"torrents/{tp.name}: does not parse ({e})")

    if info.get("apt") or apt_dir.exists():
        check_apt(site, info, index)
    elif info.get("deb") and "dl-deb" not in index:
        bad("index.html has no Debian and Ubuntu block (id=dl-deb) for the .deb of release.json")

    check_text_rules(site)
    check_facts(site)

    for m in problems:
        print("check: " + m)
    if problems:
        print(f"check: {len(problems)} problem(s) in {site}", file=sys.stderr)
        return 1
    print(f"check: {site} is fine: {len(files)} files, {total:,} bytes, {len(pages)} pages, "
          f"{len(info.get('packages', []))} torrents")
    return 0


if __name__ == "__main__":
    sys.exit(main())
