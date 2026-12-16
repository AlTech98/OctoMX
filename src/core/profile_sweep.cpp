// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/profile_sweep.h"

#include "core/database.h"
#include "core/engine/engine.h"
#include "core/engine/upload_totals.h"
#include "core/library.h"
#include "core/log.h"
#include "mx/background.h"
#include "mx/plugin.h"
#include "mx/update_check.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QThread>
#include <QtCore/QUuid>
#include <QtSql/QSqlError>

namespace mx {

namespace sweep {

namespace {
std::atomic<int> g_pause{20};
std::atomic<int> g_startDelay{60 * 1000};
std::atomic<int> g_minGap{3600 * 1000};
} // namespace

void setClockShiftForTest(qint64 ms) { ProfileClock::setShiftForTest(ms); }
int pauseMs() { return g_pause.load(); }
QString sourcesMayGoSql()
{
    return QStringLiteral("net NOT IN (%1,%2) AND uri NOT LIKE 'ed2k://%' AND uri NOT LIKE 'magnet:%'"
                          " AND uri <> COALESCE((SELECT uri FROM downloads WHERE id=?),'')")
        .arg(int(Net::BitTorrent)).arg(int(Net::Http));
}
void setPauseMsForTest(int ms) { g_pause = ms; }

QList<QByteArray> hashKeys(const FileHashes &h)
{
    QList<QByteArray> out;
    const std::pair<char, const QByteArray *> kinds[] = {{'2', &h.sha256}, {'t', &h.tth},  {'s', &h.sha1}, {'e', &h.ed2k},
                                                         {'a', &h.aich},   {'m', &h.md5},  {'r', &h.btFileRoot}};
    for (const auto &k : kinds)
        if (!k.second->isEmpty()) out << k.first + *k.second;
    return out;
}

void Refs::addFile(const FileHashes &h)
{
    for (const QByteArray &k : hashKeys(h)) hashes.insert(k);
    if (h.btih.size() == 20) torrents.insert(QString::fromLatin1(h.btih.toHex()));
}

bool Refs::refersTo(const FileHashes &h) const
{
    for (const QByteArray &k : hashKeys(h))
        if (hashes.contains(k)) return true;
    return h.btih.size() == 20 && torrents.contains(QString::fromLatin1(h.btih.toHex()));
}

bool listable(const QString &dir)
{
    const QFileInfo fi(dir);
#ifdef Q_OS_UNIX
    return fi.isReadable() && fi.isExecutable();
#else
    return fi.isReadable();
#endif
}

bool inSlices(QSqlDatabase &db, const QString &sql, int count, const std::function<void(QSqlQuery &, int)> &bind,
              const std::atomic<bool> *stop, int pause, qint64 *changed)
{
    // this connection writes most of the frames of the log while it runs: it checkpoints them itself, early, so that a
    // commit of the main thread is not the one that passes SQLite's 1000 frames and copies them to the file
    if (count > 0) QSqlQuery(db).exec(QStringLiteral("PRAGMA wal_autocheckpoint=200"));
    int i = 0;
    while (i < count) {
        if (stop && stop->load()) return false;
        if (!db.transaction()) return false;
        QSqlQuery q(db);
        if (!q.prepare(sql)) {
            qCWarning(lcDb) << "sweep:" << q.lastError().text();
            db.rollback();
            return false;
        }
        QElapsedTimer t;
        t.start();
        do {
            bind(q, i);
            if (q.exec() && changed) *changed += q.numRowsAffected();
            ++i;
        } while (i < count && t.elapsed() < kSliceMs);
        db.commit();
        if (i < count && pause > 0) QThread::msleep(ulong(pause));
    }
    return !(stop && stop->load());
}

} // namespace sweep

namespace {

const QString kMarkNs = QStringLiteral("audit611");
const QStringList kStores = {QStringLiteral("sources"), QStringLiteral("links"), QStringLiteral("uploads"),
                             QStringLiteral("updates"), QStringLiteral("library")};
constexpr int kBt = int(Net::BitTorrent);

qint64 freePages(QSqlDatabase &db, qint64 *pageSize)
{
    QSqlQuery q(db);
    if (q.exec(QStringLiteral("PRAGMA page_size")) && q.next()) *pageSize = q.value(0).toLongLong();
    return q.exec(QStringLiteral("PRAGMA freelist_count")) && q.next() ? q.value(0).toLongLong() : 0;
}

// the finished rows keep their BitTorrent sources and the last kFinishedSourcesKept others; a running row at most
// kRunningSourcesCap (a row whose state changed meanwhile is left for the next pass)
qint64 trimSources(QSqlDatabase &db, const std::atomic<bool> *stop, bool *done)
{
    struct Row { QString id; bool finished; };
    QHash<QString, int> state;
    {
        QSqlQuery q(db);
        q.setForwardOnly(true);
        if (q.exec(QStringLiteral("SELECT id, state FROM downloads")))
            while (q.next()) state.insert(q.value(0).toString(), q.value(1).toInt());
    }
    auto finished = [](int s) {
        return s == int(TransferState::Completed) || s == int(TransferState::Seeding) || s == int(TransferState::Cancelled);
    };
    QList<Row> rows;
    {
        QSqlQuery q(db);
        q.setForwardOnly(true);
        q.prepare(QStringLiteral("SELECT download_id, COUNT(*) FROM download_sources WHERE net<>? GROUP BY download_id HAVING COUNT(*) > ?"));
        q.addBindValue(kBt);
        q.addBindValue(sweep::kFinishedSourcesKept);
        if (q.exec())
            while (q.next()) {
                const QString id = q.value(0).toString();
                const auto s = state.constFind(id);
                if (s == state.constEnd()) continue;   // (the foreign key takes them with the row)
                const bool fin = finished(*s);
                if (fin || q.value(1).toInt() > sweep::kRunningSourcesCap) rows << Row{id, fin};
            }
    }
    qint64 changed = 0;
    const QString fin = QStringLiteral("(%1,%2,%3)").arg(int(TransferState::Completed)).arg(int(TransferState::Seeding)).arg(int(TransferState::Cancelled));
    *done = sweep::inSlices(db,
        QStringLiteral("DELETE FROM download_sources WHERE id IN (SELECT id FROM download_sources WHERE download_id=? AND %1"
                       " ORDER BY last_seen DESC, id DESC LIMIT -1 OFFSET ?)"
                       " AND EXISTS (SELECT 1 FROM downloads WHERE id=? AND (state IN %2)=?)").arg(sweep::sourcesMayGoSql(), fin),
        int(rows.size()), [&](QSqlQuery &q, int i) {   // (QtSql binds "?" in order only: no ?1)
            q.addBindValue(rows.at(i).id);
            q.addBindValue(rows.at(i).id);
            q.addBindValue(rows.at(i).finished ? sweep::kFinishedSourcesKept : sweep::kRunningSourcesCap);
            q.addBindValue(rows.at(i).id);
            q.addBindValue(rows.at(i).finished ? 1 : 0);
        }, stop, sweep::pauseMs(), &changed);
    return changed;
}

// hash links nothing refers to; a link written after the references were taken stays
qint64 sweepLinks(QSqlDatabase &db, const sweep::Refs &refs, qint64 takenMs, const std::atomic<bool> *stop, bool *done)
{
    QList<qint64> ids;
    {
        QSqlQuery q(db);
        q.setForwardOnly(true);
        if (q.exec(QStringLiteral("SELECT id, btih, bt_root, ed2k, aich, sha1, tth, sha256, md5 FROM hash_links")))
            while (q.next()) {
                FileHashes h;
                h.btih = q.value(1).toByteArray();
                h.btFileRoot = q.value(2).toByteArray();
                h.ed2k = q.value(3).toByteArray();
                h.aich = q.value(4).toByteArray();
                h.sha1 = q.value(5).toByteArray();
                h.tth = q.value(6).toByteArray();
                h.sha256 = q.value(7).toByteArray();
                h.md5 = q.value(8).toByteArray();
                if (!refs.refersTo(h)) ids << q.value(0).toLongLong();
            }
    }
    qint64 changed = 0;
    *done = sweep::inSlices(db, QStringLiteral("DELETE FROM hash_links WHERE id=? AND (updated IS NULL OR updated<?)"), int(ids.size()),
                            [&](QSqlQuery &q, int i) {
                                q.addBindValue(ids.at(i));
                                q.addBindValue(takenMs);
                            }, stop, sweep::pauseMs(), &changed);
    return changed;
}

QString countsText(const ProfileSweep::Counts &c)
{
    return QStringLiteral("sources of finished rows %1, hash links %2, upload totals %3, update packages %4, %5 KB freed")
        .arg(c.sources).arg(c.links).arg(c.uploads).arg(c.packages).arg(c.bytes / 1024);
}

QSet<QString> marksOf(QSqlDatabase &db)
{
    QSet<QString> out;
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT key FROM kv WHERE ns=?"));
    q.addBindValue(kMarkNs);
    if (q.exec())
        while (q.next()) out.insert(q.value(0).toString());
    return out;
}

} // namespace

void ProfileSweep::setDelaysForTest(int startDelayMs, int minGapMs)
{
    sweep::g_startDelay = startDelayMs;
    sweep::g_minGap = minGapMs;
}

ProfileSweep::ProfileSweep(Database *db, Library *library, DownloadEngine *engine, TorrentBackend *torrents,
                           const QString &profileDir, QObject *parent)
    : QObject(parent), m_db(db), m_library(library), m_engine(engine), m_torrents(torrents), m_profile(profileDir)
{
    m_pool.setMaxThreadCount(1);
    m_pool.setExpiryTimeout(-1);
    m_delay.setSingleShot(true);
    connect(&m_delay, &QTimer::timeout, this, &ProfileSweep::maybeRun);
}

ProfileSweep::~ProfileSweep()
{
    stop();
}

void ProfileSweep::start()
{
    if (m_started || !m_db || !m_library) return;
    m_started = true;
    *m_stop = false;
    m_scanConn = connect(m_library, &Library::scanFinished, this, &ProfileSweep::onScanFinished);
    m_delay.start(sweep::g_startDelay.load());
    if (m_library->lastScanWalked()) m_wanted = true;
}

void ProfileSweep::stop()
{
    if (!m_started) return;
    m_started = false;
    *m_stop = true;
    m_delay.stop();
    m_pool.waitForDone();
    disconnect(m_scanConn);   // (the library may be gone already: its children are deleted in their order)
}

bool ProfileSweep::cleanupDone() const
{
    if (!m_db || !m_db->isOpen()) return false;
    QSqlDatabase d = m_db->db();
    const QSet<QString> m = marksOf(d);
    for (const QString &s : kStores)
        if (!m.contains(s)) return false;
    return true;
}

void ProfileSweep::onScanFinished()
{
    if (!m_library->lastScanWalked()) return;   // cut short
    m_wanted = true;
    maybeRun();
}

void ProfileSweep::runNowForTest()
{
    m_wanted = m_library->lastScanWalked();
    m_sinceLast.invalidate();
    m_delay.stop();
    maybeRun();
}

void ProfileSweep::maybeRun()
{
    if (!m_started || m_running || !m_wanted || m_delay.isActive()) return;
    if (m_sinceLast.isValid() && m_sinceLast.elapsed() < sweep::g_minGap.load()) return;
    if (!m_library->lastScanWalked()) return;
    m_wanted = false;
    runPass();
}

ProfileSweep::Counts ProfileSweep::cleanFiles(const QString &profile)
{
    Counts c;
    // <profile>/updates: OctoMX-<version>-<platform>.<ext>[.part] of a version not newer than this one can never be
    // installed (canAutoInstall refuses it); a newer one may be on its way or ready to install and stays. A name of
    // another form is not ours to judge and stays.
    const QDir up(QDir(profile).filePath(QStringLiteral("updates")));
    static const QRegularExpression re(QStringLiteral("^OctoMX-([0-9]+(?:\\.[0-9]+){1,3})-[A-Za-z0-9_.-]+$"));
    for (const QFileInfo &fi : up.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot)) {
        const QRegularExpressionMatch m = re.match(fi.fileName());
        if (!m.hasMatch()) continue;
        if (compareVersions(m.captured(1), QStringLiteral(MX_VERSION_FULL)) > 0) continue;
        const qint64 size = fi.size();
        if (QFile::remove(fi.absoluteFilePath())) {
            ++c.packages;
            c.bytes += size;
        }
    }
    return c;
}

void ProfileSweep::runPass()
{
    m_running = true;
    *m_stop = false;
    // Every write queued on the main connection before this moment is committed in the next deferred batch (200 ms
    // at most): the sweep's thread starts after that batch, so what it reads holds every row, file and link known now.
    // (A flush here would run that batch inside the sweep's step: 80 ms with 5,000 rows.)
    QPointer<ProfileSweep> self(this);
    m_db->deferWrite([self](QSqlDatabase &) {
        QMetaObject::invokeMethod(qApp, [self] {
            if (self) self->takeRefs();
        }, Qt::QueuedConnection);
    });
}

void ProfileSweep::takeRefs()
{
    if (!m_started || m_stop->load()) {
        passDone({}, false, {});
        return;
    }
    QElapsedTimer mainMs;
    mainMs.start();
    // a link or a total written from here on stays this pass (it may be a new one): their "updated" and this are times
    // of the profile's clock, which only moves forward (a wall clock set back would make a new one look old)
    const qint64 takenMs = m_db->clock().now();
    // what refers to files and torrents: copies taken here, made into sets and judged on the sweep's thread
    QList<engine::TrafficRow> rows = m_testRows ? m_testRows() : m_engine ? m_engine->trafficRows(true) : QList<engine::TrafficRow>();
    QStringList torrents = m_torrents ? m_torrents->torrents() : QStringList();
    engine::UploadTotals *totals = m_testTotals ? m_testTotals : m_engine ? m_engine->uploadTotals() : nullptr;
    QList<engine::UploadTotals::SweepEntry> uploads = totals ? totals->sweepCopy() : QList<engine::UploadTotals::SweepEntry>();
    const QString dbPath = m_db->path(), profile = m_profile;
    // folders whose files are not known now (unreadable, or empty on another drive): what may be below them stays;
    // what cannot be told by its place (hash links, totals without a path or of a torrent) waits 90 days for them
    QStringList unknown = m_library->unknownFolders();
    for (QString &u : unknown) u = QDir::cleanPath(QDir::fromNativeSeparators(u));
    const bool held = !m_library->pathlessMayGo();
    m_passHeld = held;
    auto stop = m_stop;
    QPointer<ProfileSweep> self(this);
    m_mostMainMs = qMax(m_mostMainMs, mainMs.elapsed());
    m_pool.start([=, rows = std::move(rows), torrents = std::move(torrents), uploads = std::move(uploads)]() mutable {
        background::lowerThread(background::Level::Idle);
        sweep::Refs refs;
        for (const engine::TrafficRow &r : rows) {
            refs.addFile(r.info.hashes);
            for (const QString &t : r.torrents) refs.torrents.insert(t.toLower());
            if (r.info.isBundle && !r.info.savePath.isEmpty()) refs.dirs << QDir::cleanPath(QDir::fromNativeSeparators(r.info.savePath));
        }
        for (const QString &t : torrents) refs.torrents.insert(t.toLower());
        rows.clear();
        const QString conn = QStringLiteral("mx-sweep-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        Counts c = cleanFiles(profile);   // (here: an unlink waits for a busy disk)
        QStringList marks;
        qint64 pageSize = 4096, freeBefore = 0;
        QList<engine::UploadTotals::SweepEntry> dead;
        {
            QSqlDatabase db = Database::openThreadConnection(dbPath, conn);
            if (db.isValid()) {
                freeBefore = freePages(db, &pageSize);
                // the library: every file it knows (shared, away, hashed on request) is in its hash cache, which keeps
                // a file outside the shares while mx::fileFate does not say it was deleted (90 days at most): its hash
                // links and upload totals stay as long (the library decides, in one place)
                {
                    QSqlQuery q(db);
                    q.setForwardOnly(true);
                    if (q.exec(QStringLiteral("SELECT ed2k, aich, sha1, tth, sha256, md5 FROM library_files")))
                        while (q.next() && !stop->load()) {
                            FileHashes h;
                            h.ed2k = q.value(0).toByteArray();
                            h.aich = q.value(1).toByteArray();
                            h.sha1 = q.value(2).toByteArray();
                            h.tth = q.value(3).toByteArray();
                            h.sha256 = q.value(4).toByteArray();
                            h.md5 = q.value(5).toByteArray();
                            refs.addFile(h);
                        }
                }
                bool done = false;
                if (!stop->load()) {
                    c.sources = trimSources(db, stop.get(), &done);
                    if (done) marks << QStringLiteral("sources");
                }
                if (!stop->load() && !held) {
                    c.links = sweepLinks(db, refs, takenMs, stop.get(), &done);
                    if (done) marks << QStringLiteral("links");
                }
            }
            db = QSqlDatabase();
            Database::closeThreadConnection(conn);
        }
        // the upload totals: judged here, dropped on the main thread (where they live) in small steps
        for (const engine::UploadTotals::SweepEntry &e : uploads) {
            if (stop->load()) break;
            const bool torrent = e.key.startsWith(QLatin1String("btih:"));
            bool kept = torrent ? refs.torrents.contains(e.key.mid(5).toLower()) : refs.refersTo(e.hashes);
            if (!kept && held && (torrent || e.path.isEmpty())) kept = true;   // not to be told by a place: 90 days
            for (const QString &u : std::as_const(unknown))   // below a folder whose files are not known
                if (!kept && !e.path.isEmpty() && (e.path == u || e.path.startsWith(u + QLatin1Char('/')))) kept = true;
            if (!kept && !torrent && !e.path.isEmpty())
                for (const QString &d : std::as_const(refs.dirs))
                    if (e.path.startsWith(d + QLatin1Char('/'))) {
                        kept = true;
                        break;
                    }
            if (!kept) dead << e;
        }
        uploads.clear();
        if (stop->load()) {
            QMetaObject::invokeMethod(qApp, [self, c, marks] {
                if (self) self->passDone(c, false, marks);
            }, Qt::QueuedConnection);
            return;
        }
        QMetaObject::invokeMethod(qApp, [self, c, marks, dead, dbPath, conn, stop, pageSize, freeBefore, takenMs] {
            if (self) self->dropUploads(c, marks, dead, 0, {}, dbPath, conn, pageSize, freeBefore, takenMs);
        }, Qt::QueuedConnection);
    });
}

// main thread: kDropStep entries per turn of the event loop, then the rest on the sweep's thread
void ProfileSweep::dropUploads(Counts c, QStringList marks, QList<engine::UploadTotals::SweepEntry> dead, int from,
                               QStringList gone, const QString &dbPath, const QString &conn, qint64 pageSize,
                               qint64 freeBefore, qint64 takenMs)
{
    auto stop = m_stop;
    if (stop->load() || !m_started) {
        passDone(c, false, marks);
        return;
    }
    constexpr int kDropStep = 1000;
    QElapsedTimer mainMs;
    mainMs.start();
    engine::UploadTotals *totals = m_testTotals ? m_testTotals : m_engine ? m_engine->uploadTotals() : nullptr;
    if (totals) gone += totals->drop(dead.mid(from, kDropStep));
    m_mostMainMs = qMax(m_mostMainMs, mainMs.elapsed());
    QPointer<ProfileSweep> self(this);
    if (from + kDropStep < dead.size()) {
        QMetaObject::invokeMethod(this, [=] {
            if (self) self->dropUploads(c, marks, dead, from + kDropStep, gone, dbPath, conn, pageSize, freeBefore, takenMs);
        }, Qt::QueuedConnection);
        return;
    }
    const bool held = m_passHeld, libraryDone = m_library->lastScanComplete();
    const int unreadable = int(m_library->unknownFolders().size());
    const ProfileClock *clock = &m_db->clock();
    m_pool.start([self, c, marks, gone, dbPath, conn, stop, pageSize, freeBefore, takenMs, held, libraryDone, unreadable, clock]() mutable {
        bool allMarked = false;   // (decided here: the main thread may be closing the database by then)
        bool sayWait = false;
        {
            QSqlDatabase db = Database::openThreadConnection(dbPath, conn);
            if (db.isValid()) {
                qint64 n = 0;
                const bool done = sweep::inSlices(db, QStringLiteral("DELETE FROM kv WHERE ns='fileUploads' AND key=? AND updated<?"),
                                                  int(gone.size()), [&](QSqlQuery &q, int i) {
                                                      q.addBindValue(gone.at(i));
                                                      q.addBindValue(takenMs);
                                                  }, stop.get(), sweep::pauseMs(), &n);
                c.uploads = n;
                if (done && !held) marks << QStringLiteral("uploads");
                if (!stop->load()) marks << QStringLiteral("updates");
                if (!stop->load() && libraryDone) marks << QStringLiteral("library");
                // the marks: the first pass over each store after the update has ended
                const QSet<QString> had = marksOf(db);
                QStringList fresh;
                for (const QString &m : std::as_const(marks))
                    if (!had.contains(m)) fresh << m;
                sweep::inSlices(db, QStringLiteral("INSERT OR REPLACE INTO kv (ns,key,value,updated) VALUES (?,?,'1',?)"),
                                int(fresh.size()), [&](QSqlQuery &q, int i) {
                                    q.addBindValue(kMarkNs);
                                    q.addBindValue(fresh.at(i));
                                    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
                                }, nullptr, 0);
                marks = fresh;
                allMarked = true;
                for (const QString &k : kStores)
                    if (!had.contains(k) && !fresh.contains(k)) allMarked = false;
                // not all of it done because of folders that cannot be read: said at most once a day
                if (!allMarked && !stop->load() && (held || !libraryDone)) {
                    QSqlQuery w(db);
                    w.prepare(QStringLiteral("SELECT value FROM kv WHERE ns='audit611said' AND key='wait'"));
                    const qint64 said = w.exec() && w.next() ? w.value(0).toLongLong() : 0;
                    const qint64 now = clock->now();
                    if (said <= 0 || now - said >= 24LL * 3600 * 1000 || said > now) {
                        sayWait = true;
                        sweep::inSlices(db, QStringLiteral("INSERT OR REPLACE INTO kv (ns, key, value, updated) VALUES ('audit611said','wait',?,?)"), 1,
                                        [&](QSqlQuery &q, int) {
                                            q.addBindValue(QByteArray::number(now));
                                            q.addBindValue(now);
                                        }, nullptr, 0);
                    }
                }
                qint64 ps = pageSize;
                const qint64 freeAfter = freePages(db, &ps);
                if (freeAfter > freeBefore) c.bytes += (freeAfter - freeBefore) * ps;
            }
            db = QSqlDatabase();
            Database::closeThreadConnection(conn);
        }
        const bool complete = !stop->load();
        // the line that ends the clean-up after the update: written here, where the last mark was
        if (!marks.isEmpty() && allMarked)
            qCInfo(lcCore).noquote() << "the clean-up of what older versions left in the profile is done:" << countsText(c);
        else if (sayWait)
            qCInfo(lcCore).noquote() << "the clean-up of what older versions left in the profile waits for" << unreadable
                                     << "folders that cannot be read (what is below them stays; what cannot be told by its place"
                                        " goes 90 days after) - so far:" << countsText(c);
        QMetaObject::invokeMethod(qApp, [self, c, complete, marks, allMarked] {
            if (self) self->passDone(c, complete, marks, allMarked);
        }, Qt::QueuedConnection);
    });
}

void ProfileSweep::passDone(const Counts &c, bool complete, const QStringList &freshMarks, bool allMarked)
{
    m_running = false;
    m_sinceLast.start();
    m_last = c;
    const bool any = c.sources || c.links || c.uploads || c.packages;
    if (any && !(!freshMarks.isEmpty() && allMarked))   // (that one wrote its line on the sweep's thread)
        qCInfo(lcCore).noquote() << (complete ? "profile sweep:" : "profile sweep, stopped (goes on at the next start):") << countsText(c);
    emit passFinished(complete);
}

} // namespace mx
