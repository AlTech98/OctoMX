# SPDX-License-Identifier: GPL-3.0-or-later
"""tests/deb/fake_hosts.py: the three HTTPS hosts an "apt install octomx" talks to, on one port of
this machine, told apart by the Host header (the test's /etc/hosts points the names at 127.0.0.1):

    octomx.com                          the site: files of --site (the /apt/ tree of apt-repo.py) and
                                        the "Redirect 302 <path> <url>" lines of apt/.htaccess
    github.com                          /robtacconelli/OctoMX/releases/download/<tag>/<file>: a 302 to
                                        release-assets.githubusercontent.com, in the form GitHub
                                        answers today (a signed, expiring address with the file name
                                        in response-content-disposition)
    release-assets.githubusercontent.com  the bytes of --assets/<tag>/<file>

    python3 -I tests/deb/fake_hosts.py --port 443 --cert c.pem --key k.pem --site <dir> \\
        --assets <dir> --log <file> [--mode-file <file>]

The mode file (read at every request; missing = normal) changes what the asset host sends, for the
tests of what apt does with wrong bytes: "normal", "flip" (one byte changed, same size), "short" (the
last 1000 bytes missing), "long" (1000 bytes more). Every request is logged as
"<host> <method> <path> -> <status> [<location>]". Python 3 standard library only.
"""
import argparse
import http.server
import os
import re
import secrets
import ssl
import sys
import threading
import time
from urllib.parse import quote, urlsplit

A = None
LOCK = threading.Lock()


def log(line):
    with LOCK, open(A.log, "a", encoding="utf-8") as f:
        f.write(time.strftime("%H:%M:%S ") + line + "\n")


def redirects():
    out = {}
    p = os.path.join(A.site, "apt", ".htaccess")
    if os.path.isfile(p):
        for line in open(p, encoding="utf-8"):
            m = re.match(r"\s*Redirect 302 (\S+) (\S+)\s*$", line)
            if m:
                out[m.group(1)] = m.group(2)
    return out


def mode():
    try:
        return open(A.mode_file, encoding="utf-8").read().strip() or "normal"
    except (OSError, TypeError):
        return "normal"


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def send(self, status, body=b"", headers=(), note=""):
        self.send_response(status)
        for k, v in headers:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)
        host = (self.headers.get("Host") or "").split(":")[0]
        log(f"{host} {self.command} {self.path} -> {status}{' ' + note if note else ''}")

    def file(self, path, tweak=None):
        try:
            data = open(path, "rb").read()
        except OSError:
            return self.send(404, b"not found\n")
        st = os.stat(path)
        lm = time.strftime("%a, %d %b %Y %H:%M:%S GMT", time.gmtime(st.st_mtime))
        ims = self.headers.get("If-Modified-Since")
        if ims == lm and not tweak:
            return self.send(304, note="not modified")
        note = ""
        if tweak == "flip":
            data = data[:len(data) // 2] + bytes([data[len(data) // 2] ^ 0xFF]) + data[len(data) // 2 + 1:]
            note = "(one byte changed)"
        elif tweak == "short":
            data = data[:-1000]
            note = "(1000 bytes short)"
        elif tweak == "long":
            data = data + b"\0" * 1000
            note = "(1000 bytes more)"
        self.send(200, data, [("Content-Type", "application/octet-stream"), ("Last-Modified", lm)], note)

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        host = (self.headers.get("Host") or "").split(":")[0]
        path = urlsplit(self.path).path
        if host == "octomx.com":
            r = redirects().get(path)
            if r:
                return self.send(302, b"", [("Location", r)], note=r)
            local = os.path.normpath(os.path.join(A.site, path.lstrip("/")))
            if not local.startswith(os.path.abspath(A.site)) or os.path.basename(local).startswith("."):
                return self.send(403, b"forbidden\n")
            return self.file(local)
        if host == "github.com":
            m = re.fullmatch(r"/robtacconelli/OctoMX/releases/download/([^/]+)/([^/]+)", path)
            if not m or not os.path.isfile(os.path.join(A.assets, m.group(1), m.group(2))):
                return self.send(404, b"Not Found")
            tag, name = m.groups()
            # the form of GitHub's answer: a signed address on release-assets.githubusercontent.com
            loc = (f"https://release-assets.githubusercontent.com/github-production-release-asset/1000000/"
                   f"{secrets.token_hex(16)}?sp=r&sv=2018-11-09&sr=b&spr=https&se=2099-01-01T00%3A00%3A00Z"
                   f"&rscd=attachment%3B+filename%3D{quote(name)}&rsct=application%2Foctet-stream"
                   f"&skoid=x&sig=test&jwt=x&filename={quote(name)}&response-content-disposition="
                   f"attachment%3B%20filename%3D{quote(name)}&response-content-type=application%2Foctet-stream"
                   f"&octomx-tag={quote(tag)}")
            return self.send(302, b"", [("Location", loc)], note=loc.split("?")[0] + "?...")
        if host == "release-assets.githubusercontent.com":
            q = dict(x.split("=", 1) for x in urlsplit(self.path).query.split("&") if "=" in x)
            tag, name = q.get("octomx-tag", ""), q.get("filename", "")
            if "/" in tag + name or not tag or not name:
                return self.send(403, b"<Error>AuthenticationFailed</Error>")
            m = mode()
            return self.file(os.path.join(A.assets, tag.replace("%2E", "."), name), None if m == "normal" else m)
        return self.send(421, b"misdirected\n")


def main():
    global A
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=443)
    ap.add_argument("--cert", required=True)
    ap.add_argument("--key", required=True)
    ap.add_argument("--site", required=True)
    ap.add_argument("--assets", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--mode-file")
    A = ap.parse_args()
    A.site = os.path.abspath(A.site)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", A.port), H)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(A.cert, A.key)
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    print(f"fake hosts on https://127.0.0.1:{A.port}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    sys.exit(main())
