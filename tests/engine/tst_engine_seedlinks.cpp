// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine test [iss-9]: the shared files seeded as torrents (bt/seedLibrary) are linked with the
// library's hashes (HashLinksDao) with one lookup per file. Going through the library's whole list for
// every seeded file made adding a library of N files cost N * N; the test counts the library entries that
// were gone through instead of timing it.
#include <QtTest/QtTest>

#include "core/dao.h"
#include "engine_env.h"

using namespace mx;
using namespace mx::etest;

namespace {
// the bt plugin's event object has seedReady(path, id) (BitTorrentEvents); the engine connects it by name
class SeedEvents : public TorrentEvents {
    Q_OBJECT
public:
    using TorrentEvents::TorrentEvents;
signals:
    void seedReady(const QString &path, const QString &id);
};

class SeedBackend : public FakeTorrentBackend {
public:
    SeedEvents *seeds = new SeedEvents(this);
    QObject *torrentEvents() override { return seeds; }
};
} // namespace

class TstEngineSeedLinks : public QObject {
    Q_OBJECT
private slots:
    void linkingTheLibraryLooksUpEachFile()
    {
        const int n = 300;
        Env env(QStringLiteral("seedlinks"), true);
        const QString dir = env.root + QStringLiteral("/lib");
        QDir().mkpath(dir);
        for (int i = 0; i < n; ++i) {
            QFile f(QStringLiteral("%1/file%2.bin").arg(dir).arg(i, 4, 10, QLatin1Char('0')));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray(3000 + i, char(i & 0x7f)) + QByteArray::number(i));
        }
        SeedBackend be;
        env.engineUp(&be);
        env.library->addFolder(dir, true);
        QVERIFY(env.library->waitIdle(120000));
        const QList<SharedFile> files = env.library->files();
        QCOMPARE(int(files.size()), n);

        const qint64 before = env.library->entriesListed();
        QHash<QString, QByteArray> btih;
        for (const SharedFile &f : files) {
            const QByteArray id = QCryptographicHash::hash(f.path.toUtf8(), QCryptographicHash::Sha1);
            btih.insert(f.path, id);
            emit be.seeds->seedReady(f.path, QString::fromLatin1(id.toHex()));
        }
        const qint64 listed = env.library->entriesListed() - before;
        qInfo("%d seeded files: %lld library entries gone through (one list per file: %d)", n, static_cast<long long>(listed), n * n);
        QVERIFY2(listed <= n, qPrintable(QString::number(listed)));

        // and every one of them is linked: its info-hash leads to its other hashes
        HashLinksDao links(env.db.get());
        for (const SharedFile &f : files) {
            FileHashes h;
            h.btih = btih.value(f.path);
            const FileHashes all = links.expand(h);
            QCOMPARE(all.ed2k, f.hashes.ed2k);
            QCOMPARE(all.sha1, f.hashes.sha1);
        }
    }

    // [kad-4] RealCore::shutdown() closes the database right after the engine's shutdown and the event loop runs on
    // until the program ends: a seed whose torrent was made meanwhile (or a hash that finished) still arrives. It
    // ran the hash_links lookup on the closed database (a reporter's log at the update from 5.15 to 6.00:
    // "QSqlQuery::prepare: database not open", "query failed: Driver not loaded ... FROM hash_links WHERE ed2k=? OR
    // aich=? OR sha1=? OR tth=? OR sha256=? OR (btih=? AND bt_index=?)"). After the shutdown it is left alone; the
    // next start seeds the file again and links it then.
    void seedAfterShutdownRunsNoQuery()
    {
        Env env(QStringLiteral("seedlinks-late"), true);
        const QString dir = env.root + QStringLiteral("/lib");
        QDir().mkpath(dir);
        {
            QFile f(dir + QStringLiteral("/quillmarsh-late.bin"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray(70000, 'q'));
        }
        SeedBackend be;
        env.engineUp(&be);
        env.library->addFolder(dir, true);
        QVERIFY(env.library->waitIdle(60000));
        const QList<SharedFile> files = env.library->files();
        QCOMPARE(int(files.size()), 1);
        const QString id = QString::fromLatin1(QByteArray(20, '\x5a').toHex());

        env.engine->shutdown();
        env.db->close();   // as RealCore::shutdown() does next
        QTest::failOnWarning(QRegularExpression(QStringLiteral("query failed|database not open|Driver not loaded")));
        emit be.seeds->seedReady(files.first().path, id);
        QCoreApplication::processEvents();

        // a later start links it (the database open again, a new engine as at the next program start)
        QString err;
        QVERIFY2(env.db->open(env.root + QStringLiteral("/octomx.db"), &err), qPrintable(err));
        env.engineDown(true);
        env.engineUp(&be);
        emit be.seeds->seedReady(files.first().path, id);
        FileHashes h;
        h.btih = QByteArray(20, '\x5a');
        QCOMPARE(HashLinksDao(env.db.get()).expand(h).ed2k, files.first().hashes.ed2k);
    }
};

QTEST_GUILESS_MAIN(TstEngineSeedLinks)
#include "tst_engine_seedlinks.moc"
