#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/lang/check_contexts.py: [lang-4] every context of the translation files is one the program looks texts up
# in. lupdate files a text under the context of the place it is marked: a class's tr() under the class, a
# QT_TR_NOOP() outside a class under the namespace it stands in. When the code then reads that text through
# another context (QObject::tr() of a table, translate("CoreText", ...)), every translation is there and none is
# ever shown: the seven ed3k setting tips of 6.02 were filed under "mx::ui" and read as "QObject".
#
#   check_contexts.py [--root <checkout>] [--self-test]
#
# A context is looked up when the source names it in translate() / QT_TRANSLATE_NOOP...() (or a helper that takes
# a context string, as "CoreText"), or when it is a class with Q_OBJECT, Q_GADGET or Q_DECLARE_TR_FUNCTIONS (its
# tr()). A namespace alone ("mx::ui") is never one. Exit code 1 with the contexts that are neither, and their texts.
import argparse
import glob
import os
import re
import sys

LIT = re.compile(r'(?:translate|QT_TRANSLATE_NOOP3?|QT_TRANSLATE_N_NOOP3?|QT_TRID_NOOP)\s*\(\s*"([^"]+)"')
CTX_CONST = re.compile(r'\b(?:kCtx|kSchemaCtx|kContext|kTrContext)\w*\s*(?:\[\])?\s*=\s*"([^"]+)"')
TR_CLASS = re.compile(r'\b(?:class|struct)\s+(?:[A-Z_]+\s+)?(\w+)\b[^;{]*\{', re.S)
TR_MACRO = re.compile(r'\b(Q_OBJECT|Q_GADGET|Q_DECLARE_TR_FUNCTIONS)\b')


def source_contexts(root):
    lits, classes = set(), set()
    for path in glob.glob(os.path.join(root, 'src', '**', '*.*'), recursive=True):
        if not path.endswith(('.cpp', '.h', '.mm')):
            continue
        with open(path, encoding='utf-8', errors='replace') as f:
            src = f.read()
        lits.update(LIT.findall(src))
        lits.update(CTX_CONST.findall(src))
        for m in TR_CLASS.finditer(src):
            body = src[m.end():m.end() + 600]
            # the macro must stand in this class's own body, before a nested class or the class's end
            stop = re.search(r'\}\s*;|\bclass\s+\w+\b[^;{]*\{', body)
            if TR_MACRO.search(body[:stop.start()] if stop else body):
                classes.add(m.group(1))
        for m in re.finditer(r'Q_DECLARE_TR_FUNCTIONS\s*\(\s*([\w:]+)\s*\)', src):
            lits.add(m.group(1))
    return lits, classes


def ts_contexts(path):
    with open(path, encoding='utf-8') as f:
        ts = f.read()
    out = {}
    for m in re.finditer(r'<context>\s*<name>([^<]+)</name>(.*?)</context>', ts, re.S):
        out[m.group(1)] = re.findall(r'<source>(.*?)</source>', m.group(2), re.S)
    return out


def unused(contexts, lits, classes):
    bad = {}
    for ctx, sources in contexts.items():
        if ctx in lits or ctx.split('::')[-1] in classes:
            continue
        bad[ctx] = sources
    return bad


def self_test():
    lits, classes = {'QObject', 'CoreText'}, {'MainWindow'}
    ctxs = {'QObject': ['a'], 'CoreText': ['b'], 'mx::ui::MainWindow': ['c'], 'mx::ui': ['the ed3k tip']}
    bad = unused(ctxs, lits, classes)
    assert list(bad) == ['mx::ui'], bad
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    if a.self_test:
        self_test()
    lits, classes = source_contexts(a.root)
    failed = False
    files = sorted(glob.glob(os.path.join(a.root, 'translations', 'octomx_*.ts')))
    if not files:
        print('check_contexts: no translations/octomx_*.ts under %s' % a.root)
        return 1
    n = 0
    for path in files:
        ctxs = ts_contexts(path)
        n = max(n, len(ctxs))
        for ctx, sources in sorted(unused(ctxs, lits, classes).items()):
            failed = True
            print('%s: context "%s" is never looked up (%d texts, first: "%s")'
                  % (os.path.basename(path), ctx, len(sources), sources[0][:80] if sources else ''))
    if failed:
        print('check_contexts: a text marked where its lookup does not read it (QT_TR_NOOP in a table read with '
              'QObject::tr()?): mark it with QT_TRANSLATE_NOOP("<the context of the lookup>", ...)')
        return 1
    print('check_contexts: %d contexts in %d files, each one the program looks texts up in' % (n, len(files)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
