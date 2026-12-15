// SPDX-License-Identifier: GPL-3.0-or-later
// [parent-files] the file list of a torrent for "Files Of This Torrent..." (NetworkPlugin::requestTorrentFiles,
// src/net/bt/bt_probe.cpp): the metadata-only fetch from a loopback seeder (not one byte of file data, nothing on the
// disk, not in the torrents, gone from the session afterwards, the download that follows starts with it), no answer
// within the limit, Cancel, at most three at once, "Only over I2P" (the I2P session, nothing in the open one), the
// .torrent of a web index (and another torrent at that address is refused). [probe-604] A torrent of ours with the same
// info hash as a running fetch: it waits for the fetch to leave, what the user does meanwhile (remove, pause, a choice of
// files, closing the program) is kept, a library seed of a batch runs after the fetch.
#include <QtCore/QDirIterator>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QScopeGuard>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QtTest>

#include "bt_plugin_impl.h"
#include "bt_test_util.h"

using namespace bttest;

namespace {
class TinyHttp : public QTcpServer {
public:
    QByteArray body;
    int served = 0;
    TinyHttp()
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, s, [this, s] {
                    if (!s->readAll().contains("\r\n\r\n")) return;
                    ++served;
                    s->write("HTTP/1.1 200 OK\r\nContent-Type: application/x-bittorrent\r\nConnection: close\r\nContent-Length: "
                             + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                    s->disconnectFromHost();
                });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
    }
};

struct Answer {
    quint32 token = 0;
    mx::FileHashes h;
    QString name;
    QList<mx::BundleFile> files;
    QString failure;
};

QByteArray randomId()
{
    QByteArray b(20, Qt::Uninitialized);
    for (char &c : b) c = char(QRandomGenerator::global()->generate());
    return b;
}

QStringList filesUnder(const QString &dir)
{
    QStringList out;
    QDirIterator it(dir, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) out << it.next().mid(dir.size() + 1);
    out.sort();
    return out;
}
} // namespace

class TstBtParent : public QObject {
    Q_OBJECT
    QList<Answer> m_answers;
    void listen(Node &n)
    {
        connect(n.plugin.get(), &mx::NetworkPlugin::torrentFilesAnswer, this,
                [this](quint32 t, const mx::FileHashes &h, const QString &name, const QList<mx::BundleFile> &files, const QString &failure) {
                    m_answers << Answer{t, h, name, files, failure};
                });
    }
    static mx::bt::BtPlugin *bt(Node &n) { return dynamic_cast<mx::bt::BtPlugin *>(n.plugin.get()); }
    Answer answerOf(quint32 token) const
    {
        for (const Answer &a : m_answers)
            if (a.token == token) return a;
        return {};
    }
    bool answered(quint32 token) const { return answerOf(token).token == token; }

    // [probe-604] a seeder of a torrent of three files under root/share/<name>
    struct Seeded {
        QByteArray tor;
        QString id;
        int second = -1;   // the index of "two.bin" in the torrent
    };
    static Seeded seedBundle(Node &a, const QString &root, const QString &name, quint32 salt)
    {
        Seeded s;
        const QString bundle = root + QStringLiteral("/share/") + name;
        makeFile(bundle + QStringLiteral("/one.bin"), 400 * 1024 + 7, salt);
        makeFile(bundle + QStringLiteral("/two.bin"), 300 * 1024 + 3, salt + 1);
        makeFile(bundle + QStringLiteral("/three.bin"), 200 * 1024 + 1, salt + 2);
        s.tor = makeTorrent(bundle, 64 * 1024);
        s.id = infoHashOf(s.tor);
        lt::error_code ec;
        const lt::add_torrent_params p = lt::load_torrent_buffer(lt::span<char const>(s.tor.constData(), s.tor.size()), ec, lt::load_torrent_limits{});
        for (int i = 0; p.ti && i < p.ti->num_files(); ++i)
            if (QString::fromStdString(p.ti->layout().file_path(lt::file_index_t(i))).endsWith(QLatin1String("two.bin"))) s.second = i;
        QString err;
        if (a.be->addTorrent(QString(), s.tor, root + QStringLiteral("/share"), false, {}, &err) != s.id) return {};
        if (!QTest::qWaitFor([&] { return a.snap(s.id).finished; }, 30000)) return {};
        return s;
    }
    // a fetch of the file list that names no peer: it stays in the session until it is cancelled (or a torrent of ours
    // with the same info hash makes it leave)
    bool startProbe(Node &b, const QString &id, quint32 token)
    {
        bt(b)->setProbeLimitMs(60000);
        mx::TorrentFilesAsk ask;
        ask.token = token;
        ask.hashes.btih = QByteArray::fromHex(id.toLatin1());
        ask.swarm = true;
        b.plugin->requestTorrentFiles(ask);
        if (!QTest::qWaitFor([&] { return bt(b)->probesInSession() == 1; }, 5000)) return false;
        QTest::qWait(300);   // libtorrent has added it
        return true;
    }
    static QString recordOf(Node &n, const QString &id) { return n.profile + QStringLiteral("/bt/torrents/") + id + QStringLiteral(".json"); }
    // another node downloads the torrent from `from`: proof that `from` has it running
    static bool servedBy(Node &from, const QString &root, const QByteArray &tor, const QString &id, const QString &name)
    {
        Node c(root + QStringLiteral("/c-") + name);
        c.create();
        if (!c.start()) return false;
        QString err;
        if (c.be->addTorrent(QString(), tor, root + QStringLiteral("/c-dl-") + name, false, {}, &err) != id) return false;
        c.ctl->addPeer(id, from.endpoint());
        return QTest::qWaitFor([&] { return c.snap(id).finished; }, 30000);
    }

private slots:
    void initTestCase() { mx::registerMetaTypes(); }
    void init() { m_answers.clear(); }

    // the swarm gives the list; nothing else happens
    void probeFetchesOnlyTheList()
    {
        const QString root = freshDir(QStringLiteral("parent1"));
        const QString bundle = root + QStringLiteral("/share/Big Buck Bunny Extras");
        makeFile(bundle + QStringLiteral("/Big Buck Bunny.bin"), 3 * 1024 * 1024 + 7, 31);
        makeFile(bundle + QStringLiteral("/poster.bin"), 300 * 1024 + 3, 32);
        makeFile(bundle + QStringLiteral("/sub/notes.bin"), 70 * 1024 + 1, 33);
        const QByteArray tor = makeTorrent(bundle, 64 * 1024);
        const QString id = infoHashOf(tor);
        Node a(root + QStringLiteral("/a")), b(root + QStringLiteral("/b"));
        a.create();
        b.create();
        QVERIFY(a.start());
        QVERIFY(b.start());
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
        listen(b);
        const QStringList before = filesUnder(b.profile);
        mx::TorrentFilesAsk ask;
        ask.token = 11;
        ask.hashes.btih = QByteArray::fromHex(id.toLatin1());
        ask.name = QStringLiteral("Big Buck Bunny Extras");
        ask.links << QStringLiteral("magnet:?xt=urn:btih:%1&x.pe=%2").arg(id, a.endpoint());
        ask.swarm = true;
        QElapsedTimer clock;
        clock.start();
        b.plugin->requestTorrentFiles(ask);
        QCOMPARE(bt(b)->probesRunning(), 1);
        QVERIFY(QTest::qWaitFor([&] { return answered(11); }, 60000));
        const Answer got = answerOf(11);
        qInfo() << "list in" << clock.elapsed() << "ms";
        QVERIFY2(got.failure.isEmpty(), qPrintable(got.failure));
        QCOMPARE(got.h.btih, ask.hashes.btih);
        QCOMPARE(got.name, QStringLiteral("Big Buck Bunny Extras"));
        QCOMPARE(got.files.size(), 3);
        QStringList paths;
        for (const mx::BundleFile &f : got.files) paths << f.path;
        QVERIFY2(paths.contains(QStringLiteral("Big Buck Bunny Extras/sub/notes.bin")), qPrintable(paths.join(QLatin1Char(','))));
        // gone from the session, never a torrent of ours, nothing on the disk, no file data
        QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 0; }, 10000));
        QCOMPARE(bt(b)->probesRunning(), 0);
        QVERIFY(b.be->torrents().isEmpty());
        QVERIFY(b.added.isEmpty());
        QVERIFY(b.metadata.isEmpty());
        QCOMPARE(filesUnder(b.profile), before);
        QVERIFY(!QFileInfo::exists(b.profile + QStringLiteral("/bt/probe")));
        QTest::qWait(1500);   // the seeder's numbers of a second
        QCOMPARE(a.snap(id).uploadedSession, 0);
        // the download that follows starts with the metadata (the seeder is gone: it could not be fetched again)
        QVERIFY(bt(b)->hasProbeMetadata(id));
        a.destroy();
        const QString dl = root + QStringLiteral("/b-dl");
        QCOMPARE(b.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1").arg(id), {}, dl, true, {}, &err), id);
        QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(id).hasMetadata; }, 5000));
        QCOMPARE(b.be->snapshot(id).files.size(), 3);
        // a second ask is answered from what is kept, without the swarm
        m_answers.clear();
        ask.token = 12;
        ask.swarm = false;
        ask.links.clear();
        b.be->removeTorrent(id, false);
        QVERIFY(QTest::qWaitFor([&] { return b.be->torrents().isEmpty(); }, 10000));
        b.plugin->requestTorrentFiles(ask);
        QVERIFY(QTest::qWaitFor([&] { return answered(12); }, 2000));
        QCOMPARE(answerOf(12).files.size(), 3);
        QCOMPARE(bt(b)->probesRunning(), 0);
    }

    // no peer has it: the probe gives up after its limit and leaves the session; Cancel ends it at once
    void noAnswerAndCancel()
    {
        const QString root = freshDir(QStringLiteral("parent2"));
        Node b(root + QStringLiteral("/b"));
        b.create();
        QVERIFY(b.start());
        listen(b);
        bt(b)->setProbeLimitMs(1500);
        mx::TorrentFilesAsk ask;
        ask.token = 21;
        ask.hashes.btih = randomId();
        ask.swarm = true;
        b.plugin->requestTorrentFiles(ask);
        QVERIFY(QTest::qWaitFor([&] { return answered(21); }, 10000));
        QCOMPARE(answerOf(21).failure, QStringLiteral("No peer of the swarm sent the file list within 1 s."));
        QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 0; }, 10000));
        bt(b)->setProbeLimitMs(60000);
        ask.token = 22;
        ask.hashes.btih = randomId();
        b.plugin->requestTorrentFiles(ask);
        QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 1; }, 5000));
        b.plugin->cancelTorrentFiles(22);
        QCOMPARE(bt(b)->probesRunning(), 0);
        QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 0; }, 10000));
        QTest::qWait(300);
        QVERIFY(!answered(22));
        QVERIFY(b.be->torrents().isEmpty());
    }

    // Cancel and ask again in the same turn (the window closed and opened again, Try Again): the new fetch waits for the
    // cancelled one to leave the session, then runs; the list arrives
    void cancelThenAskAgain()
    {
        const QString root = freshDir(QStringLiteral("parent6"));
        Node a(root + QStringLiteral("/a")), b(root + QStringLiteral("/b"));
        a.create();
        b.create();
        QVERIFY(a.start());
        QVERIFY(b.start());
        listen(b);
        for (const int settle : {0, 1}) {   // cancelled before it is in the session, and after (a torrent each: a list
                                           // fetched once is kept and would answer the second ask without the swarm)
            const QString bundle = root + QStringLiteral("/share/Big Buck Bunny Stills %1").arg(settle);
            makeFile(bundle + QStringLiteral("/a.bin"), 300 * 1024 + 1, 61 + 2 * settle);
            makeFile(bundle + QStringLiteral("/b.bin"), 200 * 1024 + 3, 62 + 2 * settle);
            const QByteArray tor = makeTorrent(bundle, 64 * 1024);
            const QString id = infoHashOf(tor);
            QString err;
            QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
            QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
            mx::TorrentFilesAsk ask;
            ask.hashes.btih = QByteArray::fromHex(id.toLatin1());
            ask.links << QStringLiteral("magnet:?xt=urn:btih:%1&x.pe=%2").arg(id, a.endpoint());
            ask.swarm = true;
            m_answers.clear();
            mx::TorrentFilesAsk first = ask;   // names no peer: it cannot finish before it is cancelled
            first.links = {QStringLiteral("magnet:?xt=urn:btih:%1").arg(id)};
            first.token = 81 + 2 * settle;
            b.plugin->requestTorrentFiles(first);
            if (settle) {
                QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 1; }, 5000));
                QTest::qWait(300);   // libtorrent has added it
            }
            b.plugin->cancelTorrentFiles(first.token);
            ask.token = 82 + 2 * settle;
            b.plugin->requestTorrentFiles(ask);   // the same turn: the cancelled one has not left yet
            QVERIFY2(QTest::qWaitFor([&] { return answered(ask.token); }, 20000), "the second ask never ran");
            QVERIFY2(answerOf(ask.token).failure.isEmpty(), qPrintable(answerOf(ask.token).failure));
            QCOMPARE(answerOf(ask.token).files.size(), 2);
            QVERIFY(!answered(ask.token - 1));
            QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 0; }, 10000));
            QVERIFY(b.be->torrents().isEmpty());
        }
    }

    // [probe-604] a download asked for while a fetch of its file list runs waits for the fetch to leave the session; what
    // the user does meanwhile is kept: removed at once (nothing in the session, no record, no file)
    void downloadRemovedWhileBehindAFetch()
    {
        const QString root = freshDir(QStringLiteral("p604-remove"));
        Node a(root + QStringLiteral("/a")), b(root + QStringLiteral("/b"));
        a.create();
        b.create();
        QVERIFY(a.start());
        QVERIFY(b.start());
        const Seeded s = seedBundle(a, root, QStringLiteral("Big Buck Bunny Remove"), 101);
        QVERIFY(!s.id.isEmpty());
        listen(b);
        QVERIFY(startProbe(b, s.id, 201));
        const QString dl = root + QStringLiteral("/b-dl");
        QString err;
        QCOMPARE(b.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&x.pe=%2").arg(s.id, a.endpoint()), {}, dl, false, {}, &err), s.id);
        b.be->removeTorrent(s.id, true);   // the same turn: the fetch is still in the session
        b.plugin->cancelTorrentFiles(201);
        QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 0; }, 10000));
        QTest::qWait(2000);
        QVERIFY(!b.be->torrents().contains(s.id));
        QVERIFY2(!b.added.contains(s.id), "the removed download was added to the session");
        QVERIFY(!QFileInfo::exists(recordOf(b, s.id)));
        QVERIFY2(filesUnder(dl).isEmpty(), qPrintable(filesUnder(dl).join(QLatin1Char(','))));
    }

    // ... paused at once: it stays paused when it comes
    void downloadPausedWhileBehindAFetch()
    {
        const QString root = freshDir(QStringLiteral("p604-pause"));
        Node a(root + QStringLiteral("/a")), b(root + QStringLiteral("/b"));
        a.create();
        b.create();
        QVERIFY(a.start());
        QVERIFY(b.start());
        const Seeded s = seedBundle(a, root, QStringLiteral("Big Buck Bunny Pause"), 111);
        QVERIFY(!s.id.isEmpty());
        QVERIFY(startProbe(b, s.id, 211));
        QString err;
        QCOMPARE(b.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&x.pe=%2").arg(s.id, a.endpoint()), {}, root + QStringLiteral("/b-dl"),
                                  false, {}, &err), s.id);
        b.be->pauseTorrent(s.id);
        QVERIFY(QTest::qWaitFor([&] { return b.added.contains(s.id); }, 15000));
        QCOMPARE(bt(b)->probesInSession(), 0);
        b.ctl->addPeer(s.id, a.endpoint());
        QTest::qWait(3000);
        QVERIFY2(b.snap(s.id).paused, "the pause was lost");
        QCOMPARE(b.snap(s.id).totalDone, 0);
    }

    // ... a choice of files ("Choose the files first": added with nothing wanted, the choice sent after): applied
    void filesChosenWhileBehindAFetch()
    {
        const QString root = freshDir(QStringLiteral("p604-files"));
        Node a(root + QStringLiteral("/a")), b(root + QStringLiteral("/b"));
        a.create();
        b.create();
        QVERIFY(a.start());
        QVERIFY(b.start());
        const Seeded s = seedBundle(a, root, QStringLiteral("Big Buck Bunny Files"), 121);
        QVERIFY(!s.id.isEmpty() && s.second >= 0);
        QVERIFY(startProbe(b, s.id, 221));
        QString err;
        QCOMPARE(b.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&x.pe=%2").arg(s.id, a.endpoint()), {}, root + QStringLiteral("/b-dl"),
                                  false, {-1}, &err), s.id);
        b.be->setWantedFiles(s.id, {s.second});
        QVERIFY(QTest::qWaitFor([&] { return b.added.contains(s.id); }, 15000));
        b.ctl->addPeer(s.id, a.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return b.snap(s.id).files.size() == 3; }, 20000));
        QVERIFY(QTest::qWaitFor([&] { return b.snap(s.id).files.at(s.second).done == b.snap(s.id).files.at(s.second).size; }, 30000));
        const mx::TorrentSnapshot sn = b.snap(s.id);
        for (int i = 0; i < 3; ++i)
            QVERIFY2((sn.files.at(i).priority > 0) == (i == s.second), qPrintable(QStringLiteral("file %1 priority %2").arg(i).arg(sn.files.at(i).priority)));
    }

    // ... the program closed meanwhile: the download is there after the start, and runs
    void closedWhileBehindAFetch()
    {
        const QString root = freshDir(QStringLiteral("p604-close"));
        Node a(root + QStringLiteral("/a"));
        a.create();
        QVERIFY(a.start());
        const Seeded s = seedBundle(a, root, QStringLiteral("Big Buck Bunny Close"), 131);
        QVERIFY(!s.id.isEmpty());
        {
            Node b(root + QStringLiteral("/b"));
            b.create();
            QVERIFY(b.start());
            QVERIFY(startProbe(b, s.id, 231));
            QString err;
            QCOMPARE(b.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1").arg(s.id), {}, root + QStringLiteral("/b-dl"), false, {}, &err), s.id);
        }   // closed in the same turn
        Node b(root + QStringLiteral("/b"));
        b.create();
        QVERIFY(b.start());
        QVERIFY2(b.be->torrents().contains(s.id), "the download was lost");
        b.ctl->addPeer(s.id, a.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return b.snap(s.id).finished; }, 30000));
    }

    // a torrent of ours that starts by itself while a fetch of its file list runs: a restored torrent that waits for its
    // start time is in the worker's list, so no fetch starts for it; a library seed of a batch is not yet: it waits for
    // the fetch, runs after it, and stays when the fetch is cancelled
    void restoredTorrentWhileAFetchRuns()
    {
        const QString root = freshDir(QStringLiteral("p604-restored"));
        Node a(root + QStringLiteral("/a"));
        a.create();
        QVERIFY(a.start());
        const Seeded s = seedBundle(a, root, QStringLiteral("Big Buck Bunny Restored"), 141);
        QVERIFY(!s.id.isEmpty());
        {
            Node b(root + QStringLiteral("/b"));   // seeds the same files in place
            b.create();
            QVERIFY(b.start());
            QString err;
            QCOMPARE(b.be->addTorrent(QString(), s.tor, root + QStringLiteral("/share"), false, {}, &err), s.id);
            QVERIFY(QTest::qWaitFor([&] { return b.snap(s.id).finished; }, 30000));
        }
        {   // it starts 3 s after the next start ([i2p-1] startAfter)
            QFile f(root + QStringLiteral("/b/bt/torrents/") + s.id + QStringLiteral(".json"));
            QVERIFY(f.open(QIODevice::ReadOnly));
            QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
            f.close();
            o.insert(QStringLiteral("startAfter"), QDateTime::currentMSecsSinceEpoch() + 3000);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(o).toJson());
        }
        Node b(root + QStringLiteral("/b"));
        b.create();
        QVERIFY(b.start());
        listen(b);
        // the program does not fetch the list of a torrent it has; asked all the same, the worker refuses a fetch for a
        // torrent of its list that is not in the session yet (Worker::startProbe), so the two never meet
        bt(b)->setProbeOwnTorrentsForTests(true);
        mx::TorrentFilesAsk ask;
        ask.token = 241;
        ask.hashes.btih = QByteArray::fromHex(s.id.toLatin1());
        ask.swarm = true;
        b.plugin->requestTorrentFiles(ask);
        QVERIFY(QTest::qWaitFor([&] { return answered(241); }, 5000));
        QCOMPARE(answerOf(241).failure, QStringLiteral("The swarm could not be asked: the torrent is in the list"));
        QCOMPARE(bt(b)->probesInSession(), 0);
        QVERIFY(QTest::qWaitFor([&] { return b.added.contains(s.id); }, 15000));   // started at its time
        a.destroy();   // b is the only one that has it
        QVERIFY2(servedBy(b, root, s.tor, s.id, QStringLiteral("restored")), "the torrent did not run after the fetch");
    }

    void librarySeedWhileAFetchRuns()
    {
        const QString root = freshDir(QStringLiteral("p604-library"));
        const QString path = root + QStringLiteral("/lib/Big Buck Bunny poster.bin");
        makeFile(path, 500 * 1024 + 9, 151);
        mx::SharedFile f;
        f.path = path;
        f.name = QFileInfo(path).fileName();
        f.size = QFileInfo(path).size();
        QString id;
        {
            Node b(root + QStringLiteral("/b"));
            b.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
            b.create();
            QVERIFY(b.start());
            b.plugin->setSharedFiles({f});
            QVERIFY(QTest::qWaitFor([&] { return !b.seeded.isEmpty(); }, 30000));
            id = b.seeded.cbegin().value();
        }
        QFile tf(root + QStringLiteral("/b/bt/torrents/") + id + QStringLiteral(".torrent"));
        QVERIFY(tf.open(QIODevice::ReadOnly));
        const QByteArray tor = tf.readAll();
        qputenv("MX_TEST_LIBRARY_BATCH_DELAY_MS", "2500");   // the seed comes 2.5 s after the start
        auto unset = qScopeGuard([] { qunsetenv("MX_TEST_LIBRARY_BATCH_DELAY_MS"); });
        Node b(root + QStringLiteral("/b"));
        b.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        b.create();
        b.plugin->setSharedFiles({f});
        QVERIFY(b.start());
        listen(b);
        bt(b)->setProbeOwnTorrentsForTests(true);   // (as above)
        QVERIFY(startProbe(b, id, 251));
        // the batch comes at 2.5 s: the seed waits, the fetch is made to leave, then the seed is added
        QVERIFY2(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 0; }, 8000), "the fetch stayed beside the seed");
        b.plugin->cancelTorrentFiles(251);
        QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 0; }, 10000));
        qunsetenv("MX_TEST_LIBRARY_BATCH_DELAY_MS");
        QVERIFY2(servedBy(b, root, tor, id, QStringLiteral("library")), "the library seed did not run after the fetch");
    }

    // at most three at once, the others wait their turn; a torrent asked for by two windows is fetched once
    void boundedNumber()
    {
        const QString root = freshDir(QStringLiteral("parent3"));
        Node b(root + QStringLiteral("/b"));
        b.create();
        QVERIFY(b.start());
        QList<mx::TorrentFilesAsk> asks;
        for (int i = 0; i < 5; ++i) {
            mx::TorrentFilesAsk ask;
            ask.token = 31 + i;
            ask.hashes.btih = randomId();
            ask.swarm = true;
            b.plugin->requestTorrentFiles(ask);
            asks << ask;
        }
        QCOMPARE(bt(b)->probesRunning(), mx::bt::BtPlugin::kMaxProbes);
        QCOMPARE(bt(b)->probesWaiting(), 2);
        mx::TorrentFilesAsk again = asks.first();
        again.token = 40;
        b.plugin->requestTorrentFiles(again);
        QCOMPARE(bt(b)->probesRunning(), 3);
        QCOMPARE(bt(b)->probesWaiting(), 2);
        b.plugin->cancelTorrentFiles(31);   // the other window still waits for that torrent
        QCOMPARE(bt(b)->probesRunning(), 3);
        b.plugin->cancelTorrentFiles(40);   // nobody waits: the next one starts
        QCOMPARE(bt(b)->probesRunning(), 3);
        QCOMPARE(bt(b)->probesWaiting(), 1);
        for (quint32 t : {32u, 33u, 34u, 35u}) b.plugin->cancelTorrentFiles(t);
        QCOMPARE(bt(b)->probesRunning(), 0);
        QCOMPARE(bt(b)->probesWaiting(), 0);
        QVERIFY(QTest::qWaitFor([&] { return bt(b)->probesInSession() == 0; }, 10000));
    }

    // "Only over I2P" for new torrents: the probe runs in the I2P session, the open one asks nobody; no .torrent from the web
    void onlyOverI2p()
    {
        const QString root = freshDir(QStringLiteral("parent4"));
        Node b(root + QStringLiteral("/b"));
        b.settings.setValue(QString(mx::keys::i2p::TorrentMode), QStringLiteral("only"));
        b.create();
        QVERIFY(b.start());
        listen(b);
        TinyHttp http;
        QVERIFY(http.listen(QHostAddress::LocalHost));
        mx::TorrentFilesAsk ask;
        ask.token = 51;
        ask.hashes.btih = randomId();
        ask.torrentUrls << QStringLiteral("http://127.0.0.1:%1/x.torrent").arg(http.serverPort());
        b.plugin->requestTorrentFiles(ask);   // the cheap way: the web is not asked
        QTest::qWait(500);
        QCOMPARE(http.served, 0);
        ask.swarm = true;
        b.plugin->requestTorrentFiles(ask);
        QCOMPARE(bt(b)->probesRunning(), 0);
        QVERIFY(bt(b)->hiddenPlugin());
        QCOMPARE(bt(b)->hiddenPlugin()->probesRunning(), 1);
        QCOMPARE(bt(b)->probesInSession(), 0);
        b.plugin->cancelTorrentFiles(51);
        QCOMPARE(bt(b)->hiddenPlugin()->probesRunning(), 0);
    }

    // the .torrent of a web index: its list; another torrent at that address is refused
    void torrentFileAddress()
    {
        const QString root = freshDir(QStringLiteral("parent5"));
        makeFile(root + QStringLiteral("/share/Ubuntu Sample/a.bin"), 200 * 1024, 41);
        makeFile(root + QStringLiteral("/share/Ubuntu Sample/b.bin"), 100 * 1024, 42);
        makeFile(root + QStringLiteral("/share/other.bin"), 100 * 1024, 43);
        TinyHttp http;
        http.body = makeTorrent(root + QStringLiteral("/share/Ubuntu Sample"), 64 * 1024);
        QVERIFY(http.listen(QHostAddress::LocalHost));
        const QString id = infoHashOf(http.body);
        Node b(root + QStringLiteral("/b"));
        b.create();
        QVERIFY(b.start());
        listen(b);
        const QStringList before = filesUnder(b.profile);
        mx::TorrentFilesAsk ask;
        ask.token = 61;
        ask.hashes.btih = QByteArray::fromHex(id.toLatin1());
        ask.torrentUrls << QStringLiteral("http://127.0.0.1:%1/x.torrent").arg(http.serverPort());
        b.plugin->requestTorrentFiles(ask);
        QVERIFY(QTest::qWaitFor([&] { return answered(61); }, 15000));
        QVERIFY2(answerOf(61).failure.isEmpty(), qPrintable(answerOf(61).failure));
        QCOMPARE(answerOf(61).files.size(), 2);
        QCOMPARE(filesUnder(b.profile), before);
        QVERIFY(b.be->torrents().isEmpty());
        // the address gives another torrent
        http.body = makeTorrent(root + QStringLiteral("/share/other.bin"), 64 * 1024);
        ask.token = 62;
        ask.hashes.btih = randomId();
        b.plugin->requestTorrentFiles(ask);
        QVERIFY(QTest::qWaitFor([&] { return answered(62); }, 15000));
        QCOMPARE(answerOf(62).failure, QStringLiteral("The .torrent file could not be fetched: it is another torrent"));
        QVERIFY(answerOf(62).files.isEmpty());
    }
};

QTEST_MAIN(TstBtParent)
#include "tst_bt_parent.moc"
