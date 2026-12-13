# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/release/apt-repo.py: the signed APT repository of OctoMX, built from the .deb of a release.

    python3 -I tools/release/apt-repo.py --deb dist/octomx_6.00_amd64.deb --out build/apt
            (--gnupghome <dir> | --key-id <id>)... [--keyring tools/release/files/deb/octomx-archive-keyring.asc]
            [--pool redirect|copy] [--url 'https://github.com/robtacconelli/OctoMX/releases/download/{tag}/{file}']
            [--date 'YYYY-MM-DD HH:MM:SS'] [--base /apt]

Writes into --out (emptied first; it must be empty or a repository made before):

    dists/stable/InRelease, Release, Release.gpg          signed with the repository key
    dists/stable/main/binary-amd64/Packages, .gz, .xz, Release
    dists/stable/main/binary-amd64/by-hash/SHA256/<hash>  the same indexes under their hash
    .htaccess          (Apache) the pool answers with a redirect to the GitHub release file, the
                       indexes are revalidated at every request, the by-hash files cached for a year
    pool/main/o/octomx/octomx_<v>_amd64.deb   only with --pool copy (the fallback: the newest .deb
                       on the hosting itself, about 30 MB; also what the local tests serve)
    octomx.sources     the package's /etc/apt/sources.list.d/octomx.sources, taken from the last --deb
                       (byte for byte, with the key in Signed-By): the one file a user adds by hand
    octomx-archive-keyring.gpg / .asc   that key alone, for those who want to look at it
    repo.json          what tools/site/build.py shows (package, version, size, SHA-256, key fingerprint)

The site (tools/site/build.py --apt <out>) serves all of it under https://octomx.com/apt/.

Release file: Origin and Label "OctoMX", Suite and Codename "stable", Architectures amd64,
Components main, Date (now, or --date), Acquire-By-Hash, Changelogs: no, and the
SHA256 of every index. No Valid-Until: the site is updated by hand at a release, and a Valid-Until
would make "apt update" fail for every user whenever a re-signing is late; a frozen (replayed) index
is still noticed, because the program's own check for updates asks GitHub and tells the user about
a newer version. Only the .deb files given are listed (a release passes only its own: apt never
installs an older version by itself, and every older .deb stays on its GitHub release).

Signing: gpg with the repository key (NOT the release key): --gnupghome selects a key store, --key-id
the key in it (default: its only secret key). Before anything is written, both signatures are
checked with gpgv against the key in the octomx.sources of the last --deb, the key the installed
package makes apt trust (so a repository signed with another key is never published); with --keyring
that key must also be the given one (tools/release/files/deb/octomx-archive-keyring.asc). The last
--deb is the release's own (the newest). Python 3 standard library, dpkg-deb and gpg; no apt-ftparchive.
"""
import argparse
import base64
import datetime as dt
import email.utils
import gzip
import hashlib
import io
import json
import lzma
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GITHUB = "https://github.com/robtacconelli/OctoMX/releases/download/{tag}/{file}"
SUITE = "stable"
COMPONENT = "main"
ARCH = "amd64"


def die(msg):
    print("apt-repo: " + msg, file=sys.stderr)
    sys.exit(1)


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, **kw)
    if r.returncode != 0:
        die(f"{cmd[0]} failed: {r.stderr.decode(errors='replace')[:400]}")
    return r.stdout


def hashes(data):
    return {"MD5sum": hashlib.md5(data).hexdigest(), "SHA256": hashlib.sha256(data).hexdigest(),
            "SHA512": hashlib.sha512(data).hexdigest()}


def deb_info(path):
    """control fields (as text), the full program version from the bundle's MANIFEST.txt and the
    package's octomx.sources (None without)"""
    control = run(["dpkg-deb", "-f", str(path)]).decode("utf-8")
    fields = {}
    for line in control.splitlines():
        m = re.match(r"^([A-Za-z0-9-]+):\s?(.*)$", line)
        if m:
            fields[m.group(1)] = m.group(2)
    for f in ("Package", "Version", "Architecture"):
        if not fields.get(f):
            die(f"{path.name}: no {f} field")
    if fields["Architecture"] != ARCH:
        die(f"{path.name}: architecture {fields['Architecture']}, the repository has {ARCH} only")
    tar = subprocess.run(["dpkg-deb", "--fsys-tarfile", str(path)], capture_output=True, check=False)
    if tar.returncode != 0:
        die(f"{path.name}: cannot read the data")
    full = None
    sources = None
    with tarfile.open(fileobj=io.BytesIO(tar.stdout)) as t:
        for name in ("./etc/apt/sources.list.d/octomx.sources", "etc/apt/sources.list.d/octomx.sources"):
            try:
                sources = t.extractfile(name).read()
                break
            except (KeyError, AttributeError):
                continue
        for name in ("./opt/octomx/MANIFEST.txt", "opt/octomx/MANIFEST.txt"):
            try:
                text = t.extractfile(name).read().decode("utf-8")
            except (KeyError, AttributeError):
                continue
            m = re.search(r"^version (\d+\.\d+\.\d+)$", text, re.M)
            full = m.group(1) if m else None
            break
    if not full:
        die(f"{path.name}: no /opt/octomx/MANIFEST.txt with a version")
    return control, fields, full, sources


def sources_key(sources):
    """the Signed-By key block of a deb822 octomx.sources: (armored text, binary key)"""
    lines = sources.decode("utf-8").splitlines()
    try:
        i = lines.index("Signed-By:")
    except ValueError:
        die("octomx.sources of the package has no Signed-By key block")
    block = []
    for line in lines[i + 1:]:
        if not line.startswith(" "):
            break
        block.append("" if line == " ." else line[1:])
    if not block or block[0] != "-----BEGIN PGP PUBLIC KEY BLOCK-----" or block[-1] != "-----END PGP PUBLIC KEY BLOCK-----":
        die("octomx.sources: Signed-By is not a public key block")
    body = block[block.index("") + 1:-1]
    body = [l for l in body if not l.startswith("=")]   # the CRC-24 line
    return "\n".join(block) + "\n", base64.b64decode("".join(body), validate=True)


def stanza(control, extra):
    """the control text with Filename, Size and the hashes before Description (as apt-ftparchive)"""
    lines = control.rstrip("\n").split("\n")
    out, done = [], False
    for line in lines:
        if line.startswith("Description:") and not done:
            out += [f"{k}: {v}" for k, v in extra]
            done = True
        out.append(line)
    if not done:
        out += [f"{k}: {v}" for k, v in extra]
    return "\n".join(out) + "\n"


def gpg(home, args, inp=None):
    env = dict(os.environ)
    if home:
        env["GNUPGHOME"] = str(home)
    return run(["gpg", "--batch", "--no-tty"] + args, input=inp, env=env)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--deb", action="append", required=True, help=".deb to list (repeat for more)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--gnupghome", help="the GnuPG folder with the repository key")
    ap.add_argument("--key-id", help="the signing key (fingerprint); default: the only secret key")
    ap.add_argument("--keyring", help="the public key the package ships (.asc): the signing key must be in it")
    ap.add_argument("--pool", choices=["redirect", "copy"], default="redirect")
    ap.add_argument("--url", default=GITHUB, help="where a .deb really is: {tag} (v6.0.0), {file}, {version}")
    ap.add_argument("--base", default="/apt", help="the URL path of the repository on the site")
    ap.add_argument("--date", help="the Release date, UTC 'YYYY-MM-DD HH:MM:SS' (default now)")
    a = ap.parse_args()
    if not a.gnupghome and not a.key_id:
        die("give --gnupghome and/or --key-id (the repository key, never the release key)")
    if not a.url.startswith("https://"):
        die("--url must be https:// (apt refuses a redirect from https to http)")
    out = Path(a.out).resolve()
    if out.exists() and any(out.iterdir()) and not (out / "dists").is_dir():
        die(f"{out} is not empty and not a repository made before")
    if a.date:
        date = dt.datetime.strptime(a.date, "%Y-%m-%d %H:%M:%S").replace(tzinfo=dt.timezone.utc)
    else:
        date = dt.datetime.now(dt.timezone.utc).replace(microsecond=0)

    # ---- the key: exactly one signing key, its public half, and (with --keyring) the shipped one
    home = Path(a.gnupghome).resolve() if a.gnupghome else None
    listing = gpg(home, ["--with-colons", "--list-secret-keys"] + ([a.key_id] if a.key_id else [])).decode()
    fprs, want = [], False
    for line in listing.splitlines():   # the first fpr after each sec line is the primary key's
        if line.startswith("sec:"):
            want = True
        elif line.startswith("fpr:") and want:
            fprs.append(line.split(":")[9])
            want = False
    if len(fprs) != 1:
        die(f"need exactly one secret key, found {len(fprs)}: give --key-id")
    fpr = fprs[0]
    work = Path(tempfile.mkdtemp(prefix="apt-repo."))
    try:
        if a.keyring:
            kh = work / "kh"
            kh.mkdir(mode=0o700)
            shown = gpg(kh, ["--with-colons", "--show-keys", str(Path(a.keyring).resolve())]).decode()
            if f":{fpr}:" not in shown:
                die(f"the signing key {fpr} is not the key in {a.keyring} (the one the package trusts)")

        # ---- Packages
        entries = []
        redirects = []
        pool_files = []
        for d in a.deb:
            p = Path(d).resolve()
            if not p.is_file():
                die(f"no {p}")
            control, f, full, sources = deb_info(p)
            data = p.read_bytes()
            name = f"{f['Package']}_{f['Version']}_{f['Architecture']}.deb"
            if p.name != name:
                die(f"{p.name} should be called {name}")
            pool = f"pool/{COMPONENT}/{f['Package'][0]}/{f['Package']}/{name}"
            h = hashes(data)
            entries.append((f["Package"], f["Version"], stanza(control, [
                ("Filename", pool), ("Size", str(len(data))), ("MD5sum", h["MD5sum"]),
                ("SHA256", h["SHA256"]), ("SHA512", h["SHA512"])])))
            url = a.url.format(tag="v" + full, file=name, version=f["Version"])
            redirects.append((f"{a.base.rstrip('/')}/{pool}", url))
            pool_files.append((p, pool))
            info = {"package": f["Package"], "version": f["Version"], "full_version": full, "file": name,
                    "size": len(data), "sha256": h["SHA256"], "url": url, "pool": pool,
                    "depends": f.get("Depends", "")}
        if not sources:
            die(f"{p.name} does not add the repository (built without its key): nothing would use this repository")
        key_asc, key_bin = sources_key(sources)
        (work / "pub.gpg").write_bytes(key_bin)
        names = [(e[0], e[1]) for e in entries]
        if len(set(names)) != len(names):
            die("the same package version twice")
        entries.sort(key=lambda e: (e[0], e[1]))
        packages = "\n".join(e[2] for e in entries).encode("utf-8")

        # ---- write the tree in a fresh folder, then move it into place
        new = work / "repo"
        bdir = new / "dists" / SUITE / COMPONENT / f"binary-{ARCH}"
        bdir.mkdir(parents=True)
        files = {
            "Packages": packages,
            "Packages.gz": gzip.compress(packages, compresslevel=9, mtime=0),
            "Packages.xz": lzma.compress(packages, preset=9),
            "Release": (f"Archive: {SUITE}\nOrigin: OctoMX\nLabel: OctoMX\nComponent: {COMPONENT}\n"
                        f"Architecture: {ARCH}\n").encode(),
        }
        index = []
        byhash = bdir / "by-hash" / "SHA256"
        byhash.mkdir(parents=True)
        for fname, data in files.items():
            (bdir / fname).write_bytes(data)
            sha = hashlib.sha256(data).hexdigest()
            if fname != "Release":
                (byhash / sha).write_bytes(data)
            index.append((f"{COMPONENT}/binary-{ARCH}/{fname}", data))
        release = [
            "Origin: OctoMX",
            "Label: OctoMX",
            f"Suite: {SUITE}",
            f"Codename: {SUITE}",
            f"Date: {email.utils.format_datetime(date, usegmt=True)}",
            f"Architectures: {ARCH}",
            f"Components: {COMPONENT}",
            "Description: OctoMX for Debian and Ubuntu (https://octomx.com/)",
            "Acquire-By-Hash: yes",
            "Changelogs: no",
            "SHA256:",
        ]
        width = max(len(str(len(d))) for _, d in index)
        for path, data in index:
            release.append(f" {hashlib.sha256(data).hexdigest()} {len(data):>{width}} {path}")
        rel = ("\n".join(release) + "\n").encode()
        sdir = new / "dists" / SUITE
        (sdir / "Release").write_bytes(rel)
        sign = ["--local-user", fpr + "!", "--digest-algo", "SHA512", "--yes"]
        gpg(home, sign + ["--clearsign", "--output", str(sdir / "InRelease"), str(sdir / "Release")])
        gpg(home, sign + ["--armor", "--detach-sign", "--output", str(sdir / "Release.gpg"), str(sdir / "Release")])
        # check both signatures as apt would: gpgv with only the key the package's octomx.sources holds
        gv = work / "gpgv"
        gv.mkdir(mode=0o700)
        for args in (["InRelease"], ["Release.gpg", "Release"]):
            r = subprocess.run(["gpgv", "--status-fd", "1", "--keyring", str(work / "pub.gpg")] + [str(sdir / x) for x in args],
                               capture_output=True, env=dict(os.environ, GNUPGHOME=str(gv)))
            if r.returncode != 0 or f"VALIDSIG {fpr}".encode() not in r.stdout:
                die(f"the signature of {args[0]} does not verify with the key in the package's octomx.sources "
                    f"(signed with {fpr}): {r.stderr.decode(errors='replace')[:300]}")

        # ---- the pool: a redirect per .deb (the site's .htaccess) or the file itself
        hta = ["# Generated by tools/release/apt-repo.py: the OctoMX APT repository (served as /apt/)."]
        if a.pool == "redirect":
            hta += ["# A .deb is not stored on this hosting: its pool path answers with a redirect to the file of the",
                    "# GitHub release; apt follows it (https to https) and checks size and SHA-256 from the signed index.",
                    "<IfModule mod_alias.c>"]
            hta += [f"  Redirect 302 {path} {url}" for path, url in redirects]
            hta += ["</IfModule>"]
        else:
            hta += ["# The .deb files are stored here, in pool/ (apt-repo.py --pool copy)."]
        hta += ["# the indexes change at every release: ask again each time (a 304 when unchanged), instead of the",
                "# ten minutes of the site; the by-hash copies never change",
                "<IfModule mod_expires.c>",
                "  ExpiresActive Off",
                "</IfModule>",
                "<IfModule mod_headers.c>",
                "  <FilesMatch \"^(InRelease|Release|Release\\.gpg|Packages(\\.gz|\\.xz)?|octomx-archive-keyring\\.(gpg|asc)|octomx\\.sources|repo\\.json)$\">",
                "    Header set Cache-Control \"no-cache\"",
                "  </FilesMatch>",
                "  <FilesMatch \"^[0-9a-f]{64}$\">",
                "    Header set Cache-Control \"public, max-age=31536000, immutable\"",
                "  </FilesMatch>",
                "</IfModule>",
                "# apt checks the bytes it gets: Packages.gz and .xz are files, not a Content-Encoding of",
                "# Packages, and nothing here is compressed on the fly",
                "<IfModule mod_mime.c>",
                "  RemoveEncoding .gz .xz",
                "  AddType application/gzip .gz",
                "  AddType application/x-xz .xz",
                "  AddType application/vnd.debian.binary-package .deb",
                "  AddType application/octet-stream .gpg",
                "  AddType text/plain .asc .sources",
                "  AddType application/json .json",
                "</IfModule>",
                "<IfModule mod_setenvif.c>",
                "  SetEnvIf Request_URI \"^/apt/\" no-gzip",
                "</IfModule>"]
        (new / ".htaccess").write_text("\n".join(hta) + "\n", encoding="utf-8")
        if a.pool == "copy":
            for p, pool in pool_files:
                (new / pool).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(p, new / pool)
        (new / "octomx-archive-keyring.gpg").write_bytes(key_bin)
        (new / "octomx-archive-keyring.asc").write_text(key_asc, encoding="utf-8")
        (new / "octomx.sources").write_bytes(sources)
        info.update({"fingerprint": fpr, "date": date.strftime("%Y-%m-%d %H:%M:%S"), "pool_mode": a.pool,
                     "packages_listed": [f"{p} {v}" for p, v in names]})
        (new / "repo.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
        for root, dirs, fs in os.walk(new):
            for x in dirs:
                os.chmod(os.path.join(root, x), 0o755)
            for x in fs:
                os.chmod(os.path.join(root, x), 0o644)
        if out.exists():
            shutil.rmtree(out)
        out.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(new), str(out))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"apt repository: {out}: {', '.join(f'{p} {v}' for p, v in names)}, key {fpr}, "
          f"pool {'redirects to ' + redirects[0][1] if a.pool == 'redirect' else 'copied'}, Date {date:%Y-%m-%d %H:%M:%S} UTC")


if __name__ == "__main__":
    main()
