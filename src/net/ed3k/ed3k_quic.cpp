// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_quic.h"

#include <QtCore/QDateTime>
#include <QtCore/QVarLengthArray>
#include <QtCore/QVariant>
#include <QtCore/QtEndian>
#include <QtNetwork/QUdpSocket>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/quic.h>
#include <openssl/ssl.h>
#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/time.h>
#endif
#include <cstring>

#include "ed3k_version.h"
#include "mx/net_policy.h"

namespace mx::ed3k {

namespace {

constexpr int kMaxFlows = 512;                 // remote addresses that dialled in and are still open
constexpr int kMaxInbox = 512 * 1024;          // datagrams waiting for one connection
constexpr int kStreamBuffer = 256 * 1024;      // bytes read from a stream before its reader takes them

struct BioState { std::shared_ptr<QuicPath> path; };

BIO_ADDR *toBioAddr(const Endpoint &e, BIO_ADDR *a)
{
    if (e.v4()) BIO_ADDR_rawmake(a, AF_INET, e.ip.constData(), 4, qToBigEndian(e.port));
    else if (e.v6()) BIO_ADDR_rawmake(a, AF_INET6, e.ip.constData(), 16, qToBigEndian(e.port));
    return a;
}

int bioRecv(BIO *b, BIO_MSG *msg, size_t stride, size_t num, uint64_t, size_t *done)
{
    auto *s = static_cast<BioState *>(BIO_get_data(b));
    *done = 0;
    while (s && *done < num && !s->path->inbox.isEmpty()) {
        auto *m = reinterpret_cast<BIO_MSG *>(reinterpret_cast<char *>(msg) + *done * stride);
        const QByteArray d = s->path->inbox.takeFirst();
        s->path->inboxBytes -= d.size();
        if (size_t(d.size()) > m->data_len) continue;        // cannot be a datagram QUIC would accept
        std::memcpy(m->data, d.constData(), size_t(d.size()));
        m->data_len = size_t(d.size());
        m->flags = 0;
        if (m->peer) toBioAddr(s->path->remote, m->peer);
        if (m->local) BIO_ADDR_clear(m->local);
        ++*done;
    }
    if (*done) return 1;
    ERR_raise(ERR_LIB_BIO, BIO_R_NON_FATAL);
    return 0;
}

long bioCtrl(BIO *, int cmd, long, void *)
{
    switch (cmd) {
    case BIO_CTRL_FLUSH: return 1;
    case BIO_CTRL_DGRAM_GET_EFFECTIVE_CAPS:
    case BIO_CTRL_DGRAM_GET_CAPS: return BIO_DGRAM_CAP_HANDLES_DST_ADDR | BIO_DGRAM_CAP_PROVIDES_SRC_ADDR;
    case BIO_CTRL_DGRAM_GET_MTU: return 1452;                // what fits a datagram we may receive
    default: return 0;
    }
}

int bioDestroy(BIO *b)
{
    delete static_cast<BioState *>(BIO_get_data(b));
    BIO_set_data(b, nullptr);
    return 1;
}

// a raw key proves itself by the handshake; it has to pass the strict checks of 10.7 there, or the handshake fails
// (bad_certificate, 4.1). Its ID is checked after
int checkPeerKey(X509_STORE_CTX *ctx, void *)
{
    EVP_PKEY *k = X509_STORE_CTX_get0_rpk(ctx);
    QByteArray key(32, 0);
    size_t n = 32;
    return k && EVP_PKEY_id(k) == EVP_PKEY_ED25519 && EVP_PKEY_get_raw_public_key(k, reinterpret_cast<uchar *>(key.data()), &n) == 1
           && n == 32 && strictPublicKey(key);
}

int chooseAlpn(SSL *, const unsigned char **out, unsigned char *outLen, const unsigned char *in, unsigned int inLen, void *)
{
    const size_t want = std::strlen(version::alpn);
    for (unsigned int i = 0; i < inLen && i + 1 + in[i] <= inLen; i += 1 + in[i]) {
        if (in[i] == want && std::memcmp(in + i + 1, version::alpn, want) == 0) {
            *out = in + i + 1;
            *outLen = in[i];
            return SSL_TLSEXT_ERR_OK;
        }
    }
    return SSL_TLSEXT_ERR_ALERT_FATAL;
}

} // namespace

int ed3kBioSend(BIO *b, BIO_MSG *msg, size_t stride, size_t num, uint64_t, size_t *done)
{
    auto *s = static_cast<BioState *>(BIO_get_data(b));
    for (*done = 0; *done < num; ++*done) {
        auto *m = reinterpret_cast<BIO_MSG *>(reinterpret_cast<char *>(msg) + *done * stride);
        if (s && s->path->ep)
            s->path->ep->send(s->path.get(), QByteArrayView(static_cast<const char *>(m->data), qsizetype(m->data_len)));
        m->flags = 0;
    }
    return 1;
}

namespace {
BIO_METHOD *bioMethod()
{
    static BIO_METHOD *m = [] {
        BIO_METHOD *x = BIO_meth_new(BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "ed3k datagrams");
        BIO_meth_set_sendmmsg(x, ed3kBioSend);
        BIO_meth_set_recvmmsg(x, bioRecv);
        BIO_meth_set_ctrl(x, bioCtrl);
        BIO_meth_set_destroy(x, bioDestroy);
        return x;
    }();
    return m;
}
} // namespace

// ---------------------------------------------------------------- a stream
QuicStream::QuicStream(QuicConn *c, SSL *s, bool ours) : QObject(c), m_conn(c), m_ssl(s), m_ours(ours)
{
    SSL_set_mode(s, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
}

QuicStream::~QuicStream() { SSL_free(m_ssl); }

void QuicStream::write(const QByteArray &b, bool fin)
{
    if (m_dead || m_finish) return;
    m_out += b;
    m_written += b.size();
    m_finish = fin;
    if (m_conn) m_conn->pumpSoon();
}

void QuicStream::leave()
{
    if (m_dead) return;
    m_leaving = true;
    m_in.clear();
    write({}, true);
    if (m_conn) m_conn->pumpSoon();
}

void QuicStream::reset()
{
    if (m_dead) return;
    m_dead = true;
    if (!m_finished) {
        SSL_STREAM_RESET_ARGS a{};
        SSL_stream_reset(m_ssl, &a, sizeof a);
    }
    if (m_conn) m_conn->pumpSoon();
    deleteLater();                                   // freeing it tells the peer to stop sending
}

void QuicStream::fail()
{
    if (m_dead) return;
    m_dead = true;
    deleteLater();
    emit failed();
}

qint64 QuicStream::unacked() const
{
    uint64_t n = 0;
    if (m_ssl && !m_dead) SSL_get_stream_write_buf_used(m_ssl, &n);
    return m_out.size() + qint64(n);
}

QByteArray QuicStream::read(qint64 max)
{
    const bool full = m_in.size() >= kStreamBuffer;
    QByteArray r;
    if (max >= m_in.size()) {
        r = std::move(m_in);
        m_in = {};
    } else if (max > 0) {
        r = m_in.left(max);
        m_in.remove(0, max);
    }
    if (full && m_in.size() < kStreamBuffer && m_conn) m_conn->pumpSoon();
    return r;
}

qint64 QuicStream::id() const { return qint64(SSL_get_stream_id(m_ssl)); }

void QuicStream::pauseReading(bool on)
{
    m_paused = on;
    if (!on && m_conn) m_conn->pumpSoon();
}

bool QuicStream::pump()
{
    const QPointer<QuicStream> self(this);
    bool wrote = false;
    while (!m_dead && !m_finished && (!m_out.isEmpty() || m_finish)) {
        size_t n = 0;
        ERR_clear_error();
        int ok = 0;
        if (m_out.isEmpty()) {
            ok = SSL_stream_conclude(m_ssl, 0);
            m_finished = true;
        } else {
            ok = SSL_write_ex2(m_ssl, m_out.constData(), size_t(m_out.size()), 0, &n);
            m_out.remove(0, qsizetype(n));
            wrote = wrote || n > 0;
        }
        if (!ok) {
            const int e = SSL_get_error(m_ssl, 0);
            if (e != SSL_ERROR_WANT_WRITE && e != SSL_ERROR_WANT_READ && !m_finished) {
                // the peer stopped reading: what it still sends is of no use either
                fail();
                return true;
            }
            break;
        }
    }
    if (m_leaving && !m_dead) {
        if (!m_finished) return wrote;
        m_dead = true;
        deleteLater();
        return true;
    }
    bool news = false;
    while (!m_dead && !m_end && !m_paused && m_in.size() < kStreamBuffer) {
        char buf[16384];
        size_t n = 0;
        ERR_clear_error();
        if (SSL_read_ex(m_ssl, buf, sizeof buf, &n)) {
            m_in.append(buf, qsizetype(n));
            news = true;
            continue;
        }
        const int e = SSL_get_error(m_ssl, 0);
        if (e == SSL_ERROR_ZERO_RETURN) {
            m_end = true;
            news = true;
        } else if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) {
            if (news) emit readyRead();              // what arrived before the reset still counts
            if (self) fail();
            return true;
        }
        break;
    }
    if (news) emit readyRead();
    if (self && !m_dead && wrote && m_out.isEmpty()) emit drained();
    if (self && !m_dead && m_finished && m_end && m_in.isEmpty()) {       // both directions are over
        m_dead = true;
        deleteLater();
    }
    return wrote || news;
}

// ---------------------------------------------------------------- a connection
QuicConn::QuicConn(QuicEndpoint *e, SSL *s, bool client) : QObject(e), m_ep(e), m_ssl(s), m_client(client)
{
    m_timer.setSingleShot(true);
    // [timers-615] coarse, as a QTimer is by default, said here: armed with OpenSSL's next deadline after every pump,
    // one per connection. Measured over the ed3k transfer tests: about 3 % of the deadlines are 20 ms or less, a third
    // are the 25 ms ACK delay; a floor of 21 ms changed no transfer time there, but no test loses packets
    m_timer.setTimerType(Qt::CoarseTimer);
    m_giveUp.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &QuicConn::pump);
    connect(&m_giveUp, &QTimer::timeout, this, [this] { if (!m_ready) done(-1, false); });
}

QuicConn::~QuicConn()
{
    for (const auto &s : std::as_const(m_streams)) delete s.data();
    SSL_free(m_ssl);
}

QuicStream *QuicConn::openStream()
{
    if (!isReady()) return nullptr;
    ERR_clear_error();
    SSL *s = SSL_new_stream(m_ssl, SSL_STREAM_FLAG_NO_BLOCK);
    if (!s) return nullptr;
    auto *q = new QuicStream(this, s, true);
    m_streams << q;
    return q;
}

int QuicConn::streamCount() const
{
    int n = 0;
    for (const auto &s : m_streams)
        if (s && !s->m_dead && !(s->m_finished && s->m_end)) ++n;
    return n;
}

QString QuicConn::keyExchange() const
{
    if (!m_ssl || !m_ready) return {};
    const char *n = SSL_group_to_name(m_ssl, SSL_get_negotiated_group(m_ssl));
    return n ? QString::fromLatin1(n).toLower() : QString();
}

void QuicConn::close(int code)
{
    if (m_closed) return;
    SSL_SHUTDOWN_EX_ARGS a{};
    a.quic_error_code = quint64(code);
    ERR_clear_error();
    SSL_shutdown_ex(m_ssl, SSL_SHUTDOWN_FLAG_RAPID | SSL_SHUTDOWN_FLAG_NO_STREAM_FLUSH | SSL_SHUTDOWN_FLAG_NO_BLOCK, &a, sizeof a);
    SSL_handle_events(m_ssl);
    done(code, false);
}

void QuicConn::done(int code, bool byPeer)
{
    if (m_closed) return;
    m_closed = true;
    m_timer.stop();
    m_giveUp.stop();
    const QPointer<QuicConn> self(this);
    const auto streams = m_streams;
    for (const auto &s : streams) {
        if (s) s->fail();
        if (!self) return;
    }
    emit closed(code, byPeer);
    if (self) deleteLater();
}

bool QuicConn::malformedAnswered()
{
    const qint64 t = QDateTime::currentMSecsSinceEpoch();
    m_malformed.removeIf([t](qint64 at) { return t - at >= 60000; });
    m_malformed << t;
    if (m_malformed.size() <= 8 || m_closed) return false;
    // after this turn of the event loop, so the Error that counted is written first
    QTimer::singleShot(0, this, [this] { close(CloseProtocol); });
    return true;
}

void QuicConn::takePeerKey()
{
    EVP_PKEY *k = SSL_get0_peer_rpk(m_ssl);
    size_t n = 32;
    m_peerKey.resize(32);
    if (!k || EVP_PKEY_id(k) != EVP_PKEY_ED25519
        || EVP_PKEY_get_raw_public_key(k, reinterpret_cast<uchar *>(m_peerKey.data()), &n) != 1 || n != 32
        || !strictPublicKey(m_peerKey)) {
        m_peerKey.clear();
        return;
    }
    m_peerId = nodeIdOf(m_peerKey);
}

void QuicConn::pumpSoon()
{
    if (!m_closed) m_timer.start(0);
}

void QuicConn::pump()
{
    if (m_closed || m_pumping) return;
    const QPointer<QuicConn> self(this);
    m_pumping = true;
    ERR_clear_error();
    if (!m_ready) {
        const int r = SSL_do_handshake(m_ssl);
        if (r != 1) {
            const int e = SSL_get_error(m_ssl, r);
            if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) {
                m_pumping = false;
                done(-1, false);
                return;
            }
        } else {
            m_ready = true;
            m_giveUp.stop();
            takePeerKey();
            m_pumping = false;
            if (m_peerId.isEmpty()) {
                close(CloseNoKey);
                return;
            }
            if (!m_expect.isEmpty() && !m_peerId.startsWith(m_expect)) {
                close(CloseWrongPeer);
                return;
            }
            emit ready();
            if (!self || m_closed) return;
            m_pumping = true;
        }
    }
    // not ready: SSL_do_handshake above handled the events last, and saw what they completed (fifth fix round, second pass: a
    // call after it could take in the end of the handshake with no pump to follow)
    bool progress = false;
    if (m_ready) {
        SSL_handle_events(m_ssl);
        while (SSL *s = SSL_accept_stream(m_ssl, SSL_ACCEPT_STREAM_NO_BLOCK)) {
            progress = true;
            auto *q = new QuicStream(this, s, false);
            m_streams << q;
            emit newStream(q);
            if (!self || m_closed) return;
        }
        ERR_clear_error();
        for (int i = 0; i < m_streams.size(); ++i) {
            if (const QPointer<QuicStream> s = m_streams[i]; s && !s->m_dead) progress = s->pump() || progress;
            if (!self || m_closed) return;
        }
        m_streams.removeIf([](const QPointer<QuicStream> &s) { return s.isNull(); });
        if (m_path && !m_path->late.isEmpty()) m_path->inbox += std::exchange(m_path->late, {});   // tests
        SSL_handle_events(m_ssl);                     // what the streams wrote goes out now
    }
    m_pumping = false;
    SSL_CONN_CLOSE_INFO info{};
    if (SSL_get_conn_close_info(m_ssl, &info, sizeof info)) {
        const bool app = !(info.flags & SSL_CONN_CLOSE_FLAG_TRANSPORT);
        done(app ? int(qMin<quint64>(info.error_code, 1000)) : -1, !(info.flags & SSL_CONN_CLOSE_FLAG_LOCAL));
        return;
    }
    // fifth fix round, T: every SSL_handle_events can take in datagrams, the last one of a pump too, after the
    // streams were read and written. What it took in (data, an end, a new stream, room to write) waits for no
    // deadline of OpenSSL's, which may be half the idle timeout away: the next pump comes at once. A pump that found
    // work left and did none three times in a row falls back to a short timer, so nothing spins. Third audit (minor):
    // that timer doubles each further round without progress, 20 ms up to 1 s, so work that is never acted on costs
    // one pump a second, not fifty
    if (workLeft()) {
        m_idleRounds = progress ? 0 : m_idleRounds + 1;
        if (m_idleRounds <= 3) return pumpSoon();
        if (!m_timer.isActive()) m_timer.start(int(qMin<qint64>(1000, qint64(20) << qMin(m_idleRounds - 4, 6))));
        return;
    }
    m_idleRounds = 0;
    timeval tv{};
    int never = 0;
    if (SSL_get_event_timeout(m_ssl, &tv, &never) && !never) {
        const qint64 ms = qint64(tv.tv_sec) * 1000 + qint64(tv.tv_usec + 999) / 1000;
        if (!m_timer.isActive()) m_timer.start(int(qBound(qint64(1), ms, qint64(60000))));
    }
}

bool QuicConn::workLeft()
{
    if (!m_ready || m_closed) return false;
    if (SSL_get_accept_stream_queue_len(m_ssl) > 0) return true;
    QVarLengthArray<SSL_POLL_ITEM, 16> items;
    for (const auto &s : std::as_const(m_streams)) {
        if (!s || s->m_dead) continue;
        uint64_t ev = 0;
        if (!s->m_end && !s->m_paused && !s->m_leaving && s->m_in.size() < kStreamBuffer) ev |= SSL_POLL_EVENT_R | SSL_POLL_EVENT_ER;
        if (!s->m_finished && (!s->m_out.isEmpty() || s->m_finish)) ev |= SSL_POLL_EVENT_W | SSL_POLL_EVENT_EW;
        if (!ev) continue;
        SSL_POLL_ITEM it{};
        it.desc = SSL_as_poll_descriptor(s->m_ssl);
        it.events = ev;
        items.append(it);
    }
    if (items.isEmpty()) return false;
    timeval zero{};
    size_t n = 0;
    ERR_clear_error();
    const int ok = SSL_poll(items.data(), size_t(items.size()), sizeof(SSL_POLL_ITEM), &zero, SSL_POLL_FLAG_NO_HANDLE_EVENTS, &n);
    ERR_clear_error();
    return ok && n > 0;
}

// ---------------------------------------------------------------- the endpoint
QuicEndpoint::QuicEndpoint(std::shared_ptr<Identity> id, const QString &network, QObject *parent)
    : QObject(parent), m_id(std::move(id)), m_netId(netIdOf(network)), m_obfId(obfIdOf(m_id->nodeId()))
{
    m_clock.start();
    m_clientCtx = makeCtx(false);
    m_serverCtx = makeCtx(true);
    connect(&m_house, &QTimer::timeout, this, &QuicEndpoint::housekeeping);
    m_house.start(5000);
}

QuicEndpoint::~QuicEndpoint()
{
    const auto conns = findChildren<QuicConn *>(Qt::FindDirectChildrenOnly);
    for (QuicConn *c : conns) {
        c->blockSignals(true);
        c->close(CloseNormal);
        delete c;
    }
    for (const Flow &f : std::as_const(m_flows)) SSL_free(f.listener);
    SSL_CTX_free(m_clientCtx);
    SSL_CTX_free(m_serverCtx);
}

SSL_CTX *QuicEndpoint::makeCtx(bool server)
{
    SSL_CTX *c = SSL_CTX_new(server ? OSSL_QUIC_server_method() : OSSL_QUIC_client_method());
    if (!c) return nullptr;
    static const unsigned char rpk[] = {TLSEXT_cert_type_rpk};
    if (!SSL_CTX_set1_server_cert_type(c, rpk, 1) || !SSL_CTX_set1_client_cert_type(c, rpk, 1)
        || SSL_CTX_use_PrivateKey(c, m_id->pkey()) != 1 || !SSL_CTX_set1_sigalgs_list(c, "ed25519")
        // X25519 alone, as version 1 says (4.1): OpenSSL 3.5 would also offer X25519MLKEM768, 1.2 KB more in every
        // ClientHello (two Initial datagrams) and a handshake unlike other clients' (docs/hybrid-key-exchange.md)
        || !SSL_CTX_set1_groups_list(c, "X25519")) {
        SSL_CTX_free(c);
        return nullptr;
    }
    SSL_CTX_set_verify(c, SSL_VERIFY_PEER | (server ? SSL_VERIFY_FAIL_IF_NO_PEER_CERT : 0), nullptr);
    SSL_CTX_set_cert_verify_callback(c, checkPeerKey, nullptr);
    SSL_CTX_set_session_cache_mode(c, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_num_tickets(c, 0);                    // no resumption: it would carry no key (4.1)
    if (server) SSL_CTX_set_alpn_select_cb(c, chooseAlpn, nullptr);
    return c;
}

BIO *QuicEndpoint::makeBio(const std::shared_ptr<QuicPath> &p)
{
    BIO *b = BIO_new(bioMethod());
    BIO_set_data(b, new BioState{p});
    BIO_set_init(b, 1);
    return b;
}

void QuicEndpoint::setSocket(QUdpSocket *s)
{
    m_sock = s;
    s->setParent(this);
    s->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 2 * 1024 * 1024);
    s->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 1024 * 1024);
    connect(s, &QUdpSocket::readyRead, this, &QuicEndpoint::readSocket);
}

quint16 QuicEndpoint::port() const { return m_sock ? m_sock->localPort() : 0; }

QuicConn *QuicEndpoint::dial(const QByteArray &id, const Endpoint &to, int timeoutMs)
{
    SSL *s = m_clientCtx ? SSL_new(m_clientCtx) : nullptr;
    auto *c = new QuicConn(this, s, true);
    c->m_remote = to;
    c->m_expect = id;
    if (!s || !m_sock || !to.isValid() || id.size() < 12) {
        QTimer::singleShot(0, c, [c] { c->done(-1, false); });
        return c;
    }
    c->m_path = std::make_shared<QuicPath>();
    c->m_path->ep = this;
    c->m_path->remote = to;
    c->m_path->obfId = obfIdOf(id);
    c->m_path->out = ToAcceptor;
    BIO *b = makeBio(c->m_path);
    SSL_set_bio(s, b, b);
    BIO_ADDR *a = toBioAddr(to, BIO_ADDR_new());
    SSL_set1_initial_peer_addr(s, a);
    BIO_ADDR_free(a);
    SSL_set_blocking_mode(s, 0);
    unsigned char alpn[16];
    alpn[0] = uchar(std::strlen(version::alpn));
    std::memcpy(alpn + 1, version::alpn, alpn[0]);
    SSL_set_alpn_protos(s, alpn, alpn[0] + 1u);
    SSL_set_default_stream_mode(s, SSL_DEFAULT_STREAM_MODE_NONE);
    SSL_set_incoming_stream_policy(s, SSL_INCOMING_STREAM_POLICY_ACCEPT, 0);
    SSL_set_feature_request_uint(s, SSL_VALUE_QUIC_IDLE_TIMEOUT, 30000);
    m_dialled.insert(to, c);
    c->m_giveUp.start(timeoutMs);
    c->pumpSoon();
    return c;
}

void QuicEndpoint::sendProbe(const QByteArray &nodeId, const Endpoint &to, quint64 nonce)
{
    QByteArray n(8, 0);
    qToBigEndian(nonce, n.data());
    writeWire(maskDatagram(m_netId, obfIdOf(nodeId), ToAcceptor, DgramKind::Probe, n), to);
}

void QuicEndpoint::blockHost(const Endpoint &e, qint64 ms)
{
    m_blocked.insert(groupKey(e, Group::Host), m_clock.elapsed() + ms);
}

void QuicEndpoint::writeWire(const QByteArray &d, const Endpoint &to)
{
    if (!m_sock || !to.isValid()) return;
    if (netpolicy::loopbackOnly() && !to.address().isLoopback()) return;   // [ed3k-12] tests: nothing leaves this computer
    const qint64 n = m_sock->writeDatagram(d, to.address(), to.port);
    if (n > 0 && traffic) traffic(0, n);
    if (n > 0 && s_sentForTests) s_sentForTests(this, to, n);
}

void QuicEndpoint::send(QuicPath *p, QByteArrayView q)
{
    if (q.isEmpty()) return;
    if (!(quint8(q[0]) & 0x80)) {
        writeWire(maskDatagram(m_netId, p->obfId, p->out, DgramKind::Data, q), p->remote);
        return;
    }
    const int type = quint8(q[0]) >> 4 & 3;
    const bool split = p->longSent[type]++ < 2;       // an unanswered handshake goes unsplit from the third on
    const int id = split ? m_msgIds.pick(p->remote.wire(), m_clock.elapsed()) : -1;
    for (const QByteArray &d : maskHandshake(m_netId, p->obfId, p->out, q, id >= 0, id)) writeWire(d, p->remote);
}

void QuicEndpoint::readSocket()
{
    const QPointer<QuicEndpoint> self(this);
    for (int i = 0; m_sock->hasPendingDatagrams(); ++i) {
        QByteArray d(65536, Qt::Uninitialized);
        QHostAddress from;
        quint16 port = 0;
        if (i >= 64) {                                // let the rest of the program run in between
            QTimer::singleShot(0, this, &QuicEndpoint::readSocket);
            return;
        }
        const qint64 n = m_sock->readDatagram(d.data(), d.size(), &from, &port);
        if (n < 0) continue;                          // an ICMP error of an earlier datagram
        d.resize(n);
        if (traffic) traffic(n, 0);
        received(Endpoint::from(from, port), d);
        if (!self) return;
    }
}

void QuicEndpoint::deliver(QuicPath *p, const QByteArray &quic)
{
    p->lastIn = m_clock.elapsed();
    if (p->inboxBytes + quic.size() > kMaxInbox) return;       // QUIC resends what is dropped here
    (m_lateForTests ? p->late : p->inbox) << quic;
    p->inboxBytes += quic.size();
}

void QuicEndpoint::received(const Endpoint &from, const QByteArray &datagram)
{
    if (!from.isValid() || !from.v4()) return;                // IPv4 only until IPv6 is done as 8 and 9 say
    Dgram d;
    // 1. a connection we dialled
    const auto conns = m_dialled.values(from);
    for (const QPointer<QuicConn> &c : conns) {
        if (!c || c->m_closed || !unmaskDatagram(m_netId, c->m_path->obfId, FromAcceptor, datagram, &d)) continue;
        if (unmasked) unmasked(from);
        if (d.kind == DgramKind::Probe) break;
        QByteArray quic = d.body;
        if (d.kind == DgramKind::Fragment) quic = m_fragments.add(from, c->m_path->obfId + char(FromAcceptor), d.body, m_clock.elapsed());
        const bool longHeader = !quic.isEmpty() && (quint8(quic[0]) & 0x80);
        if (quic.isEmpty() || longHeader != (d.kind != DgramKind::Data)) return;
        c->m_bytesIn += quic.size();
        deliver(c->m_path.get(), quic);
        c->pumpSoon();
        return;
    }
    // 2. something for our own node ID
    if (!unmaskDatagram(m_netId, m_obfId, ToAcceptor, datagram, &d)) {
        if (stray) stray(datagram);
        return;
    }
    if (unmasked) unmasked(from);
    if (d.kind == DgramKind::Probe) {
        if (d.body.size() == 8) emit probe(qFromBigEndian<quint64>(d.body.constData()), from);
        return;
    }
    QByteArray quic = d.body;
    if (d.kind == DgramKind::Fragment) quic = m_fragments.add(from, m_obfId + char(ToAcceptor), d.body, m_clock.elapsed());
    if (quic.isEmpty()) return;
    const bool longHeader = quint8(quic[0]) & 0x80;
    if (longHeader != (d.kind != DgramKind::Data)) return;
    auto f = m_flows.find(from);
    if (f == m_flows.end()) {
        // a new flow starts with an Initial of QUIC version 1, padded to 1,200 bytes
        const bool initial = longHeader && quic.size() >= 1200 && (quint8(quic[0]) & 0x30) == 0
                             && quic.mid(1, 4) == QByteArray::fromHex("00000001");
        if (!initial || !m_serverCtx || m_flows.size() >= kMaxFlows) return;
        if (m_blocked.value(groupKey(from, Group::Host), 0) > m_clock.elapsed()) return;
        Flow n;
        n.born = m_clock.elapsed();
        n.path = std::make_shared<QuicPath>();
        n.path->ep = this;
        n.path->remote = from;
        n.path->obfId = m_obfId;
        n.path->out = FromAcceptor;
        n.listener = SSL_new_listener(m_serverCtx, 0);          // validates the address with a Retry
        if (!n.listener) return;
        BIO *b = makeBio(n.path);
        SSL_set_bio(n.listener, b, b);
        SSL_set_blocking_mode(n.listener, 0);
        if (SSL_listen(n.listener) != 1) {
            SSL_free(n.listener);
            return;
        }
        f = m_flows.insert(from, n);
    }
    deliver(f->path.get(), quic);
    for (const auto &c : std::as_const(f->conns))
        if (c) c->m_bytesIn += quic.size();
    pumpFlow(from);
}

void QuicEndpoint::pumpFlow(const Endpoint &from)
{
    auto f = m_flows.find(from);
    if (f == m_flows.end()) return;
    ERR_clear_error();
    SSL_handle_events(f->listener);
    while (SSL *s = SSL_accept_connection(f->listener, SSL_ACCEPT_CONNECTION_NO_BLOCK)) {
        auto *c = new QuicConn(this, s, false);
        c->m_remote = from;
        c->m_path = f->path;
        SSL_set_blocking_mode(s, 0);
        SSL_set_default_stream_mode(s, SSL_DEFAULT_STREAM_MODE_NONE);
        SSL_set_incoming_stream_policy(s, SSL_INCOMING_STREAM_POLICY_ACCEPT, 0);
        c->m_giveUp.start(10000);
        connect(c, &QuicConn::ready, this, [this, c] { emit incoming(c); });
        f->conns << c;
    }
    ERR_clear_error();
    f->conns.removeIf([](const QPointer<QuicConn> &c) { return c.isNull() || c->m_closed; });
    for (const auto &c : std::as_const(f->conns)) c->pumpSoon();
}

void QuicEndpoint::housekeeping()
{
    const qint64 now = m_clock.elapsed();
    for (auto it = m_dialled.begin(); it != m_dialled.end();)
        it = it.value().isNull() || it.value()->m_closed ? m_dialled.erase(it) : std::next(it);
    for (auto it = m_flows.begin(); it != m_flows.end();) {
        it->conns.removeIf([](const QPointer<QuicConn> &c) { return c.isNull(); });
        if (it->conns.isEmpty() && now - qMax(it->born, it->path->lastIn) > 10000) {
            SSL_free(it->listener);
            it = m_flows.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_blocked.begin(); it != m_blocked.end();) it = it.value() <= now ? m_blocked.erase(it) : std::next(it);
}

} // namespace mx::ed3k
