// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] see i2p_node.h
#include "i2p_node.h"

#include "mx/i2p.h"
#include "ovl_util.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSet>
#include <QtCore/QRandomGenerator>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtCore/QUrl>
#include <QtCore/QtEndian>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QTcpSocket>

#include <algorithm>

namespace mx::ovl {

namespace {
constexpr int kPeerTarget = 8;                      // links it opens itself
constexpr int kMaxFrame = 4 * 1024 * 1024;
constexpr qint64 kQueueStop = 256 * 1024, kQueueGo = 64 * 1024, kQueueMax = 8 * 1024 * 1024;

QByteArray rawOf(QByteArray b64) { return QByteArray::fromBase64(b64.replace('-', '+').replace('~', '/')); }
QByteArray destinationHash(const QByteArray &b64)
{
    const QByteArray raw = rawOf(b64);
    return raw.size() < 387 ? QByteArray() : QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
}

QString b32(const QByteArray &hash)
{
    static const char abc[] = "abcdefghijklmnopqrstuvwxyz234567";
    QString out;
    quint32 acc = 0;
    int bits = 0;
    for (const char c : hash) {
        acc = (acc << 8) | quint8(c);
        for (bits += 8; bits >= 5; bits -= 5) out += QLatin1Char(abc[(acc >> (bits - 5)) & 31]);
    }
    if (bits) out += QLatin1Char(abc[(acc << (5 - bits)) & 31]);
    return out + QStringLiteral(".b32.i2p");
}

QByteArray value(const QByteArray &line, const QByteArray &name)
{
    for (const QByteArray &w : line.split(' '))
        if (w.startsWith(name + '=')) return w.mid(name.size() + 1);
    return {};
}
bool ok(const QByteArray &line) { return line.contains("RESULT=OK"); }

QByteArray named(const QString &name, const QByteArray &data)
{
    const QByteArray n = name.toUtf8().left(255);
    return char(n.size()) + n + data;
}
bool splitNamed(const QByteArray &b, QString *name, QByteArray *data)
{
    const int n = b.isEmpty() ? -1 : int(quint8(b.at(0)));
    if (n < 0 || b.size() < 1 + n) return false;
    *name = QString::fromUtf8(b.mid(1, n));
    *data = b.mid(1 + n);
    return true;
}
QString seenKey(const QString &topic, const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(topic.toUtf8() + '\n' + data, QCryptographicHash::Sha1).toHex());
}
} // namespace

bool I2pNode::isI2pAddress(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[a-z2-7]{52}\\.b32\\.i2p$"));
    return re.match(s.trimmed().toLower()).hasMatch();
}

I2pNode::I2pNode(mx::I2p *i2p, QObject *parent) : RatsNode(parent), m_i2p(i2p)
{
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, &I2pNode::tick);
    if (!i2p) return;
    connect(i2p, &mx::I2p::changed, this, &I2pNode::update);
    // [maps-1] the links of this node in the list of the I2P tab
    i2p->setMapContacts(this, [this] {
        QList<mx::MapNode> l;
        for (const auto &p : std::as_const(m_peers)) {
            mx::MapNode n;
            n.id = p->id;
            n.address = p->address;
            n.inbound = p->inbound;
            n.since = p->sinceMs;
            l << n;
        }
        return l;
    });
}

I2pNode::~I2pNode() { I2pNode::stop(); }

bool I2pNode::start(const RatsNodeConfig &cfg, QString *error)
{
    m_cfg = cfg;
    QDir().mkpath(cfg.dataDir);
    QFile k(cfg.dataDir + QStringLiteral("/i2p.key"));
    if (k.open(QIODevice::ReadOnly)) {
        const QList<QByteArray> l = k.readAll().split('\n');
        if (l.size() >= 2 && !destinationHash(l.at(0)).isEmpty()) {
            m_destination = l.at(0);
            m_keys = l.at(1);
            m_nodeId = QString::fromLatin1(destinationHash(m_destination).toHex());
            m_address = b32(destinationHash(m_destination));
        }
    }
    m_contacts.clear();
    QFile f(cfg.dataDir + QStringLiteral("/i2p-contacts.json"));
    if (cfg.reconnect && f.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        for (auto it = o.begin(); it != o.end(); ++it)
            if (isI2pAddress(it.key())) m_contacts[it.key()].seenMs = qint64(it.value().toDouble());
    }
    m_running = true;
    m_trackerAtMs = 0;
    m_trackerAsks = 0;
    m_tick.start();
    update();
    if (error) error->clear();
    return true;
}

void I2pNode::stop()
{
    if (!m_running) return;
    saveContacts();
    m_running = false;
    m_tick.stop();
    const auto links = m_peers.values() + std::exchange(m_opening, {});
    m_peers.clear();
    for (const auto &l : links)
        if (QTcpSocket *s = l->sock) {
            s->disconnect(this);
            s->flush();
            s->disconnectFromHost();
            s->deleteLater();
        }
    sessionLost(QString());
}

void I2pNode::saveContacts()
{
    if (m_cfg.dataDir.isEmpty() || !m_cfg.reconnect) return;
    QList<QPair<qint64, QString>> l;
    for (auto it = m_contacts.cbegin(); it != m_contacts.cend(); ++it) l << qMakePair(it->seenMs, it.key());
    std::sort(l.begin(), l.end(), std::greater<>());
    QJsonObject o;
    for (int i = 0; i < l.size() && i < 200; ++i) o.insert(l.at(i).second, double(l.at(i).first));
    QSaveFile f(m_cfg.dataDir + QStringLiteral("/i2p-contacts.json"));
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
        f.commit();
    }
}

// ------------------------------------------------------------------------------------ the SAM bridge
// A connection to the bridge, after its greeting: onLine gets every line until it returns false.
QTcpSocket *I2pNode::sam(const Step &onLine, const std::function<void()> &onLost)
{
    auto *s = new QTcpSocket(this);
    s->setProxy(QNetworkProxy::NoProxy);
    connect(s, &QTcpSocket::connected, this, [s] { s->write("HELLO VERSION MIN=3.1 MAX=3.3\n"); });
    auto reading = std::make_shared<bool>(true);
    connect(s, &QTcpSocket::readyRead, this, [s, onLine, reading] {
        while (*reading && s->canReadLine())
            if (!onLine(s->readLine().trimmed())) *reading = false;
    });
    connect(s, &QTcpSocket::errorOccurred, this, [onLost](QAbstractSocket::SocketError) { if (onLost) onLost(); });
    connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
    s->connectToHost(m_i2p->samHost(), m_i2p->samPort());
    return s;
}

void I2pNode::update()
{
    if (!m_running) return;
    // [iss-10] issue #38: other tunnel settings open the session again with them
    const QString at = m_i2p && m_i2p->ready()
                           ? QStringLiteral("%1:%2 %3").arg(m_i2p->samHost(), QString::number(m_i2p->samPort()), QString::fromLatin1(m_i2p->tunnels().samOptions()))
                           : QString();
    if (at == m_at) return;
    m_at = at;
    sessionLost(QString());
    if (!at.isEmpty()) openSession();
}

void I2pNode::openSession()
{
    m_sessionAtMs = nowMs();
    m_session.clear();
    const QByteArray id = "octomx" + QByteArray::number(QRandomGenerator::global()->generate64(), 16);
    // [iss-10] the tunnels of Settings, I2P (until 5.15 always inbound.quantity=3 outbound.quantity=3 and i2pd's 3 hops)
    const QByteArray tunnels = (m_i2p ? m_i2p->tunnels() : mx::I2pTunnels()).samOptions();
    auto create = [this, id, tunnels] {
        m_control->write("SESSION CREATE STYLE=STREAM ID=" + id + " DESTINATION=" + m_keys + " " + tunnels + "\n");
    };
    QTcpSocket *s = sam([this, id, create](const QByteArray &line) {
        if (line.startsWith("HELLO")) {
            if (!ok(line)) return false;
            if (m_keys.isEmpty()) m_control->write("DEST GENERATE SIGNATURE_TYPE=7\n");
            else create();
        } else if (line.startsWith("DEST REPLY")) {
            m_destination = value(line, "PUB");
            m_keys = value(line, "PRIV");
            QSaveFile f(m_cfg.dataDir + QStringLiteral("/i2p.key"));
            if (f.open(QIODevice::WriteOnly)) {
                f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
                f.write(m_destination + '\n' + m_keys + '\n');
                f.commit();
            }
            create();
        } else if (line.startsWith("SESSION STATUS")) {
            const QByteArray h = destinationHash(m_destination);
            if (!ok(line) || h.isEmpty()) {
                qCInfo(lcOverlay) << "I2P session refused:" << value(line, "RESULT");
                sessionLost(QString());
                return false;
            }
            m_nodeId = QString::fromLatin1(h.toHex());
            m_address = b32(h);
            m_session = QString::fromLatin1(id);
            qCInfo(lcOverlay) << "OctoMX network: I2P session is up";
            accept();
            tick();
        }
        return true;
    }, [this] { sessionLost(QStringLiteral("the bridge closed the session")); });
    m_control = s;
}

void I2pNode::sessionLost(const QString &why)
{
    if (!why.isEmpty()) qCInfo(lcOverlay).noquote() << "OctoMX network: I2P session lost:" << why;
    m_session.clear();
    for (const QPointer<QTcpSocket> &p : {std::exchange(m_control, nullptr), std::exchange(m_accepting, nullptr)})
        if (QTcpSocket *s = p) {
            s->disconnect(this);
            s->abort();
            s->deleteLater();
        }
    for (const auto &l : m_peers.values() + m_opening) dropLink(l, QStringLiteral("I2P is gone"));
}

void I2pNode::accept()
{
    if (m_session.isEmpty() || m_accepting) return;
    auto *holder = new QObject(this);   // lives as long as this attempt
    auto sock = std::make_shared<QPointer<QTcpSocket>>();
    const auto again = [this, holder, sock] {
        if (m_accepting != *sock) return;
        m_accepting = nullptr;
        holder->deleteLater();
        QTimer::singleShot(2000, this, &I2pNode::accept);
    };
    *sock = sam([this, sock, holder](const QByteArray &line) {
        QTcpSocket *s = *sock;
        if (line.startsWith("HELLO")) {
            s->write("STREAM ACCEPT ID=" + m_session.toLatin1() + "\n");
            return true;
        }
        if (line.startsWith("STREAM STATUS")) {
            if (!ok(line)) s->abort();
            return ok(line);
        }
        m_accepting = nullptr;
        holder->deleteLater();
        takeLink(s, line.split(' ').value(0), true);
        accept();
        return false;
    }, again);
    m_accepting = *sock;
}

// ------------------------------------------------------------------------------------ links
bool I2pNode::connectTo(const QString &a)
{
    const QString address = a.trimmed().toLower();
    if (!isI2pAddress(address)) return false;
    m_contacts[address];
    if (!m_running || m_session.isEmpty() || address == m_address || m_dialing.contains(address)) return true;
    if (linkedTo(address)) return true;
    m_dialing.insert(address);
    const auto failed = [this, address] {
        if (!m_dialing.remove(address)) return;
        Contact &c = m_contacts[address];
        c.nextMs = nowMs() + qint64(60000) * (1 << qMin(c.failures++, 7));
        if (c.failures > 12) m_contacts.remove(address);   // gone for good
    };
    auto sock = std::make_shared<QPointer<QTcpSocket>>();
    auto dest = std::make_shared<QByteArray>();
    *sock = sam([this, address, sock, dest, failed](const QByteArray &line) {
        QTcpSocket *s = *sock;
        if (line.startsWith("HELLO")) {
            s->write("NAMING LOOKUP NAME=" + address.toLatin1() + "\n");
            return true;
        }
        if (line.startsWith("NAMING REPLY")) {
            *dest = value(line, "VALUE");
            if (ok(line) && b32(destinationHash(*dest)) == address) {
                s->write("STREAM CONNECT ID=" + m_session.toLatin1() + " DESTINATION=" + *dest + "\n");
                return true;
            }
        } else if (line.startsWith("STREAM STATUS") && ok(line)) {
            m_dialing.remove(address);
            Contact &c = m_contacts[address];
            c.failures = 0;
            c.seenMs = nowMs();
            takeLink(s, *dest, false);
            return false;
        }
        failed();
        s->abort();
        return false;
    }, failed);
    QTimer::singleShot(120000, *sock, [this, address, sock, failed] {
        if (!m_dialing.contains(address) || !*sock) return;
        failed();
        (*sock)->abort();
    });
    return true;
}

bool I2pNode::linkedTo(const QString &address) const
{
    for (const auto &l : std::as_const(m_peers)) if (l->address == address) return true;
    for (const auto &l : std::as_const(m_opening)) if (l->address == address) return true;   // [i2p-4]
    return false;
}

void I2pNode::takeLink(QTcpSocket *s, const QByteArray &destination, bool inbound)
{
    const QByteArray h = destinationHash(destination);
    s->disconnect(this);
    if (h.isEmpty() || (inbound && m_cfg.maxPeers > 0 && m_peers.size() >= m_cfg.maxPeers)) {
        s->abort();
        return;
    }
    auto l = std::make_shared<Link>();
    l->id = QString::fromLatin1(h.toHex());
    l->address = b32(h);
    l->inbound = inbound;
    l->sock = s;
    m_opening << l;   // [i2p-4] until its first frame
    s->setReadBufferSize(2 * kMaxFrame);
    connect(s, &QTcpSocket::readyRead, this, [this, l] { onFrames(l); });
    connect(s, &QTcpSocket::disconnected, this, [this, l] { dropLink(l, QStringLiteral("closed")); });
    connect(s, &QTcpSocket::bytesWritten, this, [this, l](qint64) {
        if (l->full && l->sock && l->sock->bytesToWrite() < kQueueGo) {
            l->full = false;
            Q_EMIT peerWritable(l->id);
        }
    });
    frame(*l, 0, "octomx-i2p/1 " + m_cfg.protocol.toUtf8());
    for (auto it = m_topics.cbegin(); it != m_topics.cend(); ++it) frame(*l, 3, it.key().toUtf8());
    if (s->bytesAvailable()) onFrames(l);
}

bool I2pNode::frame(Link &l, char type, const QByteArray &payload)
{
    QTcpSocket *s = l.sock;
    if (!s) return false;
    if (s->bytesToWrite() > kQueueMax) {
        s->abort();   // a peer that takes nothing
        return false;
    }
    QByteArray head(5, 0);
    qToBigEndian<quint32>(quint32(payload.size() + 1), head.data());
    head[4] = type;
    s->write(head);
    s->write(payload);
    if (s->bytesToWrite() > kQueueStop) l.full = true;
    return !l.full;
}

void I2pNode::onFrames(const std::shared_ptr<Link> &l)
{
    if (!l->sock) return;
    l->in += l->sock->readAll();
    while (l->sock && l->in.size() >= 5) {
        const quint32 n = qFromBigEndian<quint32>(l->in.constData());
        if (n < 1 || n > kMaxFrame) return dropLink(l, QStringLiteral("bad frame"));
        if (quint32(l->in.size()) < 4 + n) return;
        const char type = l->in.at(4);
        const QByteArray payload = l->in.mid(5, n - 1);
        l->in.remove(0, 4 + n);
        onFrame(l, type, payload);
    }
}

void I2pNode::onFrame(const std::shared_ptr<Link> &l, char type, const QByteArray &payload)
{
    if (!l->hello) {
        m_opening.removeOne(l);
        if (type != 0 || payload != "octomx-i2p/1 " + m_cfg.protocol.toUtf8() || l->id == m_nodeId) return dropLink(l, QStringLiteral("another protocol"));
        l->hello = true;
        const std::shared_ptr<Link> old = m_peers.value(l->id);
        if (old) {
            // both dialled each other: the one the smaller id opened stays, on both sides
            const bool mine = !l->inbound;
            if (mine != (m_nodeId < l->id)) return dropLink(l, QStringLiteral("double"));
        }
        l->sinceMs = nowMs();
        m_peers.insert(l->id, l);
        m_contacts[l->address].seenMs = nowMs();
        if (old) {
            dropLink(old, QStringLiteral("double"));
            Q_EMIT peerRerouted(l->id);
            return;
        }
        RatsPeer p;
        p.id = l->id;
        p.address = l->address;
        p.addresses = QStringList{l->address};
        p.inbound = l->inbound;
        p.transport = QStringLiteral("i2p");
        Q_EMIT peerConnected(p);
        return;
    }
    QString name;
    QByteArray data;
    if (type == 1 && splitNamed(payload, &name, &data)) {
        if (!m_cfg.channels.contains(name)) return;
        meter(false, data.size(), name);
        Q_EMIT bytesReceived(l->id, name, data);
    } else if (type == 2 && splitNamed(payload, &name, &data)) {
        meter(false, data.size());
        const auto it = m_topics.constFind(name);
        if (it == m_topics.cend() || m_seen.contains(seenKey(name, data))) return;
        if (*it && !(*it)(name, data)) return;   // not valid: neither shown nor passed on
        m_seen.insert(seenKey(name, data));
        spread(name, data, l->id);
        Q_EMIT topicMessage(name, l->id, data, l->id);   // (who wrote it first is not told: only its signature)
    } else if (type == 3 && l->topics.size() < 1000) {
        l->topics.insert(QString::fromUtf8(payload.left(255)));
    } else if (type == 4) {
        l->topics.remove(QString::fromUtf8(payload));
    }
}

void I2pNode::dropLink(const std::shared_ptr<Link> &l, const QString &why)
{
    if (QTcpSocket *s = std::exchange(l->sock, nullptr)) {
        s->disconnect(this);
        s->abort();
        s->deleteLater();
    }
    m_opening.removeOne(l);
    if (m_peers.value(l->id) != l) return;
    m_peers.remove(l->id);
    Q_EMIT peerDisconnected(l->id, why);
}

QList<RatsPeer> I2pNode::peers() const
{
    QList<RatsPeer> out;
    for (const auto &l : m_peers) {
        RatsPeer p;
        p.id = l->id;
        p.address = l->address;
        p.addresses = QStringList{l->address};
        p.inbound = l->inbound;
        p.transport = QStringLiteral("i2p");
        out << p;
    }
    return out;
}

void I2pNode::disconnectPeer(const QString &peerId)
{
    if (const auto l = m_peers.value(peerId)) dropLink(l, QStringLiteral("disconnected"));
}

bool I2pNode::sendBytes(const QString &peerId, const QString &channel, const QByteArray &bytes)
{
    const auto l = m_peers.value(peerId);
    if (!l) return false;
    meter(true, bytes.size(), channel);
    return frame(*l, 1, named(channel, bytes));
}

bool I2pNode::isWritable(const QString &peerId) const
{
    const auto l = m_peers.value(peerId);
    return l && !l->full;
}

// ------------------------------------------------------------------------------------ pub-sub
void I2pNode::subscribe(const QString &topic, Validator validator)
{
    const bool fresh = !m_topics.contains(topic);
    m_topics.insert(topic, validator);
    if (fresh)
        for (const auto &l : std::as_const(m_peers)) frame(*l, 3, topic.toUtf8());
}

void I2pNode::unsubscribe(const QString &topic)
{
    if (m_topics.remove(topic))
        for (const auto &l : std::as_const(m_peers)) frame(*l, 4, topic.toUtf8());
}

void I2pNode::publish(const QString &topic, const QByteArray &data)
{
    if (m_seen.insert(seenKey(topic, data))) spread(topic, data, QString());
}

void I2pNode::spread(const QString &topic, const QByteArray &data, const QString &exceptPeer)
{
    const QByteArray payload = named(topic, data);
    for (const auto &l : m_peers.values()) {
        if (l->id == exceptPeer || !l->topics.contains(topic)) continue;
        meter(true, data.size());
        frame(*l, 2, payload);
    }
}

QStringList I2pNode::topicPeers(const QString &topic) const
{
    QStringList out;
    for (const auto &l : m_peers)
        if (l->topics.contains(topic)) out << l->id;
    return out;
}

// ------------------------------------------------------------------------------------ finding others
void I2pNode::learnAddress(const QString &a)
{
    const QString address = a.trimmed().toLower();
    if (isI2pAddress(address) && address != m_address && (m_contacts.size() < 1000 || m_contacts.contains(address))) m_contacts[address].seenMs = nowMs();
}

void I2pNode::tick()
{
    if (!m_running || m_at.isEmpty()) return;
    const qint64 now = nowMs();
    if (m_session.isEmpty()) {
        if (!m_control && now - m_sessionAtMs > 10000) openSession();
        return;
    }
    if (m_peers.size() + m_opening.size() + m_dialing.size() < kPeerTarget) {
        QList<QPair<qint64, QString>> ready;
        for (auto it = m_contacts.cbegin(); it != m_contacts.cend(); ++it)
            if (it->nextMs <= now && it.key() != m_address && !m_dialing.contains(it.key())) ready << qMakePair(it->seenMs, it.key());
        std::sort(ready.begin(), ready.end(), std::greater<>());
        for (const auto &c : std::as_const(ready)) {
            if (m_dialing.size() >= 4 || m_peers.size() + m_opening.size() + m_dialing.size() >= kPeerTarget) break;
            if (!linkedTo(c.second)) connectTo(c.second);
        }
    }
    // the trackers: at once, then every 10 minutes while alone, every hour otherwise
    if (m_cfg.dht && now - m_trackerAtMs > (m_peers.isEmpty() ? 600000 : 3600000)) {
        m_trackerAtMs = now;
        for (const QString &t : std::as_const(m_trackers)) askTracker(t);
    }
}

// What a torrent client asks an open tracker inside I2P. The answer is a list of address hashes.
void I2pNode::askTracker(const QString &url)
{
    const QUrl u(url);
    if (u.scheme() != QLatin1String("http") || !u.host().endsWith(QLatin1String(".i2p"))) return;
    auto sock = std::make_shared<QPointer<QTcpSocket>>();
    auto dest = std::make_shared<QByteArray>();
    const auto percent = [](const QByteArray &b) { return b.toPercentEncoding(); };
    const QByteArray hash = QCryptographicHash::hash("octomx-i2p " + m_cfg.protocol.toUtf8(), QCryptographicHash::Sha1);
    const QByteArray get = "GET " + u.path().toLatin1() + "?info_hash=" + percent(hash)
                           + "&peer_id=-LT2100-" + QByteArray::number(QRandomGenerator::global()->bounded(quint32(100000000)) + 1000000000u).left(10) + "ab"
                           + "&ip=" + m_destination + ".i2p&port=6881&uploaded=0&downloaded=0&left=1&compact=1&numwant=50"
                           + (m_trackerAsks++ < m_trackers.size() ? "&event=started" : "") + " HTTP/1.1\r\nHost: " + u.host().toLatin1() + "\r\nConnection: close\r\n\r\n";
    *sock = sam([this, sock, dest, get, u](const QByteArray &line) {
        QTcpSocket *s = *sock;
        if (line.startsWith("HELLO")) {
            s->write("NAMING LOOKUP NAME=" + u.host().toLatin1() + "\n");
            return true;
        }
        if (line.startsWith("NAMING REPLY") && ok(line)) {
            s->write("STREAM CONNECT ID=" + m_session.toLatin1() + " DESTINATION=" + value(line, "VALUE") + "\n");
            return true;
        }
        if (!line.startsWith("STREAM STATUS") || !ok(line)) {
            s->abort();
            return false;
        }
        s->write(get);
        connect(s, &QTcpSocket::disconnected, this, [this, s] {
            // [iss-11] the 2 minute limit below ends the connection with abort(), which closes the socket
            // before it says "disconnected": reading then only gave Qt's warning "device not open"
            if (!s->isOpen()) {
                qCInfo(lcOverlay) << "I2P tracker: no answer within 2 minutes";
                return;
            }
            const QByteArray reply = s->readAll().left(65536);
            const int at = int(reply.indexOf("5:peers"));
            const int colon = at < 0 ? -1 : int(reply.indexOf(':', at + 7));
            const int n = colon < 0 ? 0 : reply.mid(at + 7, colon - at - 7).toInt();
            for (int i = 0; i + 32 <= n && colon + 1 + i + 32 <= reply.size(); i += 32) learnAddress(b32(reply.mid(colon + 1 + i, 32)));
            qCInfo(lcOverlay) << "I2P tracker:" << n / 32 << "OctoMX users";
        });
        return false;
    }, {});
    QTimer::singleShot(120000, *sock, [sock] { if (*sock) (*sock)->abort(); });
}

bool overI2p(const QString &what)
{
    static const QSet<QString> chat{QStringLiteral("hello"), QStringLiteral("ping"), QStringLiteral("pong"), QStringLiteral("pm"),
                                    QStringLiteral("pm_ack"), QStringLiteral("pm_err"), QStringLiteral("hist_req"), QStringLiteral("hist"),
                                    QStringLiteral("pres_sync"), QStringLiteral("mx/presence"), QStringLiteral("mx/rooms"),
                                    QStringLiteral("mx/relay")};
    return chat.contains(what) || what.startsWith(QLatin1String("mx/room/"));
}

// ------------------------------------------------------------------------------------ both
namespace {
// a frame for the I2P side: control messages of chat only (no file data, no searches, no browsing)
bool chatFrame(const QString &channel, const QByteArray &bytes)
{
    QJsonObject o;
    return channel == QLatin1String("mx") && decodeControl(bytes, &o) && overI2p(o.value(QStringLiteral("t")).toString());
}
bool chatTopic(const QString &topic) { return overI2p(topic); }
} // namespace

bool BothNode::sendBytes(const QString &id, const QString &c, const QByteArray &b)
{
    RatsNode *n = side(id);
    return (n == m_open || chatFrame(c, b)) && n->sendBytes(id, c, b);
}

bool BothNode::sendBytesUrgent(const QString &id, const QString &c, const QByteArray &b)
{
    RatsNode *n = side(id);
    return (n == m_open || chatFrame(c, b)) && n->sendBytesUrgent(id, c, b);
}

void BothNode::subscribe(const QString &topic, Validator v)
{
    m_open->subscribe(topic, v);
    if (chatTopic(topic)) m_hidden->subscribe(topic, v);
}

void BothNode::publish(const QString &topic, const QByteArray &data)
{
    m_open->publish(topic, data);
    if (chatTopic(topic)) m_hidden->publish(topic, data);
}

BothNode::BothNode(mx::I2p *i2p, const QStringList &trackers, QObject *parent)
    : RatsNode(parent), m_open(new RatsNode(this)), m_hidden(new I2pNode(i2p, this))
{
    m_hidden->setTrackers(trackers);
    for (RatsNode *n : {m_open, static_cast<RatsNode *>(m_hidden)}) {
        connect(n, &RatsNode::peerConnected, this, &RatsNode::peerConnected);
        connect(n, &RatsNode::peerDisconnected, this, &RatsNode::peerDisconnected);
        connect(n, &RatsNode::peerRerouted, this, &RatsNode::peerRerouted);
        connect(n, &RatsNode::peerWritable, this, &RatsNode::peerWritable);
    }
    connect(m_open, &RatsNode::bytesReceived, this, &RatsNode::bytesReceived);
    connect(m_hidden, &RatsNode::bytesReceived, this, [this](const QString &from, const QString &channel, const QByteArray &b) {
        if (chatFrame(channel, b)) Q_EMIT bytesReceived(from, channel, b);   // [i2p-1] chat only over I2P
    });
    connect(m_open, &RatsNode::topicMessage, this, [this](const QString &topic, const QString &origin, const QByteArray &data, const QString &carrier) {
        m_fromOpen.insert(seenKey(topic, data));
        if (chatTopic(topic)) m_hidden->publish(topic, data);
        Q_EMIT topicMessage(topic, origin, data, carrier);
    });
    connect(m_hidden, &RatsNode::topicMessage, this, [this](const QString &topic, const QString &origin, const QByteArray &data, const QString &carrier) {
        if (!chatTopic(topic)) return;
        // every "also" user hears it: the first one passes it on, the others then have it from there
        // [timers-615] a random wait per message: coarse
        QTimer::singleShot(QRandomGenerator::global()->bounded(1500), Qt::CoarseTimer, this, [this, topic, data] {
            if (m_open->isRunning() && m_fromOpen.insert(seenKey(topic, data))) m_open->publish(topic, data);
        });
        Q_EMIT topicMessage(topic, origin, data, carrier);
    });
}

bool BothNode::start(const RatsNodeConfig &cfg, QString *error)
{
    if (!m_open->start(cfg, error)) return false;
    m_hidden->start(cfg);
    return true;
}

} // namespace mx::ovl
