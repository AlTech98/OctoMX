// SPDX-License-Identifier: GPL-3.0-or-later
// [search-1] a search that brings many results: the real path from the networks to the screen (a real core with
// five fake networks, SearchManager's merging, the Search page's tab with its model, sort / filter proxy, list,
// filter row, tab title and status bar) fed with results as networks deliver them: batches from several networks
// at once, the same file from several networks (rows that merge, also across hash kinds), more sources for rows
// already there. What is measured: the longest time the main thread did not come back to its event loop (a
// watchdog timer of 5 ms on that thread: the largest gap between two of its ticks), the processor time of the
// main thread, the memory.
//
// MX_SEARCH_LOAD = "<results>:<rate>:<view>[:<maxResults>],..." runs those cases and prints them (rate: flood =
// every network sends its next batch as soon as the event loop is free, real = 2,000 results a second in all;
// view: sorted = by Peers, descending; filter = sorted and "720p" typed in Filter results), e.g.
// MX_SEARCH_LOAD=1000:flood:sorted,200000:flood:filter
#include <QtCore/QElapsedTimer>
#include <QtCore/QRandomGenerator>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QStatusBar>

#include "core/real_core.h"
#include "core/search_manager.h"
#include "core/search_merge.h"
#include "fake_plugin.h"
#include "search_load_profiler.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/list_view.h"
#include "ui/kit/text_filter.h"
#include "ui/kit/theme.h"
#include "ui/main_window.h"
#include "ui/models/search_model.h"
#include "ui/pages/search_page.h"

#include <ctime>
#include <functional>

using namespace mx;
using namespace mx::ui;

namespace {

double threadCpuMs()
{
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return double(ts.tv_sec) * 1000.0 + double(ts.tv_nsec) / 1e6;
}

qint64 statusKb(const char *field)
{
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly)) return -1;
    for (const QByteArray &l : f.readAll().split('\n'))
        if (l.startsWith(field)) return l.mid(int(qstrlen(field))).trimmed().split(' ').value(0).toLongLong();
    return -1;
}

// the main thread's watchdog: a 5 ms timer; the largest gap between two ticks is the longest time the thread was
// busy with one piece of work (what the user sees as a frozen window)
struct Watchdog : QObject {
    QTimer timer;
    QElapsedTimer clock;
    qint64 last = -1, maxGap = 0, over50 = 0, over100 = 0, over250 = 0;
    double lastCpu = 0, maxCpuGap = 0;
    qint64 maxCpuAt = 0;                 // when it ended (ms after the start)   // the processor time of the main thread between two ticks: the work of the
                                         // longest block without the time a loaded machine gave to other programs
    Watchdog()
    {
        timer.setTimerType(Qt::PreciseTimer);
        timer.setInterval(5);
        connect(&timer, &QTimer::timeout, this, [this] {
            const qint64 now = clock.elapsed();
            const double cpu = threadCpuMs();
            if (last >= 0) {
                const qint64 g = now - last;
                maxGap = qMax(maxGap, g);
                if (cpu - lastCpu > maxCpuGap) {
                    maxCpuGap = cpu - lastCpu;
                    maxCpuAt = now;
                }
                if (g > 50) ++over50;
                if (g > 100) ++over100;
                if (g > 250) ++over250;
            }
            last = now;
            lastCpu = cpu;
        });
    }
    void start()
    {
        clock.start();
        last = -1;
        maxGap = over50 = over100 = over250 = 0;
        maxCpuGap = 0;
        maxCpuAt = 0;
        timer.start();
    }
    void stop() { timer.stop(); }
};

// the results of one search: invented files of the "Sample Show" kind and free works, each sent by one network;
// a file comes again (another user has it) from the same or another network
struct Stream {
    int total = 0;
    int sent = 0;
    int nextFile = 0;
    QRandomGenerator rng{0x5EA4C11};
    static QString nameOf(int f)
    {
        static const char *shows[] = {"Sample Show", "Big Buck Bunny", "Ubuntu 24.04 desktop amd64", "Debian 12 netinst",
                                      "Sintel", "Tears of Steel", "Elephants Dream", "Cosmos Laundromat"};
        static const char *tags[] = {"720p", "1080p", "480p", "x264", "HEVC", "WEB"};
        const int s = f % 8;
        return QStringLiteral("%1 S%2E%3 %4 part %5.mkv")
            .arg(QLatin1String(shows[s]))
            .arg(1 + (f / 8) % 12, 2, 10, QLatin1Char('0'))
            .arg(1 + (f / 96) % 24, 2, 10, QLatin1Char('0'))
            .arg(QLatin1String(tags[(f / 3) % 6]))
            .arg(f);
    }
    static qint64 sizeOf(int f) { return 350LL * 1024 * 1024 + qint64(f) * 7919; }
    static QByteArray hashOf(const char *kind, int f, int len)
    {
        return QCryptographicHash::hash(QByteArray(kind) + QByteArray::number(f), QCryptographicHash::Sha256).left(len);
    }
    // the hit number `i` of network `net`
    SearchHit make(Net net)
    {
        const int i = sent++;
        // 3 of 5 are a file not seen before, the others another source of a file already sent
        int f;
        if (nextFile == 0 || rng.bounded(5) < 3) f = nextFile++;
        else f = int(rng.bounded(nextFile));
        SearchHit h;
        h.fileName = nameOf(f);
        h.size = sizeOf(f);
        switch (net) {
        case Net::ED2K:
        case Net::Kad: h.hashes.ed2k = hashOf("ed2k", f, 16); break;
        case Net::Gnutella: h.hashes.sha1 = hashOf("sha1", f, 20); break;   // by name and size with the eD2k row
        case Net::BitTorrent: h.hashes.btih = hashOf("btih", f, 20); break;   // a torrent of this one file
        default:
            // the OctoMX network knows both: links an eD2k row and a Gnutella row of the same file (a retro-merge)
            h.hashes.ed2k = hashOf("ed2k", f, 16);
            h.hashes.sha1 = hashOf("sha1", f, 20);
            break;
        }
        SearchSource s;
        s.net = net;
        s.user.net = net;
        s.user.id = s.user.name = QStringLiteral("peer%1").arg(i);
        s.connection = (i % 3) ? QStringLiteral("DSL") : QStringLiteral("FTTH");
        s.freeSlots = i % 4;
        s.totalSlots = 4;
        s.seeds = net == Net::BitTorrent ? int(rng.bounded(50)) : -1;
        s.uri = QStringLiteral("fake://%1/%2").arg(s.user.id).arg(f);
        h.sources << s;
        return h;
    }
};

struct Case {
    int results = 1000;
    bool flood = true;
    bool filter = false;
    int maxResults = 0;   // 0 = the setting's default
    QString text() const
    {
        return QStringLiteral("%1 results, %2, %3, maxResults %4")
            .arg(results)
            .arg(flood ? QStringLiteral("flood") : QStringLiteral("2000/s"))
            .arg(filter ? QStringLiteral("sorted by Peers + filter \"720p\"") : QStringLiteral("sorted by Peers"))
            .arg(maxResults > 0 ? QString::number(maxResults) : QStringLiteral("default"));
    }
};

struct Outcome {
    qint64 maxGapMs = 0, over50 = 0, over100 = 0, over250 = 0, wallMs = 0, rssGrowKb = 0, hwmKb = 0;
    double cpuMs = 0, maxCpuGapMs = 0;
    qint64 maxCpuAtMs = 0;
    int rows = 0, coreRows = 0, files = 0;
};

} // namespace

class TstSearchLoad : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    RealCore *m_core = nullptr;
    MainWindow *m_mw = nullptr;
    QList<test::FakePlugin *> m_nets;

    SearchTab *tab() const
    {
        auto *page = qobject_cast<SearchPage *>(m_mw->page(QStringLiteral("search")));
        return page ? page->currentTab() : nullptr;
    }

    Outcome run(const Case &c, const std::function<void(SearchTab *)> &onTab = {})
    {
        Outcome o;
        Settings *st = m_core->settings();
        st->setValue(keys::search::MaxResults, c.maxResults > 0 ? QVariant(c.maxResults) : st->defaultValue(keys::search::MaxResults));
        m_mw->showPage(QStringLiteral("search"));
        for (test::FakePlugin *p : std::as_const(m_nets)) p->searches.clear();
        m_mw->startSearch(QStringLiteral("show"));
        SearchTab *t = tab();   // the search's own tab (a new one after the first search)
        if (!t) return o;
        t->list()->sortByColumn(search::Peers, Qt::DescendingOrder);
        t->filterRow()->edit()->setText(c.filter ? QStringLiteral("720p") : QString());
        if (onTab) onTab(t);
        if (!QTest::qWaitFor([&] {
                for (test::FakePlugin *p : std::as_const(m_nets))
                    if (p->searches.isEmpty()) return false;
                return true;
            }, 5000))
            return o;
        const quint32 id = m_nets.first()->searches.last().id;
        Stream s;
        s.total = c.results;
        const int batch = c.flood ? 200 : 40;   // real: 5 networks x 40 every 100 ms = 2,000 a second
        const qint64 rss0 = statusKb("VmRSS:");
        Watchdog dog;
        QElapsedTimer wall;
        const double cpu0 = threadCpuMs();
        wall.start();
        dog.start();
#if defined(__linux__)
        const bool profile = qEnvironmentVariableIsSet("MX_SEARCH_PROFILE");
        if (profile) searchprof::start();
#endif
        int k = 0;
        QTimer pump;
        pump.setInterval(c.flood ? 0 : 100);
        connect(&pump, &QTimer::timeout, this, [&] {
            // flood: one network's batch per turn of the event loop; real: every network once per 100 ms
            const int turns = c.flood ? 1 : int(m_nets.size());
            for (int n = 0; n < turns && s.sent < s.total; ++n) {
                test::FakePlugin *p = m_nets.at(k++ % m_nets.size());
                QList<SearchHit> hits;
                for (int j = 0; j < batch && s.sent < s.total; ++j) hits << s.make(p->net());
                for (SearchHit &h : hits) h.queryId = id;
                emit p->searchHits(id, hits);
            }
            if (s.sent >= s.total) pump.stop();
        });
        pump.start();
        (void)QTest::qWaitFor([&] { return !pump.isActive(); }, 3600 * 1000);
        for (test::FakePlugin *p : std::as_const(m_nets)) emit p->searchDone(id);
        QTest::qWait(1000);   // the last flush of the core (250 ms), of the tab and of the filter (150 ms)
        dog.stop();
        o.wallMs = wall.elapsed();
#if defined(__linux__)
        if (profile) searchprof::stopAndReport();
#endif
        o.cpuMs = threadCpuMs() - cpu0;
        o.maxGapMs = dog.maxGap;
        o.maxCpuGapMs = dog.maxCpuGap;
        o.maxCpuAtMs = dog.maxCpuAt;
        o.over50 = dog.over50;
        o.over100 = dog.over100;
        o.over250 = dog.over250;
        o.rssGrowKb = statusKb("VmRSS:") - rss0;
        o.hwmKb = statusKb("VmHWM:");
        o.rows = t->model()->hitCount();
        o.coreRows = int(m_core->search()->hits(id).size());
        o.files = s.nextFile;
        qInfo().noquote() << QStringLiteral("%1: longest block %2 ms (%14 ms on the processor, at %15 ms; gaps > 50 ms: %3, > 100 ms: %4, > 250 ms: %5), "
                                            "main thread %6 ms of %7 ms, rows %8 (core %12, files sent %13), status \"%9\", memory +%10 MB (peak %11 MB)")
                                 .arg(c.text())
                                 .arg(o.maxGapMs)
                                 .arg(o.over50)
                                 .arg(o.over100)
                                 .arg(o.over250)
                                 .arg(qRound64(o.cpuMs))
                                 .arg(o.wallMs)
                                 .arg(o.rows)
                                 .arg(t->statusFields().value(0))
                                 .arg(o.rssGrowKb / 1024)
                                 .arg(o.hwmKb / 1024)
                                 .arg(o.coreRows)
                                 .arg(o.files)
                                 .arg(qRound(o.maxCpuGapMs))
                                 .arg(o.maxCpuAtMs);
        t->stopSearch();
        if (auto *page = qobject_cast<SearchPage *>(m_mw->page(QStringLiteral("search")))) page->closeTab(t);
        QTest::qWait(200);
        return o;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        for (Net n : {Net::ED2K, Net::Kad, Net::Gnutella, Net::BitTorrent, Net::Overlay}) {
            auto *p = new test::FakePlugin(n, NetworkPlugin::CanSearch);
            p->autoRespond = false;
            m_nets << p;
        }
        QList<NetworkPlugin *> plugins;
        for (test::FakePlugin *p : std::as_const(m_nets)) plugins << p;
        m_core = static_cast<RealCore *>(createRealCore(m_dir.filePath(QStringLiteral("profile")), plugins));
        Settings *s = m_core->settings();
        s->setValue(keys::transfers::IncomingDir, m_dir.filePath(QStringLiteral("incoming")));
        s->setValue(keys::transfers::IncompleteDir, m_dir.filePath(QStringLiteral("incomplete")));
        s->setValue(keys::ui::ChatWarningDisabled, true);
        for (test::FakePlugin *p : std::as_const(m_nets)) s->setValue(keys::enabledKey(p->net()), true);
        s->setValue(keys::search::Networks, QStringList());
        Colors::instance()->attach(s);
        m_core->start();
        m_mw = new MainWindow(m_core);
        m_mw->resize(1024, 689);
        m_mw->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_mw));
        m_core->network()->connectAll();
    }
    void cleanupTestCase()
    {
        delete m_mw;
        m_core->shutdown();
        delete m_core;
        Colors::instance()->attach(nullptr);
    }

    // the ctest: 10,000 results at flood speed, sorted by Peers with "720p" typed, the default limit (2,000 rows).
    // Bounded by work counted, which a loaded machine does not change: the merger looks at a few rows a hit (not at
    // every row: relinkAll after every hit was 84 % of the main thread at 20,000 rows), and the sorted list is placed
    // again once a batch (not once a changed row). The longest block (its processor time) has a bound far above the
    // 35 ms measured and far below the 1,958 ms of 6.01 in this case
    void bounded()
    {
        if (!qEnvironmentVariableIsEmpty("MX_SEARCH_LOAD")) QSKIP("MX_SEARCH_LOAD set: measuring instead");
        Case c;
        c.results = 10000;
        c.flood = true;
        c.filter = true;
        int placed = 0, batches = 0, parts = 0;
        const qint64 work0 = SearchMerger::workDone();
        const QMetaObject::Connection counting = connect(m_core->search(), &SearchService::hitsChanged, this, [&batches, &parts](quint32, const QList<SearchHit> &hits) {
            ++batches;
            parts += 1 + int(hits.size()) / 500;   // the tab gives the list at most 500 results at a time
        });
        const Outcome o = run(c, [&](SearchTab *t) {
            connect(t->proxy(), &QAbstractItemModel::layoutChanged, this, [&placed] { ++placed; });
        });
        disconnect(counting);
        const qint64 work = SearchMerger::workDone() - work0;
        qInfo("%d rows; the merger looked at %lld rows for %d hits (%.1f a hit); the list was placed %d times for %d batches "
              "of the core; longest block %lld ms (%.0f ms on the processor)",
              o.rows, work, c.results, double(work) / c.results, placed, batches, o.maxGapMs, o.maxCpuGapMs);
        QCOMPARE(o.rows, 2000);
        QVERIFY2(work < qint64(c.results) * 50, "the merger looks at more than a few rows a hit");
        // a part of 32 rows and more is placed at once, a smaller one row by row (SearchModel::applyHits): how many small
        // parts there are depends on the machine's speed (34 placings on a slow Intel Mac, 7 to 28 on Linux), the sum of
        // their rows does not pass this. Row by row for every part it was thousands
        QVERIFY2(placed <= 35 * parts + 10, qPrintable(QStringLiteral("the sorted list is placed again for every row: %1 times, %2 parts").arg(placed).arg(parts)));
        // the processor time of the longest block: a loaded machine that stops the program for a while does not count
        QVERIFY2(o.maxCpuGapMs < 750, qPrintable(QStringLiteral("the window was held %1 ms").arg(o.maxCpuGapMs)));
    }

    // the cases of MX_SEARCH_LOAD, printed (measurements, no verdict)
    void measure()
    {
        const QString spec = qEnvironmentVariable("MX_SEARCH_LOAD");
        if (spec.isEmpty()) QSKIP("MX_SEARCH_LOAD not set: nothing to measure");
        for (const QString &one : spec.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            const QStringList f = one.split(QLatin1Char(':'));
            Case c;
            c.results = f.value(0).toInt();
            c.flood = f.value(1) != QLatin1String("real");
            c.filter = f.value(2) == QLatin1String("filter");
            c.maxResults = f.value(3).toInt();
            run(c);
        }
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstSearchLoad t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_search_load.moc"
