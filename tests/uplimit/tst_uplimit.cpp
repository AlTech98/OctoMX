// SPDX-License-Identifier: GPL-3.0-or-later
// [limit-616] The one upload limit shared among the UPLOADS that want data, whatever their network. Uploads of eD2k,
// Gnutella, Soulseek, ed3k, the OctoMX network and BitTorrent at once under the core's CoreRateLimiter, each to a
// downloader of the test on 127.0.0.1 (tests/uplimit/fx_*.cpp). Measured in 250 ms steps from what each downloader
// received; checked with ratios only (a loaded machine, wine):
//   * every upload that can take its share gets about the same (smallest/largest), whatever its network;
//   * an upload that takes less (a slow reader) leaves the rest to the others at once;
//   * none goes without data for more than about a second while the others send;
//   * what the limiter let through (all networks) stays at the limit;
//   * an upload exempt from the limit (a LAN peer) takes nothing from the limited ones.
#include "uplimit_fixture.h"

#include "core/rate_limiter.h"
#include "mx/upload_slots.h"   // [rev-limit-616]
#include "../slots_timeline.h"

#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QScopeGuard>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtTest/QtTest>

#include <algorithm>
#include <functional>
#include <numeric>
#include <vector>

using namespace uplimit;

namespace {

// the core's limiter; 127.0.0.1 limited like the internet, the exempt address (fx: a LAN peer) exempt
struct Lim : mx::CoreRateLimiter {
    qint64 upAsks = 0;
    Lim() : mx::CoreRateLimiter(nullptr) { setLimitLan(true); }
    bool exempt(const QHostAddress &peer) const override { return peer.isEqual(exemptAddress(), QHostAddress::ConvertV4MappedToIPv4); }
    qint64 acquireFor(Dir d, mx::Net net, qint64 bytes) override
    {
        if (d == Up) ++upAsks;
        return mx::CoreRateLimiter::acquireFor(d, net, bytes);
    }
    // [limit-616] r2b the mutant of the starvation check (MX_UPLIMIT_MUTANT_STARVE): eD2k's uploads get nothing from
    // starveFromMs for 5 s (the row then has one eD2k upload)
    QElapsedTimer clock;
    qint64 starveFromMs = -1;
    qint64 acquireFlow(Dir d, mx::Net net, const void *flow, qint64 bytes) override
    {
        if (d == Up && net == mx::Net::ED2K && starveFromMs >= 0 && clock.elapsed() >= starveFromMs && clock.elapsed() < starveFromMs + 5000)
            return 0;
        return mx::CoreRateLimiter::acquireFlow(d, net, flow, bytes);
    }
};

enum Kind { Ed2k, Gnut, Slsk, Ed3k, Ovl, Bt1, Bt2 };
struct Want {
    Kind kind;
    int count;
    DownOpts opts = {};
};

std::unique_ptr<Side> make(Kind k)
{
    switch (k) {
    case Ed2k: return makeEd2k();
    case Gnut: return makeGnutella();
    case Slsk: return makeSoulseek();
    case Ed3k: return makeEd3k();
    case Ovl: return makeOverlay();
    case Bt1: return makeBt(1);
    case Bt2: return makeBt(2);
    }
    return {};
}

struct Up {
    QString label;
    Down *d = nullptr;
    DownOpts opts;
    bool coarse = false;   // BitTorrent: its downloader reports once a second
    int unit = 0;          // [limit-616] r2b bytes it moves at once: a 16 KiB block (BitTorrent), a 10 KiB packet (eD2k)
    bool bt = false;
};

struct Result {
    QList<double> avg;        // KiB/s each
    double ratio = 0;         // smallest/largest of the uploads that can take an even share
    double total = 0;         // KiB/s the limiter let through (all networks), over the limit
    double payload = 0;       // KiB/s of file data the limited downloaders received, over the limit
    qint64 starvedMs = 0;     // the longest an upload got under a tenth of an even share, while the others sent
    QStringList net;          // each upload's network
    QMap<QString, double> netAvg;     // KiB/s of each network's limited uploads
    QMap<QString, double> netRatio;   // smallest/largest inside each network
    double limitKbs = 0;
    qint64 allowMs = 1250;    // [limit-616] r2b the longest gap an upload may have (TstUplimit::starveAllowance)
    QString text;
};

} // namespace

class TstUplimit : public QObject {
    Q_OBJECT

    // the uploads of `wants` under one limit of `kbs`: started, warmed up, then measured for `ms`
    Result measure(const QString &what, int kbs, const QList<Want> &wants, int ms = 10000, int settleMs = 3000)
    {
        Result r;
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        QTimer tick;   // the BandwidthService's 1 Hz tick
        connect(&tick, &QTimer::timeout, &lim, &mx::CoreRateLimiter::tick);
        tick.start(1000);
        std::vector<std::unique_ptr<Side>> sides;
        QList<Up> ups;
        QHash<Kind, Side *> byKind;
        for (const Want &w : wants) {
            Side *s = byKind.value(w.kind);
            if (!s) {
                sides.push_back(make(w.kind));
                s = sides.back().get();
                int nSlots = 0;
                for (const Want &x : wants) nSlots += x.kind == w.kind ? x.count : 0;
                if (!s->start(&lim, root.path() + QStringLiteral("/%1").arg(int(w.kind)), qMax(4, nSlots))) {
                    r.text = QStringLiteral("%1 did not start").arg(QString::fromLatin1(s->name()));
                    return r;
                }
                byKind.insert(w.kind, s);
            }
        }
        // a download limit kept busy by downloads (greedy asks of the given network, as its downloads ask)
        const int downKbs = qEnvironmentVariableIntValue("MX_UPLIMIT_DOWN_KBS");
        lim.setLimits(downKbs * 1024, kbs * 1024);
        QTimer greedy;
        if (downKbs > 0 && qEnvironmentVariableIsSet("MX_UPLIMIT_DOWN_NET")) {
            const mx::Net dn = mx::Net(qEnvironmentVariableIntValue("MX_UPLIMIT_DOWN_NET"));
            connect(&greedy, &QTimer::timeout, &lim, [&lim, dn] {
                const qint64 n = lim.acquireFor(mx::RateLimiter::Down, dn, 64 * 1024);
                if (n > 0) lim.accountTraffic(mx::RateLimiter::Down, dn, n, n);
            });
            greedy.start(5);
        }
        for (const Want &w : wants) {
            Side *s = byKind.value(w.kind);
            for (int i = 0; i < w.count; ++i) {
                Up u;
                u.d = s->add(w.opts);
                if (!u.d) {
                    r.text = QStringLiteral("a %1 download did not start").arg(QString::fromLatin1(s->name()));
                    return r;
                }
                u.opts = w.opts;
                u.coarse = w.kind == Bt1 || w.kind == Bt2 || w.opts.external;   // reported once a second
                u.bt = w.kind == Bt1 || w.kind == Bt2;
                u.unit = u.bt ? 16384 : w.kind == Ed2k ? 10240 : 0;
                u.label = QString::fromLatin1(s->name()) + (w.kind == Bt2 ? QStringLiteral(" t%1").arg(w.opts.torrent + 1) : QString())
                          + (w.opts.slowBps ? QStringLiteral(" slow") : QString()) + (w.opts.exempt ? QStringLiteral(" LAN") : QString());
                ups << u;
                r.net << QString::fromLatin1(s->name());
            }
        }
        if (!QTest::qWaitFor([&] { for (const Up &u : ups) if (u.d->got() <= 0) return false; return true; }, 40000)) {
            QStringList none;
            for (const Up &u : ups) if (u.d->got() <= 0) none << u.label;
            r.text = QStringLiteral("no data for %1").arg(none.join(QStringLiteral(", ")));
            return r;
        }
        QTest::qWait(settleMs);   // settled
        const qint64 charged0 = lim.chargedTotal(mx::RateLimiter::Up);
        QList<qint64> wire0;
        for (int n = 0; n <= int(mx::LastNet); ++n) wire0 << lim.total(mx::RateLimiter::Up, mx::Net(n));
        slotsrev::Timeline tl;
        if (qEnvironmentVariableIsSet("MX_UPLIMIT_MUTANT_STARVE")) {
            lim.clock.start();
            lim.starveFromMs = 3000;
        }
        slotsrev::run(tl, ms, 250, [&] { return int(ups.size()); }, [&](int i) { return ups[i].d->got(); }, [&] { return lim.upAsks; });
        const double limit = kbs * 1024.0;
        r.limitKbs = kbs;
        r.total = double(lim.chargedTotal(mx::RateLimiter::Up) - charged0) / tl.secs / limit;
        // an even share: the limit less what slow readers take, over the others
        int even = 0;
        double slowTake = 0;
        for (int i = 0; i < ups.size(); ++i) {
            const double a = double(std::accumulate(tl.b[i].begin(), tl.b[i].end(), qint64(0))) / tl.secs;
            r.avg << a / 1024;
            if (ups[i].opts.exempt) continue;
            if (ups[i].opts.slowBps) slowTake += a;
            else ++even;
        }
        const double share = even ? (limit - slowTake) / even : 0;
        r.allowMs = starveAllowance(ups, share, limit);
        double lo = 1e18, hi = 0, pay = 0;
        for (int i = 0; i < ups.size(); ++i) {
            if (ups[i].opts.exempt) continue;
            pay += r.avg[i] * 1024;
            if (ups[i].opts.slowBps) continue;
            lo = qMin(lo, r.avg[i]);
            hi = qMax(hi, r.avg[i]);
            // starved: under a tenth of an even share in a step, step after step (one second for a BitTorrent
            // downloader, which reports once a second)
            const int per = ups[i].coarse ? 4 : 1;
            qint64 run = 0;
            for (qsizetype k = 0; k + per <= tl.b[i].size(); k += per) {
                qint64 n = 0;
                for (int j = 0; j < per; ++j) n += tl.b[i][k + j];
                run = double(n) >= share * 0.25 * per / 10 ? 0 : run + 250 * per;
                r.starvedMs = qMax(r.starvedMs, ups[i].coarse ? qMax<qint64>(0, run - 1000) : run);
            }
        }
        r.ratio = hi > 0 ? lo / hi : 0;
        r.payload = pay / limit;
        QMap<QString, std::pair<double, double>> span;   // smallest, largest inside a network
        for (int i = 0; i < ups.size(); ++i) {
            if (ups[i].opts.exempt) continue;
            r.netAvg[r.net[i]] += r.avg[i];
            if (ups[i].opts.slowBps) continue;
            auto it = span.find(r.net[i]);
            if (it == span.end()) span.insert(r.net[i], {r.avg[i], r.avg[i]});
            else *it = {qMin(it->first, r.avg[i]), qMax(it->second, r.avg[i])};
        }
        for (auto it = span.cbegin(); it != span.cend(); ++it) r.netRatio[it.key()] = it->second > 0 ? it->first / it->second : 0;
        QStringList each;
        for (int i = 0; i < ups.size(); ++i) {
            QStringList secs;
            for (qsizetype k = 0; k + 4 <= tl.b[i].size(); k += 4)
                secs << QString::number(double(tl.b[i][k] + tl.b[i][k + 1] + tl.b[i][k + 2] + tl.b[i][k + 3]) / 1024, 'f', 0);
            qInfo("  %s at %d KiB/s, %s #%d KiB per second: %s (avg %.1f)", qPrintable(what), kbs, qPrintable(ups[i].label), i + 1,
                  qPrintable(secs.join(QLatin1Char(' '))), r.avg[i]);
            each << QStringLiteral("%1 %2").arg(ups[i].label).arg(r.avg[i], 0, 'f', 1);
        }
        QStringList nets, wire;
        for (int n = 0; n <= int(mx::LastNet); ++n)
            if (const qint64 w = lim.total(mx::RateLimiter::Up, mx::Net(n)) - wire0[n]; w > 0)
                wire << QStringLiteral("%1 %2").arg(mx::netName(mx::Net(n))).arg(double(w) / 1024 / tl.secs, 0, 'f', 1);
        for (auto it = r.netAvg.cbegin(); it != r.netAvg.cend(); ++it)
            nets << QStringLiteral("%1 %2 (inside %3)").arg(it.key()).arg(it.value(), 0, 'f', 1).arg(r.netRatio.value(it.key()), 0, 'f', 2);
        // by network, second by second
        for (auto it = r.netAvg.cbegin(); it != r.netAvg.cend(); ++it) {
            QStringList secs;
            for (qsizetype k = 0; k + 4 <= tl.b[0].size(); k += 4) {
                qint64 n = 0;
                for (int i = 0; i < ups.size(); ++i)
                    if (r.net[i] == it.key() && !ups[i].opts.exempt) n += tl.b[i][k] + tl.b[i][k + 1] + tl.b[i][k + 2] + tl.b[i][k + 3];
                secs << QString::number(double(n) / 1024, 'f', 0);
            }
            qInfo("  %s at %d KiB/s, network %s KiB per second: %s", qPrintable(what), kbs, qPrintable(it.key()), qPrintable(secs.join(QLatin1Char(' '))));
        }
        r.text = QStringLiteral("%1 at %2 KiB/s: [%3], by network [%10], wire by network [%11], even share %4 KiB/s, smallest/largest %5, limiter let through %6 % of the limit, "
                                "file data %7 %, longest starved %8 ms, asks/s %9")
                     .arg(what).arg(kbs).arg(each.join(QStringLiteral(", "))).arg(share / 1024, 0, 'f', 1).arg(r.ratio, 0, 'f', 2)
                     .arg(r.total * 100, 0, 'f', 1).arg(r.payload * 100, 0, 'f', 1).arg(r.starvedMs).arg(double(tl.asks) / tl.secs, 0, 'f', 0).arg(nets.join(QStringLiteral(", ")), wire.join(QStringLiteral(", ")));
        qInfo("UPLIMIT %s", qPrintable(r.text));
        return r;
    }

    // [limit-616] r2b the longest gap an upload may honestly have, from the row's own numbers (it replaces the per-row
    // constants: 1250 ms, 2250 for BitTorrent at 64 KiB/s). At its even share b (bytes/s) an upload that moves u bytes
    // at once (a 16 KiB BitTorrent block, a 10 KiB eD2k packet; the others take any number of bytes) can have data
    // only every u/b s. BitTorrent below 64 KiB/s under a limit of 64 KiB/s or more is handed whole blocks for 2 s turns
    // (CoreRateLimiter::handedBt): its block may come at the start of one turn and at the end of the next one, or a turn
    // that pays back hands it none, 2 s more. The limiter gives a flow
    // its part after a refusal (300 ms, kHungryMs) at the next share computation (100 ms, kSliceMs): 0.4 s more. Plus
    // one measuring step (250 ms; a BitTorrent downloader's 1 s reports are already taken off in measure()).
    // E.g. 2 torrents x 2 peers + 1 eD2k + 1 Soulseek at 64 KiB/s: b = 10.7 KiB/s, 16/10.7 + 2 + 0.4 + 0.25 = 4.15 s
    static qint64 starveAllowance(const QList<Up> &ups, double share, double limit)
    {
        if (share <= 0) return 1250;
        double btBudget = 0, gap = 0;
        for (const Up &u : ups)
            if (u.bt && !u.opts.exempt) btBudget += share;
        for (const Up &u : ups) {
            if (u.opts.exempt || u.opts.slowBps) continue;
            double g = double(u.unit) / share;
            if (u.bt && btBudget < 8 * 16384.0 / 2.0 && limit >= 8 * 16384.0 / 2.0) g += 2.0;
            gap = qMax(gap, g);
        }
        return qint64((gap + 0.4 + 0.25) * 1000.0 + 0.5);
    }

    static QStringList judge(const Result &r, double minRatio = 0.6, double minTotal = 0.93)
    {
        const qint64 maxStarvedMs = r.allowMs;
        QStringList bad;
        if (r.avg.isEmpty()) return {r.text};
        // [limit-616] r2 the margins, for the table of runs (tools: grep JUDGE)
        qInfo("JUDGE ratio %.2f >= %.2f, starved %lld <= %lld ms, total %.3f in %.2f..1.04", r.ratio, minRatio, r.starvedMs, maxStarvedMs,
              r.total, minTotal);
        if (r.ratio < minRatio) bad << QStringLiteral("uneven shares (smallest/largest %1)").arg(r.ratio, 0, 'f', 2);
        if (r.starvedMs > maxStarvedMs) bad << QStringLiteral("an upload starved for %1 ms").arg(r.starvedMs);
        if (r.total < minTotal || r.total > 1.04) bad << QStringLiteral("the limiter let through %1 % of the limit").arg(r.total * 100, 0, 'f', 1);
        return bad;
    }

private slots:
    void initTestCase() { mx::registerMetaTypes(); }

    // [limit-616] uploads to real aMule daemons (tests/uplimit/amule-run.sh starts them in a private network and gives
    // them this uploader as a source): MX_UPLIMIT_AMULE = how many, MX_UPLIMIT_BT = BitTorrent leechers beside them
    void realClients()
    {
        const int n = qEnvironmentVariableIntValue("MX_UPLIMIT_AMULE");
        if (n <= 0) QSKIP("MX_UPLIMIT_AMULE");
        const int bt = qEnvironmentVariableIntValue("MX_UPLIMIT_BT");
        QList<Want> wants;
        if (bt > 0) wants << Want{Bt1, bt};
        wants << Want{Ed2k, n, DownOpts{0, false, 0, true}};
        const int ms = qEnvironmentVariableIntValue("MX_UPLIMIT_MS") > 0 ? qEnvironmentVariableIntValue("MX_UPLIMIT_MS") : 60000;
        const int kbs = qEnvironmentVariableIntValue("MX_UPLIMIT_KBS") > 0 ? qEnvironmentVariableIntValue("MX_UPLIMIT_KBS") : 300;
        const Result r = measure(QStringLiteral("%1 aMule + %2 BitTorrent").arg(n).arg(bt), kbs, wants, ms);
        const QStringList bad = judge(r, 0.8);   // [limit-616] B: each upload about the same
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; ")) + QStringLiteral(" | ") + r.text));
    }

    // [limit-616] part A, the #69 report on 6.15: two BitTorrent peers of one torrent and three uploads of another
    // network at 300 KiB/s. eD2k got about 10 KiB/s of 300 beside BitTorrent, one upload at a time
    void btBeside_data()
    {
        QTest::addColumn<int>("other");
        QTest::addColumn<int>("count");
        QTest::addRow("eD2k") << int(Ed2k) << 3;
        QTest::addRow("Gnutella") << int(Gnut) << 3;
        QTest::addRow("Soulseek") << int(Slsk) << 3;
        QTest::addRow("ed3k") << int(Ed3k) << 3;
        QTest::addRow("OctoMX network") << int(Ovl) << 1;
    }
    void btBeside()
    {
        QFETCH(int, other);
        QFETCH(int, count);
        const int ms = qEnvironmentVariableIntValue("MX_UPLIMIT_MS") > 0 ? qEnvironmentVariableIntValue("MX_UPLIMIT_MS") : 15000;
        const Result r = measure(QStringLiteral("2 BitTorrent peers + %1 %2").arg(count).arg(QString::fromLatin1(QTest::currentDataTag())), 300,
                                 {{Bt1, 2}, {Kind(other), count, DownOpts{qEnvironmentVariableIntValue("MX_UPLIMIT_OTHER_SLOW"), false, 0}}}, ms);
        // [limit-616] B: each upload about the same (6.15: each network half). r2 at 0.7 as every row with BitTorrent:
        // libtorrent spreads its budget over its peers by its own rules (0.79 seen beside one OctoMX network upload)
        const QStringList bad = judge(r, 0.7);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; ")) + QStringLiteral(" | ") + r.text));
    }

    // A: mixed networks, every upload hungry
    void mixedShares_data()
    {
        QTest::addColumn<int>("which");
        QTest::addColumn<int>("kbs");
        const char *names[] = {"1 Gnutella + 3 eD2k", "1 BitTorrent + 3 eD2k", "2 torrents x 2 peers + 1 eD2k + 1 Soulseek",
                               "1 ed3k + 1 OctoMX network + 4 eD2k"};
        for (int w = 0; w < 4; ++w)
            for (int kbs : {64, 300, 1024}) QTest::addRow("%s at %d", names[w], kbs) << w << kbs;
    }
    void mixedShares()
    {
        QFETCH(int, which);
        QFETCH(int, kbs);
        QList<Want> wants;
        switch (which) {
        case 0: wants = {{Gnut, 1}, {Ed2k, 3}}; break;
        case 1: wants = {{Bt1, 1}, {Ed2k, 3}}; break;
        case 2: wants = {{Bt2, 2, DownOpts{0, false, 0}}, {Bt2, 2, DownOpts{0, false, 1}}, {Ed2k, 1}, {Slsk, 1}}; break;
        case 3: wants = {{Ed3k, 1}, {Ovl, 1}, {Ed2k, 4}}; break;
        }
        // [limit-616] r2 a BitTorrent row at 64 KiB/s is measured for 30 s: a peer moves a 16 KiB block every second or two
        const bool bt = which == 1 || which == 2, slowBt = bt && kbs == 64;
        const Result r = measure(QString::fromLatin1(QTest::currentDataTag()).section(QStringLiteral(" at "), 0, 0), kbs, wants, slowBt ? 30000 : 10000);
        // [limit-616] B: every upload about the same, whatever its network (6.15 shared the limit among the networks:
        // 0.23 to 0.38). With BitTorrent libtorrent spreads its budget over its peers by its own rules (0.72 to 0.77
        // between them at 1024 KiB/s), and at 64 KiB/s a peer's part (10 to 16 KiB/s) is about one 16 KiB block a
        // second, which libtorrent does not keep up (0.48 to 0.71, four peers move 88 to 92 % of their budget; 6.15:
        // 0.28 and 0.38, 88 %)
        const QStringList bad = judge(r, !bt ? 0.8 : slowBt ? 0.45 : 0.7, slowBt ? 0.85 : 0.93);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; ")) + QStringLiteral(" | ") + r.text));
    }

    // [limit-616] r2b a real case of 6.15 (numbers only): 2 torrents with 8 peers that take data and ONE eD2k upload
    // under one limit of about 480 KiB/s. 6.15 shared the limit among the NETWORKS: the eD2k upload 240 KB/s, each peer
    // about 37 (two slower peers at 6.5 and 2.9). Now every upload about limit/9, and with two peers that read only 6
    // and 3 KiB/s the rest goes to the others evenly
    void twoTorrentsOneEd2k_data()
    {
        QTest::addColumn<bool>("slowPeers");
        QTest::addRow("2 torrents x 4 peers + 1 eD2k at 480") << false;
        QTest::addRow("2 torrents x 4 peers + 1 eD2k at 480, two peers read 6 and 3 KiB/s") << true;
    }
    void twoTorrentsOneEd2k()
    {
        QFETCH(bool, slowPeers);
        QList<Want> wants;
        if (!slowPeers)
            wants = {{Bt2, 4, DownOpts{0, false, 0}}, {Bt2, 4, DownOpts{0, false, 1}}, {Ed2k, 1}};
        else
            wants = {{Bt2, 3, DownOpts{0, false, 0}}, {Bt2, 1, DownOpts{6 * 1024, false, 0}}, {Bt2, 3, DownOpts{0, false, 1}},
                     {Bt2, 1, DownOpts{3 * 1024, false, 1}}, {Ed2k, 1}};
        // settled for 10 s: 8 peers that start move up to 1.5 x their budget for a few seconds (libtorrent; at once, its
        // budget is still the whole limit), and what they moved is charged; the bucket is in debt up to 370 KiB and the
        // eD2k upload, started last, moves about 5 KiB/s until that is paid (7.5 s after its start). Known for 6.17 with
        // the charge of BitTorrent beyond its budget; the shares are measured after it
        const Result r = measure(QString::fromLatin1(QTest::currentDataTag()).section(QStringLiteral(" at "), 0, 0), 480, wants, 15000, 10000);
        const QStringList bad = judge(r, 0.7, 0.93);   // as the BitTorrent rows of mixedShares at 300 KiB/s
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; ")) + QStringLiteral(" | ") + r.text));
    }

    // a slow reader (at most 20 KiB/s) among hungry uploads: it gets what it reads, the others the rest, at once
    void slowReader_data()
    {
        QTest::addColumn<int>("kbs");
        for (int kbs : {64, 300, 1024}) QTest::addRow("at %d", kbs) << kbs;
    }
    void slowReader()
    {
        QFETCH(int, kbs);
        const Result r = measure(QStringLiteral("1 slow eD2k + 2 eD2k + 1 Gnutella"), kbs,
                                 {{Ed2k, 1, DownOpts{20 * 1024, false, 0}}, {Ed2k, 2}, {Gnut, 1}});
        QStringList bad = judge(r, 0.8);   // [limit-616] among the three that can take more
        if (!r.avg.isEmpty() && r.avg[0] > 24) bad << QStringLiteral("the slow reader is counted for more than it reads");
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; ")) + QStringLiteral(" | ") + r.text));
    }

    // an upload exempt from the limit (a LAN peer, as fast as it reads) beside limited Gnutella uploads: they keep
    // the whole limit
    void lanExempt_data()
    {
        QTest::addColumn<int>("exemptKind");
        QTest::addRow("exempt eD2k") << int(Ed2k);
        QTest::addRow("exempt Gnutella") << int(Gnut);
    }
    void lanExempt()
    {
        QFETCH(int, exemptKind);
        const int kbs = 300;
        const Result r = measure(QStringLiteral("1 LAN %1 + 3 Gnutella").arg(exemptKind == Ed2k ? QStringLiteral("eD2k") : QStringLiteral("Gnutella")), kbs,
                                 {{Kind(exemptKind), 1, DownOpts{0, true, 0}}, {Gnut, 3}});
        QStringList bad = judge(r);
        if (!r.avg.isEmpty() && r.payload < 0.9) bad << QStringLiteral("the limited uploads got %1 % of the limit").arg(r.payload * 100, 0, 'f', 1);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; ")) + QStringLiteral(" | ") + r.text));
    }

    // [limit-616] part C: under an upload limit a new eD2k slot only while every running upload keeps its minimum
    // (Ed2kCore::minSlotBps: 5 KiB/s or a twentieth of the limit, two slots whatever the limit); a lower limit cuts
    // no slot that runs. 15 eD2k downloads, 20 slots, 64 KiB/s: 12 run (6.15: all 15, at about 4 KiB/s each)
    void slotMinimum()
    {
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        QTimer tick;
        connect(&tick, &QTimer::timeout, &lim, &mx::CoreRateLimiter::tick);
        tick.start(1000);
        lim.setLimits(0, 64 * 1024);
        std::unique_ptr<Side> side = make(Ed2k);
        QVERIFY(side->start(&lim, root.path(), 20));
        QList<Down *> downs;
        for (int i = 0; i < 15; ++i) {
            downs << side->add(DownOpts{});
            QVERIFY(downs.back());
        }
        auto running = [&downs] {   // the downloads that got data in the last 6 s (a 10 KiB packet each 2 s at 64 KiB/s)
            QList<qint64> before;
            for (Down *d : downs) before << d->got();
            QTest::qWait(6000);
            int n = 0;
            for (int i = 0; i < downs.size(); ++i) n += downs[i]->got() > before[i] ? 1 : 0;
            return n;
        };
        auto started = [&downs] {
            int n = 0;
            for (Down *d : downs) n += d->got() > 0 ? 1 : 0;
            return n;
        };
        QTest::qWait(15000);
        const int at64 = running();
        QCOMPARE(at64, 12);
        QCOMPARE(started(), 12);
        lim.setLimits(0, 32 * 1024);   // the minimum allows 6 now: the 12 that run go on, no new one starts
        QTest::qWait(8000);
        QCOMPARE(running(), 12);
        QCOMPARE(started(), 12);
    }


    // [rev-limit-616] the shared slot pool beside the minimum rate per eD2k slot. At 10 KiB/s eD2k runs 2 uploads
    // (Ed2kCore::rateAllowsSlot) yet still tells the pool that 3 clients wait (UploadManager::reportWaiting does not
    // ask the minimum): the pool then holds a free slot for eD2k, which never takes it, and a Gnutella upload waits
    // the whole grace (connection timeout + 10 s = 35 s by default), again at every free slot after the next acquire
    // [limit-616] r2 a normal row: what eD2k tells the pool now is what UploadManager::reportWaiting says while the
    // minimum allows no new slot (none); poolNotHeldForEd2k below has the plugins themselves
    void revPoolHeldForEd2k()
    {
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        std::unique_ptr<Side> g = make(Gnut);
        QVERIFY(g->start(&lim, root.path(), 4));
        g->settings()->setValue(QStringLiteral("transfers/maxUploads"), 6);
        mx::UploadSlots pool(g->settings());
        QCOMPARE(pool.total(), 6);
        // eD2k as UploadManager reports it: 2 running (the most the minimum allows at 10 KiB/s), 3 clients waiting
        QVERIFY(pool.acquire(mx::Net::ED2K, QStringLiteral("e1")));
        QVERIFY(pool.acquire(mx::Net::ED2K, QStringLiteral("e2")));
        pool.setWaiting(mx::Net::ED2K, 0, 25000 + 10000);   // [limit-616] r2 3 clients queued, none reported
        for (int i = 0; i < 3; ++i) QVERIFY(pool.acquire(mx::Net::Gnutella, QStringLiteral("g%1").arg(i)));
        qInfo("REV pool: %d of %d used, Gnutella may start %d, eD2k may start %d (eD2k's minimum allows none at 10 KiB/s)", pool.used(),
              pool.total(), pool.available(mx::Net::Gnutella), pool.available(mx::Net::ED2K));
        QVERIFY2(pool.available(mx::Net::Gnutella) > 0, "a free slot is held for eD2k, which may not take it");
    }

    // [limit-616] r2 the same with the plugins: at 10 KiB/s eD2k runs 2 uploads and 3 clients wait; Gnutella runs 3 in
    // the shared pool of 6. A 4th Gnutella download takes the free slot at once (r1: it waited 35 s, the slot held
    // for eD2k, which may not take it)
    void poolNotHeldForEd2k()
    {
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        QTimer tick;
        connect(&tick, &QTimer::timeout, &lim, &mx::CoreRateLimiter::tick);
        tick.start(1000);
        lim.setLimits(0, 10 * 1024);
        std::unique_ptr<Side> g = make(Gnut), e = make(Ed2k);
        g->settings()->setValue(QStringLiteral("transfers/maxUploads"), 6);
        mx::UploadSlots pool(g->settings());
        g->pool = &pool;
        e->pool = &pool;
        QVERIFY(g->start(&lim, root.path() + QStringLiteral("/g"), 0));
        QVERIFY(e->start(&lim, root.path() + QStringLiteral("/e"), 0));
        QList<Down *> gd, ed;
        for (int i = 0; i < 3; ++i) QVERIFY(gd.emplace_back(g->add(DownOpts{})));
        QVERIFY(QTest::qWaitFor([&] { return pool.usedBy(mx::Net::Gnutella) == 3; }, 10000));
        for (int i = 0; i < 5; ++i) QVERIFY(ed.emplace_back(e->add(DownOpts{})));
        QVERIFY(QTest::qWaitFor([&] { return pool.usedBy(mx::Net::ED2K) == 2; }, 15000));
        QTest::qWait(3000);   // eD2k tells the pool about its queue once a second
        QCOMPARE(pool.usedBy(mx::Net::ED2K), 2);
        QElapsedTimer t;
        t.start();
        QVERIFY(gd.emplace_back(g->add(DownOpts{})));
        const bool took = QTest::qWaitFor([&] { return pool.usedBy(mx::Net::Gnutella) == 4; }, 10000);
        qInfo("POOL eD2k %d running, Gnutella %d running, the 4th Gnutella download %s after %lld ms", pool.usedBy(mx::Net::ED2K),
              pool.usedBy(mx::Net::Gnutella), took ? "started" : "still waits", qint64(t.elapsed()));
        const int ed2kRunning = pool.usedBy(mx::Net::ED2K);
        e.reset();   // before the pool they give their slots back to
        g.reset();
        QVERIFY2(took, "the free slot is held for eD2k, which may not take it");
        QCOMPARE(ed2kRunning, 2);
    }

    // [limit-616] r2 the eD2k minimum counts the uploads of the other networks that want more: (all of them + 1) x
    // minimum within the limit. 6 Gnutella uploads + 15 eD2k clients at 64 KiB/s: eD2k opens 6 (alone: 12), at least 2
    void slotMinimumBesideOthers()
    {
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        QTimer tick;
        connect(&tick, &QTimer::timeout, &lim, &mx::CoreRateLimiter::tick);
        tick.start(1000);
        lim.setLimits(0, 64 * 1024);
        std::unique_ptr<Side> g = make(Gnut), e = make(Ed2k);
        QVERIFY(g->start(&lim, root.path() + QStringLiteral("/g"), 8));
        QVERIFY(e->start(&lim, root.path() + QStringLiteral("/e"), 20));
        for (int i = 0; i < 6; ++i) QVERIFY(g->add(DownOpts{}));
        QTest::qWait(4000);   // the Gnutella uploads want more than the limit gives
        // [limit-616] r2b from a 300 ms window (kHungryMs): one of them may be between two refusals
        const int wanting = lim.wantingFlows(mx::RateLimiter::Up, mx::Net::ED2K);
        QVERIFY2(wanting >= 5 && wanting <= 6, qPrintable(QString::number(wanting)));
        QList<Down *> downs;
        for (int i = 0; i < 15; ++i) QVERIFY(downs.emplace_back(e->add(DownOpts{})));
        QTest::qWait(15000);
        int started = 0;
        for (Down *d : downs) started += d->got() > 0 ? 1 : 0;
        qInfo("SLOTS eD2k beside 6 Gnutella uploads at 64 KiB/s: %d started (alone 12), Gnutella uploads wanting more %d", started,
              lim.wantingFlows(mx::RateLimiter::Up, mx::Net::ED2K));
        QVERIFY2(started >= 2 && started <= 7, qPrintable(QStringLiteral("%1 eD2k uploads started").arg(started)));
    }

    // [limit-616] r2b libtorrent's two uploads beside one upload of the OctoMX network at 300 KiB/s, the limiter alone
    // (libtorrent as the plugin drives it: its budget polled every 200 ms, what it moved told every 100 ms, its 2 peers
    // reported). Its peers take at most `cap` KiB/s (0: all they get); with `flicker` one of them has no request
    // outstanding in every other report (libtorrent then counts 1: it made BitTorrent ONE part, 150 of 300 KiB/s).
    // Each upload gets its part, and what BitTorrent does not take goes to the other upload: the total stays at the limit
    void btHeldParts_data()
    {
        QTest::addColumn<int>("cap");
        QTest::addColumn<bool>("flicker");
        QTest::addRow("peers take all") << 0 << false;
        QTest::addRow("peers take all, one without a request now and then") << 0 << true;
        QTest::addRow("peers take 140 KiB/s") << 140 << false;
        QTest::addRow("peers take 40 KiB/s") << 40 << false;
    }
    void btHeldParts()
    {
        QFETCH(int, cap);
        QFETCH(bool, flicker);
        int reports = 0;
        Lim lim;
        const double limit = 300 * 1024.0;
        lim.setLimits(0, int(limit));
        QElapsedTimer t;
        t.start();
        int budget = lim.budgetBps(mx::RateLimiter::Up, mx::Net::BitTorrent);
        qint64 lastBt = 0, lastPoll = 0, bt = 0, other = 0, bt0 = 0, other0 = 0, charged0 = 0;
        int flowTag = 0;
        bool measuring = false;
        while (t.elapsed() < 14000) {
            const qint64 now = t.elapsed();
            if (!measuring && now >= 4000) {
                measuring = true;
                bt0 = bt;
                other0 = other;
                charged0 = lim.chargedTotal(mx::RateLimiter::Up);
            }
            if (now - lastBt >= 100) {
                const double rate = cap > 0 ? qMin(double(budget), cap * 1024.0) : double(budget);
                const qint64 n = qint64(rate * double(now - lastBt) / 1000.0);
                lim.accountTraffic(mx::RateLimiter::Up, mx::Net::BitTorrent, n, n);
                lim.reportFlows(mx::RateLimiter::Up, mx::Net::BitTorrent, flicker && ++reports % 2 ? 1 : 2);
                if (cap <= 0 || budget < cap * 1024) lim.reportWaiting(mx::RateLimiter::Up, mx::Net::BitTorrent, 65536);   // held by its budget
                bt += n;
                lastBt = now;
            }
            if (now - lastPoll >= 200) {
                budget = lim.budgetBps(mx::RateLimiter::Up, mx::Net::BitTorrent);
                lastPoll = now;
            }
            other += lim.acquireFlow(mx::RateLimiter::Up, mx::Net::Overlay, &flowTag, 16384);
            QThread::msleep(2);
        }
        const double secs = (t.elapsed() - 4000) / 1000.0;
        const double btKbs = double(bt - bt0) / secs / 1024, otherKbs = double(other - other0) / secs / 1024;
        const double total = double(lim.chargedTotal(mx::RateLimiter::Up) - charged0) / secs / limit;
        const double btWant = cap > 0 ? qMin(200.0, double(cap)) : 200.0;   // its part: 2 of 3 uploads, or what its peers take
        qInfo("HELD peers take %d KiB/s: BitTorrent %.1f KiB/s (each peer %.1f), OctoMX %.1f KiB/s, total %.1f %% of the limit", cap, btKbs, btKbs / 2,
              otherKbs, total * 100);
        QVERIFY2(btKbs >= 0.9 * btWant, qPrintable(QStringLiteral("BitTorrent %1 KiB/s").arg(btKbs, 0, 'f', 1)));
        QVERIFY2(otherKbs >= 0.85 * (300 - btWant), qPrintable(QStringLiteral("OctoMX %1 KiB/s").arg(otherKbs, 0, 'f', 1)));
        QVERIFY2(total >= 0.95 && total <= 1.04, qPrintable(QStringLiteral("total %1").arg(total, 0, 'f', 3)));
    }

    // [limit-616] r2b issue 69's picture in the log: ONE eD2k upload that moves next to nothing (its downloader reads
    // 200 B/s) beside Gnutella uploads at 64 KiB/s still writes its eD2k line, and the slots line says why eD2k runs
    // what it runs
    void ed2kLinesWhenStuck()
    {
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        QTimer tick;
        connect(&tick, &QTimer::timeout, &lim, &mx::CoreRateLimiter::tick);
        tick.start(1000);
        lim.setLimits(0, 64 * 1024);
        std::unique_ptr<Side> g = make(Gnut), e = make(Ed2k);
        QVERIFY(g->start(&lim, root.path() + QStringLiteral("/g"), 4));
        qputenv("MX_UPLIMIT_ED2K_LOG", "1");
        const bool started = e->start(&lim, root.path() + QStringLiteral("/e"), 4);
        qunsetenv("MX_UPLIMIT_ED2K_LOG");
        QVERIFY(started);
        static QStringList seen;
        static QtMessageHandler prev = nullptr;
        seen.clear();
        prev = qInstallMessageHandler([](QtMsgType t, const QMessageLogContext &c, const QString &m) {
            if (m.startsWith(QLatin1String("ED2KLOG "))) seen << m;
            prev(t, c, m);
        });
        const auto restore = qScopeGuard([] { qInstallMessageHandler(prev); });
        for (int i = 0; i < 2; ++i) QVERIFY(g->add(DownOpts{}));
        QVERIFY(e->add(DownOpts{200, false, 0}));
        // the downloader's and our socket buffers take what it does not read for a while
        const QRegularExpression stuck(QStringLiteral("^ED2KLOG \\d+ eD2k: uploads under the shared limit of 64 KiB/s in 10 s: #1 [0-9] KiB, [^;]*$"));
        const QRegularExpression slotsLine(QStringLiteral("^ED2KLOG \\d+ eD2k: slots under the limit of 64 KiB/s: 0 queued, 0 could start now; own slots 1 of 4 used; "
                                                      "minimum per slot 5 KiB/s, 1 running, [0-9] uploads of other networks wanting more, a new slot allowed$"));
        auto any = [&](const QRegularExpression &re) {
            return std::any_of(seen.cbegin(), seen.cend(), [&](const QString &m) { return re.match(m).hasMatch(); });
        };
        QTRY_VERIFY_WITH_TIMEOUT(any(stuck), 120000);
        QVERIFY(any(slotsLine));
        qInfo("STUCK %s", qPrintable(seen.filter(QStringLiteral("uploads under")).join(QStringLiteral(" | "))));
    }

    // [limit-616] r2 libtorrent's uploads in the shared limit: its peers with requests waiting, at most those it
    // unchoked (choked peers with allowed-fast requests are not uploads of the limit)
    void btUploadFlows()
    {
        QCOMPARE(uplimit::btUploadFlows(0, 4), 0);
        QCOMPARE(uplimit::btUploadFlows(3, 4), 3);
        QCOMPARE(uplimit::btUploadFlows(40, 4), 4);   // many peers join, each with allowed-fast requests
        QCOMPARE(uplimit::btUploadFlows(2, 0), 1);    // one waits: at least one
    }

    // ============================================================================================================
    // [rev-limit-616] The reviewer's rows (off unless MX_REV_LIMIT is set). Many flows at a tiny limit, the limit changed
    // and switched off and on while they run: what the limiter let through second by second against the limit in force,
    // uploads that got nothing for 10 s, and the CPU of the run.
    void revManyFlows_data()
    {
        QTest::addColumn<int>("gnut");
        QTest::addColumn<int>("slsk");
        QTest::addColumn<int>("kbs");
        QTest::newRow("30 Gnutella + 30 Soulseek at 5") << 30 << 30 << 5;
        QTest::newRow("30 Gnutella + 30 Soulseek at 1") << 30 << 30 << 1;
        QTest::newRow("30 Gnutella + 30 Soulseek at 300") << 30 << 30 << 300;
    }
    void revManyFlows()
    {
        if (!qEnvironmentVariableIsSet("MX_REV_LIMIT")) QSKIP("MX_REV_LIMIT");
        QFETCH(int, gnut);
        QFETCH(int, slsk);
        QFETCH(int, kbs);
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        QTimer tick;
        connect(&tick, &QTimer::timeout, &lim, &mx::CoreRateLimiter::tick);
        tick.start(1000);
        lim.setLimits(0, kbs * 1024);
        std::unique_ptr<Side> g = make(Gnut), s = make(Slsk);
        QVERIFY(g->start(&lim, root.path() + QStringLiteral("/g"), gnut));
        QVERIFY(s->start(&lim, root.path() + QStringLiteral("/s"), slsk));
        QList<Down *> downs;
        for (int i = 0; i < gnut; ++i) { downs << g->add(DownOpts{}); QVERIFY(downs.back()); }
        for (int i = 0; i < slsk; ++i) { downs << s->add(DownOpts{}); QVERIFY(downs.back()); }
        QTest::qWait(5000);
        // phases: the limit (0-10 s), off (10-10.3 s: 48 MiB files would be done in 2 s on loopback), the limit (10.3-20 s), a fifth of it
        // (20-30 s, at least 1 KiB/s)
        const int low = qMax(1, kbs / 5);
        QList<int> inForce;
        slotsrev::Timeline tl;
        const int n = int(downs.size());
        slotsrev::run(tl, 30000, 250, [n] { return n + 1; },
                      [&](int i) { return i < n ? downs[i]->got() : lim.chargedTotal(mx::RateLimiter::Up); }, [&] { return lim.upAsks; },
                      {{10000, [&] { lim.setLimits(0, 0); }}, {10300, [&] { lim.setLimits(0, kbs * 1024); }},
                       {20000, [&] { lim.setLimits(0, low * 1024); }}});
        QStringList perSec, over;
        for (qsizetype k = 0; k + 4 <= tl.b[n].size(); k += 4) {
            const qint64 c = tl.b[n][k] + tl.b[n][k + 1] + tl.b[n][k + 2] + tl.b[n][k + 3];
            const int sec = int(k / 4), lim_ = sec < 10 ? kbs : sec < 11 ? 0 : sec < 20 ? kbs : low;
            perSec << QString::number(double(c) / 1024, 'f', 1);
            if (lim_ > 0 && sec != 11 && sec != 20 && double(c) > 1.25 * lim_ * 1024 + 3000)
                over << QStringLiteral("s%1 %2 KiB of %3").arg(sec).arg(double(c) / 1024, 0, 'f', 1).arg(lim_);
        }
        // uploads with nothing in the last 10 s (at the low limit) and in 12-20 s (at the limit)
        int zeroLow = 0, zeroMid = 0;
        for (int i = 0; i < n; ++i) {
            qint64 a = 0, m = 0;
            for (qsizetype k = 80; k < tl.b[i].size(); ++k) a += tl.b[i][k];
            for (qsizetype k = 48; k < 80 && k < tl.b[i].size(); ++k) m += tl.b[i][k];
            zeroLow += a == 0 ? 1 : 0;
            zeroMid += m == 0 ? 1 : 0;
        }
        qint64 lo = LLONG_MAX, hi = 0;
        for (int i = 0; i < n; ++i) { lo = qMin(lo, downs[i]->got()); hi = qMax(hi, downs[i]->got()); }
        QStringList kib;
        for (int i = 0; i < n; ++i) kib << QString::number(downs[i]->got() / 1024);
        qInfo("REV manyFlows %s: received in all, smallest %lld, largest %lld bytes; KiB each (Gnutella first): %s", QTest::currentDataTag(), lo, hi,
              qPrintable(kib.join(QLatin1Char(' '))));
        qInfo("REV manyFlows %s: charged KiB by second %s; seconds over 1.25x+3000 B: [%s]; uploads with nothing in 12-20 s: %d of %d, "
              "in 20-30 s at %d KiB/s: %d; asks/s %.0f, cpu %.1f%%", QTest::currentDataTag(), qPrintable(perSec.join(QLatin1Char(' '))),
              qPrintable(over.join(QStringLiteral(", "))), zeroMid, n, low, zeroLow, double(tl.asks) / tl.secs, 100.0 * tl.cpu / tl.secs);
        QVERIFY2(over.isEmpty(), "the limiter let through more than the limit in a second");
    }

    // [rev2-limit-616] BitTorrent in whole blocks (CoreRateLimiter::handedBt) at small limits: one leecher beside
    // Gnutella uploads, BitTorrent's even share under 8 KiB/s (half a block a second). Does it get its share, or a
    // whole block every 2 s whatever its share?
    void rev2BtSmall_data()
    {
        QTest::addColumn<int>("gnut");
        QTest::addColumn<int>("kbs");
        QTest::newRow("1 BitTorrent + 3 Gnutella at 5") << 3 << 5;
        QTest::newRow("1 BitTorrent + 3 Gnutella at 10") << 3 << 10;
        QTest::newRow("1 BitTorrent + 3 Gnutella at 16") << 3 << 16;
        QTest::newRow("1 BitTorrent + 5 Gnutella at 32") << 5 << 32;
        QTest::newRow("1 BitTorrent + 9 Gnutella at 64") << 9 << 64;
    }
    void rev2BtSmall()
    {
        if (!qEnvironmentVariableIsSet("MX_REV_LIMIT")) QSKIP("MX_REV_LIMIT");
        QFETCH(int, gnut);
        QFETCH(int, kbs);
        const Result r = measure(QString::fromLatin1(QTest::currentDataTag()).section(QStringLiteral(" at "), 0, 0), kbs, {{Bt1, 1}, {Gnut, gnut}}, 30000);
        QVERIFY2(!r.avg.isEmpty(), qPrintable(r.text));
        double others = 0;
        for (int i = 1; i < r.avg.size(); ++i) others += r.avg[i];
        others /= double(r.avg.size() - 1);
        qInfo("REV2 btSmall %s: BitTorrent %.1f KiB/s, each Gnutella upload %.1f on average, even share %.1f", QTest::currentDataTag(), r.avg[0], others,
              double(kbs) / double(gnut + 1));
        QStringList bad = judge(r, 0.6, 0.85);   // [limit-616] r2b the starvation allowance from the row's numbers
        if (r.avg[0] > 1.5 * others) bad << QStringLiteral("BitTorrent %1 KiB/s against %2 for each other upload").arg(r.avg[0], 0, 'f', 1).arg(others, 0, 'f', 1);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; ")) + QStringLiteral(" | ") + r.text));
    }

    // [rev2-limit-616] the round 1 bound (no second above 1.25 x limit + 3000 B) with BitTorrent in the mix: 2 leechers
    // + 3 Gnutella uploads; a greedy flow of another network (ed3k, in the limiter only) from 10 to 15 s (BitTorrent's
    // budget drops, then jumps), half the limit from 20 to 25 s (the limit off and on is not measurable here: the 48 MiB
    // files are gone in 50 ms on 127.0.0.1). Per second: what
    // the limiter charged, the wire bytes of every network (BitTorrent's beyond its allowance are not charged), and the
    // file data the downloaders got
    void rev2BtTotal_data()
    {
        QTest::addColumn<int>("kbs");
        for (int kbs : {16, 32, 64}) QTest::addRow("2 BitTorrent + 3 Gnutella at %d", kbs) << kbs;
    }
    void rev2BtTotal()
    {
        if (!qEnvironmentVariableIsSet("MX_REV_LIMIT")) QSKIP("MX_REV_LIMIT");
        QFETCH(int, kbs);
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        QTimer tick;
        connect(&tick, &QTimer::timeout, &lim, &mx::CoreRateLimiter::tick);
        tick.start(1000);
        std::unique_ptr<Side> b = make(Bt1), g = make(Gnut);
        QVERIFY(b->start(&lim, root.path() + QStringLiteral("/b"), 4));
        QVERIFY(g->start(&lim, root.path() + QStringLiteral("/g"), 4));
        lim.setLimits(0, kbs * 1024);
        QList<Down *> downs;
        for (int i = 0; i < 2; ++i) { downs << b->add(DownOpts{}); QVERIFY(downs.back()); }
        for (int i = 0; i < 3; ++i) { downs << g->add(DownOpts{}); QVERIFY(downs.back()); }
        QVERIFY(QTest::qWaitFor([&] { for (Down *d : downs) if (d->got() <= 0) return false; return true; }, 40000));
        QTest::qWait(5000);
        // the greedy flow of another network
        qint64 greedyGot = 0;
        bool greedyOn = false;
        int greedyKey = 0;
        QTimer greedy;
        connect(&greedy, &QTimer::timeout, &lim, [&] {
            if (!greedyOn) return;
            const qint64 n = lim.acquireFlow(mx::RateLimiter::Up, mx::Net::Ed3k, &greedyKey, 16 * 1024);
            if (n > 0) { lim.accountTraffic(mx::RateLimiter::Up, mx::Net::Ed3k, n, n); greedyGot += n; }
        });
        greedy.start(10);
        auto wire = [&] {
            qint64 w = 0;
            for (int n = 0; n <= int(mx::LastNet); ++n) w += lim.total(mx::RateLimiter::Up, mx::Net(n));
            return w;
        };
        const int half = qMax(1, kbs / 2);
        const int n = int(downs.size());
        // series: 0..n-1 the downloads, n charged, n+1 wire of all networks, n+2 BitTorrent's wire, n+3 the greedy flow
        slotsrev::Timeline tl;
        slotsrev::run(tl, 30000, 250, [n] { return n + 4; },
                      [&](int i) {
                          return i < n ? downs[i]->got() : i == n ? lim.chargedTotal(mx::RateLimiter::Up) : i == n + 1 ? wire()
                               : i == n + 2 ? lim.total(mx::RateLimiter::Up, mx::Net::BitTorrent) : greedyGot;
                      },
                      [&] { return lim.upAsks; },
                      {{10000, [&] { greedyOn = true; }}, {15000, [&] { greedyOn = false; }}, {20000, [&] { lim.setLimits(0, half * 1024); }},
                       {25000, [&] { lim.setLimits(0, kbs * 1024); }}});
        auto sec = [&](int i, qsizetype k) { return tl.b[i][k] + tl.b[i][k + 1] + tl.b[i][k + 2] + tl.b[i][k + 3]; };
        QStringList charged, wires, pay, btw, ovC, ovW, ovP;
        double worstC = 0, worstW = 0, worstP = 0;
        for (qsizetype k = 0; k + 4 <= tl.b[n].size(); k += 4) {
            const int s = int(k / 4), inForce = s >= 20 && s < 25 ? half : kbs;
            qint64 p = sec(n + 3, k);
            for (int i = 0; i < n; ++i) p += sec(i, k);
            const qint64 c = sec(n, k), w = sec(n + 1, k);
            charged << QString::number(double(c) / 1024, 'f', 1);
            wires << QString::number(double(w) / 1024, 'f', 1);
            pay << QString::number(double(p) / 1024, 'f', 1);
            btw << QString::number(double(sec(n + 2, k)) / 1024, 'f', 1);
            if (s == 20) continue;   // the second the limit was halved
            const double cap = 1.25 * inForce * 1024 + 3000;
            worstC = qMax(worstC, double(c) / (inForce * 1024.0));
            worstW = qMax(worstW, double(w) / (inForce * 1024.0));
            worstP = qMax(worstP, double(p) / (inForce * 1024.0));
            if (double(c) > cap) ovC << QStringLiteral("s%1 %2").arg(s).arg(double(c) / 1024, 0, 'f', 1);
            if (double(w) > cap) ovW << QStringLiteral("s%1 %2").arg(s).arg(double(w) / 1024, 0, 'f', 1);
            if (double(p) > cap) ovP << QStringLiteral("s%1 %2").arg(s).arg(double(p) / 1024, 0, 'f', 1);
        }
        // over 2 s windows too (BitTorrent is handed whole blocks for 2 s): what the limiter charged, at most 1.15 x the limit
        // + 3000 B
        double worst2 = 0, worst2C = 0;
        QStringList ov2;
        for (qsizetype k = 0; k + 8 <= tl.b[n].size(); k += 4) {
            const int s = int(k / 4);
            if (s == 19 || s == 20 || s == 24) continue;   // windows across a change
            const int inForce = s >= 20 && s < 25 ? half : kbs;
            qint64 p = sec(n + 3, k) + sec(n + 3, k + 4);
            for (int i = 0; i < n; ++i) p += sec(i, k) + sec(i, k + 4);
            worst2 = qMax(worst2, double(p) / (2.0 * inForce * 1024.0));
            const qint64 c2 = sec(n, k) + sec(n, k + 4);
            worst2C = qMax(worst2C, double(c2) / (2.0 * inForce * 1024.0));
            if (double(c2) > 1.15 * 2.0 * inForce * 1024 + 3000) ov2 << QStringLiteral("s%1-%2 %3 KiB of %4").arg(s).arg(s + 1).arg(double(c2) / 1024, 0, 'f', 1).arg(2 * inForce);
        }
        qInfo("REV2 btTotal %s: charged KiB by second %s", QTest::currentDataTag(), qPrintable(charged.join(QLatin1Char(' '))));
        qInfo("REV2 btTotal %s: wire KiB by second %s", QTest::currentDataTag(), qPrintable(wires.join(QLatin1Char(' '))));
        qInfo("REV2 btTotal %s: BitTorrent wire KiB by second %s", QTest::currentDataTag(), qPrintable(btw.join(QLatin1Char(' '))));
        qInfo("REV2 btTotal %s: file data KiB by second %s", QTest::currentDataTag(), qPrintable(pay.join(QLatin1Char(' '))));
        qInfo("REV2 btTotal %s: worst second over the limit in force: charged %.2f, wire %.2f, file data %.2f; file data worst 2 s %.2f; "
              "over 1.25x+3000 B: charged [%s] wire [%s] file data [%s]; cpu %.1f%%",
              QTest::currentDataTag(), worstC, worstW, worstP, worst2, qPrintable(ovC.join(QStringLiteral(", "))), qPrintable(ovW.join(QStringLiteral(", "))),
              qPrintable(ovP.join(QStringLiteral(", "))), 100.0 * tl.cpu / tl.secs);
        qInfo("REV2 btTotal %s: charged worst 2 s %.2f of the limit; 2 s windows over 1.15x+3000 B: [%s]", QTest::currentDataTag(), worst2C,
              qPrintable(ov2.join(QStringLiteral(", "))));
        QVERIFY2(ov2.isEmpty(), "the limiter let through more than 1.15 x the limit over 2 s");
    }

    // [rev3-limit-616] the start-up debt: BitTorrent peers start, then ONE eD2k upload starts last; sampled every 250 ms
    // from the first peer's start. What the eD2k upload gets in its first seconds against an even share, how long until it
    // gets half of it; then (batch2) as many peers again join while the eD2k upload runs: its worst 3 s after that
    void rev3Startup_data()
    {
        QTest::addColumn<int>("perTorrent");
        QTest::addColumn<int>("batch2");
        QTest::addColumn<int>("kbs");
        QTest::newRow("2 torrents x 4 peers + 1 eD2k at 480") << 4 << 0 << 480;
        QTest::newRow("2 torrents x 2 peers + 1 eD2k at 480, then 2 x 2 more") << 2 << 2 << 480;
        QTest::newRow("2 torrents x 8 peers + 1 eD2k at 100") << 8 << 0 << 100;
        QTest::newRow("2 torrents x 4 peers + 1 eD2k at 100") << 4 << 0 << 100;
        QTest::newRow("2 torrents x 6 peers + 1 eD2k at 100") << 6 << 0 << 100;
        QTest::newRow("1 eD2k, then 2 torrents x 4 peers at 480") << 4 << -1 << 480;
    }
    void rev3Startup()
    {
        if (!qEnvironmentVariableIsSet("MX_REV_LIMIT")) QSKIP("MX_REV_LIMIT");
        QFETCH(int, perTorrent);
        QFETCH(int, batch2);
        QFETCH(int, kbs);
        QTemporaryDir root(QDir::currentPath() + QStringLiteral("/uplimit-XXXXXX"));
        Lim lim;
        QTimer tick;
        connect(&tick, &QTimer::timeout, &lim, &mx::CoreRateLimiter::tick);
        tick.start(1000);
        std::unique_ptr<Side> b = make(Bt2), e = make(Ed2k);
        QVERIFY(b->start(&lim, root.path() + QStringLiteral("/b"), 4));
        QVERIFY(e->start(&lim, root.path() + QStringLiteral("/e"), 4));
        lim.setLimits(0, kbs * 1024);
        QTest::qWait(1500);
        // samples every 250 ms of every download (the eD2k one is index 0, added to the list when it starts)
        QList<Down *> bts;
        Down *ed = nullptr;
        QList<qint64> edS, btS, chS;   // per 250 ms: eD2k bytes, all BitTorrent bytes, charged
        qint64 lastEd = 0, lastBt = 0, lastCh = lim.chargedTotal(mx::RateLimiter::Up);
        QElapsedTimer clock;
        clock.start();
        int edStartStep = -1, batch2Step = -1;
        QTimer sample;
        sample.setTimerType(Qt::PreciseTimer);
        connect(&sample, &QTimer::timeout, this, [&] {
            const qint64 eg = ed ? ed->got() : 0;
            qint64 bg = 0;
            for (Down *d : bts) bg += d->got();
            const qint64 ch = lim.chargedTotal(mx::RateLimiter::Up);
            edS << eg - lastEd;
            btS << bg - lastBt;
            chS << ch - lastCh;
            lastEd = eg;
            lastBt = bg;
            lastCh = ch;
            if (ed && edStartStep < 0 && eg > 0) edStartStep = int(edS.size()) - 1;
        });
        sample.start(250);
        const bool edFirst = batch2 < 0;
        if (edFirst) {   // the eD2k upload runs alone for 8 s, then the peers start: its worst 3 s after that
            ed = e->add(DownOpts{});
            QVERIFY(ed);
            QVERIFY(QTest::qWaitFor([&] { return edStartStep >= 0; }, 60000));
            QTest::qWait(8000);
            batch2Step = int(edS.size());
            batch2 = perTorrent;
        }
        for (int t = 0; t < 2; ++t)
            for (int i = 0; i < perTorrent; ++i) { bts << b->add(DownOpts{0, false, t}); QVERIFY(bts.back()); }
        const qint64 btAddedMs = clock.elapsed();
        if (!edFirst) {
            ed = e->add(DownOpts{});
            QVERIFY(ed);
            QVERIFY(QTest::qWaitFor([&] { return edStartStep >= 0; }, 60000));
        }
        QTest::qWait(15000);
        if (batch2 > 0 && !edFirst) {
            batch2Step = int(edS.size());
            for (int t = 0; t < 2; ++t)
                for (int i = 0; i < batch2; ++i) { bts << b->add(DownOpts{0, false, t}); QVERIFY(bts.back()); }
            QTest::qWait(15000);
        }
        sample.stop();
        const int peers = int(bts.size());
        auto sec = [](const QList<qint64> &s, int from) {   // KiB in the second from step `from`
            qint64 n = 0;
            for (int k = from; k < from + 4 && k < s.size(); ++k) n += s[k];
            return double(n) / 1024;
        };
        const double share1 = edFirst ? double(kbs) : double(kbs) / (2 * perTorrent + 1);
        QStringList edSec, btSec, chSec;
        for (int k = 0; k + 4 <= edS.size(); k += 4) {
            edSec << QString::number(sec(edS, k), 'f', 0);
            btSec << QString::number(sec(btS, k), 'f', 0);
            chSec << QString::number(sec(chS, k), 'f', 0);
        }
        // from the eD2k upload's first byte: the first second at half its share or more
        int halfAfterMs = -1;
        for (int k = edStartStep; k + 4 <= edS.size() && (batch2Step < 0 || k < batch2Step); ++k)
            if (sec(edS, k) >= 0.5 * share1) { halfAfterMs = (k - edStartStep) * 250; break; }
        double first5 = 0;
        for (int k = edStartStep; k < edStartStep + 20 && k < edS.size(); ++k) first5 += double(edS[k]);
        first5 /= 5.0 * 1024;
        QString after2;
        double worstAfter = 1e9;
        if (batch2Step >= 0) {
            const double share2 = double(kbs) / (peers + 1);
            double worst = 1e9;
            for (int k = batch2Step; k + 12 <= edS.size() && k < batch2Step + 60; k += 4) {
                double n = 0;
                for (int j = k; j < k + 12; ++j) n += double(edS[j]);
                worst = qMin(worst, n / 3.0 / 1024);
            }
            worstAfter = worst;
            after2 = QStringLiteral("; after %1 more peers (even share %2 KiB/s): worst 3 s of eD2k %3 KiB/s").arg(2 * batch2).arg(share2, 0, 'f', 1).arg(worst, 0, 'f', 1);
        }
        qInfo("REV3 startup %s: peers added in %lld ms; eD2k first byte at step %d; even share %.1f KiB/s; eD2k first 5 s %.1f KiB/s; "
              "first second at half its share after %d ms%s", QTest::currentDataTag(), btAddedMs, edStartStep, share1, first5, halfAfterMs, qPrintable(after2));
        qInfo("REV3 startup %s: eD2k KiB by second %s", QTest::currentDataTag(), qPrintable(edSec.join(QLatin1Char(' '))));
        qInfo("REV3 startup %s: BitTorrent KiB by second %s", QTest::currentDataTag(), qPrintable(btSec.join(QLatin1Char(' '))));
        qInfo("REV3 startup %s: charged KiB by second %s", QTest::currentDataTag(), qPrintable(chSec.join(QLatin1Char(' '))));
        QVERIFY2(edFirst || (halfAfterMs >= 0 && halfAfterMs <= 3000), "the eD2k upload started last waited more than 3 s for half its share");
        if (edFirst) QVERIFY2(!after2.contains(QLatin1String("KiB/s")) || worstAfter >= 0.5 * double(kbs) / (peers + 1), "the eD2k upload got under half its share for 3 s after the peers started");
    }

    // [rev3-limit-616] the 3 s holds after BitTorrent's uploads END (the limiter alone, libtorrent as the plugin drives it,
    // as btHeldParts): 2 BitTorrent parts beside 4 flows of another network at 128 KiB/s (BitTorrent's budget about 43
    // KiB/s: whole-block turns). BitTorrent moves its budget for 6 s, then stops (no more bytes, no reports). What the 4
    // flows get in the 3 s after: the whole limit, or still only their parts?
    void rev3HeldAfterEnd()
    {
        if (!qEnvironmentVariableIsSet("MX_REV_LIMIT")) QSKIP("MX_REV_LIMIT");
        Lim lim;
        const double limit = 128 * 1024.0;
        lim.setLimits(0, int(limit));
        QElapsedTimer t;
        t.start();
        int budget = lim.budgetBps(mx::RateLimiter::Up, mx::Net::BitTorrent);
        qint64 lastBt = 0, lastPoll = 0;
        int keys[4] = {};
        QList<qint64> otherBy100(200, 0);   // the 4 flows' bytes per 100 ms
        while (t.elapsed() < 10000) {
            const qint64 now = t.elapsed();
            if (now < 6000 && now - lastBt >= 100) {
                const qint64 n = qint64(double(budget) * double(now - lastBt) / 1000.0);
                lim.accountTraffic(mx::RateLimiter::Up, mx::Net::BitTorrent, n, n);
                lim.reportFlows(mx::RateLimiter::Up, mx::Net::BitTorrent, 2);
                lim.reportWaiting(mx::RateLimiter::Up, mx::Net::BitTorrent, 65536);
                lastBt = now;
            }
            if (now - lastPoll >= 200) {
                budget = lim.budgetBps(mx::RateLimiter::Up, mx::Net::BitTorrent);
                lastPoll = now;
            }
            for (int &k : keys) otherBy100[int(now / 100)] += lim.acquireFlow(mx::RateLimiter::Up, mx::Net::Gnutella, &k, 4096);
            QThread::msleep(2);
        }
        auto kbs = [&](int fromMs, int toMs) {
            qint64 n = 0;
            for (int i = fromMs / 100; i < toMs / 100; ++i) n += otherBy100[i];
            return double(n) / ((toMs - fromMs) / 1000.0) / 1024;
        };
        QStringList per;
        for (int s = 0; s < 10; ++s) per << QString::number(kbs(s * 1000, s * 1000 + 1000), 'f', 0);
        qInfo("REV3 heldAfterEnd: the 4 flows KiB/s by second %s (BitTorrent stops at 6 s); 3-6 s %.1f, 6-9 s %.1f, 9-10 s %.1f of %.0f",
              qPrintable(per.join(QLatin1Char(' '))), kbs(3000, 6000), kbs(6000, 9000), kbs(9000, 10000), limit / 1024);
        QVERIFY2(kbs(6500, 9000) >= 0.85 * limit / 1024, "an ended BitTorrent kept a part the others could not use");
    }
};

QTEST_MAIN(TstUplimit)
#include "tst_uplimit.moc"
