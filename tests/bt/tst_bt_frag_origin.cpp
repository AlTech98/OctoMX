// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [frag-611]: the change time the BitTorrent worker notes as libtorrent's last write to a file is never a write of
// somebody else: not one made while OctoMX was closed (or had ended without closing), not one made in the seconds after
// libtorrent's last block (a pause, an untick, a file that stands still), and none on a file system without a real
// change time. The first rows are the review's (rev-611, tests/bt/tst_bt_rev611frag.cpp there).
// Offline: sessions on 127.0.0.1, DHT/LSD off. Every name is made up.
#include "bt_test_util.h"

#include "mx/file_identity.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QScopeGuard>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>

using namespace bttest;

namespace {

constexpr int kPiece = 16384;

struct Made {
    QString id;
    QByteArray torrent;
    QString save;
};

Made makeData(const QString &save, const QString &top, const QList<QPair<QString, qint64>> &names, quint32 seed)
{
    Made m;
    m.save = save;
    const QString root = save + QLatin1Char('/') + top;
    for (int i = 0; i < names.size(); ++i)
        makeFile(root + QLatin1Char('/') + names.at(i).first, names.at(i).second, seed + quint32(i));
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(root).toStdString()), kPiece, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(save).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    m.torrent = QByteArray(out.data(), int(out.size()));
    m.id = infoHashOf(m.torrent);
    return m;
}

QString addSeeding(Node &n, const Made &m)
{
    QString err;
    const QString id = n.be->addTorrent(QString(), m.torrent, m.save, false, {}, &err);
    if (!QTest::qWaitFor([&] { return n.snap(m.id).finished && n.snap(m.id).hasMetadata; }, 60000))
        qWarning("not finished: %s", qPrintable(n.snap(m.id).statusText));
    return id;
}

QString recordPath(const QString &prof, const QString &id) { return prof + QStringLiteral("/bt/torrents/") + id + QStringLiteral(".json"); }

QJsonObject readJson(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}

QVariantMap originOf(const QString &prof, const QString &id, int i)
{
    return readJson(recordPath(prof, id)).toVariantMap().value(QStringLiteral("origins")).toMap().value(QString::number(i)).toMap();
}

qint64 changedOf(const QString &p) { return mx::fileIdentityOf(p).changed; }

bool pokeFile(const QString &p, qint64 at, const QByteArray &b)
{
    QFile f(p);
    return f.open(QIODevice::ReadWrite) && f.seek(at) && f.write(b) == b.size() && f.flush();
}

// a noted origin is not the user's write: none, or noted before it
bool notTheUsers(const QVariantMap &o, qint64 userChanged)
{
    return o.isEmpty() || o.value(QStringLiteral("changed")).toString().toLongLong() < userChanged;
}

} // namespace

class TstBtFragOrigin : public QObject {
    Q_OBJECT
    struct Setup {
        QString root, aSave, f0, f1, prof;
        Made pack;
    };
    // size0: file 0's size (2 MiB and 123 bytes: its last piece is shared with file 1)
    Setup make(const QString &name, qint64 size0 = 2 * 1024 * 1024 + 123)
    {
        Setup s;
        s.root = freshDir(name);
        s.pack = makeData(s.root + QStringLiteral("/src"), QStringLiteral("pack"),
                          {{QStringLiteral("a-big.bin"), size0}, {QStringLiteral("b-small.bin"), 40001}}, 711);
        s.aSave = s.root + QStringLiteral("/a-data");
        s.f0 = s.aSave + QStringLiteral("/pack/a-big.bin");
        s.f1 = s.aSave + QStringLiteral("/pack/b-small.bin");
        s.prof = s.root + QStringLiteral("/a");
        return s;
    }
    std::unique_ptr<Node> seedOf(const Setup &s)
    {
        auto seed = std::make_unique<Node>(s.root + QStringLiteral("/s"));
        seed->create();
        if (!seed->start() || addSeeding(*seed, s.pack) != s.pack.id) return nullptr;
        return seed;
    }
    // a downloads at 150 kB/s until file 0 has begun and has an origin
    bool begin(Node &a, const Setup &s, Node &seed)
    {
        a.create();
        if (!a.start()) return false;
        a.ctl->setRateLimits(150 * 1000, 0);
        QString err;
        if (a.be->addTorrent(QString(), s.pack.torrent, s.aSave, false, {}, &err) != s.pack.id) return false;
        a.ctl->addPeer(s.pack.id, seed.endpoint());
        if (!QTest::qWaitFor([&] { return a.snap(s.pack.id).files.value(0).done > 400 * 1000; }, 60000)) return false;
        return QTest::qWaitFor([&] { return !originOf(s.prof, s.pack.id, 0).isEmpty(); }, 40000);
    }

private slots:
    // the review's: the user writes into file 0 one second after the row was paused (libtorrent's last write to it); and
    // after file 0 was unticked. For the untick file 0 ends at a piece's end: no piece of it is shared with file 1,
    // which is still wanted (a shared piece is fetched for file 1 and written into file 0 after the untick: file 0 is
    // still being written then, the window the status file names)
    void writeBeforeSettle_data()
    {
        QTest::addColumn<QString>("how");
        QTest::newRow("pause") << QStringLiteral("pause");
        QTest::newRow("untick") << QStringLiteral("untick");
        // [frag-611] the untick, then the rest of a block in flight comes at 200 B/s: libtorrent's count of the file grows
        // (file_progress counts the bytes received of a requested block) while nothing is written. That growth is not a
        // write: the user's write in it is somebody else's (found under load in the untick row)
        QTest::newRow("trickle") << QStringLiteral("trickle");
    }
    void writeBeforeSettle()
    {
        QFETCH(QString, how);
        const bool untick = how != QLatin1String("pause");
        Setup s = untick ? make(QStringLiteral("frag-settle-") + how, 2 * 1024 * 1024)
                                                 : make(QStringLiteral("frag-settle-") + how);
        auto seed = seedOf(s);
        QVERIFY(seed);
        Node a(s.prof, /*limitLan*/ true);
        QVERIFY2(begin(a, s, *seed), "file 0 did not begin, or no origin");
        if (how == QLatin1String("pause")) {
            a.be->pauseTorrent(s.pack.id);
            QVERIFY(QTest::qWaitFor([&] { return a.snap(s.pack.id).paused; }, 10000));
        } else {
            if (how == QLatin1String("trickle")) a.ctl->setRateLimits(200, 0);
            a.be->setWantedFiles(s.pack.id, {1});
            QVERIFY(QTest::qWaitFor([&] { return a.snap(s.pack.id).files.value(0).priority == 0; }, 10000));
            // blocks asked for before the untick still come for a few seconds (libtorrent does not take its requests
            // back): libtorrent's last write is when the file's change time stood still for 1 s
            qint64 last = changedOf(s.f0);
            QElapsedTimer still;
            still.start();
            QElapsedTimer all;
            all.start();
            const qint64 stillMs = how == QLatin1String("trickle") ? 2000 : 1000;
            while (still.elapsed() < stillMs && all.elapsed() < 30000) {
                QTest::qWait(50);
                if (const qint64 c = changedOf(s.f0); c != last) {
                    last = c;
                    still.restart();
                }
            }
            qInfo("libtorrent's last write to file 0: %lld ms after the untick", qint64(all.elapsed() - stillMs));
        }
        QTest::qWait(how == QLatin1String("pause") ? 1000 : 0);
        QVERIFY(pokeFile(s.f0, 100, QByteArray("the user's bytes")));
        const qint64 user = changedOf(s.f0);
        QTest::qWait(8000);   // the looks after it (every 2 s), a settle
        // [frag-611] a block that was in flight at the untick and is written after the user's write moves the change time
        // again: libtorrent wrote the file after the user then, and the two writes are not told apart (the limit the
        // status file names: a write while libtorrent still writes the file is taken for libtorrent's)
        const qint64 atClose = changedOf(s.f0);
        a.plugin->stop();   // the close writes what is noted
        const QVariantMap o = originOf(s.prof, s.pack.id, 0);
        qInfo() << how << "- the user's write at" << user << "noted" << o.value(QStringLiteral("changed")).toString() << "origin kept:" << !o.isEmpty()
                << "change time before the close" << atClose;
        if (untick && atClose != user)
            QSKIP("libtorrent wrote file 0 after the user's write (a block asked for before the untick): not told apart, by design");
        QVERIFY2(notTheUsers(o, user), "a write one second after libtorrent's last one is noted as libtorrent's own");
    }

    // the review's: OctoMX is closed while file 0 is being written; the user writes into it while OctoMX is closed
    void writeWhileClosed()
    {
        Setup s = make(QStringLiteral("frag-closed"));
        auto seed = seedOf(s);
        QVERIFY(seed);
        {
            Node a(s.prof, /*limitLan*/ true);
            QVERIFY2(begin(a, s, *seed), "file 0 did not begin, or no origin");
            a.plugin->stop();   // closed while it is written
        }
        const QVariantMap atClose = originOf(s.prof, s.pack.id, 0);
        qInfo() << "at the close:" << QJsonDocument::fromVariant(atClose).toJson(QJsonDocument::Compact);
        QCOMPARE(atClose.value(QStringLiteral("still")).toString(), QStringLiteral("1"));   // settled at the close
        QCOMPARE(atClose.value(QStringLiteral("changed")).toString().toLongLong(), changedOf(s.f0));   // libtorrent's last write
        seed.reset();   // nothing more comes
        QTest::qWait(1100);
        QVERIFY(pokeFile(s.f0, 100, QByteArray("written while OctoMX was closed")));
        const qint64 user = changedOf(s.f0);
        Node a(s.prof, /*limitLan*/ true);
        a.create();
        QVERIFY(a.start());
        QVERIFY(QTest::qWaitFor([&] { return a.snap(s.pack.id).hasMetadata; }, 20000));
        QTest::qWait(6000);   // first looks, a settle
        a.plugin->stop();
        const QVariantMap o = originOf(s.prof, s.pack.id, 0);
        qInfo() << "the user's write at" << user << "noted" << QJsonDocument::fromVariant(o).toJson(QJsonDocument::Compact);
        QVERIFY2(notTheUsers(o, user), "a write made while OctoMX was closed is noted as libtorrent's own");
        QVERIFY2(o.isEmpty(), "the origin of a file changed while OctoMX was closed is kept");
    }

    // what the close keeps: closed while file 0 is being written, nobody writes while closed, the seeder is back: the
    // origin stays over the restart, and what libtorrent writes after the start is its own
    void keptOverClose()
    {
        Setup s = make(QStringLiteral("frag-kept"));
        auto seed = seedOf(s);
        QVERIFY(seed);
        {
            Node a(s.prof, /*limitLan*/ true);
            QVERIFY2(begin(a, s, *seed), "file 0 did not begin, or no origin");
            a.plugin->stop();
        }
        const QVariantMap atClose = originOf(s.prof, s.pack.id, 0);
        QCOMPARE(atClose.value(QStringLiteral("still")).toString(), QStringLiteral("1"));
        Node a(s.prof, /*limitLan*/ true);
        a.create();
        QVERIFY(a.start());
        a.ctl->setRateLimits(150 * 1000, 0);
        a.ctl->addPeer(s.pack.id, seed->endpoint());
        const qint64 doneAtStart = qint64(atClose.value(QStringLiteral("prog")).toString().toLongLong());
        QVERIFY2(QTest::qWaitFor([&] { return a.snap(s.pack.id).files.value(0).done > doneAtStart + 200 * 1000; }, 60000), "no more of file 0");
        a.be->pauseTorrent(s.pack.id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(s.pack.id).paused; }, 10000));
        QTest::qWait(3000);
        a.plugin->stop();
        const QVariantMap o = originOf(s.prof, s.pack.id, 0);
        qInfo() << "after the restart:" << QJsonDocument::fromVariant(o).toJson(QJsonDocument::Compact);
        QVERIFY2(!o.isEmpty(), "the origin did not survive the close");
        QCOMPARE(o.value(QStringLiteral("changed")).toString().toLongLong(), changedOf(s.f0));
        QVERIFY(o.value(QStringLiteral("changed")).toString().toLongLong() > atClose.value(QStringLiteral("changed")).toString().toLongLong());
    }

    // OctoMX ended without closing (a kill, a power cut): the record holds an origin that was not settled. At the start
    // it stays only if the file is unchanged since the change time written
    void notSettledAtStart()
    {
        Setup s = make(QStringLiteral("frag-killed"));
        auto seed = seedOf(s);
        QVERIFY(seed);
        {
            Node a(s.prof, /*limitLan*/ true);
            QVERIFY2(begin(a, s, *seed), "file 0 did not begin, or no origin");
            QVERIFY(QTest::qWaitFor([&] { return !originOf(s.prof, s.pack.id, 1).isEmpty(); }, 30000));
            a.plugin->stop();
        }
        seed.reset();
        // as a kill leaves it: both not settled (file 1 is unchanged since its note)
        QJsonObject rec = readJson(recordPath(s.prof, s.pack.id));
        QJsonObject origins = rec.value(QStringLiteral("origins")).toObject();
        for (const QString &k : origins.keys()) {
            QJsonObject o = origins.value(k).toObject();
            o.insert(QStringLiteral("still"), QStringLiteral("0"));
            o.remove(QStringLiteral("prog"));
            origins.insert(k, o);
        }
        rec.insert(QStringLiteral("origins"), origins);
        {
            QFile f(recordPath(s.prof, s.pack.id));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(rec).toJson());
        }
        QTest::qWait(1100);
        QVERIFY(pokeFile(s.f0, 100, QByteArray("written while OctoMX did not run")));
        Node a(s.prof, /*limitLan*/ true);
        a.create();
        QVERIFY(a.start());
        QVERIFY(QTest::qWaitFor([&] { return a.snap(s.pack.id).hasMetadata; }, 20000));
        QTest::qWait(3000);
        a.plugin->stop();
        QVERIFY2(originOf(s.prof, s.pack.id, 0).isEmpty(), "a file changed after an end without the close keeps its origin");
        const QVariantMap o1 = originOf(s.prof, s.pack.id, 1);
        QVERIFY2(!o1.isEmpty(), "an unchanged file lost its origin");
        QCOMPARE(o1.value(QStringLiteral("still")).toString(), QStringLiteral("1"));
    }

    // [stay-612] libtorrent's count of file 0 goes down by a block right after a note (MX_TEST_ORIGIN_DIP: as when it asks
    // for blocks again that it had counted as written, seen at an untick) while it goes on writing the file: its writes
    // are its own, the origin stays (before, the file lost it: "changed by another program")
    void countTakenBack()
    {
        Setup s = make(QStringLiteral("frag-dip"));
        auto seed = seedOf(s);
        QVERIFY(seed);
        Node a(s.prof, /*limitLan*/ true);
        QVERIFY2(begin(a, s, *seed), "file 0 did not begin, or no origin");
        qputenv("MX_TEST_ORIGIN_DIP", "0");
        const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_ORIGIN_DIP"); });
        const qint64 done0 = a.snap(s.pack.id).files.value(0).done;
        QVERIFY2(QTest::qWaitFor([&] { return a.snap(s.pack.id).files.value(0).done > done0 + 600 * 1000; }, 60000), "no more of file 0");
        a.be->pauseTorrent(s.pack.id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(s.pack.id).paused; }, 10000));
        QTest::qWait(3000);
        a.plugin->stop();
        const QVariantMap o = originOf(s.prof, s.pack.id, 0);
        qInfo() << "after the count went down:" << QJsonDocument::fromVariant(o).toJson(QJsonDocument::Compact);
        QVERIFY2(!o.isEmpty(), "libtorrent's writes after its count went down were taken for another program's");
        QCOMPARE(o.value(QStringLiteral("changed")).toString().toLongLong(), changedOf(s.f0));
    }

    // the file systems whose change time counts (mx::FileIdentity::ctimeTrusted): the test folder's, and the seam
    void changeTimeTrusted()
    {
        const QString p = freshDir(QStringLiteral("frag-trust")) + QStringLiteral("/Sample Show.bin");
        makeFile(p, 1000, 3);
        const mx::FileIdentity id = mx::fileIdentityOf(p);
        QVERIFY(id.known);
        qInfo("the test folder's file system keeps a real change time: %s", id.ctimeTrusted ? "yes" : "no");
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN)
        QVERIFY2(id.ctimeTrusted, "the test folder is on ext4 (Linux) or NTFS (Windows, wine)");
#endif
#ifdef MX_FILE_IDENTITY_TEST_HOOKS
        mx::setTestUntrustedChangeTimes(true);
        const bool seam = mx::fileIdentityOf(p).ctimeTrusted;
        mx::setTestUntrustedChangeTimes(false);
        QVERIFY(!seam);
#endif
    }
};

QTEST_GUILESS_MAIN(TstBtFragOrigin)
#include "tst_bt_frag_origin.moc"
