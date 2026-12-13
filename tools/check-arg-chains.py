#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# [iss-13] QString::arg chains: in  s.arg(a).arg(b)  a "%1" inside the text a is replaced by b (Qt fills the lowest
# place left), so a file name, a nickname or a server message with "%1" in it shows something else. One call
# .arg(a, b) fills every place at once and is safe; so is a chain whose earlier values are numbers.
#
#   tools/check-arg-chains.py            every chain in src/ whose earlier .arg() value is not plainly a number and is
#                                        not in tools/arg-chains-reviewed.txt: printed, exit 1
#   tools/check-arg-chains.py --list     every such chain, in the form of the reviewed list (to review new ones)
#
# The list holds "<file>|<value>" (the first .arg() value of the chain, white space squeezed): no line numbers, so
# an edit elsewhere in the file does not touch it. Only a chain whose earlier values can never hold outside text
# (numbers in a variable, OctoMX's own words, addresses made from numbers) belongs there; a chain with outside text
# is written as one .arg(a, b) call instead (QString::number() for a number).
# [lang-1] A chain that starts with MX_TT("...") is a mx::TypedText, not a QString::arg chain: its .arg / .num / .user
# calls collect the values and the text is filled once (src/api/typed_text.cpp fill()); it is not counted.
import os
import re
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
LIST = os.path.join(ROOT, 'tools', 'arg-chains-reviewed.txt')
# a value that is a number on its face (after the reviewer's arg_chains.py)
NUMBER = re.compile(r'^\s*(QString::number|qRound|int\(|qint64\(|S\(|\d|[A-Za-z_][\w.>-]*\s*(?:-(?!>)|[+*/%])|.*\.size\(\)|.*\.count\(\)|'
                    r'.*\.length\(\)|.*\.x\(\)|.*\.y\(\)|.*\.width\(\)|.*\.height\(\)|.*\.port\b|.*[Pp]ort\b|ms\b|n\b|i\b|pct|percent|.*Ms\b)')


def args_of(s, i):
    """s[i] == '(' after .arg: (inside, index of the closing parenthesis)"""
    depth = 0
    j = i
    while j < len(s):
        c = s[j]
        if c in '"\'':
            j += 1
            while j < len(s) and s[j] != c:
                if s[j] == '\\':
                    j += 1
                j += 1
        elif c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
            if depth == 0:
                return s[i + 1:j], j
        j += 1
    return None, len(s)


def top_level_commas(a):
    depth = 0
    q = None
    for k, c in enumerate(a):
        if q:
            if c == '\\':
                continue
            if c == q:
                q = None
            continue
        if c in '"\'':
            q = c
        elif c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        elif c == ',' and depth == 0:
            return True
    return False


def strip_comments(src):
    # // and /* */ outside strings become spaces (line numbers stay)
    out = []
    i = 0
    n = len(src)
    while i < n:
        c = src[i]
        if c in '"\'':
            j = i + 1
            while j < n and src[j] != c:
                if src[j] == '\\':
                    j += 1
                j += 1
            out.append(src[i:j + 1])
            i = j + 1
        elif src.startswith('//', i):
            j = src.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i))
            i = j
        elif src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', src[i:j]))
            i = j
        else:
            out.append(c)
            i += 1
    return ''.join(out)


def masked(src):
    """string and character literals blanked (same length): parentheses inside them do not count"""
    return re.sub(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'', lambda x: '"' + ' ' * (len(x.group(0)) - 2) + '"', src)


def typed_chain(ms, at):
    """[lang-1] the chain that holds the .arg( at `at` starts with MX_TT(...) (a mx::TypedText, mx/typed_text.h): its
    values are collected and filled in one pass (typed_text.cpp fill()), a value is never searched for a %n again"""
    i = at
    while True:
        j = i - 1
        while j >= 0 and ms[j] in ' \t\n':
            j -= 1
        if j < 0 or ms[j] != ')':
            return False
        depth = 0
        k = j
        while k >= 0:
            if ms[k] == ')':
                depth += 1
            elif ms[k] == '(':
                depth -= 1
                if depth == 0:
                    break
            k -= 1
        if k < 0:
            return False
        head = ms[:k].rstrip()
        if re.search(r'\bMX_TT$', head):
            return True
        m = re.search(r'\.\s*(arg|num|user|maybe|ours)$', head)
        if not m:
            return False
        i = m.start()


def chains():
    found = []
    for dp, dn, fn in os.walk(os.path.join(ROOT, 'src')):
        dn.sort()
        for f in sorted(fn):
            if not f.endswith(('.cpp', '.h', '.mm')):
                continue
            p = os.path.join(dp, f)
            rel = os.path.relpath(p, ROOT).replace(os.sep, '/')
            src = strip_comments(open(p, encoding='utf-8', errors='replace').read())
            ms = masked(src)
            for m in re.finditer(r'\.arg\(', src):
                inner, end = args_of(src, m.end() - 1)
                if inner is None or not re.match(r'\s*\.arg\(', src[end + 1:end + 40]):
                    continue
                a = ' '.join(inner.split())
                if top_level_commas(a) or NUMBER.match(a):
                    continue   # several values at once (or a width form), or a number
                if typed_chain(ms, m.start()):
                    continue   # [lang-1] a typed text: one pass by its type
                found.append((rel, src.count('\n', 0, m.start()) + 1, a))
    return found


def main():
    reviewed = set()
    if os.path.exists(LIST):
        for line in open(LIST, encoding='utf-8'):
            line = line.rstrip('\n')
            if line and not line.startswith('#'):
                reviewed.add(line)
    found = chains()
    if '--list' in sys.argv:
        for key in sorted({f'{rel}|{a}' for rel, _, a in found}):
            print(key)
        return 0
    new = [(rel, line, a) for rel, line, a in found if f'{rel}|{a}' not in reviewed]
    for rel, line, a in new:
        print(f'{rel}:{line}: .arg({a}).arg(...): write it as one .arg(a, b) call (QString::number for a number), '
              f'or add "{rel}|{a}" to tools/arg-chains-reviewed.txt when the value can never hold outside text')
    # [iss-15] a reviewed key whose chain is gone would let a later chain with the same value pass unseen: named here
    live = {f'{rel}|{a}' for rel, _, a in found}
    gone = sorted(reviewed - live)
    for key in gone:
        print(f'note: "{key}" in tools/arg-chains-reviewed.txt has no chain any more: remove it')
    print(f'check-arg-chains: {len(found)} chains with a first value that is not plainly a number, {len(found) - len(new)} reviewed, '
          f'{len(new)} new, {len(gone)} reviewed keys without a chain')
    return 1 if new else 0


if __name__ == '__main__':
    sys.exit(main())
