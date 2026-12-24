// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of Soulseek (mx/maps/soulseek_map.h): made from users and a server on 127.0.0.1. Who answered and when,
// the place in the search tree, the counter for all three ways a search of somebody comes in, what the connections are
// for, and that reading the map sends nothing.
#include "soulseek_node.h"
#include "slsk_source.h"
#include "slsk_upload.h"

#include "mx/maps/soulseek_map.h"

#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

using namespace slsktest;
namespace k = mx::keys;
namespace sm = mx::slskmap;

namespace {
void ask(Node &n, const QString &text, quint32 id = 1, bool background = false, int maxResults = 2000)
{
    mx::SearchQuery q;
    q.id = id;
    q.text = text;
    q.background = background;
    q.maxResults = maxResults;
    n.plugin.search(q);
}

struct Says {                                        // what a user answers
    QStringList paths;
    bool slot = false;
    quint32 speed = 0, queue = 0;
};
// a user of another program: connects to our port and brings an answer. `from`: another address of this computer
struct Stranger {
    QTcpSocket sock;
    bool ok = false;
    Stranger(Node &to, const QString &name, quint32 token, const Says &a, const QString &from = QString())
    {
        if (!from.isEmpty() && !sock.bind(QHostAddress(from))) return;
        sock.connectToHost(QHostAddress::LocalHost, to.plugin.port());
        if (!sock.waitForConnected(3000)) return;
        Writer w;
        w.str(name).u32(token).u32(quint32(a.paths.size()));
        for (const QString &p : a.paths) {
            mx::SharedFile f;
            f.path = p;
            f.size = 5000;
            writeFile(w, p.toUtf8(), f);
        }
        w.u8(a.slot ? 1 : 0).u32(a.speed).u32(a.queue).u32(0).u32(0);
        sock.write(frame8(1, Writer().str(name).str(QStringLiteral("P")).u32(0).d) + frame32(peer::SearchResponse, deflateZ(w.d)));
        sock.flush();
        ok = true;
    }
};
const QString kFits = QStringLiteral("Music\\field recordings %1.flac");

const mx::MapNode *nodeOf(const mx::NetworkMap &m, const QString &user)
{
    for (const mx::MapNode &n : m.nodes) if (n.name == user) return &n;
    return nullptr;
}
const mx::MapNode *ofKind(const mx::NetworkMap &m, int kind)
{
    for (const mx::MapNode &n : m.nodes) if (n.kind == kind) return &n;
    return nullptr;
}
const mx::MapStep *stepOf(const mx::MapRun &r, const QString &user)
{
    for (const mx::MapStep &s : r.steps) if (s.node == user) return &s;
    return nullptr;
}
int source(const mx::NetworkMap &m) { return m.figures.value(sm::figure::SearchSource).toInt(); }
qint64 counterOf(const Node &n, QLatin1StringView name)
{
    for (const mx::MapCounter &c : n.plugin.mapCounters()) if (c.name == name) return c.value;
    return -1;
}
QByteArray searchBody(const QString &user, quint32 token, const QString &terms) { return Writer().str(user).u32(token).str(terms).d; }
}

class TestSoulseekMap : public QObject {
    Q_OBJECT
private slots:
    void theServer()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        QVERIFY(a.plugin.hasMap());
        // no account: nothing to show, nothing listens
        a.settings.setValue(k::soulseek::UserName, QString());
        a.plugin.start();
        mx::NetworkMap m = a.plugin.networkMap();
        QVERIFY(m.nodes.isEmpty() && m.runs.isEmpty());
        QVERIFY(!m.figures.contains(sm::figure::UserName));
        a.plugin.stop();

        a.settings.setValue(k::soulseek::UserName, QStringLiteral("alice"));
        a.addFile(QStringLiteral("Films/one.mkv"), gnuttest::makeTestData(5000, 1));
        a.addFile(QStringLiteral("Films/two.mkv"), gnuttest::makeTestData(5000, 2));
        a.share();
        const qint64 before = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(a.up());
        QTRY_COMPARE(srv.users[QStringLiteral("alice")].files, 2u);
        m = a.plugin.networkMap();
        QCOMPARE(m.net, mx::Net::Soulseek);
        QCOMPARE(m.nodes.size(), 1);
        QCOMPARE(m.nodes.first().id, a.plugin.servers().first().id);      // one row with the server of the list
        QCOMPARE(m.nodes.first().kind, int(sm::Server));
        QCOMPARE(m.nodes.first().state, int(sm::LoggedIn));
        QVERIFY(m.nodes.first().since >= before && m.nodes.first().since <= QDateTime::currentMSecsSinceEpoch());
        QCOMPARE(m.figures.value(sm::figure::UserName).toString(), QStringLiteral("alice"));
        QCOMPARE(m.figures.value(sm::figure::Files).toInt(), 2);
        QCOMPARE(m.figures.value(sm::figure::Folders).toInt(), 1);
        QVERIFY(!m.figures.contains(sm::figure::Reached));                // nobody came yet: not known
        QVERIFY(m == a.plugin.networkMap());                              // no ages in it: the same a moment later
        a.plugin.disconnectServer(QString());
        m = a.plugin.networkMap();
        QCOMPARE(m.nodes.size(), 1);
        QCOMPARE(m.nodes.first().state, int(sm::NotLoggedIn));
        QCOMPARE(source(m), int(sm::NotAsked));
        QVERIFY(!m.figures.contains(sm::figure::Files));
    }

    void whoAnswered()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        QVERIFY(a.up());
        ask(a, QStringLiteral("  Field   recordings"));
        QTRY_COMPARE(srv.searches.size(), 1);
        const quint32 token = srv.lastToken;
        QCOMPARE(a.plugin.networkMap().runs.size(), 1);
        QVERIFY(a.plugin.networkMap().runs.first().steps.isEmpty());

        const Stranger bob(a, QStringLiteral("bob"), token, {{kFits.arg(1), kFits.arg(2), QStringLiteral("Music\\other.flac")}, true, 1 << 20, 0});
        QVERIFY(bob.ok);
        QTRY_COMPARE(a.plugin.networkMap().runs.first().steps.size(), 1);
        QTest::qWait(700);
        const Stranger carol(a, QStringLiteral("carol"), token, {{kFits.arg(1)}, false, 0, 19});
        const Stranger dave(a, QStringLiteral("dave"), token, {{kFits.arg(1)}, false, 5000, 4000000000u});
        const Stranger erin(a, QStringLiteral("erin"), token, {{QStringLiteral("Music\\nothing like it.flac")}, true, 5000, 0});
        QTRY_COMPARE(a.plugin.networkMap().runs.first().answered, 4);
        // the same user again: the engine takes one answer from a user and address
        const Stranger again(a, QStringLiteral("bob"), token, {{kFits.arg(3)}, true, 9, 9});
        // an answer to no search of ours
        const Stranger wrong(a, QStringLiteral("frank"), token + 1, {{kFits.arg(1)}, true, 9, 9});
        QTest::qWait(400);

        mx::NetworkMap m = a.plugin.networkMap();
        mx::MapRun r = m.runs.first();
        QCOMPARE(r.subject, QStringLiteral("Field recordings"));
        QCOMPARE(r.answered, 4);
        QCOMPARE(r.results, 4);
        QCOMPARE(r.steps.size(), 3);
        QCOMPARE(r.stepsLeftOut, 0);
        QCOMPARE(m.figures.value(sm::figure::NothingFits).toMap().value(r.id).toInt(), 1);
        const mx::MapStep *b = stepOf(r, QStringLiteral("bob")), *c = stepOf(r, QStringLiteral("carol")), *d = stepOf(r, QStringLiteral("dave"));
        QVERIFY(b && c && d);
        QCOMPARE(b->results, 2);
        QCOMPARE(b->state, int(sm::FreeSlot));
        QCOMPARE(b->extra.value(sm::answer::Speed).toLongLong(), qint64(1 << 20));
        QCOMPARE(c->state, int(sm::ShortQueue));
        QCOMPARE(c->extra.value(sm::answer::Speed).toLongLong(), 0);
        QCOMPARE(d->state, int(sm::LongQueue));
        QCOMPARE(d->extra.value(sm::answer::Waiting).toInt(), 1000000);   // a wild claim has an end
        QVERIFY(b->answered >= r.started);
        QVERIFY2(c->answered - b->answered >= 600 && c->answered - b->answered < 5000, qPrintable(QString::number(c->answered - b->answered)));
        // the connections: what they brought last, under a name nobody checked
        const mx::MapNode *n = nodeOf(m, QStringLiteral("carol"));
        QVERIFY(n);
        QCOMPARE(n->kind, int(sm::Connection));
        QCOMPARE(n->state, int(sm::AnsweredYou));
        QVERIFY(n->inbound && n->since > 0);
        QVERIFY(n->extra.value(sm::extra::Claimed).toBool());
        QVERIFY(!n->extra.contains(sm::extra::ThroughServer));
        QCOMPARE(n->address, QStringLiteral("127.0.0.1:%1").arg(carol.sock.localPort()));
        QVERIFY(m.figures.value(sm::figure::Reached).toBool());

        // the same name from another address: one dot (where this computer has a second address)
        const Stranger moved(a, QStringLiteral("bob"), token, {{kFits.arg(4), kFits.arg(5)}, false, 7, 30}, QStringLiteral("127.0.0.2"));
        if (moved.ok) {
            QTRY_COMPARE(a.plugin.networkMap().runs.first().results, 6);
            r = a.plugin.networkMap().runs.first();
            QCOMPARE(r.steps.size(), 3);
            QCOMPARE(r.answered, 4);
            QCOMPARE(stepOf(r, QStringLiteral("bob"))->results, 4);
            QCOMPARE(stepOf(r, QStringLiteral("bob"))->state, int(sm::FreeSlot));
        }
        QTRY_VERIFY_WITH_TIMEOUT(a.plugin.networkMap().runs.first().ended > 0, 8000);
        QVERIFY(a.plugin.networkMap().runs.first().ended - r.started >= a.plugin.timing.searchMs);
    }

    void aFullListIsSaid()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        QVERIFY(a.up());
        ask(a, QStringLiteral("field recordings"), 1, false, 1);           // the engine takes twice as many
        QTRY_COMPARE(srv.searches.size(), 1);
        const Stranger bob(a, QStringLiteral("bob"), srv.lastToken, {{kFits.arg(1), kFits.arg(2)}, true, 1, 0});
        QTRY_COMPARE(a.plugin.networkMap().runs.first().steps.size(), 1);
        const Stranger carol(a, QStringLiteral("carol"), srv.lastToken, {{kFits.arg(1)}, true, 1, 0});
        QTRY_COMPARE(a.plugin.networkMap().runs.first().stepsLeftOut, 1);
        QCOMPARE(a.plugin.networkMap().runs.first().steps.size(), 1);
    }

    void theLastSearches()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        QVERIFY(a.up());
        for (quint32 i = 1; i <= 7; ++i) ask(a, QStringLiteral("ubuntu %1").arg(i), i);
        QTRY_COMPARE(srv.searches.size(), 7);
        const quint32 seventh = srv.lastToken;
        ask(a, QStringLiteral("debian netinst"), 20, true);                // the program's own: not the user's
        QTRY_COMPARE(srv.wishes.size(), 1);
        mx::NetworkMap m = a.plugin.networkMap();
        QCOMPARE(m.runs.size(), mx::kMapUserRuns);
        QCOMPARE(m.runs.first().subject, QStringLiteral("ubuntu 7"));
        QCOMPARE(m.runs.last().subject, QStringLiteral("ubuntu 3"));
        a.plugin.cancelSearch(6);                                          // the tab was closed: what came stays
        m = a.plugin.networkMap();
        QCOMPARE(m.runs.size(), mx::kMapUserRuns);
        QVERIFY(m.runs.first().ended == 0 && m.runs.at(1).ended > 0);
        a.plugin.forgetMapRuns();                                          // the search history was cleared
        QVERIFY(a.plugin.networkMap().runs.isEmpty());
        QSignalSpy hits(&a.plugin, &mx::NetworkPlugin::searchHits);        // the search itself goes on
        const Stranger late(a, QStringLiteral("bob"), seventh, {{QStringLiteral("x\\ubuntu 7.iso")}, true, 1, 0});
        QTRY_COMPARE(hits.size(), 1);
        QVERIFY(a.plugin.networkMap().runs.isEmpty());
    }

    // the three ways a search of somebody comes in: from the parent, wrapped by the server, from the server directly
    void theSearchTree()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node b(QStringLiteral("bob"), srv);
        b.addFile(QStringLiteral("iso/ubuntu desktop.iso"), gnuttest::makeTestData(5000, 1));
        QVERIFY(b.up());
        QCOMPARE(source(b.plugin.networkMap()), int(sm::NotAsked));        // nothing shared
        b.share();
        QTRY_COMPARE(srv.users[QStringLiteral("bob")].noParent, 1);
        QCOMPARE(source(b.plugin.networkMap()), int(sm::Nobody));
        QVERIFY(!b.plugin.networkMap().figures.contains(sm::figure::Level));
        QCOMPARE(counterOf(b, sm::counter::Passed), 0);

        const QString words = QStringLiteral("very private words");
        srv.send(QStringLiteral("bob"), srv::FileSearch, searchBody(QStringLiteral("erin"), 5, words));
        QTRY_COMPARE(counterOf(b, sm::counter::Passed), 1);
        QCOMPARE(source(b.plugin.networkMap()), int(sm::FromServer));
        srv.send(QStringLiteral("bob"), srv::EmbeddedMessage, Writer().u8(dist::Search).u32(49).d + searchBody(QStringLiteral("erin"), 6, words));
        QTRY_COMPARE(counterOf(b, sm::counter::Passed), 2);
        srv.send(QStringLiteral("bob"), srv::FileSearch, searchBody(QStringLiteral("bob"), 7, words));   // our own one, back
        srv.send(QStringLiteral("bob"), srv::FileSearch, searchBody(QStringLiteral("erin"), 8, QStringLiteral("ubuntu desktop")));
        QTRY_COMPARE(counterOf(b, sm::counter::Matched), 1);
        QCOMPARE(counterOf(b, sm::counter::Passed), 3);

        QTcpServer port;
        QVERIFY(port.listen(QHostAddress::LocalHost, 0));
        srv.send(QStringLiteral("bob"), srv::PossibleParents, Writer().u32(1).str(QStringLiteral("carol")).u32(0x7f000001).u32(port.serverPort()).d);
        QVERIFY(QTest::qWaitFor([&] { return port.hasPendingConnections(); }, 5000));
        const std::unique_ptr<QTcpSocket> s(port.nextPendingConnection());
        s->write(frame8(dist::BranchLevel, Writer().u32(4).d) + frame8(dist::BranchRoot, Writer().str(QStringLiteral("quietriver")).d));
        QTRY_VERIFY(nodeOf(b.plugin.networkMap(), QStringLiteral("carol")));
        QTRY_COMPARE(nodeOf(b.plugin.networkMap(), QStringLiteral("carol"))->extra.value(sm::extra::Level).toInt(), 4);
        mx::NetworkMap m = b.plugin.networkMap();
        const mx::MapNode *c = nodeOf(m, QStringLiteral("carol"));
        const QString id = c->id;
        QCOMPARE(c->state, int(sm::Candidate));
        QVERIFY(!ofKind(m, sm::Parent) && !ofKind(m, sm::BranchTop));

        const QByteArray one = frame8(dist::Search, Writer().u32(49).d + searchBody(QStringLiteral("erin"), 9, words));
        s->write(one + one);
        QTRY_COMPARE(counterOf(b, sm::counter::Passed), 5);
        m = b.plugin.networkMap();
        QCOMPARE(source(m), int(sm::FromParent));
        c = ofKind(m, sm::Parent);
        QVERIFY(c);
        QCOMPARE(c->id, id);                                               // the same connection, the same row
        QCOMPARE(c->name, QStringLiteral("carol"));
        QCOMPARE(c->state, int(sm::Searches));
        QCOMPARE(c->extra.value(sm::extra::Level).toInt(), 4);
        QCOMPARE(m.figures.value(sm::figure::Level).toInt(), 5);
        QVERIFY(ofKind(m, sm::BranchTop));
        QCOMPARE(ofKind(m, sm::BranchTop)->name, QStringLiteral("quietriver"));
        QVERIFY(ofKind(m, sm::BranchTop)->address.isEmpty());

        // the parent moves; at the top of its branch it is the top itself
        s->write(frame8(dist::BranchLevel, Writer().u32(0).d) + frame8(dist::BranchRoot, Writer().str(QStringLiteral("carol")).d));
        QTRY_COMPARE(b.plugin.networkMap().figures.value(sm::figure::Level).toInt(), 1);
        QTRY_VERIFY(!ofKind(b.plugin.networkMap(), sm::BranchTop));
        // the words of others are nowhere
        QString all;
        QDebug(&all) << m.figures;
        for (const mx::MapNode &n : m.nodes) all += n.id + n.name + n.address + QStringList(n.extra.keys()).join(QLatin1Char(' '));
        QVERIFY(!all.contains(QLatin1String("private")) && !all.contains(QLatin1String("erin")));
        QVERIFY(m.runs.isEmpty());

        s->disconnectFromHost();
        QTRY_VERIFY(!ofKind(b.plugin.networkMap(), sm::Parent));
        QVERIFY(!b.plugin.networkMap().figures.contains(sm::figure::Level));
        QVERIFY(source(b.plugin.networkMap()) != int(sm::FromParent));
    }

    // bob cannot reach alice's port: she connects to him because he asked through the server
    void aConnectionTheServerArranged()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        srv.unreachable << QStringLiteral("alice");
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        b.addFile(QStringLiteral("Music/field recordings.flac"), gnuttest::makeTestData(5000, 1));
        b.share();
        QVERIFY(a.up() && b.up());
        QTRY_COMPARE(srv.users[QStringLiteral("bob")].files, 1u);
        ask(a, QStringLiteral("field recordings"));
        QTRY_VERIFY_WITH_TIMEOUT(!a.plugin.networkMap().runs.isEmpty() && a.plugin.networkMap().runs.first().steps.size() == 1, 8000);
        const mx::NetworkMap ma = a.plugin.networkMap(), mb = b.plugin.networkMap();
        const mx::MapNode *atAlice = nodeOf(ma, QStringLiteral("bob")), *atBob = nodeOf(mb, QStringLiteral("alice"));
        QVERIFY(atAlice && atBob);
        QVERIFY(!atAlice->inbound && atAlice->extra.value(sm::extra::ThroughServer).toBool());
        QCOMPARE(atAlice->state, int(sm::AnsweredYou));
        QVERIFY(atBob->inbound && atBob->extra.value(sm::extra::ThroughServer).toBool());
        QCOMPARE(atBob->state, int(sm::YourAnswer));
    }

    void obfuscatedAndFiles()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        srv.onlyObfuscatedPorts = false;
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        for (Node *n : {&a, &b}) n->settings.setValue(k::soulseek::Obfuscation, true);
        const QByteArray data = gnuttest::makeTestData(3000000, 7);
        b.addFile(QStringLiteral("Music/field recordings.flac"), data);
        b.limiter.upBps = 1000000;                                         // some seconds
        b.share();
        QVERIFY(a.up() && b.up());
        QTRY_COMPARE(srv.users[QStringLiteral("bob")].files, 1u);
        mx::SearchSource src;
        src.net = src.user.net = mx::Net::Soulseek;
        src.user.id = src.user.name = QStringLiteral("bob");
        src.extra.insert(QStringLiteral("path"), QStringLiteral("OctoMX\\Music\\field recordings.flac"));
        gnuttest::MemDownloader d(data.size());
        const std::unique_ptr<mx::RangeSource> from(a.plugin.openSource(QStringLiteral("d1"), {}, data.size(), src));
        d.addSource(from.get());
        const auto fileOf = [](const mx::NetworkMap &m, int state) -> const mx::MapNode * {
            for (const mx::MapNode &n : m.nodes) if (n.state == state && n.kind == sm::Connection) return &n;
            return nullptr;
        };
        QTRY_VERIFY_WITH_TIMEOUT(d.received() > 100000, 15000);
        const mx::NetworkMap ma = a.plugin.networkMap(), mb = b.plugin.networkMap();
        const mx::MapNode *in = fileOf(ma, sm::FileIn), *out = fileOf(mb, sm::FileOut);
        QVERIFY(in && out);
        QCOMPARE(in->name, QStringLiteral("bob"));
        QCOMPARE(out->name, QStringLiteral("alice"));
        for (const mx::MapNode *n : {in, out}) {
            QCOMPARE(n->extra.value(sm::extra::File).toString(), QStringLiteral("field recordings.flac"));
            QVERIFY(!n->id.isEmpty() && !n->address.isEmpty());
            QVERIFY(n->since > 0);
            QVERIFY(!n->extra.contains(sm::extra::Obfuscated));            // files go plain
        }
        QCOMPARE(in->inbound, !out->inbound);
        const mx::MapNode *talk = fileOf(ma, sm::AboutFiles);
        QVERIFY(talk);
        QVERIFY(talk->extra.value(sm::extra::Obfuscated).toBool());
        QVERIFY(talk->id != in->id);
        QVERIFY(QTest::qWaitFor([&] { return d.done(); }, 20000));
        from->close();
        QVERIFY(!fileOf(a.plugin.networkMap(), sm::FileIn));
    }

    // with a server, a parent, a user with an answer and a search running: many reads, and no byte leaves
    void readingSendsNothing()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        a.addFile(QStringLiteral("iso/ubuntu desktop.iso"), gnuttest::makeTestData(5000, 1));
        a.share();
        QVERIFY(a.up());
        QTRY_COMPARE(srv.users[QStringLiteral("alice")].noParent, 1);
        QTcpServer port;
        QVERIFY(port.listen(QHostAddress::LocalHost, 0));
        srv.send(QStringLiteral("alice"), srv::PossibleParents, Writer().u32(1).str(QStringLiteral("carol")).u32(0x7f000001).u32(port.serverPort()).d);
        QVERIFY(QTest::qWaitFor([&] { return port.hasPendingConnections(); }, 5000));
        const std::unique_ptr<QTcpSocket> s(port.nextPendingConnection());
        s->write(frame8(dist::BranchLevel, Writer().u32(0).d) + frame8(dist::Search, Writer().u32(49).d + searchBody(QStringLiteral("erin"), 9, QStringLiteral("nothing"))));
        QTRY_VERIFY(ofKind(a.plugin.networkMap(), sm::Parent));
        ask(a, QStringLiteral("field recordings"));
        QTRY_COMPARE(srv.searches.size(), 1);
        const Stranger bob(a, QStringLiteral("bob"), srv.lastToken, {{kFits.arg(1)}, true, 1 << 20, 0});
        QTRY_VERIFY(nodeOf(a.plugin.networkMap(), QStringLiteral("bob")));
        QTest::qWait(1500);                                                // (what the login and the parent still have to say)
        QTRY_VERIFY(s->bytesAvailable() > 0);
        s->readAll();
        const int seen = int(srv.seen.size()), links = a.plugin.linkCount();
        const qint64 up = a.limiter.total(mx::RateLimiter::Up);
        QElapsedTimer t;
        t.start();
        a.plugin.setMapWatched(true);
        for (int i = 0; i < 1000; ++i) {
            QVERIFY(!a.plugin.networkMap().nodes.isEmpty());
            QVERIFY(!a.plugin.mapCounters().isEmpty());
        }
        const qint64 ms = t.elapsed();
        QTest::qWait(600);
        a.plugin.setMapWatched(false);
        QCOMPARE(int(srv.seen.size()), seen);
        QCOMPARE(a.plugin.linkCount(), links);
        QCOMPARE(a.limiter.total(mx::RateLimiter::Up), up);
        QCOMPARE(s->bytesAvailable(), 0);
        QVERIFY(!port.hasPendingConnections());
        QVERIFY2(ms < 5000, qPrintable(QStringLiteral("1000 reads took %1 ms").arg(ms)));
    }
};

QTEST_GUILESS_MAIN(TestSoulseekMap)
#include "tst_soulseek_map.moc"
