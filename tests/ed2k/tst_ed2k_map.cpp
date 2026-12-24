// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of eD2k (docs/designs/network-maps/ed2k.md) from fake servers on loopback: which server brought what
// for a search, a silent server, a search that is full, the user's files on the server, wild claims, and that reading
// the map sends nothing.
#include "ed2k_core.h"
#include "ed2k_io.h"
#include "ed2k_map.h"
#include "ed2k_opcodes.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_server.h"
#include "ed2k_servermet.h"
#include "ed2k_tags.h"
#include "mx/maps/ed2k_map.h"
#include "test_support.h"

#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>
#include <QtNetwork/QNetworkDatagram>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include <memory>

using namespace mx::ed2k;
using namespace mx::ed2kmap;

namespace {

QByteArray packet(quint8 opcode, const QByteArray &payload)
{
    Writer w;
    w.u8(PROT_EDONKEY).u32(quint32(payload.size() + 1)).u8(opcode);
    return w.data() + payload;
}

// the file number i as a search result
void entry(Writer *w, int i)
{
    QByteArray h(16, '\x11');
    h[0] = char(i);
    w->hash16(h).u32(0x01020304).u16(4662);
    writeTagList(*w, {Tag::makeStr(FT_FILENAME, QStringLiteral("open movie %1.avi").arg(i)), Tag::makeInt(FT_FILESIZE, 1000 + quint64(i))}, false);
}

// A server: TCP (login, search, one page more) when listenTcp() was called, UDP (status, search) on its port + 4
class FakeServer : public QObject {
public:
    quint32 clientId = 5;           // LowID
    quint32 tcpFlags = 0;
    bool answersStatus = true, answersSearch = true;
    QList<int> files, page2;        // what a search finds
    bool endless = false;           // it always has more
    int received = 0;               // packets and datagrams, whatever they are
    quint16 port = 0;

    bool listenTcp()
    {
        for (int i = 0; i < 50; ++i) {
            if (m_tcp.listen(QHostAddress::LocalHost) && m_udp.bind(QHostAddress::LocalHost, quint16(m_tcp.serverPort() + 4))) {
                port = m_tcp.serverPort();
                return true;
            }
            m_tcp.close();
        }
        return false;
    }
    bool listenUdp()
    {
        if (!m_udp.bind(QHostAddress::LocalHost)) return false;
        port = quint16(m_udp.localPort() - 4);
        return true;
    }
    FakeServer()
    {
        connect(&m_tcp, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = m_tcp.nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                connect(s, &QTcpSocket::readyRead, this, [this, s, buf] {
                    *buf += s->readAll();
                    while (buf->size() >= 6) {
                        Reader r(*buf);
                        r.skip(1);
                        const quint32 len = r.u32();
                        if (buf->size() < 5 + int(len)) break;
                        const quint8 op = quint8(buf->at(5));
                        buf->remove(0, 5 + int(len));
                        ++received;
                        onPacket(s, op);
                    }
                });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
        connect(&m_udp, &QUdpSocket::readyRead, this, [this] {
            while (m_udp.hasPendingDatagrams()) {
                const QNetworkDatagram d = m_udp.receiveDatagram();
                ++received;
                const QByteArray data = d.data();
                Reader r(data);
                r.skip(1);
                const quint8 op = r.u8();
                Writer w;
                if (op == OP_GLOBSERVSTATREQ && answersStatus) {
                    w.u8(PROT_EDONKEY).u8(OP_GLOBSERVSTATRES).u32(r.u32()).u32(700).u32(90000).u32(1000).u32(500).u32(800).u32(SRV_UDPFLG_LARGEFILES);
                } else if (op == OP_GLOBSEARCHREQ && answersSearch) {
                    for (int i : std::as_const(files)) {
                        w.u8(PROT_EDONKEY).u8(OP_GLOBSEARCHRES);
                        entry(&w, i);
                    }
                }
                if (!w.data().isEmpty()) m_udp.writeDatagram(w.data(), d.senderAddress(), quint16(d.senderPort()));
            }
        });
    }

private:
    void onPacket(QTcpSocket *s, quint8 op)
    {
        Writer w;
        if (op == OP_LOGINREQUEST) {
            w.u32(clientId).u32(tcpFlags);
            s->write(packet(OP_IDCHANGE, w.data()));
        } else if (op == OP_SEARCHREQUEST || op == OP_QUERY_MORE_RESULT) {
            const QList<int> &l = op == OP_SEARCHREQUEST ? files : page2;
            w.u32(quint32(l.size()));
            for (int i : l) entry(&w, i);
            w.u8(endless || (op == OP_SEARCHREQUEST && !page2.isEmpty()) ? 1 : 0);
            s->write(packet(OP_SEARCHRESULT, w.data()));
        }
    }
    QTcpServer m_tcp;
    QUdpSocket m_udp;
};

ServerInfo serverAt(quint16 port, const QString &name, quint32 users)
{
    ServerInfo s;
    s.ip = ipFromString(QStringLiteral("127.0.0.1"));
    s.port = port;
    s.name = name;
    s.users = users;
    s.files = users * 100;
    s.isStatic = true;
    return s;
}

struct Instance {
    QTemporaryDir dir;
    mxtest::MemSettings settings;
    mxtest::FileLibrary lib;
    mxtest::NullLimiter limiter;
    Ed2kPlugin *plugin = nullptr;
    int hits = 0, done = 0;

    void start(const QList<ServerInfo> &servers, bool connect = true)
    {
        for (const auto &kv : {std::pair<const char *, QVariant>{"ed2k/tcpPort", 0}, {"ed2k/udpPort", 0}, {"ed2k/autoConnect", connect},
                               {"ed2k/autoUpdateServerList", false}, {"ed2k/udpPing", true}, {"ed2k/udpSearch", true},
                               {"ed2k/udpSources", false}, {"ed2k/allowLan", true}, {"ed2k/obfuscation", false},
                               {"ed2k/staticServersOnly", true}, {"ed2k/parallelServerConnects", 1}})
            settings.setValue(QString::fromLatin1(kv.first), kv.second);
        const QString data = QDir(dir.path()).filePath(QStringLiteral("ed2k"));
        QDir().mkpath(data);
        QFile f(QDir(data).filePath(QStringLiteral("server.met")));
        if (f.open(QIODevice::WriteOnly)) f.write(writeServerMet(servers));
        f.close();
        plugin = new Ed2kPlugin(makeSharedCore());
        QObject::connect(plugin, &mx::NetworkPlugin::searchHits, plugin, [this](quint32, const QList<mx::SearchHit> &l) { hits += int(l.size()); });
        QObject::connect(plugin, &mx::NetworkPlugin::searchDone, plugin, [this] { ++done; });
        plugin->init(mxtest::makeContext(&settings, &lib, &limiter, dir.path()));
        plugin->start();
    }
    mx::MapNode node(quint16 port) const
    {
        for (const mx::MapNode &n : plugin->networkMap().nodes)
            if (n.id.endsWith(QLatin1Char(':') + QString::number(port))) return n;
        return {};
    }
    void search(quint32 id, const QString &words)
    {
        mx::SearchQuery q;
        q.id = id;
        q.text = words;
        plugin->search(q);
    }
    ~Instance()
    {
        if (plugin) {
            plugin->stop();
            delete plugin;
        }
    }
};

mx::MapStep stepOf(const mx::MapRun &r, quint16 port)
{
    for (const mx::MapStep &s : r.steps)
        if (s.node.endsWith(QLatin1Char(':') + QString::number(port))) return s;
    return {};
}

qint64 counter(const Ed2kPlugin *p, const QString &name)
{
    for (const mx::MapCounter &c : p->mapCounters())
        if (c.name == name) return c.value;
    return -1;
}

} // namespace

class TstEd2kMap : public QObject {
    Q_OBJECT
private slots:
    void whichServerBroughtWhat()
    {
        FakeServer tcp, overlap, silent;
        QVERIFY(tcp.listenTcp() && overlap.listenUdp() && silent.listenUdp());
        tcp.files = {1, 2, 3, 4, 5, 6};
        tcp.page2 = {7, 8};
        overlap.files = {5, 6, 7, 20, 21};
        silent.answersSearch = false;
        Instance in;
        in.start({serverAt(tcp.port, QStringLiteral("Harbour One"), 9000), serverAt(overlap.port, QStringLiteral("Nordlicht"), 800),
                  serverAt(silent.port, QStringLiteral("Mistral"), 700)});
        QVERIFY(in.plugin->hasMap());
        QTRY_COMPARE_WITH_TIMEOUT(in.node(tcp.port).state, int(LoggedIn), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(in.node(overlap.port).state, int(Answers), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(in.node(silent.port).state, int(Answers), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(in.node(tcp.port).answerMs > 0, 10000);
        const mx::MapNode n = in.node(overlap.port);
        QCOMPARE(n.name, QStringLiteral("Nordlicht"));
        QVERIFY(n.answerMs > 0 && n.heard > 0);
        QCOMPARE(n.size, 90000);
        QCOMPARE(n.extra.value(kUsers).toInt(), 700);
        QCOMPARE(n.extra.value(kSoftFiles).toInt(), 500);
        QCOMPARE(n.extra.value(kCan).toInt(), int(LargeFiles));
        // every row of the list is a node with the same id
        QStringList rows, nodes;
        for (const mx::ServerEntry &e : in.plugin->servers()) rows << e.id;
        for (const mx::MapNode &m : in.plugin->networkMap().nodes) nodes << m.id;
        QCOMPARE(nodes, rows);

        QVERIFY(in.plugin->networkMap().runs.isEmpty());
        in.search(7, QStringLiteral("open movie"));
        QCOMPARE(in.plugin->networkMap().runs.size(), 1);
        QCOMPARE(in.plugin->networkMap().runs.first().ended, 0);
        QTRY_COMPARE_WITH_TIMEOUT(in.done, 1, 30000);
        const mx::MapRun run = in.plugin->networkMap().runs.first();
        QCOMPARE(run.subject, QStringLiteral("open movie"));
        QVERIFY(run.ended >= run.started);
        QCOMPARE(run.steps.size(), 3);
        QCOMPARE(run.asked, 3);
        QCOMPARE(run.answered, 2);
        const mx::MapStep a = stepOf(run, tcp.port), b = stepOf(run, overlap.port), c = stepOf(run, silent.port);
        QVERIFY(a.extra.value(kTcp).toBool() && !b.extra.contains(kTcp));
        QCOMPARE(a.state, int(StepAnswered));
        QCOMPARE(b.state, int(StepAnswered));
        QCOMPARE(c.state, int(StepAsked));          // nothing found or no answer: nobody can tell
        QCOMPARE(a.extra.value(kSent).toInt(), 8);
        QCOMPARE(b.extra.value(kSent).toInt(), 5);
        QVERIFY(!a.extra.contains(kMore));          // the second page was the last one
        QCOMPARE(a.results + b.results + c.results, run.results);
        QCOMPARE(run.results, in.hits);
        QCOMPARE(run.results, 10);
        QCOMPARE(counter(in.plugin, kResults), 10);

        // reading sends nothing, and nothing changes between two reads
        QTest::qWait(2500);
        const int before = tcp.received + overlap.received + silent.received;
        const mx::NetworkMap first = in.plugin->networkMap();
        for (int i = 0; i < 40; ++i) {
            for (int k = 0; k < 20; ++k) {
                QVERIFY(in.plugin->networkMap() == first);
                in.plugin->mapCounters();
            }
            QTest::qWait(50);
        }
        QCOMPARE(tcp.received + overlap.received + silent.received, before);

        in.plugin->forgetMapRuns();
        QVERIFY(in.plugin->networkMap().runs.isEmpty());
    }

    void aFullSearchAsksNobodyElse()
    {
        FakeServer tcp, second;
        QVERIFY(tcp.listenTcp() && second.listenUdp());
        tcp.files = {1, 2, 3};
        tcp.endless = true;
        second.files = {4};
        Instance in;
        in.start({serverAt(tcp.port, QStringLiteral("Harbour One"), 9000), serverAt(second.port, QStringLiteral("Nordlicht"), 800)});
        QTRY_COMPARE_WITH_TIMEOUT(in.node(tcp.port).state, int(LoggedIn), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(in.node(second.port).state, int(Answers), 10000);
        connect(in.plugin, &mx::NetworkPlugin::searchHits, in.plugin, [&in](quint32 id) { in.plugin->searchFull(id); });
        in.search(8, QStringLiteral("open movie"));
        QTRY_COMPARE_WITH_TIMEOUT(in.done, 1, 30000);
        const mx::MapRun run = in.plugin->networkMap().runs.first();
        QCOMPARE(run.steps.size(), 2);
        QCOMPARE(stepOf(run, tcp.port).results, 3);
        QVERIFY(stepOf(run, tcp.port).extra.value(kMore).toBool());
        QCOMPARE(stepOf(run, second.port).state, int(StepNotAsked));
        QCOMPARE(stepOf(run, second.port).asked, 0);
        QCOMPARE(run.asked, 1);
        // cancelled: the run ends too
        in.search(9, QStringLiteral("another"));
        in.plugin->cancelSearch(9);
        QVERIFY(in.plugin->networkMap().runs.first().ended > 0);
    }

    void aServerThatStaysSilent()
    {
        FakeServer dead;
        QVERIFY(dead.listenUdp());
        dead.answersStatus = false;
        ServerInfo s = serverAt(dead.port, QStringLiteral("Lighthouse"), 300);
        s.ping = 45;                       // of an earlier session, or of whoever made the list
        s.lastPingTime = 1700000000;
        Instance in;
        in.start({s}, false);
        QCOMPARE(in.node(dead.port).state, int(NotAsked));
        QCOMPARE(in.node(dead.port).answerMs, -1);
        QCOMPARE(in.node(dead.port).heard, 0);
        QTRY_COMPARE_WITH_TIMEOUT(in.node(dead.port).state, int(NoAnswer), 60000);
        QCOMPARE(in.node(dead.port).answerMs, -1);
        QVERIFY(dead.received >= 2);
        QVERIFY(in.plugin->networkMap().figures.isEmpty());   // not logged in: nothing is known about the files
    }

    void filesOnTheServer_data()
    {
        QTest::addColumn<quint32>("id");
        QTest::addColumn<quint32>("flags");
        QTest::addColumn<quint32>("limit");
        QTest::addColumn<QList<int>>("want");   // offered, waiting, over the limit, too large
        QTest::newRow("LowID, no large files") << 5u << 0u << 0u << QList<int>{200, 50, 0, 1};
        QTest::newRow("HighID, a limit") << 0x0100007fu << quint32(SRV_TCPFLG_LARGEFILES) << 220u << QList<int>{200, 20, 31, 0};
    }
    void filesOnTheServer()
    {
        QFETCH(quint32, id);
        QFETCH(quint32, flags);
        QFETCH(quint32, limit);
        QFETCH(QList<int>, want);
        FakeServer srv;
        QVERIFY(srv.listenTcp());
        srv.answersStatus = false;              // its status would say another limit
        srv.clientId = id;
        srv.tcpFlags = flags;
        ServerInfo s = serverAt(srv.port, QStringLiteral("Harbour One"), 9000);
        s.hardFiles = limit;
        Instance in;
        in.start({s});
        QList<mx::SharedFile> files;
        for (int i = 0; i < 251; ++i) {
            mx::SharedFile f;
            f.name = QStringLiteral("sample %1.bin").arg(i);
            f.size = i == 0 ? Q_INT64_C(5000000000) : 1000 + i;
            f.hashes.ed2k = QByteArray(15, '\x22') + char(i);
            f.hashed = true;
            files << f;
        }
        in.plugin->setSharedFiles(files);
        const qint64 begun = QDateTime::currentMSecsSinceEpoch();
        const auto figure = [&](const QString &k) { return in.plugin->networkMap().figures.value(k, -1).toInt(); };
        QTRY_COMPARE_WITH_TIMEOUT(figure(kOffered), want.at(0), 15000);
        QCOMPARE(figure(kWaiting), want.at(1));
        QCOMPARE(figure(kOverLimit), want.at(2));
        QCOMPARE(figure(kTooLarge), want.at(3));
        QCOMPARE(figure(kLimit), int(limit));
        QCOMPARE(counter(in.plugin, kOffered), want.at(0));
        const qint64 next = in.plugin->networkMap().figures.value(kNextPacket).toLongLong();
        QVERIFY2(next > begun + 55000 && next < QDateTime::currentMSecsSinceEpoch() + 60000, qPrintable(QString::number(next - begun)));
        QTest::qWait(300);
        QCOMPARE(in.plugin->networkMap().figures.value(kNextPacket).toLongLong(), next);   // a point in time
        const mx::MapNode n = in.node(srv.port);
        QCOMPARE(n.extra.value(kLowId).toBool(), id == 5u);
        QVERIFY(n.since >= begun - 15000 && n.since <= QDateTime::currentMSecsSinceEpoch());
        in.plugin->disconnectServer(n.id);
        QVERIFY(in.plugin->networkMap().figures.isEmpty());
        QVERIFY(in.node(srv.port).state != LoggedIn);
    }

    void wildClaims()
    {
        ServerInfo s = serverAt(4661, QString(150, QLatin1Char('x')) + QStringLiteral("\n\t\x01") + QString(100, QLatin1Char('y')), 0xFFFFFFFFu);
        s.files = 0xFFFFFFFFu;
        s.ping = 0xFFFFFFFFu;
        ServerInfo noName = serverAt(4662, QString(), 0);
        Instance in;
        in.start({s, noName}, false);
        const mx::MapNode n = in.node(4661);
        QCOMPARE(n.extra.value(kUsers).toLongLong(), Q_INT64_C(4294967295));
        QCOMPARE(n.size, Q_INT64_C(4294967295));
        QCOMPARE(n.answerMs, -1);
        QVERIFY(n.name.size() <= mx::kMapTextMax && !n.name.contains(QLatin1Char('\n')) && !n.name.contains(QChar(1)));
        QVERIFY(in.node(4662).name.isEmpty());          // its address is no name: the view can hide it
        QVERIFY(!in.node(4662).extra.contains(kUsers));
        QCOMPARE(in.node(4662).size, -1);
    }

    void noMoreThanTheLimit()
    {
        Instance in;
        in.start({serverAt(4661, QStringLiteral("first"), 1)}, false);
        for (int i = 0; i < mx::kMapMaxNodes + 4; ++i)
            in.plugin->addServer(QStringLiteral("127.1.%1.%2:4661").arg(i / 250).arg(i % 250 + 1), QStringLiteral("added"));
        QElapsedTimer t;
        t.start();
        const mx::NetworkMap m = in.plugin->networkMap();
        qInfo("%lld nodes read in %lld ms", qint64(m.nodes.size()), t.elapsed());
        QCOMPARE(m.nodes.size(), mx::kMapMaxNodes);
        QCOMPARE(m.nodesLeftOut, 5);
    }

    void theRecorder()
    {
        SearchRecorder r;
        const QString s1 = QStringLiteral("192.0.2.1:4661"), s2 = QStringLiteral("192.0.2.2:4661");
        for (quint32 i = 1; i <= 7; ++i) r.begin(i, QStringLiteral("words %1").arg(i), {s1}, false);
        QCOMPARE(r.runs().size(), mx::kMapUserRuns);
        QCOMPARE(r.runs().first().subject, QStringLiteral("words 7"));
        r.answered(7, s2, false, 4, 1);           // a late answer of a server that this search did not ask
        QCOMPARE(r.runs().first().steps.size(), 2);
        QCOMPARE(r.runs().first().results, 1);
        QCOMPARE(r.runs().first().asked, 0);
        r.asked(7, s1, false);
        r.answered(7, s1, false, 0, 0);
        QCOMPARE(r.runs().first().steps.first().state, int(StepNothing));
        r.done(7);
        r.answered(7, s1, false, 3, 3);           // the run has ended: only counted
        QCOMPARE(r.runs().first().results, 1);
        r.begin(8, QStringLiteral("of the program"), {s1}, true);
        r.answered(8, s1, false, 5, 5);
        QCOMPARE(r.runs().first().subject, QStringLiteral("words 7"));
        QCOMPARE(r.results(), 9);
        r.forget();
        r.asked(6, s1, false);                    // a search that runs while the history is cleared
        QVERIFY(r.runs().isEmpty());
    }
};

QTEST_GUILESS_MAIN(TstEd2kMap)
#include "tst_ed2k_map.moc"
