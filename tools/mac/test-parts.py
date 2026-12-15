#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/mac/test-parts.py: the parts of the macOS test run (tools/mac/test-parts.txt).

The macOS workflow builds once per kind of Mac and runs the tests in several jobs at the same time,
one part each. Which test runs in which part is written in ONE place, tools/mac/test-parts.txt, and
every command here reads it:

  parts-json                         the part names as a JSON list (the matrix of the test jobs)
  info <part>                        shell lines JOBS=, SETUP=, RUN= of a part
  check <all-tests>                  every test of the build in exactly one part (exit 1 if not)
  select <part> <all-tests>          the tests of a part, one per line (after the check)
  costdata <part> <out>              ctest's cost file: the longest tests of the part start first
  summary ...                        the job summary of a part (Markdown), and the check that the
                                     part ran exactly the tests it was given
  plan <junit.xml>...                share the tests out again from the durations of a real run
  add <test> <linux seconds> ...     [pkg-604] list new tests before a Mac run has measured them: each
                                     goes, with its Linux duration times LINUX_TO_MAC, to the part
                                     that ends first (not a part with a machine set-up, unless --part)

<all-tests> is a file with one ctest name per line (tools/mac/test.sh writes it from ctest -N), or
the output of ctest -N itself. Python 3 standard library only: it runs on the macOS runners and here.
"""
import argparse
import json
import os
import re
import sys
import xml.etree.ElementTree as ET

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
DEFAULT_FILE = os.path.join(ROOT, 'tools', 'mac', 'test-parts.txt')
DEFAULT_SKIPS = os.path.join(ROOT, 'tools', 'mac', 'test-skips.txt')
NAME_RE = re.compile(r'^[A-Za-z0-9_.+-]+$')
PART_RE = re.compile(r'^[a-z0-9][a-z0-9-]*$')
RUN_KINDS = ('offscreen', 'cocoa', 'live')
# [pkg-604] a test's macOS seconds before a Mac run measured it: its Linux duration times this (ed3k_router's
# arm64 to Linux ratio, the larger of the two measured in run 49176835941; see the head of test-parts.txt)
LINUX_TO_MAC = 1.66


class PartsError(Exception):
    pass


class Parts:
    """The parsed parts file: part declarations (in order) and test lines."""

    def __init__(self, path):
        self.path = path
        self.parts = []          # names, in file order
        self.opts = {}           # name -> dict
        self.tests = {}          # test -> (part, seconds, pinned)
        self.order = []          # test names in file order
        self.errors = []
        self.header = []         # comment lines before the first test line (kept by plan --write)
        seen_test = False
        with open(path, encoding='utf-8') as f:
            for n, raw in enumerate(f, 1):
                line = raw.rstrip('\n')
                if not line.strip() or line.lstrip().startswith('#'):
                    if not seen_test and not line.startswith('# ---- part '):
                        self.header.append(line)
                    continue
                cols = line.split('\t')
                if cols[0] == 'part':
                    if not seen_test:
                        self.header.append(line)
                    self._part(n, cols)
                    continue
                seen_test = True
                self._test(n, cols)
        news = [p for p in self.parts if self.opts[p]['new']]
        if len(news) > 1:
            self.errors.append('more than one part takes the new tests: %s' % ', '.join(news))
        self.new_part = news[0] if news else None
        if not self.parts:
            self.errors.append('no part lines')
        for t, (p, _, _) in self.tests.items():
            if p not in self.opts:
                self.errors.append('%s: part %s is not declared' % (t, p))
            elif 'offscreen' not in self.opts[p]['run']:
                self.errors.append('%s: part %s does not run the offscreen tests' % (t, p))

    def _part(self, n, cols):
        if len(cols) < 2 or not PART_RE.match(cols[1]):
            self.errors.append('line %d: a part line is part<TAB>name<TAB>options (name: a-z 0-9 -)' % n)
            return
        name = cols[1]
        if name in self.opts:
            self.errors.append('line %d: part %s declared twice' % (n, name))
            return
        o = {'jobs': 2, 'setup': '', 'run': ['offscreen'], 'new': False, 'base': 0}
        for tok in (cols[2].split() if len(cols) > 2 else []):
            k, _, v = tok.partition('=')
            if k == 'jobs' and v.isdigit() and int(v) > 0:
                o['jobs'] = int(v)
            elif k == 'setup' and v in ('loopback', ''):
                o['setup'] = v
            elif k == 'run' and v and all(x in RUN_KINDS for x in v.split(',')):
                o['run'] = v.split(',')
            elif k == 'base' and v.isdigit():
                o['base'] = int(v)
            elif tok == 'new':
                o['new'] = True
            else:
                self.errors.append('line %d: unknown option %r of part %s' % (n, tok, name))
        self.parts.append(name)
        self.opts[name] = o

    def _test(self, n, cols):
        if len(cols) < 2 or not NAME_RE.match(cols[0]):
            self.errors.append('line %d: a test line is name<TAB>part<TAB>seconds[<TAB>pin]' % n)
            return
        name, part = cols[0], cols[1]
        try:
            secs = float(cols[2]) if len(cols) > 2 and cols[2] else 0.0
        except ValueError:
            self.errors.append('line %d: seconds of %s are not a number' % (n, name))
            secs = 0.0
        pinned = len(cols) > 3 and cols[3] == 'pin'
        if name in self.tests:
            self.errors.append('%s is in two parts (%s and %s, line %d)' % (name, self.tests[name][0], part, n))
            return
        self.tests[name] = (part, secs, pinned)
        self.order.append(name)

    def assign(self, all_tests, skips):
        """-> (part -> [tests]), new tests, stale names, problems. Every test of all_tests that is
        not skipped is in exactly one list, or is a problem."""
        out = {p: [] for p in self.parts}
        new, problems = [], list(self.errors)
        for t in all_tests:
            if t in skips:
                continue
            if t in self.tests:
                p = self.tests[t][0]
                if p in out:
                    out[p].append(t)
            elif self.new_part:
                out[self.new_part].append(t)
                new.append(t)
            else:
                problems.append('%s is in no part (add it to %s)' % (t, os.path.relpath(self.path, ROOT)))
        present = set(all_tests)
        stale = [t for t in self.order if t not in present]
        listed_skipped = [t for t in self.order if t in skips]
        # the proof: the parts together hold every test once
        flat = [t for p in self.parts for t in out[p]]
        want = [t for t in all_tests if t not in skips]
        if not problems and (sorted(flat) != sorted(want) or len(flat) != len(set(flat))):
            problems.append('internal: the parts do not hold every test exactly once')
        return out, new, stale, listed_skipped, problems


def read_names(path):
    """ctest names from a file: one per line, or the output of ctest -N ("  Test  #12: name")."""
    names = []
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = re.match(r'^\s*Test\s+#\d+:\s+(\S+)\s*$', line)
            if m:
                names.append(m.group(1))
            elif NAME_RE.match(line.strip()) and not line.startswith(' '):
                names.append(line.strip())
    seen, out = set(), []
    for n in names:
        if n not in seen:
            seen.add(n)
            out.append(n)
    return out


def read_skips(path):
    s = set()
    if path and os.path.exists(path):
        with open(path, encoding='utf-8') as f:
            for line in f:
                if line.strip() and not line.startswith('#'):
                    s.add(line.split('\t')[0].strip())
    return s


def load(args):
    p = Parts(args.file)
    return p


def cmd_parts_json(args):
    p = load(args)
    if p.errors:
        for e in p.errors:
            print('test-parts: ' + e, file=sys.stderr)
        return 1
    print(json.dumps(p.parts, separators=(',', ':')))
    return 0


def cmd_info(args):
    p = load(args)
    if args.part not in p.opts:
        print('test-parts: no part %s (parts: %s)' % (args.part, ' '.join(p.parts)), file=sys.stderr)
        return 1
    o = p.opts[args.part]
    if args.github:
        # for $GITHUB_OUTPUT: jobs=, setup=, run=, and offscreen= / cocoa= / live= true or false
        print('jobs=%d' % o['jobs'])
        print('setup=%s' % o['setup'])
        print('run=%s' % ' '.join(o['run']))
        for k in RUN_KINDS:
            print('%s=%s' % (k, 'true' if k in o['run'] else 'false'))
        return 0
    print('JOBS=%d' % o['jobs'])
    print('SETUP=%s' % o['setup'])
    print("RUN='%s'" % ' '.join(o['run']))
    return 0


def estimate(p, part, tests, jobs=None):
    """Seconds of a part: its tests at -jN, longest first (what ctest does with the cost file),
    plus the base seconds (Cocoa, live)."""
    jobs = jobs or p.opts[part]['jobs']
    lanes = [0.0] * jobs
    for s in sorted((p.tests.get(t, (None, 60.0, False))[1] for t in tests), reverse=True):
        i = lanes.index(min(lanes))
        lanes[i] += s
    return max(lanes) + p.opts[part]['base']


def check(p, all_tests, skips, quiet=False, out=sys.stdout):
    parts, new, stale, listed_skipped, problems = p.assign(all_tests, skips)
    if not quiet:
        print('test parts (%s): %d tests of this build, %d not run on macOS (test-skips.txt)'
              % (os.path.relpath(p.path, ROOT), len(all_tests), len([t for t in all_tests if t in skips])), file=out)
        for name in p.parts:
            o = p.opts[name]
            print('  part %-10s %3d tests  about %4.0f min at -j%d  runs %s%s' % (
                name, len(parts[name]), estimate(p, name, parts[name]) / 60, o['jobs'], '+'.join(o['run']),
                ', machine set-up: ' + o['setup'] if o['setup'] else ''), file=out)
        for t in new:
            print('  NEW TEST %s: not in the list, runs in part %s (add it to the list with its duration)' % (t, p.new_part), file=out)
        for t in stale:
            print('  note: %s is in the list but not in this build' % t, file=out)
        for t in listed_skipped:
            print('  note: %s is in the list and in test-skips.txt: not run' % t, file=out)
    for e in problems[:40]:
        print('test-parts: ERROR ' + e, file=sys.stderr)
    if len(problems) > 40:
        print('test-parts: ERROR ... and %d more' % (len(problems) - 40), file=sys.stderr)
    return parts, new, problems


def cmd_check(args):
    p = load(args)
    _, new, problems = check(p, read_names(args.all_tests), read_skips(args.skips))
    if new and os.environ.get('GITHUB_ACTIONS'):
        print('::warning title=Tests not in tools/mac/test-parts.txt::%s run in part %s; add them to the list'
              % (' '.join(new), p.new_part))
    return 1 if problems else 0


def cmd_select(args):
    p = load(args)
    if args.part not in p.opts:
        print('test-parts: no part %s' % args.part, file=sys.stderr)
        return 1
    parts, _, problems = check(p, read_names(args.all_tests), read_skips(args.skips), quiet=True)
    if problems:
        return 1
    for t in parts[args.part]:
        print(t)
    return 0


def cmd_costdata(args):
    """ctest reads Testing/Temporary/CTestCostData.txt ("name runs seconds" lines, then "---") and
    starts the most expensive tests first when it runs tests in parallel."""
    p = load(args)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, 'w', encoding='utf-8') as f:
        for t in p.order:
            if p.tests[t][0] == args.part and p.tests[t][1] > 0:
                f.write('%s 1 %.2f\n' % (t, p.tests[t][1]))
        f.write('---\n')
    return 0


# ---- summary
def junit_cases(path):
    cases = {}
    if path and os.path.exists(path) and os.path.getsize(path) > 0:
        try:
            for tc in ET.parse(path).getroot().iter('testcase'):
                st = tc.get('status') or ''
                if tc.find('failure') is not None or tc.find('error') is not None:
                    st = 'fail'
                cases[tc.get('name')] = (st, float(tc.get('time') or 0))
        except ET.ParseError as e:
            print('test-parts: %s does not parse: %s' % (path, e), file=sys.stderr)
    return cases


FAIL_LINE = re.compile(r'^\s*(?:\d+/\d+ )?Test\s+#\d+: (\S+) \.*\s*\*\*\*(.*?)\s+[\d.]+ sec\s*$')
PASS_LINE = re.compile(r'^\s*(?:\d+/\d+ )?Test\s+#\d+: (\S+) \.*\s+Passed\s+[\d.]+ sec\s*$')


def retried_tests(log):
    """Tests that failed once and then passed (ctest --repeat until-pass:2 prints one result line per
    try; the retry has no "n/m" counter in front)."""
    failed_once, passed, first_fail = set(), set(), {}
    if log and os.path.exists(log):
        with open(log, encoding='utf-8', errors='replace') as f:
            for line in f:
                m = FAIL_LINE.match(line)
                if m:
                    failed_once.add(m.group(1))
                    first_fail.setdefault(m.group(1), m.group(2).strip())
                    continue
                m = PASS_LINE.match(line)
                if m:
                    passed.add(m.group(1))
    return sorted(failed_once & passed), first_fail


def cmd_summary(args):
    planned = []
    if args.planned and os.path.exists(args.planned):
        planned = [l.strip() for l in open(args.planned, encoding='utf-8') if l.strip()]
    cases = junit_cases(args.junit)
    retried, why = retried_tests(args.log)
    failed = sorted(t for t, (st, _) in cases.items() if st == 'fail')
    ran = set(cases)
    missing = [t for t in planned if t not in ran]
    extra = sorted(ran - set(planned)) if planned else []
    md = []
    title = 'macOS tests, part %s on %s' % (args.part, args.arch or os.uname().machine)
    md.append('## ' + title)
    md.append('')
    status = 'passed' if (not failed and not missing and not extra and args.rc == 0) else 'FAILED'
    md.append('| | |')
    md.append('|---|---|')
    md.append('| result | **%s** |' % status)
    md.append('| offscreen tests (ctest) | %d run of %d planned, %d failed, %d retried |' % (len(ran), len(planned), len(failed), len(retried)))
    if args.seconds is not None:
        md.append('| duration of the part | %d min %02d s |' % (args.seconds // 60, args.seconds % 60))
    md.append('| ctest | -j%s, retry of a failed test: %s |' % (args.jobs, 'on (until-pass:2)' if args.retry else 'off'))
    for extra_file in args.extra or []:
        label, _, path = extra_file.partition('=')
        if os.path.exists(path):
            last = [l.strip() for l in open(path, encoding='utf-8', errors='replace') if l.strip()]
            md.append('| %s | %s |' % (label, (last[-1] if last else '(empty)').replace('|', '/')))
        else:
            md.append('| %s | no result file |' % label)
    md.append('')
    if retried:
        md.append('### :warning: passed on the second try')
        md.append('')
        md.append('These tests failed once and passed when ctest ran them again. The run stays green, but each is a flaky test to look at:')
        md.append('')
        for t in retried:
            md.append('- **%s passed on the second try** (first try: %s)' % (t, why.get(t, 'failed')))
        md.append('')
    if failed:
        md.append('### Failed')
        md.append('')
        for t in failed:
            md.append('- %s' % t)
        md.append('')
    if missing or extra:
        md.append('### The part did not run what it was given')
        md.append('')
        if missing:
            md.append('- planned, not run: %s' % ' '.join(missing))
        if extra:
            md.append('- run, not planned: %s' % ' '.join(extra))
        md.append('')
    if cases:
        md.append('### Slowest ten')
        md.append('')
        md.append('| test | seconds | result |')
        md.append('|---|---:|---|')
        for t, (st, s) in sorted(cases.items(), key=lambda kv: -kv[1][1])[:10]:
            md.append('| %s | %.1f | %s |' % (t, s, 'retried' if t in retried else ('FAILED' if st == 'fail' else 'passed')))
        md.append('')
    text = '\n'.join(md) + '\n'
    sys.stdout.write(text)
    if args.retried_out:
        with open(args.retried_out, 'w', encoding='utf-8') as f:
            for t in retried:
                f.write('%s\t%s\n' % (t, why.get(t, '')))
    if missing or extra:
        print('test-parts: part %s ran %d tests that were not planned and missed %d planned ones'
              % (args.part, len(extra), len(missing)), file=sys.stderr)
        return 1
    return 0


# ---- plan
def cmd_plan(args):
    """Share the tests out again: every test gets the mean of its durations in the given JUnit files
    (one per kind of Mac), pinned tests stay where they are, the rest goes longest first to the part
    that would end first (at its -jN, with its base seconds)."""
    p = load(args)
    if p.errors:
        for e in p.errors:
            print('test-parts: ' + e, file=sys.stderr)
        return 1
    durs = {}
    for path in args.junit:
        for t, (_, s) in junit_cases(path).items():
            durs.setdefault(t, []).append(s)
    secs = {t: sum(v) / len(v) for t, v in durs.items()}
    for t in p.order:                      # tests without a measurement keep their old duration
        secs.setdefault(t, p.tests[t][1] or 60.0)
    targets = [q for q in p.parts if 'offscreen' in p.opts[q]['run']]
    lanes = {q: [0.0] * p.opts[q]['jobs'] for q in targets}
    assign = {}

    def put(t, q):
        ln = lanes[q]
        i = ln.index(min(ln))
        ln[i] += secs[t]
        assign[t] = q

    def end(q):
        return max(lanes[q]) + p.opts[q]['base']

    pinned = [t for t in p.order if p.tests[t][2] and t in secs]
    for t in sorted(pinned, key=lambda t: -secs[t]):
        put(t, p.tests[t][0])
    for t in sorted((t for t in secs if t not in assign), key=lambda t: (-secs[t], t)):
        # the part whose longest lane would end first with this test added
        best = min(targets, key=lambda q: (max(min(lanes[q]) + secs[t], max(lanes[q])) + p.opts[q]['base'], q))
        put(t, best)
    for q in p.parts:
        if q in lanes:
            n = sum(1 for t in assign if assign[t] == q)
            print('part %-10s %3d tests, about %5.1f min' % (q, n, end(q) / 60), file=sys.stderr)
        else:
            print('part %-10s (no offscreen tests) about %5.1f min' % (q, p.opts[q]['base'] / 60), file=sys.stderr)
    lines = list(p.header)
    while lines and not lines[-1].strip():
        lines.pop()
    lines.append('')
    for q in targets:
        lines.append('# ---- part %s: about %.0f min%s' % (q, end(q) / 60, ', %s' % '+'.join(p.opts[q]['run']) if p.opts[q]['run'] != ['offscreen'] else ''))
        for t in sorted((t for t in assign if assign[t] == q), key=lambda t: (-secs[t], t)):
            lines.append('%s\t%s\t%.0f%s' % (t, q, secs[t], '\tpin' if t in p.tests and p.tests[t][2] else ''))
    text = '\n'.join(lines) + '\n'
    if args.write:
        with open(args.file, 'w', encoding='utf-8') as f:
            f.write(text)
        print('written: %s' % args.file, file=sys.stderr)
    else:
        sys.stdout.write(text)
    return 0


def cmd_add(args):
    """[pkg-604] Put new tests into the list with an estimate from their Linux durations, without moving any
    other test: each goes to the part (offscreen, no machine set-up, unless --part) whose estimate ends first
    with it, after the tests of that part that take longer. The next `plan` from a real run replaces the
    estimate with the Mac's own durations."""
    p = load(args)
    if p.errors:
        for e in p.errors:
            print('test-parts: ' + e, file=sys.stderr)
        return 1
    pairs = args.pairs
    if not pairs or len(pairs) % 2:
        print('test-parts: add takes pairs: <ctest name> <Linux seconds> ...', file=sys.stderr)
        return 1
    new = []
    for name, secs in zip(pairs[0::2], pairs[1::2]):
        if not NAME_RE.match(name):
            print('test-parts: %r is not a ctest name' % name, file=sys.stderr)
            return 1
        if name in p.tests:
            print('test-parts: %s is already in part %s' % (name, p.tests[name][0]), file=sys.stderr)
            return 1
        try:
            linux = float(secs)
        except ValueError:
            print('test-parts: the seconds of %s are not a number: %r' % (name, secs), file=sys.stderr)
            return 1
        new.append((name, max(1, round(linux * LINUX_TO_MAC))))
    if args.part and args.part not in p.opts:
        print('test-parts: no part %s (parts: %s)' % (args.part, ' '.join(p.parts)), file=sys.stderr)
        return 1
    targets = [args.part] if args.part else [q for q in p.parts
                                             if 'offscreen' in p.opts[q]['run'] and not p.opts[q]['setup']]
    members = {q: [t for t in p.order if p.tests[t][0] == q] for q in p.parts}
    with open(args.file, encoding='utf-8') as f:
        lines = f.read().split('\n')
    for name, mac in sorted(new, key=lambda x: -x[1]):
        p.tests[name] = (None, float(mac), False)
        best = min(targets, key=lambda q: (estimate(p, q, members[q] + [name]), q))
        p.tests[name] = (best, float(mac), False)
        # the line goes after the last test of that part that takes at least as long, else before its first
        idx = [i for i, l in enumerate(lines) if l.split('\t')[0] in members[best] and len(l.split('\t')) > 1]
        after = [i for i in idx if p.tests[lines[i].split('\t')[0]][1] >= mac]
        at = (after[-1] + 1) if after else (idx[0] if idx else len(lines))
        lines.insert(at, '%s\t%s\t%d' % (name, best, mac))
        members[best].append(name)
        print('%s: %s s on Linux, about %d s on macOS: part %s (about %.0f min now)'
              % (name, dict(zip(pairs[0::2], pairs[1::2]))[name], mac, best, estimate(p, best, members[best]) / 60),
              file=sys.stderr)
    text = '\n'.join(lines)
    if args.write:
        with open(args.file, 'w', encoding='utf-8') as f:
            f.write(text)
        print('written: %s' % args.file, file=sys.stderr)
    else:
        sys.stdout.write(text)
    return 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--file', default=DEFAULT_FILE, help='the parts file (default tools/mac/test-parts.txt)')
    ap.add_argument('--skips', default=DEFAULT_SKIPS, help='tests not run on macOS (default tools/mac/test-skips.txt)')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('parts-json')
    s = sub.add_parser('info'); s.add_argument('part'); s.add_argument('--github', action='store_true')
    s = sub.add_parser('check'); s.add_argument('all_tests')
    s = sub.add_parser('select'); s.add_argument('part'); s.add_argument('all_tests')
    s = sub.add_parser('costdata'); s.add_argument('part'); s.add_argument('out')
    s = sub.add_parser('summary')
    s.add_argument('--part', required=True); s.add_argument('--arch', default='')
    s.add_argument('--junit'); s.add_argument('--log'); s.add_argument('--planned')
    s.add_argument('--seconds', type=int); s.add_argument('--jobs', default='2')
    s.add_argument('--retry', type=int, default=1); s.add_argument('--rc', type=int, default=0)
    s.add_argument('--extra', action='append', help='label=file: the last line of the file goes into the table')
    s.add_argument('--retried-out', help='write the retried tests here (name<TAB>first result)')
    s = sub.add_parser('plan'); s.add_argument('junit', nargs='+'); s.add_argument('--write', action='store_true')
    s = sub.add_parser('add'); s.add_argument('pairs', nargs='+'); s.add_argument('--part')
    s.add_argument('--write', action='store_true')
    args = ap.parse_args(argv)
    try:
        return {'parts-json': cmd_parts_json, 'info': cmd_info, 'check': cmd_check, 'select': cmd_select,
                'costdata': cmd_costdata, 'summary': cmd_summary, 'plan': cmd_plan, 'add': cmd_add}[args.cmd](args)
    except (OSError, PartsError) as e:
        print('test-parts: %s' % e, file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
