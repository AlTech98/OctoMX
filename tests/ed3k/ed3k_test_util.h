// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k tests: users, an index node and a downloader the way the engine is one, all on this computer in a
// named test network that cannot reach the public one. Only generated data.
#pragma once

#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_plugin_impl.h"
#include "mxhash/blake3.h"

using namespace mx;
using namespace mx::ed3k;

static const QString kNet = QStringLiteral("octomx test");
// the files of a start are published at once in the tests (no spread over 4 h, 10.4)
inline const bool kNoStartSpread = (Publisher::s_startSpread = 0, true);

// [ed3k-12] How late this thread's timers fire while it lives: the most a 20 ms timer came after its time. A
// protocol timer of the code under test fires as late as that on a busy machine, so a test bounds the time of an
// event by the protocol's own wait plus this measured slack, not by a constant
struct LoopLag {
    QTimer tick;
    QElapsedTimer since;
    qint64 last = 0, worst = 0;
    LoopLag()
    {
        since.start();
        QObject::connect(&tick, &QTimer::timeout, &tick, [this] {
            const qint64 t = since.elapsed();
            worst = qMax(worst, t - last - 20);
            last = t;
        });
        tick.setTimerType(Qt::PreciseTimer);
        tick.start(20);
    }
    qint64 most() const { return qMax(worst, since.elapsed() - last - 20); }   // the tick now due included
};

class FakeLibrary : public LibraryAccess {
public:
    QHash<QByteArray, QByteArray> data;                    // sha1 -> content
    QHash<QByteArray, qint64> sparse;                      // sha1 -> size of a file that is `data` and then zeros
    std::atomic_bool damaged{false};
    std::atomic<qint64> failAt{-1}, hangAt{-1};            // a read there fails / takes 3 s
    std::atomic_bool offHereToo{false};                    // [net-611] what it no longer offers: its folder is off here
    bool offHere(const FileHashes &) const override { return offHereToo; }
    SharedFile add(const QString &name, const QByteArray &d)
    {
        SharedFile f;
        f.name = name;
        f.path = "/nowhere/" + name;
        f.size = d.size();
        f.hashed = true;
        f.hashes.sha1 = QCryptographicHash::hash(d, QCryptographicHash::Sha1);
        f.hashes.ed2k = QCryptographicHash::hash(d, QCryptographicHash::Md4);
        data.insert(f.hashes.sha1, d);
        return f;
    }
    // a big file without its memory: `head`, then zeros up to `size`
    SharedFile addSparse(const QString &name, const QByteArray &head, qint64 size)
    {
        SharedFile f = add(name, head);
        f.size = size;
        f.hashes.sha1 = QCryptographicHash::hash(head + QByteArray::number(size), QCryptographicHash::Sha1);
        f.hashes.ed2k = f.hashes.sha1.left(16);
        data.insert(f.hashes.sha1, head);
        sparse.insert(f.hashes.sha1, size);
        return f;
    }
    QList<SharedFile> sharedFiles() const override { return {}; }
    bool findByHash(const FileHashes &, SharedFile *) const override { return false; }
    QByteArray read(const FileHashes &h, qint64 off, qint64 len) override
    {
        if (off == failAt) return {};
        if (off == hangAt) QThread::msleep(3000);
        QByteArray d = data.value(h.sha1).mid(off, len);
        if (const qint64 size = sparse.value(h.sha1, -1); size >= 0 && off < size) {
            const qint64 pad = qMin(off + len, size) - off - d.size();
            if (pad > 0) d += QByteArray(int(pad), char(0));
        }
        if (damaged && off == 2 * kBlock && d.size() > 9) d[9] = char(d[9] ^ 1);
        return d;
    }
    QList<QByteArray> ed2kPartHashes(const FileHashes &) const override { return {}; }
};

struct User {
    QTemporaryDir dir;
    FakeLibrary lib;
    std::unique_ptr<Ed3kPlugin> p;
    RateLimiter *limiter = nullptr;
    Settings *settings = nullptr;                          // [small-611] a fixed port over a restart (publishLoad)
    User() { make(); }
    void make()
    {
        p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        PluginContext c;
        c.library = &lib;
        c.limiter = limiter;
        c.settings = settings;
        c.profileDir = dir.path();
        c.dataDir = dir.filePath("ed3k");
        c.clientName = "OctoMX";
        c.clientVersion = "test";
        p->init(c);
    }
    ~User() { p.reset(); }
};

// [ed3k-12] The root and tree of a shared file, written where the plugin keeps the ones it has read (roots.txt and
// trees/ of its data directory, the format of ShareIndex: "<size>-<sha1 hex> <root hex>"), as after a restart: the
// plugin takes them at its start (before start()) and does not read the file. For a test that is not about the
// first-start pass, which runs at idle priority and may wait long on a busy machine. Computed here at the test's
// own priority, the way the pass computes them (one value per block; a file of one block: its BLAKE3)
inline QByteArray knownTree(const QString &dataDir, LibraryAccess &lib, const SharedFile &f)
{
    QByteArray values;
    hash::Blake3 one;
    for (qint64 at = 0; at < f.size; at += kBlock) {
        const QByteArray d = lib.read(f.hashes, at, qMin(kBlock, f.size - at));
        if (f.size > kBlock) values += hash::Blake3::subtreeCv(d, quint64(at / 1024));
        else one.add(d);
    }
    const QByteArray root = f.size > kBlock ? HashTree(values).root() : one.finish();
    QDir(dataDir).mkpath(QStringLiteral("trees"));
    if (!values.isEmpty()) {
        QFile t(QDir(dataDir).filePath(QStringLiteral("trees/") + QString::fromLatin1(root.toHex())));
        if (!t.open(QIODevice::WriteOnly) || t.write(values) != values.size()) qFatal("knownTree: tree not written");
    }
    QFile r(QDir(dataDir).filePath(QStringLiteral("roots.txt")));
    if (!r.open(QIODevice::Append)) qFatal("knownTree: roots.txt not written");
    r.write(QByteArray::number(f.size) + '-' + f.hashes.sha1.toHex() + ' ' + root.toHex() + '\n');
    return root;
}

struct IndexNode {
    std::unique_ptr<Node> n;
    Contact contact;
    IndexNode()
    {
        Node::Options o;
        o.network = kNet;
        o.agent = "index";
        o.indexNode = true;
        o.storeNeedsContacts = 1;
        n = std::make_unique<Node>(Identity::generate(), o);
        auto *s = new QUdpSocket;
        if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        n->start(s);
        contact = {n->id(), n->adopted()};
    }
};

// fetches a file from one source the way the engine does
struct Fetch {
    std::unique_ptr<RangeSource> s;
    QByteArray got;
    qint64 size, next = 0, step, done = 0;
    QString error;
    qint64 first = -1;                                     // a range asked before all others (the final block)
    bool firstAsked = false;
    Fetch(RangeSource *src, qint64 n, qint64 stepBytes, qint64 firstAt = -1) : s(src), got(n, 0), size(n), step(stepBytes), first(firstAt)
    {
        QObject::connect(src, &RangeSource::stateChanged, src, [this] { more(); });
        QObject::connect(src, &RangeSource::data, src, [this](qint64 off, const QByteArray &b) { got.replace(off, b.size(), b); });
        QObject::connect(src, &RangeSource::requestFinished, src, [this](qint64, qint64 len, bool ok, const QString &e) {
            if (ok) done += len;
            else error = e;
            more();
        });
        src->open();
    }
    int open = 0;
    void more()
    {
        const auto ready = [this] { return error.isEmpty() && (s->state() == RangeSource::Ready || s->state() == RangeSource::Busy); };
        if (first >= 0 && !firstAsked && ready()) {
            firstAsked = true;
            s->request(first, qMin(step, size - first));
        }
        while (next < size && ready() && (next - done) < s->maxPendingRequests() * step) {
            const qint64 n = qMin(step, size - next), at = next;
            next += n;
            if (at != first) s->request(at, n);
        }
    }
};

