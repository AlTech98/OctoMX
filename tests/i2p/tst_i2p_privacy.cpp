// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] What the open side may learn about the hidden one: nothing. The engine and the real plugins
// (BitTorrent, HTTP, the OctoMX network) on a fake SAM bridge; every case is one a review found open.
#include <algorithm>

#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QProcess>
#include <QtCore/QSemaphore>
#include <QtCore/QUrlQuery>
#include <QtNetwork/QTcpServer>

#include "engine_env.h"
#include "fake_sam.h"
#include "net_record.h"

#include "bt_plugin.h"
#include "bt_plugin_impl.h"
#include "core/diag/diagnostics_manager.h"
#include "core/network_manager.h"
#include "core/real_core.h"
#include "http_plugin.h"
#include "i2p_node.h"
#include "mx/i2p.h"
#include "overlay_plugin.h"
#include "overlay_plugin_impl.h"

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/read_resume_data.hpp>
#include <libtorrent/write_resume_data.hpp>

#ifdef Q_OS_WIN
#include <windows.h>   // [i2p-616] round 4: HeldRecord
#endif

using namespace mx;
using namespace mx::etest;
using i2ptest::FakeSam;
using mx::ovl::OverlayPlugin;

namespace {
// [i2p-616] round 4: a record that is there and cannot be read. On Windows another program holds it open without sharing
// (a virus scanner, a lock: the case [seed-611] is for); elsewhere it has no rights (a user who passes rights, root on
// macOS for one, can still read it: the row is skipped then). Its content before is kept to see that nothing wrote it
class HeldRecord {
public:
    explicit HeldRecord(const QString &path) : m_path(path)
    {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) m_before = f.readAll();
        f.close();   // (open here, the hold without sharing below would fail)
#ifdef Q_OS_WIN
        m_h = CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
        m_held = m_h != INVALID_HANDLE_VALUE;
#else
        m_perms = f.permissions();
        m_held = f.setPermissions(QFileDevice::Permissions());
#endif
    }
    ~HeldRecord() { release(); }
    HeldRecord(const HeldRecord &) = delete;
    HeldRecord &operator=(const HeldRecord &) = delete;
    bool held() const { return m_held; }
    bool readable() const { QFile f(m_path); return f.open(QIODevice::ReadOnly); }
    void release()
    {
        if (!std::exchange(m_held, false)) return;
#ifdef Q_OS_WIN
        CloseHandle(m_h);
#else
        QFile(m_path).setPermissions(m_perms);
#endif
    }
    // after release(): still there, as it was (not deleted, not written again)
    bool untouched() const
    {
        QFile f(m_path);
        return !m_before.isEmpty() && f.open(QIODevice::ReadOnly) && f.readAll() == m_before;
    }

private:
    QString m_path;
    QByteArray m_before;
    bool m_held = false;
#ifdef Q_OS_WIN
    HANDLE m_h = INVALID_HANDLE_VALUE;
#else
    QFileDevice::Permissions m_perms;
#endif
};

// a web server: answers by path, records what it was asked
struct Web {
    QTcpServer server;
    QHash<QString, QByteArray> pages;       // path -> body
    QHash<QString, QString> redirects;      // path with query -> location
    QStringList asked;
    Web()
    {
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (QTcpSocket *s = server.nextPendingConnection()) {
                QObject::connect(s, &QTcpSocket::readyRead, s, [this, s] {
                    const QByteArray q = s->property("q").toByteArray() + s->readAll();
                    s->setProperty("q", q);
                    if (!q.contains("\r\n\r\n")) return;
                    const bool head = q.startsWith("HEAD");
                    const QString path = QString::fromLatin1(q.split(' ').value(1));
                    asked << path;
                    QByteArray a;
                    if (redirects.contains(path)) a = "HTTP/1.1 302 Found\r\nLocation: " + redirects.value(path).toLatin1() + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    else if (pages.contains(path.section(QLatin1Char('?'), 0, 0))) {
                        const QByteArray b = pages.value(path.section(QLatin1Char('?'), 0, 0));
                        a = "HTTP/1.1 200 OK\r\nContent-Type: application/x-bittorrent\r\nContent-Length: " + QByteArray::number(b.size()) + "\r\nConnection: close\r\n\r\n" + (head ? QByteArray() : b);
                    } else a = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    s->write(a);
                    s->disconnectFromHost();
                });
                QObject::connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
    }
    QString url(const QString &path) const { return QStringLiteral("http://127.0.0.1:%1%2").arg(server.serverPort()).arg(path); }
};

QByteArray torrentOf(const QString &file, const QString &tracker, QString *id)
{
    lt::create_torrent ct(lt::list_files(QDir::toNativeSeparators(file).toStdString()), 32768, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
    if (!tracker.isEmpty()) ct.add_tracker(tracker.toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    lt::error_code ec;
    const auto atp = lt::load_torrent_buffer(out, ec, lt::load_torrent_limits{});
    *id = QString::fromLatin1(QByteArray(atp.ti->info_hashes().v1.data(), 20).toHex());
    return QByteArray(out.data(), int(out.size()));
}
void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
}

// the engine with the real BitTorrent and HTTP plugins; eD2k is a recorder
struct World {
    Env env;
    std::unique_ptr<I2p> i2p;
    std::unique_ptr<NetworkPlugin> bt, http;
    TestPlugin *ed2k;
    TorrentBackend *be = nullptr;
    QString sam;
    explicit World(const QString &name, const QString &samAddress) : env(name, true), sam(samAddress)
    {
        for (const auto &k : {QString(keys::bt::Dht), QString(keys::bt::Lsd), QString(keys::connection::Upnp), QString(keys::connection::NatPmp), QString(keys::connection::Ipv6)})
            env.settings.setValue(k, false);
        env.settings.setValue(QString(keys::connection::BindInterface), QStringLiteral("127.0.0.1"));
        env.settings.setValue(QString(keys::bt::ListenPort), 0);
        env.settings.setValue(QString(keys::bt::ExtraTrackers), QStringList());
        env.settings.setValue(QString(keys::bt::SeedRatioLimit), 0.0);
        env.settings.setValue(QString(keys::i2p::Trackers), QStringList());
        env.settings.setValue(QString(keys::i2p::Enabled), true);
        env.settings.setValue(QString(keys::i2p::OwnRouter), sam);
        ed2k = env.addPlugin(Net::ED2K, NetworkPlugin::CanFindSources | NetworkPlugin::CanFetchRanges | NetworkPlugin::CanSearch | NetworkPlugin::CanHashLinks);
    }
    ~World() { down(); }
    int switchMinMs = 0, switchMaxMs = 0;
    QStringList notices;   // what the engine told the user, from its start on
    void up(bool engine = true)
    {
        i2p = std::make_unique<I2p>(&env.settings, env.root);
        i2p->setActive(true);
        bt.reset(createBitTorrentPlugin());
        http.reset(createHttpPlugin());
        for (NetworkPlugin *p : {bt.get(), http.get()}) {
            PluginContext c;
            c.settings = &env.settings;
            c.profileDir = env.root;
            c.dataDir = env.root + (p == bt.get() ? QStringLiteral("/bt") : QStringLiteral("/http"));
            c.i2p = i2p.get();
            c.library = env.library.get();
            p->init(c);
            p->start();
        }
        be = dynamic_cast<TorrentBackend *>(bt.get());
        static_cast<bt::BtPlugin *>(bt.get())->setI2pSwitchDelay(switchMinMs, switchMaxMs);
        if (!engine) return;
        EngineContext ctx;
        ctx.settings = &env.settings;
        ctx.db = env.db.get();
        ctx.library = env.library.get();
        ctx.uploads = env.uploads.get();
        ctx.plugins = {ed2k, bt.get(), http.get()};
        ctx.torrents = be;
        ctx.torrentPlugin = bt.get();
        ctx.profileDir = env.root;
        env.engine = std::make_unique<DownloadEngine>(ctx);
        env.engine->setTuning(env.tuning);
        if (!env.libraryStarted) { env.library->start(); env.libraryStarted = true; }
        QObject::connect(env.engine.get(), &TransferService::downloadNotice, env.engine.get(), [this](const QString &, const QString &text) { notices << text; });
        env.engine->start();
    }
    void down()
    {
        env.engineDown(true);
        if (bt) bt->stop();
        bt.reset();
        http.reset();
        i2p.reset();
        be = nullptr;
    }
    QString only(const QString &uri, int mode = int(I2pMode::Only))
    {
        DownloadRequest r;
        r.uri = uri;
        r.i2pMode = mode;
        return env.engine->download(r);
    }
};

// somebody inside I2P, driven by hand
struct WirePeer {
    SimpleSettings s;
    std::unique_ptr<I2p> i2p;
    std::unique_ptr<ovl::I2pNode> node;
    ovl::Identity id;
    QList<QJsonObject> got;
    QStringList topics;                     // "<topic> <type>" of every topic message
    QList<QJsonObject> bodies;              // and their bodies
    QList<qint64> pings;                    // the "ts" of every ping
    QString linked;                         // the node id of the other side
    explicit WirePeer(FakeSam &sam, const QString &dir)
    {
        s.setValue(QString(keys::i2p::Enabled), true);
        s.setValue(QString(keys::i2p::OwnRouter), sam.address());
        i2p = std::make_unique<I2p>(&s, dir);
        i2p->setActive(true);
        id.loadOrCreate(dir + QStringLiteral("/id"));
        node = std::make_unique<ovl::I2pNode>(i2p.get());
        QObject::connect(node.get(), &ovl::RatsNode::bytesReceived, node.get(), [this](const QString &from, const QString &, const QByteArray &b) {
            QJsonObject o;
            if (!ovl::decodeControl(b, &o)) return;
            if (o.value(QStringLiteral("t")).toString() == QLatin1String("ping")) {
                pings << qint64(o.value(QStringLiteral("ts")).toDouble());
                return send(from, {{QStringLiteral("t"), QStringLiteral("pong")}, {QStringLiteral("v"), 1}, {QStringLiteral("ts"), o.value(QStringLiteral("ts"))}});
            }
            got << o;
        });
        QObject::connect(node.get(), &ovl::RatsNode::topicMessage, node.get(), [this](const QString &topic, const QString &, const QByteArray &d) {
            // 'S', version, the user's key (32 bytes), the signature (64): the body follows (a '{' in the key or the
            // signature must not be taken for its start)
            const QJsonObject o = QJsonDocument::fromJson(d.mid(98)).object();
            topics << topic + QLatin1Char(' ') + o.value(QStringLiteral("t")).toString();
            bodies << o;
        });
        ovl::RatsNodeConfig c;
        c.protocol = QString::fromLatin1(ovl::kOverlayProtocol);
        c.dht = c.mdns = c.reconnect = c.pex = false;
        c.channels = {QStringLiteral("mx"), QStringLiteral("mxd")};
        c.dataDir = dir;
        node->start(c);
        for (const char *t : {"mx/presence", "mx/rooms", "mx/search", "mx/relay", "mx/hashlinks"}) node->subscribe(QString::fromLatin1(t));
    }
    void send(const QString &to, const QJsonObject &o) { node->sendBytes(to, QStringLiteral("mx"), ovl::encodeControl(o)); }
    void hello(const QString &to, qint64 ts = -1)   // ts: the time it tells (-1: the real one)
    {
        if (ts == -1) ts = QDateTime::currentMSecsSinceEpoch();
        const QString x = QString::fromLatin1(id.boxPublicKey().toHex()), name = QStringLiteral("Wire_00000");
        const QByteArray sign = QStringLiteral("hello\n%1\n%2\n%3\n%4").arg(node->nodeId(), x, name).arg(ts).toUtf8();
        send(to, {{QStringLiteral("t"), QStringLiteral("hello")}, {QStringLiteral("v"), 1}, {QStringLiteral("user"), id.userId()}, {QStringLiteral("node"), node->nodeId()},
                  {QStringLiteral("x"), x}, {QStringLiteral("name"), name}, {QStringLiteral("ts"), double(ts)}, {QStringLiteral("sig"), QString::fromLatin1(id.sign(sign).toHex())},
                  {QStringLiteral("caps"), QJsonArray{QStringLiteral("pm_ack")}}});
    }
    // helloAfterMs: the link is up for that long before this side's hello goes (a slow link, or a slow computer);
    // helloTs: the time its hello tells (-1: the real one; kNoHello: it sends none)
    static constexpr qint64 kNoHello = -2;
    bool linkTo(OverlayPlugin *p, int ms = 15000, int helloAfterMs = 0, qint64 helloTs = -1)
    {
        const int before = p->connectedUsers();
        if (!QTest::qWaitFor([&] { return p->node() && !p->node()->i2pAddress().isEmpty() && !node->i2pAddress().isEmpty(); }, ms)) return false;
        node->connectTo(p->node()->i2pAddress());   // its node id there is that of its I2P side ("also": not nodeId())
        if (!QTest::qWaitFor([&] { return !node->peers().isEmpty(); }, ms)) return false;
        linked = node->peers().first().id;
        const QString to = linked;
        if (helloAfterMs > 0) QTest::qWait(helloAfterMs);
        if (helloTs == kNoHello) return true;
        hello(to, helloTs);
        return QTest::qWaitFor([&] { return p->connectedUsers() > before; }, ms);
    }
    // the answers to every question somebody can ask, without what must differ (ids, times, names)
    QStringList ask(OverlayPlugin *)
    {
        const QString to = linked;
        got.clear();
        auto q = [&](QJsonObject o) { o.insert(QStringLiteral("v"), 1); o.insert(QStringLiteral("rid"), QStringLiteral("00000000000000aa")); send(to, o); };
        q({{QStringLiteral("t"), QStringLiteral("whois_req")}});
        q({{QStringLiteral("t"), QStringLiteral("browse_req")}});
        q({{QStringLiteral("t"), QStringLiteral("probe")}, {QStringLiteral("nonce"), QStringLiteral("aa")}});
        q({{QStringLiteral("t"), QStringLiteral("get_open")}, {QStringLiteral("sid"), 1}, {QStringLiteral("size"), 100}, {QStringLiteral("h"), QJsonObject{{QStringLiteral("sha1"), QString(40, QLatin1Char('a'))}}}});
        static int n = 0;
        q({{QStringLiteral("t"), QStringLiteral("pm")}, {QStringLiteral("id"), QStringLiteral("%1").arg(++n, 16, 16, QLatin1Char('b'))},
           {QStringLiteral("ts"), double(QDateTime::currentMSecsSinceEpoch())}, {QStringLiteral("name"), QStringLiteral("Wire_00000")}, {QStringLiteral("text"), QStringLiteral("hi")}});
        // 3 s at least, so that what would come late is there too; on a busy computer longer: until the answer to
        // the private message (asked last, answered in order) is there and nothing more came for 2 s
        QElapsedTimer t;
        t.start();
        qsizetype seen = -1;
        qint64 quietSince = 0;
        auto pmAnswered = [this] {
            for (const QJsonObject &o : std::as_const(got))
                if (o.value(QStringLiteral("t")).toString() == QLatin1String("pm_ack")) return true;
            return false;
        };
        const bool answered = QTest::qWaitFor([&] {
            if (got.size() != seen) {
                seen = got.size();
                quietSince = t.elapsed();
            }
            return t.elapsed() >= 3000 && pmAnswered() && t.elapsed() - quietSince >= 2000;
        }, 30000);
        if (!answered) qWarning("no answer to the private message in 30 s");   // the comparisons tell what is missing
        QStringList out;
        for (QJsonObject o : std::as_const(got)) {
            if (o.value(QStringLiteral("t")).toString() == QLatin1String("hello")) continue;
            for (const char *k : {"id", "ts", "rid", "name", "online"}) o.remove(QString::fromLatin1(k));
            out << QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
        }
        out.sort();
        return out;
    }
    // round 2, R3: times the hidden user sent that are not rounded to 30 s
    QStringList unrounded() const
    {
        QStringList out;
        for (const QList<QJsonObject> *l : {&got, &bodies})
            for (const QJsonObject &o : *l) {
                const qint64 ts = qint64(o.value(QStringLiteral("ts")).toDouble());
                const QString t = o.value(QStringLiteral("t")).toString();
                if (ts > 0 && ts % 30000 != 0 && t != QLatin1String("pong")) out << QStringLiteral("%1 %2").arg(t).arg(ts);
            }
        return out;
    }
    // [i2p-4] until nothing more came for 2 s (at most 15 s): a second hello or anything else that would come late is
    // there too when told() is taken, on a busy computer as well
    void quiet()
    {
        QElapsedTimer t;
        t.start();
        qsizetype seen = -1;
        qint64 since = 0;
        const bool calm = QTest::qWaitFor([&] {
            if (got.size() + bodies.size() != seen) {
                seen = got.size() + bodies.size();
                since = t.elapsed();
            }
            return t.elapsed() - since >= 2000;
        }, 15000);
        if (!calm) qWarning("messages still coming after 15 s");   // the comparisons tell what came
    }
    // what the hello and the presence tell of the user: all of it, but for keys, addresses, names and times
    QStringList told() const
    {
        QStringList out;
        auto keep = [&out](const QString &what, QJsonObject o) {
            for (const char *k : {"user", "node", "x", "name", "ts", "sig", "addrs", "id", "pub"}) o.remove(QString::fromLatin1(k));
            out << what + QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
        };
        for (const QJsonObject &o : got)
            if (o.value(QStringLiteral("t")).toString() == QLatin1String("hello")) keep(QStringLiteral("hello "), o);
        for (const QJsonObject &o : bodies)
            if (o.value(QStringLiteral("t")).toString() == QLatin1String("presence")) { keep(QStringLiteral("presence "), o); break; }
        return out;
    }
};

struct HiddenCore {
    QString dir;
    std::unique_ptr<RealCore> core;
    OverlayPlugin *ovl = nullptr;
    explicit HiddenCore(const QString &d, FakeSam *sam, const QVariantMap &more = {}, const QString &mode = QStringLiteral("only"), bool gap = false,
                        qint64 clockSkewMs = 0, int linkIdlePingMs = 0) : dir(d)
    {
        QDir().mkpath(dir);
        QVariantMap s{{QStringLiteral("i2p/enabled"), sam != nullptr}, {QStringLiteral("i2p/ownRouter"), sam ? sam->address() : QString()}, {QStringLiteral("i2p/trackers"), QStringList()},
                      {QStringLiteral("i2p/overlayMode"), mode}, {QStringLiteral("identity/screenName"), QStringLiteral("Alice_00000")},
                      {QStringLiteral("updates/mode"), QStringLiteral("off")}, {QStringLiteral("connection/randomizePorts"), true}};
        for (auto it = more.cbegin(); it != more.cend(); ++it) s.insert(it.key(), it.value());
        writeFile(dir + QStringLiteral("/settings.json"), QJsonDocument(QJsonObject::fromVariantMap(s)).toJson());
        ovl = static_cast<OverlayPlugin *>(createOverlayPlugin());
        OverlayPlugin::TestOptions o;
        o.dht = o.mdns = o.pex = o.reconnect = false;
        o.clockSkewMs = clockSkewMs;
        ovl->setTestOptions(o);
        ovl::OverlayTimings t;
        if (!gap) t.identityGapMaxMs = 0;
        t.presenceMs = 3000;   // the first one may go before the other's subscription has arrived
        if (linkIdlePingMs > 0) t.linkIdlePingMs = linkIdlePingMs;
        ovl->setTimings(t);
        core = std::make_unique<RealCore>(dir, QList<NetworkPlugin *>{ovl});
        core->start();
    }
    ~HiddenCore() { core->shutdown(); core.reset(); ovl::RatsNode::waitAllStopped(5000); }
};

// [i2p-2] the worker of a session held up (as synced writes hold it on a busy machine): what is sent to it waits
// until release(); a report it made before stays the newest one the plugin has
struct HeldWorker {
    QSemaphore held, go;
    QObject *ctx = nullptr;
    explicit HeldWorker(bt::BtPlugin *p)
    {
        ctx = new QObject;
        ctx->moveToThread(p->sessionThread());
        QMetaObject::invokeMethod(ctx, [this] { held.release(); go.acquire(); }, Qt::QueuedConnection);
    }
    bool wait() { return held.tryAcquire(1, 60000); }   // until the worker sits in it (what was queued before is done)
    void release()
    {
        if (!ctx) return;
        go.release();
        ctx->deleteLater();
        ctx = nullptr;
    }
    ~HeldWorker() { release(); }
};

// an open tracker that answers with one peer: a torrent that runs asks it, and then connects to the peer
struct OpenSide {
    Web tracker;
    QTcpServer peer;
    int connections = 0;
    OpenSide()
    {
        peer.listen(QHostAddress::LocalHost);
        QObject::connect(&peer, &QTcpServer::newConnection, &peer, [this] {
            while (QTcpSocket *s = peer.nextPendingConnection()) {
                ++connections;
                s->deleteLater();
            }
        });
        QByteArray compact = QByteArray::fromHex("7f000001");
        compact.append(char(peer.serverPort() >> 8)).append(char(peer.serverPort() & 0xff));
        tracker.pages.insert(QStringLiteral("/announce"), "d8:intervali60e5:peers6:" + compact + "e");
    }
    QString url() const { return tracker.url(QStringLiteral("/announce")); }
    // nothing for that long (or anything at all, at once)
    QString nothingFor(int ms)
    {
        (void)QTest::qWaitFor([&] { return !tracker.asked.isEmpty() || connections > 0; }, ms);
        if (tracker.asked.isEmpty() && connections == 0) return QString();
        return QStringLiteral("open tracker asked %1 times, %2 connections to the open peer").arg(tracker.asked.size()).arg(connections);
    }
};

QByteArray torrentOfFolder(const QString &dir, const QString &tracker, QString *id)
{
    lt::create_torrent ct(lt::list_files(QDir::toNativeSeparators(dir).toStdString()), 32768, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(dir).absolutePath()).toStdString());
    if (!tracker.isEmpty()) ct.add_tracker(tracker.toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    lt::error_code ec;
    const auto atp = lt::load_torrent_buffer(out, ec, lt::load_torrent_limits{});
    *id = QString::fromLatin1(QByteArray(atp.ti->info_hashes().v1.data(), 20).toHex());
    return QByteArray(out.data(), int(out.size()));
}

QJsonObject recordOf(const QString &dataDir, const QString &id)
{
    return QJsonDocument::fromJson(readFile(dataDir + QStringLiteral("/torrents/") + id + QStringLiteral(".json"))).object();
}
} // namespace

#ifdef Q_OS_LINUX
// a UDP socket of this process bound to the port (on any address)
bool udpBoundHere(quint16 port)
{
    QFile f(QStringLiteral("/proc/net/udp"));
    if (!f.open(QIODevice::ReadOnly)) return false;
    QSet<QString> inodes;
    for (const QByteArray &line : f.readAll().split('\n')) {
        const QList<QByteArray> w = line.simplified().split(' ');
        if (w.size() > 9 && w.at(1).endsWith(':' + QByteArray::number(port, 16).toUpper().rightJustified(4, '0'))) inodes << QString::fromLatin1(w.at(9));
    }
    for (const QFileInfo &fd : QDir(QStringLiteral("/proc/self/fd")).entryInfoList(QDir::System | QDir::Files | QDir::NoDotAndDotDot))
        for (const QString &i : std::as_const(inodes))
            if (fd.symLinkTarget().endsWith(QStringLiteral("socket:[%1]").arg(i))) return true;
    return false;
}
#endif

class TstI2pPrivacy : public QObject {
    Q_OBJECT
    QString fresh(const QString &n) { const QString d = testRoot() + QStringLiteral("/i2p-privacy-") + n; QDir(d).removeRecursively(); QDir().mkpath(d); return d; }
private slots:
    void initTestCase()
    {
        registerMetaTypes();
        netrecord::hold() = true;
    }

    // 1: a web link that turns out to be a torrent
    void webLinkThatIsATorrent()
    {
        FakeSam sam;
        Web site, tracker;
        World w(QStringLiteral("p1"), sam.address());
        writeFile(w.env.root + QStringLiteral("/seed/bbb.bin"), randomBytes(200000, 1));
        QString id;
        site.pages.insert(QStringLiteral("/x.torrent"), torrentOf(w.env.root + QStringLiteral("/seed/bbb.bin"), tracker.url(QStringLiteral("/announce")), &id));
        site.redirects.insert(QStringLiteral("/dl?id=5"), site.url(QStringLiteral("/x.torrent")));
        w.up();
        for (const char *link : {"/dl?id=5", "/x.torrent?passkey=abc", "/x.torrent"})
            QVERIFY2(w.only(site.url(QString::fromLatin1(link))).isEmpty(), link);
        // the same as the default of new torrents
        w.env.settings.setValue(QString(keys::i2p::TorrentMode), QStringLiteral("only"));
        QVERIFY(w.only(site.url(QStringLiteral("/dl?id=5")), -1).isEmpty());
        QTest::qWait(2500);
        QCOMPARE(site.asked, QStringList());
        // a file of a search result (its hash is known, so it is no torrent) that is one all the same: it stops there
        DownloadRequest r;
        r.uri = site.url(QStringLiteral("/dl?id=5"));
        r.hashes.sha1 = QByteArray(20, 'a');
        w.env.engine->download(r);
        QTest::qWait(6000);
        QCOMPARE(tracker.asked, QStringList());
        QVERIFY2(w.be->torrents().isEmpty(), "a torrent was started");
        const QList<TransferInfo> l = w.env.engine->downloads();
        QCOMPARE(l.size(), 1);
        QVERIFY2(l.first().state == TransferState::Error, qPrintable(l.first().statusText + site.asked.join(QLatin1Char(' '))));
    }

    // 2, 3, 6: the hidden identity neither searches nor downloads, and continues nothing of the open one
    void hiddenIdentityAsksForNoFiles()
    {
        FakeSam sam;
        WirePeer peer(sam, fresh(QStringLiteral("p2-peer")));
        HiddenCore c(fresh(QStringLiteral("p2")), &sam);
        QVERIFY(peer.linkTo(c.ovl));
        // a download with a source the open identity found (the peer's user)
        DownloadRequest r;
        r.name = QStringLiteral("bait.bin");
        r.size = 100000;
        r.hashes.sha1 = QByteArray(20, 'b');
        SearchSource src;
        src.net = Net::Overlay;
        src.user.net = Net::Overlay;
        src.user.id = peer.id.userId();
        src.extra.insert(QStringLiteral("node"), peer.node->nodeId());
        r.sources = {src};
        c.core->transfers()->download(r);
        SearchQuery q;
        q.text = QStringLiteral("big buck bunny");
        c.core->search()->startSearch(q);
        FileHashes h;
        h.sha1 = r.hashes.sha1;
        QVERIFY(!c.ovl->openSource(QStringLiteral("x"), h, 100000, src));
        UserRef u;
        u.net = Net::Overlay;
        u.id = peer.id.userId();
        c.core->users()->browse(u);
        c.core->users()->addToHotlist(u);
        QTest::qWait(5000);
        QStringList types;
        for (const QJsonObject &o : std::as_const(peer.got)) types << o.value(QStringLiteral("t")).toString();
        types.removeAll(QStringLiteral("hello"));
        QCOMPARE(types, QStringList());
        QVERIFY2(peer.topics.filter(QStringLiteral("mx/search")).isEmpty() && peer.topics.filter(QStringLiteral("mx/hashlinks")).isEmpty(), qPrintable(peer.topics.join(QLatin1Char(','))));
    }

    // 4, 5: what can be asked has one answer, whatever the user's settings, lists and uploads are
    void hiddenIdentityAnswersAlike()
    {
        FakeSam sam;
        WirePeer a(sam, fresh(QStringLiteral("p4-a"))), b(sam, fresh(QStringLiteral("p4-b")));
        const QString shared = fresh(QStringLiteral("p4-shared"));
        writeFile(shared + QStringLiteral("/bbb.bin"), randomBytes(50000, 4));
        QStringList plain, special, plainTold, specialTold;
        a.got.clear();
        b.got.clear();
        {
            HiddenCore c(fresh(QStringLiteral("p4")), &sam);
            QVERIFY(a.linkTo(c.ovl));
            QTRY_VERIFY_WITH_TIMEOUT(!a.told().filter(QStringLiteral("presence ")).isEmpty(), 15000);
            a.quiet();
            plainTold = a.told();
            QVERIFY2(a.unrounded().isEmpty(), qPrintable(a.unrounded().join(QLatin1Char(' '))));
            plain = a.ask(c.ovl);
        }
        QVERIFY2(plain.join(QString()).contains(QStringLiteral("pm_ack")), qPrintable(plain.join(QLatin1Char('\n'))));
        {
            HiddenCore c(fresh(QStringLiteral("p4x")), &sam,
                         {{QStringLiteral("messages/allowPrivateMessages"), QStringLiteral("hotlist")}, {QStringLiteral("messages/allowBrowse"), QStringLiteral("nobody")},
                          {QStringLiteral("messages/allowWhois"), false}, {QStringLiteral("transfers/maxUploads"), 17}, {QStringLiteral("identity/connection"), QStringLiteral("FTTH")},
                          {QStringLiteral("messages/autoReply"), true}, {QStringLiteral("messages/autoReplyText"), QStringLiteral("Alice is away")},
                          {QStringLiteral("queue/changeSpeedWhenBusy"), true}});
            c.core->library()->addFolder(shared);
            UserRef u;
            u.net = Net::Overlay;
            u.id = b.id.userId();
            c.core->users()->ignore(u, true);
            QVERIFY(b.linkTo(c.ovl));
            QTRY_VERIFY_WITH_TIMEOUT(!b.told().filter(QStringLiteral("presence ")).isEmpty(), 15000);
            b.quiet();
            specialTold = b.told();
            special = b.ask(c.ovl);
        }
        // [i2p-4] a failure shows every list whole (the CI log keeps only the FAIL! line and its message)
        const auto all = [&](const QStringList &more = {}) {
            QStringList out;
            const QList<QPair<const char *, QStringList>> l{{"plain", plain}, {"special", special}, {"plainTold", plainTold}, {"specialTold", specialTold}, {"other", more}};
            for (const auto &p : l) out << QStringLiteral("%1 (%2): [%3]").arg(QLatin1String(p.first)).arg(p.second.size()).arg(p.second.join(QStringLiteral(" | ")));
            return out.join(QLatin1Char('\n'));
        };
        QVERIFY2(special == plain, qPrintable(all()));
        QVERIFY2(plainTold.size() == 2, qPrintable(all()));   // one hello, one presence
        QVERIFY2(specialTold == plainTold, qPrintable(all()));
        {   // the automatic reply goes to nobody
            HiddenCore c(fresh(QStringLiteral("p4y")), &sam, {{QStringLiteral("messages/autoReply"), true}, {QStringLiteral("messages/autoReplyText"), QStringLiteral("Alice is away")}});
            WirePeer d(sam, fresh(QStringLiteral("p4-d")));
            QVERIFY(d.linkTo(c.ovl));
            const QStringList other = d.ask(c.ovl);
            QVERIFY2(other == plain, qPrintable(all(other)));
        }
    }

    // [i2p-2] the times the hidden identity sent to a peer that are neither the others' time (within real -70 s ..
    // +5 s) nor, when allowed, its coarse clock (see OverlayPlugin::wireNow(): the own clock moved back by the shift
    // of its identity, in steps of 30 s: never ahead of the own clock, never within 30 s of it, at most 5 minutes
    // behind); pings must count up, not tell a time
    static QStringList offTimes(const WirePeer &w, const OverlayPlugin *p, qint64 skew, bool coarseAllowed, bool othersAllowed)
    {
        QStringList off;
        const qint64 real = QDateTime::currentMSecsSinceEpoch();
        for (const QList<QJsonObject> *l : {&w.got, &w.bodies})
            for (const QJsonObject &o : *l) {
                const QString t = o.value(QStringLiteral("t")).toString();
                if (t == QLatin1String("pong")) continue;   // the peer's own time, echoed
                const qint64 ts = qint64(o.value(QStringLiteral("ts")).toDouble());
                if (!o.contains(QStringLiteral("ts"))) continue;
                const qint64 own = real + skew;   // when checked: it was sent a little before
                const bool coarse = ts % OverlayPlugin::kCoarseStepMs == 0 && ts <= own - OverlayPlugin::kCoarseShiftMinMs
                                    && ts >= own + p->coarseShiftMs() - OverlayPlugin::kCoarseStepMs - 20000 && ts >= own - 300000 - 20000;
                const bool others = ts >= real - 70000 && ts <= real + 5000;
                if (!(coarseAllowed && coarse) && !(othersAllowed && others)) off << QStringLiteral("%1 %2 s").arg(t).arg((ts - real) / 1000);
            }
        for (const qint64 n : w.pings)
            if (n <= 0 || n > 1000000) off << QStringLiteral("ping %1").arg(n);
        return off;
    }

    // third round, T2: the hidden identity does not tell how far its computer's clock is off: what it sends follows the
    // time of the others, or before it heard one its clock made coarse, never its exact clock
    void hiddenClockNotTold()
    {
        for (const qint64 skew : {qint64(420000), qint64(-420000)}) {   // beyond the coarse clock's 5 minutes
            FakeSam sam;
            WirePeer a(sam, fresh(QStringLiteral("p4c-a")));
            HiddenCore c(fresh(QStringLiteral("p4c")), &sam, {}, QStringLiteral("only"), false, skew);
            // [i2p-2] the hello comes 2.5 s after the link: the first presence used to go before it, with the own
            // clock (seen on macOS, where the link is slower); now with the coarse one
            QVERIFY(a.linkTo(c.ovl, 15000, 2500));
            QTRY_VERIFY_WITH_TIMEOUT(!a.told().filter(QStringLiteral("presence ")).isEmpty(), 15000);
            const QStringList off = offTimes(a, c.ovl, skew, true, true);
            QVERIFY2(off.isEmpty(), qPrintable(QStringLiteral("clock off by %1 s: ").arg(skew / 1000) + off.join(QStringLiteral(", "))));
            // once its hello came, only the others' time
            QTest::qWait(1000);
            a.got.clear();
            a.bodies.clear();
            QTRY_VERIFY_WITH_TIMEOUT(!a.told().filter(QStringLiteral("presence ")).isEmpty(), 15000);
            const QStringList later = offTimes(a, c.ovl, skew, false, true);
            QVERIFY2(later.isEmpty(), qPrintable(QStringLiteral("clock off by %1 s: ").arg(skew / 1000) + later.join(QStringLiteral(", "))));
        }
    }

    // [i2p-2] review C1, and the owner's coarse clock: a first peer that stays silent, or tells no usable time (0, or
    // 20 minutes off), gets only the coarse clock, in every message (never within 30 s of the own clock: the shift of
    // the identity stays hidden); the pings count up. Once somebody tells a usable time, what is sent follows it
    void hiddenClockNotToldToAnyFirstPeer()
    {
        for (const qint64 skew : {qint64(420000), qint64(-420000)}) {   // beyond the coarse clock's 5 minutes
            FakeSam sam;
            HiddenCore c(fresh(QStringLiteral("p4o")), &sam, {}, QStringLiteral("only"), false, skew, 500);
            QVERIFY(-c.ovl->coarseShiftMs() >= OverlayPlugin::kCoarseShiftMinMs && -c.ovl->coarseShiftMs() <= OverlayPlugin::kCoarseShiftMaxMs);
            WirePeer silent(sam, fresh(QStringLiteral("p4o-s"))), zero(sam, fresh(QStringLiteral("p4o-z"))), distant(sam, fresh(QStringLiteral("p4o-f")));
            QVERIFY(silent.linkTo(c.ovl, 15000, 0, WirePeer::kNoHello));
            QVERIFY(zero.linkTo(c.ovl, 15000, 0, 0));
            QVERIFY(distant.linkTo(c.ovl, 15000, 0, QDateTime::currentMSecsSinceEpoch() + 20 * 60000));
            QTRY_VERIFY_WITH_TIMEOUT(!zero.pings.isEmpty() && !distant.pings.isEmpty(), 20000);   // a link quiet for 4 s
            QTRY_VERIFY_WITH_TIMEOUT(zero.topics.filter(QStringLiteral(" presence")).size() >= 3, 20000);   // presence every 3 s
            for (const auto &[w, who] : {std::pair<WirePeer *, const char *>{&silent, "silent"}, {&zero, "zero"}, {&distant, "distant"}}) {
                const QStringList off = offTimes(*w, c.ovl, skew, true, false);
                QVERIFY2(off.isEmpty(), qPrintable(QStringLiteral("clock off by %1 s, to the %2 peer: ").arg(skew / 1000).arg(QLatin1String(who)) + off.join(QStringLiteral(", "))));
            }
            QVERIFY(!zero.got.isEmpty() && zero.got.first().value(QStringLiteral("t")).toString() == QLatin1String("hello"));
            // an honest peer: its time is used from then on, towards everybody
            WirePeer honest(sam, fresh(QStringLiteral("p4o-h")));
            QVERIFY(honest.linkTo(c.ovl));
            QTest::qWait(1000);
            for (WirePeer *w : {&honest, &silent, &zero, &distant}) {
                w->got.clear();
                w->bodies.clear();
                w->topics.clear();
            }
            QTRY_VERIFY_WITH_TIMEOUT(!honest.told().filter(QStringLiteral("presence ")).isEmpty() && !zero.told().filter(QStringLiteral("presence ")).isEmpty(), 15000);
            for (const auto &[w, who] : {std::pair<WirePeer *, const char *>{&honest, "honest"}, {&silent, "silent"}, {&zero, "zero"}, {&distant, "distant"}}) {
                const QStringList off = offTimes(*w, c.ovl, skew, false, true);
                QVERIFY2(off.isEmpty(), qPrintable(QStringLiteral("clock off by %1 s, to the %2 peer: ").arg(skew / 1000).arg(QLatin1String(who)) + off.join(QStringLiteral(", "))));
            }
        }
    }

    // [i2p-2] the shift of the coarse clock belongs to the hidden identity: the same after a restart and after the
    // mode went off and on again (averaging runs gains nothing), a new one for a new hidden identity
    void coarseShiftStaysWithTheIdentity()
    {
        FakeSam sam;
        const QString dir = fresh(QStringLiteral("p4k"));
        qint64 first = 0;
        QString user;
        {
            HiddenCore c(dir, &sam);
            first = c.ovl->coarseShiftMs();
            user = c.ovl->localUser().id;
            QVERIFY(-first >= OverlayPlugin::kCoarseShiftMinMs && -first <= OverlayPlugin::kCoarseShiftMaxMs);
        }
        {
            HiddenCore c(dir, &sam);
            QCOMPARE(c.ovl->localUser().id, user);
            QCOMPARE(c.ovl->coarseShiftMs(), first);
            c.core->settings()->setValue(QString(keys::i2p::OverlayMode), QStringLiteral("off"));
            QTest::qWait(300);
            c.core->settings()->setValue(QString(keys::i2p::OverlayMode), QStringLiteral("only"));
            QTRY_COMPARE(c.ovl->localUser().id, user);
            QCOMPARE(c.ovl->coarseShiftMs(), first);
        }
        QStringList gone;   // the hidden identity's folder (beside the open one, "-i2p")
        for (QDirIterator it(dir, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories); it.hasNext();) {
            const QString d = it.next();
            if (d.endsWith(QLatin1String("-i2p"))) gone << d;
        }
        QCOMPARE(gone.size(), 1);
        QVERIFY(QDir(gone.first()).removeRecursively());
        HiddenCore c(dir, &sam);
        QVERIFY(c.ovl->localUser().id != user);
        QVERIFY(c.ovl->coarseShiftMs() != first);
        QVERIFY(-c.ovl->coarseShiftMs() >= OverlayPlugin::kCoarseShiftMinMs && -c.ovl->coarseShiftMs() <= OverlayPlugin::kCoarseShiftMaxMs);
    }

    // [i2p-2] a hidden user whose clock is almost 5 minutes fast sets a topic and a MOTD before it heard anybody's time
    // (the coarse clock): somebody who comes later takes them (others refuse what is more than 5 minutes ahead)
    void coarseTopicIsTaken()
    {
        FakeSam sam;
        HiddenCore s(fresh(QStringLiteral("p4t-s")), &sam, {}, QStringLiteral("only"), false, 290000);
        QTRY_VERIFY_WITH_TIMEOUT(s.ovl->node() && !s.ovl->node()->i2pAddress().isEmpty(), 15000);
        s.core->chat()->joinRoom(QStringLiteral("Lobby"));
        QTRY_VERIFY(!s.core->chat()->joinedRooms().isEmpty());
        const QString room = s.core->chat()->joinedRooms().first().id;
        s.ovl->setTopic(room, QStringLiteral("Big Buck Bunny tonight"));
        s.ovl->setMotd(room, QStringLiteral("Debian and Ubuntu images only"));
        HiddenCore r(fresh(QStringLiteral("p4t-r")), &sam);
        QTRY_VERIFY_WITH_TIMEOUT(r.ovl->node() && !r.ovl->node()->i2pAddress().isEmpty(), 15000);
        r.ovl->connectPeer(s.ovl->node()->i2pAddress());
        QTRY_VERIFY_WITH_TIMEOUT(r.ovl->connectedUsers() == 1 && s.ovl->connectedUsers() == 1, 20000);
        r.core->chat()->joinRoom(QStringLiteral("Lobby"));
        auto lobby = [&r] {
            for (const ChatRoomInfo &i : r.core->chat()->joinedRooms())
                if (i.name.startsWith(QLatin1String("Lobby"), Qt::CaseInsensitive)) return i;
            return ChatRoomInfo();
        };
        QTRY_COMPARE_WITH_TIMEOUT(lobby().topic, QStringLiteral("Big Buck Bunny tonight"), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(lobby().motd, QStringLiteral("Debian and Ubuntu images only"), 10000);
    }

    // owner's decision: OctoMX over I2P is chat only, also for the usual identity that is "also" there: over its I2P
    // links nothing is searched, browsed, asked about or sent of the files
    void alsoIsChatOnlyOverI2p()
    {
        FakeSam sam;
        WirePeer peer(sam, fresh(QStringLiteral("p4z-peer")));
        const QString shared = fresh(QStringLiteral("p4z-shared"));
        writeFile(shared + QStringLiteral("/bbb.bin"), randomBytes(50000, 6));
        HiddenCore c(fresh(QStringLiteral("p4z")), &sam, {}, QStringLiteral("also"));
        c.core->library()->addFolder(shared);
        QVERIFY(peer.linkTo(c.ovl));
        QStringList types;
        for (const QString &a : peer.ask(c.ovl)) types << QJsonDocument::fromJson(a.toUtf8()).object().value(QStringLiteral("t")).toString();
        QCOMPARE(types, QStringList{QStringLiteral("pm_ack")});
        SearchQuery q;
        q.text = QStringLiteral("big buck bunny");
        c.core->search()->startSearch(q);
        UserRef u;
        u.net = Net::Overlay;
        u.id = peer.id.userId();
        c.core->users()->browse(u);
        QTest::qWait(4000);
        for (const QJsonObject &o : std::as_const(peer.got)) types << o.value(QStringLiteral("t")).toString();
        types.removeAll(QStringLiteral("hello"));
        types.removeAll(QStringLiteral("pm_ack"));
        QCOMPARE(types, QStringList());
        QVERIFY2(peer.topics.filter(QStringLiteral("mx/search")).isEmpty() && peer.topics.filter(QStringLiteral("mx/hashlinks")).isEmpty(), qPrintable(peer.topics.join(QLatin1Char(','))));
    }

    // 7: one identity does not follow the other at once, in both directions
    void identitiesDoNotFollowEachOther()
    {
        FakeSam sam;
        const QString dir = fresh(QStringLiteral("p7"));
        const auto online = [](const HiddenCore &c) { return c.ovl->node() && c.ovl->node()->isRunning(); };
        {
            HiddenCore open(dir, &sam, {}, QStringLiteral("off"), true);
            QTRY_VERIFY(online(open));
            const QString before = open.ovl->localUser().id;
            open.core->settings()->setValue(QString(keys::i2p::OverlayMode), QStringLiteral("only"));
            QTRY_VERIFY(open.ovl->localUser().id != before);
            QTest::qWait(3000);
            QVERIFY2(!online(open), "the hidden identity came online at once");
            QVERIFY2(open.ovl->status().statusText.contains(QStringLiteral("two identities")), qPrintable(open.ovl->status().statusText));
            open.core->settings()->setValue(QString(keys::i2p::OverlayMode), QStringLiteral("off"));   // a change of mind: the open one was the last
            QTRY_VERIFY(online(open));
        }
        {   // the same over a restart, and back
            HiddenCore c(dir, &sam, {}, QStringLiteral("only"), true);
            QTest::qWait(3000);
            QVERIFY(!online(c));
        }
        { HiddenCore c(dir, &sam); QTRY_VERIFY(online(c)); }
        {
            HiddenCore c(dir, &sam, {}, QStringLiteral("off"), true);
            QTest::qWait(3000);
            QVERIFY(!online(c));
        }
    }

    // 8, 10: the change to "only" is quiet, and a record of the open session that survives is not used
    void openRecordThatSurvives()
    {
        FakeSam sam;
        Web tracker;
        World w(QStringLiteral("p8"), sam.address());
        const QString file = w.env.root + QStringLiteral("/seed/a.bin");
        writeFile(file, randomBytes(200000, 2));
        QString id, err;
        const QByteArray t = torrentOf(file, tracker.url(QStringLiteral("/announce")), &id);
        w.up(false);
        // added paused: it never ran openly, so it may become "only" (third round, T1)
        QCOMPARE(w.be->addTorrent(QString(), t, w.env.root + QStringLiteral("/seed"), true, {}, &err), id);
        QTest::qWait(1500);
        const QString from = w.env.root + QStringLiteral("/bt/torrents/"), kept = w.env.root + QStringLiteral("/kept/");
        QDir().mkpath(kept);
        for (const QString &f : QDir(from).entryList({id + QStringLiteral("*")}, QDir::Files)) QFile::copy(from + f, kept + f);
        tracker.asked.clear();
        QVERIFY(w.be->setTorrentI2pMode(id, I2pMode::Only));
        QTest::qWait(2500);
        QCOMPARE(tracker.asked, QStringList());
        w.down();
        for (const QString &f : QDir(kept).entryList(QDir::Files)) QFile::copy(kept + f, from + f);   // as a crash or a locked file leaves it
        w.up(false);
        QTest::qWait(3000);
        QCOMPARE(tracker.asked, QStringList());
        QCOMPARE(w.be->torrentI2pMode(id), I2pMode::Only);
        QCOMPARE(w.be->torrents().count(id), 1);
        QVERIFY(!QFile::exists(from + id + QStringLiteral(".json")));
    }

    // round 2, R2: back from "only" to normal: nobody inside I2P is told that it stopped, the open session starts it
    // only a while later, and the torrents that stay over I2P take a new I2P address
    void onlyBackToNormal()
    {
        FakeSam sam;
        Web tracker;
        World w(QStringLiteral("p8b"), sam.address());
        w.env.settings.setValue(QString(keys::i2p::Trackers), QStringList{sam.tracker()});
        const QString file = w.env.root + QStringLiteral("/seed/c.bin");
        writeFile(file, randomBytes(200000, 5));
        QString id, err;
        const QByteArray t = torrentOf(file, tracker.url(QStringLiteral("/announce")), &id);
        w.switchMinMs = 4000;
        w.switchMaxMs = 4500;
        w.up(false);
        QCOMPARE(w.be->addTorrentI2p(QString(), t, w.env.root + QStringLiteral("/seed"), false, {}, I2pMode::Only, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 40000);
        QTRY_VERIFY_WITH_TIMEOUT(w.be->snapshot(id).finished, 10000);
        QTest::qWait(1500);
        QSet<QByteArray> before;
        for (const QByteArray &s : sam.sessions()) before << sam.destinationOf(s);
        QVERIFY(!before.isEmpty());
        QCOMPARE(tracker.asked, QStringList());
        sam.clearAnnounces();
        QElapsedTimer since;
        since.start();
        QVERIFY(w.be->setTorrentI2pMode(id, I2pMode::Off));
        QCOMPARE(w.be->torrentI2pMode(id), I2pMode::Off);
        QTest::qWait(1500);
        QStringList told;
        for (const QUrl &u : sam.announces()) told << u.query();
        QVERIFY2(told.filter(QStringLiteral("event=stopped")).isEmpty(), qPrintable(told.join(QLatin1Char(' '))));
        QVERIFY2(w.be->snapshot(id).statusText.startsWith(QStringLiteral("Starts at")), qPrintable(w.be->snapshot(id).statusText));
        QTRY_VERIFY_WITH_TIMEOUT(!tracker.asked.isEmpty(), 20000);
        QVERIFY2(since.elapsed() >= 3900, qPrintable(QString::number(since.elapsed())));
        for (const QUrl &u : sam.announces()) told << u.query();
        QVERIFY2(told.filter(QStringLiteral("event=stopped")).isEmpty(), qPrintable(told.join(QLatin1Char(' '))));
        // third round, T1 (c): the torrents that stay keep their address (a new one at this moment would only be the old
        // one's successor)
        QTest::qWait(2000);
        for (const QByteArray &s : sam.sessions())
            QVERIFY2(before.contains(sam.destinationOf(s)), "a new I2P address came at the moment of the change");
    }

    // third round, T1 (a, b): whether a torrent ran openly is known, also after a restart: the pieces and the amount left
    // that it showed there could tie it to the I2P address, and through that address to the other "only" torrents.
    // [i2p-616] issue #70: it no longer keeps it from becoming "only" (the window asks first); ranOpenlyBecomesOnly
    // (tst_i2p_bt) shows that nothing of the normal network is touched after the change
    void onlyIfItNeverRanOpenly()
    {
        FakeSam sam;
        Web tracker;
        World w(QStringLiteral("p8d"), sam.address());
        const QString ran = w.env.root + QStringLiteral("/seed/ran.bin"), never = w.env.root + QStringLiteral("/seed/never.bin");
        writeFile(ran, randomBytes(100000, 9));
        writeFile(never, randomBytes(100000, 10));
        QString ranId, neverId, err;
        const QByteArray tr = torrentOf(ran, tracker.url(QStringLiteral("/announce")), &ranId);
        const QByteArray tn = torrentOf(never, tracker.url(QStringLiteral("/announce")), &neverId);
        w.up(false);
        QCOMPARE(w.be->addTorrent(QString(), tr, w.env.root + QStringLiteral("/seed"), false, {}, &err), ranId);
        QCOMPARE(w.be->addTorrent(QString(), tn, w.env.root + QStringLiteral("/seed"), true, {}, &err), neverId);
        QTRY_VERIFY_WITH_TIMEOUT(!tracker.asked.isEmpty(), 60000);   // [flaky-1] the announce comes after synced writes
        QTest::qWait(1500);
        QVERIFY(w.be->snapshot(ranId).ranOpenly);
        QVERIFY(!w.be->snapshot(neverId).ranOpenly);
        QVERIFY(w.be->setTorrentI2pMode(neverId, I2pMode::Only));
        QCOMPARE(w.be->torrentI2pMode(neverId), I2pMode::Only);
        // back to normal and run there: closed from then on, also after a restart
        QVERIFY(w.be->setTorrentI2pMode(neverId, I2pMode::Off));
        QTRY_VERIFY(w.be->torrents().contains(neverId));
        tracker.asked.clear();
        w.be->resumeTorrent(neverId);
        QTRY_VERIFY_WITH_TIMEOUT(!tracker.asked.isEmpty(), 60000);   // [flaky-1] the announce comes after synced writes
        QTest::qWait(1500);
        QVERIFY(w.be->snapshot(neverId).ranOpenly);
        w.down();
        w.up(false);
        // [flaky-1] restored first: before, a fixed 1.5 s, and a torrent not restored yet was refused for not being known
        QTRY_VERIFY_WITH_TIMEOUT(w.be->torrents().contains(ranId) && w.be->torrents().contains(neverId), 60000);
        QVERIFY(w.be->snapshot(ranId).ranOpenly);
        QVERIFY(w.be->snapshot(neverId).ranOpenly);
        QCOMPARE(w.be->torrentI2pMode(ranId), I2pMode::Off);
    }

    // fourth round, F1: a torrent counts as run on the normal network from the moment it is resumed there (libtorrent
    // announces at once), and the disk says so before it runs: not only after the next look at its state
    void runsFromTheResume()
    {
        FakeSam sam;
        World w(QStringLiteral("p8e"), sam.address());
        const QString file = w.env.root + QStringLiteral("/seed/r.bin");
        writeFile(file, randomBytes(100000, 11));
        QString id, err;
        const QByteArray t = torrentOf(file, QString(), &id);
        w.up(false);
        QCOMPARE(w.be->addTorrent(QString(), t, w.env.root + QStringLiteral("/seed"), true, {}, &err), id);
        const QString rec = w.env.root + QStringLiteral("/bt/torrents/") + id + QStringLiteral(".json");
        QTRY_VERIFY(QJsonDocument::fromJson(readFile(rec)).object().value(QStringLiteral("notRun")).toBool());
        QTest::qWait(1500);
        w.be->resumeTorrent(id);
        QVERIFY2(w.be->snapshot(id).ranOpenly, "a resumed torrent still counts as never run");   // [i2p-616] asked, not refused
        w.down();   // as a crash right after the resume: the record on the disk is what counts
        QVERIFY2(!QJsonDocument::fromJson(readFile(rec)).object().value(QStringLiteral("notRun")).toBool(), "a resumed torrent still counts as never run");
        w.up(false);
        QTRY_VERIFY_WITH_TIMEOUT(w.be->torrents().contains(id), 60000);
        QVERIFY(w.be->snapshot(id).ranOpenly);
    }

    // fourth round, F2: a new "only" torrent whose file is in its folder already (removed earlier keeping it, or left by a
    // download on the normal network) does not take it up: nothing of it is counted as there, and the download stops
    // with a word why
    void onlyTakesNothingFromTheDisk()
    {
        FakeSam sam;
        World w(QStringLiteral("p8f"), sam.address());
        const QString file = w.env.root + QStringLiteral("/incoming/k.bin");
        writeFile(file, randomBytes(150000, 12));
        QString tid;
        writeFile(w.env.root + QStringLiteral("/k.torrent"), torrentOf(file, QString(), &tid));
        w.up();
        const QString id = w.only(w.env.root + QStringLiteral("/k.torrent"));
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(w.env.info(id).state == TransferState::Paused, 15000);
        QVERIFY2(w.env.info(id).statusText.contains(QStringLiteral("did not come over I2P")), qPrintable(w.env.info(id).statusText));
        QTest::qWait(2000);
        const TorrentSnapshot sn = w.be->snapshot(tid);
        QVERIFY2(sn.totalDone == 0 && !sn.finished, qPrintable(QStringLiteral("%1 bytes there, %2").arg(sn.totalDone).arg(sn.statusText)));
        QCOMPARE(w.be->torrentI2pMode(tid), I2pMode::Only);
        QVERIFY(QFileInfo(file).size() == 150000);   // nothing of it was deleted
    }

    // fourth round, F3: the engine's database says "only", but the session has the torrent open and ran it there.
    // [i2p-616] issue #70: the session no longer refuses "only" for that, so the stricter side wins (Download::
    // followSession): the torrent is made "only" again, without an error and without a word of the normal network.
    // Round 2: since 6.16 a crash between the writes of a change never leaves this state (the engine writes "only" after
    // the session and leaves it before it); an older version that left "only" did
    void engineFollowsWhenTheSessionRefuses()
    {
        FakeSam sam;
        World w(QStringLiteral("p9b"), sam.address());
        const QString hash = QString(40, QLatin1Char('d'));
        w.up();
        const QString id = w.only(QStringLiteral("magnet:?xt=urn:btih:") + hash);
        QVERIFY(!id.isEmpty());
        QTRY_COMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        QTest::qWait(1500);
        w.down();
        // the session alone: back to the normal network, and run there
        w.up(false);
        QTRY_VERIFY(w.be->torrents().contains(hash));
        QVERIFY(w.be->setTorrentI2pMode(hash, I2pMode::Off));
        QTRY_VERIFY(w.be->torrents().contains(hash) && w.be->torrentI2pMode(hash) == I2pMode::Off);
        w.be->resumeTorrent(hash);
        const QString rec = w.env.root + QStringLiteral("/bt/torrents/") + hash + QStringLiteral(".json");
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(rec) && !QJsonDocument::fromJson(readFile(rec)).object().value(QStringLiteral("notRun")).toBool(), 15000);
        QTRY_VERIFY(w.be->snapshot(hash).statusText.contains(QStringLiteral("metadata")));   // it runs there
        w.down();
        w.notices.clear();
        w.up();
        QTest::qWait(2500);
        QCOMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);   // [i2p-616] was Off: refused
        QCOMPARE(w.env.info(id).i2pMode, int(I2pMode::Only));
        QVERIFY2(w.env.info(id).state != TransferState::Error, qPrintable(w.env.info(id).statusText));
        QVERIFY2(w.env.info(id).errorText.isEmpty(), qPrintable(w.env.info(id).errorText));
        QVERIFY2(w.notices.filter(QStringLiteral("normal network")).isEmpty(), qPrintable(w.notices.join(QLatin1Char('|'))));
        w.down();
        w.up();   // and both say so after another start
        QTest::qWait(2500);
        QCOMPARE(w.env.info(id).i2pMode, int(I2pMode::Only));
        QCOMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
    }

    // [i2p-616] round 2 (review 3): the program is killed between the two writes of a change to or from "only" (the
    // session's and the engine's; Tuning::i2pStopBetweenWrites stops there and leaves the disk as it is). The torrent
    // has a tracker and a peer of the normal network. The stricter side is written first, so the next start is quiet:
    // not one request to that tracker, not one connection to that peer, and the torrent is "only" (to "only": as the
    // user asked; leaving it: the leave is lost, the safe side). Up to 6.15 the engine wrote "only" first: the open
    // session announced the torrent at the next start before the engine moved it (red: "open tracker asked 1 times")
    void killedBetweenTheWritesStartsQuiet_data()
    {
        QTest::addColumn<bool>("toOnly");
        QTest::newRow("to only") << true;
        QTest::newRow("leaving only") << false;
    }
    void killedBetweenTheWritesStartsQuiet()
    {
        QFETCH(bool, toOnly);
        FakeSam sam;
        Web tracker;
        QTcpServer canary;   // a peer of the normal network: it counts the connections it gets
        QVERIFY(canary.listen(QHostAddress::LocalHost));
        int reached = 0;
        QObject::connect(&canary, &QTcpServer::newConnection, &canary, [&] {
            while (QTcpSocket *c = canary.nextPendingConnection()) {
                ++reached;
                c->setParent(&canary);
            }
        });
        World w(toOnly ? QStringLiteral("r616k1") : QStringLiteral("r616k2"), sam.address());
        bool stopNow = false;
        w.env.tuning.i2pStopBetweenWrites = [&stopNow](const QString &) { return stopNow; };
        const QString hash = QString(40, toOnly ? QLatin1Char('a') : QLatin1Char('b'));
        const QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + hash + QStringLiteral("&tr=") +
                               QString::fromLatin1(QUrl::toPercentEncoding(tracker.url(QStringLiteral("/announce")))) +
                               QStringLiteral("&x.pe=127.0.0.1:%1").arg(canary.serverPort());
        w.up();
        const QString id = w.only(magnet, int(toOnly ? I2pMode::Off : I2pMode::Only));
        QVERIFY(!id.isEmpty());
        if (toOnly) {   // the control: it runs openly, the tracker and the peer hear of it
            QTRY_VERIFY_WITH_TIMEOUT(!tracker.asked.isEmpty() && reached > 0, 60000);
        } else {
            QTRY_COMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        }
        QTest::qWait(1500);
        stopNow = true;
        QVERIFY(!w.env.engine->setI2pMode(id, int(toOnly ? I2pMode::Only : I2pMode::Off)));   // stopped between the writes
        stopNow = false;
        qInfo("between the writes: session mode %d", int(w.be->torrentI2pMode(hash)));
        w.down();
        tracker.asked.clear();
        reached = 0;
        w.up();
        QTRY_COMPARE_WITH_TIMEOUT(w.env.info(id).i2pMode, int(I2pMode::Only), 15000);
        QTest::qWait(8000);
        qInfo("at the next start: open tracker asked %d times, open peer reached %d times; mode %d", int(tracker.asked.size()), reached,
              int(w.be->torrentI2pMode(hash)));
        QVERIFY2(tracker.asked.isEmpty(), qPrintable(tracker.asked.join(QLatin1Char(' '))));
        QCOMPARE(reached, 0);
        QCOMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        QVERIFY2(!QFileInfo::exists(w.env.root + QStringLiteral("/bt/torrents/") + hash + QStringLiteral(".json")), "an open record is left");
    }

    // [rev2-i2pmode-616] the second look: the kill comes inside the session's change to "only", after the hidden record
    // was written and before the open one was deleted. Both records are on the disk, and the engine still says open
    // (its "only" is written after the session). The open record and its resume data are put back as they were before
    // the change. The next start must be quiet: not one request to the open tracker, not one connection to the open
    // peer, the open record removed, and the torrent "only" on both sides
    void revBothRecordsOnDiskStartQuiet()
    {
        FakeSam sam;
        Web tracker;
        QTcpServer canary;
        QVERIFY(canary.listen(QHostAddress::LocalHost));
        int reached = 0;
        QObject::connect(&canary, &QTcpServer::newConnection, &canary, [&] {
            while (QTcpSocket *c = canary.nextPendingConnection()) {
                ++reached;
                c->setParent(&canary);
            }
        });
        World w(QStringLiteral("r2616b"), sam.address());
        bool stopNow = false;
        w.env.tuning.i2pStopBetweenWrites = [&stopNow](const QString &) { return stopNow; };
        const QString hash = QString(40, QLatin1Char('c'));
        const QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + hash + QStringLiteral("&tr=") +
                               QString::fromLatin1(QUrl::toPercentEncoding(tracker.url(QStringLiteral("/announce")))) +
                               QStringLiteral("&x.pe=127.0.0.1:%1").arg(canary.serverPort());
        const QString openDir = w.env.root + QStringLiteral("/bt/torrents/");
        const QString hiddenRec = w.env.root + QStringLiteral("/bt/i2p/torrents/") + hash + QStringLiteral(".json");
        w.up();
        const QString id = w.only(magnet, int(I2pMode::Off));
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!tracker.asked.isEmpty() && reached > 0, 60000);   // the control: it runs openly
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(openDir + hash + QStringLiteral(".json")), 15000);
        w.down();
        QHash<QString, QByteArray> saved;   // the open record (and its resume data) as they were before the change
        for (const QString &f : QDir(openDir).entryList({hash + QStringLiteral(".*")}, QDir::Files)) saved.insert(f, readFile(openDir + f));
        QVERIFY(saved.contains(hash + QStringLiteral(".json")));
        w.up();
        QTRY_VERIFY_WITH_TIMEOUT(w.be->torrents().contains(hash), 15000);
        QTest::qWait(1500);
        stopNow = true;   // the engine's write does not come
        QVERIFY(!w.env.engine->setI2pMode(id, int(I2pMode::Only)));
        stopNow = false;
        QVERIFY(QFileInfo::exists(hiddenRec));
        w.down();
        for (auto it = saved.cbegin(); it != saved.cend(); ++it) writeFile(openDir + it.key(), it.value());   // the delete did not come
        QVERIFY(QFileInfo::exists(openDir + hash + QStringLiteral(".json")) && QFileInfo::exists(hiddenRec));
        tracker.asked.clear();
        reached = 0;
        w.up();
        QTRY_COMPARE_WITH_TIMEOUT(w.env.info(id).i2pMode, int(I2pMode::Only), 15000);
        QTest::qWait(8000);
        qInfo("both records on disk, at the start: open tracker asked %d times, open peer reached %d times; mode %d", int(tracker.asked.size()),
              reached, int(w.be->torrentI2pMode(hash)));
        QVERIFY2(tracker.asked.isEmpty(), qPrintable(tracker.asked.join(QLatin1Char(' '))));
        QCOMPARE(reached, 0);
        QCOMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        QVERIFY2(!QFileInfo::exists(openDir + hash + QStringLiteral(".json")), "the open record is left");
        QVERIFY(QFileInfo::exists(hiddenRec));
        w.down();
        w.up();   // and once more: still quiet, still "only"
        QTest::qWait(4000);
        QVERIFY2(tracker.asked.isEmpty(), qPrintable(tracker.asked.join(QLatin1Char(' '))));
        QCOMPARE(reached, 0);
        QCOMPARE(w.env.info(id).i2pMode, int(I2pMode::Only));
    }

    // [rev2-i2pmode-616] the second look: the kill between the session's write and the engine's (the engine still says
    // open, the session has only the hidden record), and at the next start the hidden record is there but cannot be read
    // (a lock, a virus scanner, rights: [seed-611] keeps it as it is). The hidden session does not have the torrent, the
    // engine says open: it must not add the torrent to the open session from its link
    void revUnreadableHiddenRecordAfterKillStaysQuiet()
    {
        FakeSam sam;
        Web tracker;
        World w(QStringLiteral("r2616u"), sam.address());
        bool stopNow = false;
        w.env.tuning.i2pStopBetweenWrites = [&stopNow](const QString &) { return stopNow; };
        const QString hash = QString(40, QLatin1Char('f'));
        const QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + hash + QStringLiteral("&tr=") +
                               QString::fromLatin1(QUrl::toPercentEncoding(tracker.url(QStringLiteral("/announce"))));
        const QString hiddenRec = w.env.root + QStringLiteral("/bt/i2p/torrents/") + hash + QStringLiteral(".json");
        w.up();
        const QString id = w.only(magnet, int(I2pMode::Off));
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!tracker.asked.isEmpty(), 60000);
        QTest::qWait(1500);
        stopNow = true;
        QVERIFY(!w.env.engine->setI2pMode(id, int(I2pMode::Only)));
        stopNow = false;
        w.down();
        QVERIFY(QFileInfo::exists(hiddenRec));
        HeldRecord rec(hiddenRec);   // [i2p-616] round 4: on Windows held open without sharing
        QVERIFY(rec.held());
        if (rec.readable()) {
            rec.release();
            QSKIP("the record can still be read here (a user that passes file rights)");
        }
        tracker.asked.clear();
        w.up();
        QTest::qWait(10000);
        const int asked = int(tracker.asked.size());
        qInfo("hidden record unreadable, at the start: open tracker asked %d times; engine mode %d, open session has it %d", asked,
              w.env.info(id).i2pMode, int(w.be->torrents().contains(hash) && w.be->torrentI2pMode(hash) != I2pMode::Only));
        const bool stillThere = QFileInfo::exists(hiddenRec);
        w.down();
        rec.release();
        QVERIFY2(stillThere && rec.untouched(), "the record that could not be read was deleted or written");   // [i2p-616] round 4
        QVERIFY2(asked == 0, qPrintable(tracker.asked.join(QLatin1Char(' '))));
    }

    // [i2p-616] round 3: a torrent "only over I2P" whose record cannot be read at this start (it stays as it is), added
    // again from its link: not in the open session (no request to its open tracker), the add is refused with a word.
    // "Files Of This Torrent..." of it is asked inside I2P only
    void addedAgainWhileItsHiddenRecordIsUnread()
    {
        FakeSam sam;
        Web tracker;
        World w(QStringLiteral("r3616a"), sam.address());
        const QString hash = QString(40, QLatin1Char('c'));
        const QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + hash + QStringLiteral("&tr=") +
                               QString::fromLatin1(QUrl::toPercentEncoding(tracker.url(QStringLiteral("/announce"))));
        const QString hiddenRec = w.env.root + QStringLiteral("/bt/i2p/torrents/") + hash + QStringLiteral(".json");
        w.up();
        QVERIFY(!w.only(magnet).isEmpty());
        QTRY_COMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        QTest::qWait(1500);
        w.down();
        QVERIFY(QFileInfo::exists(hiddenRec));
        HeldRecord rec(hiddenRec);   // [i2p-616] round 4: on Windows held open without sharing
        QVERIFY(rec.held());
        if (rec.readable()) {
            rec.release();
            QSKIP("the record can still be read here (a user that passes file rights)");
        }
        w.up(false);   // the session alone: the link added again (as the engine, the window and the local API add it)
        QVERIFY(!w.be->torrents().contains(hash));
        QString err;
        const QString got = w.be->addTorrent(magnet, QByteArray(), w.env.root + QStringLiteral("/again"), false, {}, &err);
        QTest::qWait(4000);
        const int asked = int(tracker.asked.size());
        const bool there = w.be->torrents().contains(hash);
        const bool stillThere = QFileInfo::exists(hiddenRec);
        w.down();
        rec.release();
        QVERIFY2(stillThere && rec.untouched(), "the record that could not be read was deleted or written");   // [i2p-616] round 4
        qInfo("added again: id \"%s\", error \"%s\", open tracker asked %d times", qPrintable(got), qPrintable(err), asked);
        QVERIFY(got.isEmpty() && !there);
        QCOMPARE(err, QStringLiteral("This torrent is only over I2P, and its record cannot be read now. It is tried again at the next start."));
        QCOMPARE(asked, 0);
    }

    // [i2p-616] round 4: a record written again while another program holds it open (Windows: no sharing; elsewhere no
    // rights). writeFileAtomic writes beside it and renames over it: on Windows the rename is refused, the write says so
    // (setTorrentI2pMode then keeps the torrent where it is, bt_i2p.cpp) and leaves nothing behind, the old content as it
    // was. Elsewhere QSaveFile refuses a file without rights to write before it begins (the same outcome); a rename over
    // it would be allowed (the rights of the folder count), and then the new content is there whole
    void atomicWriteOverAHeldRecord()
    {
        World w(QStringLiteral("r4616w"), QString());
        const QString dir = w.env.root + QStringLiteral("/bt/i2p/torrents");
        QVERIFY(QDir().mkpath(dir));
        const QString file = dir + QStringLiteral("/") + QString(40, QLatin1Char('d')) + QStringLiteral(".json");
        QVERIFY(bt::writeFileAtomic(file, QByteArrayLiteral("{\"v\":1}")));
        HeldRecord rec(file);
        QVERIFY(rec.held());
        QString err;
        const bool ok = bt::writeFileAtomic(file, QByteArrayLiteral("{\"v\":2}"), &err);
        const QStringList left = QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::System);
        rec.release();
        qInfo("written over the held record: %d, error \"%s\", in the folder: %s", int(ok), qPrintable(err), qPrintable(left.join(QLatin1Char(' '))));
        QCOMPARE(left, QStringList{QFileInfo(file).fileName()});
#ifdef Q_OS_WIN
        QVERIFY(!ok);
#endif
        if (!ok) {
            QVERIFY(!err.isEmpty());
            QVERIFY(rec.untouched());
        } else {
            QFile f(file);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), QByteArrayLiteral("{\"v\":2}"));
        }
    }

    // [rev3-i2pmode-616] third look (m_hiddenLeft): I2P is switched off in Settings while a torrent is only over I2P.
    // The hidden session must keep it (no removal fills m_hiddenLeft for it), so the same link added openly afterwards
    // (the window, the engine, the local API) is not added to the normal network: no request to its open tracker, and
    // the torrent stays "only". The same after a restart with I2P still off
    void revI2pOffKeepsTheTorrentHidden()
    {
        FakeSam sam;
        Web tracker;
        World w(QStringLiteral("r3616o"), sam.address());
        const QString hash = QString(40, QLatin1Char('9'));
        const QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + hash + QStringLiteral("&tr=") +
                               QString::fromLatin1(QUrl::toPercentEncoding(tracker.url(QStringLiteral("/announce"))));
        w.up();
        const QString id = w.only(magnet);
        QVERIFY(!id.isEmpty());
        QTRY_COMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        QTest::qWait(1500);
        w.env.settings.setValue(QString(keys::i2p::Enabled), false);   // Settings: I2P off
        QTest::qWait(3000);
        const auto addOpenly = [&](const char *when) {
            QString err;
            const QString got = w.be->addTorrent(magnet, QByteArray(), w.env.root + QStringLiteral("/again"), false, {}, &err);
            QTest::qWait(4000);
            qInfo("I2P off, %s: added again \"%s\" (%s), open tracker asked %d times, mode %d", when, qPrintable(got), qPrintable(err),
                  int(tracker.asked.size()), int(w.be->torrentI2pMode(hash)));
        };
        addOpenly("in the same run");
        QVERIFY2(tracker.asked.isEmpty(), qPrintable(tracker.asked.join(QLatin1Char(' '))));
        QCOMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        w.down();
        w.up();
        QTest::qWait(3000);
        addOpenly("after a restart");
        QVERIFY2(tracker.asked.isEmpty(), qPrintable(tracker.asked.join(QLatin1Char(' '))));
        QCOMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        QCOMPARE(w.env.info(id).i2pMode, int(I2pMode::Only));
    }

    // [rev3-i2pmode-616] third look, the leftover the author named: the double fault of revUnreadableHiddenRecordAfterKill-
    // StaysQuiet, for a download that also has an eD2k hash. BitTorrent refuses it now and ensureStore falls back to a part
    // file (the engine still says open). Seen here: no eD2k lookup of it within 10 s, while a plain eD2k link added at the
    // same time is looked for. A guard for that, not a proof that the part file can never ask the other networks
    void revUnreadableHiddenRecordAfterKillNoEd2k()
    {
        FakeSam sam;
        World w(QStringLiteral("r3616e"), sam.address());
        w.env.tuning.findSourcesBaseMs = 3000;   // the other networks asked again every 3 s (as when they come up later)
        bool stopNow = false;
        w.env.tuning.i2pStopBetweenWrites = [&stopNow](const QString &) { return stopNow; };
        const QString hash = QString(40, QLatin1Char('8'));
        const QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + hash + QStringLiteral("&xt=urn:ed2k:") + QString(32, QLatin1Char('7')) +
                               QStringLiteral("&xl=150000&dn=e.bin");
        const QString hiddenRec = w.env.root + QStringLiteral("/bt/i2p/torrents/") + hash + QStringLiteral(".json");
        w.up();
        const QString id = w.only(magnet, int(I2pMode::Off));
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(w.be->torrents().contains(hash), 15000);
        QTest::qWait(1500);
        stopNow = true;
        QVERIFY(!w.env.engine->setI2pMode(id, int(I2pMode::Only)));
        stopNow = false;
        w.down();
        QVERIFY(QFileInfo::exists(hiddenRec));
        HeldRecord rec(hiddenRec);   // [i2p-616] round 4: on Windows held open without sharing
        QVERIFY(rec.held());
        if (rec.readable()) {
            rec.release();
            QSKIP("the record can still be read here (a user that passes file rights)");
        }
        w.ed2k->findCalls.clear();
        w.up();
        // the control: a plain eD2k link added now is looked for on eD2k in this world
        const QString ctl = QString(32, QLatin1Char('6'));
        QVERIFY(!w.only(QStringLiteral("ed2k://|file|ctl.bin|150000|") + ctl + QStringLiteral("|/"), int(I2pMode::Off)).isEmpty());
        const auto lookedFor = [&](const QString &hex) {
            int n = 0;
            for (const auto &c : std::as_const(w.ed2k->findCalls)) n += c.first.ed2k.toHex() == hex.toLatin1();
            return n;
        };
        QTRY_VERIFY_WITH_TIMEOUT(lookedFor(ctl) > 0, 30000);
        QTest::qWait(10000);
        const int finds = lookedFor(QString(32, QLatin1Char('7')));
        qInfo("hidden record unreadable, eD2k hash too: eD2k lookups and sources opened at the start %d, row mode %d, state %d \"%s\"", finds,
              w.env.info(id).i2pMode, int(w.env.info(id).state), qPrintable(w.env.info(id).statusText));
        const bool stillThere = QFileInfo::exists(hiddenRec);
        w.down();
        rec.release();
        QVERIFY2(stillThere && rec.untouched(), "the record that could not be read was deleted or written");   // [i2p-616] round 4
        QCOMPARE(finds, 0);
    }

    // [rev-i2pmode-616] review 3, reworked in round 2: the state "the engine says only, the session has it open" no longer
    // comes from 6.16 (see killedBetweenTheWritesStartsQuiet); a kill while an older version left "only" (the session went
    // first) leaves it. The session's record then carries the 10 to 30 minutes of every move (Record::startAfter): a start
    // within them is quiet, and the engine makes it "only" again. A start after them announces the torrent openly once
    // before the engine moves it back (the old form of this row: "open tracker asked 1 times"): what the user asked for
    // by leaving "only", and the torrent ends "only", the safe side
    void revEngineOnlySessionOpenFromAnOlderVersion()
    {
        FakeSam sam;
        Web tracker;
        World w(QStringLiteral("r616f3"), sam.address());
        const QString hash = QString(40, QLatin1Char('e'));
        const QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + hash + QStringLiteral("&tr=") +
                               QString::fromLatin1(QUrl::toPercentEncoding(tracker.url(QStringLiteral("/announce"))));
        w.up();
        const QString id = w.only(magnet);
        QVERIFY(!id.isEmpty());
        QTRY_COMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        QTest::qWait(1500);
        w.down();
        w.switchMinMs = 600000;   // as in the program: 10 to 30 minutes
        w.switchMaxMs = 1800000;
        w.up(false);   // the session alone leaves "only", as up to 6.15 before the engine wrote it
        QTRY_VERIFY(w.be->torrents().contains(hash));
        QVERIFY(w.be->setTorrentI2pMode(hash, I2pMode::Off));
        QTRY_VERIFY(w.be->torrents().contains(hash) && w.be->torrentI2pMode(hash) == I2pMode::Off);
        QTest::qWait(1500);
        w.down();
        w.switchMinMs = w.switchMaxMs = 0;
        tracker.asked.clear();
        w.up();
        QTest::qWait(10000);
        qInfo("at the start: open tracker asked %d times; mode %d", int(tracker.asked.size()), int(w.be->torrentI2pMode(hash)));
        QCOMPARE(w.be->torrentI2pMode(hash), I2pMode::Only);
        QCOMPARE(w.env.info(id).i2pMode, int(I2pMode::Only));
        QVERIFY2(tracker.asked.isEmpty(), qPrintable(tracker.asked.join(QLatin1Char(' '))));
    }

    // merge with trk-1: the trackers of a torrent that is only over I2P can be edited, but none outside I2P gets in, not
    // when it runs, not from an edit made before it was added, not from one made before it moved there, not after a restart
    void editedTrackersStayInsideI2p()
    {
        FakeSam sam;
        World w(QStringLiteral("p8g"), sam.address());
        w.env.settings.setValue(QString(keys::i2p::Trackers), QStringList{sam.tracker()});
        QString err;
        const auto torrent = [&](const QString &name, int seed, QString *id) {
            const QString f = w.env.root + QStringLiteral("/seed/") + name;
            writeFile(f, randomBytes(100000, seed));
            return torrentOf(f, QStringLiteral("http://open.example.org/announce"), id);
        };
        QString runId, earlyId, movedId;
        const QByteArray tRun = torrent(QStringLiteral("run.bin"), 21, &runId), tEarly = torrent(QStringLiteral("early.bin"), 22, &earlyId),
                         tMoved = torrent(QStringLiteral("moved.bin"), 23, &movedId);
        const QList<Tracker> mixed{Tracker(QStringLiteral("http://edited.example.com/announce")), Tracker(QStringLiteral("udp://edited.example.net:6969/announce"), 1),
                                   Tracker(QStringLiteral("http://edited.i2p/a"), 2)};
        w.up(false);
        std::unique_ptr<QSignalSpy> told;
        const auto listen = [&] { told = std::make_unique<QSignalSpy>(qobject_cast<TorrentEvents *>(w.be->torrentEvents()), &TorrentEvents::torrentTrackers); };
        listen();
        // [flaky-1] the answer for this torrent: an edit is answered too, by itself, and other torrents are told as well.
        // An answer that arrives after an edit's own answer tells the list after the edit (the worker answers in order).
        // On a busy machine the worker answered after more than 5 s (held by synced writes)
        const auto answerFor = [&](const QString &id) {
            for (qsizetype i = 0; i < told->size(); ++i)
                if (told->at(i).at(0).toString() == id) return i;
            return qsizetype(-1);
        };
        const auto edited = [&](const QString &id, const TrackerEdit &e) {   // edits, and waits for the edit's own answer
            told->clear();
            return w.be->editTrackers(id, e) && QTest::qWaitFor([&] { return answerFor(id) >= 0; }, 60000);
        };
        const auto check = [&](const QString &id, const char *what) {
            told->clear();
            if (!w.be->requestTrackers(id)) return QStringLiteral("%1: not known").arg(QLatin1String(what));
            if (!QTest::qWaitFor([&] { return answerFor(id) >= 0; }, 60000)) return QStringLiteral("%1: no answer").arg(QLatin1String(what));
            QStringList urls, outside;
            for (const Tracker &t : told->at(answerFor(id)).at(1).value<TorrentTrackers>().list) urls << t.url;
            for (const TrackerDiag &t : w.be->torrentDiagnostics(id).trackers) urls << t.url;
            for (const QString &u : std::as_const(urls))
                if (!QUrl(u).host().endsWith(QLatin1String(".i2p"))) outside << u;
            if (!outside.isEmpty()) return QStringLiteral("%1: %2").arg(QLatin1String(what), outside.join(QLatin1Char(' ')));
            return urls.contains(QStringLiteral("http://edited.i2p/a")) ? QString() : QStringLiteral("%1: the edit is lost").arg(QLatin1String(what));
        };
        // edited while it runs there
        QCOMPARE(w.be->addTorrentI2p(QString(), tRun, w.env.root + QStringLiteral("/seed"), false, {}, I2pMode::Only, &err), runId);
        QTRY_VERIFY(w.be->torrents().contains(runId));
        QTest::qWait(1000);
        TorrentTrackers now;
        now.list = {Tracker(sam.tracker())};
        QVERIFY(edited(runId, trackerEdit(now, now.list + mixed)));
        QString why = check(runId, "edited while running");
        QVERIFY2(why.isEmpty(), qPrintable(why));
        // edited before it was added, then added only over I2P
        QVERIFY(w.be->editTrackers(earlyId, trackerEdit(TorrentTrackers(), mixed)));
        QCOMPARE(w.be->addTorrentI2p(QString(), tEarly, w.env.root + QStringLiteral("/seed"), false, {}, I2pMode::Only, &err), earlyId);
        QTRY_VERIFY(w.be->torrents().contains(earlyId));
        QTest::qWait(1000);
        why = check(earlyId, "edited before it was added");
        QVERIFY2(why.isEmpty(), qPrintable(why));
        // edited on the normal network (never run there), then moved
        QCOMPARE(w.be->addTorrent(QString(), tMoved, w.env.root + QStringLiteral("/seed"), true, {}, &err), movedId);
        QTRY_VERIFY(w.be->torrents().contains(movedId));
        QTest::qWait(1000);
        // [flaky-1] moved at once: the move takes the edit along also before the worker wrote it down (it read the
        // record, and on a busy machine the worker had not got to the edit 0.5 s later: the edit was lost)
        QVERIFY(w.be->editTrackers(movedId, trackerEdit(TorrentTrackers(), mixed)));
        QVERIFY(w.be->setTorrentI2pMode(movedId, I2pMode::Only));
        QTRY_VERIFY(w.be->torrents().contains(movedId) && w.be->torrentI2pMode(movedId) == I2pMode::Only);
        QTest::qWait(1500);
        why = check(movedId, "edited, then moved there");
        QVERIFY2(why.isEmpty(), qPrintable(why));
        // and after a restart
        w.down();
        w.up(false);
        listen();
        QTRY_VERIFY(w.be->torrents().contains(runId) && w.be->torrents().contains(earlyId) && w.be->torrents().contains(movedId));
        QTest::qWait(1500);
        for (const QString &id : {runId, earlyId, movedId}) {
            why = check(id, "after a restart");
            QVERIFY2(why.isEmpty(), qPrintable(why));
        }
    }

    // [i2p-2] the user's pause holds through a move between the sessions, whatever races: a report of the worker taken
    // before it got to the pause arrives after it (the worker held up by synced writes), and the move started the
    // torrent in the other session from it. Nothing of it may go out there until the user resumes it: no announce, no
    // connection. "a magnet": its record kept the run state from before the pause (Record::namesRun, its names wait for
    // its metadata), and it ran at the next start
    void pausedStaysPausedThroughTheMove_data()
    {
        QTest::addColumn<bool>("justBefore");
        QTest::addColumn<bool>("magnet");
        QTest::newRow("to normal, paused just before") << true << false;
        QTest::newRow("to normal, paused long before") << false << false;
        QTest::newRow("to normal, a magnet paused just before, then a restart") << true << true;
    }
    void pausedStaysPausedThroughTheMove()
    {
        QFETCH(bool, justBefore);
        QFETCH(bool, magnet);
        FakeSam sam;
        OpenSide open;
        World w(QStringLiteral("p8h") + QString::number(int(justBefore) + 2 * int(magnet)), sam.address());
        w.env.settings.setValue(QString(keys::i2p::Trackers), QStringList{sam.tracker()});
        const QString file = w.env.root + QStringLiteral("/seed/p.bin");
        writeFile(file, randomBytes(200000, 31));
        QString id, err;
        const QByteArray t = torrentOf(file, open.url(), &id);
        w.up(false);
        if (magnet) {
            id = QString(40, QLatin1Char('e'));
            const QString uri = QStringLiteral("magnet:?xt=urn:btih:%1&tr=%2").arg(id, QString::fromLatin1(QUrl::toPercentEncoding(open.url())));
            QCOMPARE(w.be->addTorrentI2p(uri, {}, w.env.root + QStringLiteral("/seed"), true, {}, I2pMode::Only, &err), id);
        } else {
            QCOMPARE(w.be->addTorrentI2p(QString(), t, w.env.root + QStringLiteral("/seed"), false, {}, I2pMode::Only, &err), id);
        }
        auto *hidden = static_cast<bt::BtPlugin *>(w.bt.get())->hiddenPlugin();
        QVERIFY(hidden);
        const QString hiddenDir = w.env.root + QStringLiteral("/bt/i2p");
        if (magnet) {   // paused, then resumed: its record says "runs" (its names wait for its metadata, none comes)
            QTRY_VERIFY_WITH_TIMEOUT(w.be->torrents().contains(id), 60000);
            w.be->resumeTorrent(id);
            QTRY_VERIFY_WITH_TIMEOUT(recordOf(hiddenDir, id).value(QStringLiteral("namesRun")).toInt() == 2, 60000);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 60000);   // it runs over I2P
        }
        QTRY_VERIFY_WITH_TIMEOUT(!hidden->snapshot(id).paused, 60000);
        const TorrentSnapshot running = hidden->snapshot(id);   // the worker's last report: it runs
        if (!justBefore) {
            w.be->pauseTorrent(id);
            QTRY_VERIFY_WITH_TIMEOUT([&] { for (const QUrl &u : sam.announces()) if (u.query().contains(QStringLiteral("event=stopped"))) return true; return false; }(), 60000);
        }
        HeldWorker held(hidden);
        QVERIFY(held.wait());
        if (justBefore) w.be->pauseTorrent(id);
        QVERIFY(w.be->snapshot(id).paused);
        hidden->wSnapshots({running});   // the report it made before it got to the pause, late
        const bool shown = w.be->snapshot(id).paused;   // what the move starts it from (compared at the end)
        QVERIFY(w.be->setTorrentI2pMode(id, I2pMode::Off));
        held.release();
        // the open session has it in libtorrent (the start delay is over, Worker::releaseTorrent)
        const QString openDir = w.env.root + QStringLiteral("/bt");
        QTRY_VERIFY_WITH_TIMEOUT(w.be->torrentI2pMode(id) == I2pMode::Off && QFileInfo::exists(openDir + QStringLiteral("/torrents/") + id + QStringLiteral(".json"))
                                     && recordOf(openDir, id).value(QStringLiteral("startAfter")).toDouble() == 0, 60000);
        QString why = open.nothingFor(5000);
        QVERIFY2(why.isEmpty(), qPrintable(why));
        QVERIFY2(shown, "an older report of the worker set the pause back");
        QVERIFY(w.be->snapshot(id).paused);
        if (magnet) {   // the next start takes the run state from the record
            w.down();
            w.up(false);
            QTRY_VERIFY_WITH_TIMEOUT(w.be->torrents().contains(id), 60000);
            why = open.nothingFor(5000);
            QVERIFY2(why.isEmpty(), qPrintable(why));
            QVERIFY(w.be->snapshot(id).paused);
        }
    }

    // [i2p-2] back to I2P while the open session has not started it yet ("Starts at"), paused just before: the I2P session
    // keeps it paused (no announce there either)
    void pausedStaysPausedBackToI2p()
    {
        FakeSam sam;
        OpenSide open;
        World w(QStringLiteral("p8i"), sam.address());
        w.env.settings.setValue(QString(keys::i2p::Trackers), QStringList{sam.tracker()});
        const QString file = w.env.root + QStringLiteral("/seed/q.bin");
        writeFile(file, randomBytes(200000, 32));
        QString id, err;
        const QByteArray t = torrentOf(file, open.url(), &id);
        w.switchMinMs = 600000;
        w.switchMaxMs = 600001;
        w.up(false);
        QCOMPARE(w.be->addTorrentI2p(QString(), t, w.env.root + QStringLiteral("/seed"), false, {}, I2pMode::Only, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 60000);
        auto *bt = static_cast<bt::BtPlugin *>(w.bt.get());
        QVERIFY(w.be->setTorrentI2pMode(id, I2pMode::Off));   // starts there 10 minutes later
        QTRY_VERIFY_WITH_TIMEOUT(w.be->snapshot(id).statusText.startsWith(QStringLiteral("Starts at")), 60000);
        const TorrentSnapshot waiting = w.be->snapshot(id);
        QVERIFY(!waiting.paused);
        bt->setI2pSwitchDelay(0, 0);
        sam.clearAnnounces();
        HeldWorker held(bt);
        QVERIFY(held.wait());
        w.be->pauseTorrent(id);
        bt->wSnapshots({waiting});   // an older report, late
        const bool shown = w.be->snapshot(id).paused;
        QVERIFY(w.be->setTorrentI2pMode(id, I2pMode::Only));
        held.release();
        QTRY_VERIFY_WITH_TIMEOUT(w.be->torrentI2pMode(id) == I2pMode::Only
                                     && recordOf(w.env.root + QStringLiteral("/bt/i2p"), id).value(QStringLiteral("startAfter")).toDouble() == 0, 60000);
        (void)QTest::qWaitFor([&] { return !sam.announces().isEmpty(); }, 5000);   // anything at all, or 5 s of nothing
        QStringList told;
        for (const QUrl &u : sam.announces()) told << u.query();
        QVERIFY2(told.isEmpty(), qPrintable(told.join(QLatin1Char(' '))));
        QVERIFY2(shown, "an older report of the worker set the pause back");
        QVERIFY(w.be->snapshot(id).paused);
        QCOMPARE(open.nothingFor(0), QString());
    }

    // [i2p-2] what the user set just before a move goes along although the worker has not got to it: the priority (the
    // record has it only then), the wanted files (the snapshot has them only then), a rename (the move waits for it:
    // refused while it runs, then the names go along)
    void moveTakesWhatWasJustSet()
    {
        FakeSam sam;
        World w(QStringLiteral("p8j"), sam.address());
        const QString dir = w.env.root + QStringLiteral("/seed/Big Buck Bunny pack");
        writeFile(dir + QStringLiteral("/a-trailer.mkv"), randomBytes(100000, 33));
        writeFile(dir + QStringLiteral("/b-feature.mkv"), randomBytes(100000, 34));
        QString id, err;
        const QByteArray t = torrentOfFolder(dir, QString(), &id);
        w.up(false);
        QCOMPARE(w.be->addTorrent(QString(), t, w.env.root + QStringLiteral("/seed"), true, {}, &err), id);   // never ran: may become "only"
        QTRY_VERIFY_WITH_TIMEOUT(w.be->snapshot(id).hasMetadata && w.be->snapshot(id).files.size() == 2, 60000);
        auto *bt = static_cast<bt::BtPlugin *>(w.bt.get());
        const int feature = w.be->snapshot(id).files.at(1).path.endsWith(QLatin1String("b-feature.mkv")) ? 1 : 0;
        {
            HeldWorker held(bt);
            QVERIFY(held.wait());
            QVERIFY(w.be->renameTorrentFiles(id, {{feature, QStringLiteral("Big Buck Bunny pack/Big Buck Bunny.mkv")}}, &err));
            QVERIFY2(!w.be->setTorrentI2pMode(id, I2pMode::Only), "moved while a rename of its files ran");
            QCOMPARE(w.be->torrentI2pMode(id), I2pMode::Off);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!w.be->snapshot(id).renaming && w.be->snapshot(id).files.at(feature).path.endsWith(QLatin1String("Big Buck Bunny.mkv")), 60000);
        HeldWorker held(bt);
        QVERIFY(held.wait());
        w.be->setTorrentPriority(id, 1);
        w.be->setWantedFiles(id, {feature});
        QVERIFY(w.be->setTorrentI2pMode(id, I2pMode::Only));
        held.release();
        const QString hiddenDir = w.env.root + QStringLiteral("/bt/i2p");
        QTRY_VERIFY_WITH_TIMEOUT(w.be->torrentI2pMode(id) == I2pMode::Only && recordOf(hiddenDir, id).value(QStringLiteral("startAfter")).toDouble() == 0, 60000);
        QCOMPARE(recordOf(hiddenDir, id).value(QStringLiteral("priority")).toInt(), 1);
        // the hidden worker's own report: the other file is not wanted, the renamed one is under its new name
        QTRY_VERIFY_WITH_TIMEOUT(w.be->snapshot(id).files.size() == 2 && w.be->snapshot(id).files.at(1 - feature).priority == 0
                                     && w.be->snapshot(id).files.at(feature).priority > 0, 30000);
        QVERIFY2(w.be->snapshot(id).files.at(feature).path.endsWith(QLatin1String("Big Buck Bunny.mkv")), qPrintable(w.be->snapshot(id).files.at(feature).path));
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/Big Buck Bunny.mkv")));
    }

    // round 2, R6: no tracker name of a torrent that is only over I2P is asked of the system's DNS, and the hidden session
    // takes no tracker outside I2P, also not one that comes later with the same torrent
    void noLookupForHiddenTrackers()
    {
        FakeSam sam;
        World w(QStringLiteral("p8c"), sam.address());
        w.env.settings.setValue(QString(keys::i2p::Trackers), QStringList{sam.tracker()});
        w.env.settings.setValue(QString(keys::bt::DhtBootstrapNodes), QStringList());
        const QString open = w.env.root + QStringLiteral("/seed/open.bin"), hidden = w.env.root + QStringLiteral("/seed/hidden.bin");
        writeFile(open, randomBytes(100000, 7));
        writeFile(hidden, randomBytes(100000, 8));
        QString openId, hiddenId, err;
        const QByteArray to = torrentOf(open, QStringLiteral("http://open.example.org/announce"), &openId);
        const QByteArray th = torrentOf(hidden, QStringLiteral("http://hidden.example.net/announce"), &hiddenId);
        w.up(false);
        QCOMPARE(w.be->addTorrent(QString(), to, w.env.root + QStringLiteral("/seed"), true, {}, &err), openId);
        QCOMPARE(w.be->addTorrentI2p(QString(), th, w.env.root + QStringLiteral("/seed"), true, {}, I2pMode::Only, &err), hiddenId);
        QTRY_VERIFY(w.be->torrents().contains(hiddenId));
        QCOMPARE(w.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:%1&tr=http://merged.example.com/announce").arg(hiddenId), QByteArray(),
                                     w.env.root + QStringLiteral("/seed"), true, {}, I2pMode::Only, &err), hiddenId);
        // [flaky-1] the hidden session's worker has merged the magnet's tracker, or dropped it: its answer to a question
        // asked after the merge comes after it. And the open torrent's trackers are known (a fixed 3 s before: on a
        // busy machine the open torrent was not reported yet, and its host was missing from the lookups)
        QSignalSpy told(qobject_cast<TorrentEvents *>(w.be->torrentEvents()), &TorrentEvents::torrentTrackers);
        QVERIFY(w.be->requestTrackers(hiddenId));
        QTRY_VERIFY_WITH_TIMEOUT(std::any_of(told.cbegin(), told.cend(), [&](const QList<QVariant> &a) { return a.at(0).toString() == hiddenId; }), 60000);
        for (const QList<QVariant> &a : std::as_const(told))
            if (a.at(0).toString() == hiddenId)
                for (const Tracker &t : a.at(1).value<TorrentTrackers>().list)
                    QVERIFY2(!t.url.contains(QLatin1String("example")), qPrintable(t.url));
        DiagnosticsManager diag(&w.env.settings, nullptr, nullptr, nullptr, w.env.root);
        diag.setTorrentBackend(w.be);
        QTRY_VERIFY_WITH_TIMEOUT(diag.hostsToLookUp(w.bt.get()).contains(QStringLiteral("open.example.org")), 60000);
        QStringList urls;
        for (const TrackerDiag &t : w.be->torrentDiagnostics(hiddenId).trackers) urls << t.url;
        QVERIFY2(urls.filter(QStringLiteral("example")).isEmpty(), qPrintable(urls.join(QLatin1Char(' '))));
        const QStringList hosts = diag.hostsToLookUp(w.bt.get());
        QVERIFY2(hosts.contains(QStringLiteral("open.example.org")), qPrintable(hosts.join(QLatin1Char(' '))));
        QVERIFY2(hosts.filter(QStringLiteral(".net")).isEmpty() && hosts.filter(QStringLiteral(".com")).isEmpty(), qPrintable(hosts.join(QLatin1Char(' '))));
    }

    // 9, 11, 12: the engine takes over "only" from the session; a finished torrent can be changed later
    void engineFollowsTheSession()
    {
        FakeSam sam;
        World w(QStringLiteral("p9"), sam.address());
        const QString file = w.env.root + QStringLiteral("/incoming/b.bin");
        writeFile(file, randomBytes(150000, 3));
        QString id, err;
        const QByteArray t = torrentOf(file, QString(), &id);
        writeFile(w.env.root + QStringLiteral("/b.torrent"), t);
        w.up();
        const QString unfinished = w.env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:") + QString(40, QLatin1Char('c')));
        const QString done = w.env.engine->downloadUri(w.env.root + QStringLiteral("/b.torrent"));
        // [flaky-1] the file is checked and the torrent added: on a busy machine that took 20 s (synced writes); the time is not
        // what this test is about
        QTRY_VERIFY_WITH_TIMEOUT(w.env.info(done).state == TransferState::Completed || w.env.info(done).state == TransferState::Seeding, 60000);
        // 12: asked for again, now only over I2P
        QSignalSpy note(w.env.engine.get(), &TransferService::downloadNotice);
        w.only(QStringLiteral("magnet:?xt=urn:btih:") + id);
        QTRY_VERIFY(!note.isEmpty());
        QVERIFY2(note.last().at(1).toString().contains(QStringLiteral("not limited to I2P")), qPrintable(note.last().at(1).toString()));
        w.down();
        {   // it never ran openly (as one added paused): only such a torrent can become "only"
            const QString rec = w.env.root + QStringLiteral("/bt/torrents/") + QString(40, QLatin1Char('c')) + QStringLiteral(".json");
            QJsonObject o = QJsonDocument::fromJson(readFile(rec)).object();
            o.insert(QStringLiteral("notRun"), true);
            // a resume asked for while its names were not decided is noted in the record and runs it at the next start,
            // whatever the resume data says (then it did run openly): not here
            if (o.contains(QStringLiteral("namesRun"))) qInfo("the record had a run state: %d", o.value(QStringLiteral("namesRun")).toInt());
            o.remove(QStringLiteral("namesRun"));
            writeFile(rec, QJsonDocument(o).toJson());
            // [flaky-1] and paused, as one added paused: running, it announces on the normal network, and the worker
            // notes at its first look that it ran openly (rightly). On a busy machine that look came before the
            // change below (1 of 13 runs)
            const QString fr = w.env.root + QStringLiteral("/bt/torrents/") + QString(40, QLatin1Char('c')) + QStringLiteral(".fastresume");
            const QByteArray data = readFile(fr);
            lt::error_code ec;
            lt::add_torrent_params p = lt::read_resume_data(lt::span<char const>(data.constData(), data.size()), ec);
            QVERIFY2(!ec, ec.message().c_str());
            p.flags = (p.flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed;
            const std::vector<char> out = lt::write_resume_data_buf(p);
            writeFile(fr, QByteArray(out.data(), qsizetype(out.size())));
        }
        // the session was changed, the engine's database does not know
        w.up(false);
        QVERIFY(w.be->setTorrentI2pMode(QString(40, QLatin1Char('c')), I2pMode::Only));
        QTest::qWait(1500);
        w.down();
        w.ed2k->findCalls.clear();
        w.up();
        QTest::qWait(2500);
        QCOMPARE(w.env.info(unfinished).i2pMode, int(I2pMode::Only));
        QCOMPARE(w.ed2k->findCalls.size(), 0);
        // 11: finished in an earlier session: it ran openly, the row says so (third round, T1). [i2p-616] issue #70: it
        // becomes "only" all the same (the window asks first)
        QCOMPARE(w.env.info(done).i2pMode, int(I2pMode::Off));
        QVERIFY(w.env.info(done).i2pOnlyClosed);
        QVERIFY(w.env.engine->setI2pMode(done, int(I2pMode::Only)));
        QCOMPARE(w.be->torrentI2pMode(id), I2pMode::Only);
        QTRY_VERIFY(!w.env.info(done).i2pOnlyClosed);
    }

    // 13: with nothing but the hidden identity running nobody on the local network is asked for anything
    void nothingOnTheLocalNetwork()
    {
#ifdef MX_NET_RECORD
        FakeSam sam;
        qputenv("MX_PORT_MAPPING", "1");
        netrecord::clear();
        {
            HiddenCore c(fresh(QStringLiteral("p13")), &sam);
            QTest::qWait(5000);
        }
        qputenv("MX_PORT_MAPPING", "0");
        QStringList other = netrecord::except({sam.port()});
        other.removeAll(QStringLiteral("8.8.8.8:53"));   // a UDP socket "connected" to learn which address is the local one: it sends nothing
        QVERIFY2(other.isEmpty(), qPrintable(other.join(QStringLiteral(", "))));
#else
        QSKIP("no record here");
#endif
    }

    // round 2, R5: started with the open identity (its port forwarded on the router), then changed to the
    // hidden one while running: afterwards nothing is sent on the local network, and nothing listens there
    void nothingOnTheLocalNetworkAfterTheSwitch()
    {
#if defined(MX_NET_RECORD) && defined(Q_OS_LINUX)
        FakeSam sam;
        qputenv("MX_PORT_MAPPING", "1");
        {
            HiddenCore c(fresh(QStringLiteral("p13b")), &sam, {{QStringLiteral("connection/upnp"), true}, {QStringLiteral("connection/natPmp"), true}}, QStringLiteral("off"));
            QTRY_VERIFY_WITH_TIMEOUT(c.ovl->node() && c.ovl->node()->isRunning(), 15000);
            QTest::qWait(3000);
            c.core->settings()->setValue(QString(keys::i2p::OverlayMode), QStringLiteral("only"));
            QTest::qWait(2000);
            netrecord::clear();
            QTest::qWait(8000);
            QStringList other = netrecord::except({sam.port()});
            other.removeAll(QStringLiteral("8.8.8.8:53"));
            QVERIFY2(other.isEmpty(), qPrintable(other.join(QStringLiteral(", "))));
            QVERIFY2(!udpBoundHere(1900), "a socket still hears router announcements on port 1900");
        }
        qputenv("MX_PORT_MAPPING", "0");
#else
        QSKIP("no record here");
#endif
    }

    // 14: the bridge of the router is for the program that started it
    void bridgeIsForItsOwner()
    {
        const QString real = I2p::programPath();
        if (!QFileInfo(real).exists()) QSKIP("no octomx-i2p beside the test");
        // round 2, R1: the kernel lists a connection from 127.0.0.2 and one from 127.0.0.1 with the same ports in an
        // order that changes with the port of the bridge: several routers, so that both orders are met
        for (int round = 0; round < 4; ++round) {
            const QString dir = fresh(QStringLiteral("p14"));
            QProcess r;
            r.setWorkingDirectory(dir);
            r.start(real, {});
            QVERIFY(r.waitForStarted(20000));
            r.write("datadir=.\nreseed.file=none\nnotransit\nntcp2.enabled=true\n\n");
            QByteArray out;
            for (int i = 0; i < 200 && !out.contains("sam "); ++i) { r.waitForReadyRead(100); out += r.readAllStandardOutput(); }
            const quint16 port = out.mid(out.indexOf("sam ") + 4).split('\n').first().trimmed().toUShort();
            QVERIFY(port);
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, port);
            QVERIFY(s.waitForConnected(5000));
            s.write("HELLO VERSION MIN=3.1 MAX=3.1\n");
            QVERIFY(s.waitForReadyRead(5000));
            QVERIFY(s.readAll().contains("RESULT=OK"));
            auto stranger = [&](const QStringList &more) {
                QProcess other;
                other.start(QCoreApplication::applicationFilePath(), QStringList{QStringLiteral("--sam"), QString::number(port)} + more);
                other.waitForFinished(20000);
                return other.readAllStandardOutput().trimmed();
            };
            QCOMPARE(stranger({}), QByteArray("refused"));
#ifdef Q_OS_LINUX
            // from another loopback address, with the port of this program's own connection
            QCOMPARE(stranger({QStringLiteral("127.0.0.2"), QString::number(s.localPort())}), QByteArray("refused"));
#endif
            r.closeWriteChannel();
            QVERIFY(r.waitForFinished(15000));
        }
    }

    // [seed-611] step 2 (with net-611: the I2P session has the shared list): the row of a torrent "only over I2P" is
    // removed with its file kept and shared: the torrent goes on inside I2P only, without a row; unshared it stops (its
    // tracker inside I2P hears "stopped"); a restart changes nothing of that, and nothing but the router is talked to.
    // Its row is made at a start from the session (a torrent with no row and no note: its row comes back, "only" as its
    // torrent)
    void onlyRowGoesTorrentStaysInside()
    {
        FakeSam sam;
        World w(QStringLiteral("p-rowless"), sam.address());
        const QString file = w.env.root + QStringLiteral("/seed/o.bin");
        writeFile(file, randomBytes(200000, 21));
        const auto shared = [&file](bool on) {
            QList<SharedFile> l;
            if (on) {
                SharedFile f;
                f.path = QFileInfo(file).absoluteFilePath();
                f.name = QFileInfo(file).fileName();
                f.size = QFileInfo(file).size();
                l << f;
            }
            return l;
        };
        const auto stopped = [&sam] {
            for (const QUrl &u : sam.announces())
                if (QUrlQuery(u).queryItemValue(QStringLiteral("event")) == QLatin1String("stopped"))
                    return true;
            return false;
        };
        QString tid, err;
        const QByteArray t = torrentOf(file, sam.tracker(), &tid);
        w.up(false);
        QTRY_VERIFY_WITH_TIMEOUT(w.i2p->ready(), 30000);
        QCOMPARE(w.be->addTorrentI2p(QString(), t, w.env.root + QStringLiteral("/seed"), false, {}, I2pMode::Only, &err), tid);
        QTRY_VERIFY_WITH_TIMEOUT(w.be->snapshot(tid).finished && w.be->snapshot(tid).hasMetadata, 30000);
        w.down();

        w.up();
        QCOMPARE(w.env.engine->downloads().size(), 1);   // no row, no note: its row comes back
        const QString id = w.env.engine->downloads().first().id;
        QCOMPARE(w.env.info(id).i2pMode, int(I2pMode::Only));
        QTRY_VERIFY_WITH_TIMEOUT(w.i2p->ready(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(w.env.info(id).state == TransferState::Completed, 30000);
        w.bt->setSharedFiles(shared(true));
        netrecord::clear();
        w.env.engine->removeDownload(id, FileRemoval::Keep);
        QVERIFY(w.env.engine->downloads().isEmpty());
        QVERIFY(w.be->torrents().contains(tid));
        QVERIFY(w.be->snapshot(tid).noRow);
        QCOMPARE(w.be->torrentI2pMode(tid), I2pMode::Only);
        QTest::qWait(2000);
        QVERIFY(w.be->torrents().contains(tid));
        QVERIFY(!w.be->snapshot(tid).paused);
        const int before = int(sam.announces().size());
        w.be->reannounce(tid);   // it seeds inside I2P: its tracker there hears it
        QTRY_VERIFY_WITH_TIMEOUT(sam.announces().size() > before, 30000);

        w.bt->setSharedFiles(shared(false));   // unshared: it stops
        QTRY_VERIFY_WITH_TIMEOUT(w.be->snapshot(tid).paused, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(stopped(), 20000);
        QVERIFY(w.be->snapshot(tid).noRow);

        w.down();   // the same after a restart
        w.up();
        QVERIFY(w.env.engine->downloads().isEmpty());
        QVERIFY(w.be->torrents().contains(tid));
        QVERIFY(w.be->snapshot(tid).noRow);
        QCOMPARE(w.be->torrentI2pMode(tid), I2pMode::Only);
        QTRY_VERIFY_WITH_TIMEOUT(w.i2p->ready(), 30000);
        w.bt->setSharedFiles(shared(false));
        QTest::qWait(3000);
        QVERIFY(w.be->snapshot(tid).paused);
        w.bt->setSharedFiles(shared(true));   // shared again: it seeds, still inside I2P only, still without a row
        QTRY_VERIFY_WITH_TIMEOUT(!w.be->snapshot(tid).paused, 15000);
        QVERIFY(w.env.engine->downloads().isEmpty());
        QCOMPARE(w.be->torrentI2pMode(tid), I2pMode::Only);
#ifdef MX_NET_RECORD
        QStringList other = netrecord::except({sam.port()});
        other.removeAll(QStringLiteral("8.8.8.8:53"));   // a UDP socket "connected" to learn the local address: it sends nothing
        QVERIFY2(other.isEmpty(), qPrintable(QStringLiteral("also talked to: ") + other.join(QStringLiteral(", "))));
#endif
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().value(1) == QLatin1String("--sam")) {   // another program on this computer
        QTcpSocket s;
        if (app.arguments().size() > 4 && !s.bind(QHostAddress(app.arguments().value(3)), app.arguments().value(4).toUShort())) {
            std::puts("cannot bind");
            return 0;
        }
        s.connectToHost(QHostAddress::LocalHost, app.arguments().value(2).toUShort());
        s.waitForConnected(5000);
        if (app.arguments().size() > 4 && (s.localAddress() != QHostAddress(app.arguments().value(3)) || s.localPort() != app.arguments().value(4).toUShort())) {
            std::printf("not from %s:%s but %s:%u\n", qPrintable(app.arguments().value(3)), qPrintable(app.arguments().value(4)), qPrintable(s.localAddress().toString()), s.localPort());
            return 0;
        }
        s.write("HELLO VERSION MIN=3.1 MAX=3.1\n");
        s.waitForReadyRead(5000);
        std::puts(s.readAll().contains("RESULT=OK") ? "let in" : "refused");
        return 0;
    }
    TstI2pPrivacy t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_i2p_privacy.moc"
