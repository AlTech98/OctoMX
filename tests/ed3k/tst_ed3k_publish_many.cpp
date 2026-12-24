// SPDX-License-Identifier: GPL-3.0-or-later
// [net-612] issue 61: "ed3k files stuck at waiting while other files are published". Many shared files (5,000 by
// default, MX_ED3K_MANY sets another number) are published by one user to routers of a named test network on this
// computer, on a clock that runs 100 times faster than the real one (Node::s_nowShift, Publisher::s_clockShift):
// every file must leave "waiting" and be confirmed, also a file whose stores keep failing for a while, whose holders
// never answer, whose library hash comes late, that is renamed, whose folder is switched off and on, or that the
// library hashes again; and no file waits much longer than the start's spread. Generated data only.
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_test_util.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

namespace {

constexpr qint64 kSpeed = 100;                                 // virtual ms per real ms
constexpr int kStepMs = 100;                                   // the virtual clock moves every 100 real ms

struct Router {
    std::unique_ptr<Node> n;
    Contact contact;
    Router()
    {
        Node::Options o;
        o.network = kNet;
        o.agent = "router";
        o.router = true;                                       // in the test network a local address is open
        o.storeNeedsContacts = 1;
        n = std::make_unique<Node>(Identity::generate(), o);
        auto *s = new QUdpSocket;
        if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        n->start(s);
        contact = {n->id(), n->adopted()};
    }
};

// the node clock (ms) and the publisher's wall clock (s) moved together; back to 0 at the end
struct FastClock {
    QTimer t;
    bool on = true;
    FastClock()
    {
        QObject::connect(&t, &QTimer::timeout, &t, [this] { if (on) advance(kStepMs * (kSpeed - 1)); });
        t.start(kStepMs);
    }
    ~FastClock()
    {
        Node::s_nowShift = 0;
        Publisher::s_clockShift = 0;
    }
    static void advance(qint64 ms)
    {
        Node::s_nowShift += ms;
        Publisher::s_clockShift = Node::s_nowShift / 1000;
    }
};

KadRequestMsg requestOf(int type, const QByteArray &body)
{
    KadRequestMsg m;
    if (type != int(Msg::KadRequest) || !m.parse(body)) return {};
    return m;
}

}   // namespace

class TstEd3kPublishMany : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> m_dir;                      // the user's profile, one per row
    FakeLibrary m_lib;
    SimpleSettings m_s;
    std::unique_ptr<Ed3kPlugin> m_p;
    std::vector<std::unique_ptr<Router>> m_routers;
    QList<SharedFile> m_files;                                 // as the library lists them now

    static int many()
    {
        const int n = qEnvironmentVariableIntValue("MX_ED3K_MANY");
        return n > 0 ? n : 5000;
    }
    void startUser()
    {
        m_s.setValue(keys::ed3k::Port, 0);
        m_s.setValue(keys::ed3k::Router, false);
        m_s.setValue(keys::ed3k::IndexNode, false);
        m_s.setValue(keys::ed3k::SeedFromEd2k, false);
        m_p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        PluginContext c;
        c.library = &m_lib;
        c.settings = &m_s;
        c.profileDir = m_dir->path();
        c.dataDir = m_dir->filePath("ed3k");
        c.clientName = "OctoMX";
        c.clientVersion = "test";
        m_p->init(c);
        m_p->setSharedFiles(m_files);
        m_p->start();
        for (const auto &r : m_routers) m_p->node()->kad()->insertForTests(r->contact);
    }
    PublishState stateOf(const SharedFile &f) const { return m_p->publishInfo(f).state; }

private slots:
    // routers of their own for each row: what one row stored (and the limits it used) is not held for the next
    void init()
    {
        for (int i = 0; i < 16; ++i) m_routers.push_back(std::make_unique<Router>());
        for (const auto &a : m_routers)
            for (const auto &b : m_routers)
                if (a != b) a->n->kad()->insertForTests(b->contact);
    }
    void cleanup()
    {
        m_p.reset();
        m_routers.clear();
        Publisher::s_startSpread = 0;
        Publisher::s_tickMs = 1000;
        Node::s_nowShift = 0;
        Publisher::s_clockShift = 0;
    }

    void noFileWaitsForGood_data()
    {
        QTest::addColumn<QString>("how");
        for (const char *how : {"plain", "stores keep failing", "holders never answer", "hash made late", "renamed",
                                "folder off and on", "hashed again"})
            QTest::newRow(how) << QString(how);
    }
    // the first start of a profile: every tree read, the first stores spread over the start's 4 h (10.4); one file in
    // a hundred meets the row's trouble during the first hour, then it ends
    void noFileWaitsForGood()
    {
        QFETCH(QString, how);
        const int n = many();
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        m_lib.data.clear();
        m_files.clear();
        QList<SharedFile> all;                                 // with their hashes, as the library has them at the end
        for (int i = 0; i < n; ++i) {
            QByteArray content = randomBytes(64) + QByteArray::number(i);
            all << m_lib.add(QString("Field recording %1 of the valley.bin").arg(i), content);
        }
        QSet<int> trouble;                                     // the files of the row's trouble: one in a hundred
        for (int i = 7; i < n; i += 100) trouble.insert(i);
        const auto unhashed = [](SharedFile f) {
            f.hashes = {};
            f.hashed = false;
            return f;
        };
        m_files = all;
        if (how == "hash made late")
            for (int i : trouble) m_files[i] = unhashed(all[i]);
        // the targets of the trouble files, once their roots are known
        QSet<QByteArray> troubleTargets;
        QHash<QByteArray, int> troubleOf;                      // [ed3k-614] target -> file
        const auto targetsKnown = [&] {
            troubleTargets.clear();
            troubleOf.clear();
            for (int i : trouble)
                if (const QByteArray r = m_p->share()->rootOf(all[i]); !r.isEmpty()) {
                    troubleTargets.insert(fileTarget(r));
                    troubleOf.insert(fileTarget(r), i);
                }
        };
        bool troubleOn = how == "stores keep failing" || how == "holders never answer";
        // what a trouble file shows. [ed3k-614] "its turn" (due now) is right while its own first store runs: its turn
        // came. After a failed store it is never "its turn", also while it is tried again; nor while it waits for a later
        // time. Before, a look every 2 s caught a first store running now and then, and the row failed now and then
        // (seen from 20 Dec 2026; not the date: also with the clock put back before the 7-day switch)
        int saidFailed = 0, saidTurn = 0;                      // [net-612] trouble files waiting after a failed store
        int confirmedInTrouble = 0;                            // ... or shown confirmed while no store of theirs is taken
        int inOwnStore = 0, turnInOwnStore = 0;                // [ed3k-614] looked at while a router answers its store
        QSet<int> failedSeen;
        qint64 lookAt = 0;                                     // virtual ms after the start, for the trace
        const auto lookAtTrouble = [&](int i, bool ownStore) {
            const PublishInfo pi = m_p->publishInfo(m_files[i]);
            const qint64 dueIn = m_p->publisher()->sourceDueIn(m_p->share()->rootOf(all[i]));
            confirmedInTrouble += pi.state == PublishState::Confirmed;
            if (pi.reason == PublishReason::Ed3kStoreFailed) {
                ++saidFailed;
                failedSeen.insert(i);
            }
            if (pi.reason == PublishReason::Ed3kStoreQueue) {
                if (failedSeen.contains(i) || dueIn > 0) ++saidTurn;
                else turnInOwnStore += ownStore;
            }
            inOwnStore += ownStore;
            if (qEnvironmentVariableIsSet("MX_ED3K_MANY_TRACE"))
                qInfo("%.0f min: trouble file %d%s: state %d reason %d due in %lld s", lookAt / 60000.0, i,
                      ownStore ? " in its store" : "", int(pi.state), int(pi.reason), dueIn / 1000);
        };
        for (const auto &r : m_routers) {
            if (how == "stores keep failing")              // BUSY for them, also among the `also` of another store
                r->n->kad()->answerHookForTests = [&](const KadRequestMsg &m, KadAnswerMsg *a) {
                    if (!troubleOn || !m.store || m.kind != int(Kind::Source)) return;
                    targetsKnown();                            // also a file whose tree was read a moment ago
                    if (troubleTargets.contains(m.target)) {
                        lookAtTrouble(troubleOf.value(m.target), true);   // [ed3k-614] its store runs now
                        a->results = {quint64(BusyResult)};
                        for (qsizetype k = 0; k < m.store->also.size() / 16; ++k) a->results << quint64(Stored);
                    }
                    for (qsizetype k = 0; k < m.store->also.size() / 16; ++k)
                        if (troubleTargets.contains(m.store->also.mid(k * 16, 16))) {
                            while (a->results.size() < k + 2) a->results << quint64(Stored);
                            a->results[k + 1] = quint64(BusyResult);
                        }
                };
            if (how == "holders never answer")             // a store of theirs is not answered at all
                r->n->holdForTests = [&](int type, const QByteArray &body) {
                    if (!troubleOn) return false;
                    const KadRequestMsg m = requestOf(type, body);
                    if (!m.store) return false;
                    targetsKnown();
                    if (troubleTargets.contains(m.target)) return true;
                    for (qsizetype k = 0; k < m.store->also.size() / 16; ++k)
                        if (troubleTargets.contains(m.store->also.mid(k * 16, 16))) return true;
                    return false;
                };
        }
        Publisher::s_startSpread = 4 * 3600 * 1000;
        Publisher::s_tickMs = int(1000 / kSpeed);              // a store a second (and 3 at a time) of the virtual clock
        FastClock clock;
        const qint64 t0 = Node::now();
        QElapsedTimer real;
        real.start();
        startUser();
        QHash<int, qint64> confirmedAt;                        // file -> virtual ms after the start
        qint64 readAt = -1;                                    // every tree read
        bool done1 = false, done2 = false;
        qint64 lastLook = 0, worstLook = 0;
        const qint64 limit = 8 * 3600 * 1000;                  // the spread (4 h) and 4 h more for the trouble's end
        while (Node::now() - t0 < limit) {
            QTest::qWait(200);
            const qint64 at = Node::now() - t0;
            lookAt = at;
            if (troubleOn) targetsKnown();
            if (!done1 && at >= 20 * 60 * 1000) {              // 20 min: the trouble begins
                done1 = true;
                if (how == "renamed")
                    for (int i : trouble) {
                        m_files[i].name = QString("Renamed field recording %1.bin").arg(i);
                        m_files[i].path = "/nowhere/" + m_files[i].name;
                    }
                if (how == "folder off and on") {
                    QList<SharedFile> on;
                    for (int i = 0; i < n; ++i)
                        if (!trouble.contains(i)) on << m_files[i];
                    m_p->setSharedFiles(on);
                } else if (how == "hashed again") {
                    QList<SharedFile> l = m_files;
                    for (int i : trouble) l[i] = unhashed(l[i]);
                    m_p->setSharedFiles(l);
                } else if (how == "renamed") {
                    m_p->setSharedFiles(m_files);
                }
            }
            if (!done2 && at >= 60 * 60 * 1000) {              // 1 h: it ends
                done2 = true;
                troubleOn = false;
                m_files = all;
                if (how == "renamed")
                    for (int i : trouble) {
                        m_files[i].name = QString("Renamed field recording %1.bin").arg(i);
                        m_files[i].path = "/nowhere/" + m_files[i].name;
                    }
                if (how != "plain" && how != "stores keep failing" && how != "holders never answer") m_p->setSharedFiles(m_files);
            }
            if (readAt < 0 && m_p->share()->files().size() == n) readAt = at;
            if (troubleOn)                                     // [ed3k-614] every 200 ms, not every 2 s
                for (int i : trouble) lookAtTrouble(i, false);
            if (real.elapsed() - lastLook < 2000) continue;
            QElapsedTimer look;
            look.start();
            for (int i = 0; i < n; ++i)
                if (!confirmedAt.contains(i) && stateOf(m_files[i]) == PublishState::Confirmed) confirmedAt.insert(i, at);
            worstLook = qMax(worstLook, look.elapsed());
            lastLook = real.elapsed();
            if (qEnvironmentVariableIsSet("MX_ED3K_MANY_TRACE")) {
                QMap<QString, int> l;
                for (int i = 0; i < n; ++i) {
                    const PublishInfo pi = m_p->publishInfo(m_files[i]);
                    ++l[QString("%1/%2").arg(int(pi.state)).arg(int(pi.reason))];
                }
                QStringList parts;
                for (auto it = l.cbegin(); it != l.cend(); ++it) parts << QString("%1: %2").arg(it.key()).arg(it.value());
                qInfo("%.0f min: %s; lookups %d (%d of sources)", at / 60000.0, qPrintable(parts.join(", ")),
                      m_p->publisher()->lookupsForTests(), m_p->publisher()->sourceLookupsForTests());
            }
            if (done2 && confirmedAt.size() == n) break;
        }
        const qint64 end = Node::now() - t0;
        clock.on = false;
        // every file confirmed now, none waiting
        QHash<int, int> states;
        QStringList waiting;
        for (int i = 0; i < n; ++i) {
            const PublishInfo pi = m_p->publishInfo(m_files[i]);
            ++states[int(pi.state)];
            if (pi.state != PublishState::Confirmed && waiting.size() < 5)
                waiting << QString("%1 (%2, reason %3, due in %4 s)").arg(m_files[i].name).arg(int(pi.state)).arg(int(pi.reason))
                               .arg(pi.due.isValid() ? QDateTime::currentDateTime().secsTo(pi.due) - Publisher::s_clockShift : -1);
        }
        qint64 last = 0, lastPlain = 0;
        for (auto it = confirmedAt.cbegin(); it != confirmedAt.cend(); ++it) {
            last = qMax(last, it.value());
            if (!trouble.contains(it.key())) lastPlain = qMax(lastPlain, it.value());
        }
        qInfo("%s: %d files, trees read after %.1f min, all confirmed after %.1f min (without the trouble's files %.1f), "
              "%d lookups (%d of sources), most at a time %d, %lld s real, a look at every file's state %lld ms",
              qPrintable(how), n, readAt / 60000.0, last / 60000.0, lastPlain / 60000.0, m_p->publisher()->lookupsForTests(),
              m_p->publisher()->sourceLookupsForTests(), m_p->publisher()->mostRunningForTests(), real.elapsed() / 1000,
              worstLook);
        QVERIFY2(waiting.isEmpty(), qPrintable(QString("not confirmed after %1 min: %2 of %3, e.g. %4")
                                                   .arg(end / 60000).arg(n - states.value(int(PublishState::Confirmed))).arg(n)
                                                   .arg(waiting.join("; "))));
        QCOMPARE(confirmedInTrouble, 0);
        if (how == "stores keep failing") {
            qInfo("trouble files seen waiting after a failed store: %d times as such, %d as \"its turn\"; looked at %d times "
                  "while a router answered their store, %d of them \"its turn\" before any failed", saidFailed, saidTurn,
                  inOwnStore, turnInOwnStore);
            QVERIFY(saidFailed > 0);
            QVERIFY(inOwnStore > 0);
            QCOMPARE(saidTurn, 0);
        }
        // fair: a file without trouble is confirmed within the spread (4 h) and a few minutes
        QVERIFY2(lastPlain <= 4 * 3600 * 1000 + 15 * 60 * 1000, qPrintable(QString::number(lastPlain / 60000.0)));
        // a file whose trouble ended at 1 h: within the 10 min of a retry and a few after it (or the spread's end)
        if (how != "plain") QVERIFY2(last <= qMax<qint64>(lastPlain, 60 * 60 * 1000 + 30 * 60 * 1000), qPrintable(QString::number(last / 60000.0)));
    }

    // A node behind a NAT names two relays in its source records. Which two, and in which order, must not change
    // while the same two hold its reservations: the connections of lookups and downloads that come and go are no new
    // address. Before 6.12 the order followed a hash table of all connections, so that every so often the
    // publisher saw "another address", showed every stored file as waiting again and stored them all again
    // (issue 61)
    void relayOrderIsNoNewAddress()
    {
        Publisher::s_startSpread = 0;
        Router r1, r2;
        Node::Options o;
        o.network = kNet;
        o.assumeClosed = true;                                 // behind a NAT: relays in its records
        o.storeNeedsContacts = 1;
        Node n(Identity::generate(), o);
        auto *sock = new QUdpSocket;
        QVERIFY(sock->bind(QHostAddress::LocalHost, 0));
        n.start(sock);
        n.kad()->addSeed(r1.contact, true);
        n.kad()->addSeed(r2.contact, true);
        QTRY_COMPARE_WITH_TIMEOUT(n.relays().size(), 2, 20000);
        QTemporaryDir dir;
        FakeLibrary lib;
        QList<SharedFile> files;
        for (int i = 0; i < 20; ++i) files << lib.add(QString("Harbour bell %1.bin").arg(i), randomBytes(100 + i));
        ShareIndex share(&lib, dir.path(), nullptr);
        share.setFiles(files);
        QTRY_COMPARE_WITH_TIMEOUT(int(share.files().size()), int(files.size()), 20000);
        Publisher pub(&n, &share);
        pub.filesChanged();
        pub.start();
        const auto allStored = [&] {
            for (const SharedFile &f : std::as_const(files))
                if (!pub.sourceRecord(share.rootOf(f)).stored) return false;
            return true;
        };
        QTRY_VERIFY_WITH_TIMEOUT(allStored(), 30000);
        const QByteArray addr = n.ownAddr().rec().encode();
        QSet<QByteArray> relaySet;
        for (const Contact &c : n.relays()) relaySet.insert(c.id);
        const int stores = pub.sourceLookupsForTests();
        // connections to other nodes come and go, as those of lookups and downloads do; so many that the table of
        // connections grows a few times (its order changes then)
        std::vector<std::unique_ptr<Router>> others;
        for (int i = 0; i < 300; ++i) others.push_back(std::make_unique<Router>());
        int changed = 0, sameRelays = 0;
        QList<QPointer<QuicConn>> conns;
        for (const auto &r : others) {
            QPointer<QuicConn> c;
            n.reach(PeerAddr{r->contact.id, r->contact.ep, {}}, [&](QuicConn *x) { c = x; });
            QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
            conns << c;
            QSet<QByteArray> now;
            for (const Contact &x : n.relays()) now.insert(x.id);
            if (now != relaySet) continue;                     // (a relay lost: an address change indeed)
            ++sameRelays;
            changed += n.ownAddr().rec().encode() != addr;
        }
        for (const QPointer<QuicConn> &c : std::as_const(conns))
            if (c) c->close(CloseNormal);
        QTest::qWait(2500);                                    // two ticks of the publisher
        qInfo("checked with the same relays: %d, another record of our address: %d, source records stored again: %d",
              sameRelays, changed, pub.sourceLookupsForTests() - stores);
        QVERIFY(sameRelays > 250);
        QCOMPARE(changed, 0);
        QCOMPARE(pub.sourceLookupsForTests(), stores);
        QVERIFY(allStored());
    }
};

QTEST_MAIN(TstEd3kPublishMany)
#include "tst_ed3k_publish_many.moc"
