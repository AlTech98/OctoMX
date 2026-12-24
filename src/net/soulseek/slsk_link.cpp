// SPDX-License-Identifier: GPL-3.0-or-later
#include "slsk_link.h"
#include "mx/ui_text.h"

#include <QtCore/QPointer>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpSocket>

namespace mx::slsk {

namespace {
constexpr qint64 kInitLimit = 1024;
constexpr qint64 kReadAhead = 256 * 1024;
// The socket gets its data in portions: Windows takes a write of any size at once, and then nothing tells how
// much of it nobody reads
constexpr qint64 kPortion = 64 * 1024, kInSocket = 256 * 1024;
constexpr qint64 kLinger = 64 * 1024;   // more than this unsent is not waited for
}

PeerLink::PeerLink(QTcpSocket *sock, bool out, bool obfuscated, QObject *parent)
    : QObject(parent), m_sock(sock), m_out(out)
{
    m_sock->setParent(this);
    m_sock->setReadBufferSize(kReadAhead);
    m_frames.setObfuscated(obfuscated);
    m_last.start();
    m_whole.start();
    m_born.start();
    m_ip = m_sock->peerAddress().toIPv4Address();
    m_initTimer.setSingleShot(true);
    connect(&m_initTimer, &QTimer::timeout, this, [this] { fail(MX_TR("timed out")); });
    connect(m_sock, &QTcpSocket::readyRead, this, &PeerLink::onReadyRead);
    connect(m_sock, &QTcpSocket::bytesWritten, this, [this] {
        m_last.restart();   // somebody reads
        feed();
    });
    connect(m_sock, &QTcpSocket::disconnected, this, [this] {
        // the last message may still wait in the socket's buffer
        if (m_sock && m_ready && m_type != 'F') {
            const QPointer<PeerLink> self(this);
            while (self && !m_closed && m_sock && m_sock->bytesAvailable() > 0) onReadyRead();
            if (!self) return;
        }
        fail(MX_TR("connection closed"));
    });
    connect(m_sock, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError e) {
        if (e != QAbstractSocket::RemoteHostClosedError) fail(m_sock ? m_sock->errorString() : QString());
    });
}

PeerLink::~PeerLink()
{
    if (m_sock) m_sock->disconnect(this);
}

void PeerLink::sendInitOnConnect(const QByteArray &initFrame, const QString &user, char type, int timeoutMs)
{
    m_init = initFrame;
    m_user = user;
    m_type = type;
    connect(m_sock, &QTcpSocket::connected, this, [this] {
        m_initTimer.stop();
        m_ip = m_sock->peerAddress().toIPv4Address();
        m_sock->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        const QByteArray b = m_frames.obfuscated() ? obfuscate(m_init) : m_init;
        m_sock->write(b);
        emit traffic(true, b.size());
        // only 'P' connections stay obfuscated after the init message
        if (m_type != 'P') m_frames.setObfuscated(false);
        nowReady();
        m_last.restart();
        emit ready();
    });
    m_initTimer.start(timeoutMs);
}

void PeerLink::expectInit()
{
    m_waitInit = true;
    m_initTimer.start(10000);
}

void PeerLink::adopt(const QString &user, char type)
{
    m_user = user;
    m_type = type;
    if (type != 'P') m_frames.setObfuscated(false);
}

void PeerLink::send(quint32 code, const QByteArray &body)
{
    if (m_frames.obfuscated() || body.size() < kPortion) return sendRaw(frame32(code, body));
    Writer head;
    head.u32(quint32(body.size() + 4)).u32(code);
    sendRaw(head.d);
    sendRaw(body);   // not copied
}

void PeerLink::put(const QByteArray &bytes)
{
    m_queue << bytes;
    m_queued += bytes.size();
    feed();
}

void PeerLink::feed()
{
    while (m_sock && !m_queue.isEmpty() && m_sock->bytesToWrite() < kInSocket) {
        const QByteArray &b = m_queue.first();
        const qint64 n = qMin<qint64>(kPortion, b.size() - m_sentOfFirst);
        m_sock->write(b.constData() + m_sentOfFirst, n);
        m_sentOfFirst += n;
        m_queued -= n;
        if (m_sentOfFirst < b.size()) continue;
        m_queue.removeFirst();
        m_sentOfFirst = 0;
    }
}

void PeerLink::sendRaw(const QByteArray &bytes)
{
    if (!m_sock || m_closed) return;
    const QByteArray b = m_frames.obfuscated() ? obfuscate(bytes) : bytes;
    put(b);
    touch();
    emit traffic(true, b.size());
}

qint64 PeerLink::pendingBytes() const { return m_sock ? m_queued + m_sock->bytesToWrite() : 0; }

QTcpSocket *PeerLink::takeSocket(QByteArray *rest)
{
    QTcpSocket *s = m_sock;
    if (!s) return nullptr;
    if (rest) *rest = m_frames.takeRest();
    noteForMap(s);   // [maps-1]
    s->disconnect(this);
    s->setParent(nullptr);
    m_sock = nullptr;
    m_closed = true;
    m_initTimer.stop();
    emit closed(QString());   // the link is over, the connection is not
    deleteLater();
    return s;
}

void PeerLink::close()
{
    if (m_closed) return;
    if (!m_sock || m_sock->state() != QAbstractSocket::ConnectedState || pendingBytes() > kLinger) return drop();
    m_closed = true;
    m_initTimer.stop();
    if (m_sock) {
        m_sock->disconnect(this);
        for (; !m_queue.isEmpty(); m_queue.removeFirst()) {   // little, see above
            m_sock->write(m_queue.first().mid(m_sentOfFirst));
            m_sentOfFirst = 0;
        }
        m_queued = 0;
        m_sock->disconnectFromHost();   // what is written still goes out
        if (m_sock->state() != QAbstractSocket::UnconnectedState) {
            QTcpSocket *s = m_sock;
            m_sock = nullptr;
            s->setParent(nullptr);
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            QTimer::singleShot(15000, s, [s] { s->abort(); s->deleteLater(); });
        }
    }
    emit closed(QString());
    deleteLater();
}

void PeerLink::fail(const QString &why)
{
    if (m_closed) return;
    m_closed = true;
    m_initTimer.stop();
    if (m_sock) {
        m_sock->disconnect(this);
        m_sock->abort();
    }
    m_queue.clear();
    m_queued = 0;
    emit closed(why);
    deleteLater();
}

void PeerLink::onReadyRead()
{
    if (m_closed || !m_sock) return;
    if (m_type == 'F' && m_ready && m_frames.buffered() >= 64) {
        emit rawData();
        return;   // a file connection nobody took yet: the rest waits in the socket
    }
    const QByteArray d = m_sock->read(kReadAhead);
    if (d.isEmpty()) return;
    emit traffic(false, d.size());
    m_last.restart();
    m_frames.feed(d);
    parse();
}

void PeerLink::parse()
{
    const QPointer<PeerLink> self(this);
    if (m_waitInit) {
        QByteArray m;
        const FrameReader::Result r = m_frames.next(1, [](quint32) { return kInitLimit; }, &m);
        if (r == FrameReader::Bad) return fail(MX_TR("not a Soulseek connection"));
        if (r == FrameReader::More) return;
        m_waitInit = false;
        m_initTimer.stop();
        Reader rd(m);
        const quint8 code = rd.u8();
        if (code == 1) {
            const QString user = rd.str(256);
            const QByteArray type = rd.bytes(4);
            if (!rd.ok() || user.isEmpty() || type.size() != 1 || !QByteArrayView("PFD").contains(type.at(0)))
                return fail(MX_TR("bad init message"));
            adopt(user, type.at(0));
            nowReady();
            emit initReceived(m_user, m_type);
        } else if (code == 0) {
            const quint32 token = rd.u32();
            if (!rd.ok()) return fail(MX_TR("bad init message"));
            m_byToken = true;
            nowReady();
            emit pierceReceived(token);   // adopt() is called meanwhile, or the link is closed
        } else {
            return fail(MX_TR("bad init message"));
        }
        if (!self || m_closed) return;
    }
    if (!m_ready) return;
    if (m_type == 'F') {
        if (m_frames.buffered() > 0) emit rawData();
        return;
    }
    const int cb = m_type == 'D' ? 1 : 4;
    while (self && !m_closed) {
        QByteArray m;
        const FrameReader::Result r =
            m_frames.next(cb, [this](quint32 c) { return m_limit ? m_limit(c) : qint64(64 * 1024); }, &m);
        if (r == FrameReader::Bad) return fail(MX_TR("message refused (length)"));
        if (r == FrameReader::More) return;
        m_whole.restart();
        Reader rd(m);
        const quint32 code = cb == 1 ? rd.u8() : rd.u32();
        emit message(code, m.mid(cb));
    }
}

} // namespace mx::slsk
