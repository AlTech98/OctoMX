// SPDX-License-Identifier: GPL-3.0-or-later
// [limit-616] Gnutella: the plugin as uploader, downloaders that ask for the whole file in one HTTP request
#include "uplimit_fixture.h"

#include "gnut_plugin_impl.h"
#include "mxhash/encoding.h"
#include "../gnutella/test_support.h"

#include <QtCore/QDir>
#include <QtCore/QTimer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QTest>

#include <vector>

namespace uplimit {
namespace {

class HttpDown : public QObject, public Down {
public:
    QTcpSocket sock;
    qint64 received = 0, slowBps = 0, allowance = 0;
    bool head = false;
    QByteArray hdr;
    QTimer slowTick;
    qint64 got() override { return received; }
    bool open(quint16 port, const QByteArray &sha1, qint64 size, const DownOpts &o)
    {
        slowBps = o.slowBps;
        if (o.exempt && !sock.bind(exemptAddress(), 0)) return false;
        connect(&sock, &QTcpSocket::readyRead, this, &HttpDown::take);
        if (slowBps > 0) {
            sock.setReadBufferSize(4096);
            connect(&slowTick, &QTimer::timeout, this, [this] {
                allowance = qMin(allowance + slowBps / 20, slowBps / 10);
                take();
            });
            slowTick.start(50);
        }
        sock.connectToHost(QHostAddress::LocalHost, port);
        if (!sock.waitForConnected(5000)) return false;
        if (slowBps > 0) sock.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 16384);
        sock.write("GET /uri-res/N2R?urn:sha1:" + mx::hash::toBase32(sha1).toLatin1() + " HTTP/1.1\r\nHost: 127.0.0.1\r\nUser-Agent: limit-test/1.0\r\n"
                   "Range: bytes=0-" + QByteArray::number(size - 1) + "\r\n\r\n");
        return true;
    }
    void take()
    {
        QByteArray b;
        if (slowBps > 0 && head) {
            const qint64 n = qMin<qint64>(allowance, sock.bytesAvailable());
            if (n <= 0) return;
            b = sock.read(n);
            allowance -= n;
        } else {
            b = sock.readAll();
        }
        if (head) { received += b.size(); return; }
        hdr += b;
        const int e = int(hdr.indexOf("\r\n\r\n"));
        if (e < 0) return;
        head = true;
        received += hdr.size() - e - 4;
        hdr.clear();
    }
};

class GnutSide : public Side {
public:
    ~GnutSide() override
    {
        downs.clear();
        if (p) {
            p->stop();
            delete p;
        }
    }
    const char *name() const override { return "Gnutella"; }
    mx::Settings *settings() override { return &s; }
    bool start(mx::RateLimiter *lim, const QString &dir, int nSlots) override
    {
        s.setValue(QStringLiteral("gnutella/enabled"), true);
        s.setValue(QStringLiteral("gnutella/port"), 0);
        s.setValue(QStringLiteral("gnutella/bootstrapHosts"), QStringList{QStringLiteral("127.0.0.1:1")});
        s.setValue(QStringLiteral("gnutella/autoBootstrap"), false);
        s.setValue(QStringLiteral("gnutella/uploadSlots"), nSlots);
        s.setValue(QStringLiteral("connection/firewalled"), QStringLiteral("open"));
        size = 48 * 1024 * 1024;
        const QString path = dir + QStringLiteral("/share/g.bin");
        if (!gnuttest::writeFile(path, gnuttest::makeTestData(size, 41))) return false;
        file = lib.addFile(path);
        p = new mx::gnut::GnutellaPlugin;
        mx::PluginContext ctx = gnuttest::makeContext(&s, &lib, lim, dir + QStringLiteral("/profile"));
        if (pool) {   // [limit-616] r2 the shared slots
            s.setValue(QStringLiteral("gnutella/uploadSlots"), 0);
            ctx.uploadSlots = pool;
        }
        p->init(ctx);
        p->start();
        p->setSharedFiles({file});
        return QTest::qWaitFor([&] { return p->listenPort() != 0; }, 5000);
    }
    Down *add(const DownOpts &o) override
    {
        downs.push_back(std::make_unique<HttpDown>());
        if (!downs.back()->open(p->listenPort(), file.hashes.sha1, size, o)) return nullptr;
        return downs.back().get();
    }

    gnuttest::MemSettings s;
    gnuttest::FileLibrary lib;
    mx::gnut::GnutellaPlugin *p = nullptr;
    mx::SharedFile file;
    qint64 size = 0;
    std::vector<std::unique_ptr<HttpDown>> downs;
};

} // namespace

std::unique_ptr<Side> makeGnutella() { return std::make_unique<GnutSide>(); }

} // namespace uplimit
