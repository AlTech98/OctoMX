// SPDX-License-Identifier: GPL-3.0-or-later
// One TCP connection speaking eD2k framing, optionally obfuscated, with bounded buffers, timeouts
// and rate limiting through mx::RateLimiter. Used for server and peer connections alike.
#pragma once

#include "ed2k_crypto.h"
#include "ed2k_packet.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QQueue>
#include <QtCore/QTimer>
#include <QtNetwork/QTcpSocket>

namespace mx { class RateLimiter; class Settings; }

namespace mx::ed2k {

class Ed2kConnection;

// [slots-615] The one retry of the upload limit for all the connections of the plugin it holds back, precise, every
// 40 ms: they are pumped in turns, a different one first each time (the one after the one that came first last time).
// With a retry timer each, at the same period, and the credit a connection keeps until a whole packet can go, the one
// asked first took the tokens of the others every time, and pumps from outside (a write done, a packet read) asked at
// once on top of it: three uploads at 300 KB/s had 294, 4 and 1 KiB/s
class UploadPacer : public QObject {
public:
    explicit UploadPacer(QObject *parent = nullptr);
    void hold(Ed2kConnection *c);   // c asks the limiter again at the next retry, not before
private:
    void retry();
    QTimer m_retry;
    QList<QPointer<Ed2kConnection>> m_held;
    quintptr m_lastFirst = 0;
};

class Ed2kConnection : public QObject {
    Q_OBJECT
public:
    // Outgoing (call connectTo) or wrapping an accepted socket (takes ownership).
    explicit Ed2kConnection(QObject *parent = nullptr);
    explicit Ed2kConnection(QTcpSocket *accepted, QObject *parent = nullptr);
    ~Ed2kConnection() override;

    // [slots-615] pacer: the plugin's one retry of the upload limit (none: a retry timer of its own)
    void setLimiter(mx::RateLimiter *l, UploadPacer *pacer = nullptr) { m_limiter = l; m_pacer = pacer; }
    // [glue-3] bandwidth-graph accounting only (no throttling), e.g. server connections
    void setMeter(mx::RateLimiter *l) { m_meter = l; }
    void setMaxPacket(quint32 maxPacket);
    void setIdleTimeoutMs(qint64 ms) { m_idleTimeoutMs = ms; }
    qint64 idleTimeoutMs() const { return m_idleTimeoutMs; }   // [share-ed2k] tests
    void setConnectTimeoutMs(qint64 ms) { m_connectTimeoutMs = ms; }
    // [net-2] the settings whose proxy / adapter the outgoing connection follows (mx/net_policy.h)
    void setPolicySettings(const mx::Settings *s) { m_policy = s; }

    // crypt setup: call before connectTo (outgoing) or right after construction (incoming)
    void useClientObfuscation(const QByteArray &targetUserHash);
    void useServerObfuscation();
    void useIncomingDetection(const QByteArray &ourUserHash, bool requireObfuscation);

    void connectTo(quint32 ed2kIp, quint16 port);
    // [iss-14] tests: a connection to any 127.x.y.z goes to 127.0.0.1 on the wire (same port); the peer keeps the
    // address it was asked for. Tests that need many peer addresses (the callback budgets count per address) run
    // where only 127.0.0.1 is on the loopback interface (macOS) too. Never set by the program.
    static void foldLoopbackForTests(bool on);
    void connectToHost(const QString &host, quint16 port);

    // control packets go out before queued data packets
    void sendPacket(quint8 proto, quint8 opcode, const QByteArray &payload, bool allowPacked = false);
    void sendRaw(const QByteArray &framed);
    // throttled bulk data (already framed); payloadBytes is what counts as "uploaded"
    void queueData(const QByteArray &framed, qint64 payloadBytes);
    qint64 queuedDataBytes() const { return m_dataQueued; }
    void clearDataQueue();

    void close(const QString &reason);           // emits closed() once (queued)
    bool isOpen() const { return m_state == Open || m_state == Connecting; }
    bool isConnected() const { return m_state == Open; }
    bool obfuscated() const { return m_crypt.obfuscated(); }
    bool incoming() const { return m_incoming; }

    quint32 peerIp() const;       // eD2k order
    quint16 peerPort() const { return m_peerPort; }
    QString peerAddress() const;
    qint64 bytesIn() const { return m_bytesIn; }
    qint64 bytesOut() const { return m_bytesOut; }
    qint64 msSinceActivity() const { return m_activity.isValid() ? m_activity.elapsed() : 0; }
    void touch() { m_activity.restart(); }
    // [kad-616] r4 since bytes last came from the other side (what we send does not count): whether it still talks
    qint64 msSinceReceived() const { return m_received.isValid() ? m_received.elapsed() : 0; }

    // [limit-616] what the queued file data waited for, for the upload log line: since the connection opened, in ms
    // (the limit, a full socket, nothing queued: a request of the client or a read of ours)
    struct UpWaits {
        qint64 limitMs = 0, socketMs = 0, dataMs = 0;
    };
    UpWaits upWaits() const;
    qint64 socketBacklog() const { return m_sock ? m_sock->bytesToWrite() : 0; }   // [limit-616] r2 written, not yet sent

    // pump throttled data (also called by a shared timer)
    void pump();
    void pumpHeld();   // [slots-615] the pacer's retry: asks the limiter again

signals:
    void connected();                               // TCP established (outgoing)
    void packetReceived(const mx::ed2k::Packet &p);
    void closed(const QString &reason);
    void dataSent(qint64 payloadBytes);

private:
    void init();
    void onReadyRead();
    void onBytesWritten(qint64);
    void onSocketError();
    bool readTail();   // [wine-2] the bytes left in the socket when the peer closed
    void onTick();
    void writeWire(const QByteArray &plain, qint64 payloadBytes = 0);
    void meterOut(qint64 payloadBytes);   // [glue-3] accounts m_bytesOut growth
    bool exemptPeer() const;              // [bw-1] LAN peer while bandwidth/limitLan is off
    void flushCryptOutput();
    void finish(const QString &reason, bool graceful = false);

    enum State { Idle, Connecting, Open, Closed };
    QTcpSocket *m_sock = nullptr;
    State m_state = Idle;
    StreamCrypt m_crypt;
    PacketParser m_parser;
    mx::RateLimiter *m_limiter = nullptr;
    mx::RateLimiter *m_meter = nullptr;
    QPointer<UploadPacer> m_pacer;   // [slots-615]
    bool m_upHeld = false;           // [slots-615] the limit holds the data back: the pacer's retry asks again
    const mx::Settings *m_policy = nullptr;
    qint64 m_bytesOutMetered = 0;
    QQueue<QPair<QByteArray, qint64>> m_dataQ;
    qint64 m_dataQueued = 0;
    qint64 m_upCredit = 0;
    enum class UpWait { None, Limit, Socket, Data };   // [limit-616] what the queued data waits for now
    void upWait(UpWait w);
    UpWait m_upWait = UpWait::None;
    QElapsedTimer m_upWaitSince;
    UpWaits m_upWaits;
    qint64 m_bytesIn = 0, m_bytesOut = 0;
    qint64 m_idleTimeoutMs = 60000;
    qint64 m_connectTimeoutMs = 30000;
    QElapsedTimer m_activity, m_connectClock;
    QElapsedTimer m_received;   // [kad-616] r4
    QTimer m_tick;
    QTimer m_readRetry;
    QTimer m_pumpRetry;
    quint32 m_peerIpCached = 0;
    quint16 m_peerPort = 0;
    bool m_incoming = false;
    bool m_closeEmitted = false;
    bool m_readTail = false;
};

} // namespace mx::ed2k
