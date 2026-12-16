#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/wine-tests.py: runs the ctest entries of a Windows cross build under wine, N at a time, each with the
# arguments, ENVIRONMENT, TIMEOUT and WORKING_DIRECTORY of its CTestTestfile.cmake; one line per test in
# <outdir>/results.log ("<name>: rc=<code> <seconds>s <QTest totals>"), the QTest output in <outdir>/<name>.txt.
#
#   tools/wine-tests.py <build-dir> <outdir> <workers> <list-file | test names...>
#
# [small-611] Never two suites with windows at the same time on one desktop: they take each other's activation
# (a menu or a window of one suite loses the focus to a window of the other, and its test fails; seen in the
# win-604 runs). A suite of tests/ui (ctest name "ui_...", or its program under tests/ui) holds a lock for the
# X display it runs on ($DISPLAY) for as long as it runs, also against another copy of this runner on the same
# display; the other suites run beside it as before. The lock is a file in $TMPDIR (toolchain/tmp with env.sh).
#
# Environment: WRUN_EXTRA_<name>="args" (more arguments for one test), WRUN_EXE_<name>=<path> (another program
# for one test). MX_PORT_MAPPING=0 for every test (the port mapping never asks the real router).
# [small-611] Z: (the Linux root) has no volume identity under wine, and the program waits for a drive it cannot
# identify: the engine and BitTorrent tests keep their data on the prefix's C: (MX_ENGINE_TEST_DIR='C:\octomx-engine',
# MX_BT_TEST_DIR='C:/octomx-bt', forward slashes: the BitTorrent tests compare paths as given). The libraries come
# from WINEPATH (Qt's bin and llvm-mingw's x86_64-w64-mingw32/bin, as Z: paths).
import fcntl, glob, os, re, subprocess, sys, tempfile, threading, time


def read_tests(bdir):
    tests = {}
    for f in glob.glob(os.path.join(bdir, 'tests', '**', 'CTestTestfile.cmake'), recursive=True):
        txt = open(f, encoding='utf-8', errors='replace').read()
        for m in re.finditer(r'add_test\(\[=\[([^\]]*)\]=\] (.*?)\)\n', txt):
            args = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(2))
            tests[m.group(1)] = {'args': args, 'env': [], 'timeout': 1500, 'wd': None}
        for m in re.finditer(r'set_tests_properties\(\[=\[([^\]]*)\]=\] PROPERTIES (.*?)\)\n', txt):
            t = tests.get(m.group(1))
            if not t:
                continue
            p = m.group(2)
            e = re.search(r'ENVIRONMENT "([^"]*)"', p)
            if e:
                t['env'] = e.group(1).split(';')
            to = re.search(r'TIMEOUT "([^"]*)"', p)
            if to:
                t['timeout'] = int(float(to.group(1)))
            wd = re.search(r'WORKING_DIRECTORY "([^"]*)"', p)
            if wd:
                t['wd'] = wd.group(1)
            dis = re.search(r'DISABLED "([^"]*)"', p)
            if dis and dis.group(1).upper() in ('ON', 'TRUE', '1'):
                t['disabled'] = True
    return tests


def is_ui(name, t):
    exe = t['args'][0].replace('\\', '/') if t['args'] else ''
    return name.startswith('ui_') or '/tests/ui/' in exe


class DesktopLock:
    """One suite with windows at a time on this X display (a lock file, so it holds across runner processes)."""

    def __init__(self):
        disp = re.sub(r'[^A-Za-z0-9]', '_', os.environ.get('DISPLAY', 'none'))
        self.path = os.path.join(os.environ.get('TMPDIR') or tempfile.gettempdir(), f'octomx-wine-ui-{disp}.lock')
        self.inner = threading.Lock()   # flock is per open file: the threads of this runner wait here first

    def __enter__(self):
        self.inner.acquire()
        self.f = open(self.path, 'w')
        fcntl.flock(self.f, fcntl.LOCK_EX)
        return self

    def __exit__(self, *a):
        fcntl.flock(self.f, fcntl.LOCK_UN)
        self.f.close()
        self.inner.release()


def run_one(bdir, outdir, n, t, desktop):
    if t.get('disabled'):
        return f'{n}: DISABLED'
    env = dict(os.environ)
    env.pop('MX_OVERLAY_DISCOVERY', None)   # only where the ctest ENVIRONMENT sets it
    for kv in t['env']:
        k, _, v = kv.partition('=')
        env[k] = v
    env['MX_PORT_MAPPING'] = '0'
    args = list(t['args'])
    exe = os.environ.get('WRUN_EXE_' + n)
    if exe:
        args = [exe] + args[1:]
    out = os.path.join(outdir, n + '.txt')
    extra = os.environ.get('WRUN_EXTRA_' + n, '').split()
    # [small-611] -o only for QTest programs: the tools (mx_langshown, mx_langfit) take no -o, and mx_langshown's
    # parser answers an unknown option with a message box that nobody closes under wine (the test ran into its timeout)
    qtest = not os.path.basename(args[0].replace('\\', '/')).startswith('mx_')
    runner = ['wine']
    if os.path.basename(args[0]) == 'cmake':   # [small-611] a cmake -P script (engine_mxcli_no_marks): cmake runs here,
        qtest = False                          # each -DX=<program>.exe it gets is a script that starts it under wine
        runner = []
        for i, a in enumerate(args):
            m = re.match(r'-D(\w+)=(.*\.exe)$', a)
            if m:
                w = os.path.join(outdir, f'{n}-{m.group(1)}-wine.sh')
                with open(w, 'w') as f:
                    f.write(f'#!/bin/sh\nexec wine "{m.group(2)}" "$@"\n')
                os.chmod(w, 0o755)
                args[i] = f'-D{m.group(1)}={w}'
    cmd = ['timeout', '-k', '10', str(int(t['timeout'] * 2))] + runner + args + extra + (['-o', out + ',txt'] if qtest else [])
    waited = 0.0
    with open(os.path.join(outdir, n + '.stderr') if qtest else out, 'w') as se:
        if is_ui(n, t):
            w0 = time.time()
            with desktop:
                waited = time.time() - w0
                t0 = time.time()
                rc = subprocess.call(cmd, env=env, cwd=t['wd'] or bdir, stdout=se, stderr=subprocess.STDOUT)
        else:
            t0 = time.time()
            rc = subprocess.call(cmd, env=env, cwd=t['wd'] or bdir, stdout=se, stderr=subprocess.STDOUT)
    dt = time.time() - t0
    tot = ''
    try:
        for line in open(out, errors='replace'):
            if line.startswith('Totals:'):
                tot = line.strip()
    except OSError:
        tot = 'no output file'
    wait = f' (waited {waited:.0f}s for the desktop)' if waited >= 1 else ''
    return f'{n}: rc={rc} {dt:.1f}s {tot}{wait}'


def main():
    if len(sys.argv) < 5:
        sys.exit(__doc__ or 'usage: wine-tests.py <build-dir> <outdir> <workers> <list-file | names...>')
    bdir, outdir, workers = sys.argv[1], sys.argv[2], int(sys.argv[3])
    rest = sys.argv[4:]
    if len(rest) == 1 and os.path.isfile(rest[0]):
        names = [l.strip() for l in open(rest[0]) if l.strip() and not l.startswith('#')]
    else:
        names = rest
    os.makedirs(outdir, exist_ok=True)
    tests = read_tests(bdir)
    desktop = DesktopLock()
    lock = threading.Lock()

    def worker():
        while True:
            with lock:
                if not names:
                    return
                n = names.pop(0)
            t = tests.get(n)
            line = f'{n}: NOT FOUND' if not t else run_one(bdir, outdir, n, t, desktop)
            with lock:
                print(line, flush=True)
                with open(os.path.join(outdir, 'results.log'), 'a') as f:
                    f.write(line + '\n')

    ts = [threading.Thread(target=worker) for _ in range(max(1, workers))]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    with open(os.path.join(outdir, 'results.log'), 'a') as f:
        f.write('ALL DONE\n')


if __name__ == '__main__':
    main()
