// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] A SAM bridge for tests: sessions made here reach each other as if I2P lay between them, and
// "http://<tracker>" is an open BitTorrent tracker inside it. Nothing leaves this computer.
// [i2p-3] It runs in a thread of its own, like the router in a process of its own: a test that blocks its own thread
// (a plugin shutting down waits for its BitTorrent session, which waits for the bridge) does not stop the bridge
// from answering. On macOS the bridge waited for the blocked test thread, and the test for the bridge, until the
// test function timed out.
#pragma once

#include <atomic>
#include <functional>
#include <utility>

#include <QtCore/QCryptographicHash>
#include <QtCore/QHash>
#include <QtCore/QMap>
#include <QtCore/QPointer>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSemaphore>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

namespace i2ptest {

inline QByteArray newDestination()
{
    QByteArray d(384, Qt::Uninitialized);
    for (char &c : d) c = char(QRandomGenerator::global()->generate());
    return (d + QByteArray("\x05\x00\x04\x00\x07\x00\x00", 7)).toBase64().replace('+', '-').replace('/', '~');
}
inline QByteArray rawDestination(QByteArray b64) { return QByteArray::fromBase64(b64.replace('-', '+').replace('~', '/')); }
inline QByteArray hashOf(const QByteArray &b64) { return QCryptographicHash::hash(rawDestination(b64), QCryptographicHash::Sha256); }
inline QByteArray b32Of(const QByteArray &b64)
{
    static const char abc[] = "abcdefghijklmnopqrstuvwxyz234567";
    const QByteArray h = hashOf(b64);
    QByteArray out;
    quint32 acc = 0;
    int bits = 0;
    for (const char c : h) {
        acc = (acc << 8) | quint8(c);
        for (bits += 8; bits >= 5; bits -= 5) out += abc[(acc >> (bits - 5)) & 31];
    }
    if (bits) out += abc[(acc << (5 - bits)) & 31];
    return out + ".b32.i2p";
}

class FakeSamCore : public QObject {
public:
    FakeSamCore()
    {
        m_server.listen(QHostAddress::LocalHost);
        QObject::connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = m_server.nextPendingConnection()) {
                s->setParent(this);
                QObject::connect(s, &QTcpSocket::readyRead, this, [this, s] { onData(s); });
                QObject::connect(s, &QTcpSocket::disconnected, this, [this, s] { onGone(s); });
            }
        });
    }
    ~FakeSamCore() override
    {
        for (QTcpSocket *s : findChildren<QTcpSocket *>()) s->disconnect(this);
    }
    quint16 port() const { return m_server.serverPort(); }
    QString address() const { return QStringLiteral("127.0.0.1:%1").arg(port()); }
    QString tracker() const { return QStringLiteral("http://%1/a").arg(QString::fromLatin1(b32Of(m_tracker))); }
    // [iss-1] the router's address book: a human-readable name of the tracker ("opentracker.test.i2p")
    QString namedTracker(const QString &name)
    {
        m_names.insert(name.toLatin1(), m_tracker);
        return QStringLiteral("http://%1/a").arg(name);
    }

    QStringList lookups, connects;       // names asked for, destinations connected to (b32)
    // [iss-1] seen in the streams between two sessions: extension handshakes that offer i2p_pex, and i2p_pex messages
    // with peers in "added" (32-byte hashes of destinations)
    int pexOffers = 0, pexAdded = 0, extHandshakes = 0;   // extHandshakes: those that offer ut_metadata (every one)
    int pexMessages = 0;                 // i2p_pex messages, also those with no peer
    QList<QUrl> announces;               // what reached the tracker
    QHash<QByteArray, QSet<QByteArray>> swarm;   // info-hash -> destination hashes
    QList<QByteArray> creates;           // [iss-10] every SESSION CREATE line, in order (the tunnel options)
    QList<QByteArray> sessions() const { return m_sessions.keys(); }
    QByteArray destinationOf(const QByteArray &session) const { return m_sessions.value(session).dest; }
    int sessionCount() const { return int(m_sessions.size()); }
    void dropAll() { for (QTcpSocket *s : findChildren<QTcpSocket *>()) s->abort(); }
    int interval = 60;                   // [i2p-615] what the tracker tells (seconds until the next announce)
    // [rev-i2p-615] review rows: STREAM ACCEPT lines seen; a bridge that refuses every STREAM ACCEPT (I2P_ERROR, then
    // closes, as i2pd's SendMessageReply(..., true)); the acceptors of a closed session end only this many ms later
    int acceptLines = 0;
    bool refuseAccept = false;
    int lateAcceptorEndMs = 0;
    // [rev-i2p-615 r2] STREAM ACCEPT answered INVALID_ID; SESSION CREATE refused; every other STREAM ACCEPT gets a "peer"
    // that is gone at once, the ones between are refused
    bool refuseInvalidId = false, refuseSession = false, ghostThenRefuse = false;
    bool m_ghostNext = true;
    // [i2p-616] STREAM CONNECT to a session is held (no answer) until releaseConnects(): two that wait then are paired
    // at the same moment, as two peers that dial each other at once
    bool holdConnects = false;
    bool listSelf = false;   // [i2p-616] the tracker names the one who asks too (it dials itself)
    QList<QPair<QPointer<QTcpSocket>, QByteArray>> heldConnects;
    void releaseConnects()
    {
        holdConnects = false;
        const auto held = std::exchange(heldConnects, {});
        for (const auto &h : held)
            if (h.first) command(h.first, h.second);
    }
    // [i2p-615] the connections waiting in STREAM ACCEPT on a session
    int accepting(const QByteArray &session) const
    {
        int n = 0;
        for (const QPointer<QTcpSocket> &a : m_sessions.value(session).accepting) n += a && a->state() == QAbstractSocket::ConnectedState;
        return n;
    }

private:
    struct Session { QByteArray dest; QPointer<QTcpSocket> control; QList<QPointer<QTcpSocket>> accepting; QList<QPointer<QTcpSocket>> waiting; };
    QHash<QByteArray, Session> m_sessions;
    QHash<QTcpSocket *, QPointer<QTcpSocket>> m_pipe;
    QHash<QTcpSocket *, QByteArray> m_http;
    QHash<QByteArray, QByteArray> m_names;   // [iss-1] address book: name -> destination
    QHash<QTcpSocket *, QByteArray> m_tail;   // [iss-1] the end of what went through, for sniff()
    void sniff(QTcpSocket *s, const QByteArray &data)
    {
        QByteArray &tail = m_tail[s];
        const QByteArray d = tail + data;
        const int old = int(tail.size());
        // each occurrence that ends in the new bytes counts once
        auto each = [&](const QByteArray &what, const std::function<void(int)> &at) {
            for (int i = d.indexOf(what); i >= 0; i = d.indexOf(what, i + 1))
                if (i + what.size() > old) at(i + int(what.size()));
        };
        each("7:i2p_pexi", [&](int) { ++pexOffers; });
        each("11:ut_metadatai", [&](int) { ++extHandshakes; });
        each("5:added", [&](int end) {
            const int colon = d.indexOf(':', end);
            bool ok = false;
            const int n = colon > end ? d.mid(end, colon - end).toInt(&ok) : 0;
            if (ok && n % 32 == 0) ++pexMessages;
            if (ok && n > 0 && n % 32 == 0) ++pexAdded;
            if (qEnvironmentVariableIsSet("MX_SAM_LOG")) qInfo() << "SAM i2p_pex added" << n << "bytes";
        });
        tail = d.right(64);
    }
    QSet<QTcpSocket *> m_held;           // connected, the other side does not accept yet
    QByteArray m_tracker = newDestination();
    QTcpServer m_server;

    static QByteArray field(const QByteArray &line, const QByteArray &name)
    {
        for (const QByteArray &w : line.split(' '))
            if (w.startsWith(name + '=')) return w.mid(name.size() + 1);
        return {};
    }
    QByteArray resolve(const QByteArray &name) const
    {
        if (name.endsWith(".b32.i2p")) {
            if (b32Of(m_tracker) == name) return m_tracker;
            for (const Session &s : m_sessions)
                if (b32Of(s.dest) == name) return s.dest;
            return {};
        }
        if (name.endsWith(".i2p")) return m_names.value(name);   // [iss-1] the address book
        return rawDestination(name).size() >= 387 ? name : QByteArray();
    }
    void pair(QTcpSocket *from, const QByteArray &fromDest, QTcpSocket *to)
    {
        m_held.remove(from);
        to->write(fromDest + (to->property("ports").toBool() ? " FROM_PORT=0 TO_PORT=0\n" : "\n"));   // since SAM 3.2
        m_pipe.insert(from, to);
        m_pipe.insert(to, from);
        const QByteArray early = from->readAll();
        if (!early.isEmpty()) {
            sniff(from, early);
            to->write(early);
        }
    }
    void onGone(QTcpSocket *s)
    {
        if (QTcpSocket *o = m_pipe.take(s)) {
            m_pipe.remove(o);
            o->disconnectFromHost();
        }
        for (auto it = m_sessions.begin(); it != m_sessions.end();) {
            if (it->control != s) { ++it; continue; }
            // [i2p-615] as i2pd: the session's acceptors and the streams that wait for them end with it
            for (const QList<QPointer<QTcpSocket>> &l : {it->accepting, it->waiting})
                for (const QPointer<QTcpSocket> &o : l) {
                    if (!o) continue;
                    if (lateAcceptorEndMs > 0) QTimer::singleShot(lateAcceptorEndMs, this, [o] { if (o) o->disconnectFromHost(); });
                    else o->disconnectFromHost();
                }
            it = m_sessions.erase(it);
        }
        m_http.remove(s);
        m_held.remove(s);
        m_tail.remove(s);
        s->deleteLater();
    }
    void onData(QTcpSocket *s)
    {
        if (QTcpSocket *o = m_pipe.value(s)) {
            const QByteArray data = s->readAll();
            sniff(s, data);
            o->write(data);
            return;
        }
        if (m_http.contains(s)) { http(s); return; }
        while (!m_held.contains(s) && s->canReadLine()) {
            command(s, s->readLine().trimmed());
            if (m_pipe.contains(s) || m_http.contains(s)) { onData(s); return; }
        }
    }
    void command(QTcpSocket *s, const QByteArray &line)
    {
        if (qEnvironmentVariableIsSet("MX_SAM_LOG")) qInfo() << "SAM" << s->peerPort() << line.left(90);
        if (line.startsWith("HELLO")) {
            const QByteArray v = field(line, "MAX") == "3.1" ? "3.1" : "3.3";
            s->setProperty("ports", v != "3.1");
            s->write("HELLO REPLY RESULT=OK VERSION=" + v + "\n");
        } else if (line.startsWith("DEST GENERATE")) {
            const QByteArray d = newDestination();
            s->write("DEST REPLY PUB=" + d + " PRIV=" + d + "\n");
        } else if (line.startsWith("SESSION CREATE") && refuseSession) {
            creates << line.trimmed();
            s->write("SESSION STATUS RESULT=I2P_ERROR MESSAGE=\"refused\"\n");
        } else if (line.startsWith("SESSION CREATE")) {
            creates << line.trimmed();
            const QByteArray id = field(line, "ID");
            QByteArray d = field(line, "DESTINATION");
            if (d == "TRANSIENT") d = newDestination();
            Session n;
            n.dest = d;
            n.control = s;
            m_sessions.insert(id, n);
            s->write("SESSION STATUS RESULT=OK DESTINATION=" + d + "\n");
        } else if (line.startsWith("NAMING LOOKUP")) {
            const QByteArray name = field(line, "NAME");
            QByteArray v;
            if (name == "ME") {
                for (const Session &n : std::as_const(m_sessions)) if (n.control == s) v = n.dest;
            } else {
                lookups << QString::fromLatin1(name);
                v = resolve(name);
            }
            s->write(v.isEmpty() ? "NAMING REPLY RESULT=KEY_NOT_FOUND NAME=" + name + "\n" : "NAMING REPLY RESULT=OK NAME=" + name + " VALUE=" + v + "\n");
        } else if (line.startsWith("STREAM ACCEPT")) {
            ++acceptLines;
            if (refuseAccept) { s->write("STREAM STATUS RESULT=I2P_ERROR MESSAGE=\"refused\"\n"); s->disconnectFromHost(); return; }
            if (refuseInvalidId) { s->write("STREAM STATUS RESULT=INVALID_ID\n"); s->disconnectFromHost(); return; }
            if (ghostThenRefuse) {
                m_ghostNext = !m_ghostNext;
                if (m_ghostNext) { s->write("STREAM STATUS RESULT=I2P_ERROR MESSAGE=\"refused\"\n"); s->disconnectFromHost(); return; }
                s->write("STREAM STATUS RESULT=OK\n" + newDestination() + "\n");
                s->disconnectFromHost();
                return;
            }
            auto it = m_sessions.find(field(line, "ID"));
            if (it == m_sessions.end()) { s->write("STREAM STATUS RESULT=INVALID_ID\n"); return; }
            s->write("STREAM STATUS RESULT=OK\n");
            while (!it->waiting.isEmpty()) {
                if (QTcpSocket *from = it->waiting.takeFirst()) { pair(from, from->property("dest").toByteArray(), s); return; }
            }
            it->accepting << s;
        } else if (line.startsWith("STREAM CONNECT")) {
            const QByteArray dest = resolve(field(line, "DESTINATION")), own = m_sessions.value(field(line, "ID")).dest;
            if (own.isEmpty()) { s->write("STREAM STATUS RESULT=INVALID_ID\n"); return; }
            if (holdConnects && dest != m_tracker) { heldConnects << qMakePair(QPointer<QTcpSocket>(s), line); return; }   // [i2p-616]
            connects << QString::fromLatin1(b32Of(dest));
            if (dest == m_tracker) {
                s->write("STREAM STATUS RESULT=OK\n");
                m_http.insert(s, {});
                return;
            }
            for (Session &n : m_sessions) {
                if (n.dest != dest) continue;
                s->write("STREAM STATUS RESULT=OK\n");
                while (!n.accepting.isEmpty())
                    if (QTcpSocket *to = n.accepting.takeFirst()) { pair(s, own, to); return; }
                s->setProperty("dest", own);
                m_held.insert(s);
                n.waiting << s;
                return;
            }
            s->write("STREAM STATUS RESULT=CANT_REACH_PEER\n");
        }
    }
    void http(QTcpSocket *s)
    {
        QByteArray &b = m_http[s];
        b += s->readAll();
        if (!b.contains("\r\n\r\n")) return;
        const QByteArray target = b.mid(4, b.indexOf(' ', 4) - 4);
        announces << QUrl(QStringLiteral("http://tracker") + QString::fromLatin1(target));
        auto arg = [&](const QByteArray &name) {
            for (const QByteArray &f : target.mid(target.indexOf('?') + 1).split('&'))
                if (f.startsWith(name + '=')) return QByteArray::fromPercentEncoding(f.mid(name.size() + 1));
            return QByteArray();
        };
        const QByteArray ih = arg("info_hash");
        QByteArray own = arg("ip");
        own.replace(".i2p", "");
        const QByteArray ownHash = hashOf(own);
        QByteArray peers;
        if (listSelf && arg("event") != "stopped") swarm[ih].insert(ownHash);   // [i2p-616] in the first answer already
        for (const QByteArray &h : std::as_const(swarm[ih])) if (h != ownHash || listSelf) peers += h;
        if (arg("event") == "stopped") swarm[ih].remove(ownHash);
        else swarm[ih].insert(ownHash);
        const QByteArray body = "d8:completei0e10:incompletei0e8:intervali" + QByteArray::number(interval) + "e5:peers" + QByteArray::number(peers.size()) + ":" + peers + "e";
        s->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        s->disconnectFromHost();
    }
};

// the bridge the tests use: everything it holds lives in its thread, and is read there
class FakeSam {
public:
    FakeSam()
    {
        m_thread.setObjectName(QStringLiteral("fake SAM bridge"));
        m_ctx.moveToThread(&m_thread);
        m_thread.start();
        call([this] {
            m_core = new FakeSamCore;
            m_port = m_core->port();
            m_tracker = m_core->tracker();
        });
    }
    ~FakeSam()
    {
        resume();
        call([this] {
            delete m_core;
            m_ctx.moveToThread(nullptr);   // destroyed here, by the thread that made it
        });
        m_thread.quit();
        m_thread.wait();
    }
    FakeSam(const FakeSam &) = delete;
    FakeSam &operator=(const FakeSam &) = delete;
    quint16 port() const { return m_port; }
    QString address() const { return QStringLiteral("127.0.0.1:%1").arg(m_port); }
    QString tracker() const { return m_tracker; }
    QList<QUrl> announces() const { QList<QUrl> v; call([&] { v = m_core->announces; }); return v; }   // what reached the tracker
    // [iss-1] a name of the tracker in the router's address book, and the names looked up
    QString namedTracker(const QString &name) { QString v; call([&] { v = m_core->namedTracker(name); }); return v; }
    QStringList lookups() const { QStringList v; call([&] { v = m_core->lookups; }); return v; }
    int pexOffers() const { int v = 0; call([&] { v = m_core->pexOffers; }); return v; }
    int pexAdded() const { int v = 0; call([&] { v = m_core->pexAdded; }); return v; }
    int extHandshakes() const { int v = 0; call([&] { v = m_core->extHandshakes; }); return v; }
    int pexMessages() const { int v = 0; call([&] { v = m_core->pexMessages; }); return v; }
    void clearAnnounces() { call([this] { m_core->announces.clear(); }); }
    QList<QByteArray> sessions() const { QList<QByteArray> v; call([&] { v = m_core->sessions(); }); return v; }
    QList<QByteArray> creates() const { QList<QByteArray> v; call([&] { v = m_core->creates; }); return v; }   // [iss-10]
    // [iss-10] the tunnel options of a SESSION CREATE line: "inbound.length" -> "3" ...
    static QMap<QByteArray, QByteArray> tunnelOptions(const QByteArray &line)
    {
        QMap<QByteArray, QByteArray> m;
        for (const QByteArray &f : line.split(' '))
            if ((f.startsWith("inbound.") || f.startsWith("outbound.")) && f.contains('='))
                m.insert(f.left(f.indexOf('=')), f.mid(f.indexOf('=') + 1));
        return m;
    }
    QByteArray destinationOf(const QByteArray &session) const { QByteArray v; call([&] { v = m_core->destinationOf(session); }); return v; }
    int sessionCount() const { int v = 0; call([&] { v = m_core->sessionCount(); }); return v; }
    QStringList connects() const { QStringList v; call([&] { v = m_core->connects; }); return v; }   // [i2p-4] destinations dialled (b32)
    void dropAll() { call([this] { m_core->dropAll(); }); }
    void setInterval(int seconds) { call([&] { m_core->interval = seconds; }); }   // [i2p-615]
    int accepting(const QByteArray &session) const { int v = 0; call([&] { v = m_core->accepting(session); }); return v; }   // [i2p-615]
    int acceptLines() const { int v = 0; call([&] { v = m_core->acceptLines; }); return v; }   // [rev-i2p-615]
    void setRefuseAccept(bool on) { call([&] { m_core->refuseAccept = on; }); }                // [rev-i2p-615]
    void setLateAcceptorEnd(int ms) { call([&] { m_core->lateAcceptorEndMs = ms; }); }         // [rev-i2p-615]
    void setRefuseInvalidId(bool on) { call([&] { m_core->refuseInvalidId = on; }); }          // [rev-i2p-615 r2]
    void setRefuseSession(bool on) { call([&] { m_core->refuseSession = on; }); }              // [rev-i2p-615 r2]
    void setGhostThenRefuse(bool on) { call([&] { m_core->ghostThenRefuse = on; }); }          // [rev-i2p-615 r2]
    void holdConnects() { call([this] { m_core->holdConnects = true; }); }                       // [i2p-616]
    void setListSelf(bool on) { call([&] { m_core->listSelf = on; }); }
    int heldConnects() const { int v = 0; call([&] { v = int(m_core->heldConnects.size()); }); return v; }
    void releaseConnects() { call([this] { m_core->releaseConnects(); }); }
    // a router that hangs: it takes connections (the system does) and answers nothing, until resume()
    void hang()
    {
        if (m_hung.exchange(true)) return;
        QMetaObject::invokeMethod(&m_ctx, [this] { m_wake.acquire(); }, Qt::QueuedConnection);
    }
    void resume()
    {
        if (m_hung.exchange(false)) m_wake.release();
    }

private:
    template <typename F> void call(F f) const { QMetaObject::invokeMethod(const_cast<QObject *>(&m_ctx), f, Qt::BlockingQueuedConnection); }
    QThread m_thread;
    QObject m_ctx;   // lives in m_thread: what is called runs there
    QSemaphore m_wake;
    std::atomic<bool> m_hung{false};
    FakeSamCore *m_core = nullptr;
    quint16 m_port = 0;
    QString m_tracker;
};

} // namespace i2ptest
