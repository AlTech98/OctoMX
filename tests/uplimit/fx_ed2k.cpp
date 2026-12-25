// SPDX-License-Identifier: GPL-3.0-or-later
// [limit-616] eD2k: the plugin as uploader, downloaders that ask as eMule does (three 180 KiB blocks ahead)
#include "uplimit_fixture.h"

#include "ed2k_core.h"
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_tags.h"
#include "ed2k_util.h"
#include "../ed2k/test_support.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSet>
#include <QtCore/QTimer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QTest>

#include <vector>

namespace e = mx::ed2k;

namespace uplimit {
namespace {

// An eMule-family downloader holding an upload slot (eMule 0.50a DownloadClient.cpp SendBlockRequests): three 180 KiB
// blocks ahead, a new one for each one received whole. Optionally a slow reader (its socket's buffers small, at most
// slowBps read a second) or from the exempt address
class SlotPeer : public QObject, public Down {
public:
    QTcpSocket sock;
    QByteArray userHash, fileHash;
    qint64 fileSize = 0, next = 0, received = 0;
    bool accepted = false;
    QList<std::pair<qint64, qint64>> pending;   // asked: block start, bytes still to come
    qint64 slowBps = 0, allowance = 0;
    QTimer slowTick;

    SlotPeer(char seed, const QByteArray &hash, qint64 size, qint64 start) : fileHash(hash), fileSize(size), next(start)
    {
        userHash = QByteArray(16, seed);
        userHash[5] = 0x0e;    // eMule's mark
        userHash[14] = 0x6f;
        connect(&sock, &QTcpSocket::readyRead, this, &SlotPeer::take);
    }
    qint64 got() override { return received; }
    void send(quint8 proto, quint8 opcode, const QByteArray &payload)
    {
        QByteArray d;
        d.append(char(proto));
        const quint32 len = quint32(payload.size() + 1);
        for (int i = 0; i < 4; ++i) d.append(char((len >> (8 * i)) & 0xff));
        d.append(char(opcode));
        d.append(payload);
        sock.write(d);
    }
    bool open(quint16 port, const DownOpts &o)
    {
        slowBps = o.slowBps;
        if (o.exempt && !sock.bind(exemptAddress(), 0)) return false;
        if (slowBps > 0) {
            sock.setReadBufferSize(4096);
            QObject::connect(&slowTick, &QTimer::timeout, this, [this] {
                allowance = qMin(allowance + slowBps / 20, slowBps / 10);
                take();
            });
            slowTick.start(50);
        }
        sock.connectToHost(QHostAddress::LocalHost, port);
        if (!sock.waitForConnected(5000)) return false;
        if (slowBps > 0) sock.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 16384);
        e::Writer w;
        w.u8(16).hash16(userHash).u32(e::ipFromString(QStringLiteral("127.0.0.1"))).u16(4662);
        e::TagList tags;
        tags << e::Tag::makeStr(e::CT_NAME, QStringLiteral("limit peer")) << e::Tag::makeInt(e::CT_VERSION, 0x3c)
             << e::Tag::makeInt(e::CT_EMULE_MISCOPTIONS1, (4u << 24) | (4u << 12) | (2u << 8))
             << e::Tag::makeInt(e::CT_EMULE_VERSION, 50u << 10);
        e::writeTagList(w, tags, false);
        w.u32(0).u16(0);
        send(e::PROT_EDONKEY, e::OP_HELLO, w.take());
        e::Writer q;
        q.hash16(fileHash);
        send(e::PROT_EDONKEY, e::OP_STARTUPLOADREQ, q.data());
        return true;
    }
    void ask()
    {
        QList<std::pair<qint64, qint64>> fresh;
        while (pending.size() < 3) {
            if (next >= fileSize) next = 0;
            const qint64 end = qMin(fileSize, next + e::EMBLOCKSIZE);
            pending.append({next, end - next});
            fresh.append({next, end});
            next = end;
        }
        if (fresh.isEmpty()) return;
        e::Writer w;
        w.hash16(fileHash);
        for (int i = 0; i < 3; ++i) w.u32(i < fresh.size() ? quint32(fresh[i].first) : 0u);
        for (int i = 0; i < 3; ++i) w.u32(i < fresh.size() ? quint32(fresh[i].second) : 0u);
        send(e::PROT_EDONKEY, e::OP_REQUESTPARTS, w.data());
    }
    void take()
    {
        if (slowBps > 0) {
            const qint64 n = qMin<qint64>(allowance, sock.bytesAvailable());
            if (n > 0) { m_buf += sock.read(n); allowance -= n; }
        } else {
            m_buf += sock.readAll();
        }
        bool more = false;
        while (m_buf.size() >= 6) {
            quint32 len = 0;
            for (int i = 0; i < 4; ++i) len |= quint32(quint8(m_buf[1 + i])) << (8 * i);
            const quint8 proto = quint8(m_buf[0]), op = quint8(m_buf[5]);
            // the file bytes of a part packet count as they come (a slow reader has a packet half read for long)
            if (proto == e::PROT_EDONKEY && op == e::OP_SENDINGPART && len > 25 && m_buf.size() >= 30) {
                const qint64 have = qMin<qint64>(m_buf.size() - 30, qint64(len) - 25);
                received += have - m_counted;
                m_counted = have;
            }
            if (m_buf.size() < 5 + qsizetype(len)) break;
            if (proto == e::PROT_EDONKEY && op == e::OP_ACCEPTUPLOADREQ) {
                accepted = true;
                more = true;
            } else if (proto == e::PROT_EDONKEY && op == e::OP_SENDINGPART && len > 25) {
                const QByteArray head = m_buf.mid(6, 24);
                e::Reader r(head);
                r.hash16();
                const qint64 s = r.u32(), n = qint64(len) - 25;
                for (qsizetype i = 0; i < pending.size(); ++i) {
                    if (s < pending[i].first || s >= pending[i].first + e::EMBLOCKSIZE) continue;
                    if ((pending[i].second -= n) <= 0) { pending.removeAt(i); more = true; }
                    break;
                }
            }
            m_counted = 0;
            m_buf.remove(0, 5 + qsizetype(len));
        }
        if (more && accepted) ask();
    }

private:
    QByteArray m_buf;
    qint64 m_counted = 0;   // file bytes of the packet at the head of m_buf already counted
};

QString makeFile(const QString &dir, qint64 size)
{
    const QString path = dir + QStringLiteral("/limit test file.bin");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return QString();
    QRandomGenerator rng(5);
    QByteArray buf(1 << 20, '\0');
    const bool compressible = qEnvironmentVariableIsSet("MX_UPLIMIT_COMPRESSIBLE");   // zlib makes about half of it
    while (f.size() < size) {
        for (auto &c : buf) c = compressible ? char('a' + rng.bounded(16)) : char(rng.bounded(256));
        f.write(buf.left(int(qMin<qint64>(buf.size(), size - f.size()))));
    }
    return path;
}

// an upload to a client outside the test (a real aMule): the bytes it was sent, as the upload row says
class RowDown : public Down {
public:
    QHash<QString, qint64> *done = nullptr;
    QString id;
    qint64 got() override { return done->value(id); }
};

class Ed2kSide : public Side {
public:
    ~Ed2kSide() override
    {
        peers.clear();
        if (p) {
            p->stop();
            delete p;
        }
    }
    const char *name() const override { return "eD2k"; }
    mx::Settings *settings() override { return &s; }
    bool start(mx::RateLimiter *lim, const QString &dir, int nSlots) override
    {
        for (const auto &kv : {std::pair<const char *, QVariant>{"ed2k/tcpPort", 0}, {"ed2k/udpPort", 0}, {"ed2k/autoConnect", false},
                               {"ed2k/autoUpdateServerList", false}, {"ed2k/udpPing", false}, {"ed2k/udpSearch", false},
                               {"ed2k/udpSources", false}, {"ed2k/allowLan", true}, {"ed2k/obfuscation", true}})
            s.setValue(QString::fromLatin1(kv.first), kv.second);
        s.setValue(QStringLiteral("ed2k/uploadSlots"), nSlots);
        // real clients (MX_UPLIMIT_AMULE_SPEC): a fixed address and port, obfuscation as asked
        const QString spec = qEnvironmentVariable("MX_UPLIMIT_AMULE_SPEC");
        if (!spec.isEmpty()) {
            s.setValue(QStringLiteral("ed2k/allowLan"), false);
            s.setValue(QStringLiteral("connection/bindInterface"), qEnvironmentVariable("MX_UPLIMIT_ED2K_BIND"));
            s.setValue(QStringLiteral("ed2k/tcpPort"), 4662);
            s.setValue(QStringLiteral("ed2k/obfuscation"), qEnvironmentVariable("MX_UPLIMIT_ED2K_OBFUSCATION") != QLatin1String("0"));
        }
        p = new e::Ed2kPlugin();
        mx::PluginContext ctx = mxtest::makeContext(&s, &lib, lim, dir);
        if (pool) {   // [limit-616] r2 the shared slots
            s.setValue(QStringLiteral("ed2k/uploadSlots"), 0);
            ctx.uploadSlots = pool;
        }
        p->init(ctx);
        // [limit-616] its upload line; r2b every line with MX_UPLIMIT_ED2K_LOG (real clients: who connected, when)
        const bool all = qEnvironmentVariableIsSet("MX_UPLIMIT_ED2K_LOG");
        clock.start();
        QObject::connect(p, &mx::NetworkPlugin::logMessage, p, [this, all](const QString &t) {
            if (all) qInfo("ED2KLOG %lld %s", qint64(clock.elapsed()), qPrintable(t));
            else if (t.contains(QLatin1String("uploads under the shared limit"))) qInfo("%s", qPrintable(t));
        });
        QObject::connect(p, &mx::NetworkPlugin::uploadChanged, p, [this](const mx::TransferInfo &t) {
            if (t.state == mx::TransferState::Transferring) done.insert(t.id, t.done);
        });
        p->start();
        const QString path = makeFile(dir, spec.isEmpty() ? e::PARTSIZE + 4321 : 8 * e::PARTSIZE + 4321);
        if (path.isEmpty()) return false;
        file = lib.addFile(path);
        p->setSharedFiles(lib.sharedFiles());
        if (!spec.isEmpty()) {
            QFile f(spec);
            if (!f.open(QIODevice::WriteOnly)) return false;
            f.write(file.hashes.ed2k.toHex() + ' ' + QByteArray::number(file.size) + ' ' + QByteArray::number(p->core()->tcpPort()) + ' '
                    + p->core()->userHash().toHex() + '\n');
        }
        return p->core()->tcpPort() != 0;
    }
    Down *add(const DownOpts &o) override
    {
        if (o.external) {   // the next upload to a client outside the test
            QString id;
            if (!QTest::qWaitFor([&] {
                    for (auto it = done.cbegin(); it != done.cend(); ++it)
                        if (!bound.contains(it.key())) { id = it.key(); return true; }
                    return false;
                }, qEnvironmentVariableIntValue("MX_UPLIMIT_START_MS") > 0 ? qEnvironmentVariableIntValue("MX_UPLIMIT_START_MS") : 240000))
                return nullptr;
            bound << id;
            rows.push_back(std::make_unique<RowDown>());
            rows.back()->done = &done;
            rows.back()->id = id;
            return rows.back().get();
        }
        const int i = int(peers.size());
        peers.push_back(std::make_unique<SlotPeer>(char(0x41 + i), file.hashes.ed2k, file.size, qint64(i) * 13 * e::EMBLOCKSIZE % file.size));
        if (!peers.back()->open(p->core()->tcpPort(), o)) return nullptr;
        return peers.back().get();
    }

    mxtest::MemSettings s;
    mxtest::FileLibrary lib;
    e::Ed2kPlugin *p = nullptr;
    mx::SharedFile file;
    std::vector<std::unique_ptr<SlotPeer>> peers;
    QHash<QString, qint64> done;   // bytes sent of each upload (its row)
    QElapsedTimer clock;           // [limit-616] r2b since start(), for MX_UPLIMIT_ED2K_LOG
    QSet<QString> bound;
    std::vector<std::unique_ptr<RowDown>> rows;
};

} // namespace

std::unique_ptr<Side> makeEd2k() { return std::make_unique<Ed2kSide>(); }

} // namespace uplimit
