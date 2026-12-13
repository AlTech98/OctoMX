#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/lang/check_core_sinks.py: [lang-1] review 3. No text of the lower layers reaches the screen untranslated.

The status, error and diagnosis texts the core, the engine and the plugins make (the fields below) are English;
the interface shows them through coreText() / coreTextLines() (src/ui/kit/core_text.h). This check reads every
file of src/ui and src/app and fails on a use of such a field that is not:
  - inside coreText(...), coreTextLines(...) or a helper of the interface that calls them (HELPERS),
  - a test of its value (isEmpty(), ==, startsWith(), contains(), compare(), toLower() for a comparison,
    split() to read parts, size()),
  - on the allow list tools/lang/core-sinks-allow.txt ("<file>:<text of the line>" + TAB + why).
So a path that skips coreText (networks_page.cpp, I2P: %1 in round 3) fails here, before any screen.

    check_core_sinks.py [--root <checkout>] [--self-test] [--list]
"""
import argparse
import os
import re
import sys

# the fields that hold texts of the lower layers (mx/types.h, mx/diagnostics.h, mx/i2p.h, mx/plugin.h ...)
FIELDS = ["statusText", "errorText", "suspect", "description", "diagnosis", "testStep", "summary", "explain",
          "details", "result", "check", "lastError", "tcpEvidence", "udpEvidence", "externalSeenBy", "reason",
          "notSeeding", "stateText", "waitingText", "error"]
# the objects they are read from: the field must be read off a value (x.field, x->field), not a local of the UI
FIELD_RE = re.compile(r'(?:\.|->)(' + "|".join(FIELDS) + r')\b(?!\s*\()|status\(\)\s*\.\s*(text)\b')
# the interface's helpers that put a lower-layer text through coreText()
HELPERS = ["coreText", "coreTextLines", "coreTexts", "shownSourceStatus", "lineText", "classicSourceStatus",
           "statusColor", "sourceStatusColor", "displayStatus"]
TESTS = re.compile(r'^\s*(?:\.\s*(?:isEmpty|isNull|startsWith|endsWith|contains|compare|size|length|count|split|toLower|indexOf|section|typed|toTyped)\s*\(|[!=]=|<|>)')

LINE_COMMENT = re.compile(r'//[^\n]*')
BLOCK_COMMENT = re.compile(r'/\*.*?\*/', re.S)
STRING = re.compile(r'"(?:[^"\\\n]|\\.)*"')


def blank(src):
    """comments and string literals blanked, same length"""
    def sp(m):
        return re.sub(r'[^\n]', ' ', m.group(0))
    src = BLOCK_COMMENT.sub(sp, src)
    src = STRING.sub(lambda m: '"' + ' ' * (len(m.group(0)) - 2) + '"', src)
    return LINE_COMMENT.sub(sp, src)


def enclosing_calls(code, pos):
    """the names of the calls whose parentheses hold pos, innermost first"""
    out = []
    depth = 0
    i = pos - 1
    while i >= 0:
        c = code[i]
        if c == ')':
            depth += 1
        elif c == '(':
            if depth == 0:
                m = re.search(r'([A-Za-z_][\w:]*)\s*$', code[:i])
                out.append(m.group(1).split("::")[-1] if m else "")
            else:
                depth -= 1
        elif c in ';{}' and depth == 0:
            break
        i -= 1
    return out


def check_file(path, rel, allow, found):
    src = open(path, encoding="utf-8").read()
    code = blank(src)
    lines = src.split("\n")
    for m in FIELD_RE.finditer(code):
        line_no = code.count("\n", 0, m.start()) + 1
        line = lines[line_no - 1].strip()
        after = code[m.end():m.end() + 40]
        if TESTS.match(after):
            continue
        # an assignment to the field (the UI keeping a translated copy, a model's own row) is not a sink
        if re.match(r'^\s*=(?!=)', after):
            continue
        calls = enclosing_calls(code, m.start())
        if any(c in HELPERS for c in calls) or (calls and calls[0] in ("if", "switch", "while")):
            continue
        key = "%s:%s" % (rel, line)
        if key in allow:
            allow[key][1] += 1
            continue
        found.append("%s:%d: %s reaches the screen without coreText(): %s" % (rel, line_no, m.group(1) or m.group(2), line))


def self_test():
    import tempfile
    bad = 'void f(){ m_i2p->setText(tr("I2P: %1").arg(i2p ? i2p->status().text : tr("Off"))); }\n'
    good = ('void g(){ label->setText(coreText(s.statusText)); if (s.statusText.isEmpty()) return; '
            'x = coreTextLines(g.explain); }\n')
    with tempfile.TemporaryDirectory() as d:
        for name, text in (("bad.cpp", bad), ("good.cpp", good)):
            open(os.path.join(d, name), "w").write(text)
        found = []
        check_file(os.path.join(d, "bad.cpp"), "bad.cpp", {}, found)
        if len(found) != 1:
            print("check_core_sinks.py self-test: the bad case was not found: %r" % found)
            return False
        found = []
        check_file(os.path.join(d, "good.cpp"), "good.cpp", {}, found)
        if found:
            print("check_core_sinks.py self-test: the good case was flagged: %r" % found)
            return False
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")))
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    if a.self_test and not self_test():
        return 1
    allow = {}
    allow_path = os.path.join(a.root, "tools/lang/core-sinks-allow.txt")
    for l in open(allow_path, encoding="utf-8"):
        l = l.rstrip("\n")
        if not l.strip() or l.startswith("#"):
            continue
        key, _, why = l.partition("\t")
        allow[key] = [why, 0]
    found = []
    files = 0
    for d in ("src/ui", "src/app"):
        for dp, _, fs in os.walk(os.path.join(a.root, d)):
            for f in sorted(fs):
                if not f.endswith(".cpp") or f.endswith("_gen.h"):
                    continue
                files += 1
                check_file(os.path.join(dp, f), os.path.relpath(os.path.join(dp, f), a.root), allow, found)
    unused = [k for k, v in allow.items() if v[1] == 0]
    for f in found:
        print(f)
    for k in unused:
        print("unused allow-list line: %s" % k)
    print("check_core_sinks.py: %d files of the interface, %d uses allowed (%s), %d found, %d allow lines unused"
          % (files, sum(v[1] for v in allow.values()), os.path.relpath(allow_path, a.root), len(found), len(unused)))
    return 1 if found or unused else 0


if __name__ == "__main__":
    sys.exit(main())
