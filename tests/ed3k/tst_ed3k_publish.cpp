// SPDX-License-Identifier: GPL-3.0-or-later
// [small-611] <dataDir>/publish.dat: what the storing nodes still hold of a user's records is not stored again by
// the next start. One user, one index node, both on this computer in a named test network. Generated data only.
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_test_util.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

namespace {

quint16 freePort()
{
    QUdpSocket s;
    return s.bind(QHostAddress::LocalHost, 0) ? s.localPort() : 0;
}

// a profile that can be started again: the same data directory (identity, roots, publish.dat) and UDP port
struct Profile {
    QTemporaryDir dir;
    FakeLibrary lib;
    SimpleSettings s;
    std::unique_ptr<Ed3kPlugin> p;
    QList<SharedFile> files;
    QList<QByteArray> roots;
    QString dataDir() const { return dir.filePath("ed3k"); }
    QString state() const { return QDir(dataDir()).filePath("publish.dat"); }
    void add(const QString &name, const QByteArray &content)
    {
        files << lib.add(name, content);
        roots << knownTree(dataDir(), lib, files.last());   // known at the start: no first reading
    }
    void start(quint16 port, const Contact &index, const QList<SharedFile> &shared)
    {
        p.reset();
        s.setValue(keys::ed3k::Port, int(port));
        s.setValue(keys::ed3k::Router, false);
        s.setValue(keys::ed3k::IndexNode, false);
        s.setValue(keys::ed3k::SeedFromEd2k, false);
        p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        PluginContext c;
        c.library = &lib;
        c.settings = &s;
        c.profileDir = dir.path();
        c.dataDir = dataDir();
        c.clientName = "OctoMX";
        c.clientVersion = "test";
        p->init(c);
        p->setSharedFiles(shared);
        p->start();
        p->addServer(nodeLink(index), {});
    }
    Publisher *pub() const { return p->publisher(); }
    bool sourcesStored(const QList<QByteArray> &which) const
    {
        for (const QByteArray &r : which)
            if (!pub()->sourceRecord(r).stored) return false;
        return true;
    }
    bool allStored() const { return sourcesStored(rootsOf(files)) && pub()->keywordCount() > 0 && pub()->keywordsDue() == 0; }
    QList<QByteArray> rootsOf(const QList<SharedFile> &l) const
    {
        QList<QByteArray> out;
        for (const SharedFile &f : l)
            for (int i = 0; i < files.size(); ++i)
                if (files[i].path == f.path) out << roots.at(i);
        return out;
    }
};

struct Silent {                                                // a node that never answers (as in tst_ed3k_stop)
    QUdpSocket s;
    Contact c;
    Silent()
    {
        if (!s.bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        c = {randomBytes(16), Endpoint::from(QHostAddress::LocalHost, s.localPort())};
    }
};

struct Clock {                                                 // Publisher::s_clockShift for one test
    ~Clock() { Publisher::s_clockShift = 0; }
};

}   // namespace

class TstEd3kPublish : public QObject {
    Q_OBJECT
    // the first start: every record stored, then the end (publish.dat written by the publisher's end)
    static bool firstRun(Profile &u, quint16 port, const IndexNode &index)
    {
        u.start(port, index.contact, u.files);
        if (!QTest::qWaitFor([&] { return u.allStored(); }, 60000)) return false;
        if (u.pub()->lookupsForTests() == 0) return false;
        u.p.reset();
        return QFileInfo::exists(u.state());
    }
    // nothing more begins in `ms` after the start's own lookups
    static bool quietFor(const Profile &u, int ms)
    {
        const int was = u.pub()->lookupsForTests(), sources = u.pub()->sourceLookupsForTests();
        QTest::qWait(ms);
        if (u.pub()->lookupsForTests() == was) return true;
        qWarning("lookups begun before the quiet time: %d (%d of sources), after it: %d (%d of sources)", was, sources,
                 u.pub()->lookupsForTests(), u.pub()->sourceLookupsForTests());
        return false;
    }
private slots:
    void cleanup() { Publisher::s_clockShift = 0; }

    // a start with the same files, node and address: nothing the index node holds is stored again; later by a
    // clock: only what ended (sources live 5 h; keywords 24 h until 2026-12-20 00:00 UTC and 7 days from then,
    // stored again 2 h before their end). The rows follow the life that holds on the day the test runs: on
    // 2026-12-20 the rows "a day less 1 h later" and "a day later" still expected the keywords of the 24 h rule
    // and failed on every machine, while the program had switched as the specification says
    void restartStoresOnlyWhatEnded_data()
    {
        QTest::addColumn<int>("later");                        // seconds between the two starts (the clock moved)
        QTest::addColumn<bool>("sources");                     // the second start stores sources
        QTest::addColumn<bool>("keywords");                    // ... and keywords
        QTest::newRow("at once") << 0 << false << false;
        QTest::newRow("3 h later") << 3 * 3600 << false << false;
        QTest::newRow("4 h later") << 4 * 3600 << true << false;        // sources again 10 min before 4 h
        QTest::newRow("a day less 4 h later") << 20 * 3600 << true << false;   // the sources ended
        const int life = int(signedLifeAt(QDateTime::currentSecsSinceEpoch()));   // 24 h, or 7 days
        if (life > 24 * 3600) QTest::newRow("a day later") << 24 * 3600 << true << false;   // 7-day keywords: not yet
        QTest::newRow("the keywords' life less 1 h later") << life - 3600 << true << true;   // 2 h before their end
        QTest::newRow("the keywords' life later") << life << true << true;
        QTest::newRow("clock set back a day") << -24 * 3600 << true << true;   // written in the future: not there
    }
    void restartStoresOnlyWhatEnded()
    {
        QFETCH(int, later);
        QFETCH(bool, sources);
        QFETCH(bool, keywords);
        Clock clock;
        IndexNode index;
        Profile u;
        u.add("Quiet meadow sketches one.bin", randomBytes(3000));
        u.add("Quiet meadow sketches two.bin", randomBytes(4000));
        const quint16 port = freePort();
        QVERIFY(firstRun(u, port, index));
        Publisher::s_clockShift = later;
        u.start(port, index.contact, u.files);
        if (!sources)                                          // stored, and named our address (known by now)
            QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored(u.roots), 20000);
        else
            QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > 0 && u.sourcesStored(u.roots), 30000);
        if (keywords) QTRY_VERIFY_WITH_TIMEOUT(u.pub()->lookupsForTests() > u.pub()->sourceLookupsForTests(), 30000);
        if (!keywords) QVERIFY(quietFor(u, 6000));             // (keyword parts: one a second, still going)
        QCOMPARE(u.pub()->sourceLookupsForTests() > 0, sources);
        QCOMPARE(u.pub()->lookupsForTests() > u.pub()->sourceLookupsForTests(), keywords);
        QVERIFY(u.pub()->keywordsDue() == 0 || keywords);
    }

    // another address (here another port): every source record names the old one and is stored again, the keyword
    // records do not name an address and stay
    void otherAddressStoresSources()
    {
        IndexNode index;
        Profile u;
        u.add("Harbour lights at dusk.bin", randomBytes(3000));
        u.add("Harbour lights at dawn.bin", randomBytes(5000));
        QVERIFY(firstRun(u, freePort(), index));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > 0 && u.sourcesStored(u.roots), 30000);
        QVERIFY(quietFor(u, 6000));
        QCOMPARE(u.pub()->lookupsForTests(), u.pub()->sourceLookupsForTests());
        QCOMPARE(u.pub()->keywordsDue(), 0);
    }

    // publish.dat damaged, cut, of another node or empty: not there, every record is stored again
    void unusableFileIsNotThere_data()
    {
        QTest::addColumn<QString>("how");
        for (const char *how : {"damaged", "cut", "another node", "empty", "kept"}) QTest::newRow(how) << how;
    }
    void unusableFileIsNotThere()
    {
        QFETCH(QString, how);
        IndexNode index;
        Profile u;
        u.add("Copper kettle recipes.bin", randomBytes(3000));
        const quint16 port = freePort();
        QVERIFY(firstRun(u, port, index));
        QFile f(u.state());
        QVERIFY(f.open(QIODevice::ReadOnly));
        QByteArray d = f.readAll();
        f.close();
        if (how == "damaged") d[d.size() / 2] = char(d[d.size() / 2] ^ 1);
        else if (how == "cut") d.chop(7);
        else if (how == "empty") d.clear();
        Profile other;                                         // the same file, another identity
        Profile &v = how == "another node" ? other : u;
        if (&v == &other) other.add("Copper kettle recipes.bin", u.lib.read(u.files[0].hashes, 0, u.files[0].size));
        QVERIFY(QDir().mkpath(v.dataDir()));
        QFile w(v.state());
        QVERIFY(w.open(QIODevice::WriteOnly));
        QCOMPARE(w.write(d), d.size());
        w.close();
        v.start(port, index.contact, v.files);
        if (how == "kept") {                                   // the control: unchanged, nothing again
            QTRY_VERIFY_WITH_TIMEOUT(v.sourcesStored(v.roots), 20000);
            QVERIFY(quietFor(v, 6000));
            QCOMPARE(v.pub()->lookupsForTests(), 0);
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(v.pub()->sourceLookupsForTests() > 0 && v.allStored(), 30000);
        QVERIFY(v.pub()->lookupsForTests() > v.pub()->sourceLookupsForTests());
    }

    // a file no longer shared (unshared, or its folder switched off for ed3k: the plugin gets the list without it,
    // NetworkManager::filesFor) loses its entry, before a start or while running, and is stored at once when it is
    // shared again; the other file keeps its store
    void unsharedLosesItsEntry_data()
    {
        QTest::addColumn<bool>("running");
        QTest::newRow("between two starts") << false;
        QTest::newRow("while running") << true;
    }
    void unsharedLosesItsEntry()
    {
        QFETCH(bool, running);
        IndexNode index;
        Profile u;
        u.add("Lantern festival notes.bin", randomBytes(3000));
        u.add("Origami crane folding.bin", randomBytes(4000));
        const quint16 port = freePort();
        QVERIFY(firstRun(u, port, index));
        const QList<SharedFile> one{u.files[0]};
        if (running) {
            u.start(port, index.contact, u.files);
            QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored(u.roots), 20000);
            u.p->setSharedFiles(one);
            QTRY_VERIFY_WITH_TIMEOUT(!u.pub()->sourceRecord(u.roots[1]).known, 10000);
        } else {
            u.start(port, index.contact, one);
            QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored({u.roots[0]}), 20000);
        }
        const qint64 kept = u.pub()->sourceRecord(u.roots[0]).storedAt;
        QVERIFY(quietFor(u, 3000));
        QCOMPARE(u.pub()->sourceLookupsForTests(), 0);
        u.p.reset();
        u.start(port, index.contact, u.files);                 // both again: the second is stored, the first not
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);        // (the second's own words too: their entries went)
        QVERIFY(u.pub()->lookupsForTests() > 1);
        QCOMPARE(u.pub()->sourceLookupsForTests(), 1);
        QCOMPARE(u.pub()->sourceRecord(u.roots[0]).storedAt, kept);
    }

    // the pace: at most 3 lookups at a time, at most one begun a second, a source before a keyword that is due
    void paceOfAStart()
    {
        IndexNode index;
        Profile u;
        for (int i = 0; i < 12; ++i) u.add(QString("Pace sample %1 of the garden.bin").arg(i), randomBytes(2000 + i));
        Silent quiet[3];                                       // lookups that wait for nodes that do not answer
        u.start(freePort(), index.contact, u.files);
        for (Silent &s : quiet) u.p->node()->kad()->insertForTests(s.c);
        QElapsedTimer t;
        t.start();
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->lookupsForTests() >= 4, 30000);
        QVERIFY2(t.elapsed() >= 2500, qPrintable(QString::number(t.elapsed())));   // 4 begun: 3 s at least
        QVERIFY(u.pub()->mostRunningForTests() <= Publisher::kMaxLookups);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 120000);
        QVERIFY(u.pub()->mostRunningForTests() <= Publisher::kMaxLookups);
        QVERIFY(u.pub()->mostRunningForTests() >= 2);
    }

    // the first start of few files: spread 20 s a file (25 files: 500 s), 4 h from 720 files on (10.4)
    void spreadOfAFirstStart_data()
    {
        QTest::addColumn<int>("files");
        QTest::addColumn<qint64>("window");
        QTest::newRow("1") << 1 << qint64(20);
        QTest::newRow("25") << 25 << qint64(500);
        QTest::newRow("800") << 800 << qint64(4 * 3600);
    }
    void spreadOfAFirstStart()
    {
        QFETCH(int, files);
        QFETCH(qint64, window);
        Publisher::s_startSpread = 4 * 3600 * 1000;
        const auto back = qScopeGuard([] { Publisher::s_startSpread = 0; });
        Profile u;
        for (int i = 0; i < files; ++i) u.add(QString("spread %1.bin").arg(i), randomBytes(100 + i));
        IndexNode index;
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceRecord(u.roots.last()).known, 20000);
        qint64 most = 0;
        for (const QByteArray &r : std::as_const(u.roots)) {
            const Publisher::SourceRecord s = u.pub()->sourceRecord(r);
            if (s.storedAt) continue;                          // already stored (out of turn, `also`)
            QVERIFY(s.spread);
            most = qMax(most, u.pub()->sourceDueIn(r));
        }
        QVERIFY2(most <= window * 1000, qPrintable(QString::number(most)));
        if (files >= 25) QVERIFY2(most > window * 1000 / 2, qPrintable(QString::number(most)));
    }

    // [net-612] a store that failed (here: its only node is full and says BUSY) is not "waiting for its turn": its own reason,
    // with the next try as `due`
    void failedStoreSaysSo()
    {
        Profile u;
        u.add("busy store.bin", randomBytes(5000));
        IndexNode index;
        index.n->kad()->answerHookForTests = [](const KadRequestMsg &m, KadAnswerMsg *a) {
            if (m.store && m.kind == int(Kind::Source)) a->results = {quint64(BusyResult)};   // full: no store taken
        };
        u.start(freePort(), index.contact, u.files);
        QVERIFY2(QTest::qWaitFor([&] { return u.pub()->lookupsForTests() > 0; }, 30000), "no store begun");
        QVERIFY(QTest::qWaitFor([&] { return u.pub()->sourceDueIn(u.roots.first()) > 5 * 60 * 1000; }, 60000));
        const PublishInfo i = u.p->publishInfo(u.files.first());
        QCOMPARE(int(i.state), int(PublishState::Waiting));
        QCOMPARE(publishReasonName(i.reason), publishReasonName(PublishReason::Ed3kStoreFailed));
        QVERIFY(i.due.isValid());
        QVERIFY(qAbs(QDateTime::currentDateTime().secsTo(i.due) - 600) < 30);   // tried again in 10 min
    }

    // [net-612] issue 61: the files of a large library whose trees are read late in a start take first deadlines within
    // the start's 4 h too; before, the window of 4 h began when each tree was read (3 h 50 min after the start: up to
    // 7 h 50 min). Here the library gives its 1,000 files 3 h 50 min after the start
    void spreadEndsWithTheStart()
    {
        Publisher::s_startSpread = 4 * 3600 * 1000;
        const auto back = qScopeGuard([] {
            Publisher::s_startSpread = 0;
            Node::s_nowShift = 0;
        });
        Profile u;
        for (int i = 0; i < 1000; ++i) u.add(QString("late reading %1.bin").arg(i), randomBytes(100 + i % 50));
        IndexNode index;
        u.start(freePort(), index.contact, {});
        Node::s_nowShift += (3 * 60 + 50) * 60 * 1000;
        u.p->setSharedFiles(u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceRecord(u.roots.last()).known, 20000);
        qint64 most = 0;
        int waiting = 0;
        for (const QByteArray &r : std::as_const(u.roots)) {
            const Publisher::SourceRecord s = u.pub()->sourceRecord(r);
            if (s.storedAt) continue;                          // stored already (out of turn, `also`)
            QVERIFY(s.spread);
            ++waiting;
            most = qMax(most, u.pub()->sourceDueIn(r));
        }
        qInfo("not stored yet: %d, the last due in %lld s", waiting, most / 1000);
        QVERIFY2(most <= 10 * 60 * 1000, qPrintable(QString::number(most / 1000)));
    }
};

QTEST_MAIN(TstEd3kPublish)
#include "tst_ed3k_publish.moc"
