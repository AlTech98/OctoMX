// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX core: [audit-611] what the profile keeps is kept only while it means something (the owner's rule: "if the
// file is deleted and not shared anymore, you should delete that info ... otherwise db will grow indefinitely").
//
// ProfileSweep, after the library's first scan that went over every folder (Library::lastScanWalked) and a while
// after the start, then at most once an hour after such a scan, on a thread of its own at idle priority, in short transactions
// with pauses (the main thread never waits for more than one of them), stoppable at any moment (what was done stays,
// the rest is done at the next start):
//   * download_sources: a finished row keeps its BitTorrent sources and the kFinishedSourcesKept others it saw last
//     (Verify File and Select Files may need sources again); a running row at most kRunningSourcesCap
//     (DownloadsDao::addSources keeps that cap while it runs);
//   * hash_links: a row that no row of Transfers, no torrent of the session and no file the library knows (shared,
//     away, or hashed on request) refers to;
//   * upload totals per file (kv "fileUploads", engine/upload_totals.h): likewise; "btih:" entries by their torrent;
//   * <profile>/updates: packages of versions this program already is (or older), and their pieces.
// Only after a scan that went over every folder (not cut short). The library keeps the hash cache row of a file missing
// below a shared folder 90 days (it may be on a drive mounted inside the folder that is not there now), so its links
// and totals stay as long. A folder that cannot be read holds only what may be below it: its hash cache rows (and
// through them the links and totals of those files), totals whose path is below it; what cannot be told by a place
// (hash links, totals without a path, of a torrent, ed3k trees) waits 90 days from the newest such folder
// (Library::pathlessMayGo). Sources and update packages do not wait. The library says once in the log why a scan was
// not complete.
// The first pass over every store after the update is the clean-up of what older versions left; a mark per store
// (kv "audit611") says it is done; one log line with the counts and the bytes freed ends it. Names are never logged.
// Not here: the library's own hash cache (library.cpp, the scan: "unshared since"), ed3k's trees (ed3k_share.cpp).
#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QSet>
#include <QtCore/QStringList>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlQuery>

#include <atomic>
#include <functional>
#include <memory>

#include "core/engine/upload_totals.h"
#include "mx/types.h"

namespace mx {

class Database;
class Library;
class DownloadEngine;
class TorrentBackend;

namespace sweep {

// tests: the clock of every profile this much later (mx/profile_clock.h; the sweeps count their days on it)
void setClockShiftForTest(qint64 ms);
constexpr qint64 kAwayMs = 90LL * 24 * 3600 * 1000;  // what only allows or speeds up: gone after 90 days away
constexpr int kFinishedSourcesKept = 20;
constexpr int kRunningSourcesCap = 2000;
// the sources of a row that a cap may drop (in "download_sources", one "?" bound to the row's id): not BitTorrent's
// (its swarm), not HTTP (mirrors and web seeds: a link's or the user's), not one named by a link (the row's own link,
// an eD2k link's |sources|, a search result's own source: its uri is the file's link; a peer the networks found has
// its own address as uri: ed2k-peer://, ...)
QString sourcesMayGoSql();
constexpr int kSliceMs = 8;                           // one write transaction of a sweep at most

// the hashes of a file as keys (kind letter + bytes), BitTorrent ones left out
QList<QByteArray> hashKeys(const FileHashes &h);

// What still refers to a file or a torrent.
struct Refs {
    QSet<QByteArray> hashes;   // hashKeys()
    QSet<QString> torrents;    // info-hash, lower-case hex
    QStringList dirs;          // folders of rows of several files (cleaned, '/' separators)
    void addFile(const FileHashes &h);
    bool refersTo(const FileHashes &h) const;   // any hash of h, or its torrent
};

// Runs `sql` once per item (bind(query, i) binds it) in transactions of at most kSliceMs, a pause of pauseMs
// between two. false: stopped (what was committed stays). *changed: rows the statements changed.
bool inSlices(QSqlDatabase &db, const QString &sql, int count, const std::function<void(QSqlQuery &, int)> &bind,
              const std::atomic<bool> *stop, int pauseMs, qint64 *changed = nullptr);

bool listable(const QString &dir);   // its entries can be read (else what is below it is not known now)

int pauseMs();                     // between two slices (tests: shorter)
void setPauseMsForTest(int ms);

} // namespace sweep

class ProfileSweep : public QObject {
    Q_OBJECT
public:
    ProfileSweep(Database *db, Library *library, DownloadEngine *engine, TorrentBackend *torrents,
                 const QString &profileDir, QObject *parent = nullptr);
    ~ProfileSweep() override;

    void start();   // after the engine has its rows
    void stop();    // before the database closes: the job in flight ends after its slice

    struct Counts {
        qint64 sources = 0, links = 0, uploads = 0, packages = 0;
        qint64 bytes = 0;          // files deleted, and the database pages freed
    };
    Counts lastCounts() const { return m_last; }
    bool busy() const { return m_running; }
    qint64 mostMainThreadMs() const { return m_mostMainMs; }   // the longest step of the sweep on the main thread
    bool cleanupDone() const;     // every store has its mark
    // tests: the delay after the start (default 60 s) and the least time between two passes (default 1 h)
    static void setDelaysForTest(int startDelayMs, int minGapMs);
    void runNowForTest();         // a pass now if the last scan was complete
    // tests without an engine: the rows and the upload totals to sweep
    void setRowsForTest(std::function<QList<engine::TrafficRow>()> rows, engine::UploadTotals *totals)
    {
        m_testRows = std::move(rows);
        m_testTotals = totals;
    }

signals:
    void passFinished(bool complete);   // complete: not stopped

private:
    void onScanFinished();
    void maybeRun();
    void runPass();
    void takeRefs();
    void dropUploads(Counts c, QStringList marks, QList<engine::UploadTotals::SweepEntry> dead, int from, QStringList gone,
                     const QString &dbPath, const QString &conn, qint64 pageSize, qint64 freeBefore, qint64 takenMs);
    void passDone(const Counts &c, bool complete, const QStringList &marks, bool allMarked = false);
    static Counts cleanFiles(const QString &profile);   // <profile>/updates (the sweep's thread)

    Database *m_db;
    Library *m_library;
    DownloadEngine *m_engine;
    TorrentBackend *m_torrents;
    QString m_profile;
    QThreadPool m_pool;
    std::shared_ptr<std::atomic<bool>> m_stop = std::make_shared<std::atomic<bool>>(false);
    QTimer m_delay;
    QElapsedTimer m_sinceLast;
    bool m_started = false, m_running = false, m_wanted = false, m_toldIncomplete = false;
    Counts m_last;
    qint64 m_mostMainMs = 0;
    bool m_passHeld = false;   // this pass keeps what cannot be told by a place (Library::pathlessMayGo)
    QMetaObject::Connection m_scanConn;
    std::function<QList<engine::TrafficRow>()> m_testRows;
    engine::UploadTotals *m_testTotals = nullptr;
};

} // namespace mx
