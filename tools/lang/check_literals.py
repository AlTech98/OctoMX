#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""[lang-1] Find texts in the interface code that do not go through tr().

  check_literals.py [--root <checkout>] [--all] [--write-allowlist]

Scans src/ui and src/app for string literals that look like words for a person ("Remove Download",
"Not connected") and are not inside tr(), QCoreApplication::translate(), QT_TR_NOOP / QT_TRANSLATE_NOOP
(also the _N_ forms), and not in a place that never shows (log calls, object names, properties, settings keys,
regular expressions, file and URL patterns, script verbs, commands of the program). Every finding must be
fixed (tr()) or listed in tools/lang/literals-allowlist.txt ("<file>\\t<literal>") with a reason in a comment line
above it. Exit code 1 when a finding is not allowed (the ctest lang_checks: tools/lang/check_all.sh).

What it catches: literals with at least two words of letters, or one capitalised word, in the interface
sources. What it cannot see: a text built from pieces at run time, a single lower-case word, a text that
comes from the lower layers without MX_TR (tools/lang/collect.py collects only MX_TR texts), a text read
from a file. The pseudo-language run of the fit detector (tests/ui/lang_fit.cpp) finds those that show.
"""
import argparse
import os
import re
import sys

DIRS = ["src/ui", "src/app"]
LIT = re.compile(r'"(?:[^"\\\n]|\\.)*"')
TRWRAP = re.compile(r'\b(?:tr|translate|QT_TR_NOOP|QT_TRANSLATE_NOOP|QT_TR_N_NOOP|QT_TRANSLATE_N_NOOP|QT_TRANSLATE_NOOP3|qtTrId)\s*\(')
# calls whose literal arguments never show to the user
NEVER = re.compile(r'\b(?:qInfo|qWarning|qDebug|qCritical|qFatal|qCInfo|qCWarning|qCDebug|qCCritical|setObjectName|objectName|shownText|setProperty|property|'
                   r'findChild|findChildren|inherits|QRegularExpression|QRegExp|qputenv|qgetenv|qEnvironmentVariable\w*|'
                   r'setValue|value|contains|startsWith|endsWith|indexOf|setAccessibleName|QProcess|QUrl|QDir|QFileInfo|QFile|'
                   r'arguments|setStyleSheet|QIcon|QPixmap|QImage|QFont|QColor|setFamily|Q_ARG|connect|invokeMethod|'
                   r'QKeySequence|QSettings|QJsonObject|insert|remove|section|split|replace|mimeData|hasFormat|setData|'
                   r'QCommandLineOption|addOption|addPositionalArgument|setApplicationDescription|log|logLine|expect\w*|'
                   r'error\s*=|\*error\s*=|setMimeData|QStandardPaths|QLatin1Char)\s*[\(<]?')
STATEMENT_NEVER = re.compile(r'(?:\*\s*error|\berr|\bwhy|\bfailMessage|\bm_holdFail|\bm_errors)\s*(?:=|<<|\+=)|\bholdUntil\s*\(|\bfail\s*\(|\bq(?:Utf8)?Printable\s*\('
                            r'|\bkLegacy\w*(?:\[\])?\s*=')   # identifiers of older copies (tools/names-allowlist.txt, class L)
LETTERS = re.compile(r"[A-Za-z]")
WORD = re.compile(r"[A-Za-z]{2,}")
CAPWORD = re.compile(r"\b[A-Z][a-z]{2,}")
DATA = re.compile(r'^(?:[a-z0-9_./:+-]*|%\d|.*://.*|\*\..*|[A-Za-z]:\\\\.*|#[0-9a-fA-F]{3,8}|.*\.(?:png|svg|ttf|qm|wav|ico|desktop|plist|json|txt|log|exe|sh|dll)|'
                  r'[A-Z_]+|[a-z]+[A-Z][A-Za-z]*|[a-z]+(?:-[a-z]+)+|[a-z]+/[a-zA-Z/*]+)$')


def strip_comments(src):
    # blank out /* */ and // comments, keep line numbers and string literals
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if c == '"':
            m = LIT.match(src, i)
            if m:
                out.append(m.group(0))
                i = m.end()
                continue
        if src.startswith("//", i):
            j = src.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
            continue
        if src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", src[i:j]))
            i = j
            continue
        if c == "'":
            m = re.match(r"'(?:[^'\\\n]|\\.)*'", src[i:])
            if m:
                out.append(m.group(0))
                i += m.end()
                continue
        out.append(c)
        i += 1
    return "".join(out)


def enclosing_call(code, pos):
    """name of the innermost call whose parentheses hold position pos"""
    depth = 0
    i = pos - 1
    while i >= 0:
        c = code[i]
        if c == ")":
            depth += 1
        elif c == "(":
            if depth == 0:
                j = i - 1
                while j >= 0 and code[j] in " \t\n":
                    j -= 1
                k = j
                while k >= 0 and (code[k].isalnum() or code[k] in "_:"):
                    k -= 1
                return code[k + 1:j + 1], i
            depth -= 1
        elif c in ";{}" and depth == 0:
            return "", -1
        i -= 1
    return "", -1


def inside_tr(code, pos):
    """True when a tr()-like call or a never-shown call holds the literal (at any depth)"""
    p = pos
    for _ in range(8):
        name, open_at = enclosing_call(code, p)
        if open_at < 0:
            return False, ""
        base = name.split("::")[-1]
        if re.fullmatch(r"(?:tr|translate|QT_TR_NOOP|QT_TRANSLATE_NOOP|QT_TR_N_NOOP|QT_TRANSLATE_N_NOOP|QT_TRANSLATE_NOOP3|qtTrId)", base):
            return True, "tr"
        if NEVER.fullmatch(base + "(") or NEVER.match(base):
            return True, "never"
        p = open_at
    return False, ""


def unescape(s):
    return re.sub(r'\\(.)', lambda e: {"n": "\n", "t": "\t"}.get(e.group(1), e.group(1)), s[1:-1])


def looks_like_text(t):
    if not LETTERS.search(t):
        return False
    if DATA.match(t):
        return False
    words = WORD.findall(t)
    if len(words) >= 2 and " " in t.strip():
        return True
    return bool(CAPWORD.search(t)) and len(t) > 3


LOWER_DIRS = ["src/api", "src/core", "src/net", "src/mock"]
LOWER_TR = re.compile(r'(?<![\w.>:])(?:QObject::|QCoreApplication::)?(?:tr|translate|qtTrId)\s*\(|\b(?:QObject|QCoreApplication)::(?:tr|translate)\s*\(')


def scan_lower(root):
    """[lang-1] tr() / translate() below the interface: lupdate never reads these folders, so the text
    would stay English in every language; such a text is MX_TR (src/api/mx/ui_text.h)."""
    out = []
    for d in LOWER_DIRS:
        for dp, _, files in os.walk(os.path.join(root, d)):
            for f in sorted(files):
                if not f.endswith((".cpp", ".h")):
                    continue
                path = os.path.join(dp, f)
                code = strip_comments(open(path, encoding="utf-8").read())
                masked = LIT.sub(lambda m: '"' + "_" * (len(m.group(0)) - 2) + '"', code)
                for m in LOWER_TR.finditer(masked):
                    out.append((os.path.relpath(path, root), masked.count("\n", 0, m.start()) + 1,
                                "tr() below the interface (use MX_TR)"))
    return out


def scan(root):
    findings = scan_lower(root)
    for d in DIRS:
        for dp, _, files in os.walk(os.path.join(root, d)):
            for f in sorted(files):
                if not f.endswith((".cpp", ".h")) or f.endswith("_gen.h"):
                    continue
                path = os.path.join(dp, f)
                rel = os.path.relpath(path, root)
                src = open(path, encoding="utf-8").read()
                code = strip_comments(src)
                # the structure without the contents of literals (a "(" or ";" inside a text is no code)
                masked = LIT.sub(lambda m: '"' + "_" * (len(m.group(0)) - 2) + '"', code)
                masked = re.sub(r"'(?:[^'\\\n]|\\.)*'", lambda m: "'" + "_" * (len(m.group(0)) - 2) + "'", masked)
                lines = src.split("\n")
                for m in LIT.finditer(code):
                    lineno = code.count("\n", 0, m.start()) + 1
                    line = lines[lineno - 1]
                    if line.lstrip().startswith("#"):
                        continue
                    if "notr" in line.split("//", 1)[-1] and "//" in line:
                        continue
                    t = unescape(m.group(0))
                    if not looks_like_text(t):
                        continue
                    ok, why = inside_tr(masked, m.start())
                    if ok:
                        continue
                    # the statement it is in: script error messages and test output stay English
                    st = max(masked.rfind(";", 0, m.start()), masked.rfind("{", 0, m.start()), masked.rfind("}", 0, m.start()))
                    if STATEMENT_NEVER.search(masked[st + 1:m.start()]):
                        continue
                    findings.append((rel, lineno, t))
    return findings


def load_allow(path):
    allow = set()
    if os.path.exists(path):
        for l in open(path, encoding="utf-8"):
            l = l.rstrip("\n")
            if not l or l.startswith("#"):
                continue
            f, _, t = l.partition("\t")
            allow.add((f, t.encode().decode("unicode_escape") if "\\" in t else t))
    return allow


SELF_TEST = r"""
void f(QLabel *l, QPushButton *b, QString *error)
{
    l->setText(QStringLiteral("Remove All Files"));          // BAD
    b->setToolTip(QString("Start the download now"));        // BAD
    l->setText(tr("Remove All Files"));
    l->setText(QCoreApplication::translate("Ctx", "Not connected"));
    qInfo("octomx: started the download");
    l->setObjectName(QStringLiteral("removeAll"));
    *error = QStringLiteral("no window named %1");
    l->setText(QStringLiteral("ed2k://|file|x|"));
    const char *k = QT_TRANSLATE_NOOP("QObject", "Keep the files");
}
"""


SELF_TEST_LOWER = r"""
void g(Status &st, int n)
{
    st.text = tr("Connected: %n peer(s)", nullptr, n);                 // BAD
    st.text = QCoreApplication::translate("Net", "Ready");              // BAD
    st.text = MX_TR("Connected: %1").arg(countNoun(n, MX_TR("peer")));
    st.text = QString::fromLatin1(attr("tr"));   // "tr(" inside a text is no call
}
"""


def self_test():
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, "src/ui"))
        with open(os.path.join(d, "src/ui/t.cpp"), "w") as o:
            o.write(SELF_TEST)
        os.makedirs(os.path.join(d, "src/net"))
        with open(os.path.join(d, "src/net/n.cpp"), "w") as o:
            o.write(SELF_TEST_LOWER)
        found = scan(d)
    want = [l for l in (SELF_TEST + SELF_TEST_LOWER).split("\n") if "// BAD" in l]
    ok = len(found) == len(want)
    print("self test: %d found, %d wanted: %s" % (len(found), len(want), "ok" if ok else "FAILED"), file=sys.stderr)
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")))
    ap.add_argument("--all", action="store_true", help="also list the allowed ones")
    ap.add_argument("--write-allowlist", action="store_true", help="append every finding to the allow list (review it!)")
    ap.add_argument("--self-test", action="store_true", help="check the checker on known good and bad lines first")
    a = ap.parse_args()
    if a.self_test and not self_test():
        return 1
    allowf = os.path.join(a.root, "tools/lang/literals-allowlist.txt")
    allow = load_allow(allowf)
    findings = scan(a.root)
    bad = [x for x in findings if (x[0], x[2]) not in allow]
    if a.write_allowlist and bad:
        with open(allowf, "a", encoding="utf-8") as o:
            for f, l, t in bad:
                o.write("%s\t%s\n" % (f, t.replace("\\", "\\\\").replace("\n", "\\n").replace("\t", "\\t")))
        print("%d entries appended to %s" % (len(bad), allowf))
        return 0
    for f, l, t in (findings if a.all else bad):
        print("%s:%d: %s" % (f, l, t.replace("\n", "\\n")))
    found = {(x[0], x[2]) for x in findings}
    stale = sorted(x for x in allow if x not in found)
    for f, t in stale:
        print("stale allow-list entry (no such literal any more, remove it): %s\t%s" % (f, t.replace("\n", "\\n")))
    print("%d literal(s) outside tr(), %d allowed, %d not allowed, %d stale allow-list entr(ies)"
          % (len(findings), len(findings) - len(bad), len(bad), len(stale)), file=sys.stderr)
    return 1 if bad or stale else 0


if __name__ == "__main__":
    sys.exit(main())
