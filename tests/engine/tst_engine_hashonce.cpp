// SPDX-License-Identifier: GPL-3.0-or-later
// [hash-1] issue #16: files of a shared folder that are hashed already, then a torrent is added for
// them (real libtorrent, offline on 127.0.0.1). The torrent check reads them (it must), the library
// does not: an unchanged file is never read twice for its hashes; a changed one is hashed again.
#include <QtTest/QTest>

#include "bt_node.h"
#include "engine_env.h"

using namespace mx;
using namespace mx::etest;

namespace {
void writeFile(const QString &path, const QByteArray &data, const QDateTime &mtime)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(data), qint64(data.size()));
    f.flush();
    QVERIFY(f.setFileTime(mtime, QFileDevice::FileModificationTime));
}
// a .torrent of `path`, made by a node of its own from a copy with the same name
QString makeTorrent(BtNode &n, const QString &path, QString *id)
{
    QSignalSpy ready(n.ev, &BitTorrentEvents::seedReady);
    QString err;
    if (!n.be->seedLocalFile(path, &err)) return {};
    if (!QTest::qWaitFor([&] { return !ready.isEmpty(); }, 60000)) return {};
    *id = ready.first().at(1).toString();
    const QString f = n.profile + QStringLiteral("/bt/torrents/") + *id + QStringLiteral(".torrent");
    return QTest::qWaitFor([&] { return QFileInfo(f).size() > 0; }, 10000) ? f : QString();
}
} // namespace

class TstEngineHashOnce : public QObject {
    Q_OBJECT
private slots:
    // the engine tells the library when hashing has to give way (issue #10)
    void engineTellsItsLoad()
    {
        Env env(QStringLiteral("hashonce-load"), true);
        FakeTorrentBackend be;
        be.checking = true;
        const QByteArray data = randomBytes(4 * 1024 * 1024, 9);
        const QString tid = be.makeTorrent(QStringLiteral("load.bin"), {{QStringLiteral("load.bin"), data}}, 64 * 1024);
        be.known[tid].peerPiecesPerTick = 1;
        be.known[tid].peers = 1;
        env.engineUp(&be);
        QCOMPARE(env.library->engineLoad(), HashGate::Load::None);
        const QString id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:%1&dn=load.bin").arg(tid));
        QTRY_COMPARE_WITH_TIMEOUT(env.library->engineLoad(), HashGate::Load::Check, 20000);
        be.checking = false;
        QTRY_COMPARE_WITH_TIMEOUT(env.library->engineLoad(), HashGate::Load::Downloads, 20000);
        QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
        QTRY_COMPARE_WITH_TIMEOUT(env.library->engineLoad(), HashGate::Load::None, 20000);
    }
    void torrentForHashedFiles_data()
    {
        QTest::addColumn<bool>("prealloc");
        QTest::addColumn<QString>("spelling");
        QTest::newRow("as shared") << false << QString();
        QTest::newRow("preallocated") << true << QString();
        QTest::newRow("another spelling") << false << QStringLiteral("other");
    }
    void torrentForHashedFiles()
    {
        QFETCH(bool, prealloc);
        QFETCH(QString, spelling);
        Env env(QStringLiteral("hashonce-") + QString::number(int(prealloc)) + spelling, true);
        const QString share = env.root + QStringLiteral("/Share");
        const QDateTime old = QDateTime::currentDateTime().addDays(-30);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        QStringList torrents, ids;
        for (int i = 0; i < 3; ++i) {
            const QByteArray data = randomBytes(5 * 1024 * 1024 + i, 300 + i);
            const QString name = QStringLiteral("/Big_Buck_Bunny_%1.mkv").arg(i);
            writeFile(share + name, data, old);
            writeFile(env.root + QStringLiteral("/seed") + name, data, old);
            QString id;
            const QString t = makeTorrent(a, env.root + QStringLiteral("/seed") + name, &id);
            QVERIFY(!t.isEmpty());
            torrents << t;
            ids << id;
        }
        QString saveDir = share;
        if (!spelling.isEmpty()) {
#ifdef Q_OS_WIN
            saveDir = env.root + QStringLiteral("/SHARE");
#else
            saveDir = env.root + QStringLiteral("/link");
            QVERIFY(QFile::link(share, saveDir));
#endif
        }
        BtNode b(env.root + QStringLiteral("/nodeB"), true);
        b.settings.setValue(QString(keys::bt::Preallocate), prealloc);
        QVERIFY(b.start());
        env.library->addFolder(share, true);
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        QVERIFY(env.library->waitIdle(60000));
        QCOMPARE(env.library->hashRuns(), 3);

        for (int i = 0; i < 3; ++i) {
            DownloadRequest r;
            r.uri = torrents.at(i);
            r.saveDir = saveDir;
            r.ifExists = int(IfExists::UseMine);   // [ask-612] the files there are taken up (a new name is the default)
            const QString id = env.engine->download(r);
            QVERIFY(!id.isEmpty());
            QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
            qInfo() << env.info(id).savePath << "mtime kept:"
                    << (QFileInfo(env.info(id).savePath).lastModified() < QDateTime::currentDateTime().addDays(-1));
        }
        QTest::qWait(5000);   // the rescan after the files are released (3 s debounce)
        QVERIFY(env.library->waitIdle(60000));
        QCOMPARE(env.library->hashRuns(), 3);
        QCOMPARE(env.library->sharedFiles().size(), 3);
    }
};

QTEST_GUILESS_MAIN(TstEngineHashOnce)
#include "tst_engine_hashonce.moc"
