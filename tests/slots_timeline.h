// SPDX-License-Identifier: GPL-3.0-or-later
// [rev-slots-615] The reviewer's measuring helper for several uploads under one limit: what each upload delivered in
// every bucket of a run, with events at given times (an upload joins, one leaves, the limit changes), and a summary
// line per run. The rows that use it are off unless MX_REV_SLOTS is set (each runs for 10 s and more).
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QEventLoop>
#include <QtCore/QList>
#include <QtCore/QStringList>
#include <QtCore/QTimer>

#include <climits>
#include <ctime>
#include <functional>
#include <utility>

namespace slotsrev {

inline bool enabled() { return qEnvironmentVariableIsSet("MX_REV_SLOTS"); }

struct Timeline {
    int bucketMs = 50;
    QList<QList<qint64>> b;   // per upload, per bucket; -1: the upload did not exist yet
    QList<int> endBucket;     // the bucket an upload was ended in (INT_MAX: ran to the end)
    double secs = 0, cpu = 0;
    qint64 asks = 0;
    int bucketNow() const { return b.isEmpty() ? 0 : int(b[0].size()); }
    void markEnded(int i)
    {
        while (endBucket.size() <= i) endBucket << INT_MAX;
        endBucket[i] = bucketNow();
    }
    int endOf(int i) const { return i < endBucket.size() ? endBucket[i] : INT_MAX; }
};

// runs the event loop for totalMs; every bucketMs reads got(i) for every i < count(); each event runs once its time came
inline void run(Timeline &tl, int totalMs, int bucketMs, const std::function<int()> &count, const std::function<qint64(int)> &got,
                const std::function<qint64()> &asks, QList<std::pair<int, std::function<void()>>> events = {})
{
    tl.bucketMs = bucketMs;
    QList<qint64> last;
    for (int i = 0; i < count(); ++i) { tl.b << QList<qint64>(); last << got(i); }
    QEventLoop loop;
    QTimer step;
    step.setTimerType(Qt::PreciseTimer);
    QElapsedTimer t;
    int ev = 0;
    QObject::connect(&step, &QTimer::timeout, &loop, [&] {
        const int n = count();
        for (int i = 0; i < n; ++i) {
            if (i >= tl.b.size()) { tl.b << QList<qint64>(tl.b.isEmpty() ? 0 : tl.b[0].size(), -1); last << 0; }
            const qint64 g = got(i);
            tl.b[i] << g - last[i];
            last[i] = g;
        }
        while (ev < events.size() && t.elapsed() >= events[ev].first) events[ev++].second();
    });
    QTimer::singleShot(totalMs, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    const qint64 a0 = asks();
    const std::clock_t c0 = std::clock();
    t.start();
    step.start(bucketMs);
    loop.exec();
    tl.secs = double(t.elapsed()) / 1000.0;
    tl.cpu = double(std::clock() - c0) / CLOCKS_PER_SEC;
    tl.asks = asks() - a0;
}

struct Summary {
    double total = 0;        // KiB/s, everything over the run
    double ratio = 0;        // smallest/largest average of the uploads that ran the whole time
    qint64 worstGapMs = 0;   // the longest time an upload delivered nothing (a joiner: after its first byte), before it ended
    QList<double> avg;       // KiB/s of each upload over the time it existed
    QList<qint64> gapMs;
};

inline Summary summarize(const Timeline &tl, int skipBuckets = 0)
{
    Summary s;
    qint64 all = 0;
    double lo = 1e18, hi = 0;
    for (int i = 0; i < tl.b.size(); ++i) {
        const QList<qint64> &b = tl.b[i];
        qint64 sum = 0, run = 0, gap = 0;
        int live = 0;
        bool started = !b.isEmpty() && b[0] >= 0, whole = true;   // there from the start: a gap from the start
        for (int k = 0; k < b.size() && k < tl.endOf(i); ++k) {
            if (b[k] < 0) { whole = false; continue; }
            ++live;
            sum += b[k];
            if (k < skipBuckets) continue;
            if (b[k] > 0) started = true;
            if (!started) continue;
            run = b[k] > 0 ? 0 : run + tl.bucketMs;
            gap = qMax(gap, run);
        }
        if (tl.endOf(i) != INT_MAX) whole = false;
        all += sum;
        const double avg = live ? double(sum) / 1024.0 / (live * tl.bucketMs / 1000.0) : 0.0;
        s.avg << avg;
        s.gapMs << gap;
        s.worstGapMs = qMax(s.worstGapMs, gap);
        if (whole) { lo = qMin(lo, avg); hi = qMax(hi, avg); }
    }
    s.total = double(all) / 1024.0 / tl.secs;
    s.ratio = hi > 0 ? lo / hi : 0.0;
    return s;
}

// one line per upload (KiB of each second, "-" before it existed or after it ended), then the summary
inline Summary print(const QString &what, const Timeline &tl, double limitBps, int skipBuckets = 0)
{
    const int per = qMax(1, 1000 / tl.bucketMs);
    const Summary s = summarize(tl, skipBuckets);
    for (int i = 0; i < tl.b.size(); ++i) {
        QStringList secs;
        for (int k = 0; k + per <= tl.b[i].size(); k += per) {
            qint64 n = 0;
            bool live = false;
            for (int j = 0; j < per; ++j)
                if (tl.b[i][k + j] >= 0 && k + j < tl.endOf(i)) { n += tl.b[i][k + j]; live = true; }
            secs << (live ? QString::number(double(n) / 1024, 'f', 0) : QStringLiteral("-"));
        }
        qInfo("  %s #%d KiB/s by second: %s (avg %.1f, longest gap %lld ms)", qPrintable(what), i + 1,
              qPrintable(secs.join(QLatin1Char(' '))), s.avg[i], s.gapMs[i]);
    }
    QStringList each;
    for (double a : s.avg) each << QString::number(a, 'f', 1);
    qInfo("REV %s: each [%s] total %.1f KiB/s of %.0f (%.0f%%), smallest/largest %.2f, longest gap %lld ms, asks/s %.0f, cpu %.1f%%",
          qPrintable(what), qPrintable(each.join(QLatin1Char(' '))), s.total, limitBps / 1024, limitBps > 0 ? 100.0 * s.total * 1024 / limitBps : 0.0,
          s.ratio, s.worstGapMs, double(tl.asks) / tl.secs, 100.0 * tl.cpu / tl.secs);
    return s;
}

} // namespace slotsrev
