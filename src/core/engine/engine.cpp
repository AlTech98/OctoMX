// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX core: the real multi-network DownloadEngine (see engine.h for the design).
// This file: download list, local queue, persistence, plugin-signal routing, partial sharing and
// throttled reporting. One Download (download.cpp) per file / torrent bundle does the real work.
#include "core/engine/engine.h"

#include <array>
#include "core/memory_watch.h"

#include "core/dao.h"
#include "core/database.h"
#include "core/download_request.h"
#include "core/engine/download.h"
#include "core/engine/part_store.h"
#include "core/engine/upload_totals.h"
#include "core/launcher.h"
#include "core/library.h"
#include "core/log.h"
#include "core/search_manager.h"
#include "core/search_merge.h"
#include "core/upload_tracker.h"
#include "mx/settings_keys.h"
#include "mx/torrent_announce.h"
#include "mx/torrent_walk.h"
#include "mx/trash.h"
#include "mx/file_fate.h"   // [del-611]
#include "mx/background.h"   // [net-611]
#include "core/engine/withheld_samples.h"   // [net-611]
#include "mx/log_text.h"
#include "mx/durable_file.h"   // [safe-1]
#include "mx/file_names.h"   // [iss-12]
#include "mx/ui_text.h"
#include "mxhash/encoding.h"
#include "mxhash/links.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QSysInfo>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSaveFile>
#include <QtCore/QMutex>
#include <QtCore/QPointer>
#include <QtCore/QElapsedTimer>
#include <QtCore/QStorageInfo>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtCore/QCborValue>
#include <QtCore/QUrl>
#include <QtConcurrent/QtConcurrentRun>   // [del-611] the look at the disk for the question
#include <QtCore/QFutureWatcher>

#include <atomic>
#include <memory>

#include <algorithm>
#include <optional>

namespace mx {

using engine::Download;

namespace {
bool finishedState(TransferState s)
{
    return s == TransferState::Completed || s == TransferState::Seeding || s == TransferState::Cancelled;
}

// [engine-4] what the Transfers tree shows of a download: an update that changes none of it is not
// sent (idle downloads with many sources do not flood the UI)
quint64 infoSignature(const TransferInfo &t)
{
    QByteArray b;
    b.reserve(512 + 96 * t.sources.size());
    auto add = [&b](const QString &x) { b += x.toUtf8(); b += '\x1f'; };
    auto num = [&b](qint64 v) { b += QByteArray::number(v); b += '\x1f'; };
    add(t.name); add(t.savePath); add(t.statusText); add(t.errorText); add(t.diagnosis);   // [diag-1] diagnosis
    num(t.size); num(t.done); num(t.rateDownBps); num(t.rateUpBps); num(t.etaSec); num(int(t.state));
    num(t.sourcesTotal); num(t.sourcesActive); num(t.priority); num(t.autoFindSourcesMin); num(t.autoEnterQueue);
    // [iss-3] the states the menu shows with a check mark: a change of only these is a change of the row
    // (before, choosing "Download First And Last Pieces First" was never reported on a quiet download)
    num(t.sequential ? 1 : 0); num(t.firstLastFirst ? 1 : 0); num(t.i2pMode); num(t.i2pOnlyClosed ? 1 : 0);
    for (Net n : t.orderFollowedBy) num(100 + int(n));
    for (Net n : t.networks) num(int(n));
    num(t.i2pNow ? 1 : 0);   // [iss-10]
    b += t.pieceMap;
    b += t.pieceFill;   // [ui-i]
    b += t.hashes.ed2k + t.hashes.btih + t.hashes.sha1;
    for (const BundleFile &f : t.files) { num(f.done); num(f.wanted ? 1 : 0); }
    for (const TransferSource &s : t.sources) {
        num(int(s.net)); add(s.user.name); add(s.statusText); num(s.bytes); num(s.rateBps); add(s.id); num(s.priority); add(s.client);
    }
    return qHash(b, 0x9e3779b9u);
}

// [ui-j] a download removed with "keep the file": its record as JSON (kept-downloads.json)
QVariantMap recordToVariant(const DownloadRecord &r)
{
    QVariantMap m;
    m.insert(QStringLiteral("id"), r.id);
    m.insert(QStringLiteral("name"), r.name);
    m.insert(QStringLiteral("size"), r.size);
    m.insert(QStringLiteral("hashes"), r.hashes.toVariant());
    m.insert(QStringLiteral("saveDir"), r.saveDir);
    m.insert(QStringLiteral("savePath"), r.savePath);
    m.insert(QStringLiteral("uri"), r.uri);
    QVariantList wanted;
    for (int i : r.wantedFiles) wanted << i;
    m.insert(QStringLiteral("wanted"), wanted);
    m.insert(QStringLiteral("priority"), r.priority);
    m.insert(QStringLiteral("isBundle"), r.isBundle);
    QVariantList files;
    for (const BundleFile &f : r.files)
        files << QVariantMap{{QStringLiteral("path"), f.path}, {QStringLiteral("size"), f.size}, {QStringLiteral("index"), f.index},
                             {QStringLiteral("done"), f.done}, {QStringLiteral("wanted"), f.wanted}};
    m.insert(QStringLiteral("files"), files);
    m.insert(QStringLiteral("done"), r.done);
    m.insert(QStringLiteral("added"), r.added.toString(Qt::ISODate));
    m.insert(QStringLiteral("state"), QString::fromLatin1(r.engineState.toBase64()));
    return m;
}

DownloadRecord recordFromVariant(const QVariantMap &m)
{
    DownloadRecord r;
    r.id = m.value(QStringLiteral("id")).toString();
    r.name = m.value(QStringLiteral("name")).toString();
    r.size = m.value(QStringLiteral("size")).toLongLong();
    r.hashes = FileHashes::fromVariant(m.value(QStringLiteral("hashes")).toMap());
    r.saveDir = m.value(QStringLiteral("saveDir")).toString();
    r.savePath = m.value(QStringLiteral("savePath")).toString();
    r.uri = m.value(QStringLiteral("uri")).toString();
    for (const QVariant &v : m.value(QStringLiteral("wanted")).toList()) r.wantedFiles << v.toInt();
    r.priority = m.value(QStringLiteral("priority")).toInt();
    r.isBundle = m.value(QStringLiteral("isBundle")).toBool();
    for (const QVariant &v : m.value(QStringLiteral("files")).toList()) {
        const QVariantMap f = v.toMap();
        BundleFile b;
        b.path = QDir::fromNativeSeparators(f.value(QStringLiteral("path")).toString());   // as dao.cpp
        b.size = f.value(QStringLiteral("size")).toLongLong();
        b.index = f.value(QStringLiteral("index")).toInt();
        b.done = f.value(QStringLiteral("done")).toLongLong();
        b.wanted = f.value(QStringLiteral("wanted"), true).toBool();
        r.files << b;
    }
    r.done = m.value(QStringLiteral("done")).toLongLong();
    r.added = QDateTime::fromString(m.value(QStringLiteral("added")).toString(), Qt::ISODate);
    r.engineState = QByteArray::fromBase64(m.value(QStringLiteral("state")).toString().toLatin1());
    return r;
}

bool pathOnDisk(const QString &p)
{
    const QFileInfo fi(p);
    return !p.isEmpty() && (fi.exists() || fi.isSymLink());
}

// [iss-12] a marker PartStore wrote: two lines, a target path and the name of its temporary copy
bool isMoveMarker(const QString &path)
{
    QFile f(path);
    if (f.size() > 65536 || !f.open(QIODevice::ReadOnly)) return false;
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    return lines.size() == 3 && lines.at(2).isEmpty() && !lines.at(0).isEmpty() && QDir::isAbsolutePath(lines.at(0))
           && lines.at(1) == durable::copyTempName(lines.at(0));
}

QString samePath(const QString &p)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(p).absoluteFilePath()));
}
// [own3-613] a folders-only delete of an earlier session is tried at this many starts (and within its 7 days), then its
// empty folders stay
constexpr int kFolderStarts = 3;
// [own3-613] of these paths, the names right inside one of these folders
QStringList namesIn(const QStringList &dirs, const QStringList &paths)
{
    QSet<QString> keys;
    for (const QString &d : dirs) keys.insert(engine::pathKey(d));
    QStringList out;
    for (const QString &p : paths)
        if (keys.contains(engine::pathKey(QFileInfo(p).path()))) out << p;
    out.removeDuplicates();
    return out;
}
} // namespace

namespace engine {
std::function<void(const QStringList &paths)> g_recordSweepHook;   // [own3-613]
std::function<void(const QString &path)> g_recordLookHook;         // [own3-613]
}

namespace {
// [own3-613] the drive a record's slowness is counted for: the one noted for it; without a note (records of 6.10) the
// drive letter or share by its name, elsewhere its folder (never more than that: a slow folder leaves no other one out)
QString recordGroup(const QString &path, const QString &noted)
{
    if (!noted.isEmpty()) return mx::normalizedRoot(noted);
    const QString p = QDir::fromNativeSeparators(path);
    if (p.startsWith(QLatin1String("//"))) {
        const int server = p.indexOf(QLatin1Char('/'), 2);
        const int share = server < 0 ? -1 : p.indexOf(QLatin1Char('/'), server + 1);
        return share < 0 ? p : p.left(share);
    }
    if (p.size() >= 2 && p.at(1) == QLatin1Char(':')) return p.left(2).toUpper() + QLatin1Char('/');
    return QFileInfo(p).absolutePath();
}
// [own3-613] how long the end of an engine waits for a look at the records that still runs (it only reads and works on
// copies): then it is left to the end of the program, its result never used
constexpr int kRecordLookEndMs = 1000;
} // namespace

struct DownloadEngine::Private : public engine::EngineHost {
    DownloadEngine *q = nullptr;
    EngineContext ctx;
    std::unique_ptr<DownloadsDao> daoPtr;
    std::unique_ptr<HashLinksDao> linksDao;
    std::unique_ptr<engine::UploadTotals> uploadTotals;                 // [ui-l]
    struct TorrentUpload { qint64 total = 0, session = 0; QString seededPath; };
    QHash<QString, TorrentUpload> torrentUploads;                       // [ui-l] torrent → uploaded ever / this session
    // [ui-l] libtorrent's numbers of a torrent go with it: keep the last ones at hand
    void noteTorrentUploads(const QString &id)
    {
        const TorrentSnapshot sn = ctx.torrents->snapshot(id);
        if (sn.uploadedBytes > 0) torrentUploads.insert(id, {sn.uploadedBytes, sn.uploadedSession, sn.seededPath});
    }
    void torrentLeft(const QString &id)
    {
        const TorrentUpload up = torrentUploads.take(id);
        if (up.total <= 0) return;
        if (!up.seededPath.isEmpty() && linksDao) {   // [lt-1] linkSeed() stored which file it is
            FileHashes h;
            h.btih = hash::fromHex(id);
            h = linksDao->expand(h);
            h.btih.clear();
            h.btFileRoot.clear();
            if (!h.isEmpty()) {
                uploadTotals->addSeed(h, up.total, up.session, up.seededPath);
                return;
            }
        }
        uploadTotals->addTorrent(id, up.total, up.session);
    }
    QThreadPool threadPool;
    QThreadPool samplePool;   // [net-611] one thread, at a low priority for good: the shared pool also serves uploads
    const std::shared_ptr<std::atomic_bool> sampleStop = std::make_shared<std::atomic_bool>(false);   // the close does not wait for a batch
    engine::Tuning tune;
    QList<Download *> list;                   // display / queue order
    QHash<QString, Download *> byId;
    bool started = false;
    bool stopped = false;
    bool rowsRead = false;   // [ask-612] start() read the rows: the names gate knows who holds a torrent
    bool closing = false;      // [safe-1] beginShutdown() ran
    bool closeNow = false;     // [safe-1] "Close now": shutdown() waits for nothing
    bool uncleanStart = false; // [safe-1] the last session was not shut down
    bool endedWhileClosing = false;   // [ui-k] it was, but the program did not get to its end
    bool sessionBegun = false, ownSession = false;   // [ui-k] beginSession() ran; from start()
    QTimer tickTimer;
    QTimer flushTimer;
    QSet<QString> dirty;
    QHash<QString, qint64> lastEmit;
    qint64 lastTick = 0;
    qint64 lastDiskCheck = 0;
    bool rebalancePending = false;
    QSet<NetworkPlugin *> connectedNets;
    QHash<QString, QString> pendingSeeds;      // seeded local file → btih, waiting for its library hashes
    QHash<QString, QString> librarySeeded;     // [iss-10] seeded local file → btih (the torrent may have gone since)
    qsizetype offerNext = 0;                   // [load-604] checkOffered(): the next row
    qint64 lastSeedsTell = 0;                  // [iss-47] round 3: lookAtTorrents()
    // [load-604] what each job of the tick costs the window's thread (DownloadEngine::jobCosts, the load test)
    enum Job { JobRows, JobChecks, JobNameSearches, JobPartials, JobOffered, JobTorrents, JobFlush, JobTick,
               JobRowOffered, JobRowInfo, JobCount };   // the last two: parts of every row's emitNow (in offered and flush)
    struct JobCost {
        qint64 runs = 0, totalNs = 0, maxNs = 0;
    };
    std::array<JobCost, JobCount> jobCosts{};
    template <class F>
    void timed(Job j, F &&f)
    {
        QElapsedTimer t;
        t.start();
        f();
        const qint64 ns = t.nsecsElapsed();
        JobCost &c = jobCosts[size_t(j)];
        ++c.runs;
        c.totalNs += ns;
        c.maxNs = qMax(c.maxNs, ns);
    }
    // [iss-47] round 3: lookAtTorrents()
    struct Sent {
        qint64 bytes = 0;
        quint32 pass = 0;   // 0: not seen before
    };
    QHash<QString, Sent> torrentSentSeen;
    quint32 sentPass = 0;
    QHash<QString, QByteArray> seedsRunning;   // [load-604] the library seeds that run: path -> info-hash (librarySeeds)
    QHash<QString, QByteArray> seedsTold;      // the same while library seeding is on (librarySeedsChanged)
    QStringList runningNow;                    // [load-604] the running torrents of the last look
    quint64 seededGen = 0;                     // [load-604] counts the changes of librarySeeded
    quint64 seedsSig = 0, seedsSigGen = ~0ULL;
    bool seedsSigOn = false;
    // [engine-4] downloads started from a search hit follow that hit (sources merged into it later)
    struct HitFollow { quint32 query = 0; QString key; QString downloadId; };
    QList<HitFollow> follows;
    QHash<quint32, QString> nameSearches;      // background size+name search id → download id
    qint64 lastNameSearchMs = 0;
    QString requestWhat;                       // [engine-4] downloadNotStarted(): the hit key being downloaded
    int startIfExists = -9;                    // [ask-612] setStartMode(): the window's starts (-9: none)
    bool startAgain = false;
    QHash<QString, quint64> lastSig;           // signature of the last transferChanged per download
    // [str-1] the next new download is a stream (setNextStream)
    bool nextStream = false;
    int nextStreamFile = -1;
    QString nextStreamDir;

    // A library file seeded as a torrent (bt/seedLibrary or explicit): link its btih with the
    // library's hashes, keep it in HashLinksDao and publish it, so a magnet-only downloader can
    // find the same file on the other networks through the hash-link registry.
    void linkSeed(const QString &path)
    {
        // [kad-4] not after shutdown(): the core closes the database right after it and the event loop still delivers
        // a seed or a hash that finished in the meantime (a 5.15 log at the update to 6.00: "query failed: Driver not
        // loaded" on hash_links). Nothing is lost: the shared file is seeded again at the next start and linked then.
        if (stopped) return;
        const QString id = pendingSeeds.value(path);
        if (id.isEmpty() || !ctx.library) return;
        // [iss-9] one lookup: going through the whole list for every seeded file made adding a library of
        // N files cost N * N
        SharedFile f;
        if (!ctx.library->sharedFileAt(path, &f) || !f.hashed) return;   // fileHashed will call us again
        pendingSeeds.remove(path);
        if (!uploadTotals->ofFile(f.hashes).isEmpty()) uploadTotals->add(f.hashes, 0, path);   // [lt-1] where it lies now
        FileHashes all = f.hashes;
        all.btih = hash::fromHex(id);
        all.btFileIndex = -1;   // seedLocalFile makes single-file torrents: torrent == file (matches magnets)
        if (all.btih.size() != 20) return;
        if (linksDao) linksDao->upsert(all, f.size, f.name, QStringLiteral("library"));
        for (NetworkPlugin *p : std::as_const(ctx.plugins))
            if ((p->capabilities() & NetworkPlugin::CanHashLinks) && pluginUsable(p)
                && !(f.netsOff & FolderNets::bit(p->net())))   // [net-611] G5: its folder is switched off there
                p->publishHashLinks(all, f.size, f.name);
        qCInfo(lcEngine) << "hash link published for seeded file" << userText(f.name) << ": btih" << id.left(8) << "↔ ed2k"
                         << f.hashes.ed2k.toHex().left(8) << "sha1" << f.hashes.sha1.toHex().left(8);
    }
    // partial sharing registry (read from plugin threads)
    struct PartialEntry {
        FileHashes hashes;
        qint64 size = 0;
        QString name, path;
        std::function<QByteArray(qint64, qint64)> reader;
        QList<QPair<qint64, qint64>> have;   // [up-1] verified against trusted hashes
        QList<QByteArray> ed2kParts;          // [up-1] the trusted set (empty: none)
        int btFile = -1;                      // [up-1] a single-file torrent: the index of its file
        quint32 netsOff = 0;                  // [net-611] switched off for the folder it is downloaded into
        // [up-1] the same file: by any hash; a single-file torrent also by its info-hash with the
        // file's index or without one (the whole torrent is that file)
        bool same(const FileHashes &h) const
        {
            if (hashes.conflicts(h) && !(btFile >= 0 && h.btih == hashes.btih)) return false;
            if (btFile >= 0 && !h.btih.isEmpty() && h.btih == hashes.btih) return h.btFileIndex < 0 || h.btFileIndex == btFile;
            return hashes.matches(h);
        }
    };
    QSet<QString> lastBusy;                    // [up-1] what the library was told last
    QSet<QString> lastDeleting;                // [del-611] the part of it a delete is to take
    std::shared_ptr<QMutex> partialMutex = std::make_shared<QMutex>();
    std::shared_ptr<QList<PartialEntry>> partials = std::make_shared<QList<PartialEntry>>();

    // ---- EngineHost
    Settings *settings() const override { return ctx.settings; }
    DownloadsDao *dao() const override { return daoPtr.get(); }
    HashLinksDao *links() const override { return linksDao.get(); }
    Library *library() const override { return ctx.library; }
    TorrentBackend *backend() const override { return ctx.torrents; }
    QList<NetworkPlugin *> plugins() const override { return ctx.plugins; }
    bool i2pReady() const override { return ctx.i2p && ctx.i2p->ready(); }   // [iss-10]
    // [iss-10] issue #41: a file that the library seeds as a torrent now (its torrent is in the session and seeds)
    // [load-604] as the last look at the torrents found it (lookAtTorrents, every 2 s and soon after a seed came)
    bool librarySeeds(const QStringList &paths) const override
    {
        if (seedsRunning.isEmpty()) return false;
        for (const QString &p : paths)
            if (seedsRunning.contains(p)) return true;
        return false;
    }
    bool pluginUsable(NetworkPlugin *p) const override
    {
        if (!p) return false;
        if (ctx.settings) {
            const QString k = keys::enabledKey(p->net());
            if (!k.isEmpty() && !ctx.settings->value(k).toBool() && ctx.settings->value(k).isValid()) return false;
        }
        return p->status().state != ConnState::Disabled || p->status().net == Net::Unknown;
    }
    NetworkPlugin *pluginFor(Net n) const override
    {
        NetworkPlugin *fallback = nullptr;
        for (NetworkPlugin *p : ctx.plugins) {
            if (!(p->capabilities() & NetworkPlugin::CanFetchRanges) || !pluginUsable(p)) continue;
            if (p->net() == n) return p;
            if (n == Net::Kad && p->net() == Net::ED2K) fallback = p;
        }
        return fallback;
    }
    QThreadPool *pool() const override { return const_cast<QThreadPool *>(&threadPool); }
    const engine::Tuning &tuning() const override { return tune; }
    QString incomingDir() const override
    {
        QString d = ctx.settings ? ctx.settings->s(keys::transfers::IncomingDir) : QString();
        if (d.isEmpty()) d = ctx.profileDir + QStringLiteral("/incoming");
        return QDir::cleanPath(d);
    }
    QString incompleteDir() const override
    {
        QString d = ctx.settings ? ctx.settings->s(keys::transfers::IncompleteDir) : QString();
        if (d.isEmpty()) d = ctx.profileDir + QStringLiteral("/incomplete");
        return QDir::cleanPath(d);
    }
    int openSourcesGlobal() const override
    {
        int n = 0;
        for (Download *d : list) n += d->openSources();
        return n;
    }
    qint64 bufferedGlobal() const override
    {
        qint64 n = 0;
        for (Download *d : list) n += d->bufferedBytes();
        return n;
    }
    void changed(Download *d, bool important) override
    {
        if (!started || stopped) return;
        dirty.insert(d->id());
        if (important) {
            const qint64 now = engine::nowMs();
            if (now - lastEmit.value(d->id()) >= 1000) emitNow(d);
        }
    }
    // [ask-612] see EngineHost::ownClaims: the files an earlier row of this torrent made in this folder, with the size and
    // time they had when it completed or was removed with its files kept (Origin::stamps: exactly; an entry of 6.11 has
    // none and proves nothing), and its withheld incomplete files (their stamps, exactly)
    QHash<QString, OwnClaim> ownClaims(const QString &tid, const QString &save, bool *pending) const override
    {
        QHash<QString, OwnClaim> out;
        if (pending) *pending = false;
        if (tid.size() != 40 || save.isEmpty()) return out;
        const QByteArray ih = QByteArray::fromHex(tid.toLatin1());
        const QString key = engine::pathKey(save);
        for (const Origin &o : origins) {
            if (o.btih != ih || engine::pathKey(o.saveDir) != key) continue;
            if (o.stamping > 0 && pending) *pending = true;
            for (const BundleFile &b : o.files) {
                const auto st = o.stamps.constFind(b.index);
                if (!o.made.contains(b.index) || st == o.stamps.cend()) continue;   // not made by it, or not stamped
                OwnClaim c;
                c.size = st->first;
                c.mtimeMs = st->second;
                out.insert(QDir::fromNativeSeparators(b.path), c);
            }
        }
        const QDir dir(save);
        for (auto it = withheld.cbegin(); it != withheld.cend(); ++it) {
            if (it->torrent != tid || !it->stamped()) continue;
            const QString rel = QDir::fromNativeSeparators(dir.relativeFilePath(it.key()));
            if (rel.isEmpty() || rel.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(rel)) continue;
            OwnClaim c;
            c.size = it->size;
            c.mtimeMs = it->mtimeMs;
            out.insert(rel, c);
        }
        return out;
    }
    void finished(Download *) override
    {
        requestRebalance();
        requestChecks();   // [safe-1] a check after an unclean stop ended: the next one
        updatePartials();   // [up-1] the finished file is no longer busy: the library may share it now
    }
    void completedFile(Download *d) override
    {
        noteOrigin(d);   // [after-files]
        const TransferInfo t = d->info();
        dirty.remove(d->id());
        emitNow(d, true);
        emit q->downloadCompleted(t);
        if (ctx.settings && ctx.settings->b(keys::transfers::AutoClearCompleted)) {
            const int sec = ctx.settings->i(keys::transfers::ClearCompleteDownloadsSec);
            const QString id = d->id();
            QTimer::singleShot(qMax(0, sec) * 1000, q, [this, id] {
                Download *x = byId.value(id);
                if (x && x->isFinished()) removeDownload(x, FileRemoval::Keep);
            });
        }
    }

    // [net-611] the copies a cut move may have made: withheld as they are, owned by the row; no torrent noted (a download
    // of the torrent does not take them over: they are not where it writes)
    void withholdFiles(Download *d, const QStringList &paths) override
    {
        if (paths.isEmpty()) return;
        withhold(d->id(), QString(), paths, true, true);
        updatePartials();   // hidden from the library now
    }
    void releaseWithheld(Download *d, const QString &dir) override   // [net-611]
    {
        const QString below = engine::pathKey(QDir::cleanPath(dir)) + QLatin1Char('/');
        int n = 0;
        for (auto it = withheld.begin(); it != withheld.end();) {
            if (it->owner == d->id() && it->torrent.isEmpty() && engine::pathKey(it.key()).startsWith(below)) {
                it = withheld.erase(it);
                ++n;
            } else {
                ++it;
            }
        }
        if (n == 0) return;
        withheldChanged();
        qCInfo(lcEngine) << d->id() << n << "files withheld for a move that waited are its torrent's again (or withheld anew)";
        updatePartials();
    }
    void notice(Download *d, const QString &text) override   // [ver-1]
    {
        if (!started || stopped) return;
        emitNow(d, true);
        shownText(text, "download notice");   // [iss-10]
        emit q->downloadNotice(d->id(), text);
    }
    void sharingChanged() override { updatePartials(); }   // [ver-1]
    void filesToChoose(Download *d, const QList<int> &proposed) override   // [ask-files]
    {
        requestRebalance();   // a waiting download leaves its place in the queue
        if (!started || stopped) return;
        emitNow(d, true);
        emit q->filesToChoose(d->id(), proposed);
    }
    void existingFiles(Download *d) override   // [ask-612]
    {
        requestRebalance();   // a waiting download leaves its place in the queue
        if (!started || stopped) return;
        emitNow(d, true);
        emit q->existingFilesFound(d->id());
    }
    void renamed(Download *d, bool ok, const QString &text) override   // [iss-12]
    {
        emitNow(d, true);
        if (!started || stopped) return;
        shownText(text, "download renamed");   // [iss-10]
        emit q->downloadRenamed(d->id(), ok, text);
        emit q->downloadNotice(d->id(), text);   // the Transfers page's status line
    }
    // [iss-12] the markers of a running rename: in the profile, where no user's file is
    QString renameMarkerDir() const override
    {
        return ctx.profileDir.isEmpty() ? QString() : QDir(ctx.profileDir).filePath(QStringLiteral("renames"));
    }
    // [iss-12] a name another download or torrent uses in that folder, now or once it is done
    bool pathUsedByOther(const Download *self, const QString &absPath) const override
    {
        const QString dir = QFileInfo(absPath).absolutePath();
        const bool cs = names::caseSensitiveAt(dir);
        for (const Download *x : list)
            if (x != self && x->usesPath(absPath, cs)) return true;
        // torrents of the session that no download has (library seeds)
        TorrentBackend *be = ctx.torrents;
        if (!be) return false;
        const QString key = names::sameNameKey(QDir::cleanPath(absPath), cs);
        auto k = [cs](const QString &p) { return names::sameNameKey(QDir::cleanPath(QDir::fromNativeSeparators(p)), cs); };
        for (const QString &id : be->torrents()) {
            if (self && id == self->torrentId()) continue;
            bool owned = false;
            for (const Download *x : list) owned = owned || x->torrentId() == id;
            if (owned) continue;
            const TorrentSnapshot sn = be->snapshot(id);
            if (!sn.seededPath.isEmpty() && k(sn.seededPath) == key) return true;
            for (const TorrentFile &f : sn.files) {
                const QString p = k(QDir(sn.savePath).filePath(QDir::fromNativeSeparators(f.path)));
                if (p == key || p.startsWith(key + QLatin1Char('/'))) return true;
            }
        }
        return false;
    }
    // [iss-12] the names in `dir` that a torrent of either session has or will write (a file there, or the folder its
    // files are in), but the torrents of `self`: a completion there takes the next free name
    QStringList torrentNamesIn(const Download *self, const QString &dir) const override
    {
        QStringList out;
        TorrentBackend *be = ctx.torrents;
        if (!be) return out;
        const QString d0 = QDir::cleanPath(QDir::fromNativeSeparators(dir));
        const bool cs = names::caseSensitiveAt(d0);
        const QString dk = names::sameNameKey(d0, cs);
        for (const QString &id : be->torrents()) {
            if (self && self->ownsTorrent(id)) continue;
            const TorrentSnapshot sn = be->snapshot(id);
            if (!sn.hasMetadata || sn.savePath.isEmpty()) continue;
            for (const TorrentFile &f : sn.files) {
                const QString p = QDir::cleanPath(QDir(sn.savePath).filePath(QDir::fromNativeSeparators(f.path)));
                if (!names::sameNameKey(p, cs).startsWith(dk + QLatin1Char('/'))) continue;
                const QString first = QDir(d0).relativeFilePath(p).section(QLatin1Char('/'), 0, 0);
                if (!first.isEmpty() && first != QLatin1String("..") && !out.contains(first)) out << first;
            }
        }
        return out;
    }
    // [iss-12] TorrentBackend::setKnownFiles: the files of the rows and of the library, for the torrent `tid` that is
    // being named (its own row, and the library files below that row's path, do not count)
    QList<qint64> knownFiles(const QString &tid, const QStringList &paths) const
    {
        QList<qint64> out(paths.size(), qint64(-1));
        if (stopped || paths.isEmpty()) return out;
        QHash<QString, bool> csAt;
        auto key = [&csAt](const QString &p) {
            const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(p));
            const QString dir = QFileInfo(clean).absolutePath();
            auto it = csAt.find(dir);
            if (it == csAt.end()) it = csAt.insert(dir, names::caseSensitiveAt(dir));
            return names::sameNameKey(clean, *it);
        };
        QMultiHash<QString, int> at;
        for (int i = 0; i < paths.size(); ++i) at.insert(key(paths.at(i)), i);
        QStringList ownRoots;
        for (const Download *x : list) {
            if (x->ownsTorrent(tid)) {
                if (!x->record().savePath.isEmpty()) ownRoots << key(x->record().savePath);
                continue;
            }
            qint64 size = -1;
            const QString f = x->knownFile(&size);
            if (f.isEmpty()) continue;
            const QList<int> hits = at.values(key(f));
            for (int i : hits)
                if (out.at(i) == -1) out[i] = size;
        }
        if (!ctx.library) return out;
        for (int i = 0; i < paths.size(); ++i) {
            if (out.at(i) != -1) continue;
            const QString k = key(paths.at(i));
            bool own = false;
            for (const QString &r : std::as_const(ownRoots)) own = own || k == r || k.startsWith(r + QLatin1Char('/'));
            SharedFile sf;
            if (!own && ctx.library->sharedFileAt(QFileInfo(paths.at(i)).absoluteFilePath(), &sf)) out[i] = sf.size;
        }
        return out;
    }

    // ---- [ver-1] Restart Download: the old data goes (by the rules of removeDownload with delete),
    // the download starts again from zero under the same id, in the same place of the list
    struct Disposal {
        QStringList deleted, failed, errors;   // [del-611] nothing goes to the trash
    };
    // [ed3k-1] another size (Download::noteSize), every condition asked again now. Only the download's own part
    // file goes, for good; another size than the link's keeps the root only (the other hashes named a file of
    // the link's size), the link's size gets the link's hashes back
    void restartWithSize(Download *old, qint64 size, const Sentence &text) override
    {
        if (byId.value(old->id()) != old) return;
        const QString no = old->sizeSwitchRefused(size);
        if (!no.isEmpty()) {
            qCInfo(lcEngine) << old->id() << "no size change to" << size << ":" << no;
            return;
        }
        restart(old, size, text);
    }
    void restart(Download *old, qint64 newSize = -1, const Sentence &text = Sentence())
    {
        const QString id = old->id();
        const int idx = int(list.indexOf(old));
        QStringList prune;
        DownloadDiskInfo di = old->diskInfo(&prune);
        const engine::DiskPlan plan = old->diskPlan(true);   // [del-1] a torrent's files: looked at when they are free
        TorrentBackend *be = ctx.torrents;
        const QString tid = old->torrentId();
        // a torrent leaves the session (libtorrent lets go of its files), its files go, then the same
        // torrent is added again (its .torrent or magnet: the info-hash makes it the same metadata)
        const bool inBackend = di.torrent && be && !tid.isEmpty() && be->torrents().contains(tid);
        if (inBackend) removingTorrents.insert(tid);
        old->stopForRestart(false);
        DownloadRecord r = old->restartRecord();
        r.engineState = old->restartBlob(false, newSize > 0);
        if (newSize > 0) {
            r.size = newSize;
            if (newSize != old->linkSize()) {
                FileHashes root;
                root.blake3 = r.hashes.blake3;
                r.hashes = root;
            }
        }
        auto *n = new Download(this, r, q);
        n->restoreState(r.engineState);
        list[idx] = n;
        byId.insert(id, n);
        lastSig.remove(id);
        lastEmit.remove(id);
        dirty.remove(id);
        QList<SearchSource> srcs;
        if (daoPtr)
            for (const SourceRecord &s : daoPtr->sources(id)) srcs << s.source;
        n->addSources(srcs, nullptr, true);
        old->deleteLater();
        if (newSize > 0) {   // [ed3k-1] the download's own part file and nothing else
            QStringList own;
            for (const QString &p : std::as_const(di.paths))
                if (old->ownPart(p)) own << p;
            di.paths = own;
            prune.clear();
        }
        qCInfo(lcEngine) << "restart" << id << userText(r.name) << ": disposing of" << userText(di.paths) << (inBackend ? "(once the torrent left the session)" : "");
        // [del-611] the old files go the one way every delete goes (the disposer: the look with the other downloads'
        // claims, stamps with the identity of each file, the drive), then the download starts; also when its torrent is
        // not in the session (before: every path the look found, for good, without claims: a file another torrent in the
        // same folder shares went too)
        // [del-611] what the size switch says, said when its old part file went: kept with the restart's mark, so that a stop
        // before that (the next start carries the restart out again from the mark) does not lose it
        if (newSize > 0) n->setRestartNote(text.shown(), text.logged());
        n->setRestartPending(true);
        PendingDelete pd = restartDelete(id, r.name, tid, di.paths, prune);
        if (newSize <= 0) {
            pd.planned = true;
            pd.plan = plan;
            pd.at = nowMs();
            pd.drive = driveOf(plan);
        } else {   // [ed3k-1] its own part file only, as it is now
            for (const QString &p : std::as_const(di.paths)) pd.stamps.insert(p, engine::stampOf(p));
            pd.sizeSwitch = true;
        }
        if (inBackend) {
            pendingDeletes << pd;
            QTimer::singleShot(tune.removeFallbackMs, q, [this, id] { flushPendingDelete(id, QString()); });
        } else {
            n->persist(true);
            runDelete(pd);
        }
        emitNow(n, true);
        updatePartials();
        requestRebalance();
    }
    void restartNotice(Download *n, const Disposal &r)
    {
        // [iss-10] shown as it is, logged with the name and the path marked; [lang-1] one MX_TR template each, so
        // the window can translate it (mx/log_text.h: Sentence(MX_TR(...)))
        const QString name = n->record().name;
        Sentence text = !r.deleted.isEmpty() ? Sentence(MX_TR("'%1' starts again from zero: its old data was deleted for good.")).user(name)
                                             : Sentence(MX_TR("'%1' starts again from zero.")).user(name);
        if (!r.failed.isEmpty()) {
            const QString failed = QDir::toNativeSeparators(r.failed.first());
            text = Sentence(MX_TR("%1 Could not be removed and stays on the disk: %2 (%3)."))
                       .both(programText(text.shown()), text.logged())
                       .user(failed)
                       .both(maybeProgramText(r.errors.value(0)), userValuesIn(r.errors.value(0), {failed, r.failed.first()}));
        }
        qCInfo(lcEngine).noquote() << n->id() << text.logged();
        notice(n, text.shown());
    }

    // ---- helpers
    void emitNow(Download *d, bool force = false)
    {
        lastEmit.insert(d->id(), engine::nowMs());
        dirty.remove(d->id());
        // [iss-47] round 3: where a finished file is offered is taken here, for the row and for every later read of it
        // (the local API: Download::offeredNow) until the next row: the two never differ
        timed(JobRowOffered, [&] { d->refreshOffered(); });
        TransferInfo t;
        quint64 sig = 0;
        timed(JobRowInfo, [&] {
            t = d->info();
            sig = infoSignature(t);
        });
        if (!force && lastSig.value(d->id()) == sig) return;   // [engine-4] nothing visible changed
        lastSig.insert(d->id(), sig);
        // [iss-10] [lang-1] each text of the row on its own (the screen test reads the program's texts by sink)
        shownText(t.statusText, "transfer status");
        shownText(t.errorText, "transfer error");
        shownText(t.diagnosis, "transfer diagnosis");
        shownText(t.name, "transfer row");
        for (const TransferSource &src : t.sources) {
            shownText(src.statusText, "source status");
            if (src.ownName)
                shownText(src.user.name, "source name");
            if (src.ownConnection)
                shownText(src.connection, "source connection");
        }
        emit q->transferChanged(t);
    }
    // [engine-4] hits of searches downloads follow, and the background size+name searches
    void onSearchHits(quint32 id, const QList<SearchHit> &hits)
    {
        if (nameSearches.contains(id)) {
            if (Download *x = byId.value(nameSearches.value(id)); x && !x->isFinished()) {
                x->nameSearchHits(hits);
                // [merge-1] folder torrents that may hold the file: their file lists decide
                if (ctx.search)
                    for (const QString &k : x->takeFileListWants()) ctx.search->requestBundleFiles(id, k);
            }
            return;
        }
        for (int i = 0; i < follows.size();) {
            const HitFollow f = follows.at(i);
            Download *x = byId.value(f.downloadId);
            if (!x || x->isFinished()) { follows.removeAt(i); continue; }
            ++i;
            if (f.query != id) continue;
            for (const SearchHit &h : hits) {
                const bool same = h.key == f.key
                                  || (!h.hashes.isEmpty() && x->hashes().matches(h.hashes) && !x->hashes().conflicts(h.hashes));
                if (same) x->addHitSources(h);
            }
        }
    }
    void onSearchFinished(quint32 id)
    {
        if (!nameSearches.contains(id)) return;
        if (Download *x = byId.value(nameSearches.value(id))) x->nameSearchFinished();
        // late answers still merge for a minute, then the hidden search is dropped
        QTimer::singleShot(60000, q, [this, id] {
            nameSearches.remove(id);
            if (ctx.search && !stopped) ctx.search->closeSearch(id);
        });
    }
    void startNameSearches(qint64 now)
    {
        if (!ctx.search || now - lastNameSearchMs < 10000) return;   // one background search per 10 s
        for (Download *x : std::as_const(list)) {
            if (!x->wantsNameSearch(now)) continue;
            const SearchQuery qq = x->nameSearchQuery();
            if (qq.networks.isEmpty() || qq.text.isEmpty()) continue;   // nobody to ask right now
            const quint32 sid = ctx.search->startBackgroundSearch(qq);
            nameSearches.insert(sid, x->id());
            x->nameSearchStarted(now, qq.networks);
            lastNameSearchMs = now;
            return;
        }
    }
    void flush()
    {
        if (stopped) return;
        const qint64 now = engine::nowMs();
        const QSet<QString> ids = dirty;
        for (const QString &id : ids) {
            Download *d = byId.value(id);
            if (!d) { dirty.remove(id); continue; }
            if (now - lastEmit.value(id) >= 1000) emitNow(d);
        }
    }
    // [safe-1] step D: after an unclean stop every unfinished download that holds data is verified
    // before it runs or is shared, one per disk and kChecksAtOnce at a time (the others wait, their status says so)
    // [iss-11] Verify File asked for by the user waits in the same line (after those checks): selecting
    // every row and choosing Verify File made each file be read at the same time (BitTorrent rechecks
    // of paused torrents start at once in libtorrent, whole-file checks filled the engine's disk threads)
    static constexpr int kChecksAtOnce = 2;
    bool checksPending = false;
    // [iss-11] L5 folder -> disk, kept: QStorageInfo reads the mount table; asked again after 10 minutes
    // (a disk mounted elsewhere)
    QHash<QString, QByteArray> diskCache;
    QElapsedTimer diskCacheAge;
    void requestChecks()
    {
        if (checksPending || stopped) return;
        checksPending = true;
        QTimer::singleShot(0, q, [this] { checksPending = false; startChecks(); });
    }
    void startChecks()
    {
        if (!started || stopped || closing) return;
        // [lt-1] one check per disk: two on the same hard disk take turns reading and each gets a fraction
        int running = 0;
        QSet<QByteArray> busyDisks;
        if (!diskCacheAge.isValid() || diskCacheAge.elapsed() > 600000) {
            diskCache.clear();
            diskCacheAge.start();
        }
        QHash<QString, QByteArray> &disks = diskCache;   // folder -> disk
        const auto diskOf = [&disks](Download *d) {
            const QString part = d->partPath();
            const QString dir = QFileInfo(QFileInfo::exists(part) ? part : d->record().savePath).absolutePath();
            auto it = disks.constFind(dir);
            if (it == disks.cend()) it = disks.insert(dir, QStorageInfo(dir).device());
            return it.value();
        };
        for (Download *d : std::as_const(list))
            if (d->isVerifying()) {
                ++running;
                busyDisks.insert(diskOf(d));
            }
        const QList<Download *> l = list;   // a check that ends at once may change the list order
        for (Download *d : l) {
            if (running >= kChecksAtOnce) break;
            if (!byId.contains(d->id()) || !d->checkFirst() || d->isVerifying()) continue;
            const QByteArray disk = diskOf(d);
            if (busyDisks.contains(disk)) continue;
            if (d->startCheckFirst() && d->isVerifying()) {
                ++running;
                busyDisks.insert(disk);
                MemoryWatch::note(QStringLiteral("a check after an unclean stop (%1 running)").arg(running));   // [iss-11]
            }
        }
        for (Download *d : l) {   // [iss-11] then Verify File, in the order of the list
            if (running >= kChecksAtOnce) break;
            if (!byId.contains(d->id()) || !d->verifyWanted() || d->isVerifying() || d->checkFirst()) continue;
            const QByteArray disk = diskOf(d);
            if (busyDisks.contains(disk)) continue;
            d->startVerify();
            if (d->isVerifying()) {
                ++running;
                busyDisks.insert(disk);
                MemoryWatch::note(QStringLiteral("Verify File (%1 running)").arg(running));   // [iss-11]
            }
            emitNow(d, true);
        }
    }
    void requestRebalance()
    {
        if (rebalancePending || stopped) return;
        rebalancePending = true;
        QTimer::singleShot(0, q, [this] { rebalancePending = false; rebalance(); });
    }
    void rebalance()
    {
        if (!started || stopped || closing) return;
        QList<Download *> run;
        // [str-1] a player waits for a stream: it always runs and takes no place of "downloads at once"
        for (Download *d : list) {
            if (!d->wantsToRun()) continue;
            if (d->streaming()) { if (!d->isActive()) d->activate(); continue; }
            // [ask-files] only the torrent's file list is fetched so that the user can choose: no place of "downloads at once"
            if (d->choosingFiles() == 1) { if (!d->isActive()) d->activate(); continue; }
            run << d;
        }
        std::stable_sort(run.begin(), run.end(), [](Download *a, Download *b) {
            if (a->record().priority != b->record().priority) return a->record().priority > b->record().priority;
            return a->record().sortOrder < b->record().sortOrder;
        });
        const int maxActive = ctx.settings ? qMax(1, ctx.settings->i(keys::transfers::MaxDownloads)) : 40;
        for (int i = 0; i < run.size(); ++i) {
            if (i >= maxActive && run.at(i)->isActive()) run.at(i)->deactivate();
        }
        for (Download *d : list)
            if (!d->wantsToRun() && d->isActive()) d->deactivate();
        for (int i = 0; i < run.size() && i < maxActive; ++i)
            if (!run.at(i)->isActive()) run.at(i)->activate();
        for (int i = maxActive; i < run.size(); ++i) run.at(i)->deactivate();   // status "Locally Queued"
    }
    // [ask-files] a request of the window for a whole torrent whose files are not chosen yet (not one file inside it,
    // not a file with a hash of its own), while transfers/askTorrentFiles is on: the user chooses its files first
    bool asksFiles(const DownloadRequest &req) const
    {
        if (!req.askFiles || !req.wantedFiles.isEmpty() || req.hashes.btFileIndex >= 0) return false;
        if (ctx.settings && !ctx.settings->b(keys::transfers::AskTorrentFiles)) return false;
        const FileHashes &h = req.hashes;
        if (!(h.ed2k + h.sha1 + h.tth + h.sha256 + h.md5 + h.aich + h.blake3).isEmpty()) return false;   // one file
        const QString link = req.uri.trimmed();
        const bool web = link.startsWith(QLatin1String("http"), Qt::CaseInsensitive);
        const bool torrentFile = (web ? QUrl(link).path() : link).endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive);
        return !h.btih.isEmpty() || torrentFile || link.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive);
    }
    // [i2p-1] as asked for, else the default of new torrents
    I2pMode i2pModeOf(const DownloadRequest &req) const
    {
        return req.i2pMode >= 0 ? I2pMode(qMin(req.i2pMode, 2)) : i2pModeFrom(ctx.settings ? ctx.settings->s(keys::i2p::TorrentMode) : QString());
    }
    Download *adopt(const DownloadRecord &rec)
    {
        auto *d = new Download(this, rec, q);
        list << d;
        byId.insert(rec.id, d);
        return d;
    }
    // [ui-j] removing a download: Keep (finished file stays; partial data stays and is remembered
    // so the download can continue from it) or Trash / TrashOrDelete (its own data, nothing else)
    struct KeptDownload {
        DownloadRecord rec;
        QStringList paths;                    // where its data is
        qint64 held = 0;
        QDateTime keptAt;
        // [del-611] the drive its data is on (noted by sweepRecords() while it is there) and since when its folder and
        // that drive are not there (0: they are): it only lets the download continue, so it ends after 90 days away
        QString root;
        qint64 awaySince = 0;
    };
    QList<KeptDownload> kept;
    struct PendingDelete {
        QString id, name, torrentId;
        QStringList paths, pruneDirs;
        bool restart = false;                 // [ver-1] Restart Download: the same download takes the torrent up again
        // [api-2] FileRemoval::Delete: for good. [del-611] every delete of 6.11; false only in an entry 6.10 wrote that
        // promised the trash (resumeDeletes() does not carry that one out)
        bool direct = true;
        // [del-1] the files are looked at by this plan when they are free (paths and pruneDirs are not used)
        bool planned = false;
        engine::DiskPlan plan;
        bool quiet = false;                   // nobody waits for its outcome: logged only (a second look, a delete of
                                              // the last session)
        bool again = false;                   // a second look
        // [del-611] what could not go (a file in use) is tried again after growing pauses (Tuning::deleteRetryMs), then at
        // the next start
        int tries = 0;                        // tries of this session that failed
        bool dirsOnly = false;                // only the download's folders that were not empty yet (nothing failed)
        // [own3-613] dirsOnly: names its tries removed in those folders (they are still its own while a handle elsewhere
        // keeps them), and the starts that took it up (kFolderStarts)
        QStringList names;
        int starts = 0;
        QStringList deletedBefore;            // what the tries before removed
        QStringList failedBefore, errorsBefore;     // what they could not remove and no later try takes (refused)
        // [del2] when in doubt, the file stays
        qint64 at = 0;                        // ms since the epoch: the last moment the download may have written its files
        qint64 notAfter = 0;                  // > 0: the look takes only files not modified after this
        bool listed = false;                  // planned: looked at; paths, pruneDirs and stamps are what goes
        engine::Stamps stamps;                // what each path was when it was looked at: it goes only when it still is
        QString canon;                        // [del2] where the download's folder really was (links resolved)
        bool whileWritten = false;            // the fallback came first: libtorrent may still write, so the look and the
                                              // removal are one step (no stamps); the second look follows
        // [del-611] the drive its folder was on when it was asked for (mx::storageRootOf): another drive there, or none,
        // and nothing of it is deleted (it waits)
        QString drive;
        bool resumed = false;                 // [del-611] read back from pending-deletes.json at this start
        qint64 bornBy = 0;                    // [own2-612] > 0: the end of the session that asked for it (its "at" then): a
                                              // file born later is not proven the torrent's by its birth (ListLimits)
        bool noBirthProof = false;            // [own2-612] taken up with the clock behind its "at" or bornBy: no birth proof
        bool sizeSwitch = false;              // [del-611] a restart for another size: its own part file only
    };
    // [del-611] the drive of a plan's folder now (empty when it cannot be told)
    static QString driveOf(const engine::DiskPlan &pl)
    {
        const QString dir = pl.kind == engine::DiskPlan::Kind::Torrent ? pl.save : QFileInfo(pl.path).absolutePath();
        return dir.isEmpty() || !QFileInfo::exists(dir) ? QString() : storageRootOf(dir + QStringLiteral("/."));
    }
    // [del-611] the same torrent taken again into the same place (its folder): only then are the files of an earlier
    // delete or of withheld entries that download's. Into another folder both go on
    bool takenAgain(const QString &id, const QString &torrentId, const QString &save) const
    {
        if (byId.contains(id)) return true;
        if (torrentId.isEmpty()) return false;
        for (Download *d : list)
            if (d->torrentId() == torrentId && engine::pathKey(d->diskPlan().save) == engine::pathKey(save)) return true;
        return false;
    }
    static PendingDelete restartDelete(const QString &id, const QString &name, const QString &tid, const QStringList &paths,
                                       const QStringList &prune)
    {
        PendingDelete p;
        p.id = id;
        p.name = name;
        p.torrentId = tid;
        p.paths = paths;
        p.pruneDirs = prune;
        p.restart = true;
        return p;
    }
    QList<PendingDelete> pendingDeletes;      // torrents: their files go once libtorrent let them go
    QSet<QString> removingTorrents;           // torrents removed with their download, until the backend confirms
    // [seed-611] finished torrents removed with their files kept that leave the session: id -> save folder. Their part
    // file (.<hash>.parts: the edges of files not wanted) goes once the torrent has left (removeLeftPartFiles)
    QHash<QString, QString> leftParts;
    QSet<QString> lastDeletes;   // [seed-611] the torrents of the unfinished deletes of the last session (resumeDeletes)
    qint64 lastKeptCheck = 0;
    qint64 lastRecordSweep = 0;   // [del-611] sweepRecords()
    bool sweepingRecords = false;
    // [own3-613] the look runs on a thread of its own, never on the shared pool (whose end the update waits for): a drive
    // that does not answer holds only it. recordStop: the engine is gone, the look stops before its next record
    QThreadPool *recordPool = nullptr;
    std::shared_ptr<std::atomic<bool>> recordStop = std::make_shared<std::atomic<bool>>(false);
    QHash<QString, qint64> recordLooked;   // [own3-613] a record's last answer (engine::nowMs()): the oldest come first
    QHash<QString, qint64> slowDrives;     // [own3-613] a drive that answered slowly: not asked before this time
    bool sweepPutOff = false;     // [own3-613] it left out files a delete was taking: again once no delete runs
    bool deletesOfNewer = false;  // [del-611] pending-deletes.json is of a newer OctoMX: never written, nothing carried out
    // [hot-603b] files of torrents that were not complete when their row left the list with its files kept: never hashed,
    // listed or offered while they stay as they were (same size and time); a download that writes one of them again
    // takes it over, and a file that changed or went is forgotten. Stored in the profile
    // [del-611] also the incomplete files of a torrent whose row went with a delete, until the delete took them (a file
    // the delete could not take stays withheld, also when the delete is given up). size -1: no stamp yet; the stamp is
    // taken when the torrent has left the session (libtorrent's last writes come before), and until then the file is
    // withheld as it is. owner: the download it was (its own delete may take it); torrent: a download that takes that
    // torrent again owns the files, and the entries go
    struct Withheld {
        qint64 size = -1;
        qint64 mtimeMs = 0;
        QString owner, torrent;
        QString root;   // [del-611] the drive it is on (noted by sweepRecords() while it is there): a folder that is gone
                        // from a drive that is there was deleted; one whose drive is not there is away and stays withheld
        // [del-611] which file it is (noted with its stamp, or the first time it is seen with none): the entry ends when
        // another file (another identity AND another size) is at its place; the library leaves this file alone also
        // under another name (a folder renamed or moved on the same drive)
        mx::FileIdentity id;
        qint64 goneSince = 0;   // [del-611] first seen deleted (its drive there): the entry ends 30 days later; 0: not gone
        // [net-611] what it holds (withheld_samples.h): the places the torrent did not have and had when it was withheld
        // (until its samples are taken), then samples of them; an entry without gaps (6.10, a delete of an earlier
        // session, a cut move's copy) takes spread samples at first sight. Looked at again only when its size, time or
        // identity changed, off the main thread (looking: a look runs)
        engine::FileGaps gaps;
        engine::ContentSamples samples;
        bool sampled = false;
        bool looking = false;
        // [net-611] its samples say "filled" since then (ctx.db->clock()), with the stamp it has now: taken as complete
        // only after tune.withheldFilledSettleMs without a change and a read of all its missing places; 0: not
        qint64 filledSince = 0;
        bool stamped() const { return size >= 0; }
    };
    QHash<QString, Withheld> withheld;
    // [net-611] where the files of a running move go (Download::movePlace: also a move a stop cut, until the backend told
    // how it ended), kept in withheld-files.json: at the next start the library leaves them alone from its first scan
    // (holdForLibrary), before the downloads are restored
    QStringList movePlaces;
    qint64 lastWithheldCheck = 0;
    QSet<QString> withheldTorrents;           // [del-611] the torrents of the entries
    bool withheldUnstamped = false;           // [del-611] an entry waits for its stamp
    void withheldChanged()
    {
        withheldTorrents.clear();
        withheldUnstamped = false;
        for (auto it = withheld.cbegin(); it != withheld.cend(); ++it) {
            if (!it->torrent.isEmpty()) withheldTorrents.insert(it->torrent);
            if (!it->stamped()) withheldUnstamped = true;
        }
        saveWithheld();
        heldIdentitiesToLibrary();
    }
    // [del-611] the library leaves a withheld file alone also under another name: by its identity
    void heldIdentitiesToLibrary()
    {
        if (!ctx.library) return;
        QList<mx::FileIdentity> ids;
        for (auto it = withheld.cbegin(); it != withheld.cend(); ++it)
            if (it->id.known) ids << it->id;
        ctx.library->setHeldFiles(ids);
    }
    // [after-files] torrents of several files whose rows completed or left the list: their folder, files and link, so that
    // a file of one in Shared Files finds its torrent after the row was cleared. Stored in the profile, newest first
    // [ask-612] at: when it was noted (ms since the epoch; 0: an entry of 6.11); made: the files the download wanted then
    // (OctoMX wrote them); stamps: of those, index -> the size and modification time (ms) each had when it was noted,
    // taken off the main thread (stamping: looks that run, this session) - EngineHost::ownClaims; claimOnly: a torrent of
    // one file, or one file inside a torrent (a row of its own): noted for ownClaims only, not for Other Files Of This
    // Torrent...
    struct Origin {
        QByteArray btih;
        QString name, saveDir, link;
        QList<BundleFile> files;
        qint64 at = 0;
        QList<int> made;
        QHash<int, QPair<qint64, qint64>> stamps;
        int stamping = 0;
        bool claimOnly = false;
    };
    QList<Origin> origins;
    static constexpr int kMaxOrigins = 300;

    QString originsFile() const
    {
        return ctx.profileDir.isEmpty() ? QString() : QDir(ctx.profileDir).filePath(QStringLiteral("torrent-origins.json"));
    }
    void loadOrigins()
    {
        origins.clear();
        QFile f(originsFile());
        if (originsFile().isEmpty() || !f.open(QIODevice::ReadOnly)) return;
        const QVariantMap root = QJsonDocument::fromJson(f.readAll()).toVariant().toMap();
        for (const QVariant &v : root.value(QStringLiteral("torrents")).toList()) {
            const QVariantMap m = v.toMap();
            Origin o;
            o.btih = QByteArray::fromHex(m.value(QStringLiteral("btih")).toString().toLatin1());
            o.name = m.value(QStringLiteral("name")).toString();
            o.saveDir = m.value(QStringLiteral("save")).toString();
            o.link = m.value(QStringLiteral("link")).toString();
            o.at = m.value(QStringLiteral("at")).toLongLong();
            for (const QVariant &mv : m.value(QStringLiteral("made")).toList()) o.made << mv.toInt();
            o.claimOnly = m.value(QStringLiteral("claim")).toBool();
            const QVariantMap st = m.value(QStringLiteral("stamps")).toMap();
            for (auto it = st.cbegin(); it != st.cend(); ++it) {
                const QVariantList l = it.value().toList();
                bool ok = false;
                const int i = it.key().toInt(&ok);
                if (ok && l.size() == 2) o.stamps.insert(i, qMakePair(l.at(0).toLongLong(), l.at(1).toLongLong()));
            }
            for (const QVariant &fv : m.value(QStringLiteral("files")).toList()) {
                const QVariantList l = fv.toList();
                if (l.size() != 3) continue;
                BundleFile b;
                b.index = l.at(0).toInt();
                b.path = l.at(1).toString();
                b.size = l.at(2).toLongLong();
                b.wanted = false;
                b.done = -1;
                o.files << b;
            }
            if (o.btih.size() == 20 && !o.saveDir.isEmpty() && (o.files.size() > 1 || (o.claimOnly && !o.files.isEmpty()))) origins << o;
        }
    }
    void saveOrigins()
    {
        if (originsFile().isEmpty()) return;
        QVariantList l;
        for (const Origin &o : std::as_const(origins)) {
            QVariantList files;
            for (const BundleFile &b : o.files) files << QVariant(QVariantList{b.index, b.path, b.size});
            QVariantList made;
            for (int i : o.made) made << i;
            QVariantMap m{{QStringLiteral("btih"), QString::fromLatin1(o.btih.toHex())}, {QStringLiteral("name"), o.name},
                          {QStringLiteral("save"), o.saveDir}, {QStringLiteral("link"), o.link}, {QStringLiteral("files"), files},
                          {QStringLiteral("at"), o.at}, {QStringLiteral("made"), made}};
            if (o.claimOnly) m.insert(QStringLiteral("claim"), true);
            if (!o.stamps.isEmpty()) {
                QVariantMap st;
                for (auto it = o.stamps.cbegin(); it != o.stamps.cend(); ++it)
                    st.insert(QString::number(it.key()), QVariantList{it.value().first, it.value().second});
                m.insert(QStringLiteral("stamps"), st);
            }
            l << m;
        }
        QSaveFile f(originsFile());
        if (f.open(QIODevice::WriteOnly)) {
            f.write(QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("torrents"), l}}).toJson(QJsonDocument::Compact));
            if (!f.commit()) qCWarning(lcEngine) << "cannot write" << userText(originsFile());
        }
    }
    void noteOrigin(Download *d)
    {
        TorrentBackend *be = ctx.torrents;
        const QString tid = d->torrentId();
        if (!be || tid.size() != 40) return;   // [ask-612] also a file inside a torrent and a torrent of one file (claimOnly)
        const TorrentSnapshot sn = be->snapshot(tid);
        if (sn.id.isEmpty() || !sn.hasMetadata || sn.savePath.isEmpty()) return;
        Origin o;
        o.btih = QByteArray::fromHex(tid.toLatin1());
        o.name = sn.name;
        o.saveDir = QDir::cleanPath(sn.savePath);
        o.at = QDateTime::currentMSecsSinceEpoch();   // [ask-612]
        const QString uri = d->record().uri.trimmed();
        o.link = uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) ? uri
                 : QStringLiteral("magnet:?xt=urn:btih:%1&dn=%2").arg(tid, QString::fromLatin1(QUrl::toPercentEncoding(sn.name)));
        for (int i = 0; i < sn.files.size(); ++i) {
            const TorrentFile &f = sn.files.at(i);
            if (const QString n = QDir::fromNativeSeparators(f.path); n.startsWith(QLatin1String(".pad/")) || n.contains(QLatin1String("/.pad/"))) continue;
            BundleFile b;
            b.index = i;
            b.path = QDir::fromNativeSeparators(f.path);
            b.size = f.size;
            b.wanted = false;
            b.done = -1;
            o.files << b;
            if (f.priority > 0) o.made << i;   // [ask-612] wanted: OctoMX wrote it
        }
        o.claimOnly = !d->record().isBundle || o.files.size() < 2;
        if (o.files.isEmpty()) return;
        for (int i = int(origins.size()) - 1; i >= 0; --i)
            if (origins.at(i).btih == o.btih && origins.at(i).saveDir == o.saveDir) {
                // [ask-612] the files an earlier row made stay noted; an entry for Other Files... stays one
                for (int m : origins.at(i).made)
                    if (!o.made.contains(m)) o.made << m;
                o.stamps = origins.at(i).stamps;   // the files looked at below get new ones
                o.stamping = origins.at(i).stamping;
                o.claimOnly = o.claimOnly && origins.at(i).claimOnly;
                origins.removeAt(i);
            }
        // [ask-612] the size and time of each file it made, as they are now (off the main thread)
        QList<QPair<int, QString>> look;
        for (const BundleFile &b : std::as_const(o.files))
            if (o.made.contains(b.index)) look << qMakePair(b.index, QDir(o.saveDir).filePath(b.path));
        if (!look.isEmpty()) ++o.stamping;
        origins.prepend(o);
        while (origins.size() > kMaxOrigins) origins.removeLast();
        saveOrigins();
        if (look.isEmpty()) return;
        QHash<int, qint64> sizes;
        for (const BundleFile &b : std::as_const(o.files)) sizes.insert(b.index, b.size);
        const QPointer<DownloadEngine> self(q);
        const QByteArray btih = o.btih;
        const QString saveDir = o.saveDir;
        threadPool.start([self, look, sizes, btih, saveDir] {
            QHash<int, QPair<qint64, qint64>> got;
            for (const auto &f : look) {
                const QFileInfo fi(f.second);
                if (fi.isFile() && !fi.isSymLink() && fi.size() == sizes.value(f.first, -1))
                    got.insert(f.first, qMakePair(fi.size(), fi.lastModified().toMSecsSinceEpoch()));
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, got, btih, saveDir] {
                if (!self) return;
                for (Origin &x : self->d->origins) {
                    if (x.btih != btih || x.saveDir != saveDir) continue;
                    x.stamping = qMax(0, x.stamping - 1);
                    for (const auto &f : x.made) x.stamps.remove(f);   // a file not complete now proves nothing
                    for (auto it = got.cbegin(); it != got.cend(); ++it) x.stamps.insert(it.key(), it.value());
                    self->d->saveOrigins();
                    break;
                }
            });
        });
    }

    QString withheldFile() const
    {
        return ctx.profileDir.isEmpty() ? QString() : QDir(ctx.profileDir).filePath(QStringLiteral("withheld-files.json"));
    }
    // [net-611] withheld-files.json and its copy of the save before (.old). A list that cannot be read (cut, damaged, not
    // a list) is never written over: it is kept aside under a name of its own and the copy before is read instead; a
    // list of a later version is read for what is known and kept aside before the first save of this version
    enum class ListRead { Ok, Missing, Damaged };
    static ListRead readWithheldList(const QString &path, QVariantMap *root)
    {
        QFile f(path);
        if (!f.exists()) return ListRead::Missing;
        if (!f.open(QIODevice::ReadOnly)) return ListRead::Damaged;   // there and not read: never written over
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) return ListRead::Damaged;
        *root = doc.object().toVariantMap();
        if (!root->value(QStringLiteral("files")).canConvert<QVariantList>() || root->value(QStringLiteral("v")).toInt() < 1)
            return ListRead::Damaged;
        return ListRead::Ok;
    }
    QString keepAside(const QString &path, const char *why)
    {
        const QString aside = QStringLiteral("%1.%2-%3").arg(path, QLatin1String(why)).arg(QDateTime::currentMSecsSinceEpoch());
        if (!QFile::rename(path, aside)) {
            qCWarning(lcEngine) << "cannot keep" << userText(path) << "aside: the withheld files are not written until it can";
            return QString();
        }
        return aside;
    }
    bool withheldMainGood = false;      // the list file is one this version wrote or read as good: it may become .old
    void loadWithheld()
    {
        withheld.clear();
        withheldMainGood = false;
        if (withheldFile().isEmpty()) return;
        const QString main = withheldFile(), old = main + QStringLiteral(".old");
        QVariantMap root;
        ListRead r = readWithheldList(main, &root);
        if (r == ListRead::Damaged) {
            const QString aside = keepAside(main, "damaged");
            qCWarning(lcEngine) << "the list of withheld files cannot be read: kept aside as" << userText(aside) << ", the one before is read";
            root.clear();
            r = readWithheldList(old, &root);
            if (r == ListRead::Damaged) {
                const QString aside2 = keepAside(old, "damaged");
                qCWarning(lcEngine) << "the list of withheld files before cannot be read either: kept aside as" << userText(aside2)
                                    << "; files withheld before are not known now";
                root.clear();
            }
        } else if (r == ListRead::Missing) {   // a stop between the copy and the new list: the one before
            if (readWithheldList(old, &root) == ListRead::Ok)
                qCWarning(lcEngine) << "the list of withheld files is not there, the one before is read";
            else
                root.clear();
        } else {
            withheldMainGood = true;
        }
        if (const int v = root.value(QStringLiteral("v")).toInt(); v > 1) {
            qCWarning(lcEngine) << "the list of withheld files is of a later version (" << v << "): what is known of it is read,"
                                << "and it is kept aside before it is written";
            withheldMainGood = false;   // never becomes .old: kept aside at the first save
        }
        for (const QVariant &v : root.value(QStringLiteral("files")).toList()) {
            const QVariantMap m = v.toMap();
            const QString path = m.value(QStringLiteral("path")).toString();
            if (path.isEmpty()) continue;
            Withheld w;
            w.size = m.value(QStringLiteral("size")).toLongLong();
            w.mtimeMs = m.value(QStringLiteral("mtime")).toLongLong();
            w.owner = m.value(QStringLiteral("owner")).toString();
            w.torrent = m.value(QStringLiteral("torrent")).toString();
            w.root = m.value(QStringLiteral("root")).toString();
            // [net-611] also one without a birth time (a weak identity: it only holds the file back, never allows a delete)
            w.id = mx::FileIdentity::restrictingFromVariant(m.value(QStringLiteral("id")).toMap());   // [del-611]
            w.goneSince = m.value(QStringLiteral("gone")).toLongLong();
            w.gaps = engine::FileGaps::fromVariant(m.value(QStringLiteral("gaps")).toMap());   // [net-611]
            w.sampled = m.contains(QStringLiteral("samples"));
            w.filledSince = m.value(QStringLiteral("filled")).toLongLong();
            w.samples = engine::samplesFromVariant(m.value(QStringLiteral("samples")).toList());
            withheld.insert(path, w);
        }
        movePlaces = root.value(QStringLiteral("moving")).toStringList();   // [net-611]
        withheldTorrents.clear();   // [del-611]
        withheldUnstamped = false;
        for (auto it = withheld.cbegin(); it != withheld.cend(); ++it) {
            if (!it->torrent.isEmpty()) withheldTorrents.insert(it->torrent);
            if (!it->stamped()) withheldUnstamped = true;
        }
        heldIdentitiesToLibrary();
    }
    void saveWithheld()
    {
        if (withheldFile().isEmpty()) return;
        // [net-611] the list as it was becomes .old (one this version did not read as good is kept aside instead), then
        // the new one is put there; an empty list is written too (a missing list means "read the one before")
        const QString main = withheldFile(), old = main + QStringLiteral(".old");
        if (QFile::exists(main)) {
            if (withheldMainGood) {
                QFile::remove(old);
                if (!QFile::rename(main, old)) qCWarning(lcEngine) << "cannot keep the list of withheld files as" << userText(old);
            } else {
                QVariantMap probe;
                const bool known = readWithheldList(main, &probe) == ListRead::Ok && probe.value(QStringLiteral("v")).toInt() <= 1;
                if (known) {   // e.g. written by 6.10: a good list, it becomes .old
                    QFile::remove(old);
                    QFile::rename(main, old);
                } else if (keepAside(main, probe.value(QStringLiteral("v")).toInt() > 1 ? "later" : "damaged").isEmpty()) {
                    return;   // never written over
                }
            }
        }
        QVariantList l;
        for (auto it = withheld.cbegin(); it != withheld.cend(); ++it) {
            QVariantMap m{{QStringLiteral("path"), it.key()}, {QStringLiteral("size"), it->size}, {QStringLiteral("mtime"), it->mtimeMs}};
            if (!it->owner.isEmpty()) m.insert(QStringLiteral("owner"), it->owner);   // [del-611]
            if (!it->torrent.isEmpty()) m.insert(QStringLiteral("torrent"), it->torrent);
            if (!it->root.isEmpty()) m.insert(QStringLiteral("root"), it->root);   // [del-611]
            if (it->id.known) m.insert(QStringLiteral("id"), it->id.toVariant());
            if (it->goneSince > 0) m.insert(QStringLiteral("gone"), it->goneSince);
            if (it->sampled) m.insert(QStringLiteral("samples"), engine::samplesToVariant(it->samples));   // [net-611]
            if (it->gaps.known) m.insert(QStringLiteral("gaps"), it->gaps.toVariant());   // also sampled: for "filled"
            if (it->filledSince > 0) m.insert(QStringLiteral("filled"), it->filledSince);
            l << m;
        }
        QSaveFile f(withheldFile());
        if (f.open(QIODevice::WriteOnly)) {
            QVariantMap root{{QStringLiteral("v"), 1}, {QStringLiteral("files"), l}};
            if (!movePlaces.isEmpty()) root.insert(QStringLiteral("moving"), movePlaces);   // [net-611]
            f.write(QJsonDocument::fromVariant(root).toJson(QJsonDocument::Compact));
            if (!f.commit()) qCWarning(lcEngine) << "cannot write" << userText(withheldFile());
            else withheldMainGood = true;
        }
    }
    // [del-611] stampNow false: the torrent is still in the session (libtorrent may still write the files): the entries
    // get their stamps when it has left (stampWithheld), withheld as they are until then; also a file not made yet
    // [net-611] gaps: what the torrent had of each file (its path as in paths), for the samples of its content
    void withhold(const QString &id, const QString &torrentId, const QStringList &paths, bool stampNow, bool keep,
                  const QHash<QString, engine::FileGaps> &gaps = {})
    {
        int n = 0;
        for (const QString &p : paths) {
            const QFileInfo fi(p);
            Withheld w;
            w.owner = id;
            w.torrent = torrentId;
            w.gaps = gaps.value(p);
            if (stampNow) {
                if (!fi.isFile() || fi.isSymLink()) continue;
                w.size = fi.size();
                w.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
                w.id = mx::fileIdentityOf(p);   // [del-611]
            } else if (fi.exists() && (!fi.isFile() || fi.isSymLink())) {
                continue;   // a folder or a link there: not a file of the torrent
            }
            withheld.insert(QDir::cleanPath(fi.absoluteFilePath()), w);
            ++n;
        }
        if (n == 0) return;
        withheldChanged();
        if (keep)
            qCInfo(lcEngine) << id << "left the list with" << n << "incomplete files of its torrent: they stay on the disk, not shared";
        else
            qCInfo(lcEngine) << id << "is deleted with" << n << "incomplete files of its torrent: not shared from now on, also if one stays";
    }
    // [del-611] the torrent has left the session: libtorrent writes none of its files any more. The entries that waited
    // get their stamps now (a file that is not there or not a plain file: forgotten)
    void stampWithheld(const QString &torrentId)
    {
        if (!withheldUnstamped || torrentId.isEmpty() || !withheldTorrents.contains(torrentId)) return;
        int stamped = 0, gone = 0;
        for (auto it = withheld.begin(); it != withheld.end();) {
            if (it->torrent != torrentId || it->stamped()) {
                ++it;
                continue;
            }
            const QFileInfo fi(it.key());
            if (!fi.isFile() || fi.isSymLink()) {
                it = withheld.erase(it);
                ++gone;
                continue;
            }
            it->size = fi.size();
            it->mtimeMs = fi.lastModified().toMSecsSinceEpoch();
            it->id = mx::fileIdentityOf(it.key());   // [del-611]
            ++stamped;
            ++it;
        }
        if (stamped + gone == 0) return;
        withheldChanged();
        qCInfo(lcEngine) << "the withheld incomplete files of torrent" << torrentId.left(8) << "as it left the session:" << stamped
                         << "stamped," << gone << "not there";
    }
    // [del-611] entries whose torrent a download took again: its files are that download's (busy while it writes them,
    // shared when it completes them); entries without a stamp whose torrent is not in the session any more (a start after
    // a quit before it had left, a removal the engine did not hear of): stamped
    // [wine-612] not before that download has decided the names of its files: its look at its folder tells the files of
    // the earlier row from the user's by these entries' stamps (EngineHost::ownClaims). Without them an incomplete file
    // kept from the earlier row was a file in the way: on Windows it is only as long as its last written block (libtorrent
    // sets no length on a sparse file there), so no other stamp of it holds, and the download went to "Name (2)" beside
    // its own data. It writes nothing until then; the entries stay withheld as they were
    void settleWithheld()
    {
        if (withheldTorrents.isEmpty()) return;
        // [del-611] the torrent and the folder it saves in: a withheld file below another folder stays withheld
        QHash<QString, QStringList> taken;
        for (Download *d : std::as_const(list)) {
            const QString t = d->torrentId();
            if (!t.isEmpty() && withheldTorrents.contains(t) && !d->namesUndecided())
                taken[t] << engine::pathKey(d->diskPlan().save) + QLatin1Char('/');
        }
        if (!taken.isEmpty()) {
            int n = 0;
            const auto below = [&taken](const QString &path, const QString &torrent) {
                const QString k = engine::pathKey(path);
                for (const QString &save : taken.value(torrent))
                    if (k.startsWith(save)) return true;
                return false;
            };
            for (auto it = withheld.begin(); it != withheld.end();) {
                if (below(it.key(), it->torrent)) {
                    it = withheld.erase(it);
                    ++n;
                } else {
                    ++it;
                }
            }
            withheldChanged();
            qCInfo(lcEngine) << n << "withheld incomplete files belong to a download of their torrent again";
        }
    }
    void stampLeftTorrents()
    {
        if (!withheldUnstamped) return;
        TorrentBackend *be = ctx.torrents;
        QSet<QString> waitingFor;
        for (auto it = withheld.cbegin(); it != withheld.cend(); ++it)
            if (!it->stamped()) waitingFor.insert(it->torrent);
        const QStringList inSession = be ? be->torrents() : QStringList();
        for (const QString &t : std::as_const(waitingFor))
            if (!t.isEmpty() && !removingTorrents.contains(t) && !inSession.contains(t) && !findByTorrent(t)) stampWithheld(t);
    }
    // [del-611] a delete given up for now whose torrent (or id) a download took again: that download's files now, the
    // delete ends and takes nothing
    void endTakenWaiting()
    {
        bool any = false;
        for (QList<PendingDelete> *l : {&waiting})
            for (int i = int(l->size()) - 1; i >= 0; --i) {
                const PendingDelete &w = l->at(i);
                if (!takenAgain(w.id, w.torrentId, w.plan.save)) continue;   // [del-611] into another folder: both go on
                qCInfo(lcEngine) << "not deleting the rest of the data of" << w.id << ": the torrent is downloading again";
                l->removeAt(i);
                any = true;
            }
        if (any) saveDeletes();
    }
    // [del-611] the entries of a download's delete whose files went (also a folder that went as one)
    void forgetDeletedWithheld(const QString &id)
    {
        bool any = false;
        for (auto it = withheld.begin(); it != withheld.end();) {
            // (a file not made yet of a torrent still in the session stays: libtorrent may make it, the second look takes it)
            if (it->owner == id && !QFileInfo(it.key()).isFile() && (it->stamped() || !removingTorrents.contains(it->torrent))) {
                it = withheld.erase(it);
                any = true;
            } else {
                ++it;
            }
        }
        if (any) withheldChanged();
    }
    // a withheld file that changed or went is forgotten (also one a download took over and finished)
    // [net-611] whether it is another file now is told by its content (withheld_samples.h): looked at off the main thread,
    // and only when its size, time or identity changed since it was last seen
    void checkWithheld(const QSet<QString> &busyNow)
    {
        bool changedAny = false;
        QStringList takeAsks, compareAsks, confirmAsks;
        for (auto it = withheld.begin(); it != withheld.end();) {
            if (!it->stamped()) {   // [del-611] its torrent has not left the session: withheld as it is
                ++it;
                continue;
            }
            const QFileInfo fi(it.key());
            if (busyNow.contains(it.key())) {
                qCInfo(lcEngine) << "a withheld incomplete file is written by a download again:" << userText(it.key());
                it = withheld.erase(it);
                changedAny = true;
                continue;
            }
            // [del-611] not there: it stays withheld (a folder renamed away and back, a drive that is away); sweepRecords()
            // notes when it was first seen deleted and ends the entry 30 days later
            if (!fi.exists() && !fi.isSymLink()) {
                ++it;
                continue;
            }
            if (!fi.isFile() || fi.isSymLink()) {   // a folder or a link at its place: no file of the torrent
                qCInfo(lcEngine) << "a withheld incomplete file's place holds a folder or a link now, its record ends:" << userText(it.key());
                it = withheld.erase(it);
                changedAny = true;
                continue;
            }
            if (it->goneSince != 0) {
                it->goneSince = 0;   // there again
                changedAny = true;
            }
            if (it->looking) {   // [net-611] a look at its content runs
                ++it;
                continue;
            }
            const mx::FileIdentity now = mx::fileIdentityOf(it.key());
            if (!it->sampled) {
                // [del-611] not looked into yet (or it could not be read so far): another identity AND another size is
                // another file at its place (the same size with another time, or the same file written to, stays withheld)
                if (it->id.known && now.known && !it->id.restricts(now) && fi.size() != it->size) {
                    qCInfo(lcEngine) << "another file is at the place of a withheld incomplete file, it is shared as any file:" << userText(it.key());
                    it = withheld.erase(it);
                    changedAny = true;
                    continue;
                }
                takeAsks << it.key();   // [net-611] its samples, at first sight
                ++it;
                continue;
            }
            // [net-611] its size, time or identity (also its change time: a write with its time set back) changed
            const bool sameId = it->id.known && now.known && it->id.volume == now.volume && it->id.id == now.id
                                && (it->id.weak || it->id.birth == now.birth) && (it->id.changed == 0 || it->id.changed == now.changed);
            if (fi.size() != it->size || fi.lastModified().toMSecsSinceEpoch() != it->mtimeMs || !sameId) compareAsks << it.key();
            else if (it->filledSince > 0 && clockNow() - it->filledSince >= tune.withheldFilledSettleMs) confirmAsks << it.key();
            ++it;
        }
        if (changedAny) withheldChanged();
        lookIntoWithheld(takeAsks, compareAsks, confirmAsks);
    }
    qint64 clockNow() const { return ctx.db ? ctx.db->clock().now() : nowMs(); }
    // [net-611] the samples of withheld files (first sight) and the comparisons with them (a file that changed), on a
    // thread of the pool at a low priority, one batch at a time; the answers are taken only for the entries as they were
    // asked for (a look that is not taken is asked again at the next check)
    struct SampleAsk {
        QString path;
        bool take = false;
        engine::FileGaps gaps;
        engine::ContentSamples samples;
        bool confirm = false;   // a read of all its missing places (gaps), the file as `stamp`
        engine::SampleStamp stamp = {};
    };
    struct SampleAnswer {
        QString path;
        bool take = false;
        bool confirm = false;
        bool filled = false;   // confirm: no block of zeros left in its missing places
        bool ok = false;
        engine::ContentSamples samples;
        engine::SampleVerdict verdict = engine::SampleVerdict::NotRead;
        engine::SampleStamp stamp;
    };
    bool samplingWithheld = false;
    void lookIntoWithheld(const QStringList &takeAsks, const QStringList &compareAsks, const QStringList &confirmAsks)
    {
        if (samplingWithheld || stopped || (takeAsks.isEmpty() && compareAsks.isEmpty() && confirmAsks.isEmpty())) return;
        QList<SampleAsk> asks;
        for (const QString &p : takeAsks) {
            Withheld &w = withheld[p];
            w.looking = true;
            asks << SampleAsk{p, true, w.gaps, {}};
        }
        for (const QString &p : compareAsks) {
            Withheld &w = withheld[p];
            w.looking = true;
            asks << SampleAsk{p, false, {}, w.samples};
        }
        for (const QString &p : confirmAsks) {
            Withheld &w = withheld[p];
            w.looking = true;
            SampleAsk a{p, false, w.gaps, {}};
            a.confirm = true;
            a.stamp.size = w.size;
            a.stamp.mtimeMs = w.mtimeMs;
            a.stamp.id = w.id;
            asks << a;
        }
        samplingWithheld = true;
        auto *watch = new QFutureWatcher<QList<SampleAnswer>>(q);
        QObject::connect(watch, &QFutureWatcherBase::finished, q, [this, watch] {
            const QList<SampleAnswer> r = watch->result();
            watch->deleteLater();
            samplingWithheld = false;
            if (!stopped) takeSampleAnswers(r);
        });
        samplePool.setMaxThreadCount(1);
        watch->setFuture(QtConcurrent::run(&samplePool, [asks, stop = sampleStop] {
            background::lowerThread(background::Level::Low);
            QList<SampleAnswer> out;
            for (const SampleAsk &a : asks) {
                if (*stop) break;
                SampleAnswer x;
                x.path = a.path;
                x.take = a.take;
                x.confirm = a.confirm;
                if (a.confirm) {
                    x.filled = engine::missingPlacesFilled(a.path, a.gaps, a.stamp, stop.get());
                    x.ok = true;
                } else if (a.take) {
                    x.ok = engine::takeSamples(a.path, a.gaps, &x.samples, &x.stamp);
                } else {
                    x.verdict = engine::compareSamples(a.path, a.samples, &x.stamp);
                    x.ok = x.verdict != engine::SampleVerdict::NotRead;
                }
                out << x;
            }
            return out;
        }));
    }
    void takeSampleAnswers(const QList<SampleAnswer> &answers)
    {
        int taken = 0, same = 0, ended = 0;
        for (const SampleAnswer &a : answers) {
            auto it = withheld.find(a.path);
            if (it == withheld.end()) continue;
            it->looking = false;
            if (!a.ok) continue;   // not read now: asked again at the next check
            if (a.confirm) {
                if (a.filled) {
                    qCInfo(lcEngine) << "a withheld incomplete file has all its missing places filled and did not change for"
                                     << tune.withheldFilledSettleMs / 60000 << "minutes, it is shared as any file:" << userText(a.path);
                    withheld.erase(it);
                    ++ended;
                } else {
                    // a block of zeros left, or it changed meanwhile: withheld, looked at again when it changes
                    qCInfo(lcEngine) << "a withheld incomplete file still has places that were not written:" << userText(a.path);
                    it->filledSince = 0;
                    ++same;
                }
                continue;
            }
            it->filledSince = 0;   // a look at the file as it is now: any earlier "filled" was of another state of it
            if (a.take) {
                // what it holds now is this entry's file from now on (also one of 6.10 whose stamp is older)
                it->samples = a.samples;
                it->sampled = true;
                ++taken;
            } else if (a.verdict == engine::SampleVerdict::Same) {
                ++same;   // the fragment as it was (also put back under another identity): withheld, its stamp follows it
            } else if (a.verdict == engine::SampleVerdict::Filled) {
                // [net-611] every sampled missing place holds data: taken only when it stays so and a read of all of them
                // finds none left unwritten (another program may still be filling it, rarest first)
                it->filledSince = clockNow();
                ++same;
                qCInfo(lcEngine) << "a withheld incomplete file holds data at every sampled missing place: shared if it does not"
                                 << "change for" << tune.withheldFilledSettleMs / 60000 << "minutes and none of its missing places is empty:"
                                 << userText(a.path);
            } else {
                qCInfo(lcEngine) << "a withheld incomplete file holds" << engine::verdictName(a.verdict)
                                 << "now, it is shared as any file:" << userText(a.path);
                withheld.erase(it);
                ++ended;
                continue;
            }
            it->size = a.stamp.size;
            it->mtimeMs = a.stamp.mtimeMs;
            if (a.stamp.id.known) it->id = a.stamp.id;
        }
        if (taken + same + ended > 0) {
            withheldChanged();
            qCInfo(lcEngine) << "withheld incomplete files looked into:" << taken << "noted," << same << "the same," << ended << "ended";
        }
    }

    // [del-611] the records about files that may be gone: withheld files and kept downloads. Off the main thread (a drive
    // that is away can make a look slow): the drive of each file is noted while it is there (mx::storageRootOf); a file
    // that mx::fileFate() finds deleted ends its record; one whose drive is away (#47) keeps it: a withheld file stays
    // withheld without a limit of time, a kept download ends after 90 days away. Records of 6.10 (no drive noted) end
    // only where that is certain (engine::fateWithoutNote). Never a file on the disk: only OctoMX's own records. At the
    // start, then every 10 minutes while there are records
    static constexpr qint64 kAwayMaxMs = 90LL * 24 * 3600 * 1000;
    static constexpr qint64 kWithheldGoneMs = 30LL * 24 * 3600 * 1000;   // [del-611]
    struct RecordFate {
        QString key;          // withheld: the path; kept: the record's id
        bool there = false;   // the file (a kept download: one of its files) is there
        FileFate fate = FileFate::Same;
        QString root;         // its drive, where it could be told
    };
    void sweepRecords()
    {
        if (sweepingRecords || stopped) return;
        // [own3-613] the tick's clock (engine::nowMs, monotonic): with the epoch here the tick's "every 10 minutes" never
        // came, only the look at the start
        lastRecordSweep = engine::nowMs();
        struct Ask {
            QString key;
            QStringList paths;
            QString root;
            qint64 size = -1, mtimeMs = 0;
            bool restricts = false;
            bool kept = false;     // [own3-613] a kept download's record (else a withheld file's)
            QString group;         // [own3-613] its drive (recordGroup)
            qint64 looked = 0;     // [own3-613] its last answer
        };
        QList<Ask> withheldAsks, keptAsks;   // [del-611] a withheld entry keeps a file from being offered: Ask::restricts
        // [own3-613] not the files a delete is taking now (at the start: the deletes of the last session, beside this
        // look): its look would list their folders while the delete removes them, and a folder being listed cannot go
        // on Windows (wine: the gate's quitBeforeTorrentLeft). They stay withheld and are looked at once no delete runs
        // (one given up for now is not running: its files are looked at as any)
        QSet<QString> takers, taking;
        const auto taker = [&](const PendingDelete &p) {
            takers.insert(p.id);
            for (const QString &x : p.planned ? p.plan.busy : p.paths) taking.insert(x);
        };
        for (const PendingDelete &p : std::as_const(pendingDeletes)) taker(p);
        for (const PendingDelete &p : std::as_const(soon)) taker(p);
        for (const PendingDelete &p : std::as_const(disposing)) taker(p);
        for (const PendingDelete &p : std::as_const(lookAgain)) taker(p);
        sweepPutOff = false;
        for (auto it = withheld.cbegin(); it != withheld.cend(); ++it) {
            if (!it->stamped()) continue;
            if (takers.contains(it->owner) || taking.contains(it.key())) {
                sweepPutOff = true;
                continue;
            }
            withheldAsks << Ask{it.key(), {it.key()}, it->root, it->size, it->mtimeMs, true, false, {}, 0};
        }
        for (const KeptDownload &k : std::as_const(kept)) keptAsks << Ask{k.rec.id, k.paths, k.root, -1, 0, false, true, {}, 0};
        // [own3-613] a drive that answered slowly waits out its time; the records not looked at for longest come first (a
        // look cut by its time budget goes on where it stopped)
        const qint64 now = engine::nowMs();
        for (auto it = slowDrives.begin(); it != slowDrives.end();)
            it = it.value() <= now ? slowDrives.erase(it) : std::next(it);
        QHash<QString, qint64> looked;
        QList<Ask> asks;
        int later = 0;
        for (QList<Ask> *list : {&withheldAsks, &keptAsks}) {
            QList<Ask> stay;
            for (Ask &a : *list) {
                const QString lk = (a.kept ? QStringLiteral("k\n") : QStringLiteral("w\n")) + a.key;
                a.looked = recordLooked.value(lk);
                if (a.looked) looked.insert(lk, a.looked);
                a.group = recordGroup(a.paths.value(0), a.root);
                if (slowDrives.contains(a.group)) {
                    ++later;
                    continue;
                }
                stay << a;
                asks << a;
            }
            *list = stay;
        }
        recordLooked = looked;   // (records that ended are forgotten)
        std::stable_sort(asks.begin(), asks.end(), [](const Ask &a, const Ask &b) { return a.looked < b.looked; });
        if (engine::g_recordSweepHook) {
            QStringList asked;
            for (const Ask &a : std::as_const(withheldAsks)) asked << a.key;
            engine::g_recordSweepHook(asked);
        }
        if (asks.isEmpty()) return;
        sweepingRecords = true;
        const QString home = ctx.profileDir;
        // [own3-613] on the thread: copies only (the asks, the profile folder, limits), nothing of the engine; it stops
        // before the next record once the engine is gone (stop), and its result reaches the engine through the watcher
        // (a child of it: a result after its end goes nowhere)
        struct Out {
            QList<RecordFate> withheld, kept;
            QStringList slow;   // drives that answered slowly
            int left = 0;       // records not reached (a slow drive, the time budget)
        };
        const int slowMs = tune.recordSlowMs, budgetMs = tune.recordBudgetMs;
        // the test seam is copied here, on the main thread: the look's thread reads no global, also not after main has returned
        const auto look = [home, slowMs, budgetMs, stop = recordStop, hook = engine::g_recordLookHook](const QList<Ask> &asks) {
            Out out;
            QSet<QString> slow;
            QElapsedTimer all;
            all.start();
            for (const Ask &a : asks) {
                if (stop->load()) break;
                if (slow.contains(a.group) || all.elapsed() > budgetMs) {
                    ++out.left;
                    continue;
                }
                QElapsedTimer one;
                one.start();
                if (hook) hook(a.paths.value(0));
                RecordFate f;
                f.key = a.key;
                for (const QString &p : a.paths) {
                    const QFileInfo fi(p);
                    if (!fi.exists() && !fi.isSymLink()) continue;
                    f.there = true;
                    f.root = storageRootOf(p);
                    break;
                }
                if (!f.there && !a.paths.isEmpty())
                    f.fate = a.root.isEmpty() ? engine::fateWithoutNote(a.paths.first(), home, a.restricts) : fileFate(a.paths.first(), a.size, a.mtimeMs, a.root);
                (a.kept ? out.kept : out.withheld) << f;   // (an answer, slow or not, is used)
                if (one.elapsed() > slowMs && !slow.contains(a.group)) {
                    slow.insert(a.group);
                    out.slow << a.group;
                }
            }
            return out;
        };
        if (!recordPool) {
            recordPool = new QThreadPool;
            recordPool->setMaxThreadCount(1);
            recordPool->setExpiryTimeout(-1);   // its thread stays: one left to the end of the program touches nothing more
        }
        auto *w = new QFutureWatcher<Out>(q);
        QObject::connect(w, &QFutureWatcherBase::finished, q, [this, w, later] {
            const Out r = w->result();
            w->deleteLater();
            sweepingRecords = false;
            if (stopped) return;
            const qint64 at = engine::nowMs();
            for (const RecordFate &f : r.withheld) recordLooked.insert(QStringLiteral("w\n") + f.key, at);
            for (const RecordFate &f : r.kept) recordLooked.insert(QStringLiteral("k\n") + f.key, at);
            for (const QString &g : r.slow) {
                slowDrives.insert(g, at + tune.recordBackoffMs);
                qCInfo(lcEngine) << "a drive answered slowly (over" << tune.recordSlowMs << "ms): its records of files are looked at again in"
                                 << tune.recordBackoffMs / 1000 << "s:" << userText(g);
            }
            if (r.left > 0)   // (those of a drive that waits out its time were told when it began)
                qCInfo(lcEngine) << "records of files looked at:" << r.withheld.size() + r.kept.size() << "and" << r.left + later
                                 << "left for a later look (a slow drive or the time of a look)";
            applyRecordFates(r.withheld, r.kept);
        });
        w->setFuture(QtConcurrent::run(recordPool, [look, asks] { return look(asks); }));
    }
    // [own3-613] the end of the engine: a look that still runs stops before its next record; waited for briefly, then left
    // to the end of the program (it reads only, at the user's paths and the profile folder, never the program's folder)
    void endRecordLook()
    {
        recordStop->store(true);
        if (!recordPool) return;
        if (recordPool->waitForDone(kRecordLookEndMs)) {
            delete recordPool;
        } else {
            qCWarning(lcEngine) << "a look at the records of files still waits for a drive: left to the end of the program";
            // (not deleted: its destructor would wait for the drive)
        }
        recordPool = nullptr;
    }
    void applyRecordFates(const QList<RecordFate> &forWithheld, const QList<RecordFate> &forKept)
    {
        // the days are counted on the profile's clock (mx/profile_clock.h): a wrong date of the computer ends nothing early
        const qint64 now = ctx.db ? ctx.db->clock().now() : nowMs();
        int gone = 0, noted = 0;
        for (const RecordFate &f : forWithheld) {
            auto it = withheld.find(f.key);
            if (it == withheld.end()) continue;
            if (f.there) {
                if (it->root.isEmpty() && !f.root.isEmpty()) {
                    it->root = f.root;
                    ++noted;
                }
                if (it->goneSince != 0) {
                    it->goneSince = 0;
                    ++noted;
                }
            } else if (f.fate == FileFate::Deleted && !QFileInfo::exists(f.key)) {
                // [del-611] it ends only when it has been gone for 30 days: a folder renamed away and back, or moved and moved
                // back, must not bring a fragment back to be offered
                if (it->goneSince == 0 || it->goneSince > now + ProfileClock::kFutureSlackMs) {   // (from another clock: anew)
                    it->goneSince = now;
                    ++noted;
                    qCInfo(lcEngine) << "a withheld incomplete file is not there (its drive is), its record ends in 30 days if it stays away:"
                                     << userText(f.key);
                } else if (now - qMax(it->goneSince, ctx.db ? ctx.db->clock().floor() : 0) > kWithheldGoneMs) {   // ([audit-611] ageMs())
                    qCInfo(lcEngine) << "a withheld incomplete file has been gone for 30 days, its record ends:" << userText(f.key);
                    withheld.erase(it);
                    ++gone;
                }
            }
        }
        if (gone + noted > 0) withheldChanged();
        bool keptChanged = false;
        for (const RecordFate &f : forKept) {
            int i = 0;
            while (i < kept.size() && kept.at(i).rec.id != f.key) ++i;
            if (i == kept.size()) continue;
            KeptDownload &k = kept[i];
            if (f.there) {
                if ((k.root.isEmpty() && !f.root.isEmpty()) || k.awaySince != 0) {
                    if (k.root.isEmpty()) k.root = f.root;
                    k.awaySince = 0;
                    keptChanged = true;
                }
                continue;
            }
            if (f.fate == FileFate::Deleted) {
                qCInfo(lcEngine) << "kept partial download" << k.rec.id << userText(k.rec.name) << "was deleted with its folder";
                kept.removeAt(i);
                keptChanged = true;
            } else if (f.fate == FileFate::Away) {
                if (k.awaySince == 0 || k.awaySince > now + ProfileClock::kFutureSlackMs) {   // (from another clock: anew)
                    k.awaySince = now;
                    keptChanged = true;
                } else if (now - qMax(k.awaySince, ctx.db ? ctx.db->clock().floor() : 0) > kAwayMaxMs) {   // ([audit-611] ageMs())
                    qCInfo(lcEngine) << "kept partial download" << k.rec.id << userText(k.rec.name) << "ends: its drive has been away for 90 days";
                    kept.removeAt(i);
                    keptChanged = true;
                }
            }
        }
        if (keptChanged) saveKept();
        if (gone + noted > 0 || keptChanged)
            qCInfo(lcEngine) << "records of files looked at:" << gone << "withheld ended," << noted << "drives or times noted";
    }

    // [del-1] the files of a delete go on a thread of their own (disposer.h), one delete after the other
    engine::Disposer disposer;
    QList<PendingDelete> disposing;           // given to the disposer, not done yet
    QHash<QString, PendingDelete> lookAgain;  // by torrent: its files went before it had left the session (the
                                              // fallback timer came first): looked at once more when it has
    QList<PendingDelete> soon;                // a moment for the disk thread to close its handles, then runDelete()
    // [del-611] given up for now (a file in use for minutes): in pending-deletes.json for the next start, what it may still
    // take hidden from the library until then; ends when a download takes its torrent (or its id) again
    QList<PendingDelete> waiting;
    static bool sameDelete(const PendingDelete &a, const PendingDelete &b)
    {
        return a.id == b.id && a.again == b.again && a.restart == b.restart;
    }
    void runSoon(const PendingDelete &x, int ms = 300)
    {
        soon << x;
        QTimer::singleShot(ms, q, [this, x] {
            for (int i = 0; i < soon.size(); ++i)
                if (sameDelete(soon.at(i), x)) {
                    runDelete(soon.takeAt(i));
                    return;
                }
        });
    }
    // what the deletes that are not done may remove: the library leaves it alone
    void deleteBusy(QSet<QString> &busy) const
    {
        const auto add = [&busy](const PendingDelete &p) {
            // [own3-613] one that only removes empty folders takes nothing: hiding its plan's top folder would keep what
            // the user (or another download) puts there from being shared until it ends (up to 3 starts)
            if (p.dirsOnly) return;
            for (const QString &x : p.planned ? p.plan.busy : p.paths) busy.insert(x);
        };
        for (const PendingDelete &p : pendingDeletes) add(p);
        for (const PendingDelete &p : soon) add(p);
        for (const PendingDelete &p : disposing) add(p);
        for (const PendingDelete &p : lookAgain) add(p);
        for (const PendingDelete &p : waiting) add(p);   // [del-611]
    }

    // [del2] what every other download claims (its files, its .parts, its part file, what its delete would take, kept and
    // withheld data): a delete never takes it, and a folder that holds it does not go as one
    // (withWithheld false: the leftovers of a finished torrent, which may be on that list themselves: [after-files])
    QStringList claimsBesides(const QString &id, bool withWithheld = true) const
    {
        QStringList c;
        for (Download *d : list) {
            if (d->id() == id) continue;
            const engine::DiskPlan pl = d->diskPlan();
            c << pl.busy;
            if (pl.kind == engine::DiskPlan::Kind::Torrent) {
                const QDir dir(pl.save);
                for (const QString &rel : pl.files)
                    if (engine::safeRelative(rel)) c << QDir::cleanPath(dir.absoluteFilePath(rel));
                if (!pl.parts.isEmpty()) c << pl.parts;
            } else if (!pl.path.isEmpty()) {
                c << pl.path;
            }
        }
        for (const KeptDownload &k : kept) c << k.paths;
        for (auto it = withheld.cbegin(); withWithheld && it != withheld.cend(); ++it)
            if (it->owner != id) c << it.key();   // [del-611] its own delete (also a later try of it) may take them
        return c;
    }
    static qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
    // [del2] the real folder of a plan's files (a save folder that is a link: where it points); empty when it is not there
    static QString canonOf(const engine::DiskPlan &pl)
    {
        const QString dir = pl.kind == engine::DiskPlan::Kind::Torrent ? pl.save : QFileInfo(pl.path).absolutePath();
        return dir.isEmpty() ? QString() : QFileInfo(dir).canonicalFilePath();
    }
    static QString machineId() { return QString::fromLatin1(QSysInfo::machineUniqueId().toHex()); }

    // [del-1] the deletes that are not done, in the profile: a quit before they are done leaves them for the next start
    QString deletesFile() const
    {
        return ctx.profileDir.isEmpty() ? QString() : QDir(ctx.profileDir).filePath(QStringLiteral("pending-deletes.json"));
    }
    void saveDeletes()
    {
        if (deletesFile().isEmpty()) return;
        if (deletesOfNewer) return;   // [del-611] left as it is (its entries are not ours to drop)
        QVariantList l;
        const qint64 now = nowMs();
        const QString machine = machineId();
        // [own2-612] "v" 3 when a plan has files that only a proof may take (DiskPlan::unproven): 6.11 knows no such files
        // and would take them by its own rules; it carries out no delete of a newer version (the files stay, not shared)
        bool proofs = false;
        // [del2] when it was written and on which computer; a delete whose torrent is still in the session: libtorrent
        // may write until now
        const auto add = [&](const PendingDelete &p, bool stillWritten) {
            if (!p.planned || p.restart) return;   // a restart has its own mark (Download::restartPending)
            proofs = proofs || !p.plan.unproven.isEmpty() || p.noBirthProof;
            QVariantMap m{{QStringLiteral("id"), p.id}, {QStringLiteral("name"), p.name}, {QStringLiteral("torrent"), p.torrentId},
                          {QStringLiteral("direct"), p.direct},
                          {QStringLiteral("plan"), p.plan.toVariant()}, {QStringLiteral("at"), stillWritten ? now : p.at},
                          {QStringLiteral("machine"), machine}, {QStringLiteral("notAfter"), p.notAfter},
                          {QStringLiteral("canon"), p.canon.isEmpty() ? canonOf(p.plan) : p.canon}};
            if (p.bornBy > 0) m.insert(QStringLiteral("bornBy"), p.bornBy);   // [own2-612]
            if (p.noBirthProof) m.insert(QStringLiteral("noBirthProof"), true);   // [own2-612] (also when the clock has caught up)
            if (!p.drive.isEmpty()) m.insert(QStringLiteral("drive"), p.drive);   // [del-611]
            if (p.listed) {
                m.insert(QStringLiteral("listed"), true);
                m.insert(QStringLiteral("paths"), p.paths);
                m.insert(QStringLiteral("prune"), p.pruneDirs);
                m.insert(QStringLiteral("stamps"), engine::stampsToVariant(p.stamps));
                // [own3-613] a folders-only entry (no paths): read by 6.12 and 6.11 as any, without these two
                if (p.dirsOnly && !p.names.isEmpty()) m.insert(QStringLiteral("names"), p.names);
                if (p.dirsOnly && p.starts > 0) m.insert(QStringLiteral("starts"), p.starts);
            }
            l << m;
        };
        for (const PendingDelete &p : std::as_const(pendingDeletes)) add(p, true);
        for (const PendingDelete &p : std::as_const(disposing)) add(p, false);
        for (const PendingDelete &p : std::as_const(soon)) add(p, false);
        for (const PendingDelete &p : std::as_const(lookAgain)) add(p, true);
        for (const PendingDelete &p : std::as_const(waiting)) add(p, false);   // [del-611]
        if (l.isEmpty()) {
            QFile::remove(deletesFile());
            return;
        }
        QSaveFile f(deletesFile());
        if (f.open(QIODevice::WriteOnly)) {
            f.write(QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), proofs ? 3 : 2}, {QStringLiteral("deletes"), l}}).toJson(QJsonDocument::Compact));
            if (!f.commit()) qCWarning(lcEngine) << "cannot write" << userText(deletesFile());
        }
    }
    // [del2] why an entry of pending-deletes.json is not finished (empty: it may be)
    // [del-611] *folderMissing: every rule before the folder's was met and the folder is not there
    static QString resumeProblem(const QVariantMap &m, const PendingDelete &p, qint64 now, const QString &machine, bool *folderMissing = nullptr)
    {
        constexpr qint64 kWeekMs = 7LL * 24 * 3600 * 1000;
        if (p.id.isEmpty() || p.plan.kind == engine::DiskPlan::Kind::None) return QStringLiteral("damaged");
        if (p.at <= 0 || p.at > now + 60000) return QStringLiteral("damaged (its time)");
        if (now - p.at > kWeekMs) return QStringLiteral("older than 7 days");
        if (machine.isEmpty() || m.value(QStringLiteral("machine")).toString() != machine) return QStringLiteral("written on another computer");
        const QString bad = engine::planProblem(p.plan);
        if (!bad.isEmpty()) return bad;
        // [del2] the folder is still the one it was (not a link that points elsewhere now)
        const QString canon = m.value(QStringLiteral("canon")).toString();
        if (folderMissing && !canon.isEmpty() && canonOf(p.plan).isEmpty()) *folderMissing = true;   // [del-611]
        if (canon.isEmpty() || canonOf(p.plan) != canon) return QStringLiteral("its folder is not the one it was");
        if (!p.listed) return {};
        if (p.stamps.isEmpty() && !p.paths.isEmpty()) return QStringLiteral("damaged (no stamps)");
        const bool torrent = p.plan.kind == engine::DiskPlan::Kind::Torrent;
        const QString base = torrent ? engine::pathKey(p.plan.save) + QLatin1Char('/') : QString();
        const auto inside = [&](const QString &x) {
            const QString k = engine::pathKey(x);
            if (torrent) return k.size() > base.size() && k.startsWith(base) && engine::safeRelative(k.mid(base.size()));
            return k == engine::pathKey(p.plan.path);
        };
        for (const QString &x : p.paths) if (!inside(x)) return QStringLiteral("damaged (a path outside its folder)");
        for (const QString &x : p.pruneDirs) if (!torrent || !inside(x)) return QStringLiteral("damaged (a folder outside its folder)");
        for (const QString &x : p.names) if (!inside(x)) return QStringLiteral("damaged (a path outside its folder)");   // [own3-613]
        for (auto it = p.stamps.cbegin(); it != p.stamps.cend(); ++it)
            if (!inside(it.key())) return QStringLiteral("damaged (a path outside its folder)");
        return {};
    }
    // [del-611] an unfinished delete of 6.10 that was to move the files to the trash: OctoMX no longer uses it, and the user
    // was not told "for good", so nothing is deleted. What may be incomplete stays hidden from the library (all of an
    // unfinished download: which of its files were complete is not written down; a finished one's are complete), and the
    // user is told where the files are
    void keepTrashPromise(const PendingDelete &p)
    {
        const engine::DiskPlan &pl = p.plan;
        QStringList files;
        QString where;
        if (pl.kind == engine::DiskPlan::Kind::Torrent && engine::planProblem(pl).isEmpty()) {
            const QDir dir(pl.save);
            QString top;
            bool oneTop = true;
            const QSet<QString> pre(pl.preexisting.cbegin(), pl.preexisting.cend());
            for (const QString &rel : pl.files) {
                const QString first = rel.contains(QLatin1Char('/')) ? rel.section(QLatin1Char('/'), 0, 0) : QString();
                if (top.isEmpty() && files.isEmpty()) top = first;
                oneTop = oneTop && !first.isEmpty() && first == top;
                if (!pre.contains(rel)) files << QDir::cleanPath(dir.absoluteFilePath(rel));
            }
            where = oneTop && !top.isEmpty() ? QDir::cleanPath(dir.absoluteFilePath(top)) : QDir::cleanPath(pl.save);
        } else if (pl.kind != engine::DiskPlan::Kind::None && engine::planProblem(pl).isEmpty() && !pl.path.isEmpty()) {
            files << pl.path;
            where = pl.path;
        }
        TorrentBackend *be = ctx.torrents;
        const bool inSession = be && !p.torrentId.isEmpty() && be->torrents().contains(p.torrentId) && !findByTorrent(p.torrentId);
        if (inSession) {   // its row is gone: the torrent leaves the session (libtorrent writes until then: stamped after)
            removingTorrents.insert(p.torrentId);
            be->removeTorrent(p.torrentId, false);
        }
        const int before = int(withheld.size());
        if (!pl.finished && !byId.contains(p.id) && (p.torrentId.isEmpty() || !findByTorrent(p.torrentId)))
            withhold(p.id, p.torrentId, files, !inSession, true);
        qCWarning(lcEngine) << "not finishing the delete of" << p.id << userText(p.name)
                            << "of the last session: it was to move the files to the trash, which OctoMX no longer uses; they stay in"
                            << userText(where) << "," << (int(withheld.size()) - before) << "of its" << files.size()
                            << "files withheld (not shared)";
        if (where.isEmpty() || !QFileInfo::exists(where)) return;   // nothing of it there: nothing to tell
        const QString text = pl.finished
            ? MX_TR("An earlier version was to move them to the Recycle Bin or trash, which OctoMX no longer uses. Delete them "
                    "yourself if you do not need them.")
            : MX_TR("An earlier version was to move them to the Recycle Bin or trash, which OctoMX no longer uses. OctoMX does "
                    "not share them. Delete them yourself if you do not need them.");
        const QString id = p.id, name = p.name;
        QTimer::singleShot(0, q, [this, id, name, where, text] {
            if (!stopped) emit q->downloadFilesLeft(id, name, {where}, text);
        });
    }
    // at the start: the deletes the last session did not finish are done now (quietly: nobody waits for them)
    // [del-611] deletes of the last session whose folder is not there: they wait (written down, their paths hidden from
    // the library) while it is told off the main thread whether the folder was deleted (the entry ends, OctoMX deleted
    // nothing) or its drive is away (it stays for a later start, within its 7 days)
    void dropWaiting(const PendingDelete &p)
    {
        for (int j = int(waiting.size()) - 1; j >= 0; --j)
            if (sameDelete(waiting.at(j), p)) waiting.removeAt(j);
    }
    void keepWaiting(const PendingDelete &p)
    {
        bool known = false;
        for (const PendingDelete &w : std::as_const(waiting)) known = known || sameDelete(w, p);
        if (!known) {
            PendingDelete w = p;
            w.tries = 0;
            w.quiet = true;
            waiting << w;
        }
        saveDeletes();
    }
    // [del-611] files of a delete of an earlier session that cannot be told from other files at their place (their stamp
    // has no identity that proves it, or their drive has none): never deleted. What may be incomplete stays hidden from
    // the library, and the user is told where they are, once
    void keepUnproven(const PendingDelete &p, const QStringList &paths)
    {
        if (paths.isEmpty()) return;
        const int before = int(withheld.size());
        if (!p.plan.finished && !takenAgain(p.id, p.torrentId, p.plan.save)) withhold(p.id, p.torrentId, paths, true, true);
        QString where = QDir::cleanPath(QFileInfo(paths.first()).absolutePath());
        for (const QString &x : paths)
            while (!where.isEmpty() && engine::pathKey(QFileInfo(x).absolutePath()) != engine::pathKey(where)
                   && !engine::pathKey(x).startsWith(engine::pathKey(where) + QLatin1Char('/'))) {
                const QString up = QFileInfo(where).absolutePath();
                where = up == where ? QString() : up;
            }
        qCWarning(lcEngine) << "not deleting" << paths.size() << "files of" << p.id << userText(p.name)
                            << "of the last session: they cannot be told from other files at their place now; they stay in"
                            << userText(where) << "," << (int(withheld.size()) - before) << "withheld (not shared)";
        if (where.isEmpty()) return;
        const QString text = p.plan.finished
            ? MX_TR("They were to be deleted after OctoMX was closed, but it is not certain any more that they are the same "
                    "files. Delete them yourself if you do not need them.")
            : MX_TR("They were to be deleted after OctoMX was closed, but it is not certain any more that they are the same "
                    "files. OctoMX does not share them. Delete them yourself if you do not need them.");
        const QString id = p.id, name = p.name;
        QTimer::singleShot(0, q, [this, id, name, where, text] {
            if (!stopped) emit q->downloadFilesLeft(id, name, {where}, text);
        });
    }
    void waitOrEnd(const QList<PendingDelete> &missing)
    {
        if (missing.isEmpty()) return;
        QStringList folders, drives;
        for (const PendingDelete &p : missing) {
            keepWaiting(p);
            folders << (p.plan.kind == engine::DiskPlan::Kind::Torrent ? p.plan.save : QFileInfo(p.plan.path).absolutePath());
            drives << p.drive;
        }
        auto *w = new QFutureWatcher<QList<int>>(q);
        QObject::connect(w, &QFutureWatcherBase::finished, q, [this, w, missing] {
            const QList<int> fates = w->result();
            w->deleteLater();
            if (stopped) return;
            bool any = false;
            for (int i = 0; i < missing.size(); ++i) {
                const PendingDelete &p = missing.at(i);
                if (FileFate(fates.value(i)) != FileFate::Deleted) {   // away (or back by now): the next start
                    qCInfo(lcEngine) << "the delete of" << p.id << userText(p.name) << "of the last session waits: its folder and its drive are not there";
                    continue;
                }
                for (int j = int(waiting.size()) - 1; j >= 0; --j)
                    if (sameDelete(waiting.at(j), p)) {
                        waiting.removeAt(j);
                        any = true;
                    }
                qCInfo(lcEngine) << "the delete of" << p.id << userText(p.name) << "of the last session ends: its folder is gone";
            }
            if (any) saveDeletes();
        });
        const QString home = ctx.profileDir;
        w->setFuture(QtConcurrent::run([folders, drives, home] {
            QList<int> out;
            for (int i = 0; i < folders.size(); ++i) {
                const QString &f = folders.at(i), &drive = drives.at(i);
                // [del-611] the drive noted with it decides (a folder at the top of a drive that is away: its mount point
                // is there, empty); 6.10 noted none: only what is certain (it hides its paths)
                if (QFileInfo::exists(f)) out << int(FileFate::Same);
                else out << int(drive.isEmpty() ? engine::fateWithoutNote(f, home, true) : fileFate(f, -1, 0, drive));
            }
            return out;
        }));
    }
    void resumeDeletes()
    {
        QFile f(deletesFile());
        if (deletesFile().isEmpty() || !f.open(QIODevice::ReadOnly)) return;
        const QVariantMap doc = QJsonDocument::fromJson(f.readAll()).toVariant().toMap();
        const QVariantList l = doc.value(QStringLiteral("deletes")).toList();
        f.close();
        for (const QVariant &v : l)   // [seed-611] their torrents leave (reconcileTorrents), also where a delete is not carried out
            lastDeletes.insert(v.toMap().value(QStringLiteral("torrent")).toString());
        lastDeletes.remove(QString());
        // [del-611] written by a newer OctoMX (rules this one does not know): nothing is carried out and the file stays as it
        // is; what its entries name that may be incomplete is not shared. [own2-612] 3: a plan with files only a proof may
        // take (DiskPlan::unproven, saveDeletes): this one's; 2: 6.11's and this one's without them
        if (doc.value(QStringLiteral("v")).toInt() > 3) {
            deletesOfNewer = true;
            int n = 0;
            for (const QVariant &v : l) {
                const QVariantMap m = v.toMap();
                const engine::DiskPlan pl = engine::DiskPlan::fromVariant(m.value(QStringLiteral("plan")).toMap());
                if (pl.finished || !engine::planProblem(pl).isEmpty()) continue;
                QStringList files = m.value(QStringLiteral("paths")).toStringList();
                if (pl.kind == engine::DiskPlan::Kind::Torrent) {
                    const QDir dir(pl.save);
                    const QSet<QString> pre(pl.preexisting.cbegin(), pl.preexisting.cend());
                    for (const QString &rel : pl.files)
                        if (!pre.contains(rel)) files << QDir::cleanPath(dir.absoluteFilePath(rel));
                } else if (!pl.path.isEmpty()) {
                    files << pl.path;
                }
                files.removeDuplicates();
                const QString id = m.value(QStringLiteral("id")).toString();
                if (id.isEmpty() || files.isEmpty()) continue;
                withhold(id, m.value(QStringLiteral("torrent")).toString(), files, true, true);
                ++n;
            }
            qCWarning(lcEngine) << "the unfinished deletes of the last session were written by a newer OctoMX (version"
                                << doc.value(QStringLiteral("v")).toInt() << "): none is carried out, the file stays as it is;"
                                << n << "of" << l.size() << "entries have files that are not shared";
            return;
        }
        QList<PendingDelete> todo, folderMissing;
        const qint64 now = nowMs();
        const QString machine = machineId();
        for (const QVariant &v : l) {
            const QVariantMap m = v.toMap();
            PendingDelete p;
            p.id = m.value(QStringLiteral("id")).toString();
            p.name = m.value(QStringLiteral("name")).toString();
            p.torrentId = m.value(QStringLiteral("torrent")).toString();
            p.direct = m.value(QStringLiteral("direct")).toBool();   // [del-611] false: 6.10, the trash was promised
            p.planned = true;
            p.plan = engine::DiskPlan::fromVariant(m.value(QStringLiteral("plan")).toMap());
            p.quiet = true;
            // [del2] only on this computer, within 7 days, every path below its folder; files only as they were then
            p.at = m.value(QStringLiteral("at")).toLongLong();
            p.bornBy = m.value(QStringLiteral("bornBy"), p.at).toLongLong();   // [own2-612] (6.11 and 6.12 before: its "at")
            // [own2-612] the clock now behind the session that asked (up to 60 s: resumeProblem): a file copied in while
            // OctoMX was closed is born, by this clock, before its times; birth proves nothing for this delete
            p.noBirthProof = m.value(QStringLiteral("noBirthProof")).toBool() || now < p.at || now < p.bornBy;
            p.canon = m.value(QStringLiteral("canon")).toString();
            p.drive = m.value(QStringLiteral("drive")).toString();   // [del-611] (6.10 noted none)
            p.resumed = true;
            p.listed = m.value(QStringLiteral("listed")).toBool();
            if (p.listed) {
                p.paths = m.value(QStringLiteral("paths")).toStringList();
                p.pruneDirs = m.value(QStringLiteral("prune")).toStringList();
                p.stamps = engine::stampsFromVariant(m.value(QStringLiteral("stamps")).toMap());
                // [own3-613] only folders left (also one 6.12 wrote while it waited to try them again): tried at this
                // start too, at most kFolderStarts starts
                p.dirsOnly = p.paths.isEmpty() && !p.pruneDirs.isEmpty();
                if (p.dirsOnly) {
                    p.names = m.value(QStringLiteral("names")).toStringList();
                    p.starts = m.value(QStringLiteral("starts")).toInt() + 1;
                }
            }
            bool missing = false;
            QString bad = resumeProblem(m, p, now, machine, &missing);
            // [del-611] its folder is not there (the canon cannot match): deleted, or on a drive that is away (#47). Told
            // apart off the main thread; it waits meanwhile and stays written down
            if (missing) {
                p.notAfter = p.at + engine::kWriteAllowanceMs;
                folderMissing << p;
                continue;
            }
            if (p.dirsOnly && bad.isEmpty() && p.starts > kFolderStarts)
                bad = QStringLiteral("still held after %1 starts").arg(kFolderStarts);
            if (!bad.isEmpty() && p.dirsOnly) {   // [own3-613]
                qCInfo(lcEngine) << p.pruneDirs.size() << "empty folders of the delete of" << p.id << userText(p.name)
                                 << "stay, not tried again:" << userText(bad) << "; first" << userText(p.pruneDirs.first());
                continue;
            }
            if (!bad.isEmpty()) {
                qCWarning(lcEngine) << "dropped the unfinished delete of" << p.id << userText(p.name) << "of the last session, nothing deleted:" << userText(bad);
                continue;
            }
            if (!p.direct) {   // [del-611] 6.10 promised the trash: not carried out
                keepTrashPromise(p);
                continue;
            }
            const qint64 stored = m.value(QStringLiteral("notAfter")).toLongLong();
            p.notAfter = p.at + engine::kWriteAllowanceMs;
            if (stored > 0) p.notAfter = qMin(p.notAfter, stored);
            bool twice = false;   // a second look and its first delete: one is enough now
            for (const PendingDelete &t : std::as_const(todo)) twice = twice || t.id == p.id;
            if (!twice) todo << p;
        }
        waitOrEnd(folderMissing);   // [del-611]
        TorrentBackend *be = ctx.torrents;
        for (const PendingDelete &p : std::as_const(todo)) {
            if (takenAgain(p.id, p.torrentId, p.plan.save)) {   // [del-611] into the same folder only
                qCInfo(lcEngine) << "not finishing the delete of" << p.id << "of the last session: it is downloading again";
                continue;
            }
            qCInfo(lcEngine) << (p.dirsOnly ? "trying again the empty folders of the delete of" : "finishing the delete of") << p.id
                             << userText(p.name) << "of the last session";
            if (!p.dirsOnly && be && !p.torrentId.isEmpty() && be->torrents().contains(p.torrentId)) {   // [own3-613] (not for folders)
                removingTorrents.insert(p.torrentId);
                be->wantLeftWord(p.torrentId);   // [own2-612]
                be->removeTorrent(p.torrentId, false);
                pendingDeletes << p;
                QTimer::singleShot(tune.removeFallbackMs, q, [this, id = p.id] { flushPendingDelete(id, QString()); });
            } else {
                submitDelete(p);
            }
        }
        saveDeletes();
    }

    QString keptFile() const
    {
        return ctx.profileDir.isEmpty() ? QString() : QDir(ctx.profileDir).filePath(QStringLiteral("kept-downloads.json"));
    }
    void loadKept()
    {
        kept.clear();
        QFile f(keptFile());
        if (keptFile().isEmpty() || !f.open(QIODevice::ReadOnly)) return;
        const QVariantMap root = QJsonDocument::fromJson(f.readAll()).toVariant().toMap();
        for (const QVariant &v : root.value(QStringLiteral("kept")).toList()) {
            const QVariantMap m = v.toMap();
            KeptDownload k;
            k.rec = recordFromVariant(m.value(QStringLiteral("record")).toMap());
            k.paths = m.value(QStringLiteral("paths")).toStringList();
            k.held = m.value(QStringLiteral("held")).toLongLong();
            k.keptAt = QDateTime::fromString(m.value(QStringLiteral("keptAt")).toString(), Qt::ISODate);
            k.root = m.value(QStringLiteral("root")).toString();   // [del-611]
            k.awaySince = m.value(QStringLiteral("awaySince")).toLongLong();
            if (!k.rec.id.isEmpty() && !k.paths.isEmpty()) kept << k;
        }
        pruneKept();
    }
    void saveKept()
    {
        if (keptFile().isEmpty()) return;
        if (kept.isEmpty()) {
            QFile::remove(keptFile());
            return;
        }
        QVariantList l;
        for (const KeptDownload &k : std::as_const(kept)) {
            QVariantMap m{{QStringLiteral("record"), recordToVariant(k.rec)}, {QStringLiteral("paths"), k.paths},
                          {QStringLiteral("held"), k.held}, {QStringLiteral("keptAt"), k.keptAt.toString(Qt::ISODate)}};
            if (!k.root.isEmpty()) m.insert(QStringLiteral("root"), k.root);   // [del-611]
            if (k.awaySince > 0) m.insert(QStringLiteral("awaySince"), k.awaySince);
            l << m;
        }
        QSaveFile f(keptFile());
        if (f.open(QIODevice::WriteOnly)) {
            f.write(QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("kept"), l}}).toJson(QJsonDocument::Indented));
            if (!f.commit()) qCWarning(lcEngine) << "cannot write" << userText(keptFile());
        }
    }
    // kept data that is gone from the disk (deleted by the user, resumed elsewhere) is forgotten. [del-611] Only where that
    // is certain here (its folder is there without it); data whose folder is not there either may be on a drive that is
    // away (#47): sweepRecords() tells the two apart off the main thread
    void pruneKept()
    {
        bool changedAny = false;
        for (int i = int(kept.size()) - 1; i >= 0; --i) {
            bool any = false, folderThere = false;
            for (const QString &p : std::as_const(kept.at(i).paths)) {
                any = any || pathOnDisk(p);
                folderThere = folderThere || QFileInfo::exists(QFileInfo(p).absolutePath());
            }
            if (!any && folderThere) {
                qCInfo(lcEngine) << "kept partial download" << kept.at(i).rec.id << userText(kept.at(i).rec.name) << "is gone from the disk";
                kept.removeAt(i);
                changedAny = true;
            }
        }
        while (kept.size() > 500) { kept.removeFirst(); changedAny = true; }
        if (changedAny) saveKept();
    }
    // [bundle-1] the download of the list whose torrent the request asks for (all of it, some files of it, or one file of
    // it through a source "inside" it: SearchMerger::relinkAll), if that download can want more: *want = the files
    // asked for (empty = all), *srcs = the request's sources for that download (a file's sources mapped onto that file)
    // [mine-612] a .torrent of this computer (from the window: a drop, Add Link, Open, the command line, a double-click;
    // a file: URL is a path by then, resolveDownloadRequest) comes without the torrent's hash: the row of the same
    // torrent is found by the ids the backend reads from the file (it is widened or here already, as for a magnet link)
    // instead of a second row of that torrent. Only to find that row: a new row is made from the request as before (its
    // hash comes when its torrent is added; a .torrent gone before that is an error, no magnet link without trackers)
    // The file is read each time (at most 10 MB, parsed in milliseconds): no cache. [mine-613] A cache by path, size and
    // time sent the request for another torrent written at the same path with the same size and time (a copy that keeps
    // the time) to the row of the first one (tst_engine_exist rev2StaleIdCache)
    QList<QByteArray> torrentIdsOfFile(const DownloadRequest &req) const
    {
        if (!ctx.torrents || req.hashes.btih.size() == 20 || !req.uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive)) return {};
        const QFileInfo fi(req.uri);
        if (!fi.isFile()) return {};   // a link of the web: its id is known once it is fetched
        QString v1;
        const QString best = ctx.torrents->torrentIdOfFile(fi.absoluteFilePath(), &v1);
        QList<QByteArray> ids;
        for (const QString &h : {best, v1})
            if (h.size() == 40) ids << QByteArray::fromHex(h.toLatin1());
        return ids;
    }
    Download *fileTorrentDownload(const DownloadRequest &req, QList<int> *want, QList<SearchSource> *srcs) const
    {
        for (const QByteArray &id : torrentIdsOfFile(req)) {
            DownloadRequest m = req;
            m.hashes.btih = id;
            if (Download *x = torrentDownloadFor(m, want, srcs)) return x;
        }
        return nullptr;
    }
    Download *torrentDownloadFor(const DownloadRequest &req, QList<int> *want, QList<SearchSource> *srcs) const
    {
        TorrentBackend *be = ctx.torrents;
        if (!be) return nullptr;
        struct Ask { QByteArray btih; QList<int> files; };
        QList<Ask> asks;
        const bool torrentRequest = req.hashes.btih.size() == 20;
        if (torrentRequest) {
            asks << Ask{req.hashes.btih, req.hashes.btFileIndex >= 0 ? QList<int>{req.hashes.btFileIndex} : req.wantedFiles};
        } else {
            for (const SearchSource &s : req.sources) {
                if (s.net != Net::BitTorrent || !s.extra.contains(QStringLiteral("innerOf"))) continue;
                const FileHashes inner = FileHashes::fromVariant(s.extra.value(QStringLiteral("hashes")).toMap());
                const int idx = s.extra.value(QStringLiteral("btFileIndex"), inner.btFileIndex).toInt();
                if (inner.btih.size() == 20 && idx >= 0) asks << Ask{inner.btih, {idx}};
            }
        }
        for (const Ask &a : std::as_const(asks)) {
            const QString tid = QString::fromLatin1(a.btih.toHex());
            for (Download *x : list) {
                if (x->torrentId() != tid || !x->canWiden()) continue;
                *want = a.files;
                srcs->clear();
                if (torrentRequest) {
                    *srcs = req.sources;
                    return x;
                }
                // one file of the torrent, found on other networks: those sources serve that file (its pieces check them)
                const TorrentSnapshot sn = be->snapshot(tid);
                const int idx = a.files.first();
                if (idx >= sn.files.size()) return nullptr;
                const TorrentFile &f = sn.files.at(idx);
                for (SearchSource s : req.sources) {
                    if (s.net == Net::BitTorrent || s.extra.contains(QStringLiteral("innerOf"))) continue;
                    s.extra.insert(QStringLiteral("candidate"), true);
                    if (!s.extra.contains(QStringLiteral("hashes")) && !req.hashes.isEmpty()) s.extra.insert(QStringLiteral("hashes"), req.hashes.toVariant());
                    s.extra.insert(QStringLiteral("bundlePath"), QDir::fromNativeSeparators(f.path));
                    s.extra.insert(QStringLiteral("size"), f.size);
                    *srcs << s;
                }
                return x;
            }
        }
        return nullptr;
    }
    int keptForRequest(const DownloadRequest &req) const
    {
        const QString uri = req.uri.trimmed();
        for (int i = 0; i < kept.size(); ++i) {
            const DownloadRecord &r = kept.at(i).rec;
            if (!req.hashes.isEmpty() && r.hashes.matches(req.hashes)) return i;
            if (req.hashes.isEmpty() && !uri.isEmpty() && r.uri.trimmed() == uri) return i;
        }
        // the rule of the "matches incomplete local file" mark (RealCore::flagHit): same name and size
        if (req.size >= 1024 * 1024 && !req.name.isEmpty()) {
            const QString norm = SearchMerger::normalizedName(req.name);
            for (int i = 0; i < kept.size(); ++i) {
                const DownloadRecord &r = kept.at(i).rec;
                if (r.size == req.size && !r.hashes.conflicts(req.hashes) && SearchMerger::normalizedName(r.name) == norm) return i;
            }
        }
        return -1;
    }
    int keptForPath(const QString &path) const
    {
        const QString p = samePath(path);
        for (int i = 0; i < kept.size(); ++i)
            for (const QString &k : kept.at(i).paths)
                if (samePath(k) == p) return i;
        return -1;
    }
    bool keptPart(const QString &path) const override { return keptForPath(path) >= 0; }   // [slsk-1]
    bool partInList(const QString &path, const engine::Download *except) const override   // [slsk-1]
    {
        const QString p = samePath(path);
        for (const Download *x : list) if (x != except && samePath(x->partPath()) == p) return true;
        return false;
    }
    // [slsk-1] After a power cut a download that was removed with its data kept can be in the list as well, from an
    // older record. One file, one owner: the one in the list, with what is known about the file best.
    void joinKept(DownloadRecord &r)
    {
        for (int i = int(kept.size()) - 1; i >= 0; --i) {
            const KeptDownload &k = kept.at(i);
            if (k.rec.id != r.id || k.paths.isEmpty() || TransferState(r.state) == TransferState::Completed) continue;
            QString part;
            const qint64 held = engine::Download::heldInState(r.engineState, &part);
            if (part.isEmpty()) part = QDir(incompleteDir()).filePath(r.id + QStringLiteral(".part"));
            const bool same = samePath(part) == samePath(k.paths.first());
            if (!same && held > 0 && pathOnDisk(part)) continue;   // two files: the kept one stays a kept one
            if (engine::Download::heldInState(k.rec.engineState, nullptr) >= held || !same) r.engineState = k.rec.engineState;
            qCInfo(lcEngine) << "kept partial download" << r.id << "is in the list again: joined";
            kept.removeAt(i);
            saveKept();
        }
    }
    // the kept download comes back to the list and continues from its data
    Download *resurrect(int i, const DownloadRequest *req)
    {
        KeptDownload k = kept.takeAt(i);
        saveKept();
        DownloadRecord r = k.rec;
        if (byId.contains(r.id)) r.id = newDownloadId();
        const bool paused = (req && req->startPaused) || (ctx.settings && ctx.settings->b(keys::transfers::StartPaused));
        r.state = int(paused ? TransferState::Paused : TransferState::Queued);
        r.statusText = transferStateTyped(TransferState(r.state));
        r.errorText.clear();
        r.sortOrder = list.isEmpty() ? 0 : list.last()->record().sortOrder + 1;
        Download *x = adopt(r);
        x->restoreState(r.engineState);
        if (x->isPausedByUser() && !paused) x->setUserPaused(false);
        if (req) {
            x->persist(true);   // [slsk-1] its row first: the sources are stored with it
            x->mergeRequest(*req);
            x->addSources(req->sources, nullptr, true);
        }
        x->persist(true);
        qCInfo(lcEngine) << "resumed kept download" << r.id << userText(r.name) << "from" << userText(k.paths) << "with" << k.held << "bytes";
        emit q->transferAdded(x->info());
        rebalance();
        return x;
    }
    // keepIfFinished: the mode is for partial data only (cancel(): a finished file always stays)
    void removeDownload(Download *d, FileRemoval mode, bool keepIfFinished = false)
    {
        // [str-1] a stream's cache never goes to the trash and is never kept: the stream service deletes it
        if (d->streamRestricts()) {
            q->dropStream(d->id());
            return;
        }
        // [iss-12] a rename of its torrent runs: removed when it ended (its files are then all under one name)
        if (d->isRenaming()) {
            qCInfo(lcEngine) << d->id() << "removed while a rename of it runs: removed when the rename ends";
            QPointer<Download> guard(d);
            d->afterRename([this, guard, mode, keepIfFinished] {
                if (guard && byId.value(guard->id()) == guard.data()) removeDownload(guard, mode, keepIfFinished);
            });
            d->noteRemovalAfterRename(mode, keepIfFinished);   // written down: a quit before the rename ends does not lose it
            return;
        }
        // [net-611] a move of its torrent's files runs (or a cut one waits to be taken up): removed when it has ended, with
        // its files where they are then (a delete takes them there, a kept row notes them there, its incomplete files are
        // withheld there). Written down: a stop before the end removes it at the next start, once the move is settled
        d->takeCutMove();
        if (d->torrentMoveRunning()) {
            if (!d->removalWaitsForMove()) {
                qCInfo(lcEngine) << d->id() << "removed while its files are being moved: removed when the move has ended";
                QPointer<Download> guard(d);
                d->afterTorrentMove([this, guard, mode, keepIfFinished] {
                    if (guard && byId.value(guard->id()) == guard.data()) removeDownload(guard, mode, keepIfFinished);
                });
                d->noteRemovalAfterRename(mode, keepIfFinished);
            }
            return;
        }
        // [api-2] a download that is finishing: one of two clean outcomes (see DownloadEngine::removeDownload)
        switch (d->finishing()) {
        case Download::Finishing::FinalCheck:
            d->cancelFinalCheck(DownloadEngine::kRemoveCheckWaitMs);
            break;
        case Download::Finishing::Moving:
            if (!d->removalPending()) {
                qCInfo(lcEngine) << d->id() << "removed during its move to the target folder: removed when the move ends";
                QPointer<Download> guard(d);
                d->removeAfterMove([this, guard, mode, keepIfFinished] {
                    if (!guard || byId.value(guard->id()) != guard.data()) return;
                    removeNow(guard, keepIfFinished && guard->isFinished() ? FileRemoval::Keep : mode);
                }, mode, keepIfFinished);
            }
            return;
        case Download::Finishing::RetryWait:
            d->stopFinishing();
            break;
        case Download::Finishing::None:
            break;
        }
        removeNow(d, mode);
    }
    void removeNow(Download *d, FileRemoval mode)
    {
        // [del-611] the trash is gone: a removal 6.10 left waiting for a move (the record's removeMode) that promised it
        // keeps the files (what is incomplete stays withheld); nothing goes for good that the user was told would go to
        // the trash
        if (mode == FileRemoval::Trash || mode == FileRemoval::TrashOrDelete) {
            qCWarning(lcEngine) << d->id() << userText(d->record().name)
                                << ": its removal asked for the trash, which OctoMX no longer uses: removed with its files kept";
            mode = FileRemoval::Keep;
        }
        d->clearPendingRemoval();   // [api-2] done now: a kept record must not carry it into a later session
        const QString id = d->id();
        const QString name = d->record().name;
        const bool finished = d->isFinished();
        const bool keep = mode == FileRemoval::Keep;
        // [del-1] a delete looks at the disk when the files are free, on the disposer's thread: here only what stays
        const engine::DiskPlan plan = d->diskPlan(!keep);   // [own2-612] a delete: with what proves its files
        const DownloadDiskInfo di = engine::listDisk(plan, nullptr, keep ? engine::ListMode::Dispose : engine::ListMode::KeptOnly);
        const QString torrentId = d->torrentId();
        TorrentBackend *be = ctx.torrents;
        const bool inBackend = be && !torrentId.isEmpty() && be->torrents().contains(torrentId);
        // [hot-603b] before its torrent leaves the backend. [del-611] also with a delete (what it cannot take stays
        // withheld), and stamped only when the torrent has left the session (its last writes change the files);
        // withheld once the row is out of the list (a download of the torrent in the list owns its files)
        const QStringList incomplete = d->incompleteTorrentFiles();
        const QHash<QString, engine::FileGaps> gaps = d->incompleteTorrentGaps();   // [net-611] for the samples of their content
        if (keep) noteOrigin(d);   // [after-files] Other Files Of This Torrent... in Shared Files after this
        // [seed-611] "Remove from the list" of a finished torrent whose files are shared on BitTorrent (every complete
        // file of it, until step 4): the torrent goes on without its row, seeding its original torrent; the backend
        // decides (no: it leaves with its row, as before). A delete, an unfinished torrent (D3): as before
        // never below the stream cache (<incomplete>/Streams, which its clean-up empties): the plugin does not know that
        // folder, the engine says no before it asks (a second fence beside del-611's)
        const bool inStreams = [&] {
            if (!inBackend) return false;
            const QString sp = be->snapshot(torrentId).savePath;
            const QString streams = QDir::cleanPath(q->streamCacheRoot());
            return !sp.isEmpty() && !streams.isEmpty() && (QDir::cleanPath(sp) + QLatin1Char('/')).startsWith(streams + QLatin1Char('/'));
        }();
        const bool rowless = keep && finished && inBackend && !inStreams && be->keepWithoutRow(torrentId);
        const bool waitTorrent = !keep && inBackend;
        if (inBackend && !rowless) removingTorrents.insert(torrentId);
        if (waitTorrent) be->wantLeftWord(torrentId);   // [own2-612] before stopForRemoval takes it out
        if (keep && finished && inBackend && !rowless) leftParts.insert(torrentId, be->snapshot(torrentId).savePath);   // [seed-611]
        d->stopForRemoval(keep, rowless);
        if (rowless)
            qCInfo(lcEngine) << "removed" << id << userText(name) << "from the list: its torrent" << torrentId.left(8)
                             << "goes on seeding without its row";
        if (keep && !finished && !di.paths.isEmpty()) {
            KeptDownload k;
            k.rec = d->record();
            k.rec.engineState = d->saveState();
            k.paths = di.paths;
            // [del-611] what it received (di.bytes is what the files take on the disk)
            qint64 held = 0;
            if (plan.kind == engine::DiskPlan::Kind::Torrent)
                for (qint64 b : plan.done) held += qMax<qint64>(0, b);
            else
                held = qMin(QFileInfo(plan.path).size(), qMax(plan.recDone, plan.held));
            k.held = held;
            k.keptAt = QDateTime::currentDateTime();
            for (int i = int(kept.size()) - 1; i >= 0; --i)
                if (kept.at(i).rec.id == k.rec.id) kept.removeAt(i);
            kept << k;
            saveKept();
            qCInfo(lcEngine) << "removed" << id << userText(name) << "from the list, kept its partial data:" << userText(di.paths);
        }
        list.removeAll(d);
        byId.remove(id);
        withhold(id, torrentId, incomplete, !inBackend || rowless, keep, gaps);   // [del-611] [seed-611] a finished torrent writes none of them
        dirty.remove(id);
        lastEmit.remove(id);
        lastSig.remove(id);
        if (daoPtr) daoPtr->remove(id);
        // [api-2] the marker of a move to the target folder belongs to the record that just went (a
        // finished download's marker stays until the next start otherwise; a failed move's is stale)
        if (torrentId.isEmpty()) QFile::remove(engine::PartStore::moveMarkerPath(d->partPath()));
        for (int i = int(follows.size()) - 1; i >= 0; --i)
            if (follows.at(i).downloadId == id) follows.removeAt(i);
        d->deleteLater();
        emit q->downloadRemoved(id, finished, keep ? di.paths + di.kept : di.kept, finished ? QString() : di.inPlaceFile);   // [api-2]
        emit q->transferRemoved(id, false);
        if (!keep) {   // before updatePartials(): what it may remove stays hidden from the library until it is gone
            PendingDelete p;
            p.id = id;
            p.name = name;
            p.torrentId = torrentId;
            p.direct = true;   // [api-2] [del-611] for good
            p.planned = true;
            p.plan = plan;
            p.at = nowMs();   // [del2]
            p.canon = canonOf(plan);
            p.drive = driveOf(plan);   // [del-611]
            if (waitTorrent) {
                // libtorrent closes the files when the torrent has left the session (torrentRemoved)
                pendingDeletes << p;
                QTimer::singleShot(tune.removeFallbackMs, q, [this, id] { flushPendingDelete(id, QString()); });
                saveDeletes();
            } else {
                runDelete(p);
            }
        }
        updatePartials();
        requestRebalance();
    }
    void flushPendingDelete(const QString &id, const QString &torrentId, const TorrentBackend::FileOrigins *word = nullptr)
    {
        for (int i = 0; i < pendingDeletes.size(); ++i) {
            const PendingDelete &p = pendingDeletes.at(i);
            if ((!id.isEmpty() && p.id == id) || (!torrentId.isEmpty() && p.torrentId == torrentId)) {
                PendingDelete x = pendingDeletes.takeAt(i);
                x.at = nowMs();   // [del2] its files were written until now at most
                if (word && word->known && x.planned) {   // [own2-612]
                    const int unproven = int(x.plan.unproven.size());
                    const int n = engine::applyLeftWord(x.plan, word->written, word->origins, word->savePath);
                    if (n > 0)
                        qCInfo(lcEngine) << x.id << "the backend's word as its torrent left: libtorrent wrote into" << n << "of the"
                                         << unproven << "files nothing proved at the click";
                    else if (n < 0)
                        qCWarning(lcEngine) << x.id << "the backend's word as its torrent left is of another folder" << userText(word->savePath)
                                            << "than its delete" << userText(x.plan.save) << ": not used";
                }
                // [del-1] the fallback timer came first: what is there goes now, and the files are looked at once more
                // when the torrent has left the session (libtorrent may still make a file until then)
                if (!id.isEmpty() && x.planned && !x.restart && !x.torrentId.isEmpty() && removingTorrents.contains(x.torrentId)) {
                    qCWarning(lcEngine) << x.id << "its torrent has not left the session in" << tune.removeFallbackMs
                                        << "ms: its files go now and are looked at once more when it has";
                    PendingDelete again = x;
                    again.quiet = again.again = true;
                    lookAgain.insert(x.torrentId, again);
                    x.whileWritten = true;   // [del2]
                }
                runSoon(x);
                return;
            }
        }
    }
    void torrentGone(const QString &id)
    {
        torrentLeft(id);   // [ui-l]
        // [ui-j] a torrent we removed with its download: its files may go now; a download
        // that took the same torrent again meanwhile adds it anew
        if (removingTorrents.remove(id)) {
            if (const QString save = leftParts.take(id); !save.isEmpty() && ctx.torrents && !findByTorrent(id) && !findByPromote(id))
                ctx.torrents->removeLeftPartFiles({save}, {id});   // [seed-611]
            stampWithheld(id);   // [del-611] before its delete looks at the files
            // [own2-612] what libtorrent wrote until it left (asked for at the delete: wantLeftWord); else nothing known
            const TorrentBackend::FileOrigins word = ctx.torrents ? ctx.torrents->leftWord(id) : TorrentBackend::FileOrigins();
            flushPendingDelete(QString(), id, &word);
            if (lookAgain.contains(id)) {   // [del-1] the fallback came first: once more
                // [del2] only what was not modified after the torrent left the session (and the allowance)
                PendingDelete again = lookAgain.take(id);
                if (word.known && again.planned) engine::applyLeftWord(again.plan, word.written, word.origins, word.savePath);   // [own2-612]
                again.at = nowMs();
                again.notAfter = again.at + engine::kWriteAllowanceMs;
                runSoon(again);
            }
            if (Download *d = findByTorrent(id)) d->torrentReAdd();
            return;
        }
        if (Download *d = findByTorrent(id); d && !d->isFinished()) d->onTorrentRemoved();
    }
    // [seed-611] step 2. At the start, once the rows, the kept downloads, the withheld files and the deletes of the last
    // session are known (after resumeDeletes()): every torrent of the backend is
    // - a row's torrent (claimed by a row): it has no note; one that has (a crash between the note and the row's removal
    //   from the database, or a row put back) loses it, the row wins (takeRowBack);
    // - a library seed, or a stream's (the stream service ends those): not ours here;
    // - one a removal or a delete of the last session was taking out (removingTorrents, a delete of the deletes file,
    //   carried out or not, a kept download's or a withheld file's): it leaves, its files stay (a delete runs as before);
    // - one that goes on without its row (TorrentSnapshot::noRow: its note in the backend): left as it is;
    // - none of these: a torrent that lost its row (a crash between the database and the note, a notes file that is
    //   gone, cut, damaged, unreadable or of a later version): its row comes back. Nothing runs that nobody sees
    void reconcileTorrents()
    {
        TorrentBackend *be = ctx.torrents;
        if (!be) return;
        const QString streams = QDir::cleanPath(q->streamCacheRoot()) + QLatin1Char('/');
        QSet<QString> leaving;
        for (const KeptDownload &k : std::as_const(kept)) {
            if (k.rec.hashes.btih.size() == 20) leaving.insert(QString::fromLatin1(k.rec.hashes.btih.toHex()));
            const QString t = QCborValue::fromCbor(k.rec.engineState).toVariant().toMap().value(QStringLiteral("torrentId")).toString();
            if (!t.isEmpty()) leaving.insert(t);
        }
        for (const PendingDelete &p : std::as_const(pendingDeletes)) leaving.insert(p.torrentId);
        leaving += lastDeletes;
        leaving += withheldTorrents;
        leaving.remove(QString());
        QSet<QString> claimedIds;   // once: a start with thousands of rows and torrents
        for (const Download *x : std::as_const(list))
            for (const QString &t : x->claimedTorrents()) claimedIds.insert(t);
        int back = 0, taken = 0, left = 0;
        for (const QString &id : be->torrents()) {
            if (removingTorrents.contains(id) || lookAgain.contains(id)) continue;
            const TorrentSnapshot sn = be->snapshot(id);
            if (sn.id.isEmpty() || !sn.seededPath.isEmpty()) continue;
            if (!sn.savePath.isEmpty() && (QDir::cleanPath(sn.savePath) + QLatin1Char('/')).startsWith(streams)) continue;
            if (claimedIds.contains(id)) {
                if (sn.noRow && be->takeRowBack(id)) {
                    ++taken;
                    qCInfo(lcEngine) << "torrent" << id.left(8) << "has a row and a note that it has none: the row wins";
                }
                continue;
            }
            if (sn.noRow) continue;   // without its row on purpose (its withheld files are those of its removed row)
            if (leaving.contains(id)) {
                ++left;
                qCInfo(lcEngine) << "torrent" << id.left(8) << "was leaving with its row when OctoMX stopped: it leaves now, its files stay";
                removingTorrents.insert(id);
                be->removeTorrent(id, false);
                continue;
            }
            // a torrent of v2 only too: the plugin names every torrent by 40 hex digits (libtorrent's get_best(), for v2
            // only the hash cut to 20 bytes), as the row of such a torrent knows it (tst_engine_rowless v2OnlyTorrent)
            rowBack(sn);
            ++back;
        }
        if (back + taken + left > 0)
            qCInfo(lcEngine) << "torrents and rows:" << back << "rows came back," << taken << "notes gave way to their rows," << left << "torrents left";
    }
    // [seed-611] the row of a torrent that lost it, as a finished row of an earlier session is (or a queued one)
    void rowBack(const TorrentSnapshot &sn)
    {
        DownloadRecord r;
        r.id = newDownloadId();
        r.name = sn.name.isEmpty() ? sn.id : sn.name;
        r.hashes.btih = QByteArray::fromHex(sn.id.toLatin1());
        r.saveDir = QDir::cleanPath(sn.savePath);
        r.uri = QStringLiteral("magnet:?xt=urn:btih:%1&dn=%2").arg(sn.id, QString::fromLatin1(QUrl::toPercentEncoding(r.name)));
        QList<BundleFile> files;
        qint64 wantedBytes = 0, doneBytes = 0;
        for (int i = 0; i < sn.files.size(); ++i) {
            const TorrentFile &f = sn.files.at(i);
            const QString path = QDir::fromNativeSeparators(f.path);
            if (path.startsWith(QLatin1String(".pad/")) || path.contains(QLatin1String("/.pad/"))) continue;
            BundleFile b;
            b.index = i;
            b.path = path;
            b.size = f.size;
            b.wanted = f.priority > 0;
            files << b;
            if (b.wanted) {
                r.wantedFiles << i;
                wantedBytes += f.size;
                doneBytes += qMin(f.size, f.done);
            }
        }
        r.isBundle = files.size() > 1;
        if (r.isBundle) r.files = files;
        r.size = r.isBundle ? sn.totalSize : files.isEmpty() ? sn.totalSize : files.first().size;
        if (sn.hasMetadata)
            r.savePath = QDir(r.saveDir).filePath(files.size() == 1 ? files.first().path : sn.name);
        r.added = sn.added.isValid() ? sn.added : QDateTime::currentDateTime();
        r.sortOrder = list.isEmpty() ? 0 : list.last()->record().sortOrder + 1;
        if (sn.finished && sn.hasMetadata) {
            r.state = int(TransferState::Completed);
            r.done = wantedBytes;
            r.completed = QDateTime::currentDateTime();
        } else {
            r.state = int(sn.paused ? TransferState::Paused : TransferState::Queued);
            r.done = doneBytes;
        }
        r.statusText = transferStateTyped(TransferState(r.state));
        // its torrent, and a torrent "only over I2P" stays one (the row sees it through the I2P side, Download::followSession).
        // Whether its files were on the disk before its row went with the row: as there before ("own"), a delete leaves
        // them (it never removes what it cannot show was its own), and an "only" one is not stopped as one that found
        // files of elsewhere (it has run inside I2P with them already)
        QVariantMap st{{QStringLiteral("v"), 1}, {QStringLiteral("torrentId"), sn.id}};
        if (sn.i2pMode != 0) st.insert(QStringLiteral("i2p"), sn.i2pMode);
        if (sn.hasMetadata) {
            QStringList pre;
            for (const BundleFile &b : std::as_const(files)) pre << sn.files.at(b.index).path;
            const QString top = files.size() > 1 || (files.size() == 1 && files.first().path.contains(QLatin1Char('/')))
                                    ? files.first().path.section(QLatin1Char('/'), 0, 0) : QString();
            st.insert(QStringLiteral("own"), QVariantMap{{QStringLiteral("pre"), pre},
                                                         {QStringLiteral("topExisted"), !top.isEmpty() && QFileInfo::exists(QDir(r.saveDir).filePath(top))}});
        }
        r.engineState = QCborValue::fromVariant(st).toCbor();
        Download *x = adopt(r);
        x->restoreState(r.engineState);
        x->persist(true);
        qCWarning(lcEngine) << "torrent" << sn.id.left(8) << userText(r.name)
                            << "had no row (OctoMX stopped while its row was removed, or its note was lost): its row is back";
    }
    void runDelete(const PendingDelete &p)
    {
        if (stopped) return;   // [del-1] in pending-deletes.json for the next start
        if (p.restart) {   // [ver-1] the old files of a restarted torrent download: gone, then it starts
            Download *n = byId.value(p.id);
            if (!n || !n->restartPending()) return;
            submitDelete(p);   // [del-1]
            return;
        }
        // the same torrent was taken up again by a download meanwhile: its files are that download's now. [del-611] into the
        // same folder only
        if (!p.torrentId.isEmpty() && takenAgain(QString(), p.torrentId, p.plan.kind == engine::DiskPlan::Kind::None ? QString() : p.plan.save)) {
            qCWarning(lcEngine) << "not deleting the data of" << p.id << ": the torrent is downloading again";
            lookAgain.remove(p.torrentId);
            saveDeletes();
            updatePartials();
            const QStringList paths = p.planned ? p.plan.busy : p.paths;
            if (!p.quiet)
                emit q->downloadFilesDeleted(p.id, p.name, {}, {}, paths, QStringList(paths.size(), MX_TR("it is used by a download again")));
            return;
        }
        submitDelete(p);
    }
    // [del-1] EngineHost: files of a download (not a removal of it) on the same thread, after the deletes asked before
    // [after-files] with stamps (the leftovers of a finished torrent): only what is still as it was and no other download's
    void disposeFiles(const engine::DisposeJob &jobIn, std::function<void(const engine::DisposeDone &)> done) override
    {
        engine::DisposeJob job = jobIn;
        if (!job.stamps.isEmpty()) job.limits.claims = claimsBesides(job.id, false);
        disposer.submit(job, q, [done = std::move(done)](const engine::DisposeJob &, const engine::DisposeDone &d) {
            if (done) done(d);
        });
    }
    // [del-1] the look at the disk, the moves and the empty folders on the disposer's thread; the outcome here
    // [del2] a planned delete in two steps: the look (what goes, and what each file is), written down, then the files
    // that are still what they were
    void submitDelete(const PendingDelete &p)
    {
        disposing << p;
        saveDeletes();
        engine::DisposeJob job;
        job.id = p.id;
        job.name = p.name;
        job.drive = p.drive;       // [del-611] another drive at the place: nothing is deleted
        job.resumed = p.resumed;
        if (p.planned && !p.listed && p.whileWritten) {   // look and remove at once, the second look follows
            job.planned = true;
            job.plan = p.plan;
            job.limits.claims = claimsBesides(p.id);
            job.limits.notAfterMs = p.notAfter;
            job.limits.bornByMs = p.bornBy > 0 ? qMin(p.at, p.bornBy) : p.at;   // [own2-612]
            job.limits.noBirthProof = p.noBirthProof;
            disposer.submit(job, q, [this, p](const engine::DisposeJob &, const engine::DisposeDone &done) { deleteDone(p, done); });
            return;
        }
        if (p.planned && !p.listed) {
            job.planned = true;
            job.plan = p.plan;
            job.listOnly = true;
            job.limits.claims = claimsBesides(p.id);
            job.limits.notAfterMs = p.notAfter;
            job.limits.bornByMs = p.bornBy > 0 ? qMin(p.at, p.bornBy) : p.at;   // [own2-612] the torrent had left, or the last session ended
            job.limits.noBirthProof = p.noBirthProof;
            disposer.submit(job, q, [this, p](const engine::DisposeJob &, const engine::DisposeDone &done) { deleteListed(p, done); });
            return;
        }
        job.paths = p.paths;
        job.pruneDirs = p.pruneDirs;
        job.dirsOnly = p.dirsOnly;   // [own3-613]
        job.goneBefore = p.names;
        if (p.planned) {
            job.stamps = p.stamps;
            job.limits.claims = claimsBesides(p.id);
            job.save = p.plan.kind == engine::DiskPlan::Kind::Torrent ? p.plan.save : QString();
            if (p.stamps.isEmpty()) job.paths.clear();   // nothing was looked at: nothing goes
        } else {   // [del-611] a restart's own part file: only as it was, never another download's
            job.stamps = p.stamps;
            job.limits.claims = claimsBesides(p.id);
            if (p.stamps.isEmpty()) job.paths.clear();
        }
        disposer.submit(job, q, [this, p](const engine::DisposeJob &, const engine::DisposeDone &done) { deleteDone(p, done); });
    }
    void deleteListed(const PendingDelete &p, const engine::DisposeDone &done)
    {
        if (stopped) return;   // pending-deletes.json has it, not looked at: the next start looks with the time rule
        int i = 0;
        while (i < disposing.size() && !sameDelete(disposing.at(i), p)) ++i;
        if (i == disposing.size()) return;
        if (!done.refused.isEmpty() || done.stopped || done.away || done.folderGone) {
            deleteDone(p, done);
            return;
        }
        disposing.removeAt(i);
        if (!done.unproven.isEmpty()) {   // [del-611] of an earlier session, on a drive that does not tell itself from others
            keepUnproven(p, done.unproven);
            saveDeletes();
            updatePartials();
            return;
        }
        PendingDelete x = p;
        x.listed = true;
        if (x.drive.isEmpty()) x.drive = done.drive;   // [del-611]
        x.paths = done.paths;
        x.pruneDirs = done.pruneDirs;
        x.stamps = done.stamps;
        submitDelete(x);
    }
    void deleteDone(const PendingDelete &p, const engine::DisposeDone &done)
    {
        if (stopped) return;   // [del-1] shutdown() saw it end (or left it in pending-deletes.json)
        for (int i = 0; i < disposing.size(); ++i)
            if (sameDelete(disposing.at(i), p)) {
                disposing.removeAt(i);
                break;
            }
        // [del-611] the folder is not there, or on another drive than when the delete was asked for: nothing was looked at.
        // A delete of an earlier session (or given up for now) waits for a later start while the drive is away or another
        // one is in its place, and ends when the folder was deleted (#47)
        if ((done.away || done.folderGone) && (p.quiet || p.resumed)) {
            if (done.folderGone) {
                dropWaiting(p);
                qCInfo(lcEngine) << "the delete of" << p.id << userText(p.name) << "of the last session ends: its folder is gone";
                saveDeletes();
                updatePartials();
                return;
            }
            if (p.drive.isEmpty() && !done.otherDrive) {   // no drive noted: told apart by what is there
                waitOrEnd({p});
                return;
            }
            keepWaiting(p);
            qCInfo(lcEngine) << "the delete of" << p.id << userText(p.name) << "of the last session waits:"
                             << (done.otherDrive ? "another drive is at the place of its folder" : "its folder and its drive are not there");
            return;
        }
        if (!done.refused.isEmpty())   // [del2]
            qCWarning(lcEngine) << "not deleting the data of" << p.id << userText(p.name) << ": refused," << userText(done.refused);
        if (done.skipped > 0)
            qCInfo(lcEngine) << p.id << done.skipped << "paths not deleted: changed since they were looked at, or another download's";
        trash::Result r = done.result;
        if (ctx.library && !r.deleted.isEmpty()) ctx.library->forgetPaths(r.deleted);
        r.deleted = p.deletedBefore + r.deleted;
        // [del-611] a later try of this session found the drive gone or another one in its place: nothing deleted, tried
        // again (then given up for now and at the next start, as a file in use)
        if (done.away && p.planned && p.listed) {
            for (const QString &x : p.paths) {
                r.failed << x;
                r.again << x;
                r.errors << MX_TR("%1 was not deleted: its drive is not connected, or another drive is in its place")
                                .arg(QDir::toNativeSeparators(x));
            }
        }
        if (!done.unproven.isEmpty()) keepUnproven(p, done.unproven);   // [del-611]
        // [del-611] what could not go and a later try may take (a file in use: libtorrent's last handle, a virus scanner,
        // a program that reads it) is tried again after growing pauses, then at the next start; refused paths are not.
        // A folder of the download that stays only because a name it held goes when another program's handle closes
        // (Windows) is tried again quietly. [del2] whileWritten: the second look takes it (listed only)
        const bool tries = p.planned && p.listed && !done.stopped;
        if (!r.failed.isEmpty() && tries) {
            QStringList again, againErrors, failedNow = p.failedBefore, errorsNow = p.errorsBefore;
            for (int i = 0; i < r.failed.size(); ++i) {
                const bool later = r.again.contains(r.failed.at(i));
                (later ? again : failedNow) << r.failed.at(i);
                (later ? againErrors : errorsNow) << r.errors.value(i);
            }
            if (!again.isEmpty()) {
                PendingDelete next = p;
                next.paths = again;   // [del2] only what failed, still as it was looked at
                next.deletedBefore = r.deleted;
                next.failedBefore = failedNow;
                next.errorsBefore = errorsNow;
                const int failedTries = p.tries + 1;
                if (p.tries < tune.deleteRetryMs.size()) {
                    const int pause = qMax(0, tune.deleteRetryMs.at(p.tries));
                    next.tries = failedTries;
                    qCWarning(lcEngine).noquote() << p.id << "try" << failedTries << "of its delete:" << again.size()
                                                  << "paths could not go, tried again in" << QString::number(pause / 1000.0) << "s; first"
                                                  << userText(again.first()) << ":" << userText(againErrors.first());
                    runSoon(next, pause);
                    saveDeletes();
                    return;
                }
                // given up for now: tried again at the next start; hidden until then
                next.tries = 0;
                next.deletedBefore.clear();
                next.failedBefore.clear();
                next.errorsBefore.clear();
                next.quiet = true;   // the user is told now; the next start ends it without a word
                waiting << next;
                qCWarning(lcEngine).noquote() << p.id << userText(p.name) << ":" << again.size() << "paths could not go in"
                                              << failedTries << "tries, they stay hidden and are tried again at the next start; first"
                                              << userText(again.first()) << ":" << userText(againErrors.first());
                const QString more = MX_TR("OctoMX tries again at its next start and does not share them until then. Or close the "
                                           "program that has them open and delete them yourself.");
                for (QString &e : againErrors) e = e.isEmpty() ? more : e + QStringLiteral("\n\n") + more;
                r.failed = failedNow + again;
                r.errors = errorsNow + againErrors;
            } else {
                r.failed = failedNow;
                r.errors = errorsNow;
            }
        } else if (p.planned && p.listed) {
            r.failed = p.failedBefore + r.failed;
            r.errors = p.errorsBefore + r.errors;
        }
        // [del-611] only folders left, held by names that go when another program closes its handle: quietly again
        if (r.failed.isEmpty() && tries && !done.waitDirs.isEmpty()) {
            if (p.tries < tune.deleteRetryMs.size()) {
                PendingDelete next = p;
                next.paths.clear();
                next.pruneDirs = done.waitDirs;
                next.deletedBefore = r.deleted;
                next.names = namesIn(done.waitDirs, r.deleted + done.pruned + p.names);   // [own3-613]
                next.tries = p.tries + 1;
                next.dirsOnly = true;
                next.quiet = true;   // nothing failed: the user is told now
                qCInfo(lcEngine) << p.id << done.waitDirs.size() << "of its folders still hold names of what was deleted or are open in"
                                 << "another program, removed later; first"
                                 << userText(done.waitDirs.first());
                runSoon(next, qMax(0, tune.deleteRetryMs.at(p.tries)));
            } else {
                // [own3-613] written down: the next start tries them once more (kFolderStarts starts, 7 days)
                PendingDelete later = p;
                later.paths.clear();
                later.stamps.clear();
                later.pruneDirs = done.waitDirs;
                later.names = namesIn(done.waitDirs, r.deleted + done.pruned + p.names);
                later.deletedBefore.clear();
                later.failedBefore.clear();
                later.errorsBefore.clear();
                later.tries = 0;
                later.dirsOnly = true;
                later.quiet = true;
                dropWaiting(later);
                waiting << later;
                qCInfo(lcEngine) << p.id << done.waitDirs.size() << "empty folders of it stay for now (held by another program),"
                                 << "tried again at the next start; first" << userText(done.waitDirs.first());
            }
        }
        saveDeletes();
        forgetDeletedWithheld(p.id);   // [del-611] what went is not withheld any more; what stays is
        updatePartials();   // what it removed is no longer hidden from the library (an incomplete file that stays: withheld)
        if (p.restart) {
            Download *n = byId.value(p.id);
            if (!n || !n->restartPending()) return;
            const QStringList note = n->restartNote();
            n->setRestartPending(false);
            if (note.size() == 2) {   // [ed3k-1] [del-611] what the size switch says
                qCInfo(lcEngine).noquote() << p.id << note.at(1);
                notice(n, note.at(0));
            } else {
                restartNotice(n, Disposal{r.deleted, r.failed, r.errors});
            }
            emitNow(n, true);
            requestRebalance();
            return;
        }
        // the log: counts, the folder and the first few paths (a torrent of a thousand files is one line, not a page)
        const QStringList first = r.deleted.mid(0, 3);
        const QStringList failedFirst = r.failed.mid(0, 3);
        const QStringList errorsFirst = r.errors.mid(0, 3);
        // [own3-613] a folders-only try that removed none: not "removed"
        qCInfo(lcEngine) << (p.dirsOnly ? (done.pruned.isEmpty() ? "tried the empty folders of" : "removed the folders of")
                                        : p.again ? "looked again at the data of" : "deleted the data of") << p.id
                         << userText(p.name) << "in" << userText(done.folder) << ":" << r.deleted.size() << "deleted," << done.skipped
                         << "not taken (changed or another download's)," << done.pruned.size() << "empty folders removed," << r.failed.size()
                         << "failed; first" << userText(first) << "failed" << userText(failedFirst) << userText(errorsFirst) << "(looked at in"
                         << done.listMs << "ms, removed in" << done.disposeMs << "ms)";
        // [del-611] the fallback came first and libtorrent may still hold what failed: the second look tells the outcome
        // (it takes what this one could not), not this one
        if (!p.quiet && p.whileWritten && !r.failed.isEmpty() && lookAgain.contains(p.torrentId)) {
            PendingDelete &later = lookAgain[p.torrentId];
            later.quiet = false;
            later.deletedBefore = r.deleted;
            qCInfo(lcEngine) << p.id << "the outcome is told after the second look";
            return;
        }
        if (!p.quiet) emit q->downloadFilesDeleted(p.id, p.name, {}, r.deleted, r.failed, r.errors);   // [del-611] nothing to the trash
    }
    Download *findByTorrent(const QString &id) const
    {
        for (Download *d : list) if (d->torrentId() == id) return d;
        return nullptr;
    }
    Download *findByPromote(const QString &id) const
    {
        for (Download *d : list) if (!d->promoteTorrentId().isEmpty() && d->promoteTorrentId() == id) return d;
        return nullptr;
    }
    void tick()
    {
        if (stopped) return;
        QElapsedTimer whole;
        whole.start();
        const qint64 now = engine::nowMs();
        if (now - lastTick >= 950) {
            lastTick = now;
            timed(JobRows, [&] { for (Download *d : std::as_const(list)) d->tick(now); });
            timed(JobChecks, [&] { startChecks(); });   // [safe-1]
            timed(JobNameSearches, [&] { startNameSearches(now); });
            timed(JobPartials, [&] { updatePartials(); });
            if (now - lastKeptCheck > 30000) {   // [ui-j]
                lastKeptCheck = now;
                pruneKept();
            }
            // [del-611] [own3-613] also once the deletes it left files of for are done
            const bool deletesRun = !pendingDeletes.isEmpty() || !soon.isEmpty() || !disposing.isEmpty() || !lookAgain.isEmpty();
            if (now - lastRecordSweep > tune.recordSweepMs || (sweepPutOff && !deletesRun)) sweepRecords();
            if (now - lastDiskCheck > 10000) {
                lastDiskCheck = now;
                checkDiskSpace();
            }
            if (now - lastSeedsTell > 2000) {   // [iss-47] round 3
                lastSeedsTell = now;
                timed(JobTorrents, [&] { lookAtTorrents(); });
            }
        }
        // [iss-10] issue #41: a network went on or off, a file left the shares. [load-604] a tenth of the rows at every
        // turn of this timer (250 ms): each finished row is looked at every 2.5 s as before, not all in one block
        // (300 rows took 32 to 37 ms at once)
        if (!list.isEmpty()) timed(JobOffered, [&] { checkOffered(); });
        timed(JobFlush, [&] { flush(); });
        const qint64 ns = whole.nsecsElapsed();
        JobCost &c = jobCosts[size_t(JobTick)];
        ++c.runs;
        c.totalNs += ns;
        c.maxNs = qMax(c.maxNs, ns);
    }
    // [iss-47] round 3, every 2 s: one look at every torrent ([load-604] one pass, the snapshots read in place where the
    // backend can: 10,000 library seeds cost two passes of 10,000 copies before, about 45 ms on the window's thread).
    // 1. the uploads per network (local API, uploadedBytes) count BitTorrent's bytes as the rows' "Uploaded" does:
    //    libtorrent's payload sent by each torrent in this run, as it grows (a torrent that leaves the session took its
    //    bytes up to the last look with it; one added again counts from 0);
    // 2. the library's files whose torrent runs now, told when that changes (librarySeedsChanged). Library seeding
    //    turned off, the torrent paused, its file no longer shared or its folder away: not there. The map is made
    //    again only when the running torrents or the seeds known changed (a sum of their ids); librarySeeds() reads it
    //    also while library seeding is off, as it did when it asked the backend itself
    void lookAtTorrents()
    {
        TorrentBackend *be = ctx.torrents;
        if (!be) return;
        const bool seedOn = ctx.settings && ctx.settings->b(keys::bt::SeedLibrary);
        ++sentPass;
        qint64 grew = 0;
        int seen = 0;
        quint64 sig = 0;
        runningNow.clear();   // keeps its capacity
        auto one = [&](const TorrentSnapshot &sn) {
            if (sn.id.isEmpty()) return;
            ++seen;
            Sent &e = torrentSentSeen[sn.id];
            const qint64 sent = sn.uploadedSession;
            grew += e.pass == 0 ? sent : sent >= e.bytes ? sent - e.bytes : sent;   // new, grown, or added again
            e.bytes = sent;
            e.pass = sentPass;
            if (sn.finished && !sn.paused && !sn.seedPaused && sn.notSeeding.isEmpty()) {
                runningNow << sn.id;
                sig += quint64(qHash(sn.id, 0x5eedu)) * 0x9E3779B97F4A7C15ULL + 1;   // the same set gives the same sum
            }
        };
        if (const auto *walk = dynamic_cast<const TorrentWalker *>(be)) {
            walk->forEachTorrent(one);
        } else {
            for (const QString &id : be->torrents()) one(be->snapshot(id));
        }
        if (torrentSentSeen.size() > seen)   // torrents that left the session
            for (auto it = torrentSentSeen.begin(); it != torrentSentSeen.end();)
                it = it->pass == sentPass ? std::next(it) : torrentSentSeen.erase(it);
        if (ctx.uploads && grew > 0) ctx.uploads->addTorrentBytes(grew);
        if (sig == seedsSig && seededGen == seedsSigGen && seedOn == seedsSigOn) return;
        if (sig != seedsSig || seededGen != seedsSigGen) {
            seedsRunning.clear();
            if (!runningNow.isEmpty()) {
                const QSet<QString> running(runningNow.cbegin(), runningNow.cend());
                for (auto it = librarySeeded.cbegin(); it != librarySeeded.cend(); ++it)
                    if (running.contains(it.value())) seedsRunning.insert(it.key(), hash::fromHex(it.value()));
            }
        }
        seedsSig = sig;
        seedsSigGen = seededGen;
        seedsSigOn = seedOn;
        const QHash<QString, QByteArray> now = seedOn ? seedsRunning : QHash<QString, QByteArray>();
        if (now == seedsTold) return;
        seedsTold = now;
        emit q->librarySeedsChanged(now);
    }
    // [iss-10] issue #41: the Network column of a finished download says where it is offered now: a change of that
    // is a change of the row, also when nothing else of the download changed
    void checkOffered()
    {
        if (offerNext >= list.size()) offerNext = 0;
        const qsizetype end = offerNext + (list.size() + 9) / 10;
        for (; offerNext < end && offerNext < list.size(); ++offerNext) {
            Download *d = list.at(offerNext);
            if (d->isFinished()) emitNow(d);   // only when the row shows something else (its signature)
        }
    }
    void checkDiskSpace()
    {
        if (!ctx.settings) return;
        const qint64 minFree = qint64(ctx.settings->i(keys::transfers::MinFreeSpaceMB)) << 20;
        if (minFree <= 0) return;
        const QStorageInfo si(incompleteDir());
        if (!si.isValid() || si.bytesAvailable() < 0 || si.bytesAvailable() >= minFree) return;
        for (Download *d : std::as_const(list)) {
            if (d->isActive() && d->partStore()) {
                qCWarning(lcEngine) << d->id() << "low disk space:" << si.bytesAvailable() / (1 << 20) << "MB free";
                d->record().errorText = MX_TT("Low disk space");
                d->setUserPaused(true);
                d->record().errorText = MX_TT("Low disk space");
                d->persist(true);
                changed(d, true);
            }
        }
        requestRebalance();
    }
    void updatePartials()
    {
        QList<PartialEntry> l;
        QSet<QString> busy;
        const bool on = !ctx.settings || ctx.settings->b(keys::library::ShareIncomplete);
        HashGate::Load load = HashGate::Load::None;   // [hash-1] hashing the shares gives way
        QStringList places;   // [net-611]
        for (Download *d : std::as_const(list)) {
            // [up-1] files a running download writes are never hashed or shared as complete files
            for (const QString &p : d->busyPaths()) busy.insert(p);
            if (const QString mp = d->movePlace(); !mp.isEmpty()) places << mp;
            if (d->checksDisk()) load = HashGate::Load::Check;
            else if (load == HashGate::Load::None && d->receivesData()) load = HashGate::Load::Downloads;
            if (!on) continue;
            // [up-1] part files and single-file torrents: only what trusted hashes verified
            engine::Download::ServeView v = d->serveView();
            if (!v.ok) continue;
            PartialEntry e;
            e.hashes = v.hashes;
            e.size = v.size;
            e.name = v.name;
            e.path = v.path;
            e.reader = std::move(v.reader);
            for (const engine::Range &r : v.verified.ranges()) e.have << qMakePair(r.first, r.second);
            e.ed2kParts = v.ed2kParts;
            e.btFile = v.btFile;
            e.netsOff = d->folderNetsOff();   // [net-611] the folder it is downloaded into decides, not its part file's
            if (e.btFile >= 0) e.hashes.btFileIndex = -1;   // the torrent is this one file
            l << e;
        }
        {
            QMutexLocker lock(partialMutex.get());
            *partials = l;
        }
        if (ctx.library) ctx.library->setEngineLoad(load);
        if (started && !stopped && places != movePlaces) {   // [net-611] for the next start (not as the list goes at the end)
            movePlaces = places;
            saveWithheld();
        }
        // [hot-603b] incomplete files of torrents whose row went (looked at again every minute: changed or gone, forgotten)
        if (!withheld.isEmpty()) {
            settleWithheld();   // [del-611] a download took a torrent again: at once, not at the next look
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - lastWithheldCheck >= tune.withheldCheckMs) {
                lastWithheldCheck = now;
                stampLeftTorrents();   // [del-611]
                checkWithheld(busy);
            }
            for (auto it = withheld.cbegin(); it != withheld.cend(); ++it) busy.insert(it.key());
        }
        endTakenWaiting();   // [del-611]
        QSet<QString> deleting;   // [del-611] what a delete is to take: a read of it stops (a download's file is read to its end)
        deleteBusy(deleting);   // [del-1]
        busy.unite(deleting);
        if (ctx.library && (busy != lastBusy || deleting != lastDeleting)) {
            lastBusy = busy;
            lastDeleting = deleting;
            ctx.library->setBusyPaths(busy, deleting);
        }
    }
    void installPartialProvider()
    {
        if (!ctx.library) return;
        auto mtx = partialMutex;
        auto parts = partials;
        ctx.library->setPartialProvider(
            [mtx, parts](const FileHashes &h, SharedFile *out) {
                QMutexLocker l(mtx.get());
                for (const PartialEntry &e : std::as_const(*parts)) {
                    if (!e.same(h)) continue;
                    if (out) {
                        out->path = e.path;
                        out->name = e.name;
                        out->size = e.size;
                        out->hashes = e.hashes;
                        out->hashed = true;
                        out->type = mediaTypeForFileName(e.name);
                        out->netsOff = e.netsOff;   // [net-611]
                    }
                    return true;
                }
                return false;
            },
            [mtx, parts](const FileHashes &h, qint64 off, qint64 len) -> QByteArray {
                std::function<QByteArray(qint64, qint64)> reader;
                {
                    QMutexLocker l(mtx.get());
                    for (const PartialEntry &e : std::as_const(*parts))
                        if (e.same(h)) { reader = e.reader; break; }
                }
                return reader ? reader(off, len) : QByteArray();
            });
        ctx.library->setPartialDetails(   // [up-1]
            [mtx, parts](const FileHashes &h, QList<QPair<qint64, qint64>> *have, QList<QByteArray> *ed2kParts) {
                QMutexLocker l(mtx.get());
                for (const PartialEntry &e : std::as_const(*parts)) {
                    if (!e.same(h)) continue;
                    if (have) *have = e.have;
                    if (ed2kParts) *ed2kParts = e.ed2kParts;
                    return true;
                }
                return false;
            });
        ctx.library->setPartialLister(   // [share-ed2k] round 2
            [mtx, parts]() {
                QList<SharedFile> out;
                QMutexLocker l(mtx.get());
                for (const PartialEntry &e : std::as_const(*parts)) {
                    SharedFile f;
                    f.path = e.path;
                    f.name = e.name;
                    f.size = e.size;
                    f.hashes = e.hashes;
                    f.hashed = true;
                    f.type = mediaTypeForFileName(e.name);
                    f.netsOff = e.netsOff;   // [net-611]
                    out << f;
                }
                return out;
            });
    }
    void connectPlugins()
    {
        for (NetworkPlugin *p : std::as_const(ctx.plugins)) {
            QPointer<NetworkPlugin> pp(p);
            QObject::connect(p, &NetworkPlugin::sourcesFound, q, [this, pp](const QString &id, const QList<SearchSource> &s) {
                if (Download *d = byId.value(id); d && !d->isFinished()) d->addSources(s, pp, false);
            });
            QObject::connect(p, &NetworkPlugin::hashesLearned, q, [this, pp](const QString &id, const FileHashes &h) {
                // [core-5] Gnutella hashes come from one servent's hit or THEX tree and nobody vouches
                // for them: provisional (a hint, its tree kept aside) until the whole-file check
                // against the trusted kinds confirms or refutes them; a liar is banned then, the
                // download goes on. Other networks' hashes are bound to the hash they were asked by.
                // [ed3k-1] an eD2k hash from an ed3k uploader is a claim too
                const bool provisional = pp && (pp->net() == Net::Gnutella || pp->net() == Net::Ed3k);
                if (Download *d = byId.value(id); d && !d->isFinished())
                    d->learnHashes(h, !provisional, pp ? netName(pp->net()) : QStringLiteral("plugin"));
            });
            QObject::connect(p, &NetworkPlugin::hashSetLearned, q,
                             [this](const QString &id, const QString &kind, qint64 unit, const QList<QByteArray> &hs) {
                                 if (Download *d = byId.value(id); d && !d->isFinished()) d->learnHashSet(kind, unit, hs);
                             });
            QObject::connect(p, &NetworkPlugin::statusChanged, q, [this, pp](const NetworkStatus &st) {
                if (!pp) return;
                // "up" = connected AND talking to somebody (an overlay node alone is "Connected" too)
                const bool up = st.state == ConnState::Connected && (st.peers > 0 || pp->net() == Net::Http);
                const bool was = connectedNets.contains(pp.data());
                if (up && !was) {
                    connectedNets.insert(pp.data());
                    for (Download *d : std::as_const(list)) d->networkCameUp(pp);
                } else if (!up && was) {
                    connectedNets.remove(pp.data());
                }
            });
            if (p->status().state == ConnState::Connected && p->status().peers > 0) connectedNets.insert(p);
            QObject::connect(p, &NetworkPlugin::hashLinksFound, q, [this](const FileHashes &known, const FileHashes &all, qint64 size) {
                for (Download *d : std::as_const(list))
                    if (!d->isFinished() && d->matchesLink(known, size)) d->hashLinksFound(all, size);
            });
        }
        if (ctx.torrents) {
            QObject *ev = ctx.torrents->torrentEvents();
            auto *te = qobject_cast<TorrentEvents *>(ev);
            if (te) {
                QObject::connect(te, &TorrentEvents::torrentAdded, q, [this](const QString &id) {
                    noteTorrentUploads(id);   // [ui-l]
                    if (Download *d = findByTorrent(id)) d->torrentBack();   // [up-615] a finished torrent back in the session
                });
                for (const QString &id : ctx.torrents->torrents()) noteTorrentUploads(id);   // [lt-1] restored before the engine started
                QObject::connect(te, &TorrentEvents::torrentMetadata, q, [this](const QString &id) {
                    if (Download *d = findByTorrent(id)) d->onTorrentMetadata();
                    else if (Download *p = findByPromote(id)) p->onTorrentMetadata();
                });
                QObject::connect(te, &TorrentEvents::torrentChanged, q, [this](const QString &id) {
                    noteTorrentUploads(id);   // [ui-l]
                    if (Download *d = findByTorrent(id)) d->onTorrentChanged();
                    else if (Download *p = findByPromote(id)) p->onTorrentMetadata();
                });
                QObject::connect(te, &TorrentEvents::torrentPieceFinished, q, [this](const QString &id, int piece) {
                    if (Download *d = findByTorrent(id)) d->onTorrentPieceFinished(piece);
                });
                QObject::connect(te, &TorrentEvents::torrentRenamed, q, [this](const QString &id, bool ok, const QString &err) {   // [iss-12]
                    if (Download *d = findByTorrent(id)) d->onTorrentRenamed(ok, err);
                });
                QObject::connect(te, &TorrentEvents::torrentPieceFailed, q, [this](const QString &id, int piece) {
                    if (Download *d = findByTorrent(id)) d->onTorrentPieceFailed(piece);
                });
                QObject::connect(te, &TorrentEvents::torrentPieceOnDisk, q, [this](const QString &id, int piece) {   // [str-1]
                    if (Download *d = findByTorrent(id)) d->streamPieceOnDisk(piece);
                });
                QObject::connect(te, &TorrentEvents::torrentFlushed, q, [this](const QString &id) {   // [safe-1]
                    if (Download *d = findByTorrent(id)) d->onTorrentFlushed();
                });
                QObject::connect(te, &TorrentEvents::torrentFinished, q, [this](const QString &id) {
                    if (Download *d = findByTorrent(id)) d->onTorrentFinished();
                });
                QObject::connect(te, &TorrentEvents::torrentError, q, [this](const QString &id, const QString &text) {
                    if (Download *d = findByTorrent(id)) d->onTorrentError(text);
                    for (Download *d : std::as_const(list)) d->onUrlTorrentFailed(id, text);   // id = url for fetch errors
                });
                QObject::connect(te, &TorrentEvents::torrentTrackers, q, [this](const QString &id, const TorrentTrackers &t) {   // [trk-1]
                    for (const Download *d : std::as_const(list))
                        if (d->trackerTorrent() == id) emit q->downloadTrackers(d->id(), t);
                });
                QObject::connect(te, &TorrentEvents::torrentStorageMoved, q,   // [engine-3]
                                 [this](const QString &id, const QString &path, bool ok, const QString &err) {
                    if (Download *d = findByTorrent(id)) d->onTorrentStorageMoved(path, ok, err);
                });
                QObject::connect(te, &TorrentEvents::torrentRemoved, q, [this](const QString &id) {
                    if (tune.removeEventDelayMs > 0 && removingTorrents.contains(id)) {   // [del-1] test seam
                        QTimer::singleShot(tune.removeEventDelayMs, q, [this, id] { torrentGone(id); });
                        return;
                    }
                    torrentGone(id);
                });
            }
            // BitTorrentEvents extras (declared in the bt module; connect by name)
            if (ev && ev->metaObject()->indexOfSignal("urlTorrentAdded(QString,QString)") >= 0) {
                q->connect(ev, SIGNAL(urlTorrentAdded(QString,QString)), q, SLOT(onUrlTorrentAdded(QString,QString)));
                q->connect(ev, SIGNAL(urlTorrentFailed(QString,QString)), q, SLOT(onUrlTorrentFailed(QString,QString)));
            }
            if (ev && ev->metaObject()->indexOfSignal("seedReady(QString,QString)") >= 0)
                q->connect(ev, SIGNAL(seedReady(QString,QString)), q, SLOT(onSeedReady(QString,QString)));
            if (ev && ev->metaObject()->indexOfSignal("seedRestored(QString,QString)") >= 0)   // [pubview] B2
                q->connect(ev, SIGNAL(seedRestored(QString,QString)), q, SLOT(onSeedRestored(QString,QString)));
        }
        if (ctx.library) {
            QObject::connect(ctx.library, &Library::fileHashed, q, [this](const SharedFile &f) {
                if (stopped) return;   // [kad-4] the downloads are saved and the database may be closed (linkSeed)
                const QString p = QFileInfo(f.path).absoluteFilePath();
                for (Download *d : std::as_const(list)) if (d->awaitsHashOf(p)) d->onFileHashed(f);
                if (pendingSeeds.contains(p)) linkSeed(p);
            });
            // [net-611] a network switched off for a folder: what downloads into it is no longer served there, at once
            QObject::connect(ctx.library, &LibraryService::folderNetsChanged, q, [this] {
                if (!stopped) updatePartials();
            });
        }
    }
};

// ============================================================================

DownloadEngine::DownloadEngine(const EngineContext &ctx, QObject *parent)
    : TransferServiceBase(ctx.uploads, parent), d(std::make_unique<Private>())
{
    d->q = this;
    d->ctx = ctx;
    if (ctx.db) {
        d->daoPtr = std::make_unique<DownloadsDao>(ctx.db);
        d->linksDao = std::make_unique<HashLinksDao>(ctx.db);
    }
    d->uploadTotals = std::make_unique<engine::UploadTotals>(ctx.db);   // [ui-l]
    if (ctx.uploads)
        connect(ctx.uploads, &UploadTracker::bytesSent, this, [this](const FileHashes &file, qint64 bytes) {
            SharedFile f;
            if (d->ctx.library) d->ctx.library->findByHash(file, &f);   // where it lies (a finished download has moved)
            d->uploadTotals->add(file, bytes, f.path);
        });
    d->threadPool.setMaxThreadCount(4);
    d->threadPool.setExpiryTimeout(30000);
    d->tickTimer.setInterval(250);
    connect(&d->tickTimer, &QTimer::timeout, this, [this] { d->tick(); });
    // a changed "maximum downloads at once" applies now, not at the next finished download
    if (ctx.settings)
        connect(ctx.settings, &Settings::changed, this, [this](const QString &key, const QVariant &) {
            if (key == keys::transfers::MaxDownloads) d->requestRebalance();
        });
}

DownloadEngine::~DownloadEngine()
{
    d->stopped = true;
    d->endRecordLook();   // [own3-613]
    d->tickTimer.stop();
    if (d->ctx.library) {
        d->ctx.library->setPartialProvider({}, {});
        d->ctx.library->setPartialDetails({});
        d->ctx.library->setPartialLister({});   // [share-ed2k] round 2
    }
    // kill-style teardown when shutdown() was not called: no persisting here (state written
    // incrementally is what survives, exactly as after a crash)
    for (Download *x : std::as_const(d->list)) delete x;
    d->list.clear();
    // removed downloads still waiting for deleteLater: destroy them while the pool exists
    qDeleteAll(findChildren<Download *>(Qt::FindDirectChildrenOnly));
    *d->sampleStop = true;
    d->threadPool.waitForDone(2000);
}

// [net-611] before Library::start(): the paths (as busy paths, the library leaves them alone) and the identities (under
// another name) of the withheld files. The engine's first look at the list (updatePartials) gives them again with the
// spellings of the shared folders, which the library knows only once it has started
void DownloadEngine::holdForLibrary()
{
    if (d->started || !d->ctx.library) return;
    d->loadWithheld();
    QSet<QString> paths;
    for (auto it = d->withheld.cbegin(); it != d->withheld.cend(); ++it) paths.insert(it.key());
    for (const QString &p : std::as_const(d->movePlaces)) paths.insert(p);   // a move that runs, or that a stop cut
    if (!paths.isEmpty()) d->ctx.library->setBusyPaths(paths);
    qCInfo(lcEngine) << "withheld incomplete files given to the library before it starts:" << d->withheld.size() << "files,"
                     << d->movePlaces.size() << "places of moves";
}

void DownloadEngine::setTuning(const engine::Tuning &t) { d->tune = t; }
engine::Tuning DownloadEngine::tuning() const { return d->tune; }
QString DownloadEngine::incompleteDir() const { return d->incompleteDir(); }

void DownloadEngine::start()
{
    if (d->started) return;
    d->started = true;
    QDir().mkpath(d->incompleteDir());
    // [dl-1] preview links / copies of the last session (one still open in a player stays)
    engine::Download::cleanPreviews(d->incompleteDir());   // [del-611] only what OctoMX made there, never by a folder's name
    d->uploadTotals->load();   // [ui-l]
    d->connectPlugins();
    if (d->ctx.torrents) {   // [iss-12] the names of a torrent's files are decided with the rows and the library
        const QPointer<DownloadEngine> self(this);
        d->ctx.torrents->setKnownFiles([self](const QString &tid, const QStringList &paths) {
            return self ? self->d->knownFiles(tid, paths) : QList<qint64>(paths.size(), qint64(-1));
        });
        // [ask-612] a new torrent's names wait while its download looks at its folder (Download::namesHeldFor)
        // (-1 until its rows are read, and while it goes: nobody can tell then; 0 lets the session decide by itself)
        d->ctx.torrents->setNamesGate([self](const QString &tid, const QString &fromUrl) {
            if (!self || !self->d->rowsRead || self->d->stopped) return -1;
            for (const Download *x : std::as_const(self->d->list))
                if (x->namesHeldFor(tid, fromUrl)) return 1;
            return 0;
        });
    }
    d->installPartialProvider();
    d->loadKept();   // [ui-j]
    d->loadWithheld();   // [hot-603b]
    d->loadOrigins();   // [after-files]
    if (d->ctx.search) {   // [engine-4]
        connect(d->ctx.search, &SearchService::hitsChanged, this, [this](quint32 id, const QList<SearchHit> &h) { d->onSearchHits(id, h); });
        connect(d->ctx.search, &SearchService::searchFinished, this, [this](quint32 id) { d->onSearchFinished(id); });
    }
    if (!d->sessionBegun) {   // [ui-k] no core did it
        beginSession();
        d->ownSession = true;
    }
    if (d->daoPtr) {
        const QList<DownloadRecord> recs = d->daoPtr->all();
        // [freeze-611] the sources of every row in one query (one query per row before); a restore below writes only
        // the sources of its own row, after they were read
        const QHash<QString, QList<SourceRecord>> sources = d->daoPtr->allSources();
        for (DownloadRecord r : recs) {
            if (r.id.isEmpty()) continue;
            d->joinKept(r);   // [slsk-1]
            Download *x = d->adopt(r);
            x->restoreState(r.engineState);
            x->noteFinishedBefore();   // [ui-k] before anything finishes in this session
            x->resolveInterruptedMove();   // [safe-1]
            x->resolveInterruptedRename();   // [iss-12]
            // [ask-files] one that waits for the choice of its files has no data: nothing to check
            if (d->uncleanStart && !x->isFinished() && !x->holdsForChoice()) x->setCheckFirst(true);   // one with nothing to check is cleared at once
            QList<SearchSource> srcs;
            for (const SourceRecord &s : sources.value(r.id)) srcs << s.source;
            x->addSources(srcs, nullptr, true);
        }
    }
    {   // [slsk-1] when every one knows its file. [freeze-611] The folder is listed once (one listing per download took
        // 2.5 s of the start with 5,000 rows): the files that end in .part, by the id they would belong to (<id>.part,
        // <id>-<8 hex digits>.part); each download keeps its own rule (Download::ownPartFile) of what goes
        QHash<QString, QFileInfoList> byId;
        const QFileInfoList parts = QDir(d->incompleteDir()).entryInfoList({QStringLiteral("*.part")}, QDir::Files);
        for (const QFileInfo &fi : parts) {
            const QString n = fi.fileName();
            if (!n.endsWith(QLatin1String(".part"))) continue;   // (the listing ignores case, the rule does not)
            byId[n.chopped(5)] << fi;
            if (n.size() > 14 && n.at(n.size() - 14) == QLatin1Char('-')) byId[n.left(n.size() - 14)] << fi;
        }
        for (Download *x : std::as_const(d->list)) {
            const auto it = byId.constFind(x->id());
            if (it != byId.constEnd()) x->removeStaleParts(it.value());
        }
    }
    // [safe-1] markers of moves to the target folder whose download is gone (finished ones are
    // cleared by resolveInterruptedMove)
    // [iss-12] only a file that is provably one of these markers ("<target>\n<its temporary copy>\n"): the
    // incomplete folder may be a folder of the user's own files (Incoming = Incomplete) with a file of that form
    const QFileInfoList markers = QDir(d->incompleteDir()).entryInfoList({QStringLiteral("*.part.moving")}, QDir::Files);
    for (const QFileInfo &fi : markers) {
        const QString mid = fi.fileName().chopped(int(qstrlen(".part.moving")));
        if (!d->byId.contains(mid) && isMoveMarker(fi.absoluteFilePath())) QFile::remove(fi.absoluteFilePath());
    }
    // [iss-12] markers of renames whose download is gone (in the profile: ours only)
    if (const QString rd = d->renameMarkerDir(); !rd.isEmpty())
        for (const QFileInfo &fi : QDir(rd).entryInfoList({QStringLiteral("*.renaming")}, QDir::Files))
            if (!d->byId.contains(fi.completeBaseName())) QFile::remove(fi.absoluteFilePath());
    qCInfo(lcEngine) << "engine: restored" << d->list.size() << "downloads";
    d->rowsRead = true;   // [ask-612] the names gate answers from now on
    // [api-2] removals that waited for a move when OctoMX was closed: done now, after loading (queued),
    // by the same rule as any removal (finished then: as finished; partial: as partial)
    {
        QStringList pending;
        for (Download *x : std::as_const(d->list))
            if (x->pendingRemoval(nullptr, nullptr)) pending << x->id();
        if (!pending.isEmpty())
            QTimer::singleShot(0, this, [this, pending] {
                for (const QString &id : pending) {
                    Download *x = d->byId.value(id);
                    FileRemoval mode = FileRemoval::Keep;
                    bool keepIfFinished = false;
                    if (!x || !x->pendingRemoval(&mode, &keepIfFinished)) continue;
                    qCInfo(lcEngine) << id << "was being removed when OctoMX was closed: removed now";
                    d->removeDownload(x, mode, keepIfFinished);
                }
            });
    }
    // [ver-1] a restart that was waiting for the old files of its torrent: done now
    for (Download *x : std::as_const(d->list)) {
        if (!x->restartPending()) continue;
        QStringList prune;
        const DownloadDiskInfo di = x->diskInfo(&prune);
        const QString tid = x->torrentId();
        Private::PendingDelete p = Private::restartDelete(x->id(), x->record().name, tid, di.paths, prune);
        if (x->restartFrom610()) {   // [del-611] 6.10 promised the trash for its old data: it stays, the download takes it up
            qCWarning(lcEngine) << x->id() << userText(x->record().name)
                                << ": a restart of 6.10 that was to move the old data to the trash, which OctoMX no longer uses: the data stays";
            p.paths.clear();
            p.pruneDirs.clear();
        } else {   // [del-611] the one way every delete goes: looked at now with the other downloads' claims, stamped
            p.planned = true;
            p.plan = x->diskPlan(true);
            p.at = engine::nowMs();
            p.drive = Private::driveOf(p.plan);
        }
        if (d->ctx.torrents && !tid.isEmpty() && d->ctx.torrents->torrents().contains(tid)) {
            d->removingTorrents.insert(tid);
            d->ctx.torrents->wantLeftWord(tid);   // [own2-612]
            d->ctx.torrents->removeTorrent(tid, false);
            d->pendingDeletes << p;
            QTimer::singleShot(d->tune.removeFallbackMs, this, [this, id = x->id()] { d->flushPendingDelete(id, QString()); });
        } else {
            QTimer::singleShot(0, this, [this, p] { d->runDelete(p); });
        }
    }
    d->resumeDeletes();   // [del-1] deletes the last session did not finish
    d->reconcileTorrents();   // [seed-611] every torrent of the backend has its row, its note or leaves
    QTimer::singleShot(0, this, [this] { d->sweepRecords(); });   // [del-611] the records of files that went (6.10's too)
    // [safe-1] torrents to be checked are paused in the backend until their check (nothing of them is
    // sent to peers before it); the check runs a paused torrent and pauses it again
    if (TorrentBackend *be = d->ctx.torrents)
        for (Download *x : std::as_const(d->list))
            if (x->checkFirst() && !x->torrentId().isEmpty() && be->torrents().contains(x->torrentId())) be->pauseTorrent(x->torrentId());
    for (Download *x : std::as_const(d->list)) x->holdForChoice();   // [ask-files] it waits for the choice of its files
    for (Download *x : std::as_const(d->list)) emit transferAdded(x->info());
    d->tickTimer.start();
    d->rebalance();
    d->startChecks();
    // [share-ed2k] round 2 a download restored paused or queued opens its part file, so its verified parts are
    // served (and listed: eMule shares the part files of paused downloads too); a running one did that already
    for (Download *x : std::as_const(d->list)) x->openForServing();
    d->updatePartials();
}

void DownloadEngine::beginShutdown()
{
    if (d->stopped || d->closing) return;
    d->closing = true;
    d->tickTimer.stop();
    for (Download *x : std::as_const(d->list)) x->beginShutdown();
}

qint64 DownloadEngine::unsavedBytes() const
{
    qint64 n = 0;
    for (Download *x : d->list) n += x->unsavedBytes();
    return n;
}

void DownloadEngine::closeNow()
{
    d->closeNow = true;
}

bool DownloadEngine::uncleanStart() const { return d->uncleanStart; }
bool DownloadEngine::endedWhileClosing() const { return d->endedWhileClosing; }

namespace {
const char kMarkClosing[] = "OctoMX is closing";

void writeMark(const QString &path, const QString &text)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    f.write(text.toUtf8());
    durable::syncFile(f);
}
} // namespace

void DownloadEngine::beginSession()
{
    if (d->sessionBegun) return;
    d->sessionBegun = true;
    // [safe-1] the running mark: still there = the last session ended without shutdown()
    const QString mark = runningMarkPath(d->ctx.profileDir);
    if (mark.isEmpty()) return;
    QFile old(mark);
    if (old.exists()) {
        d->endedWhileClosing = old.open(QIODevice::ReadOnly) && old.read(200).startsWith(kMarkClosing);
        d->uncleanStart = !d->endedWhileClosing;
        old.close();
    }
    writeMark(mark, QStringLiteral("OctoMX is running (pid %1) since %2\n").arg(QCoreApplication::applicationPid())
                        .arg(QDateTime::currentDateTime().toString(Qt::ISODate)));
    if (d->uncleanStart) qCWarning(lcEngine) << "the last session was not closed properly: downloads with data are checked first";
    if (d->endedWhileClosing) qCWarning(lcEngine) << "the last session ended unexpectedly while closing: everything was saved";
}

void DownloadEngine::sessionSaved()
{
    if (const QString mark = runningMarkPath(d->ctx.profileDir); !mark.isEmpty())
        writeMark(mark, QStringLiteral("%1: everything is saved\n").arg(QLatin1String(kMarkClosing)));
}

QString DownloadEngine::runningMarkPath(const QString &profileDir)
{
    return profileDir.isEmpty() ? QString() : QDir(profileDir).filePath(QStringLiteral("octomx.running"));
}


void DownloadEngine::shutdown()
{
    if (d->stopped) return;
    d->recordStop->store(true);   // [own3-613] a look at the records ends before its next record
    QElapsedTimer t;
    t.start();
    beginShutdown();
    // [safe-1] every part file written and synced, as long as it takes (a hung disk: the last resort
    // cap), then the records, which claim only what is synced
    bool saved = true;
    for (Download *x : std::as_const(d->list))
        saved &= x->shutdown(d->closeNow ? 0 : int(qMax<qint64>(0, kShutdownCapMs - t.elapsed())));
    // [del-1] a delete that runs ends within the same rules; what is not done stays in pending-deletes.json and the next
    // start finishes it (a delete still waiting for its torrent to leave the session too)
    if (d->disposer.pending() > 0) {
        if (d->closeNow) d->disposer.stop();
        d->disposer.closing();   // [own2-612] a read for a proof (a file of zeros, as large as it may be) is not waited for
        const int busy = d->disposer.pending();
        if (d->disposer.wait(d->closeNow ? 0 : int(qMax<qint64>(0, kShutdownCapMs - t.elapsed())))) {
            // every one of them ended: their outcome is not waited for. [own2-612] One that only looked (its removal was to
            // follow) or whose look a quit cut stays in pending-deletes.json: the next start looks again
            d->disposing.erase(std::remove_if(d->disposing.begin(), d->disposing.end(), [](const auto &p) { return p.listed; }),
                               d->disposing.end());
            qCInfo(lcEngine) << "deletes finished while closing:" << busy;
        } else {
            d->disposer.stop();
            qCWarning(lcEngine) << "deletes not finished while closing:" << d->disposer.pending() << "of" << busy << "(finished at the next start)";
        }
    }
    d->stopped = true;
    d->saveDeletes();
    if (d->ctx.library) {
        d->ctx.library->setPartialProvider({}, {});
        d->ctx.library->setPartialDetails({});
        d->ctx.library->setPartialLister({});   // [share-ed2k] round 2
    }
    d->uploadTotals->setClosing();   // [ui-l] uploads end after this, when the networks stop
    if (d->ctx.db) d->ctx.db->flush();
    // the records are stored. The mark stays until the networks have stopped too (the torrents' resume
    // data is saved by the plugin's stop(), which runs after this) and the program ends: the core's part
    if (d->ownSession)
        if (const QString mark = runningMarkPath(d->ctx.profileDir); !mark.isEmpty()) QFile::remove(mark);
    qCInfo(lcEngine) << "engine shut down in" << t.elapsed() << "ms:"
                     << (saved ? "every download is saved" : "not everything was saved in time, it is downloaded again");
}

int DownloadEngine::knownSourceCount() const
{
    int n = 0;
    for (Download *x : d->list) if (!x->isFinished()) n += x->knownSources();
    return n;
}

int DownloadEngine::connectedSourceCount() const
{
    int n = 0;
    for (Download *x : d->list) n += x->connectedSources();
    return n;
}

QList<TransferInfo> DownloadEngine::downloadsBrief() const
{
    QList<TransferInfo> out;
    out.reserve(d->list.size());
    for (Download *x : d->list) out << x->briefInfo();
    return out;
}

QList<engine::TrafficRow> DownloadEngine::trafficRows(bool refsOnly) const   // [ui-l] [audit-611]
{
    QList<engine::TrafficRow> rows;
    rows.reserve(d->list.size());
    for (Download *x : d->list) {
        engine::TrafficRow r;
        if (refsOnly) {   // the profile sweep: what refers to files (briefInfo of 5,000 rows holds the thread 80 ms)
            r.info.id = x->record().id;
            r.info.hashes = x->hashes();
            r.info.isBundle = x->record().isBundle;
            r.info.savePath = x->record().savePath;
        } else {
            r.info = x->briefInfo();
            // [up-615] issue 65: a finished torrent's record may never take in the library's hashes of its file (the hash
            // ended after a restart while the torrent was not in the session: onFileHashed gave up). Its other networks
            // upload that file by those hashes: the file Shared Files has at its place (as the Network column asks it,
            // offeredNetworks) gives them, when it is of the row's size and agrees with every hash the row knows
            SharedFile f;
            if (x->isFinished() && !r.info.isBundle && !r.info.savePath.isEmpty() && d->ctx.library
                && d->ctx.library->sharedFileAt(QFileInfo(r.info.savePath).absoluteFilePath(), &f) && f.hashed && f.size == r.info.size
                && !r.info.hashes.conflicts(f.hashes)
                // [up-615] C1: not a file written after the completion (the record's rule, Download::torrentFileProof)
                && x->record().completed.isValid() && f.mtime.isValid()
                && f.mtime <= x->record().completed.addSecs(engine::Download::kCompletedSlackSec))
                r.info.hashes.mergeFrom(f.hashes);
        }
        if (!x->torrentId().isEmpty()) r.torrents << x->torrentId();
        rows << r;
    }
    return rows;
}

engine::UploadTotals *DownloadEngine::uploadTotals() const { return d->uploadTotals.get(); }   // [audit-611]

QHash<QString, FileTraffic> DownloadEngine::fileTraffic() const   // [ui-l]
{
    return engine::fileTraffic(trafficRows(), uploads(), d->ctx.torrents, *d->uploadTotals);
}

// [iss-3] what the user chose in a menu is reported at once (emitNow, before the call returns): the
// list, the next menu and the buttons show it while the networks apply it on their own time. The
// Download object holds the chosen value from this moment; the backends follow it.
void DownloadEngine::setAutoFindSources(const QString &id, int minutes)
{
    if (Download *x = d->byId.value(id)) {
        x->setAutoFindSources(minutes);
        d->emitNow(x, true);
    }
}

// [dl-1] download order and preview
void DownloadEngine::setSequentialDownload(const QString &id, bool on)
{
    if (Download *x = d->byId.value(id)) {
        if (x->isFinished()) return;
        x->setOrder(on, x->firstLast());
        x->persist(false);
        d->emitNow(x, true);   // [iss-3]
    }
}

void DownloadEngine::setFirstLastPiecesFirst(const QString &id, bool on)
{
    if (Download *x = d->byId.value(id)) {
        if (x->isFinished()) return;
        x->setOrder(x->sequential(), on);
        x->persist(false);
        d->emitNow(x, true);   // [iss-3]
    }
}

PreviewInfo DownloadEngine::previewInfo(const QString &id) const
{
    if (Download *x = d->byId.value(id)) return x->previewInfo();
    return {};
}

QString DownloadEngine::preparePreview(const QString &id, int fileIndex, QString *error)
{
    Download *x = d->byId.value(id);
    if (!x) {
        if (error) *error = MX_TR("The download is gone.");
        return QString();
    }
    return x->preparePreview(fileIndex, error);
}

QList<MemoryUse> DownloadEngine::memoryUse() const
{
    qint64 sources = 0, buffered = 0;
    for (const Download *x : std::as_const(d->list)) {
        sources += x->sourceSlotCount();
        buffered += qMax<qint64>(0, x->bufferedBytes());
    }
    const qint64 n = d->list.size();
    // a download: its record, state and maps (~4 KB); a source slot with its counters ~1.5 KB
    return {{QStringLiteral("downloads"), n, n * 4096},
            {QStringLiteral("download sources"), sources, sources * 1536},
            {QStringLiteral("download data waiting to be written"), buffered > 0 ? 1 : 0, buffered}};
}

QString DownloadEngine::workText() const
{
    int verifying = 0, waiting = 0, checks = 0, active = 0;
    for (const Download *x : std::as_const(d->list)) {
        if (x->isVerifying()) ++verifying;
        else if (x->verifyWanted()) ++waiting;
        else if (x->checkFirst()) ++checks;
        if (x->isActive()) ++active;
    }
    QStringList parts;
    parts << QStringLiteral("%1 downloads, %2 running").arg(QString::number(d->list.size()), QString::number(active));
    if (verifying || waiting) parts << QStringLiteral("verifying %1, %2 waiting to verify").arg(QString::number(verifying), QString::number(waiting));
    if (checks) parts << QStringLiteral("%1 waiting to be checked after an unclean stop").arg(checks);
    return parts.join(QStringLiteral("; "));
}

// [ver-1] Verify File / Restart Download
bool DownloadEngine::canVerifyDownload(const QString &id, QString *why) const
{
    Download *x = d->byId.value(id);
    if (!x) {
        if (why) *why = MX_TR("The download is gone.");
        return false;
    }
    return x->canVerify(why);
}

bool DownloadEngine::verifyDownload(const QString &id)
{
    // [iss-11] the check waits for its turn (startChecks: a few at a time, one per disk); several
    // selected rows no longer read their files all at once
    Download *x = d->byId.value(id);
    if (!x || !x->requestVerify()) return false;
    d->emitNow(x, true);
    d->requestChecks();
    return true;
}

bool DownloadEngine::canRestartDownload(const QString &id, QString *why) const
{
    Download *x = d->byId.value(id);
    if (!x) {
        if (why) *why = MX_TR("The download is gone.");
        return false;
    }
    return x->canRestart(why);
}

bool DownloadEngine::restartDownload(const QString &id)
{
    Download *x = d->byId.value(id);
    if (!x || !x->canRestart(nullptr)) return false;
    d->restart(x);
    return true;
}

// [trk-1] Edit Trackers
bool DownloadEngine::canEditTrackers(const QString &id, QString *why) const
{
    const Download *x = d->byId.value(id);
    if (!x) {
        if (why) *why = MX_TR("The download is gone.");
        return false;
    }
    return x->canEditTrackers(why);
}

void DownloadEngine::requestTrackers(const QString &id)
{
    const Download *x = d->byId.value(id);
    if (!x || (d->ctx.torrents && d->ctx.torrents->requestTrackers(x->trackerTorrent()))) return;
    QTimer::singleShot(0, this, [this, id] {
        if (const Download *y = d->byId.value(id)) emit downloadTrackers(id, y->plannedTrackers());
    });
}

bool DownloadEngine::editTrackers(const QString &id, const TrackerEdit &edit)
{
    Download *x = d->byId.value(id);
    return x && x->editTrackers(edit);
}

bool DownloadEngine::setI2pMode(const QString &id, int mode)
{
    Download *x = d->byId.value(id);
    if (!x || mode < 0 || mode > 2 || !x->setI2pMode(I2pMode(mode))) return false;
    d->emitNow(x, true);
    return true;
}

void DownloadEngine::setAutoEnterQueue(const QString &id, int n)
{
    if (Download *x = d->byId.value(id)) {
        x->setAutoEnterQueue(n);
        d->emitNow(x, true);   // [iss-3]
    }
}

QString DownloadEngine::download(const DownloadRequest &reqIn)
{
    DownloadRequest req = reqIn;
    if (d->startIfExists != -9) {   // [ask-612] a start of the window
        req.ifExists = d->startIfExists;
        req.again = req.again || d->startAgain;
    }
    if (req.again && req.ifExists == int(IfExists::Ask)) req.ifExists = int(IfExists::NewName);   // [ask-612] it said "again" already
    QString err;
    if (!resolveDownloadRequest(req, &err)) {
        qCWarning(lcEngine) << "cannot download:" << err;
        // [engine-4] never silently: the UI learns why nothing appeared
        QString what = d->requestWhat;
        if (what.isEmpty()) what = req.uri.isEmpty() ? req.name : req.uri;
        QString why = err;
        if (err == QLatin1String("Nothing to download"))
            why = MX_TR("Nothing to download: no link, hash or reachable source is known for \"%1\"").arg(outsideText(req.name.isEmpty() ? what : req.name));
        emit downloadNotStarted(what, why);
        return QString();
    }
    // [i2p-1] how the torrents of this download use I2P. The mode stays with it, whatever the link turns out to be
    const I2pMode i2p = d->i2pModeOf(req);
    const QString link = req.uri.trimmed();
    const bool web = link.startsWith(QLatin1String("http"), Qt::CaseInsensitive) || link.startsWith(QLatin1String("ftp"), Qt::CaseInsensitive);
    const bool torrentFile = (web ? QUrl(link).path() : link).endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive);
    const bool torrent = !req.hashes.btih.isEmpty() || torrentFile;
    if (i2p == I2pMode::Only && web) {
        // a link of the web can lead to a torrent: nothing is fetched to find out. With the hash of the
        // file itself it is a file (and stays one, see HostView::addTorrent)
        const FileHashes &h = req.hashes;
        const bool file = !torrentFile && !(h.ed2k + h.sha1 + h.tth + h.sha256 + h.md5 + h.aich + h.blake3 /* [ed3k-1] */).isEmpty();
        if (h.btih.isEmpty() && !file) {
            emit downloadNotStarted(link, MX_TR("Torrents are only used over I2P, and this link may be one: fetching it would show your address. "
                                                         "Use a magnet link or a .torrent file, or choose \"Normal\" in Add Link."));
            return QString();
        }
        if (!h.btih.isEmpty()) req.uri.clear();   // a magnet link is made from the hash
    }
    const auto openAlready = [&](const QString &id, const QString &name) {
        if (i2p == I2pMode::Only && torrent)
            emit downloadNotice(id, MX_TR("\"%1\" is here already and is not limited to I2P.").arg(outsideText(name)));
    };
    // [ui-l] asked for with a folder of its own, but it is in the list already: an unfinished one is saved
    // there now (as "Change Destination" does); what cannot move says where it stays
    const auto place = [&req, this](Download *x) {
        if (req.saveDir.isEmpty() || (!x->isFinished() && x->setTarget(req.saveDir, QString()))) return;
        emit downloadNotice(x->id(), x->isFinished() ? MX_TR("\"%1\" is here already: %2").arg(outsideText(x->record().name), QDir::toNativeSeparators(x->record().savePath))
                                                     : MX_TR("\"%1\" is in the list already and keeps its folder.").arg(outsideText(x->record().name)));
    };
    // [bundle-1] a request for (more of) a torrent that a download of the list has: that download wants the union (one
    // row for the torrent, what it has stays); one that asks for nothing new is the download that is here already. A
    // download the user paused stays paused, and the notice says where the file went and why nothing comes yet
    const auto pausedNote = [&req, this](Download *x) {
        if (!x->isPausedByUser())
            return;
        if (req.name.isEmpty() || req.name == x->record().name)
            emit downloadNotice(x->id(), MX_TR("\"%1\" is in the list already and paused: resume it to download.").arg(outsideText(x->record().name)));
        else
            emit downloadNotice(x->id(), MX_TR("\"%1\" is now part of the download of \"%2\", which is paused: resume it to download.")
                                             .arg(outsideText(req.name), outsideText(x->record().name)));
    };
    if (i2p != I2pMode::Only) {
        QList<int> want;
        QList<SearchSource> srcs;
        Download *x = d->torrentDownloadFor(req, &want, &srcs);
        if (!x) x = d->fileTorrentDownload(req, &want, &srcs);   // [mine-612]
        if (x) {
            const QList<int> more = x->missingFiles(want);
            // [ask-files] it waits for the user's choice already: the window is offered again (with the file asked for)
            if (x->choosingFiles() == 2) {
                qCInfo(lcEngine) << "request for" << userText(req.name) << "meets download" << x->id() << "that waits for the choice of its files";
                place(x);
                d->filesToChoose(x, want);
                return x->id();
            }
            // [ask-files] the whole torrent asked for in the window would add files to its download: the user chooses first.
            // [mine-614] The window shows what the row wants now (OK unchanged changes nothing; it said that the torrent is
            // in the list): not every file ticked, which OK would have added without a word
            if (!more.isEmpty() && d->asksFiles(req)) {
                QList<int> proposed = x->wantedNow();
                std::sort(proposed.begin(), proposed.end());
                if (proposed.isEmpty()) proposed = {-1};   // nothing ticked (an empty list ticks every file)
                qCInfo(lcEngine) << "request for" << userText(req.name) << "would widen download" << x->id() << "by" << more.size()
                                 << "files: the user chooses first";
                place(x);
                d->filesToChoose(x, proposed);
                return x->id();
            }
            if (!more.isEmpty()) {
                qCInfo(lcEngine) << "request for" << userText(req.name) << "widens download" << x->id();
                if (x->widen(more, srcs)) {
                    place(x);
                    pausedNote(x);
                    d->emitNow(x, true);
                    d->rebalance();
                    return x->id();
                }
            } else if (x->isFinished()) {
                qCInfo(lcEngine) << "download of" << userText(req.name) << "already complete in" << x->id();
                openAlready(x->id(), x->record().name);
                place(x);
                return x->id();
            } else {
                qCInfo(lcEngine) << "joining" << userText(req.name) << "into running download" << x->id() << "of its torrent";
                if (!srcs.isEmpty()) x->addSources(srcs, nullptr, true);
                place(x);
                pausedNote(x);
                d->requestRebalance();
                return x->id();
            }
        }
    }
    // join a download of the same file
    for (Download *x : std::as_const(d->list)) {
        const bool sameHash = !req.hashes.isEmpty() && x->hashes().matches(req.hashes);
        const bool sameUri = req.hashes.isEmpty() && !req.uri.isEmpty() && x->originalUri() == req.uri.trimmed();
        if (!sameHash && !sameUri) continue;
        // [ask-612] "Download again": a new download beside the finished one (a torrent is in the list once: joined)
        if (x->isFinished() && req.again && x->torrentId().isEmpty() && req.hashes.btih.isEmpty()) continue;
        if (x->isFinished()) {
            qCInfo(lcEngine) << "download of" << userText(req.name) << "already complete:" << x->id();
            if (!x->hidden()) openAlready(x->id(), x->record().name);
            place(x);
            return x->id();
        }
        qCInfo(lcEngine) << "joining" << userText(req.name) << "into running download" << x->id();
        if (i2p == I2pMode::Only && torrent && !x->hidden()) {   // [i2p-1] nothing of a hidden torrent joins an open download
            openAlready(x->id(), x->record().name);
            return x->id();
        }
        x->mergeRequest(req);
        place(x);
        d->requestRebalance();
        return x->id();
    }
    // [ui-j] removed earlier with "keep the file": it continues from its data
    if (const int k = i2p == I2pMode::Only ? -1 : d->keptForRequest(req); k >= 0) {
        Download *x = d->resurrect(k, &req);
        // a torrent's partial data lies in its folder and is continued there
        if (x->torrentId().isEmpty()) place(x);
        return x->id();
    }
    // already in the library?
    if (d->ctx.library && !req.hashes.isEmpty() && !req.again) {   // [ask-612] not when the user said "download it again"
        SharedFile f;
        if (d->ctx.library->findByHash(req.hashes, &f) && QFileInfo::exists(f.path) && !f.path.endsWith(QLatin1String(".part"))) {
            DownloadRecord r;
            r.id = newDownloadId();
            r.name = f.name.isEmpty() ? req.name : f.name;
            r.size = f.size;
            r.hashes = req.hashes;
            r.hashes.mergeFrom(f.hashes);
            r.state = int(TransferState::Completed);
            r.statusText = MX_TT("Complete (already in your library)");
            r.savePath = f.path;
            r.uri = req.uri;
            r.done = f.size;
            r.added = r.completed = QDateTime::currentDateTime();
            r.sortOrder = d->list.isEmpty() ? 0 : d->list.last()->record().sortOrder + 1;
            Download *x = d->adopt(r);
            x->setNotOwned(true);   // [ui-j] removing this row never deletes the library's file
            x->persist(true);
            emit transferAdded(x->info());
            place(x);
            openAlready(r.id, r.name);
            qCInfo(lcEngine) << userText(req.name) << "is already in the library:" << userText(f.path);
            return r.id;
        }
    }
    DownloadRecord r;
    r.id = newDownloadId();
    r.name = req.name;
    r.size = req.size > 0 ? req.size : 0;
    r.hashes = req.hashes;
    r.uri = req.uri.trimmed();
    r.saveDir = req.saveDir;
    r.wantedFiles = req.wantedFiles;
    r.added = QDateTime::currentDateTime();
    r.sortOrder = d->list.isEmpty() ? 0 : d->list.last()->record().sortOrder + 1;
    const bool stream = d->nextStream;   // [str-1]
    d->nextStream = false;
    const QString streamDir = stream ? QDir(d->nextStreamDir).filePath(r.id) : QString();
    if (stream) r.saveDir = streamDir;
    const bool paused = !stream && (req.startPaused || (d->ctx.settings && d->ctx.settings->b(keys::transfers::StartPaused)));
    r.state = int(paused ? TransferState::Paused : TransferState::Queued);
    r.statusText = transferStateTyped(TransferState(r.state));
    Download *x = d->adopt(r);
    x->initI2pMode(i2p, torrent);
    if (!stream && d->asksFiles(req)) x->askForFiles();   // [ask-files] its file list first, then the user's choice
    if (!stream) x->armExisting(req.ifExists, req.mineFiles);   // [ask-612] its torrent meets files of the same names: by the request
    if (stream) {
        QDir().mkpath(streamDir);
        x->setStream(true, true, d->nextStreamFile, QDir(streamDir).filePath(r.id + QStringLiteral(".part")));
    } else if (d->ctx.settings)   // [dl-1] the defaults of the order flags (Settings, File Transfers)
        x->setOrder(d->ctx.settings->b(keys::transfers::SequentialDefault), d->ctx.settings->b(keys::transfers::FirstLastDefault), false);
    x->persist(true);
    x->addSources(req.sources, nullptr, true);
    qCInfo(lcEngine) << "new download" << r.id << userText(r.name) << r.size << "bytes," << req.sources.size() << "sources";
    emit transferAdded(x->info());
    d->rebalance();
    return r.id;
}

QString DownloadEngine::downloadHit(const SearchHit &hit, const QString &saveDir, bool askFiles)
{
    d->requestWhat = hit.key.isEmpty() ? hit.fileName : hit.key;
    const QString id = downloadHitRequest(hit, saveDir, askFiles);
    d->requestWhat.clear();
    // [engine-4] the hit as the search knows it NOW (the UI's copy may be older or one user row of
    // a group) carries every source of every network; the download keeps following it
    if (!id.isEmpty() && d->ctx.search && hit.queryId) {
        Download *x = d->byId.value(id);
        if (x && !x->isFinished()) {
            for (const SearchHit &h : d->ctx.search->hits(hit.queryId))
                if (h.key == hit.key) { x->addHitSources(h); break; }
            bool known = false;
            for (const Private::HitFollow &f : std::as_const(d->follows))
                if (f.query == hit.queryId && f.key == hit.key && f.downloadId == id) known = true;
            if (!known) d->follows << Private::HitFollow{hit.queryId, hit.key, id};
        }
    }
    return id;
}

QString DownloadEngine::downloadHitRequest(const SearchHit &hit, const QString &saveDir, bool askFiles)
{
    DownloadRequest r = requestFromHit(hit, saveDir);
    r.askFiles = askFiles;   // [ask-files]
    // the hit's first URI may be a network-internal source descriptor ("winmx:<node>...", "fake://..."):
    // only real links are a download URI; the sources keep their descriptors
    const QString u = r.uri.trimmed().toLower();
    const bool link = u.startsWith(QLatin1String("magnet:")) || u.startsWith(QLatin1String("ed2k:"))
                      || u.startsWith(QLatin1String("ed3k:file?"))   // [ed3k-1]
                      || u.startsWith(QLatin1String("http://")) || u.startsWith(QLatin1String("https://"))
                      || u.startsWith(QLatin1String("ftp://"));
    if (!link) {
        r.uri.clear();
        for (const SearchSource &s : hit.sources) {
            const QString su = s.uri.trimmed().toLower();
            if (s.extra.value(QStringLiteral("candidate")).toBool()) continue;
            if (s.extra.value(QStringLiteral("hint")).toBool()) continue;   // [iss-47] round 3: a torrent an OctoMX user named
            if (su.startsWith(QLatin1String("magnet:")) || su.startsWith(QLatin1String("ed2k:"))
                || su.startsWith(QLatin1String("ed3k:file?"))) { r.uri = s.uri; break; }   // [ed3k-1]
        }
    }
    return download(r);
}

// [ask-612] see TransferService::setStartMode
void DownloadEngine::setStartMode(int ifExists, bool again)
{
    d->startIfExists = qBound(int(IfExists::NewName), ifExists, int(IfExists::UseMine));
    d->startAgain = again;
}

void DownloadEngine::clearStartMode()
{
    d->startIfExists = -9;
    d->startAgain = false;
}

// [ask-612] what of this request is here already, by a hash (TransferService::hereFor). No look at the disk: the window
// looks whether each path is still there, off its thread
QList<HereFile> DownloadEngine::hereFor(const DownloadRequest &reqIn) const
{
    QList<HereFile> out;
    DownloadRequest req = reqIn;
    if (!resolveDownloadRequest(req, nullptr)) return out;
    const QString name = req.name;
    // a finished download of the same torrent (the files of it that are asked for are complete) or of the same file
    QList<int> want;
    QList<SearchSource> srcs;
    Download *t = req.hashes.isEmpty() ? nullptr : d->torrentDownloadFor(req, &want, &srcs);
    if (!t) t = d->fileTorrentDownload(req, &want, &srcs);   // [mine-612] a .torrent of this computer
    if (t && t->isFinished() && t->missingFiles(want).isEmpty()) {
        if (!t->record().savePath.isEmpty())
            out << HereFile{QDir::cleanPath(t->record().savePath), name.isEmpty() ? t->record().name : name, t->id(), true};
        return out;
    }
    if (req.hashes.isEmpty()) return out;
    for (const Download *x : std::as_const(d->list)) {
        if (!x->isFinished() || x->hidden() || x->record().savePath.isEmpty() || !x->hashes().matches(req.hashes)) continue;
        out << HereFile{QDir::cleanPath(x->record().savePath), name.isEmpty() ? x->record().name : name, x->id(), !x->torrentId().isEmpty()};
        return out;
    }
    SharedFile f;
    if (d->ctx.library && d->ctx.library->findByHash(req.hashes, &f) && !f.path.endsWith(QLatin1String(".part")))
        out << HereFile{QDir::cleanPath(f.path), name.isEmpty() ? f.name : name, QString(), false};
    return out;
}

QList<HereFile> DownloadEngine::hereForHit(const SearchHit &hit) const
{
    return hereFor(requestFromHit(hit));
}

// [ask-612] the user's answer for a download that waits because files of its names are in its folder
void DownloadEngine::answerExisting(const QString &id, int answer)
{
    Download *x = d->byId.value(id);
    if (!x || x->existWait() != 2) return;
    if (answer == int(IfExists::Cancel)) {
        // nothing of it was written: it goes, its folder stays as it was (no kept data, nothing withheld)
        qCInfo(lcEngine) << id << "not downloaded: the user cancelled it (files of its names are in its folder)";
        d->removeDownload(x, FileRemoval::Keep, true);
        return;
    }
    x->answerExisting(answer);
}

QString DownloadEngine::downloadUri(const QString &uri, const QString &saveDir)
{
    DownloadRequest req;
    req.uri = uri;
    req.saveDir = saveDir;
    return download(req);
}

QList<TransferInfo> DownloadEngine::downloads() const
{
    QList<TransferInfo> out;
    for (Download *x : d->list) out << x->info();
    return out;
}

TransferInfo DownloadEngine::transfer(const QString &id) const
{
    if (Download *x = d->byId.value(id)) return x->info();
    TransferInfo t;
    uploadTransfer(id, &t);
    return t;
}

void DownloadEngine::pause(const QString &id)
{
    if (Download *x = d->byId.value(id)) {
        x->setUserPaused(true);
        d->emitNow(x, true);   // [iss-3]
        d->requestRebalance();
    }
}

void DownloadEngine::resume(const QString &id)
{
    if (Download *x = d->byId.value(id)) {
        x->setUserPaused(false);
        d->rebalance();
        d->emitNow(x, true);   // [iss-3]
    }
}

// [iss-5] as in qBittorrent, Pause All also pauses the seeding of the finished torrents, and Resume All
// lets them seed again; what was paused shows at once ([iss-3])
void DownloadEngine::pauseAll()
{
    for (Download *x : std::as_const(d->list))
        if (!x->isFinished() || x->sharing() == 1) { x->setUserPaused(true); d->emitNow(x, true); }
    d->requestRebalance();
}

void DownloadEngine::resumeAll()
{
    for (Download *x : std::as_const(d->list))
        if (!x->isFinished() || x->sharePaused()) { x->setUserPaused(false); d->emitNow(x, true); }
    d->rebalance();
}

void DownloadEngine::cancel(const QString &id, bool deleteData)
{
    // the earlier meaning: deleteData drops the partial data of an unfinished download; a finished
    // file always stayed. [del-611] deleted for good (nothing goes to the trash any more)
    if (Download *x = d->byId.value(id))
        d->removeDownload(x, deleteData && !x->isFinished() ? FileRemoval::Delete : FileRemoval::Keep, true);
}

// [ui-j]
DownloadDiskInfo DownloadEngine::diskInfo(const QString &id) const
{
    if (Download *x = d->byId.value(id)) return x->diskInfo();
    return {};
}

// [del-611] the plans are taken here (from what the downloads know, no look at the disk); the look runs on the global
// thread pool, the answer comes back through a watcher that is a child of context (gone with it: no call)
void DownloadEngine::diskInfoLater(const QStringList &ids, QObject *context, std::function<void(const QList<DownloadDiskInfo> &)> done)
{
    QList<std::optional<engine::DiskPlan>> plans;
    for (const QString &id : ids) {
        if (Download *x = d->byId.value(id)) plans << x->diskPlan(true);   // [own2-612]
        else plans << std::nullopt;
    }
    // [del-611] what another download claims stays (its delete would not take it): not counted. One pass for all the
    // chosen ones (they go together)
    engine::ListLimits limits;
    limits.readContent = true;   // [own2-612] looked at on a thread of the pool
    {
        const QSet<QString> chosen(ids.cbegin(), ids.cend());
        for (Download *x : std::as_const(d->list)) {
            if (chosen.contains(x->id())) continue;
            const engine::DiskPlan pl = x->diskPlan();
            limits.claims << pl.busy;
            if (pl.kind == engine::DiskPlan::Kind::Torrent) {
                const QDir dir(pl.save);
                for (const QString &rel : pl.files)
                    if (engine::safeRelative(rel)) limits.claims << QDir::cleanPath(dir.absoluteFilePath(rel));
                if (!pl.parts.isEmpty()) limits.claims << pl.parts;
            } else if (!pl.path.isEmpty()) {
                limits.claims << pl.path;
            }
        }
        for (const Private::KeptDownload &k : std::as_const(d->kept)) limits.claims << k.paths;
        for (auto it = d->withheld.cbegin(); it != d->withheld.cend(); ++it)
            if (!chosen.contains(it->owner)) limits.claims << it.key();
    }
    auto *w = new QFutureWatcher<QList<DownloadDiskInfo>>(context);
    QObject::connect(w, &QFutureWatcherBase::finished, w, [w, done = std::move(done)] {
        const QList<DownloadDiskInfo> out = w->result();
        w->deleteLater();
        done(out);
    });
    w->setFuture(QtConcurrent::run([plans, limits] {
        QList<DownloadDiskInfo> out;
        for (const std::optional<engine::DiskPlan> &pl : plans) {
            if (!pl) {
                out << DownloadDiskInfo{};
                continue;
            }
            DownloadDiskInfo di = engine::listDisk(*pl, nullptr, engine::ListMode::Full, limits);
            if (!di.kept.isEmpty()) di.keptWhy = Download::keptWhy(*pl, di.kept);
            out << di;
        }
        return out;
    }));
}

void DownloadEngine::removeDownload(const QString &id, FileRemoval mode)
{
    if (Download *x = d->byId.value(id)) d->removeDownload(x, mode);
}

bool DownloadEngine::matchesKept(const SearchHit &h) const
{
    DownloadRequest r;
    r.name = h.fileName;
    r.size = h.size;
    r.hashes = h.hashes;
    return d->keptForRequest(r) >= 0;
}

QList<TransferInfo> DownloadEngine::keptDownloads() const
{
    QList<TransferInfo> out;
    for (const Private::KeptDownload &k : std::as_const(d->kept)) {
        TransferInfo t;
        t.id = k.rec.id;
        t.name = k.rec.name;
        t.size = k.rec.size;
        t.done = k.held;
        t.hashes = k.rec.hashes;
        t.isBundle = k.rec.isBundle;
        t.savePath = k.paths.value(0);
        t.state = TransferState::Paused;
        out << t;
    }
    return out;
}

void DownloadEngine::retry(const QString &id)
{
    if (Download *x = d->byId.value(id)) {
        x->retry();
        d->rebalance();
        d->emitNow(x);
    }
}

void DownloadEngine::setPriority(const QString &id, int priority)
{
    if (Download *x = d->byId.value(id)) {
        x->setPriority(priority);
        d->rebalance();
        d->emitNow(x, true);   // [iss-3]
    }
}

void DownloadEngine::clearCompleted()
{
    const QList<Download *> l = d->list;
    for (Download *x : l)
        if (finishedState(TransferState(x->record().state))) d->removeDownload(x, FileRemoval::Keep);
    if (m_uploads) m_uploads->clearFinished();
}

void DownloadEngine::setWantedFiles(const QString &id, const QList<int> &indexes)
{
    if (Download *x = d->byId.value(id)) {
        const bool wasFinished = x->isFinished();
        x->setWantedFiles(indexes);
        if (wasFinished && !x->isFinished()) {   // [bundle-1] widened: it downloads again, a place in the queue now
            d->emitNow(x, true);
            d->rebalance();
        }
    }
}

namespace {
// [after-files] the index of `path` among `files` under `saveDir`; -1: the torrent's folder or one inside it; -2: neither
int originIndex(const QString &p, const QString &saveDir, const QList<BundleFile> &files)
{
    const QDir dir(saveDir);
    QString top;
    for (const BundleFile &b : files) {
        if (QDir::cleanPath(dir.absoluteFilePath(b.path)) == p) return b.index;
        if (top.isEmpty() && b.path.contains(QLatin1Char('/'))) top = QDir::cleanPath(dir.absoluteFilePath(b.path.section(QLatin1Char('/'), 0, 0)));
    }
    return !top.isEmpty() && (p == top || p.startsWith(top + QLatin1Char('/'))) && QFileInfo(p).isDir() ? -1 : -2;
}
} // namespace

TorrentOrigin DownloadEngine::torrentOfPath(const QString &path) const
{
    TorrentOrigin o;
    if (path.isEmpty()) return o;
    const QString p = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    for (const Download *x : std::as_const(d->list)) {
        const DownloadRecord &r = x->record();
        if (!r.isBundle || x->torrentId().size() != 40 || r.savePath.isEmpty() || r.files.size() < 2) continue;
        const int idx = originIndex(p, QFileInfo(r.savePath).absolutePath(), r.files);
        if (idx == -2) continue;
        o.found = true;
        o.rowId = x->id();
        o.fileIndex = idx;
        o.btih = QByteArray::fromHex(x->torrentId().toLatin1());
        o.name = r.name;
        o.saveDir = QFileInfo(r.savePath).absolutePath();
        o.files = x->info().files;
        return o;
    }
    for (const Private::Origin &s : std::as_const(d->origins)) {
        if (s.claimOnly) continue;   // [ask-612] noted for EngineHost::ownClaims only
        const int idx = originIndex(p, s.saveDir, s.files);
        if (idx == -2) continue;
        o.found = true;
        o.fileIndex = idx;
        o.btih = s.btih;
        o.name = s.name;
        o.saveDir = s.saveDir;
        o.link = s.link;
        o.files = s.files;
        return o;
    }
    return o;
}

QHash<int, QPair<qint64, qint64>> DownloadEngine::unwantedFileStamps(const QString &id) const
{
    const Download *x = d->byId.value(id);
    return x ? x->unwantedFileStamps() : QHash<int, QPair<qint64, qint64>>();
}

void DownloadEngine::dropCompleteUnwanted(const QString &id, const QHash<int, QPair<qint64, qint64>> &shown)
{
    if (Download *x = d->byId.value(id)) x->askDropComplete(shown);
}

void DownloadEngine::openFile(const QString &id)
{
    if (Download *x = d->byId.value(id)) {
        const QString p = x->info().savePath;
        if (QFileInfo::exists(p)) launchFile(d->ctx.settings, p);
    }
}

void DownloadEngine::openFolder(const QString &id)
{
    if (Download *x = d->byId.value(id)) {
        const QString p = x->info().savePath;
        openContainingFolder(QFileInfo::exists(p) ? p : QFileInfo(p).absolutePath());
    }
}

QString DownloadEngine::incomingDir() const { return d->incomingDir(); }

// [iss-51] Force Reannounce
bool DownloadEngine::canForceReannounce(const QString &id, QString *why) const
{
    Download *x = d->byId.value(id);
    TorrentBackend *be = d->ctx.torrents;
    if (!x || !be || x->torrentId().isEmpty() || !be->torrents().contains(x->torrentId())) {
        if (why) why->clear();   // not a torrent: no reason to show (the entry is not offered for it)
        return false;
    }
    if (x->isPausedByUser()) {
        if (why) *why = MX_TR("it is paused");
        return false;
    }
    return true;
}

void DownloadEngine::forceReannounce(const QString &id)
{
    if (!canForceReannounce(id)) return;
    Download *x = d->byId.value(id);
    auto *a = dynamic_cast<TorrentAnnouncer *>(d->ctx.torrents);
    if (!a) return;
    QPointer<DownloadEngine> self(this);
    a->announceNow(x->torrentId(), [self, id](const AnnounceResult &r) {
        if (!self) return;
        Download *y = self->d->byId.value(id);
        if (!y) return;
        QStringList parts;
        const QString trackers = countNoun(r.trackersNow, MX_TR("tracker"));
        if (!r.found || r.paused)
            parts << MX_TR("Nothing was asked: the torrent is paused or not running");
        else if (r.trackersNow > 0 && r.dht)
            parts << MX_TR("Asked %1 and the DHT for peers now").arg(trackers);
        else if (r.trackersNow > 0)
            parts << MX_TR("Asked %1 for peers now").arg(trackers);
        else if (r.dht)
            parts << MX_TR("Asked the DHT for peers now");
        if (r.found && !r.paused && r.trackersLater > 0) {
            const qint64 s = (r.laterMs + 999) / 1000;
            const QString wait = s >= 120 ? MX_TR("%1 min").arg(QString::number((s + 59) / 60)) : MX_TR("%1 s").arg(QString::number(s));
            //: [iss-51] Force Reannounce, Transfers status line. %1: "2 trackers"; %2: "4 min". A tracker tells the
            //: shortest time it wants between two requests (its minimum interval); it is asked when that time is over
            parts << MX_TR("%1 asked when the minimum interval of the tracker is over, in %2")
                         .arg(countNoun(r.trackersLater, MX_TR("tracker")), wait);
        }
        if (r.found && !r.paused && r.trackersNow == 0 && r.trackersLater == 0 && !r.dht)
            //: [iss-51] Force Reannounce, Transfers status line: a torrent without trackers whose DHT is off (or a private torrent)
            parts << MX_TR("Nothing was asked: the torrent has no tracker and the DHT is not used for it");
        if (parts.isEmpty()) return;
        QString text = parts.first();   // one sentence of ours, so the interface translates every part
        for (qsizetype i = 1; i < parts.size(); ++i) text = MX_TR("%1; %2").arg(programText(text), programText(parts.at(i)));
        self->d->notice(y, text);
    });
}

// [iss-47] round 3: as the engine told it last (lookAtTorrents, every 2 s)
QByteArray DownloadEngine::librarySeedOf(const QString &path) const
{
    return d->seedsTold.value(QFileInfo(path).absoluteFilePath());
}

// [load-604] see engine.h
QVariantMap DownloadEngine::jobCosts(bool reset)
{
    static const char *const names[] = {"rows", "checks", "nameSearches", "partials", "offered", "torrents",
                                        "flush", "tick", "rowOffered", "rowInfo"};
    static_assert(std::size(names) == size_t(Private::JobCount));
    QVariantMap out;
    for (size_t i = 0; i < d->jobCosts.size(); ++i) {
        const Private::JobCost &c = d->jobCosts[i];
        out.insert(QLatin1String(names[i]), QVariantMap{{QStringLiteral("runs"), c.runs}, {QStringLiteral("totalNs"), c.totalNs},
                                                        {QStringLiteral("maxNs"), c.maxNs}});
    }
    if (reset) d->jobCosts = {};
    return out;
}

QVariantMap DownloadEngine::debugInfo(const QString &id) const
{
    if (Download *x = d->byId.value(id)) return x->debugInfo();
    return {};
}

// [diag-1]
QList<diag::DownloadFacts> DownloadEngine::diagFacts() const
{
    QList<diag::DownloadFacts> out;
    for (Download *x : std::as_const(d->list))
        if (!x->isFinished()) out << x->diagFacts();
    return out;
}

void DownloadEngine::setDiagnosis(const QString &id, const ShownText &text, int level)
{
    Download *x = d->byId.value(id);
    if (x && x->setDiagnosis(text, level)) d->emitNow(x);
}

int DownloadEngine::activeDownloadCount() const
{
    int n = 0;
    for (Download *x : std::as_const(d->list))
        if (x->isActive() && !x->isFinished()) ++n;
    return n;
}

void DownloadEngine::onUrlTorrentAdded(const QString &url, const QString &id)
{
    for (Download *x : std::as_const(d->list)) if (x->waitsForUrl(url)) x->onUrlTorrentAdded(url, id);
}

void DownloadEngine::onSeedReady(const QString &path, const QString &id)
{
    if (d->stopped) return;   // [kad-4] after shutdown(): see linkSeed
    const QString p = QFileInfo(path).absoluteFilePath();
    d->pendingSeeds.insert(p, id);
    d->librarySeeded.insert(p, id);   // [iss-10]
    ++d->seededGen;                   // [load-604] looked at in the next tick
    d->lastSeedsTell = 0;
    d->linkSeed(p);
    if (d->pendingSeeds.contains(p) && d->ctx.library) d->ctx.library->requestHash(p);   // not hashed yet
}

// [pubview] B2: before, only a seed made in this run was known here, so a finished download whose file a library
// seed of an earlier run offers did not count BitTorrent among its networks after a restart (librarySeeds). Only
// the note: the hash link was published when the seed was made and is kept in the database
void DownloadEngine::onSeedRestored(const QString &path, const QString &id)
{
    if (d->stopped) return;
    d->librarySeeded.insert(QFileInfo(path).absoluteFilePath(), id);
    ++d->seededGen;   // [load-604] looked at in the next tick
    d->lastSeedsTell = 0;
}

void DownloadEngine::onUrlTorrentFailed(const QString &url, const QString &error)
{
    for (Download *x : std::as_const(d->list)) if (x->waitsForUrl(url)) x->onUrlTorrentFailed(url, error);
}

// ============================================================================ [glue-2]

void DownloadEngine::findMoreSources(const QString &id)
{
    if (Download *x = d->byId.value(id)) {
        x->findMoreSources();
        d->emitNow(x);
    }
}

void DownloadEngine::enterQueue(const QString &id)
{
    if (Download *x = d->byId.value(id)) {
        x->enterQueue();
        d->rebalance();
        d->emitNow(x);
    }
}

void DownloadEngine::cancelSource(const QString &id, const QString &sourceId)
{
    if (Download *x = d->byId.value(id); x && x->removeSource(sourceId)) d->emitNow(x);
}

void DownloadEngine::setSourcePriority(const QString &id, const QString &sourceId, int priority)
{
    if (Download *x = d->byId.value(id); x && x->setSourcePriority(sourceId, priority)) d->emitNow(x, true);   // [iss-3]
}

// [iss-12] Rename... (download_rename.cpp)
bool DownloadEngine::canRenameDownload(const QString &id, QString *why) const
{
    Download *x = d->byId.value(id);
    if (!x) {
        if (why) *why = MX_TR("There is no such download.");
        return false;
    }
    return x->canRename(why);
}

bool DownloadEngine::renameDownload(const QString &id, const QString &newName, const QString &inner, QString *error)
{
    Download *x = d->byId.value(id);
    if (!x) {
        if (error) *error = MX_TR("There is no such download.");
        return false;
    }
    if (!x->rename(newName, inner, error)) return false;
    d->emitNow(x, true);
    return true;
}

bool DownloadEngine::setDownloadTarget(const QString &id, const QString &dir, const QString &name)
{
    Download *x = d->byId.value(id);
    if (!x || !x->setTarget(dir, name)) return false;
    d->emitNow(x);
    return true;
}

QString DownloadEngine::resumeDownload(const DownloadRequest &reqIn, const QString &existingFile)
{
    DownloadRequest req = reqIn;
    QString err;
    if (!resolveDownloadRequest(req, &err)) {
        qCWarning(lcEngine) << "resume: unusable request:" << err;
        emit downloadNotStarted(req.name.isEmpty() ? existingFile : req.name, err);
        return QString();
    }
    const QFileInfo fi(existingFile);
    if (!fi.isFile() || !fi.isReadable() || !fi.isWritable()) {
        qCWarning(lcEngine) << "resume: cannot use" << userText(existingFile);
        return QString();
    }
    const QString path = fi.absoluteFilePath();
    // [ui-j] the kept data of a download removed from the list: it comes back with all it knew
    if (const int k = d->keptForPath(path); k >= 0) {
        if (!req.hashes.isEmpty() && d->kept.at(k).rec.hashes.conflicts(req.hashes)) {
            emit downloadNotStarted(req.name.isEmpty() ? existingFile : req.name,
                                    MX_TR("The link is of another file than this partial download"));
            return QString();
        }
        return d->resurrect(k, &req)->id();
    }
    for (Download *x : std::as_const(d->list)) {
        const bool same = (!req.hashes.isEmpty() && x->hashes().matches(req.hashes))
                          || QFileInfo(x->info().savePath).absoluteFilePath() == path;
        if (same && !x->isFinished()) {
            qCWarning(lcEngine) << "resume: already downloading as" << x->id();
            return QString();
        }
    }
    // a torrent identity: libtorrent checks existing data itself when the file sits at its place
    if (!req.hashes.btih.isEmpty()) {
        if (req.name.isEmpty()) return QString();
        const QString dir = req.saveDir.isEmpty() ? d->incomingDir() : req.saveDir;
        const QString target = QDir(dir).filePath(req.name);
        if (QFileInfo(target).absoluteFilePath() != path) {
            if (QFileInfo::exists(target) || !QDir().mkpath(dir) || !QFile::rename(path, target)) {
                qCWarning(lcEngine) << "resume: cannot place" << userText(path) << "at" << userText(target);
                return QString();
            }
        }
        return download(req);
    }
    if (req.size <= 0 || fi.size() > req.size) {
        qCWarning(lcEngine) << "resume:" << userText(path) << "is" << fi.size() << "bytes, the download" << req.size;
        return QString();
    }
    // data = the file up to its last non-zero byte (a preallocated tail is not data); only the
    // last 16 MiB are scanned so this stays cheap on the GUI thread
    qint64 held = fi.size();
    {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            const qint64 block = 1 << 20;
            qint64 scanned = 0;
            while (held > 0 && scanned < (16LL << 20)) {
                const qint64 from = qMax<qint64>(0, held - block);
                f.seek(from);
                const QByteArray b = f.read(held - from);
                int last = int(b.size()) - 1;
                while (last >= 0 && b.at(last) == 0) --last;
                if (last >= 0) { held = from + last + 1; break; }
                held = from;
                scanned += b.size();
            }
        }
    }
    DownloadRecord r;
    r.id = newDownloadId();
    r.name = req.name.isEmpty() ? fi.fileName() : req.name;
    r.size = req.size;
    r.hashes = req.hashes;
    r.uri = req.uri.trimmed();
    r.saveDir = req.saveDir;
    r.added = QDateTime::currentDateTime();
    r.sortOrder = d->list.isEmpty() ? 0 : d->list.last()->record().sortOrder + 1;
    r.state = int(req.startPaused ? TransferState::Paused : TransferState::Queued);
    r.statusText = transferStateTyped(TransferState(r.state));
    r.done = held;
    r.engineState = engine::Download::stateForExistingFile(path, held);
    Download *x = d->adopt(r);
    x->restoreState(r.engineState);
    x->initI2pMode(d->i2pModeOf(req), false);   // [i2p-1] a file: it never becomes an open torrent when those are hidden
    if (d->ctx.settings)   // [dl-1]
        x->setOrder(d->ctx.settings->b(keys::transfers::SequentialDefault), d->ctx.settings->b(keys::transfers::FirstLastDefault), false);
    x->persist(true);
    x->addSources(req.sources, nullptr, true);
    qCInfo(lcEngine) << "resumed download" << r.id << userText(r.name) << "from" << userText(path) << "with" << held << "of" << r.size << "bytes";
    emit transferAdded(x->info());
    d->rebalance();
    return r.id;
}

QList<PartialFile> DownloadEngine::partialFiles() const
{
    QList<PartialFile> out;
    QHash<QString, QString> owner;   // absolute path → download id
    for (Download *x : std::as_const(d->list)) {
        if (x->isFinished()) continue;
        const QString p = x->info().savePath;
        if (!p.isEmpty()) owner.insert(QFileInfo(p).absoluteFilePath(), x->id());
    }
    const QDir dir(d->incompleteDir());
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Time)) {
        PartialFile pf;
        pf.path = fi.absoluteFilePath();
        pf.name = fi.fileName();
        pf.size = fi.size();
        pf.modified = fi.lastModified();
        pf.downloadId = owner.value(pf.path);
        out << pf;
    }
    // [ui-j] downloads removed with "keep the file": their data (a part file above, or the files of a
    // torrent in its save folder) with the name and the link that continue it
    for (const Private::KeptDownload &k : std::as_const(d->kept)) {
        const QString first = k.paths.value(0);
        if (!pathOnDisk(first)) continue;
        PartialFile *pf = nullptr;
        for (PartialFile &x : out)
            if (samePath(x.path) == samePath(first)) pf = &x;
        if (!pf) {
            PartialFile x;
            x.path = QFileInfo(first).absoluteFilePath();
            const QFileInfo fi(first);
            x.size = fi.isDir() ? trash::sizeOnDisk(first) : fi.size();
            x.modified = fi.lastModified();
            out << x;
            pf = &out.last();
        }
        pf->kept = true;
        pf->name = k.rec.name;
        pf->held = k.held;
        pf->total = k.rec.size;
        const QString uri = k.rec.uri.trimmed();
        if (uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) || uri.startsWith(QLatin1String("ed2k:"), Qt::CaseInsensitive)
            || uri.startsWith(QLatin1String("ed3k:file?"), Qt::CaseInsensitive))   // [ed3k-1]
            pf->link = uri;
        else if (!k.rec.hashes.btih.isEmpty() || k.rec.hashes.ed2k.isEmpty()) {
            // [ed3k-1] the link of before ed3k; a download known by its BLAKE3 root alone, which had none, the
            // ed3k:file link (13.2)
            if (!k.rec.hashes.emptyButBlake3())
                pf->link = k.rec.hashes.toMagnet(k.rec.name, k.rec.isBundle ? -1 : k.rec.size);
            else if (!k.rec.isBundle)
                pf->link = k.rec.hashes.toEd3kLink(k.rec.name, k.rec.size);
        } else
            pf->link = hash::formatEd2kLink(k.rec.name, k.rec.size, k.rec.hashes);
    }
    return out;
}

// ============================================================================ [str-1] streaming

engine::Download *DownloadEngine::downloadObject(const QString &id) const { return d->byId.value(id); }

void DownloadEngine::setNextStream(int fileIndex, const QString &cacheDir)
{
    d->nextStream = true;
    d->nextStreamFile = fileIndex;
    d->nextStreamDir = cacheDir;
}

void DownloadEngine::clearNextStream() { d->nextStream = false; }

QString DownloadEngine::streamCacheRoot() const { return QDir(d->incompleteDir()).filePath(QStringLiteral("Streams")); }

void DownloadEngine::dropStream(const QString &id)
{
    Download *x = d->byId.value(id);
    if (!x) return;
    x->stopForRemoval(false);
    d->list.removeAll(x);
    d->byId.remove(id);
    d->dirty.remove(id);
    d->lastEmit.remove(id);
    d->lastSig.remove(id);
    if (d->daoPtr) d->daoPtr->remove(id);
    for (int i = int(d->follows.size()) - 1; i >= 0; --i)
        if (d->follows.at(i).downloadId == id) d->follows.removeAt(i);
    x->deleteLater();
    qCInfo(lcEngine) << "stream" << id << "removed from the list";
    emit transferRemoved(id, false);
    d->updatePartials();
    d->requestRebalance();
}

} // namespace mx
