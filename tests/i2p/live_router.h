// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-615] For tests by hand over the real I2P network (tst_i2p_bt liveTwoRouters): the router OctoMX brings, started
// in a data folder of the test's (one per node, kept between runs: a second start is quick), and a tap between
// libtorrent and its SAM bridge that writes down, with the time, every SAM command and answer (not the data of a
// stream). The tap's file holds I2P destinations and names of other people: it stays in the folder of the run.
#pragma once

#include <QtCore/QCoreApplication>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QHash>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QThread>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QTest>

namespace i2plive {

// octomx-i2p with --any-client (the test, not its parent, talks to the bridge); its stderr (MX_I2P_LOG) goes to
// router.log in its folder
class Router {
public:
    explicit Router(const QString &dir) : m_dir(dir) {}
    ~Router() { stop(); }
    bool start(int waitMs)
    {
        stop();
        m_sam = 0;
        m_tunnels = false;
        m_p = new QProcess;
        m_p->setProgram(qEnvironmentVariable("MX_I2P_ROUTER"));   // build/<platform>/bin/octomx-i2p
        m_p->setArguments({QStringLiteral("--any-client")});
        m_p->setWorkingDirectory(m_dir);
        m_p->setStandardErrorFile(m_dir + QStringLiteral("/router.log"), QIODevice::Append);
        QObject::connect(m_p, &QProcess::readyReadStandardOutput, m_p, [this] {
            while (m_p->canReadLine()) {
                const QByteArray l = m_p->readLine().trimmed();
                if (l.startsWith("sam ")) m_sam = quint16(l.mid(4).toUInt());
                else if (l.startsWith("state ")) {
                    m_state = QString::fromLatin1(l.mid(6));
                    int in = 0, out = 0;
                    for (const QByteArray &f : l.split(' ')) {
                        if (f.startsWith("in=")) in = f.mid(3).toInt();
                        if (f.startsWith("out=")) out = f.mid(4).toInt();
                    }
                    m_tunnels = in > 0 && out > 0;
                }
            }
        });
        m_p->start();
        // the defaults of Settings, I2P: transit on at 32 KB/s
        m_p->write("datadir=.\nreseed.file=routers.su3\nlimits.transittunnels=200\nbandwidth=32\n\n");
        return QTest::qWaitFor([this] { return m_sam && m_tunnels; }, waitMs);
    }
    void stop()
    {
        if (!m_p) return;
        m_p->closeWriteChannel();
        if (!m_p->waitForFinished(15000)) {
            m_p->kill();
            m_p->waitForFinished(3000);
        }
        delete m_p;
        m_p = nullptr;
        m_sam = 0;
    }
    quint16 sam() const { return m_sam; }
    QString state() const { return m_state; }

private:
    QString m_dir;
    QProcess *m_p = nullptr;
    quint16 m_sam = 0;
    bool m_tunnels = false;
    QString m_state;
};

// A SAM proxy in a thread of its own (a plugin that ends blocks the test's thread while libtorrent still talks to the
// bridge). Lines of a connection are written down until it carries a stream.
class TapCore : public QObject {
public:
    TapCore(quint16 upstream, const QString &logFile, const QString &tag) : m_up(upstream), m_tag(tag), m_log(logFile)
    {
        if (!m_log.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) qWarning("the tap cannot write %s", qPrintable(logFile));
        m_clock.start();
        m_server.listen(QHostAddress::LocalHost);
        QObject::connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *c = m_server.nextPendingConnection()) open(c);
        });
    }
    quint16 port() const { return m_server.serverPort(); }
    int lookups = 0, lookupsAnswered = 0, lookupsFailed = 0, maxLookupMs = 0, accepts = 0, incoming = 0, connects = 0, connectsOk = 0, sessionsOk = 0;
    qint64 lookupMsTotal = 0;
    int maxQueued = 0;   // lookups sent back to back: the next one left within 50 ms of the answer before it

private:
    struct Conn { QPointer<QTcpSocket> up; int id = 0; bool stream = false; int stage = 0; QByteArray lastCmd; qint64 sentAt = 0; qint64 answeredAt = -1; int run = 0; };
    QHash<QTcpSocket *, Conn> m_c;          // client socket -> its state
    QHash<QTcpSocket *, QTcpSocket *> m_back;   // upstream -> client
    quint16 m_up;
    QString m_tag;
    QFile m_log;
    QElapsedTimer m_clock;
    QTcpServer m_server;
    int m_next = 0;

    void note(int id, const char *dir, const QByteArray &line)
    {
        m_log.write(QStringLiteral("%1 %2 #%3 %4 ").arg(m_clock.elapsed(), 8).arg(m_tag).arg(id).arg(QLatin1String(dir)).toUtf8() + line.left(160) + '\n');
        m_log.flush();
    }
    void open(QTcpSocket *c)
    {
        c->setParent(this);
        auto *u = new QTcpSocket(this);
        Conn n;
        n.up = u;
        n.id = ++m_next;
        m_c.insert(c, n);
        m_back.insert(u, c);
        QObject::connect(c, &QTcpSocket::readyRead, this, [this, c] { fromClient(c); });
        QObject::connect(u, &QTcpSocket::readyRead, this, [this, u] { fromBridge(u); });
        QObject::connect(u, &QTcpSocket::connected, this, [this, c] { fromClient(c); });
        auto gone = [this, c, u] {
            if (!m_c.contains(c)) return;
            note(m_c.value(c).id, "--", "closed");
            m_c.remove(c);
            m_back.remove(u);
            c->disconnectFromHost();
            u->disconnectFromHost();
            c->deleteLater();
            u->deleteLater();
        };
        QObject::connect(c, &QTcpSocket::disconnected, this, gone);
        QObject::connect(u, &QTcpSocket::disconnected, this, gone);
        u->connectToHost(QHostAddress::LocalHost, m_up);
    }
    void fromClient(QTcpSocket *c)
    {
        auto it = m_c.find(c);
        if (it == m_c.end() || !it->up || it->up->state() != QAbstractSocket::ConnectedState) return;
        if (it->stream) { it->up->write(c->readAll()); return; }
        while (c->canReadLine()) {
            const QByteArray l = c->readLine();
            const QByteArray t = l.trimmed();
            note(it->id, "->", t);
            if (t.startsWith("NAMING LOOKUP") && !t.contains("NAME=ME")) {
                ++lookups;
                // queued behind the one before: sent as soon as that one was answered
                if (it->answeredAt >= 0 && m_clock.elapsed() - it->answeredAt < 50) maxQueued = qMax(maxQueued, ++it->run + 1);
                else it->run = 0;
            }
            if (t.startsWith("STREAM CONNECT")) ++connects;
            if (t.startsWith("STREAM ACCEPT")) ++accepts;
            it->lastCmd = t;
            it->sentAt = m_clock.elapsed();
            it->up->write(l);
            if (t.startsWith("STREAM CONNECT") || t.startsWith("STREAM ACCEPT")) break;   // what follows the answer is the stream
        }
    }
    void fromBridge(QTcpSocket *u)
    {
        QTcpSocket *c = m_back.value(u);
        auto it = m_c.find(c);
        if (!c || it == m_c.end()) return;
        if (it->stream) { c->write(u->readAll()); return; }
        while (!it->stream && u->canReadLine()) {
            const QByteArray l = u->readLine();
            QByteArray t = l.trimmed();
            const bool accepting = it->lastCmd.startsWith("STREAM ACCEPT");
            if (it->stage == 1) {   // the line with the destination of an incoming peer
                ++incoming;
                note(it->id, "<-", "INCOMING (destination of " + QByteArray::number(t.size()) + " characters)");
                c->write(l);
                it->stream = true;
                break;
            }
            note(it->id, "<-", t);
            if (t.startsWith("NAMING REPLY") && !it->lastCmd.contains("NAME=ME")) {
                const int ms = int(m_clock.elapsed() - it->sentAt);
                ++lookupsAnswered;
                if (!t.contains("RESULT=OK")) ++lookupsFailed;
                lookupMsTotal += ms;
                maxLookupMs = qMax(maxLookupMs, ms);
                it->answeredAt = m_clock.elapsed();
                note(it->id, "..", "lookup took " + QByteArray::number(ms) + " ms");
            }
            if (t.startsWith("SESSION STATUS RESULT=OK")) ++sessionsOk;
            c->write(l);
            if (t.startsWith("STREAM STATUS")) {
                const bool ok = t.contains("RESULT=OK");
                if (it->lastCmd.startsWith("STREAM CONNECT")) {
                    connectsOk += ok;
                    note(it->id, "..", "connect took " + QByteArray::number(m_clock.elapsed() - it->sentAt) + " ms");
                    it->stream = ok;
                } else if (accepting && ok) {
                    it->stage = 1;
                }
            }
        }
        if (it->stream && u->bytesAvailable()) c->write(u->readAll());
        if (it->stream && c->bytesAvailable()) u->write(c->readAll());
        if (!it->stream) fromClient(c);
    }
};

class Tap {
public:
    Tap(quint16 upstream, const QString &logFile, const QString &tag)
    {
        m_ctx.moveToThread(&m_thread);
        m_thread.start();
        call([&] { m_core = new TapCore(upstream, logFile, tag); });
    }
    ~Tap()
    {
        call([this] {
            delete m_core;
            m_ctx.moveToThread(nullptr);
        });
        m_thread.quit();
        m_thread.wait();
    }
    QString address() const { quint16 p = 0; call([&] { p = m_core->port(); }); return QStringLiteral("127.0.0.1:%1").arg(p); }
    // SAM sessions opened (SESSION STATUS RESULT=OK), STREAM ACCEPTs sent
    int sessions() const { int v = 0; call([&] { v = m_core->sessionsOk; }); return v; }
    int accepts() const { int v = 0; call([&] { v = m_core->accepts; }); return v; }
    QString summary() const
    {
        QString s;
        call([&] {
            const TapCore &k = *m_core;
            s = QStringLiteral("lookups %1 (answered %2, failed %3, mean %4 ms, longest %5 ms, at most %6 back to back), "
                               "connects %7 (ok %8), accepts %9, incoming peers %10")
                    .arg(k.lookups).arg(k.lookupsAnswered).arg(k.lookupsFailed).arg(k.lookupsAnswered ? k.lookupMsTotal / k.lookupsAnswered : 0)
                    .arg(k.maxLookupMs).arg(k.maxQueued).arg(k.connects).arg(k.connectsOk).arg(k.accepts).arg(k.incoming);
        });
        return s;
    }

private:
    template <typename F> void call(F f) const { QMetaObject::invokeMethod(const_cast<QObject *>(&m_ctx), f, Qt::BlockingQueuedConnection); }
    QThread m_thread;
    QObject m_ctx;
    TapCore *m_core = nullptr;
};

} // namespace i2plive
