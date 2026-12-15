// SPDX-License-Identifier: GPL-3.0-or-later
// [share-gnut] The ultrapeer stub of the Gnutella loopback tests (moved here from tst_gnutella_loopback.cpp
// so that tst_gnutella_share.cpp uses the same one): it speaks the real wire protocol (0.6 handshake,
// deflate both ways, QRP routing, query/hit/push routing, TCP connect-back, push-proxy ack, query status
// requests). Header-only, for the tests.
#pragma once

#include "gnut_headers.h"
#include "gnut_message.h"
#include "gnut_qrp.h"
#include "gnut_tls.h"
#include "gnut_zlib.h"

#include "mxhash/encoding.h"

#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QtTest>
#include <memory>

namespace gnuttest {
using namespace mx::gnut;

// ---------------------------------------------------------------- the ultrapeer stub
class UpStub : public QObject {
public:
    struct Peer {
        QTcpSocket *s = nullptr;
        HeaderReader hdr;
        int stage = 0;                       // 0 = wait CONNECT, 1 = wait final 200, 2 = messages
        std::unique_ptr<Inflater> inf;
        std::unique_ptr<Deflater> def;
        Framer framer;
        QrpReceiver qrp;
        QString agent;
        int qrpMessages = 0;
        QList<Message> received;
    };
    QTcpServer server;
    QList<Peer *> peers;
    QHash<QByteArray, Peer *> queryRoutes, pushRoutes;
    int queriesRouted = 0, hitsRouted = 0, pushesRouted = 0, connectBacks = 0, proxyAcks = 0;
    bool connectBackOn = true;               // [share-gnut] false: TCP connect-back requests are ignored
    bool proxyAckOn = true;                  // [share-gnut] false: push-proxy requests get no ack
    int proxyRequests = 0;
    QList<quint16> queryStatusAnswers;
    // [enc-1] TLS: with an engine the stub accepts TLS links and announces "tls/1.0"
    std::shared_ptr<TlsEngine> tls;
    int tlsLinks = 0, plainLinks = 0;

    UpStub()
    {
        server.listen(QHostAddress::LocalHost, 0);
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = server.nextPendingConnection()) {
                auto *p = new Peer;
                p->s = s;
                peers << p;
                hook(p);
            }
        });
    }
    void hook(Peer *p)
    {
        QTcpSocket *s = p->s;
        connect(s, &QTcpSocket::readyRead, this, [this, p] { onRead(p); });
        connect(s, &QTcpSocket::disconnected, this, [this, p] { peers.removeAll(p); for (auto *h : {&queryRoutes, &pushRoutes}) for (auto it = h->begin(); it != h->end();) { if (it.value() == p) it = h->erase(it); else ++it; } });
    }
    ~UpStub() override { for (Peer *p : peers) p->s->disconnect(this); qDeleteAll(peers); peers.clear(); }
    quint16 port() const { return server.serverPort(); }
    Peer *peerWithAgentAndQrp() const { for (Peer *p : peers) if (p->qrp.complete() && p->qrp.table()->filled() > 0) return p; return nullptr; }

    void sendTo(Peer *p, const Message &m)
    {
        const QByteArray raw = m.encode();
        p->s->write(p->def ? p->def->compress(raw) : raw);
    }
    void sendQueryStatusRequest(Peer *p, const QByteArray &guid)
    {
        sendTo(p, Message::make(MsgVendor, buildVendorPayload("BEAR", 11, 1), 1, guid));
    }

private:
    void onRead(Peer *p)
    {
        const QByteArray data = p->s->readAll();
        if (p->stage == 0 && tls && looksLikeTlsClientHello(data) && !qobject_cast<TlsSocket *>(p->s)) {
            QTcpSocket *plain = p->s;
            plain->disconnect(this);
            auto *t = new TlsSocket(tls, TlsSocket::TlsOnly, this);
            p->s = t;
            hook(p);
            connect(t, &TlsSocket::encrypted, this, [this] { ++tlsLinks; });
            t->startServer(plain, data);
            return;
        }
        if (p->stage == 0) {
            p->hdr.feed(data);
            if (!p->hdr.complete()) return;
            const HeaderBlock h = p->hdr.block();
            p->agent = h.first(QStringLiteral("User-Agent"));
            QVERIFY(h.firstLine.startsWith(QLatin1String("GNUTELLA CONNECT/0.6")));
            QCOMPARE(h.first(QStringLiteral("X-Ultrapeer")), QStringLiteral("False"));
            QVERIFY(h.value(QStringLiteral("Accept-Encoding")).contains(QLatin1String("deflate")));
            QVERIFY(h.has(QStringLiteral("X-Query-Routing")));
            HeaderBlock r;
            r.firstLine = QStringLiteral("GNUTELLA/0.6 200 OK");
            r.add(QStringLiteral("User-Agent"), QStringLiteral("StubUP/1.0"));
            r.add(QStringLiteral("X-Ultrapeer"), QStringLiteral("True"));
            r.add(QStringLiteral("X-Query-Routing"), QStringLiteral("0.2"));
            r.add(QStringLiteral("X-Ultrapeer-Query-Routing"), QStringLiteral("0.1"));
            r.add(QStringLiteral("Accept-Encoding"), QStringLiteral("deflate"));
            r.add(QStringLiteral("Content-Encoding"), QStringLiteral("deflate"));
            r.add(QStringLiteral("X-Dynamic-Querying"), QStringLiteral("0.1"));
            r.add(QStringLiteral("Remote-IP"), QStringLiteral("127.0.0.1"));
            r.add(QStringLiteral("X-Try-Ultrapeers"), QStringLiteral("127.0.0.1:%1").arg(port()));
            if (tls) r.add(QStringLiteral("X-Features"), QStringLiteral("browse/1.0, tls/1.0"));
            if (!qobject_cast<TlsSocket *>(p->s)) ++plainLinks;
            p->s->write(r.serialize());
            p->stage = 1;
            p->hdr.reset();
            return;
        }
        QByteArray rest = data;
        if (p->stage == 1) {
            p->hdr.feed(data);
            if (!p->hdr.complete()) return;
            const HeaderBlock h = p->hdr.block();
            QCOMPARE(h.code, 200);
            if (h.value(QStringLiteral("Content-Encoding")).contains(QLatin1String("deflate"))) p->inf.reset(new Inflater);
            p->def.reset(new Deflater);          // we announced Content-Encoding: deflate
            p->stage = 2;
            rest = p->hdr.takeRemainder();
        }
        if (p->inf) {
            QByteArray plain;
            QVERIFY(p->inf->feed(rest, &plain, 1 << 22));
            p->framer.feed(plain);
        } else {
            p->framer.feed(rest);
        }
        Message m;
        while (p->framer.next(&m)) handle(p, m);
    }

    static bool qrpMatches(const QrpTable *t, const QueryMsg &q)
    {
        if (!t) return false;
        for (const QByteArray &s : q.sha1s)
            if (t->containsWord(QStringLiteral("urn:sha1:") + mx::hash::toBase32(s))) return true;
        return t->matchesQuery(q.effectiveText());
    }

    void handle(Peer *p, Message m)
    {
        p->received << m;
        switch (m.type) {
        case MsgPing:
            sendTo(p, Message::make(MsgPong, buildPongPayload(HostPort{0x7f000001, port()}, 0, 0), 1, m.guid));
            break;
        case MsgQrp: {
            ++p->qrpMessages;
            QString err;
            QVERIFY2(p->qrp.handle(m.payload, &err), qPrintable(err));
            break;
        }
        case MsgQuery: {
            QueryMsg q;
            QVERIFY(parseQuery(m.payload, &q));
            queryRoutes.insert(m.guid, p);
            m.hops++;
            m.ttl = quint8(qMax(1, m.ttl - 1));
            for (Peer *o : peers)
                if (o != p && o->stage == 2 && qrpMatches(o->qrp.table(), q)) { sendTo(o, m); ++queriesRouted; }
            break;
        }
        case MsgQueryHit: {
            Peer *to = queryRoutes.value(m.guid);
            if (m.payload.size() >= 16) pushRoutes.insert(m.payload.right(16), p);
            if (!to) break;
            m.hops++;
            sendTo(to, m);
            ++hitsRouted;
            break;
        }
        case MsgPush: {
            PushMsg pm;
            QVERIFY(parsePush(m.payload, &pm));
            Peer *to = pushRoutes.value(pm.serventGuid);
            if (!to) break;
            m.hops++;
            sendTo(to, m);
            ++pushesRouted;
            break;
        }
        case MsgVendor: {
            VendorMsg v;
            QVERIFY(parseVendor(m.payload, &v));
            if (v.vendor == "BEAR" && v.id == 7) {                // TCP connect-back
                if (!connectBackOn) break;
                Reader r(v.body);
                const quint16 port = r.u16();
                auto *s = new QTcpSocket(this);
                connect(s, &QTcpSocket::connected, s, [s, this] { s->write("CONNECT BACK\r\n\r\n"); s->disconnectFromHost(); ++connectBacks; });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
                s->connectToHost(QHostAddress::LocalHost, port);
            } else if (v.vendor == "LIME" && v.id == 21) {         // push-proxy request → ack v2
                ++proxyRequests;
                if (!proxyAckOn) break;
                QByteArray body;
                putIp(body, 0x7f000001);
                putU16(body, this->port());
                sendTo(p, Message::make(MsgVendor, buildVendorPayload("LIME", 22, 2, body), 1, m.guid));
                ++proxyAcks;
            } else if (v.vendor == "BEAR" && v.id == 12) {         // query status answer
                Reader r(v.body);
                queryStatusAnswers << r.u16();
            }
            break;
        }
        default:
            break;
        }
    }
};

} // namespace gnuttest
