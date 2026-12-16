// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine tests: one "profile": settings, database, upload tracker, optional library,
// plugins and a DownloadEngine that can be torn down and rebuilt on the same profile.
#pragma once

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlQuery>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include <cstdlib>
#include <functional>
#include <memory>

#include "core/database.h"
#include "core/engine/engine.h"
#include "core/library.h"
#include "core/upload_tracker.h"
#include "engine_fakes.h"
#include "plugin_users.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "mxhash/ed2k.h"

namespace mx::etest {

// [small-611] The folder of this run: <MX_ENGINE_TEST_DIR, else engine-test-data beside the test>/run-<pid>-<ms>, so that
// two runs of the same tests at once (two ctest runs of one build, copies under load) never share or delete each
// other's files. A child process of the test gets its parent's folder (MX_ENGINE_TEST_RUN, inherited). The run that
// made the folder removes it when it ends (MX_ENGINE_TEST_KEEP=1 keeps it to look at), and a folder of an earlier run
// that is older than 3 hours (a run that was killed) goes at the start of the next one.
inline QString testRoot()
{
    static const QString root = [] {
        QString base = qEnvironmentVariable("MX_ENGINE_TEST_DIR");
        if (base.isEmpty()) base = QCoreApplication::applicationDirPath() + QStringLiteral("/engine-test-data");
        base = QDir::cleanPath(QDir::fromNativeSeparators(base));
        QString run = qEnvironmentVariable("MX_ENGINE_TEST_RUN");
        if (run.isEmpty()) {
            run = QStringLiteral("run-%1-%2").arg(QCoreApplication::applicationPid()).arg(QDateTime::currentMSecsSinceEpoch());
            qputenv("MX_ENGINE_TEST_RUN", run.toUtf8());
            const QDateTime old = QDateTime::currentDateTimeUtc().addSecs(-3 * 3600);
            for (const QFileInfo &fi : QDir(base).entryInfoList({QStringLiteral("run-*")}, QDir::Dirs | QDir::NoDotAndDotDot))
                if (fi.lastModified().toUTC() < old) QDir(fi.absoluteFilePath()).removeRecursively();
            static QString mine;
            mine = base + QLatin1Char('/') + run;
            if (!qEnvironmentVariableIsSet("MX_ENGINE_TEST_KEEP"))
                std::atexit([] { QDir(mine).removeRecursively(); });
        }
        const QString d = base + QLatin1Char('/') + run;
        QDir().mkpath(d);
        return d;
    }();
    QDir().mkpath(root);
    return root;
}

inline QByteArray readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

inline engine::Tuning fastTuning()
{
    engine::Tuning t;
    t.requestTimeoutMs = 3000;
    t.slowForMs = 1500;
    t.slowHoldMs = 3000;
    t.reservationIdleMs = 1500;
    t.reservationMaxMs = 20000;
    t.sourceRetryBaseMs = 300;
    t.persistIntervalMs = 300;
    t.findSourcesBaseMs = 60000;
    return t;
}

// [audit-611] a new profile's clock counts what is older than its first start from that start (mx/profile_clock.h): its
// kept entry made as a profile's that has had its clock for long
inline void asRunningProfile(const QString &dbPath)
{
    const QString conn = QStringLiteral("asRunningProfile");
    {
        QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
        d.setDatabaseName(dbPath);
        QVERIFY(d.open());
        const QByteArray w = QByteArray::number(ProfileClock::wallMs());
        QSqlQuery q(d);
        q.prepare(QStringLiteral("UPDATE kv SET value=? WHERE ns='profileClock' AND key='clock'"));
        q.addBindValue(w + ' ' + w + ' ' + w + " 0");
        QVERIFY(q.exec() && q.numRowsAffected() == 1);
        d.close();
    }
    QSqlDatabase::removeDatabase(conn);
}

class Env {
public:
    // keep: the folder of an earlier run stays ([iss-12] a child process left it there)
    explicit Env(const QString &name, bool withLibrary = false, bool keep = false) : withLibrary(withLibrary)
    {
        root = testRoot() + QLatin1Char('/') + name;
        if (!keep) QDir(root).removeRecursively();
        QDir().mkpath(root);
        settings.setValue(QString(keys::transfers::IncomingDir), root + QStringLiteral("/incoming"));
        settings.setValue(QString(keys::transfers::IncompleteDir), root + QStringLiteral("/incomplete"));
        settings.setValue(QString(keys::transfers::MinFreeSpaceMB), 0);
        db = std::make_unique<Database>();
        QString err;
        QVERIFY2(db->open(root + QStringLiteral("/octomx.db"), &err), qPrintable(err));
        if (!keep) {   // [audit-611] a profile whose clock has run for a while: a stamp a test writes counts from its time
            db->close();
            asRunningProfile(root + QStringLiteral("/octomx.db"));
            db = std::make_unique<Database>();
            QVERIFY2(db->open(root + QStringLiteral("/octomx.db"), &err), qPrintable(err));
        }
        uploads = std::make_unique<UploadTracker>(&settings);
        if (withLibrary) library = std::make_unique<Library>(&settings, db.get());
    }
    ~Env()
    {
        engineDown(true);
        releasePlugins(this);
        if (library) library->stop(2000);
        library.reset();
        uploads.reset();
        if (db) db->close();
        qDeleteAll(plugins);
    }

    TestPlugin *addPlugin(Net net, int caps)
    {
        auto *p = new TestPlugin(net, caps);
        p->start();
        plugins << p;
        return p;
    }
    void engineUp(TorrentBackend *backend = nullptr, NetworkPlugin *torrentPlugin = nullptr)
    {
        EngineContext ctx;
        ctx.settings = &settings;
        ctx.db = db.get();
        ctx.library = library.get();
        ctx.uploads = uploads.get();
        for (NetworkPlugin *p : std::as_const(plugins)) ctx.plugins << p;
        for (NetworkPlugin *p : std::as_const(realPlugins)) ctx.plugins << p;   // [iss-47] round 3
        if (torrentPlugin && !ctx.plugins.contains(torrentPlugin)) ctx.plugins << torrentPlugin;
        ctx.torrents = backend;
        ctx.torrentPlugin = torrentPlugin;
        ctx.profileDir = root;
        engine = std::make_unique<DownloadEngine>(ctx);
        usePlugin(torrentPlugin, this, [this] { engineDown(true); });   // [eng-1] see plugin_users.h
        engine->setTuning(tuning);
        completed = std::make_unique<QSignalSpy>(engine.get(), &TransferService::downloadCompleted);
        if (library && !libraryStarted) {
            engine->holdForLibrary();   // [net-611] as RealCore does
            library->start();
            libraryStarted = true;
            if (afterLibraryStart) afterLibraryStart();   // [net-611] a slow start: the library works before the engine
        }
        engine->start();
    }
    // clean = shutdown() first; otherwise a kill-style teardown (only what was persisted survives)
    void engineDown(bool clean)
    {
        releasePlugins(this);
        if (!engine) return;
        if (clean) engine->shutdown();
        completed.reset();
        engine.reset();
        if (!clean) db->flush();   // what the DB already queued reaches disk anyway (WAL)
        QCoreApplication::processEvents();
    }
    TransferInfo info(const QString &id) const { return engine->transfer(id); }
    bool waitState(const QString &id, TransferState st, int ms)
    {
        return QTest::qWaitFor([&] { return engine->transfer(id).state == st; }, ms);
    }
    bool waitDone(const QString &id, int ms) { return waitState(id, TransferState::Completed, ms); }

    QString root;
    bool withLibrary = false;
    bool libraryStarted = false;
    std::function<void()> afterLibraryStart;   // [net-611] between the library's start and the engine's
    SimpleSettings settings;
    std::unique_ptr<Database> db;
    std::unique_ptr<UploadTracker> uploads;
    std::unique_ptr<Library> library;
    QList<TestPlugin *> plugins;
    QList<NetworkPlugin *> realPlugins;   // [iss-47] round 3: real plugins the test owns (an OctoMX network node)
    std::unique_ptr<DownloadEngine> engine;
    std::unique_ptr<QSignalSpy> completed;
    engine::Tuning tuning = fastTuning();
};

inline FileHashes hashesOf(const QByteArray &data, int kinds)
{
    FileHashes h;
    if (kinds & 1) h.sha1 = QCryptographicHash::hash(data, QCryptographicHash::Sha1);
    if (kinds & 2) {
        hash::Ed2kHasher e;
        e.update(data);
        h.ed2k = e.finish();
    }
    if (kinds & 4) h.sha256 = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
    return h;
}

inline QList<QByteArray> ed2kParts(const QByteArray &data)
{
    hash::Ed2kHasher e;
    e.update(data);
    e.finish();
    return e.partHashes();
}

} // namespace mx::etest
