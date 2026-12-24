// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] The OctoMX network over I2P. Private to mxnet_overlay.
//
// I2pNode has the interface of RatsNode (links to peers, named channels, pub-sub) and nothing of
// librats: every link is a stream of the SAM bridge (mx/i2p.h). The only addresses it can dial are
// I2P ones ("....b32.i2p"), it knows no IP address it could tell, and a peer's id is the hash of the
// address the bridge vouches for. While I2P is not ready it has no links and waits.
//   frames: [u32 length][type]...  0 hello "octomx-i2p/1 <protocol>", 1 channel, 2 topic message,
//                                  3 subscribe, 4 unsubscribe; big endian, names with a length byte
//   pub-sub: a topic message goes to every subscribed peer once (seen-set), checked first.
//
// First contact: addresses other users announced (kept in i2p-contacts.json), bootstrap peers the user
// typed in, and the open trackers inside I2P (i2p/trackers, when i2p/overlayTrackers allows it): they answer who else asked for the same
// hash, here SHA1("octomx-i2p <protocol>").
//
// BothNode ("also over I2P") is a RatsNode and an I2pNode side by side for one identity. It passes topic
// messages between the two, so users who are only there over I2P take part.
#pragma once

#include "ovl_util.h"
#include "rats_node.h"

#include <QtCore/QPointer>
#include <QtCore/QTimer>

#include <functional>

class QTcpSocket;

namespace mx {
class I2p;
}

namespace mx::ovl {

// [i2p-1] OctoMX over I2P is chat only: the message types and topics that may go over it (being there, rooms,
// private messages). The hidden identity speaks nothing else, and the I2P side of "also" carries nothing else.
bool overI2p(const QString &typeOrTopic);

class I2pNode : public RatsNode {
    Q_OBJECT
public:
    I2pNode(mx::I2p *i2p, QObject *parent = nullptr);
    ~I2pNode() override;
    void setTrackers(const QStringList &urls) { m_trackers = urls; }

    bool start(const RatsNodeConfig &cfg, QString *error = nullptr) override;
    void stop() override;
    bool waitStopped(int = 3000) override { return true; }
    bool isRunning() const override { return m_running; }
    QString nodeId() const override { return m_nodeId; }
    QString i2pAddress() const override { return m_address; }
    quint16 listenPort() const override { return 0; }
    quint16 dhtPort() const override { return 0; }
    int peerCount() const override { return int(m_peers.size()); }
    QList<RatsPeer> peers() const override;
    bool isConnected(const QString &peerId) const override { return m_peers.contains(peerId); }
    QStringList observedAddresses() const override { return {}; }
    QString externalAddress() const override { return QString(); }
    int dhtNodes() const override { return 0; }
    bool connectTo(const QString &address) override;   // false: not an I2P address
    void disconnectPeer(const QString &peerId) override;
    bool reachPeer(const QString &) override { return false; }
    void learnAddress(const QString &address) override;
    bool sendBytes(const QString &peerId, const QString &channel, const QByteArray &bytes) override;
    bool sendBytesUrgent(const QString &peerId, const QString &channel, const QByteArray &bytes) override { return sendBytes(peerId, channel, bytes); }
    bool isWritable(const QString &peerId) const override;
    void subscribe(const QString &topic, Validator validator = {}) override;
    void unsubscribe(const QString &topic) override;
    void publish(const QString &topic, const QByteArray &data) override;
    QStringList topicPeers(const QString &topic) const override;
    static bool isI2pAddress(const QString &s);

private:
    struct Link {
        QString id, address;
        bool inbound = false;
        qint64 sinceMs = 0;                                      // [maps-1] when it became a link
        QPointer<QTcpSocket> sock;
        QByteArray in;
        bool hello = false, full = false;
        QSet<QString> topics;
    };
    struct Contact { qint64 seenMs = 0, nextMs = 0; int failures = 0; };
    using Step = std::function<bool(const QByteArray &line)>;   // false: the socket is done with

    void update();                 // I2P came or went
    void openSession();
    void sessionLost(const QString &why);
    void accept();
    void tick();
    void askTracker(const QString &url);
    QTcpSocket *sam(const Step &onLine, const std::function<void()> &onLost);
    void takeLink(QTcpSocket *s, const QByteArray &destination, bool inbound);
    void onFrames(const std::shared_ptr<Link> &l);
    void onFrame(const std::shared_ptr<Link> &l, char type, const QByteArray &payload);
    void dropLink(const std::shared_ptr<Link> &l, const QString &why);
    bool frame(Link &l, char type, const QByteArray &payload);
    void spread(const QString &topic, const QByteArray &data, const QString &exceptPeer);
    void saveContacts();

    QPointer<mx::I2p> m_i2p;
    RatsNodeConfig m_cfg;
    QStringList m_trackers;
    bool m_running = false;
    QString m_session, m_nodeId, m_address, m_at;
    QByteArray m_keys, m_destination;
    QPointer<QTcpSocket> m_control, m_accepting;
    QHash<QString, std::shared_ptr<Link>> m_peers;
    // [i2p-4] links up whose first frame has not come yet: not dialled again meanwhile (on a slow computer the tick
    // came in between, and the second link replaced the first, with what was on its way)
    QList<std::shared_ptr<Link>> m_opening;
    bool linkedTo(const QString &address) const;
    QSet<QString> m_dialing;
    QHash<QString, Contact> m_contacts;
    QHash<QString, Validator> m_topics;
    SeenSet m_seen{8192};
    QTimer m_tick;
    qint64 m_sessionAtMs = 0, m_trackerAtMs = 0;
    int m_trackerAsks = 0;
};

class BothNode : public RatsNode {
    Q_OBJECT
public:
    BothNode(mx::I2p *i2p, const QStringList &trackers, QObject *parent = nullptr);
    bool start(const RatsNodeConfig &cfg, QString *error = nullptr) override;
    void stop() override { m_open->stop(); m_hidden->stop(); }
    bool waitStopped(int ms = 3000) override { return m_open->waitStopped(ms); }
    bool isRunning() const override { return m_open->isRunning(); }
    QString nodeId() const override { return m_open->nodeId(); }
    QString nodeIdFor(const QString &peerId) const override { return side(peerId)->nodeId(); }
    QString i2pAddress() const override { return m_hidden->i2pAddress(); }
    quint16 listenPort() const override { return m_open->listenPort(); }
    quint16 dhtPort() const override { return m_open->dhtPort(); }
    int peerCount() const override { return m_open->peerCount() + m_hidden->peerCount(); }
    QList<RatsPeer> peers() const override { return m_open->peers() + m_hidden->peers(); }
    bool isConnected(const QString &id) const override { return side(id)->isConnected(id); }
    QStringList observedAddresses() const override { return m_open->observedAddresses(); }
    QString externalAddress() const override { return m_open->externalAddress(); }
    int dhtNodes() const override { return m_open->dhtNodes(); }
    bool connectTo(const QString &a) override { return I2pNode::isI2pAddress(a) ? m_hidden->connectTo(a) : m_open->connectTo(a); }
    void disconnectPeer(const QString &id) override { side(id)->disconnectPeer(id); }
    bool reachPeer(const QString &id) override { return m_open->reachPeer(id); }
    void learnAddress(const QString &a) override { m_hidden->learnAddress(a); }
    bool sendBytes(const QString &id, const QString &c, const QByteArray &b) override;         // [i2p-1] chat only over I2P
    bool sendBytesUrgent(const QString &id, const QString &c, const QByteArray &b) override;
    bool isWritable(const QString &id) const override { return side(id)->isWritable(id); }
    void subscribe(const QString &topic, Validator v = {}) override;
    void unsubscribe(const QString &topic) override { m_open->unsubscribe(topic); m_hidden->unsubscribe(topic); }
    void publish(const QString &topic, const QByteArray &data) override;
    void setMeter(mx::RateLimiter *l, mx::Net n, const QString &c) override { m_open->setMeter(l, n, c); m_hidden->setMeter(l, n, c); }
    QStringList topicPeers(const QString &topic) const override { return m_open->topicPeers(topic) + m_hidden->topicPeers(topic); }

private:
    RatsNode *side(const QString &peerId) const { return m_hidden->isConnected(peerId) ? static_cast<RatsNode *>(m_hidden) : m_open; }
    RatsNode *m_open;
    I2pNode *m_hidden;
    SeenSet m_fromOpen{8192};
};

} // namespace mx::ovl
