// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-11] What the shared files look like to an eD2k server (issue #39: files of a firewalled user
// hardly found from eMule): fake servers on loopback record every OP_OFFERFILES.
//  * a LowID offers every shared file, 200 per packet as eMule, with client ID 0 / port 0, or the
//    "complete file" ID 0xFBFBFBFB / 0xFBFB of newer servers, name, size and type;
//  * after a reconnect the whole list is offered again;
//  * of two servers tried side by side, the one with more users is kept even when a small one answers
//    the login first (eMule's automatic search asks the server only when it is a big one).
#include "ed2k_core.h"
#include "ed2k_connection.h"
#include "mx/net_policy.h"
#include "ed2k_opcodes.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_peer.h"
#include "ed2k_server.h"
#include "ed2k_servermet.h"
#include "ed2k_tags.h"
#include "ed2k_io.h"
#include "test_support.h"

#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QTemporaryDir>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QtTest>

#include <memory>

using namespace mx::ed2k;

namespace {

bool waitFor(const std::function<bool()> &pred, int ms)
{
    QElapsedTimer t;
    t.start();
    while (!pred()) {
        if (t.elapsed() > ms) return false;
        QTest::qWait(20);
    }
    return true;
}

QByteArray packet(quint8 opcode, const QByteArray &payload)
{
    QByteArray d;
    d.append(char(PROT_EDONKEY));
    const quint32 len = quint32(payload.size() + 1);
    for (int i = 0; i < 4; ++i) d.append(char((len >> (8 * i)) & 0xff));
    d.append(char(opcode));
    d.append(payload);
    return d;
}

struct Offer {
    QByteArray hash;
    quint32 id = 0;
    quint16 port = 0;
    QString name;
    quint64 size = 0;
};

// A fake eD2k server: answers a login after `delayMs` with the given client ID and TCP flags, and
// keeps every file of every OP_OFFERFILES it gets (packed ones inflated).
class FakeServer : public QObject {
public:
    int delayMs = 0;
    quint32 clientId = 5;   // LowID
    QString refuse;          // [iss-11] a server message, then the connection is closed instead of the login
    int dropAfterMs = -1;    // [iss-11] closes the connection this long after accepting the login
    quint16 callbackTo = 0;  // [iss-11] H1 (from the review's probe): OP_CALLBACKREQUESTED for 127.0.0.1:callbackTo
    int callbackAfterMs = 4000;
    QString welcome;         // [iss-11] L4 a server message sent with the accepted login, before the ID
    quint32 tcpFlags = 0;
    int logins = 0;
    QList<QList<Offer>> offers;
    QList<QTcpSocket *> sockets;

    bool listen() { return m_tcp.listen(QHostAddress::LocalHost); }
    quint16 port() const { return m_tcp.serverPort(); }
    FakeServer()
    {
        connect(&m_tcp, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = m_tcp.nextPendingConnection()) {
                sockets << s;
                auto buf = std::make_shared<QByteArray>();
                connect(s, &QTcpSocket::readyRead, this, [this, s, buf] {
                    *buf += s->readAll();
                    while (buf->size() >= 6) {
                        const quint8 proto = quint8(buf->at(0));
                        quint32 len = 0;
                        for (int i = 0; i < 4; ++i) len |= quint32(quint8(buf->at(1 + i))) << (8 * i);
                        if (buf->size() < 5 + int(len)) break;
                        const quint8 op = quint8(buf->at(5));
                        QByteArray payload = buf->mid(6, int(len) - 1);
                        buf->remove(0, 5 + int(len));
                        if (proto == PROT_PACKED) {
                            QByteArray z;
                            const quint32 big = 16 * 1024 * 1024;
                            for (int i = 3; i >= 0; --i) z.append(char((big >> (8 * i)) & 0xff));
                            payload = qUncompress(z + payload);
                        }
                        onPacket(s, op, payload);
                    }
                });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
    }
    void dropAll()
    {
        for (QTcpSocket *s : std::as_const(sockets))
            if (s) s->abort();
        sockets.clear();
    }
    int offeredFiles() const
    {
        int n = 0;
        for (const auto &o : offers) n += int(o.size());
        return n;
    }

private:
    void onPacket(QTcpSocket *s, quint8 op, const QByteArray &p)
    {
        if (op == OP_LOGINREQUEST) {
            ++logins;
            QPointer<QTcpSocket> ps(s);
            if (!refuse.isEmpty()) {
                Writer m;
                m.str16(refuse);
                s->write(packet(OP_SERVERMESSAGE, m.data()));
                s->flush();
                QTimer::singleShot(100, this, [ps] { if (ps) ps->disconnectFromHost(); });
                return;
            }
            QTimer::singleShot(delayMs, this, [this, ps] {
                if (!ps) return;
                if (!welcome.isEmpty()) {
                    Writer m;
                    m.str16(welcome);
                    ps->write(packet(OP_SERVERMESSAGE, m.data()));
                }
                Writer w;
                w.u32(clientId).u32(tcpFlags);
                ps->write(packet(OP_IDCHANGE, w.data()));
                if (callbackTo) {
                    Writer cb;
                    cb.u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(callbackTo);
                    QTimer::singleShot(callbackAfterMs, this, [ps, cb] { if (ps) ps->write(packet(OP_CALLBACKREQUESTED, cb.data())); });
                }
                if (dropAfterMs >= 0) QTimer::singleShot(dropAfterMs, this, [ps] { if (ps) ps->disconnectFromHost(); });
            });
            return;
        }
        if (op != OP_OFFERFILES) return;
        Reader r(p);
        const quint32 n = r.u32();
        QList<Offer> list;
        for (quint32 i = 0; i < n && r.ok(); ++i) {
            Offer o;
            o.hash = r.bytes(16);
            o.id = r.u32();
            o.port = r.u16();
            TagList tags;
            if (!readTagList(r, &tags)) break;
            for (const Tag &t : tags) {
                if (t.id == FT_FILENAME) o.name = t.str;
                else if (t.id == FT_FILESIZE) o.size |= t.num;
                else if (t.id == FT_FILESIZE_HI) o.size |= t.num << 32;
            }
            list << o;
        }
        offers << list;
    }
    QTcpServer m_tcp;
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
    std::shared_ptr<Ed2kCore> core;
    Ed2kPlugin *plugin = nullptr;
    QStringList log;

    void start(const QList<ServerInfo> &servers)
    {
        for (const auto &kv : {std::pair<const char *, QVariant>{"ed2k/tcpPort", 0}, {"ed2k/udpPort", 0}, {"ed2k/autoConnect", true},
                               {"ed2k/autoUpdateServerList", false}, {"ed2k/udpPing", false}, {"ed2k/udpSearch", false},
                               {"ed2k/udpSources", false}, {"ed2k/allowLan", true}, {"ed2k/obfuscation", false},
                               {"ed2k/staticServersOnly", true}, {"ed2k/parallelServerConnects", 2}})
            settings.setValue(QString::fromLatin1(kv.first), kv.second);
        const QString data = QDir(dir.path()).filePath(QStringLiteral("ed2k"));
        QDir().mkpath(data);
        QFile f(QDir(data).filePath(QStringLiteral("server.met")));
        if (f.open(QIODevice::WriteOnly)) f.write(writeServerMet(servers));
        f.close();
        core = makeSharedCore();
        plugin = new Ed2kPlugin(core);
        QObject::connect(plugin, &mx::NetworkPlugin::logMessage, plugin, [this](const QString &m) { log << m; });
        plugin->init(mxtest::makeContext(&settings, &lib, &limiter, dir.path()));
        plugin->start();
    }
    ~Instance()
    {
        if (plugin) {
            plugin->stop();
            delete plugin;
        }
    }
};

QList<mx::SharedFile> makeFiles(int n)
{
    QList<mx::SharedFile> out;
    for (int i = 0; i < n; ++i) {
        mx::SharedFile f;
        f.name = QStringLiteral("generated sample %1.bin").arg(i, 4, 10, QLatin1Char('0'));
        f.size = 1000 + i;
        QByteArray h(16, '\0');
        h[0] = char(i & 0xff);
        h[1] = char((i >> 8) & 0xff);
        h[15] = 0x5a;
        f.hashes.ed2k = h;
        f.hashed = true;
        out << f;
    }
    return out;
}

} // namespace

class TstEd2kPublish : public QObject {
    Q_OBJECT
private slots:
    void init()
    {
        ServerManager::s_offerEveryMs = 2000;           // the pace is checked in offersAMinuteApart
        Ed2kConnection::foldLoopbackForTests(true);     // [iss-14] callback targets 127.x.y.z reach 127.0.0.1 (macOS)
    }
    void offersAMinuteApart();             // [iss-11] L2
    void lowIdOffersEveryFile();
    void newServerFlagsCompleteId();
    void highIdOffersItsAddress();
    void offeredAgainAfterReconnect();
    void fileOfferedPerServer();           // [iss-15] #41 the Network column's eD2k fact
    void biggerServerReplacesFasterOne();
    void chosenServerWinsOrSaysWhy();      // [iss-11] #42
    void hostileRefusalStaysPlain();       // [iss-13]
    void rotatesAwayFromADroppingServer(); // [iss-11] #42
    void droppingServerWaitsLonger();      // [iss-11] M1 (the review's probe_backoff)
    void disconnectEndsConnecting();       // [iss-11] M3
    void serverCallbackReachesDownloader_data();   // [iss-11] H1
    void serverCallbackReachesDownloader();
    void connectionTableUnderLoad();       // [iss-11] H1 the measurement
    void silentPeersLeaveTheTable();       // [iss-14] the connect timeout counts the line too
    void callbackFlood_data();             // [iss-11] N1
    void callbackFlood();
    void callbackRoomPerKind_data();       // [iss-11] N1-a
    void callbackRoomPerKind();
};

// [iss-11] L2 as eMule: one packet of at most 200 files a minute (ED2KREPUBLISHTIME), fewer files per packet
// when the server's soft limit is lower; no cap on the total
void TstEd2kPublish::offersAMinuteApart()
{
    ServerManager::s_offerEveryMs = 60000;
    FakeServer a;
    QVERIFY(a.listen());
    Instance x;
    x.start({serverAt(a.port(), QStringLiteral("only"), 1000)});
    x.plugin->setSharedFiles(makeFiles(450));
    QVERIFY(waitFor([&] { return a.offeredFiles() >= 200; }, 20000));
    QTest::qWait(10000);
    QCOMPARE(a.offers.size(), 1);
    QCOMPARE(a.offeredFiles(), 200);
    // a server with a soft limit of 50: packets of 50, and on past its soft limit (it decides what it keeps)
    FakeServer b;
    QVERIFY(b.listen());
    ServerManager::s_offerEveryMs = 1000;
    ServerInfo small = serverAt(b.port(), QStringLiteral("small"), 1000);
    small.softFiles = 50;
    Instance y;
    y.start({small});
    y.plugin->setSharedFiles(makeFiles(120));
    QVERIFY2(waitFor([&] { return b.offeredFiles() >= 120; }, 30000), qPrintable(QString::number(b.offeredFiles())));
    for (const auto &p : std::as_const(b.offers)) QVERIFY(p.size() <= 50);
    QCOMPARE(b.offers.size(), 3);
}

void TstEd2kPublish::lowIdOffersEveryFile()
{
    FakeServer a, spare1, spare2;
    QVERIFY(a.listen() && spare1.listen() && spare2.listen());
    spare1.delayMs = spare2.delayMs = 60000;   // never answer in time
    Instance x;
    x.start({serverAt(a.port(), QStringLiteral("only"), 1000), serverAt(spare1.port(), QStringLiteral("spare 1"), 10),
             serverAt(spare2.port(), QStringLiteral("spare 2"), 10)});
    const QList<mx::SharedFile> files = makeFiles(450);
    x.plugin->setSharedFiles(files);
    QVERIFY2(waitFor([&] { return a.offeredFiles() >= 450; }, 30000), qPrintable(QString::number(a.offeredFiles())));
    // 200 per packet as eMule, every file exactly once, with the LowID convention: ID 0, port 0
    QCOMPARE(a.offers.size(), 3);
    QSet<QByteArray> seen;
    for (const auto &packetFiles : std::as_const(a.offers)) {
        QVERIFY(packetFiles.size() <= 200);
        for (const Offer &o : packetFiles) {
            QVERIFY(!seen.contains(o.hash));
            seen.insert(o.hash);
            QCOMPARE(o.id, 0u);
            QCOMPARE(int(o.port), 0);
            QVERIFY(o.name.startsWith(QStringLiteral("generated sample ")));
            QVERIFY(o.size >= 1000);
        }
    }
    QCOMPARE(seen.size(), 450);
}

void TstEd2kPublish::newServerFlagsCompleteId()
{
    FakeServer a, spare1, spare2;
    QVERIFY(a.listen() && spare1.listen() && spare2.listen());
    a.tcpFlags = SRV_TCPFLG_COMPRESSION | SRV_TCPFLG_NEWTAGS | SRV_TCPFLG_LARGEFILES;
    spare1.delayMs = spare2.delayMs = 60000;
    Instance x;
    x.start({serverAt(a.port(), QStringLiteral("only"), 1000), serverAt(spare1.port(), QStringLiteral("spare 1"), 10),
             serverAt(spare2.port(), QStringLiteral("spare 2"), 10)});
    x.plugin->setSharedFiles(makeFiles(5));
    QVERIFY(waitFor([&] { return a.offeredFiles() >= 5; }, 20000));
    for (const Offer &o : a.offers.first()) {
        QCOMPARE(o.id, quint32(FILE_COMPLETE_ID));
        QCOMPARE(o.port, quint16(FILE_COMPLETE_PORT));
    }
}

// a reachable client (HighID: the ID is its address, here 198.51.100.7) on a server without the
// compression flag offers its ID and TCP port, so that searchers can connect to it directly
void TstEd2kPublish::highIdOffersItsAddress()
{
    FakeServer a, spare1, spare2;
    QVERIFY(a.listen() && spare1.listen() && spare2.listen());
    a.clientId = 198u | (51u << 8) | (100u << 16) | (7u << 24);
    spare1.delayMs = spare2.delayMs = 60000;
    Instance x;
    x.start({serverAt(a.port(), QStringLiteral("only"), 1000), serverAt(spare1.port(), QStringLiteral("spare 1"), 10),
             serverAt(spare2.port(), QStringLiteral("spare 2"), 10)});
    x.plugin->setSharedFiles(makeFiles(5));
    QVERIFY(waitFor([&] { return a.offeredFiles() >= 5; }, 20000));
    for (const Offer &o : a.offers.first()) {
        QCOMPARE(o.id, a.clientId);
        QCOMPARE(o.port, x.core->tcpPort());
        QVERIFY(o.port != 0);
    }
}

void TstEd2kPublish::offeredAgainAfterReconnect()
{
    FakeServer a, spare1, spare2;
    QVERIFY(a.listen() && spare1.listen() && spare2.listen());
    spare1.delayMs = spare2.delayMs = 60000;
    Instance x;
    x.start({serverAt(a.port(), QStringLiteral("only"), 1000), serverAt(spare1.port(), QStringLiteral("spare 1"), 10),
             serverAt(spare2.port(), QStringLiteral("spare 2"), 10)});
    x.plugin->setSharedFiles(makeFiles(30));
    QVERIFY(waitFor([&] { return a.offeredFiles() >= 30; }, 20000));
    QTest::qWait(31000);   // [iss-11] a session of more than 30 s: a drop then is no refusal (no back-off)
    a.dropAll();   // the server goes away; the client reconnects and offers the whole list again
    QVERIFY2(waitFor([&] { return a.logins >= 2 && a.offeredFiles() >= 60; }, 40000), qPrintable(x.log.join(QLatin1Char('\n'))));
}

// [iss-15] #41 a file counts as offered on eD2k only once it was offered to the server we are logged in to: not
// in the 2 s after the login before the first offer, and after a change of server not until offered there
void TstEd2kPublish::fileOfferedPerServer()
{
    FakeServer first, second, spare;
    QVERIFY(first.listen() && second.listen() && spare.listen());
    spare.delayMs = 60000;
    Instance x;
    x.start({serverAt(first.port(), QStringLiteral("first"), 1000), serverAt(second.port(), QStringLiteral("second"), 10),
             serverAt(spare.port(), QStringLiteral("spare"), 10)});
    const QList<mx::SharedFile> files = makeFiles(3);
    x.plugin->setSharedFiles(files);
    QVERIFY(waitFor([&] { return x.plugin->status().statusText.startsWith(QStringLiteral("Connected to first")); }, 20000));
    QVERIFY(!x.plugin->fileOffered(files[0]));   // logged in, offered 2 s after the login
    QVERIFY(waitFor([&] { return first.offeredFiles() >= 3; }, 20000));
    for (const mx::SharedFile &f : files) QVERIFY(x.plugin->fileOffered(f));
    mx::SharedFile other = files[0];   // never shared
    other.hashes.ed2k = QByteArray(16, '\x7e');
    QVERIFY(!x.plugin->fileOffered(other));
    // the user picks the other server
    QString secondId;
    for (const mx::ServerEntry &e : x.plugin->servers())
        if (e.name == QLatin1String("second")) secondId = e.id;
    QVERIFY(!secondId.isEmpty());
    x.plugin->connectServer(secondId);
    QVERIFY(waitFor([&] { return x.plugin->status().statusText.startsWith(QStringLiteral("Connected to second")); }, 20000));
    QVERIFY(!x.plugin->fileOffered(files[0]));   // not offered there yet
    QVERIFY(waitFor([&] { return second.offeredFiles() >= 3; }, 20000));
    for (const mx::SharedFile &f : files) QVERIFY(x.plugin->fileOffered(f));
    // off line: offered nowhere
    x.plugin->stop();
    QVERIFY(!x.plugin->fileOffered(files[0]));
}

void TstEd2kPublish::biggerServerReplacesFasterOne()
{
    // the big server takes 1.5 s to accept a login (eMule servers test whether they can reach the
    // client first), the small one answers at once
    FakeServer big, small, spare;
    QVERIFY(big.listen() && small.listen() && spare.listen());
    big.delayMs = 1500;
    spare.delayMs = 60000;
    Instance x;
    x.start({serverAt(small.port(), QStringLiteral("small"), 1000), serverAt(big.port(), QStringLiteral("big"), 50000),
             serverAt(spare.port(), QStringLiteral("spare"), 10)});
    x.plugin->setSharedFiles(makeFiles(20));
    QVERIFY2(waitFor([&] { return big.offeredFiles() >= 20; }, 20000), qPrintable(x.log.join(QLatin1Char('\n'))));
    QVERIFY(x.plugin->status().statusText.contains(QStringLiteral("big")));
    // the small server had answered first; it was left for the big one (and got at most one offer)
    QVERIFY(small.logins >= 1);
    bool switched = false;
    for (const QString &l : std::as_const(x.log))
        if (l.contains(QStringLiteral("leaving small for big"))) switched = true;
    QVERIFY2(switched || small.offers.isEmpty(), qPrintable(x.log.join(QLatin1Char('\n'))));
    // it stays with the big one
    QTest::qWait(3000);
    QVERIFY(x.plugin->status().statusText.contains(QStringLiteral("big")));
    QCOMPARE(big.logins, 1);
}

// [iss-11] #42: Connect on a chosen server tries that server; it stays even when a bigger one is known.
// A chosen server that refuses the login: its row and the status line say what it answered, and only
// then OctoMX goes back to another server.
void TstEd2kPublish::chosenServerWinsOrSaysWhy()
{
    FakeServer big, chosen, refusing;
    QVERIFY(big.listen() && chosen.listen() && refusing.listen());
    refusing.refuse = QStringLiteral("ERROR : This server is full.");
    Instance x;
    x.start({serverAt(big.port(), QStringLiteral("big"), 50000), serverAt(chosen.port(), QStringLiteral("chosen"), 100),
             serverAt(refusing.port(), QStringLiteral("refusing"), 200)});
    QVERIFY(waitFor([&] { return x.plugin->status().statusText.startsWith(QStringLiteral("Connected to big")); }, 20000));
    const auto row = [&](const QString &name) {
        for (const mx::ServerEntry &e : x.plugin->servers()) if (e.name == name) return e;
        return mx::ServerEntry();
    };
    // a server that refuses: tried, its answer shown, then back to another server, saying so
    x.plugin->connectServer(row(QStringLiteral("refusing")).id);
    QVERIFY2(waitFor([&] { return refusing.logins >= 1 && row(QStringLiteral("refusing")).state == mx::ConnState::Error; }, 20000),
             qPrintable(x.log.join(QLatin1Char('\n'))));
    QCOMPARE(row(QStringLiteral("refusing")).description, QStringLiteral("Refused the login: \"ERROR : This server is full.\""));
    QVERIFY(waitFor([&] { return x.plugin->status().statusText.startsWith(QStringLiteral("Connected to big")); }, 20000));
    QVERIFY2(x.plugin->status().statusText.contains(QStringLiteral("could not connect to refusing: refused the login")),
             qPrintable(x.plugin->status().statusText));
    bool said = false;
    for (const QString &l : std::as_const(x.log)) said = said || l.contains(QStringLiteral("connecting to another server"));
    QVERIFY(said);
    // a server that accepts: the user's choice stays, though the big one ranks higher
    x.plugin->connectServer(row(QStringLiteral("chosen")).id);
    QVERIFY2(waitFor([&] { return x.plugin->status().statusText.startsWith(QStringLiteral("Connected to chosen")); }, 20000),
             qPrintable(x.plugin->status().statusText + QLatin1Char('\n') + x.log.join(QLatin1Char('\n'))));
    const int bigLogins = big.logins, chosenLogins = chosen.logins;
    QTest::qWait(4000);
    QVERIFY(x.plugin->status().statusText.startsWith(QStringLiteral("Connected to chosen")));
    QCOMPARE(big.logins, bigLogins);
    QCOMPARE(chosen.logins, chosenLogins);
}

// [iss-13] a server's own refusal text (shown in its row and the status line) is plain and on one line, and a
// server name with "%2" in it does not take the reason into itself
void TstEd2kPublish::hostileRefusalStaysPlain()
{
    FakeServer big, refusing;
    QVERIFY(big.listen() && refusing.listen());
    const QString words = QStringLiteral("<img src=\"//192.0.2.7/share/zorblat.png\">\tERROR %1\x0b" "full") + QChar(QChar::LineSeparator) +
                          QStringLiteral("<b>now</b>\x01!");
    refusing.refuse = words;
    const QString name = QStringLiteral("Zorblat %2 <b>srv</b>");
    Instance x;
    x.start({serverAt(big.port(), QStringLiteral("big"), 50000), serverAt(refusing.port(), name, 200)});
    QVERIFY(waitFor([&] { return x.plugin->status().statusText.startsWith(QStringLiteral("Connected to big")); }, 20000));
    const auto row = [&](const QString &n) {
        for (const mx::ServerEntry &e : x.plugin->servers()) if (e.name == n) return e;
        return mx::ServerEntry();
    };
    x.plugin->connectServer(row(name).id);
    QVERIFY2(waitFor([&] { return refusing.logins >= 1 && row(name).state == mx::ConnState::Error; }, 20000), qPrintable(x.log.join(QLatin1Char('\n'))));
    const QString oneLine = QStringLiteral("<img src=\"//192.0.2.7/share/zorblat.png\"> ERROR %1 full <b>now</b> !");
    QCOMPARE(row(name).description, QStringLiteral("Refused the login: \"") + oneLine + QLatin1Char('"'));
    QVERIFY(waitFor([&] { return x.plugin->status().statusText.contains(QStringLiteral("could not connect")); }, 20000));
    const QString st = x.plugin->status().statusText;
    QVERIFY2(st.contains(QStringLiteral("could not connect to ") + name + QStringLiteral(": refused the login: \"") + oneLine + QLatin1Char('"')), qPrintable(st));
    for (const QString &t : {QString(row(name).description), st})   // [lang-1] the description is a ShownText
        for (const QChar c : t)
            QVERIFY2(c.category() != QChar::Other_Control && c != QChar::LineSeparator && c != QChar::ParagraphSeparator, qPrintable(t));
}

// [iss-11] #42: a server that closes the connection right after accepting the login is not dialled again
// every 10 s: it waits, and the next server is used
void TstEd2kPublish::rotatesAwayFromADroppingServer()
{
    FakeServer dropping, steady;
    QVERIFY(dropping.listen() && steady.listen());
    dropping.dropAfterMs = 300;
    dropping.welcome = QStringLiteral("Welcome to this generated test server");   // [iss-11] L4 not a reason
    Instance x;
    x.start({serverAt(dropping.port(), QStringLiteral("dropping"), 50000), serverAt(steady.port(), QStringLiteral("steady"), 100)});
    QVERIFY2(waitFor([&] { return x.plugin->status().statusText.startsWith(QStringLiteral("Connected to steady")); }, 40000),
             qPrintable(x.log.join(QLatin1Char('\n'))));
    QTest::qWait(15000);
    QVERIFY(x.plugin->status().statusText.startsWith(QStringLiteral("Connected to steady")));
    QVERIFY2(dropping.logins <= 2, qPrintable(QString::number(dropping.logins)));
    for (const mx::ServerEntry &e : x.plugin->servers())
        if (e.name == QLatin1String("dropping")) {
            QCOMPARE(e.state, mx::ConnState::Error);
            QCOMPARE(e.description, QStringLiteral("Closed the connection 0 s after the login"));   // the welcome is no reason
        }
}

// [iss-11] M1 (the review's probe_backoff measured logins at 0, 40, 81, 122 ... s without end): the only server
// accepts the login and closes 0.3 s later. Its waits double (1, 2, 4 ... 30 minutes); the "everything backs off"
// retry does not cut them short; a login does not reset them.
void TstEd2kPublish::droppingServerWaitsLonger()
{
    QCOMPARE(ServerManager::fastDropBackoffMs(1), qint64(60000));
    QCOMPARE(ServerManager::fastDropBackoffMs(2), qint64(120000));
    QCOMPARE(ServerManager::fastDropBackoffMs(3), qint64(240000));
    QCOMPARE(ServerManager::fastDropBackoffMs(6), qint64(1800000));
    QCOMPARE(ServerManager::fastDropBackoffMs(40), qint64(1800000));
    FakeServer dropping;
    QVERIFY(dropping.listen());
    dropping.dropAfterMs = 300;
    Instance x;
    x.start({serverAt(dropping.port(), QStringLiteral("dropping"), 50000)});
    QList<qint64> at;
    QElapsedTimer clock;
    clock.start();
    int seen = 0;
    while (clock.elapsed() < 260000 && at.size() < 3) {
        QTest::qWait(200);
        if (dropping.logins > seen) { seen = dropping.logins; at << clock.elapsed(); qInfo("login %d at %lld s", seen, at.last() / 1000); }
    }
    QVERIFY2(at.size() == 3, qPrintable(x.log.join(QLatin1Char('\n'))));
    QVERIFY2(at[1] - at[0] >= 58000, qPrintable(QString::number(at[1] - at[0])));
    QVERIFY2(at[2] - at[1] >= 118000, qPrintable(QString::number(at[2] - at[1])));   // the second wait: 2 minutes
}

// [iss-11] M3: Disconnect while the chosen server is being tried: the status no longer says "Connecting to X..."
void TstEd2kPublish::disconnectEndsConnecting()
{
    FakeServer slow;
    QVERIFY(slow.listen());
    slow.delayMs = 30000;   // the login is answered late: we are still connecting
    Instance x;
    x.settings.setValue(QStringLiteral("ed2k/autoConnect"), false);
    x.start({serverAt(slow.port(), QStringLiteral("slow"), 100)});
    x.settings.setValue(QStringLiteral("ed2k/autoConnect"), false);
    QString id;
    for (const mx::ServerEntry &e : x.plugin->servers()) if (e.name == QLatin1String("slow")) id = e.id;
    x.plugin->connectServer(id);
    QVERIFY(waitFor([&] { return x.plugin->status().statusText.startsWith(QStringLiteral("Connecting to slow")); }, 5000));
    x.plugin->disconnectServer(QString());
    QVERIFY2(waitFor([&] { return !x.plugin->status().statusText.startsWith(QStringLiteral("Connecting")); }, 3000),
             qPrintable(x.plugin->status().statusText));
}

// [iss-11] H1 (the review's probe_callback): a downloader on the same server asks for a callback. A LowID user
// can upload only that way, so the callback connection is made at once even when the eD2k connection table is
// full (12 idle incoming connections, ed2k/maxConnections 10) or the connect queue is full of source connects
// (30 sources that never answer the hello: 8 half-open, the rest waiting); the downloader gets OP_HELLO and
// its file request is answered on that connection.
void TstEd2kPublish::serverCallbackReachesDownloader_data()
{
    QTest::addColumn<int>("load");   // 0 nothing, 1 full table, 2 full connect queue
    QTest::newRow("free") << 0;
    QTest::newRow("full-table") << 1;
    QTest::newRow("full-connect-queue") << 2;
}

void TstEd2kPublish::serverCallbackReachesDownloader()
{
    QFETCH(int, load);
    QTcpServer downloader, silent;   // silent: accepts (the kernel does) and never says a word
    QVERIFY(downloader.listen(QHostAddress::LocalHost) && silent.listen(QHostAddress::LocalHost));
    FakeServer srv;
    QVERIFY(srv.listen());
    srv.callbackTo = downloader.serverPort();
    srv.callbackAfterMs = 6000;
    Instance x;
    x.settings.setValue(QStringLiteral("transfers/maxUploads"), 499);   // the reporter's
    if (load == 1) x.settings.setValue(QStringLiteral("ed2k/maxConnections"), 10);
    x.start({serverAt(srv.port(), QStringLiteral("only"), 1000)});
    const QList<mx::SharedFile> files = makeFiles(3);
    x.plugin->setSharedFiles(files);
    QVERIFY(waitFor([&] { return x.core->tcpPort() != 0 && srv.logins >= 1; }, 10000));
    QList<QTcpSocket *> idle;
    if (load == 1) {
        for (int i = 0; i < 12; ++i) {
            auto *s = new QTcpSocket(this);
            s->connectToHost(QHostAddress::LocalHost, x.core->tcpPort());
            idle << s;
        }
        QVERIFY2(waitFor([&] { return x.core->connectionCount() >= 10; }, 5000), qPrintable(QString::number(x.core->connectionCount())));
        PeerDescriptor d;
        d.ip = ipFromString(QStringLiteral("127.0.0.1"));
        d.port = silent.serverPort();
        QVERIFY(!x.core->connectPeer(d));   // an ordinary connect is refused: the table is full
    }
    if (load == 2) {
        for (int i = 0; i < 30; ++i) {
            PeerDescriptor d;
            d.ip = ipFromString(QStringLiteral("127.0.0.1"));
            d.port = silent.serverPort();
            QVERIFY(x.core->connectPeer(d));
        }
    }
    qInfo("before the callback: %d eD2k connections", x.core->connectionCount());
    QVERIFY2(waitFor([&] { return downloader.hasPendingConnections(); }, 20000), qPrintable(x.log.join(QLatin1Char('\n'))));
    QTcpSocket *s = downloader.nextPendingConnection();
    QByteArray in;
    quint8 gotOp = 0;
    auto readPacket = [&](int ms) -> bool {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            if (in.size() >= 6) {
                quint32 l = 0;
                for (int i = 0; i < 4; ++i) l |= quint32(quint8(in[1 + i])) << (8 * i);
                if (in.size() >= 5 + int(l)) { gotOp = quint8(in[5]); in.remove(0, 5 + int(l)); return true; }
            }
            QTest::qWait(20);
            in += s->readAll();
        }
        return false;
    };
    QVERIFY(readPacket(10000));
    QCOMPARE(gotOp, quint8(OP_HELLO));
    Writer h;
    const QByteArray uh(16, '\x11');
    h.hash16(uh).u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(downloader.serverPort()).u32(0).u32(0).u16(0);
    s->write(packet(OP_HELLOANSWER, h.data()));
    Writer rq;
    rq.hash16(files[1].hashes.ed2k);
    s->write(packet(OP_REQUESTFILENAME, rq.data()));
    bool answered = false;
    for (int i = 0; i < 5 && readPacket(5000); ++i)
        if (gotOp == OP_REQFILENAMEANSWER) { answered = true; break; }
    QVERIFY2(answered, qPrintable(x.log.join(QLatin1Char('\n'))));
    // H1: and an upload slot on it, with the reporter's settings (transfers/maxUploads 499)
    Writer up;
    up.hash16(files[1].hashes.ed2k);
    s->write(packet(OP_STARTUPLOADREQ, up.data()));
    bool slot = false;
    for (int i = 0; i < 5 && readPacket(5000); ++i)
        if (gotOp == OP_ACCEPTUPLOADREQ) { slot = true; break; }
    QVERIFY2(slot, qPrintable(x.log.join(QLatin1Char('\n'))));
    qInfo("table: %s", qPrintable(x.core->tableText()));
    bool said = false;
    for (const QString &l : std::as_const(x.log)) said = said || l.contains(QStringLiteral("server callback request: connecting to"));
    QVERIFY(said);
    qDeleteAll(idle);
}

// [iss-11] H1 the review's question, measured: what the eD2k connection table holds with the reporter's settings
// (ed2k/maxConnections at its default 250, transfers/maxUploads 499) and many sources. 120 sources at 120
// addresses answer the hello and then say nothing more (as an uploader that queued us: it keeps the connection
// until the timeout); 40 downloaders connect to us and ask for an upload. Every 10 s the table is logged; the
// idle source connections must be gone after the idle timeout (45 s, eMule: 40 s), the uploads stay while data
// flows (OctoMX gives an upload connection 2 minutes without traffic; eMule 40 s, its CONNECTION_TIMEOUT reset by
// traffic), and the table never passes the limit.
void TstEd2kPublish::connectionTableUnderLoad()
{
    // [iss-14] 120 peers, each its own port on 127.0.0.1 (macOS has no other loopback address)
    std::vector<std::unique_ptr<QTcpServer>> peers;
    QList<QTcpSocket *> held;
    for (int p = 0; p < 120; ++p) {
        peers.push_back(std::make_unique<QTcpServer>());
        QTcpServer *ps = peers.back().get();
        QVERIFY(ps->listen(QHostAddress::LocalHost));
        connect(ps, &QTcpServer::newConnection, this, [&held, ps] {
            while (QTcpSocket *s = ps->nextPendingConnection()) {
                held << s;
                auto buf = std::make_shared<QByteArray>();
                connect(s, &QTcpSocket::readyRead, s, [s, buf] {
                    *buf += s->readAll();
                    while (buf->size() >= 6) {
                        quint32 len = 0;
                        for (int i = 0; i < 4; ++i) len |= quint32(quint8(buf->at(1 + i))) << (8 * i);
                        if (buf->size() < 5 + int(len)) break;
                        const quint8 op = quint8(buf->at(5));
                        buf->remove(0, 5 + int(len));
                        if (op == OP_HELLO) {
                            Writer h;
                            h.hash16(QByteArray(16, '\x22')).u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(s->localPort()).u32(0).u32(0).u16(0);
                            s->write(packet(OP_HELLOANSWER, h.data()));
                        }
                    }
                });
            }
        });
    }
    FakeServer srv;
    QVERIFY(srv.listen());
    Instance x;
    x.settings.setValue(QStringLiteral("transfers/maxUploads"), 499);
    x.settings.setValue(QStringLiteral("ed2k/maxConnections"), 250);   // the default of the schema
    x.start({serverAt(srv.port(), QStringLiteral("only"), 1000)});
    const QList<mx::SharedFile> files = makeFiles(5);
    x.plugin->setSharedFiles(files);
    QVERIFY(waitFor([&] { return x.core->tcpPort() != 0 && srv.logins >= 1; }, 10000));
    for (int i = 0; i < 120; ++i) {
        PeerDescriptor d;
        d.ip = ipFromString(QStringLiteral("127.0.0.1"));
        d.port = peers[size_t(i)]->serverPort();
        x.core->connectPeer(d);
    }
    QList<QTcpSocket *> downloaders;
    for (int i = 0; i < 40; ++i) {
        auto *s = new QTcpSocket(this);
        connect(s, &QTcpSocket::connected, s, [s, &files, i] {
            Writer h;
            QByteArray uh(16, char(0x30 + i % 64));
            uh[0] = char(i);
            h.u8(16).hash16(uh).u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(quint16(30000 + i)).u32(0).u32(0).u16(0);
            s->write(packet(OP_HELLO, h.data()));
            Writer up;
            up.hash16(files[i % files.size()].hashes.ed2k);
            s->write(packet(OP_STARTUPLOADREQ, up.data()));
        });
        s->connectToHost(QHostAddress::LocalHost, x.core->tcpPort());
        downloaders << s;
    }
    int most = 0;
    Ed2kCore::TableCounts at40;
    for (int t = 10; t <= 110; t += 10) {
        QTest::qWait(10000);
        const Ed2kCore::TableCounts c = x.core->tableCounts();
        most = qMax(most, c.all);
        if (t == 40) at40 = c;
        int open = 0;
        for (QTcpSocket *s : std::as_const(downloaders)) open += s->state() == QAbstractSocket::ConnectedState;
        qInfo("%3d s: %s; downloaders connected %d", t, qPrintable(x.core->tableText()), open);
    }
    QStringList seen;
    for (const QString &l : std::as_const(x.log))
        if (l.contains(QLatin1String(":30000 ")) && seen.size() < 12) seen << l.left(200);
    qInfo("%s", qPrintable(seen.join(QLatin1Char('\n'))));
    const Ed2kCore::TableCounts end = x.core->tableCounts();
    QVERIFY(most <= 250);
    QCOMPARE(at40.upload, 40);   // every downloader got its slot (499 allowed)
    // the idle source connections closed after their timeout (45 s); the slots nobody asked data on ended after
    // 45 s ("no requests") and their connections 45 s later
    QVERIFY2(end.all < 10, qPrintable(x.core->tableText()));
    qDeleteAll(downloaders);
}

// [iss-14] peers that never answer leave the table within twice the connect timeout, also those that waited in the
// line behind the attempts open at once (ed2k/maxHalfOpen): the line counts. The target is a
// listener on 127.0.0.1 whose backlog is full and that never accepts: the connects get no answer (Linux and macOS
// drop the SYN; Windows refuses at once, which ends them too).
void TstEd2kPublish::silentPeersLeaveTheTable()
{
    QTcpServer silent;
    silent.setListenBacklogSize(1);
    QVERIFY(silent.listen(QHostAddress::LocalHost));
    silent.pauseAccepting();
    std::vector<std::unique_ptr<QTcpSocket>> fill;   // fill the backlog until a connect is not answered
    for (int i = 0; i < 16; ++i) {
        fill.push_back(std::make_unique<QTcpSocket>());
        fill.back()->connectToHost(QHostAddress::LocalHost, silent.serverPort());
        if (!fill.back()->waitForConnected(500)) break;
    }
    FakeServer srv;
    QVERIFY(srv.listen());
    Instance x;
    x.settings.setValue(QStringLiteral("connection/connectTimeoutSec"), 6);
    x.settings.setValue(QStringLiteral("ed2k/maxHalfOpen"), 2);
    x.start({serverAt(srv.port(), QStringLiteral("only"), 1000)});
    QVERIFY(waitFor([&] { return x.core->tcpPort() != 0 && srv.logins >= 1; }, 10000));
    const Ed2kCore::TableCounts before = x.core->tableCounts();
    QElapsedTimer clock;
    clock.start();
    for (int i = 0; i < 12; ++i) {
        PeerDescriptor d;
        d.ip = ipFromString(QStringLiteral("127.0.0.1"));
        d.port = silent.serverPort();
        QVERIFY(x.core->connectPeer(d));
    }
    QCOMPARE(x.core->tableCounts().connecting, before.connecting + 12);   // 2 trying, 10 in the line
    // without the line in the timeout: 2 every 6 to 8 s, 36 s or more for all 12
    QVERIFY2(waitFor([&] { return x.core->tableCounts().connecting == before.connecting; }, 25000), qPrintable(x.core->tableText()));
    qInfo("all 12 gone after %lld ms", clock.elapsed());
    QVERIFY2(clock.elapsed() < 2 * 6000 + 2000 + 5000, qPrintable(QString::number(clock.elapsed())));   // twice the timeout, the tick, slack
}

// [iss-11] N1 (the review's probe3 serverCallbackFlood): callbacks asked by others, the server's (OP_CALLBACKREQUESTED)
// and the direct UDP ones (OP_DIRECTCALLBACKREQ, the sender address is not checked: it can be spoofed), 2,000 in
// about 1 s, 200 every 100 ms, each to another address. Over time at most 12 of each kind and 20 of both in any 5 s
// are started, at most 5 of each kind are still being made (the silent targets accept and never answer the
// hello), the refusals take a few log lines with the count, and meanwhile a Kad callback via the buddy and an
// upload connect-back get through. A server that gave us a HighID asks for no callbacks: nothing is started.
void TstEd2kPublish::callbackFlood_data()
{
    QTest::addColumn<bool>("server");
    QTest::addColumn<bool>("direct");
    QTest::addColumn<bool>("silent");   // the targets accept and say nothing (else nobody listens there)
    QTest::addColumn<bool>("highId");
    QTest::newRow("server-closed") << true << false << false << false;
    QTest::newRow("server-silent") << true << false << true << false;
    QTest::newRow("direct-closed") << false << true << false << false;
    QTest::newRow("both-silent") << true << true << true << false;
    QTest::newRow("server-highid") << true << false << false << true;
}

void TstEd2kPublish::callbackFlood()
{
    QFETCH(bool, server);
    QFETCH(bool, direct);
    QFETCH(bool, silent);
    QFETCH(bool, highId);
    QTcpServer silentPeers;   // every 127.0.x.y address, one port: accepts (or the kernel does) and never says a word
    QVERIFY(silentPeers.listen(QHostAddress::AnyIPv4));
    quint16 closedPort = 0;
    {
        QTcpServer t;
        QVERIFY(t.listen(QHostAddress::AnyIPv4));
        closedPort = t.serverPort();
    }
    const quint16 target = silent ? silentPeers.serverPort() : closedPort;
    // the buddy's downloader and the upload client: answer the hello
    QTcpServer buddyTarget, uploadTarget;
    QVERIFY(buddyTarget.listen(QHostAddress::LocalHost) && uploadTarget.listen(QHostAddress::LocalHost));
    for (QTcpServer *ts : {&buddyTarget, &uploadTarget})
        connect(ts, &QTcpServer::newConnection, this, [ts] {
            while (QTcpSocket *s = ts->nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                connect(s, &QTcpSocket::readyRead, s, [s, buf] {
                    *buf += s->readAll();
                    if (buf->size() < 6 || quint8(buf->at(5)) != OP_HELLO) return;
                    buf->clear();
                    Writer h;
                    h.hash16(QByteArray(16, '\x33')).u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(s->localPort()).u32(0).u32(0).u16(0);
                    s->write(packet(OP_HELLOANSWER, h.data()));
                });
            }
        });
    FakeServer srv;
    if (highId) srv.clientId = 198u | (51u << 8) | (100u << 16) | (7u << 24);
    QVERIFY(srv.listen());
    Instance x;
    x.start({serverAt(srv.port(), QStringLiteral("flood"), 1000)});
    QVERIFY(waitFor([&] { return x.core->tcpPort() != 0 && srv.logins >= 1 && !srv.sockets.isEmpty(); }, 10000));
    QTest::qWait(1500);
    if (direct) {   // we offer direct callbacks: Kad firewalled for TCP, open for UDP
        KadState &k = x.core->kadState();
        k.running = k.tcpFirewalled = k.directCallback = true;
    }
    QTcpSocket *ss = srv.sockets.last();
    using A = Ed2kCore::Asker;
    QElapsedTimer clock;
    clock.start();
    struct Sample { qint64 ms; int server, direct, halfServer, halfDirect; };
    QList<Sample> samples;
    auto sample = [&] {
        samples << Sample{clock.elapsed(), x.core->callbackConnectsStarted(A::Server), x.core->callbackConnectsStarted(A::Direct),
                          x.core->callbackConnectsHalfOpen(A::Server), x.core->callbackConnectsHalfOpen(A::Direct)};
    };
    auto addressOf = [](int k) { return QStringLiteral("127.0.%1.%2").arg(3 + k / 250).arg(1 + k % 250); };
    QPointer<PeerConnection> viaBuddy, uploadBack;
    for (int burst = 0; burst < 10; ++burst) {
        QByteArray all;
        for (int i = 0; i < 200; ++i) {
            const int k = burst * 200 + i;
            if (server) {
                Writer cb;
                cb.u32(ipFromString(addressOf(k))).u16(target);
                all += packet(OP_CALLBACKREQUESTED, cb.data());
            }
            if (direct) {
                Writer d;
                d.u8(PROT_EMULE).u8(OP_DIRECTCALLBACKREQ).u16(target).hash16(QByteArray(16, char(k & 0x7f))).u8(0);
                x.core->testClientUdp(ipFromString(addressOf(k + 2000)), 4672, d.data());   // other addresses
            }
        }
        if (!all.isEmpty()) ss->write(all);
        for (int w = 0; w < 5; ++w) {
            QTest::qWait(20);
            sample();
        }
        if (burst == 5) {   // in the middle of the flood: our buddy asks for a Kad callback, an upload slot frees
            PeerDescriptor b;
            b.ip = ipFromString(QStringLiteral("127.0.0.1"));
            b.port = buddyTarget.serverPort();
            viaBuddy = x.core->connectPeerNow(b, A::Buddy, "Kad callback via buddy");
            PeerDescriptor u = b;
            u.port = uploadTarget.serverPort();
            uploadBack = x.core->connectPeerNow(u, A::Own, "upload slot");
            QVERIFY(viaBuddy && uploadBack);
        }
    }
    QVERIFY2(waitFor([&] { return viaBuddy && viaBuddy->handshakeDone() && uploadBack && uploadBack->handshakeDone(); }, 10000),
             qPrintable(x.log.join(QLatin1Char('\n'))));
    while (clock.elapsed() < 12500) {   // the flood is over after 1 s; 10 s later the dropped ones are counted in the log
        QTest::qWait(50);
        sample();
    }
    const Sample end = samples.last();
    qInfo("%d server and %d direct callbacks started in %lld ms", end.server, end.direct, clock.elapsed());
    // [iss-11] G-2 the eD2k test support sets MX_LOOPBACK_ONLY=1: the eD2k line says so
    QVERIFY2(x.plugin->status().statusText.contains(QLatin1String("restricted to this computer (MX_LOOPBACK_ONLY)")),
             qPrintable(x.plugin->status().statusText));
    if (highId) {
        QCOMPARE(end.server, 0);
        QVERIFY(!x.log.join(QLatin1Char('\n')).contains(QLatin1String("server callback request")));
        return;
    }
    // over time: in any 5 s at most 12 of a kind and 20 of both; at most 5 of a kind still being made
    for (int i = 0; i < samples.size(); ++i) {
        QVERIFY(samples[i].halfServer <= 5 && samples[i].halfDirect <= 5);
        for (int j = i + 1; j < samples.size() && samples[j].ms - samples[i].ms < 5000; ++j) {
            const int s = samples[j].server - samples[i].server, d = samples[j].direct - samples[i].direct;
            QVERIFY2(s <= 12 && d <= 12 && s + d <= 20, qPrintable(QStringLiteral("%1 server, %2 direct from %3 ms to %4 ms")
                                                                     .arg(s).arg(d).arg(samples[i].ms).arg(samples[j].ms)));
        }
    }
    QVERIFY(end.server + end.direct <= 3 * 20);   // three 5 s windows
    if (server) QVERIFY(end.server >= 1);
    if (direct) QVERIFY(end.direct >= 1);
    if (silent) QVERIFY2(end.server <= 5 && end.direct <= 5, "silent targets keep the half-open ones: no more are started");
    // by address: every started one went to another flood address, the log says each (the address marked as
    // user text)
    QSet<QString> addrs;
    int droppedLines = 0, counted = 0;
    static const QRegularExpression made(QStringLiteral("(server|direct) callback request: connecting to \\D*(127\\.0\\.\\d+\\.\\d+)\\D*:"));
    static const QRegularExpression more(QStringLiteral("(\\d+) more like it in the last 10 s"));
    for (const QString &l : std::as_const(x.log)) {
        const QRegularExpressionMatch m = made.match(l);
        if (m.hasMatch()) addrs.insert(m.captured(2));
        if (l.contains(QLatin1String(" dropped: "))) ++droppedLines;
        const QRegularExpressionMatch c = more.match(l);
        if (c.hasMatch()) counted += c.captured(1).toInt();
    }
    QCOMPARE(int(addrs.size()), end.server + end.direct);
    const int asked = (server ? 2000 : 0) + (direct ? 2000 : 0);
    qInfo("%d asked, %d started, %d dropped lines, %d counted in the summaries", asked, end.server + end.direct, droppedLines, counted);
    QVERIFY2(droppedLines <= 2 * 2, qPrintable(QString::number(droppedLines)));   // one per kind and 10 s
    QVERIFY2(droppedLines + counted >= asked - (end.server + end.direct) - 50, qPrintable(QString::number(counted)));
}

// [iss-11] N1-a (the review's probe4 directHoldsRoom): ed2k/maxConnections 10; for 16 s callbacks of one kind are
// asked, to hosts that answer the hello and keep the connection. They hold at most 10 places over the limit,
// and then a callback of the other kind is still made.
void TstEd2kPublish::callbackRoomPerKind_data()
{
    QTest::addColumn<bool>("directFirst");
    QTest::newRow("direct-holds-room") << true;
    QTest::newRow("server-holds-room") << false;
}

void TstEd2kPublish::callbackRoomPerKind()
{
    QFETCH(bool, directFirst);
    QTcpServer good;   // every 127.x address, one port: answers the hello and keeps the connection
    QVERIFY(good.listen(QHostAddress::AnyIPv4));
    QList<QTcpSocket *> held;
    connect(&good, &QTcpServer::newConnection, this, [&] {
        while (QTcpSocket *s = good.nextPendingConnection()) {
            held << s;
            auto buf = std::make_shared<QByteArray>();
            connect(s, &QTcpSocket::readyRead, s, [s, buf] {
                *buf += s->readAll();
                if (buf->size() < 6 || quint8(buf->at(5)) != OP_HELLO) return;
                buf->clear();
                Writer h;
                h.hash16(QByteArray(16, '\x44')).u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(s->localPort()).u32(0).u32(0).u16(0);
                s->write(packet(OP_HELLOANSWER, h.data()));
            });
        }
    });
    FakeServer srv;
    QVERIFY(srv.listen());
    Instance x;
    x.settings.setValue(QStringLiteral("ed2k/maxConnections"), 10);
    x.start({serverAt(srv.port(), QStringLiteral("s"), 1000)});
    QVERIFY(waitFor([&] { return x.core->tcpPort() != 0 && srv.logins >= 1 && !srv.sockets.isEmpty(); }, 10000));
    QTest::qWait(1500);
    KadState &k = x.core->kadState();
    k.running = k.tcpFirewalled = k.directCallback = true;
    using A = Ed2kCore::Asker;
    auto addr = [](int base, int n) { return QStringLiteral("127.%1.%2.%3").arg(base).arg(n / 250).arg(1 + n % 250); };
    auto askServer = [&](int base, int n) {
        Writer cb;
        cb.u32(ipFromString(addr(base, n))).u16(good.serverPort());
        srv.sockets.last()->write(packet(OP_CALLBACKREQUESTED, cb.data()));
    };
    auto askDirect = [&](int base, int n) {
        Writer d;
        d.u8(PROT_EMULE).u8(OP_DIRECTCALLBACKREQ).u16(good.serverPort()).hash16(QByteArray(16, char(n & 0x7f))).u8(0);
        x.core->testClientUdp(ipFromString(addr(base, n)), 4672, d.data());
    };
    QElapsedTimer clock;
    clock.start();
    int sent = 0;
    while (clock.elapsed() < 16000) {
        for (int i = 0; i < 20; ++i, ++sent) directFirst ? askDirect(40, sent) : askServer(40, sent);
        QTest::qWait(500);
    }
    const A first = directFirst ? A::Direct : A::Server, other = directFirst ? A::Server : A::Direct;
    qInfo("after 16 s: %d started of the first kind, table %s", x.core->callbackConnectsStarted(first), qPrintable(x.core->tableText()));
    // [kad-4] the Connection Test's eD2k row counts every callback request the server passed on (Ed2kPlugin::diagnostics)
    QVERIFY(x.core->servers()->current() && x.core->servers()->current()->lowId());
    QCOMPARE(x.core->servers()->callbackRequests(), directFirst ? 0 : sent);
    QVERIFY2(x.core->connectionCount() >= 10, qPrintable(x.core->tableText()));   // the table is at the limit
    QVERIFY(x.core->callbackConnectsStarted(first) >= 10);
    directFirst ? askServer(41, 1) : askDirect(41, 1);
    QTest::qWait(300);
    QCOMPARE(x.core->callbackConnectsStarted(other), 1);   // the other kind still has its room
    qDeleteAll(held);
}

QTEST_MAIN(TstEd2kPublish)
#include "tst_ed2k_publish.moc"
