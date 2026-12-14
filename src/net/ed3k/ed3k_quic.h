// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: the "quic-obfs" binding (Protocol.md 4): QUIC of OpenSSL with raw Ed25519 keys on both sides,
// over one UDP socket whose datagrams are masked. One thread owns an endpoint and everything it makes.
// OpenSSL 3.5 neither migrates connections nor tells the address of an accepted one, so every remote
// address gets a listener of its own here.
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <functional>
#include <memory>

#include "ed3k_base.h"
#include "ed3k_obfs.h"

class QUdpSocket;
typedef struct ssl_st SSL;
typedef struct ssl_ctx_st SSL_CTX;
typedef struct bio_st BIO;
typedef struct bio_method_st BIO_METHOD;

namespace mx::ed3k {

class QuicConn;
class QuicEndpoint;

// The close codes of 4.1
enum CloseCode : int { CloseNormal = 0, CloseNoKey, CloseWrongPeer, CloseDenied, CloseProtocol, CloseBusy };

// The datagrams of one SSL object (a client connection, or the listener of one remote address)
struct QuicPath {
    QuicEndpoint *ep = nullptr;
    Endpoint remote;
    QByteArray obfId;                  // keys the datagrams
    Direction out = ToAcceptor;        // direction of what we send
    QList<QByteArray> inbox;           // QUIC datagrams not read yet
    qint64 inboxBytes = 0;
    QList<QByteArray> late;            // tests: datagrams held for the last SSL_handle_events of a pump
    int longSent[4] = {};              // long-header packets sent, by type (the third goes unsplit)
    qint64 lastIn = 0;
};

// One exchange: a bidirectional stream.
class QuicStream : public QObject {
    Q_OBJECT
public:
    ~QuicStream() override;
    QuicConn *conn() const { return m_conn; }
    bool ours() const { return m_ours; }
    void write(const QByteArray &b, bool finish = false);
    void finish() { write({}, true); }
    void leave();                                  // deliver what is written, read no more, then gone
    void reset();                                  // give up both directions, code 0
    qint64 pending() const { return m_out.size(); }  // bytes not yet taken by QUIC
    qint64 unacked() const;                        // bytes written and not yet acknowledged by the peer
    qint64 written() const { return m_written; }   // bytes written, all told
    qint64 acked() const { return m_written - unacked(); }   // the first so many bytes are acknowledged
    QByteArray readAll() { return read(m_in.size()); }
    QByteArray read(qint64 max);
    qint64 available() const { return m_in.size(); }
    qint64 id() const;                             // QUIC's stream number; 0 carries the Hello
    bool atEnd() const { return m_end; }           // the peer half-closed
    void pauseReading(bool on);                    // flow control then holds the peer back
signals:
    void readyRead();                              // new data, or the peer half-closed
    void drained();                                // everything written was taken
    void failed();                                 // reset, or the connection is gone
private:
    friend class QuicConn;
    QuicStream(QuicConn *c, SSL *s, bool ours);
    bool pump();                                   // true: it read, wrote, ended or failed
    void fail();
    QPointer<QuicConn> m_conn;
    SSL *m_ssl = nullptr;
    QByteArray m_out, m_in;
    qint64 m_written = 0;
    bool m_ours = false, m_finish = false, m_finished = false, m_end = false, m_dead = false, m_paused = false, m_leaving = false;
};

class QuicConn : public QObject {
    Q_OBJECT
public:
    ~QuicConn() override;
    Endpoint remote() const { return m_remote; }
    QByteArray peerId() const { return m_peerId; }        // known once ready
    QByteArray peerKey() const { return m_peerKey; }
    bool weDialled() const { return m_client; }
    bool isReady() const { return m_ready && !m_closed; }
    bool isClosed() const { return m_closed; }
    QuicStream *openStream();                             // null when not possible now
    void close(int code = CloseNormal);
    // an Error{MALFORMED} this node answered on the connection: more than 8 a minute close it with PROTOCOL (5,
    // spec 334c62b); true when this one closed it
    bool malformedAnswered();
    qint64 bytesIn() const { return m_bytesIn; }
    int streamCount() const;                              // open exchanges
    QString keyExchange() const;                          // the TLS group agreed on, "x25519"; empty before
signals:
    void ready();
    void newStream(mx::ed3k::QuicStream *s);
    void closed(int code, bool byPeer);                   // code -1: timeout, TLS failure
private:
    friend class QuicEndpoint;
    friend class QuicStream;
    QuicConn(QuicEndpoint *e, SSL *s, bool client);
    void pump();
    void pumpSoon();
    bool workLeft();                                      // something taken in that no stream acted on yet
    void done(int code, bool byPeer);
    void takePeerKey();
    QPointer<QuicEndpoint> m_ep;
    SSL *m_ssl = nullptr;
    std::shared_ptr<QuicPath> m_path;
    Endpoint m_remote;
    QByteArray m_expect, m_peerId, m_peerKey;             // m_expect: the (first 12 bytes of the) node ID dialled
    QList<QPointer<QuicStream>> m_streams;
    QTimer m_timer, m_giveUp;
    qint64 m_bytesIn = 0;
    QList<qint64> m_malformed;                             // when the last ones were answered (ms)
    bool m_client = false, m_ready = false, m_closed = false, m_pumping = false;
    int m_idleRounds = 0;                                 // pumps in a row that work was left for and none was done
};

class QuicEndpoint : public QObject {
    Q_OBJECT
public:
    QuicEndpoint(std::shared_ptr<Identity> id, const QString &network, QObject *parent = nullptr);
    ~QuicEndpoint() override;
    bool isUsable() const { return m_clientCtx && m_serverCtx; }
    void setSocket(QUdpSocket *s);                        // bound already; owned by the endpoint
    quint16 port() const;
    bool namedNetwork() const { return !m_netId.isEmpty(); }
    const Identity &identity() const { return *m_id; }

    // id: the peer's node ID, or its first 12 bytes. Never null; a failure shows as closed().
    QuicConn *dial(const QByteArray &id, const Endpoint &to, int timeoutMs = 10000);
    void sendProbe(const QByteArray &nodeId, const Endpoint &to, quint64 nonce);
    void blockHost(const Endpoint &e, qint64 ms);         // no new flows from there (4.6)
    // bytes on the wire: accounted by the owner (down, up)
    std::function<void(qint64, qint64)> traffic;
    static inline std::function<void(const QuicEndpoint *, const Endpoint &, qint64)> s_sentForTests;   // measurements
    std::function<void(const QByteArray &)> stray;        // a datagram that is not ed3k
    std::function<void(const Endpoint &)> unmasked;       // a datagram of ours arrived (step 1 or 2 of 4.5)
    int flows() const { return int(m_flows.size()); }
    // tests: every datagram for a ready connection reaches OpenSSL only in the last SSL_handle_events of a pump
    // (after the streams were read and written), the order that lost wakeups need. Only once the connections are
    // ready: before, the datagrams held are never handed on and no handshake completes
    void setLateForTests(bool on) { m_lateForTests = on; }
    void send(QuicPath *p, QByteArrayView quic);          // called by OpenSSL through the BIO
signals:
    void incoming(mx::ed3k::QuicConn *c);                 // handshake complete
    void probe(quint64 nonce, const mx::ed3k::Endpoint &from);
private:
    friend class QuicConn;
    struct Flow {                                         // everything that arrives from one address
        SSL *listener = nullptr;
        std::shared_ptr<QuicPath> path;
        QList<QPointer<QuicConn>> conns;
        qint64 born = 0;
    };
    void readSocket();
    void received(const Endpoint &from, const QByteArray &datagram);
    void deliver(QuicPath *p, const QByteArray &quic);
    void pumpFlow(const Endpoint &from);
    void writeWire(const QByteArray &d, const Endpoint &to);
    void housekeeping();
    SSL_CTX *makeCtx(bool server);
    BIO *makeBio(const std::shared_ptr<QuicPath> &p);

    std::shared_ptr<Identity> m_id;
    QByteArray m_netId, m_obfId;
    QUdpSocket *m_sock = nullptr;
    SSL_CTX *m_clientCtx = nullptr, *m_serverCtx = nullptr;
    QMultiHash<Endpoint, QPointer<QuicConn>> m_dialled;
    QHash<Endpoint, Flow> m_flows;
    Reassembler m_fragments;
    MsgIds m_msgIds;                                      // 4.4: no msg_id again towards one address within 3 s
    QHash<QByteArray, qint64> m_blocked;
    QElapsedTimer m_clock;
    QTimer m_house;
    bool m_lateForTests = false;
};

} // namespace mx::ed3k
