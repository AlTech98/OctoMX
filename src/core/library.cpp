// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/value_formats.h"
#include "core/library.h"
#include "core/publish_view.h"
#include "core/memory_watch.h"
#include "mx/background.h"
#include "core/dao.h"
#include "core/database.h"
#include "core/log.h"
#include "core/media_info.h"

#include "mx/log_text.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"
#include "mxhash/multi_hasher.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDeadlineTimer>
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QLocale>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QStandardPaths>
#include <QtCore/QUuid>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace mx {

struct Library::ScanItem {
    QString path;
    qint64 size = 0;
    qint64 mtimeMs = 0;
    bool cached = false;
    LibraryRecord rec;
};

struct Library::ScanResult {
    QList<ScanItem> items;
    QStringList dirs;
    QStringList stale;
    QStringList offline;   // [iss-47] B6 shared folders that are not there
};

struct Library::HashResult {
    QString path;
    bool ok = false;
    QString error;
    bool read = false;          // [hash-1] by a job (not from the hash cache)
    bool prompt = false;        // ... of m_promptPool
    bool busy = false;          // not read: a download is writing the file
    qint64 startedMs = 0;
    qint64 size = 0;
    qint64 mtimeMs = 0;
    FileHashes hashes;
    QList<QByteArray> ed2kParts;
    QList<QByteArray> aichParts;
    MediaInfo media;
};

namespace {

QString normPath(const QString &p)
{
    if (p.isEmpty()) return p;
    return QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(p).absoluteFilePath()));
}

// [set-1] the length of a minute for "Rescan shared folders every ... minutes"; MX_TEST_MINUTE_MS
// shortens it in the tests
int minuteMs()
{
    bool ok = false;
    const int t = qEnvironmentVariableIntValue("MX_TEST_MINUTE_MS", &ok);
    return ok && t > 0 ? t : 60 * 1000;
}

bool isUnder(const QString &path, const QString &dir)
{
    if (dir.isEmpty()) return false;
    if (path == dir) return true;
    const QString d = dir.endsWith(QLatin1Char('/')) ? dir : dir + QLatin1Char('/');
    return path.startsWith(d);
}

// [hash-1] path or a folder above it is in the set (the set can be large: every file of a torrent)
bool underAny(const QString &path, const QSet<QString> &set)
{
    if (set.isEmpty()) return false;
    for (QString p = path;;) {
        if (set.contains(p)) return true;
        const qsizetype slash = p.lastIndexOf(QLatin1Char('/'));
        if (slash < 0 || p.size() == 1) return false;
        if (slash == p.size() - 1) return false;                   // "D:/"
        p.truncate(slash == 0 || p.at(slash - 1) == QLatin1Char(':') ? slash + 1 : slash);
    }
}

// [hash-1] where a file or folder really is: links followed and, on Windows, names as they are on the
// disk (case, short names, substituted drives). Empty when it does not exist.
QString truePath(const QString &path)
{
#ifdef Q_OS_WIN
    const HANDLE h = CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), 0,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return QString();
    std::wstring buf(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), DWORD(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (n == 0 || n >= buf.size()) return QFileInfo(path).canonicalFilePath();
    QString s = QString::fromWCharArray(buf.data(), int(n));
    if (s.startsWith(QLatin1String("\\\\?\\UNC\\"))) s = QLatin1String("\\\\") + s.mid(8);
    else if (s.startsWith(QLatin1String("\\\\?\\"))) s = s.mid(4);
    return QDir::cleanPath(QDir::fromNativeSeparators(s));
#else
    return QFileInfo(path).canonicalFilePath();
#endif
}

QString joined(const QString &dir, const QString &rest)
{
    if (rest.isEmpty()) return dir;
    return dir.endsWith(QLatin1Char('/')) ? dir + rest : dir + QLatin1Char('/') + rest;
}

QList<QRegularExpression> compilePatterns(const QStringList &patterns)
{
    QList<QRegularExpression> out;
    for (const QString &p : patterns) {
        if (p.trimmed().isEmpty()) continue;
        out << QRegularExpression(QRegularExpression::wildcardToRegularExpression(p.trimmed()),
                                  QRegularExpression::CaseInsensitiveOption);
    }
    return out;
}

QString humanSize(qint64 bytes)
{
    return QLocale::c().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

void addIndex(QHash<QByteArray, QString> &idx, char kind, const QByteArray &h, const QString &path)
{
    if (!h.isEmpty()) idx.insert(kind + h, path);
}

} // namespace
QString valueFormatLibrarySize(qint64 bytes) { return humanSize(bytes); }   // mx/value_formats.h

Library::Library(Settings *settings, Database *db, QObject *parent)
    : LibraryService(parent)
    , m_settings(settings)
    , m_db(db)
    , m_dao(new LibraryDao(db))
{
    // [ui-f] once: store the new Shared File Types ids instead of the WinMX 3.53 ones (same files shared)
    const QVariant types = m_settings->value(keys::library::SharedTypes);
    if (types.isValid() && isLegacySharedTypeList(types.toStringList()))
        m_settings->setValue(keys::library::SharedTypes,
                             normalizeSharedTypeIds(types.toStringList(), m_settings->b(keys::library::ShareUnlistedTypes)));
    m_scanPool.setMaxThreadCount(1);
    // [hash-1] the threads lower themselves (mx/background.h): what Qt's priorities do not reach
    applyHashSettings();

    m_updateTimer.setSingleShot(true);
    m_updateTimer.setInterval(500);
    connect(&m_updateTimer, &QTimer::timeout, this, [this] { emit filesChanged(); emit foldersChanged(); });
    m_pushTimer.setSingleShot(true);
    m_pushTimer.setInterval(2000);
    connect(&m_pushTimer, &QTimer::timeout, this, [this] {
        QElapsedTimer t;
        t.start();
        emit sharedFilesUpdated(sharedFiles());
        // [hash-1] with 100 000 files one push takes a second of the main thread, and hashing wants one
        // every 2 s for hours
        m_pushTimer.setInterval(pushIntervalMs(t.elapsed()));
    });
    m_watchDebounce.setSingleShot(true);
    m_watchDebounce.setInterval(3000);
    connect(&m_watchDebounce, &QTimer::timeout, this, &Library::startScan);
    m_offlineTimer.setInterval(10000);   // [iss-47] B6
    connect(&m_offlineTimer, &QTimer::timeout, this, &Library::lookForOfflineRoots);
    connect(&m_rescanTimer, &QTimer::timeout, this, &Library::startScan);
    connect(&m_scanWatcher, &QFutureWatcher<ScanResult *>::finished, this, &Library::onScanDone);

    connect(m_settings, &Settings::changed, this, [this](const QString &key, const QVariant &) {
        if (!m_started || m_stopped) return;
        if (key == keys::transfers::ShareCompleted || key == keys::transfers::IncomingDir
            || key == keys::library::ExcludePatterns || key == keys::library::ShareHidden
            || key == keys::library::SharedTypes || key == keys::library::OtherExtensions
            || key == keys::library::ShareUnlistedTypes) {
            emit foldersChanged();
            startScan();
        } else if (key == keys::library::RescanIntervalMin) {
            const int min = m_settings->i(keys::library::RescanIntervalMin);
            if (min > 0) m_rescanTimer.start(min * minuteMs());
            else m_rescanTimer.stop();
        } else if (key == keys::library::HashThreads) {
            applyHashSettings();
            pumpHashQueue();
        } else if (key == keys::library::HashPaused || key == keys::library::HashGiveWay || key == keys::library::HashLimit) {
            applyHashSettings();
            m_lastProgressMs = 0;
            emitProgress(m_current);
            pumpHashQueue();
        } else if (key == keys::library::WatchFolders) {
            startScan(); // rebuilds the watcher list
        }
    });
}

void Library::applyHashSettings()
{
    const int threads = qBound(1, m_settings->i(keys::library::HashThreads), 8);
    m_hashPool.setMaxThreadCount(threads);
    m_promptPool.setMaxThreadCount(threads);
    m_gate->setPaused(m_settings->b(keys::library::HashPaused));
    m_gate->setLimit(qint64(m_settings->i(keys::library::HashLimit)) << 20);
    m_gate->setLoad(m_settings->b(keys::library::HashGiveWay) ? m_load : HashGate::Load::None);
}

void Library::setEngineLoad(HashGate::Load load)
{
    if (load == m_load) return;
    m_load = load;
    applyHashSettings();
}

QString Library::hashingNote() const
{
    if (!m_bulkRunning && m_hashQueue.isEmpty()) return QString();
    if (m_settings->b(keys::library::HashPaused)) return MX_TR("paused");
    if (!m_settings->b(keys::library::HashGiveWay)) return QString();
    if (m_load == HashGate::Load::Check) return MX_TR("slower while a download is checked");
    if (m_load == HashGate::Load::Downloads) return MX_TR("slower while downloads run");
    return QString();
}

Library::~Library()
{
    if (m_publishView)   // [pubview] no list read on a worker thread from here on
        m_publishView->stop();
    stop(5000);
    if (m_scanning) {
        m_scanWatcher.waitForFinished();
        delete m_scanWatcher.result();
    }
    delete m_dao;
}

void Library::start()
{
    if (m_started) return;
    m_started = true;
    m_stopped = false;
    m_cancel = false;
    m_gate->reset();
    applyHashSettings();
    m_db->flush();   // pending hash-cache writes of an earlier instance
    m_folders.clear();
    for (const SharedFolder &f : m_dao->folders()) {
        SharedFolder c = f;
        c.path = normPath(f.path);
        m_folders << c;
    }
    for (const QString &p : m_dao->excluded()) m_excluded.insert(normPath(p));
    // [iss-47] B6 a folder that is not there now: its cached files are kept, not offered (the scan looks again)
    QStringList offlineRoots;
    for (const SharedFolder &f : effectiveFolders())
        if (!QFileInfo(f.path).isDir()) offlineRoots << f.path;
    // seed the in-memory list from the cache so plugins get the share list immediately
    {
        QWriteLocker l(&m_lock);
        const QList<QRegularExpression> patterns = compilePatterns(m_settings->sl(keys::library::ExcludePatterns));
        for (const LibraryRecord &r : m_dao->all()) {
            // [set-1] the same rules as the scan (it used to take every cached file under a shared
            // folder: an excluded, hidden or no longer shared type was offered until the scan ended)
            if (r.hashes.ed2k.isEmpty() || r.size <= 0 || !isUnderSharedFolder(r.path, &patterns)) continue;   // [hot-603b] no empty file
            Entry e;
            e.file.path = r.path;
            e.file.name = QFileInfo(r.path).fileName().normalized(QString::NormalizationForm_C);   // [mac-1] NFC (macOS: NFD names)
            e.file.size = r.size;
            e.file.mtime = QDateTime::fromMSecsSinceEpoch(r.mtimeMs);
            e.file.type = mediaTypeForFileName(e.file.name);
            e.file.durationSec = r.durationSec;
            e.file.bitrateKbps = r.bitrateKbps;
            e.file.sampleRateHz = r.sampleRateHz;
            dropNonAudioMedia(e.file.type, &e.file.durationSec, &e.file.bitrateKbps, &e.file.sampleRateHz);
            e.file.hashes = r.hashes;
            e.file.hashed = true;
            e.file.uploadedBytes = r.uploaded;
            e.file.requests = r.requests;
            e.ed2kParts = r.ed2kParts;
            e.aichParts = r.aichParts;
            e.offline = underAny(r.path, QSet<QString>(offlineRoots.cbegin(), offlineRoots.cend()));   // [iss-47] B6
            m_entries.insert(r.path, e);
            if (!e.offline) indexEntryLocked(e);
        }
    }
    setOfflineRoots(offlineRoots);
    emitOfflineFiles();
    const int min = m_settings->i(keys::library::RescanIntervalMin);
    if (min > 0) m_rescanTimer.start(min * minuteMs());
    scheduleUpdate();
    startScan();
}

void Library::stop(int waitMs)
{
    if (m_stopped) return;
    m_stopped = true;
    m_cancel = true;
    m_gate->cancel();
    m_hashQueue.clear();
    m_promptQueue.clear();
    m_queued.clear();
    m_hashPool.clear();
    m_promptPool.clear();
    m_rescanTimer.stop();
    m_watchDebounce.stop();
    m_offlineTimer.stop();   // [iss-47]
    if (!m_hashPool.waitForDone(waitMs) || !m_promptPool.waitForDone(waitMs))
        qCWarning(lcLibrary) << "hash workers did not stop in time";
    m_scanPool.waitForDone(waitMs);
    if (m_pushTimer.isActive()) {
        m_pushTimer.stop();
        emit sharedFilesUpdated(sharedFiles());
    }
    // deliver results that were queued by workers before they stopped, then persist them
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
    m_db->flush();
    delete m_watcher;
    m_watcher = nullptr;
}

bool Library::waitIdle(int timeoutMs)
{
    QDeadlineTimer dl(timeoutMs);
    while (!dl.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (!m_scanning && !m_rescanPending && m_inFlight == 0 && m_hashQueue.isEmpty() && m_promptQueue.isEmpty())
            return true;
        QThread::msleep(5);
    }
    return false;
}

// ---------------------------------------------------------------- folders
QList<SharedFolder> Library::effectiveFolders() const
{
    QList<SharedFolder> out = m_folders;
    if (m_settings->b(keys::transfers::ShareCompleted)) {
        const QString inc = normPath(m_settings->s(keys::transfers::IncomingDir));
        bool covered = false;
        for (const SharedFolder &f : out) {
            if (f.path == inc || (f.recursive && isUnder(inc, f.path))) { covered = true; break; }
        }
        if (!covered && !inc.isEmpty()) {
            SharedFolder f;
            f.path = inc;
            f.recursive = true;
            out << f;
        }
    }
    return out;
}

bool Library::isUnderSharedFolder(const QString &path, const QList<QRegularExpression> *patterns) const
{
    // [set-1] every rule of the scan, also for files that arrive another way (a completed download
    // hashed on request, the hash cache at start): the Shared File Types, "Never share files
    // matching", hidden files and folders, unshared files and folders
    const QFileInfo fi(path);
    if (!typeAllowed(fi.fileName())) return false;   // [glue-3] Shared File Types
    const QList<QRegularExpression> own = patterns ? QList<QRegularExpression>() : compilePatterns(m_settings->sl(keys::library::ExcludePatterns));
    for (const QRegularExpression &re : patterns ? *patterns : own)
        if (re.match(fi.fileName()).hasMatch()) return false;
    const bool hidden = m_settings->b(keys::library::ShareHidden);
    for (const SharedFolder &f : effectiveFolders()) {
        if (f.recursive ? isUnder(path, f.path) : fi.absolutePath() == f.path) {
            for (const QString &ex : m_excluded)
                if (isUnder(path, ex)) return false;
            if (!hidden) {
                // the file and every folder between the shared folder and the file, as the scan
                // skips them (dot names count as hidden on every platform)
                for (QString p = path; p.size() > f.path.size() && isUnder(p, f.path); p = QFileInfo(p).absolutePath()) {
                    const QFileInfo pi(p);
                    if (pi.fileName().startsWith(QLatin1Char('.')) || pi.isHidden()) return false;
                }
            }
            return true;
        }
    }
    return false;
}

// [share-gnut] for the networks that name a file by its place below its shared folder (Soulseek)
QStringList Library::sharedFolderPaths() const
{
    QStringList out;
    for (const SharedFolder &f : effectiveFolders()) out << f.path;
    return out;
}

QList<SharedFolder> Library::folders() const
{
    QList<SharedFolder> out = effectiveFolders();
    QReadLocker l(&m_lock);
    for (SharedFolder &f : out) {
        f.offline = m_offlineRoots.contains(f.path);   // [iss-47] B6
        for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it) {
            if (!it->shared || it->offline) continue;
            if (isUnder(it.key(), f.path)) {
                ++f.fileCount;
                f.totalBytes += it->file.size;
            }
        }
    }
    return out;
}

void Library::addFolder(const QString &path, bool recursive)
{
    const QString p = normPath(path);
    if (p.isEmpty()) return;
    bool found = false;
    for (SharedFolder &f : m_folders) {
        if (f.path == p) { f.recursive = recursive; found = true; }
    }
    if (!found) {
        SharedFolder f;
        f.path = p;
        f.recursive = recursive;
        m_folders << f;
    }
    m_dao->addFolder(p, recursive);
    emit foldersChanged();
    startScan();
}

void Library::removeFolder(const QString &path)
{
    const QString p = normPath(path);
    bool removed = false;
    for (int i = m_folders.size() - 1; i >= 0; --i) {
        if (m_folders.at(i).path == p) { m_folders.removeAt(i); removed = true; }
    }
    if (removed) m_dao->removeFolder(p);
    if (m_settings->b(keys::transfers::ShareCompleted) && normPath(m_settings->s(keys::transfers::IncomingDir)) == p)
        m_settings->setValue(keys::transfers::ShareCompleted, false);
    emit foldersChanged();
    startScan();
}

void Library::rescan()
{
    startScan();
}

void Library::unshareFile(const QString &path)
{
    const QString p = normPath(path);
    if (p.isEmpty()) return;
    m_excluded.insert(p);
    m_dao->setExcluded(p, true);
    {
        QWriteLocker l(&m_lock);
        for (auto it = m_entries.begin(); it != m_entries.end();) {
            if (it->shared && isUnder(it.key(), p)) {
                unindexLocked(*it);
                it = m_entries.erase(it);
            } else {
                ++it;
            }
        }
    }
    dequeue([&](const QString &q) { return isUnder(q, p); });
    pushRemovalNow();
}

// [ui-j] deleted from the disk (Shared Files ▸ Delete File...): gone from the index at once, no exclusion
void Library::forgetPaths(const QStringList &paths)
{
    QStringList ps;
    for (const QString &x : paths)
        if (const QString p = normPath(x); !p.isEmpty()) ps << p;
    if (ps.isEmpty()) return;
    auto gone = [&ps](const QString &q) {
        for (const QString &p : ps)
            if (isUnder(q, p)) return true;
        return false;
    };
    {
        QWriteLocker l(&m_lock);
        for (auto it = m_entries.begin(); it != m_entries.end();) {
            if (it->shared && gone(it.key())) {
                unindexLocked(*it);
                it = m_entries.erase(it);
            } else {
                ++it;
            }
        }
    }
    dequeue(gone);
    pushRemovalNow();
}

// [hash-1] (the paths stayed in m_queued: shared again, they were not hashed until the next start)
void Library::dequeue(const std::function<bool(const QString &)> &gone)
{
    m_hashQueue.removeIf([&](const QString &q) {
        if (!gone(q)) return false;
        if (m_queued.remove(q)) --m_hashTotal;
        return true;
    });
    m_gate->setBulkJobs(m_bulkRunning + int(m_hashQueue.size()));
}

void Library::reshareFile(const QString &path)
{
    const QString p = normPath(path);
    if (m_excluded.remove(p)) {
        m_dao->setExcluded(p, false);
        startScan();
    }
}

QStringList Library::excludedPaths() const
{
    QStringList l = m_excluded.values();
    l.sort();
    return l;
}

// ---------------------------------------------------------------- [glue-3] types, sub folders, media
QStringList Library::sharedTypes() const
{
    const QVariant v = m_settings->value(keys::library::SharedTypes);
    if (!v.isValid() || v.isNull()) return sharedTypeIds();
    // [ui-f] the WinMX 3.53 ids of older profiles (mp3 ogg otheraudio archive) mean the new groups
    return normalizeSharedTypeIds(v.toStringList(), m_settings->b(keys::library::ShareUnlistedTypes));
}

void Library::setSharedTypes(const QStringList &typeIds)
{
    const QStringList ids = normalizeSharedTypeIds(typeIds, m_settings->b(keys::library::ShareUnlistedTypes));
    m_settings->setValue(keys::library::SharedTypes, ids);   // → rescan via Settings::changed
}

QString Library::otherExtensions() const
{
    return m_settings->s(keys::library::OtherExtensions);
}

void Library::setOtherExtensions(const QString &extensions)
{
    m_settings->setValue(keys::library::OtherExtensions, extensions.simplified());
}

bool Library::typeAllowed(const QString &fileName) const
{
    return fileMatchesSharedTypes(fileName, sharedTypes(), otherExtensions(),
                                  m_settings->b(keys::library::ShareUnlistedTypes));
}

void Library::excludeFolder(const QString &path, bool excluded)
{
    if (excluded) {
        unshareFile(path);
    } else {
        reshareFile(path);
    }
    emit foldersChanged();
}

QStringList Library::excludedFolders() const
{
    QStringList out;
    for (const QString &p : m_excluded)
        if (!QFileInfo(p).isFile()) out << p;   // directories (also ones that are gone right now)
    out.sort();
    return out;
}

QStringList Library::standardMediaFolders()
{
    QStringList out;
    const QStandardPaths::StandardLocation locs[] = {QStandardPaths::MusicLocation, QStandardPaths::MoviesLocation,
                                                     QStandardPaths::PicturesLocation, QStandardPaths::DownloadLocation};
    for (QStandardPaths::StandardLocation l : locs)
        for (const QString &p : QStandardPaths::standardLocations(l)) {
            const QString n = normPath(p);
            if (!n.isEmpty() && !out.contains(n)) out << n;
        }
    return out;
}

QStringList Library::suggestMediaFolders() const
{
    if (!m_suggestHome) return {};   // [core-5] an isolated (test / --profile) run never offers $HOME folders
    const QString home = normPath(QDir::homePath());
    QStringList out;
    for (const QString &p : standardMediaFolders()) {
        if (p == home || !QFileInfo(p).isDir()) continue;   // a missing XDG dir falls back to $HOME
        bool shared = false;
        for (const SharedFolder &f : effectiveFolders())
            if (f.path == p || (f.recursive && isUnder(p, f.path))) shared = true;
        if (!shared) out << p;
    }
    return out;
}

// ---------------------------------------------------------------- scanning
void Library::startScan()
{
    if (!m_started || m_stopped) return;
    if (m_scanning) {
        m_rescanPending = true;
        return;
    }
    m_scanning = true;
    m_scanClock.start();
    m_rescanPending = false;
    MemoryWatch::note(QStringLiteral("library scan"));   // [iss-11]
    m_current.clear();
    emitProgress(QString());
    const QList<SharedFolder> folders = effectiveFolders();
    const QSet<QString> excluded = m_excluded;
    m_scanExcluded = excluded;   // [netcol-604] onScanDone: what was unshared while it ran
    const QList<QRegularExpression> patterns = compilePatterns(m_settings->sl(keys::library::ExcludePatterns));
    const bool hidden = m_settings->b(keys::library::ShareHidden);
    const QStringList typeIds = sharedTypes();
    const QString otherExt = otherExtensions();
    const bool unlisted = m_settings->b(keys::library::ShareUnlistedTypes);
    const QString dbPath = m_db->path();
    std::atomic<bool> *cancel = &m_cancel;
    QSet<QString> busy;   // [up-1] files running downloads still write: not hashed, not shared
    {
        QReadLocker l(&m_lock);
        busy = m_busy;
    }
    m_db->flush(); // make our deferred hash results visible to the scanner's connection

    m_scanWatcher.setFuture(QtConcurrent::run(&m_scanPool, [=]() -> ScanResult * {
        background::lowerThread(background::Level::Low);
        auto *res = new ScanResult;
        QSet<QString> dirsSeen;   // [hash-1] (a list was searched for every folder)
        const QString conn = QStringLiteral("mxlib-scan-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QHash<QString, LibraryRecord> cache;
        if (!dbPath.isEmpty()) {
            QSqlDatabase db = Database::openThreadConnection(dbPath, conn);
            if (db.isValid()) cache = LibraryDao::loadAll(conn);
            db = QSqlDatabase();
            Database::closeThreadConnection(conn);
        }
        QSet<QString> seen;
        auto isExcluded = [&](const QString &p) {
            for (const QString &ex : excluded)
                if (isUnder(p, ex)) return true;
            return false;
        };
        for (const SharedFolder &folder : folders) {
            if (cancel->load()) break;
            if (!QFileInfo(folder.path).isDir()) {
                res->offline << folder.path;   // [iss-47] B6 (it used to lose every entry and cached hash below it)
                continue;
            }
            QStringList stack{folder.path};
            while (!stack.isEmpty() && !cancel->load()) {
                const QString dir = stack.takeLast();
                if (dirsSeen.contains(dir)) continue;
                dirsSeen.insert(dir);
                res->dirs << dir;
                QDir::Filters filters = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System;
                if (hidden) filters |= QDir::Hidden;
                QDirIterator it(dir, filters);
                while (it.hasNext()) {
                    it.next();
                    const QFileInfo fi = it.fileInfo();
                    const QString path = QDir::cleanPath(fi.absoluteFilePath());
                    if (isExcluded(path)) continue;
                    // dot-files count as hidden on every platform (not only where the OS says so)
                    if (!hidden && (fi.isHidden() || fi.fileName().startsWith(QLatin1Char('.')))) continue;
                    if (fi.isDir()) {
                        if (folder.recursive && !fi.isSymLink()) stack << path;
                        continue;
                    }
                    if (!fi.isFile() || !fi.isReadable()) continue;
                    if (fi.size() <= 0) continue;   // [hot-603b] an empty file is nothing to offer (an unwanted file of a torrent, often)
                    if (!fileMatchesSharedTypes(fi.fileName(), typeIds, otherExt, unlisted)) continue;   // [glue-3]
                    bool skip = false;
                    for (const QRegularExpression &re : patterns) {
                        if (re.match(fi.fileName()).hasMatch()) { skip = true; break; }
                    }
                    if (skip || seen.contains(path)) continue;
                    if (underAny(path, busy)) continue;   // [up-1] its hashes would be computed over a half-written file
                    seen.insert(path);
                    ScanItem item;
                    item.path = path;
                    item.size = fi.size();
                    item.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
                    const auto c = cache.constFind(path);
                    // [share-ed2k] B4 and from one eD2k part up (9,728,000 bytes) its part hashes: without them no
                    // hashset request is answered, and an eMule asks for the hashset before it asks for a slot
                    if (c != cache.constEnd() && c->size == item.size && c->mtimeMs == item.mtimeMs
                        && !c->hashes.ed2k.isEmpty() && (item.size < 9728000 || !c->ed2kParts.isEmpty())) {
                        item.cached = true;
                        item.rec = c.value();
                    }
                    res->items << item;
                }
            }
        }
        if (!cancel->load()) {
            const QSet<QString> offline(res->offline.cbegin(), res->offline.cend());
            for (auto it = cache.constBegin(); it != cache.constEnd(); ++it) {
                if (seen.contains(it.key()) || underAny(it.key(), offline)) continue;   // [iss-47] B6 kept for its return
                // keep cache rows of files that still exist (hashed on request, outside the shares)
                if (!QFileInfo::exists(it.key())) res->stale << it.key();
            }
        }
        return res;
    }));
}

void Library::onScanDone()
{
    ScanResult *r = m_scanWatcher.result();
    m_scanning = false;
    if (!r) return;
    if (m_stopped) {
        delete r;
        return;
    }
    QSet<QString> found;
    QStringList toQueue;
    int cachedCount = 0;
    int removed = 0;   // [net-3] files that left the shares
    int back = 0;      // [iss-47] B6 files of a folder that is there again
    const QSet<QString> offline(r->offline.cbegin(), r->offline.cend());
    // [netcol-604] unshared while the scan ran (it read the shares before): not taken back in. The file stayed shared
    // and offered until a later scan
    const QSet<QString> lateExcluded = m_excluded - m_scanExcluded;
    {
        QWriteLocker l(&m_lock);
        for (const ScanItem &item : std::as_const(r->items)) {
            if (!lateExcluded.isEmpty() && underAny(item.path, lateExcluded)) continue;
            found.insert(item.path);
            auto it = m_entries.find(item.path);
            if (it != m_entries.end() && it->file.size == item.size
                && it->file.mtime.toMSecsSinceEpoch() == item.mtimeMs) {
                it->shared = true;
                if (std::exchange(it->offline, false)) {   // [iss-47] B6 as it was: offered again, not read again
                    if (it->file.hashed) indexEntryLocked(*it);
                    ++back;
                }
                // [hash-1] not again while it is being read (a rescan during a long file queued it twice)
                // [share-ed2k] B4 also a row seeded from the cache without its eD2k part hashes (shared meanwhile)
                const bool noParts = it->file.size >= 9728000 && it->ed2kParts.isEmpty();
                if ((!it->file.hashed || noParts) && !m_queued.contains(item.path) && !m_running.contains(item.path)) toQueue << item.path;
                continue;
            }
            Entry e;
            e.file.path = item.path;
            e.file.name = QFileInfo(item.path).fileName().normalized(QString::NormalizationForm_C);   // [mac-1] NFC (macOS: NFD names)
            e.file.size = item.size;
            e.file.mtime = QDateTime::fromMSecsSinceEpoch(item.mtimeMs);
            e.file.type = mediaTypeForFileName(e.file.name);
            if (item.cached) {
                e.file.hashes = item.rec.hashes;
                e.file.hashed = true;
                e.file.durationSec = item.rec.durationSec;
                e.file.bitrateKbps = item.rec.bitrateKbps;
                e.file.sampleRateHz = item.rec.sampleRateHz;
                dropNonAudioMedia(e.file.type, &e.file.durationSec, &e.file.bitrateKbps, &e.file.sampleRateHz);
                e.file.uploadedBytes = item.rec.uploaded;
                e.file.requests = item.rec.requests;
                e.ed2kParts = item.rec.ed2kParts;
                e.aichParts = item.rec.aichParts;
                ++cachedCount;
            }
            if (it != m_entries.end()) unindexLocked(*it);
            m_entries.insert(item.path, e);
            if (e.file.hashed) indexEntryLocked(e);
            else if (m_running.contains(item.path)) m_again.insert(item.path);   // [hash-1]
            else toQueue << item.path;
        }
        for (auto it = m_entries.begin(); it != m_entries.end();) {
            if (it->shared && !found.contains(it.key()) && underAny(it.key(), offline)) {   // [iss-47] B6 kept
                if (!std::exchange(it->offline, true)) {
                    unindexLocked(*it);
                    ++removed;
                }
                ++it;
            } else if (it->shared && !found.contains(it.key())) {
                unindexLocked(*it);
                it = m_entries.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
    }
    for (const QString &p : std::as_const(toQueue)) {
        if (m_queued.contains(p)) continue;
        m_queued.insert(p);
        m_hashQueue << p;
        ++m_hashTotal;
    }
    m_dao->removeFiles(r->stale);
    updateWatcher(r->dirs);
    const QStringList offlineRoots = r->offline;   // [iss-47]
    qCInfo(lcLibrary) << "scan done:" << r->items.size() << "files," << cachedCount << "from cache,"
                      << toQueue.size() << "to hash," << r->stale.size() << "stale cache rows";
    delete r;
    m_watchDebounce.setInterval(rescanDelayMs(m_scanClock.elapsed()));   // [hash-1]
    setOfflineRoots(offlineRoots);
    emitOfflineFiles();   // [iss-47] B6 before the list that leaves them out
    if (back > 0) {
        qCInfo(lcLibrary) << "offered again:" << back << "files of shared folders that are there again";
        emit foldersChanged();
    }
    if (removed > 0 && m_started) pushRemovalNow();
    else if (back > 0 && m_started) pushRemovalNow();   // [iss-47] B6 at once, as a removal
    else scheduleUpdate();
    if (m_rescanPending) {
        startScan();
        return;
    }
    pumpHashQueue();
    if (m_inFlight == 0 && m_hashQueue.isEmpty() && m_promptQueue.isEmpty()) {
        m_hashTotal = m_hashDone = 0;
        emitProgress(QString());
        emit scanFinished();
    }
}

void Library::updateWatcher(const QStringList &dirs)
{
    if (!m_settings->b(keys::library::WatchFolders)) {
        delete m_watcher;
        m_watcher = nullptr;
        return;
    }
    if (!m_watcher) {
        m_watcher = new QFileSystemWatcher(this);
        connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_watchDebounce.start(); });
    }
    const QStringList want = dirs.mid(0, 2000);
    const QSet<QString> wantSet(want.begin(), want.end());
    const QStringList have = m_watcher->directories();
    QStringList rm;
    for (const QString &d : have)
        if (!wantSet.contains(d)) rm << d;
    if (!rm.isEmpty()) m_watcher->removePaths(rm);
    const QSet<QString> haveSet(have.begin(), have.end());
    QStringList add;
    for (const QString &d : want)
        if (!haveSet.contains(d)) add << d;
    if (!add.isEmpty()) m_watcher->addPaths(add);
}

// ---------------------------------------------------------------- hashing
QList<Library::Root> Library::realRoots() const
{
    QList<Root> out;
    for (const SharedFolder &f : effectiveFolders())
        if (const QString real = truePath(f.path); !real.isEmpty()) out << Root{f.path, real};
    return out;
}

// The path under which the scan knows this file; the path itself when it is in no shared folder.
QString Library::sharedSpelling(const QString &path) const
{
    const QString real = truePath(path);
    if (real.isEmpty()) return path;
    QString found;
    for (const Root &r : realRoots()) {
        if (!isUnder(real, r.real)) continue;
        const QString q = joined(r.path, real.mid(r.real.size() + (r.real.endsWith(QLatin1Char('/')) ? 0 : 1)));
        if (q == path) return path;
        if (found.isEmpty()) found = q;
    }
    return found.isEmpty() ? path : found;
}

void Library::announce(const SharedFile &f)
{
    const QStringList others = m_spellings.values(f.path);
    m_spellings.remove(f.path);
    emit fileHashed(f);
    for (const QString &p : others) {
        SharedFile o = f;
        o.path = p;
        o.name = QFileInfo(p).fileName().normalized(QString::NormalizationForm_C);
        emit fileHashed(o);
    }
}

void Library::requestHash(const QString &path)
{
    const QString asked = normPath(path);
    if (asked.isEmpty() || m_stopped) return;
    // [hash-1] the file may be known under another spelling (issue #16: it was read again)
    const QString p = sharedSpelling(asked);
    if (p != asked && !m_spellings.contains(p, asked)) m_spellings.insert(p, asked);
    const QFileInfo fi(p);
    {
        QReadLocker l(&m_lock);
        const auto it = m_entries.constFind(p);
        if (it != m_entries.constEnd() && it->file.hashed && it->file.size == fi.size()
            && it->file.mtime.toMSecsSinceEpoch() == fi.lastModified().toMSecsSinceEpoch()) {
            const SharedFile f = it->file;
            QMetaObject::invokeMethod(this, [this, f] { announce(f); }, Qt::QueuedConnection);
            return;
        }
    }
    // the DB hash cache (path + size + mtime): e.g. hashes the engine stored with addHashed()
    if (deliverFromCache(p, true)) {
        m_hashQueue.removeAll(p);
        m_promptQueue.removeAll(p);
        if (m_queued.remove(p)) --m_hashTotal;
        return;
    }
    m_priority.insert(p);
    if (const auto job = m_running.value(p)) {   // [hash-1] it is being read right now: not a second time
        m_gate->promote(*job);
        return;
    }
    m_hashQueue.removeAll(p);
    if (!m_promptQueue.contains(p)) m_promptQueue << p;
    if (!m_queued.contains(p)) {
        m_queued.insert(p);
        ++m_hashTotal;
    }
    pumpHashQueue();
}

bool Library::deliverFromCache(const QString &p, bool priority)
{
    const QFileInfo fi(p);
    LibraryRecord rec;
    m_db->flush();   // [hash-1] hashes stored a moment ago
    if (!fi.exists() || !m_dao->lookup(p, fi.size(), fi.lastModified().toMSecsSinceEpoch(), &rec) || rec.hashes.ed2k.isEmpty())
        return false;
    HashResult r;
    r.path = p;
    r.ok = true;
    r.size = rec.size;
    r.mtimeMs = rec.mtimeMs;
    r.hashes = rec.hashes;
    r.ed2kParts = rec.ed2kParts;
    r.aichParts = rec.aichParts;
    r.media.durationSec = rec.durationSec;
    r.media.bitrateKbps = rec.bitrateKbps;
    r.media.sampleRateHz = rec.sampleRateHz;
    dropNonAudioMedia(mediaTypeForFileName(p), &r.media.durationSec, &r.media.bitrateKbps, &r.media.sampleRateHz);
    if (priority) m_priority.insert(p);
    ++m_inFlight;
    ++m_hashTotal;
    QMetaObject::invokeMethod(this, [this, r] { onHashed(r); }, Qt::QueuedConnection);
    return true;
}

void Library::addHashed(const QString &path, const FileHashes &hashes, const QList<QByteArray> &ed2kParts,
                        const QList<QByteArray> &aichParts)
{
    const QString p = m_stopped ? normPath(path) : sharedSpelling(normPath(path));
    const QFileInfo fi(p);
    if (p.isEmpty() || !fi.isFile() || hashes.ed2k.isEmpty() || m_stopped) {
        requestHash(path);
        return;
    }
    LibraryRecord rec;
    rec.path = p;
    rec.size = fi.size();
    rec.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    rec.hashes = hashes;
    rec.hashes.btih.clear();
    rec.hashes.btFileIndex = -1;
    rec.ed2kParts = ed2kParts;
    rec.aichParts = aichParts;
    rec.hashedAt = QDateTime::currentDateTime();
    m_dao->store(rec);
    m_db->flush();   // visible to requestHash() below and to the scanner's own connection
    m_storedAside.insert(p);
    requestHash(path);
}

void Library::pumpHashQueue()
{
    if (m_stopped) return;
    while (m_promptRunning < m_promptPool.maxThreadCount() && !m_promptQueue.isEmpty()) {
        const QString path = m_promptQueue.takeFirst();
        m_queued.remove(path);
        startHashJob(path, true);
    }
    // [hash-1] one job per thread: a job never waits in the pool behind a paused one
    while (m_bulkRunning < m_hashPool.maxThreadCount() && !m_hashQueue.isEmpty()
           && !m_settings->b(keys::library::HashPaused)) {
        const QString path = m_hashQueue.takeFirst();
        m_queued.remove(path);
        // stored while the scan that queued it was running (addHashed)
        if (m_storedAside.remove(path) && deliverFromCache(path, m_priority.contains(path))) {
            --m_hashTotal;   // deliverFromCache counted it again
            continue;
        }
        startHashJob(path, false);
    }
    m_gate->setBulkJobs(m_bulkRunning + int(m_hashQueue.size()));   // [lt-1] torrents of the shares come after them
}

void Library::startHashJob(const QString &path, bool prompt)
{
    ++m_inFlight;
    auto job = std::make_shared<HashGate::Job>();
    job->prompt = prompt;
    m_running.insert(path, job);
    if (prompt) m_gate->setPromptJobs(++m_promptRunning);
    else ++m_bulkRunning;
    m_current = QFileInfo(path).fileName();
    emitProgress(m_current);
    (prompt ? m_promptPool : m_hashPool).start([this, path, job, prompt] {
        background::lowerThread(prompt ? background::Level::Low : background::Level::Idle);
        HashResult r = hashNow(path, *job);
        r.read = true;
        r.prompt = prompt;
        QMetaObject::invokeMethod(this, [this, r] { onHashed(r); }, Qt::QueuedConnection);
    });
}

// On a hashing thread.
Library::HashResult Library::hashNow(const QString &path, const HashGate::Job &job)
{
    HashResult r;
    r.path = path;
    r.error = QStringLiteral("cancelled");
    if (m_gate->mustWait(job) && !m_gate->wait(job)) return r;
    if (!job.prompt && isBusy(path)) {   // [hash-1] hashes of a file that is being written are worthless: not read at all
        r.busy = true;
        r.error = MX_TR("a download is writing it");
        return r;
    }
    ++m_hashRuns;
    {   // [set-1] files hashed at the same time (library/hashThreads), for the tests
        const int now = ++m_hashingNow;
        int peak = m_hashPeak.load();
        while (now > peak && !m_hashPeak.compare_exchange_weak(peak, now)) {}
    }
    struct Done { std::atomic<int> &n; ~Done() { --n; } } done{m_hashingNow};

    constexpr qint64 Block = 2 * 1024 * 1024;
    QElapsedTimer clock;
    clock.start();
    r.startedMs = QDateTime::currentMSecsSinceEpoch();
    const QFileInfo before(path);
    r.size = before.size();
    r.mtimeMs = before.lastModified().toMSecsSinceEpoch();
    hash::MultiHasher h(hash::MultiHasher::Default);
    background::Reader in(Block);
    QByteArray buf(Block, Qt::Uninitialized);
    if (!in.open(path)) {
        r.error = in.errorString();
        return r;
    }
    for (;;) {
        if (m_cancel.load(std::memory_order_relaxed)) return r;
        if (m_gate->mustWait(job)) {   // paused for a while: the file is not held open meanwhile
            const qint64 at = in.offset();
            in.close();
            if (!m_gate->wait(job)) return r;
            clock.start();
            if (!in.open(path, at)) {
                r.error = in.errorString();
                return r;
            }
        }
        const qint64 n = in.read(buf.data());
        const qint64 readUs = clock.nsecsElapsed() / 1000;
        if (n < 0) {
            r.error = in.errorString();
            return r;
        }
        if (n == 0) break;
        h.update(buf.constData(), n);
        if (!m_gate->pace(job, n, clock.nsecsElapsed() / 1000, readUs)) return r;
        clock.start();
    }
    in.close();
    h.finish();
    const QFileInfo after(path);
    if (after.size() != r.size || after.lastModified().toMSecsSinceEpoch() != r.mtimeMs) {
        r.error = MX_TR("file changed while hashing");
        return r;
    }
    // every file costs the main thread a moment (its row in the database, the progress): thousands of small
    // ones a second took a quarter of it. At most 500 a second
    m_gate->pace(job, 0, 0, 2000);
    r.ok = true;
    r.error.clear();
    r.hashes = h.hashes();
    r.ed2kParts = h.ed2kPartHashes();
    r.aichParts = h.aichPartHashes();
    if (mediaTypeForFileName(path) == MediaType::Audio) r.media = readMediaInfo(path);
    return r;
}

void Library::store(const HashResult &r)
{
    LibraryRecord rec;
    rec.path = r.path;
    rec.size = r.size;
    rec.mtimeMs = r.mtimeMs;
    rec.hashes = r.hashes;
    rec.ed2kParts = r.ed2kParts;
    rec.aichParts = r.aichParts;
    rec.durationSec = r.media.durationSec;
    rec.bitrateKbps = r.media.bitrateKbps;
    rec.sampleRateHz = r.media.sampleRateHz;
    rec.hashedAt = QDateTime::currentDateTime();
    m_dao->store(rec);
}

void Library::onHashed(const HashResult &r)
{
    --m_inFlight;
    if (r.read) {
        m_running.remove(r.path);
        if (r.prompt) m_gate->setPromptJobs(--m_promptRunning);
        else --m_bulkRunning;
    }
    if (!r.ok && r.read && !r.prompt && !m_stopped && m_priority.contains(r.path)) {
        // [hash-1] asked for while the shares' own job was at it, and that one gave nothing (the file was
        // being written then): read for the one who asked
        startHashJob(r.path, true);
        return;
    }
    ++m_hashDone;
    const bool priority = m_priority.remove(r.path);
    if (m_again.remove(r.path) && !r.ok && !m_stopped && !r.busy && !m_queued.contains(r.path)) {
        // [hash-1] a scan found a newer version of the file while the old one was read
        m_queued.insert(r.path);
        m_hashQueue << r.path;
        ++m_hashTotal;
    }
    if (r.busy || (r.ok && !priority && isBusy(r.path))) {
        // [up-1] queued before a download started writing it: hashes of a changing file are worthless
        qCInfo(lcLibrary) << "not sharing" << userText(r.path) << ": a download is still writing it";
        // [hash-1] unless nothing has written it yet (a torrent added for a file that is complete): every
        // write from now on changes its time, so these hashes are kept for exactly the file that was read
        if (r.ok && r.read && r.mtimeMs < r.startedMs - 2000) {
            store(r);
            m_storedAside.insert(r.path);
        }
    } else if (r.ok) {   // also while stopping: finished work is still worth caching
        SharedFile file;
        bool keep = false;
        {
            QWriteLocker l(&m_lock);
            auto it = m_entries.find(r.path);
            if (it == m_entries.end() && priority) {
                Entry e;
                e.file.path = r.path;
                e.file.name = QFileInfo(r.path).fileName().normalized(QString::NormalizationForm_C);   // [mac-1] NFC (macOS: NFD names)
                e.file.type = mediaTypeForFileName(e.file.name);
                e.shared = isUnderSharedFolder(r.path);
                it = m_entries.insert(r.path, e);
            } else if (it != m_entries.end() && priority && !it->shared) {
                it->shared = isUnderSharedFolder(r.path);
            }
            if (it != m_entries.end()) {
                unindexLocked(*it);
                it->file.size = r.size;
                it->file.mtime = QDateTime::fromMSecsSinceEpoch(r.mtimeMs);
                it->file.hashes = r.hashes;
                it->file.hashed = true;
                it->file.durationSec = r.media.durationSec;
                it->file.bitrateKbps = r.media.bitrateKbps;
                it->file.sampleRateHz = r.media.sampleRateHz;
                it->ed2kParts = r.ed2kParts;
                it->aichParts = r.aichParts;
                if (!it->offline) indexEntryLocked(*it);   // [iss-47] B6
                file = it->file;
                keep = true;
            }
        }
        if (keep || priority) {
            store(r);
            announce(file);
        }
    } else if (!r.ok && !m_cancel) {
        qCInfo(lcLibrary) << "could not hash" << userText(r.path) << r.error;
        if (priority) {
            SharedFile f;
            f.path = r.path;
            f.name = QFileInfo(r.path).fileName().normalized(QString::NormalizationForm_C);   // [mac-1] NFC (macOS: NFD names)
            announce(f); // hashed == false tells the requester it failed
        }
    }
    const bool idle = m_inFlight == 0 && m_hashQueue.isEmpty() && m_promptQueue.isEmpty();
    scheduleUpdate(priority || idle);
    if (idle) {
        const int total = m_hashTotal;
        m_hashTotal = m_hashDone = 0;
        m_current.clear();
        if (!m_scanning) {
            emit scanProgress(total, total, QString());
            emit scanFinished();
        }
    } else {
        emitProgress(m_current);
    }
    pumpHashQueue();
}

void Library::emitProgress(const QString &current)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!current.isEmpty() && now - m_lastProgressMs < 200) return;
    m_lastProgressMs = now;
    emit scanProgress(m_hashDone, m_hashTotal, current);
}

bool Library::isScanning() const
{
    return m_scanning || m_inFlight > 0 || !m_hashQueue.isEmpty() || !m_promptQueue.isEmpty();
}

QString Library::scanStatus() const
{
    if (hashingNote() == QLatin1String("paused"))
        return MX_TR("Hashing paused at %1 of %2").arg(QString::number(m_hashDone), QString::number(m_hashTotal));
    if (m_inFlight > 0 || !m_hashQueue.isEmpty() || !m_promptQueue.isEmpty())
        return MX_TR("Hashing %1 of %2: %3").arg(QString::number(qMin(m_hashDone + 1, m_hashTotal)), QString::number(m_hashTotal), outsideText(m_current));
    if (m_scanning) return MX_TR("Scanning shared folders...");
    return MX_TR("Sharing %1 (%2)").arg(countNoun(fileCount(), MX_TR("file")), humanSize(totalBytes()));
}

// [net-3] additions wait for the next push (at most one every 2 s); a removal is sent at once, so
// no network goes on offering a file that is no longer shared
void Library::pushRemovalNow()
{
    if (!m_updateTimer.isActive()) m_updateTimer.start();
    m_pushTimer.stop();
    emit sharedFilesUpdated(sharedFiles());
    m_pushTimer.start();   // the next push (additions) not before 2 s
}

void Library::scheduleUpdate(bool soon)
{
    if (!m_updateTimer.isActive()) m_updateTimer.start();
    // at most one push per 2 s, fewer when one takes long [hash-1]; soon: the last one of a series, or a
    // file somebody waited for
    if (!m_pushTimer.isActive()) m_pushTimer.start(soon ? qMin(2000, m_pushTimer.interval()) : m_pushTimer.interval());
    else if (soon && m_pushTimer.remainingTime() > 2000) m_pushTimer.start(2000);
}

// ---------------------------------------------------------------- index
void Library::indexEntryLocked(const Entry &e)
{
    const FileHashes &h = e.file.hashes;
    addIndex(m_index, 'e', h.ed2k, e.file.path);
    addIndex(m_index, 'a', h.aich, e.file.path);
    addIndex(m_index, 's', h.sha1, e.file.path);
    addIndex(m_index, 't', h.tth, e.file.path);
    addIndex(m_index, '2', h.sha256, e.file.path);
    addIndex(m_index, 'm', h.md5, e.file.path);
}

void Library::unindexLocked(const Entry &e)
{
    const FileHashes &h = e.file.hashes;
    const std::pair<char, const QByteArray *> kinds[] = {{'e', &h.ed2k}, {'a', &h.aich}, {'s', &h.sha1},
                                                         {'t', &h.tth}, {'2', &h.sha256}, {'m', &h.md5}};
    for (const auto &k : kinds) {
        if (k.second->isEmpty()) continue;
        const QByteArray key = k.first + *k.second;
        const auto it = m_index.constFind(key);
        if (it != m_index.constEnd() && it.value() == e.file.path) m_index.remove(key);
    }
}

QString Library::findPathLocked(const FileHashes &h) const
{
    const std::pair<char, const QByteArray *> kinds[] = {{'e', &h.ed2k}, {'s', &h.sha1}, {'t', &h.tth},
                                                         {'2', &h.sha256}, {'a', &h.aich}, {'m', &h.md5}};
    for (const auto &k : kinds) {
        if (k.second->isEmpty()) continue;
        const auto it = m_index.constFind(k.first + *k.second);
        if (it == m_index.constEnd()) continue;
        const auto e = m_entries.constFind(it.value());
        if (e != m_entries.constEnd() && e->shared && e->file.hashes.matches(h) && !hiddenLocked(*e)) return it.value();
    }
    return QString();
}

// [iss-47] B6 ---------------------------------------------------------------- shared folders that are not there
QStringList Library::offlineFiles() const
{
    QStringList out;
    QReadLocker l(&m_lock);
    for (const Entry &e : m_entries)
        if (e.shared && e.offline && e.file.hashed) out << e.file.path;
    std::sort(out.begin(), out.end());
    return out;
}

void Library::setOfflineRoots(const QStringList &roots)
{
    if (roots != m_offlineRoots) {
        if (!roots.isEmpty() || !m_offlineRoots.isEmpty())
            qCInfo(lcLibrary) << "shared folders not there now:" << roots.size();
        m_offlineRoots = roots;
        emit foldersChanged();
    }
    if (m_offlineRoots.isEmpty()) m_offlineTimer.stop();
    else if (!m_offlineTimer.isActive() && m_started && !m_stopped) m_offlineTimer.start();
}

void Library::emitOfflineFiles()
{
    QStringList now = offlineFiles();
    if (now == m_offlineSent) return;
    m_offlineSent = now;
    emit offlineFilesChanged(now);
}

// one of them is there again: the scan takes its files back (asked on the scan's thread: looking at a network drive
// that does not answer can hang, and the scan would wait for it anyway)
void Library::lookForOfflineRoots()
{
    if (m_offlineLooking || m_scanning || m_offlineRoots.isEmpty() || !m_started || m_stopped) return;
    m_offlineLooking = true;
    const QStringList roots = m_offlineRoots;
    QPointer<Library> self(this);
    m_scanPool.start([self, roots] {
        bool any = false;
        for (const QString &r : roots)
            if (QFileInfo(r).isDir()) any = true;
        QMetaObject::invokeMethod(qApp, [self, any] {
            if (!self) return;
            self->m_offlineLooking = false;
            if (any && !self->m_stopped) self->startScan();
        }, Qt::QueuedConnection);
    });
}

bool Library::busyLocked(const QString &path) const
{
    return underAny(path, m_busy);
}

bool Library::isBusy(const QString &path) const
{
    QReadLocker l(&m_lock);
    return busyLocked(normPath(path));
}

void Library::setBusyPaths(const QSet<QString> &paths)
{
    QSet<QString> norm;
    // [hash-1] and as the shares spell it: a torrent saved through a link to a shared folder writes shared files
    const QList<Root> roots = realRoots();
    QHash<QString, QString> dirs;   // folder -> where it really is (a torrent: many files in few folders)
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    QHash<QString, QHash<QString, QString>> names;   // folder -> its entries, by name in lower case
#endif
    for (const QString &path : paths) {
        const QString p = normPath(path);
        if (p.isEmpty()) continue;
        norm.insert(p);
        const qsizetype slash = p.lastIndexOf(QLatin1Char('/'));
        const QString dir = p.left(qMax<qsizetype>(slash, 0));
        if (dir.isEmpty()) continue;
        auto d = dirs.constFind(dir);
        if (d == dirs.constEnd()) d = dirs.insert(dir, truePath(dir));
        if (d->isEmpty()) continue;
        QString name = p.mid(slash + 1);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        {   // names are found in any case here: take the one on the disk
            auto n = names.find(*d);
            if (n == names.end()) {
                n = names.insert(*d, {});
                for (const QString &e : QDir(*d).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
                    n->insert(e.normalized(QString::NormalizationForm_C).toCaseFolded(), e);
            }
            name = n->value(name.normalized(QString::NormalizationForm_C).toCaseFolded(), name);
        }
#endif
        const QString real = joined(*d, name);
        for (const Root &r : roots)
            if (isUnder(real, r.real)) norm.insert(joined(r.path, real.mid(r.real.size() + (r.real.endsWith(QLatin1Char('/')) ? 0 : 1))));
    }
    bool released = false, hidden = false;
    {
        QWriteLocker l(&m_lock);
        if (norm == m_busy) return;
        for (const QString &p : std::as_const(m_busy))
            if (!norm.contains(p)) released = true;
        // [ver-1] a shared file that became busy (a finished download found damaged by Verify File):
        // every network stops offering it at once, as for an unshared file
        const QSet<QString> added = QSet<QString>(norm).subtract(m_busy);
        for (auto it = m_entries.constBegin(); !added.isEmpty() && it != m_entries.constEnd() && !hidden; ++it)
            if (it->shared && underAny(it.key(), added)) hidden = true;
        m_busy = norm;
    }
    if (hidden && m_started) pushRemovalNow();
    else scheduleUpdate();   // the lists the networks see change at once (busy entries are left out)
    // a download that finished (or was removed and left its file): look at the folder again soon,
    // so the file is hashed as a whole and shared (the engine also asks for the hash on completion)
    if (released && m_started && !m_stopped) m_watchDebounce.start();
}

// ---------------------------------------------------------------- LibraryService lists
QList<SharedFile> Library::files(const QString &folder) const
{
    const QString f = folder.isEmpty() ? QString() : normPath(folder);
    QList<SharedFile> out;
    QReadLocker l(&m_lock);
    out.reserve(m_entries.size());
    m_listed += m_entries.size();
    for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it) {
        if (!it->shared || hiddenLocked(*it)) continue;
        if (!f.isEmpty() && !isUnder(it.key(), f)) continue;
        out << it->file;
    }
    std::sort(out.begin(), out.end(), [](const SharedFile &a, const SharedFile &b) { return a.path < b.path; });
    return out;
}

QList<MemoryUse> Library::memoryUse() const
{
    QReadLocker l(&m_lock);
    qint64 parts = 0, names = 0;
    for (const Entry &e : m_entries) {
        parts += e.ed2kParts.size() + e.aichParts.size();
        names += e.file.name.size() + e.file.path.size();
    }
    // an entry: the record, its hashes and tags (~700 bytes) and the two strings; a block hash ~64 bytes
    return {{QStringLiteral("library files"), qint64(m_entries.size()), qint64(m_entries.size()) * 700 + names * 2},
            {QStringLiteral("library block hashes"), parts, parts * 64},
            {QStringLiteral("files waiting to be hashed"), qint64(m_queued.size()), qint64(m_queued.size()) * 200}};
}

int Library::fileCount() const
{
    QReadLocker l(&m_lock);
    int n = 0;
    for (const Entry &e : m_entries)
        if (e.shared && !hiddenLocked(e)) ++n;
    return n;
}

qint64 Library::totalBytes() const
{
    QReadLocker l(&m_lock);
    qint64 n = 0;
    for (const Entry &e : m_entries)
        if (e.shared && !hiddenLocked(e)) n += e.file.size;
    return n;
}

// ---------------------------------------------------------------- LibraryAccess
QList<SharedFile> Library::sharedFiles() const
{
    QList<SharedFile> out;
    QReadLocker l(&m_lock);
    m_listed += m_entries.size();
    for (const Entry &e : m_entries)
        if (e.shared && e.file.hashed && !hiddenLocked(e)) out << e.file;
    return out;
}

// [pubview]
QList<PublishInfo> Library::publishInfo(const QString &path) const
{
    return m_publishView ? m_publishView->forPath(path) : QList<PublishInfo>();
}

QList<PublishTotals> Library::folderPublishInfo(const QString &folder) const
{
    return m_publishView ? m_publishView->totals(folder) : QList<PublishTotals>();
}

QDateTime Library::folderPublishCountedAt(const QString &folder) const
{
    return m_publishView ? m_publishView->countedAt(folder) : QDateTime();
}

void Library::setPublishView(PublishView *view)
{
    if (m_publishView)
        disconnect(m_publishView, nullptr, this, nullptr);
    m_publishView = view;
    if (view)
        connect(view, &PublishView::totalsReady, this, &LibraryService::publishTotalsReady);
}

bool Library::sharedFileAt(const QString &path, SharedFile *out) const
{
    const QString key = normPath(path);
    QReadLocker l(&m_lock);
    const auto it = m_entries.constFind(key);
    // what files() lists (shared, not written by a download), compared the way callers spelled it
    if (it == m_entries.constEnd() || !it->shared || hiddenLocked(*it) || QFileInfo(it->file.path).absoluteFilePath() != path)
        return false;
    if (out) *out = it->file;
    return true;
}

bool Library::findByHash(const FileHashes &h, SharedFile *out) const
{
    PartialFinder finder;
    {
        QReadLocker l(&m_lock);
        const QString p = findPathLocked(h);
        if (!p.isEmpty()) {
            if (out) *out = m_entries.value(p).file;
            return true;
        }
        finder = m_partialFinder;
    }
    return finder ? finder(h, out) : false;
}

QByteArray Library::read(const FileHashes &h, qint64 offset, qint64 length)
{
    QString path;
    PartialReader reader;
    {
        QReadLocker l(&m_lock);
        path = findPathLocked(h);
        reader = m_partialReader;
    }
    if (path.isEmpty()) return reader ? reader(h, offset, length) : QByteArray();
    if (offset < 0 || length <= 0) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (offset >= f.size()) return {};
    if (!f.seek(offset)) return {};
    return f.read(qMin<qint64>(length, 64 * 1024 * 1024));
}

QList<QByteArray> Library::ed2kPartHashes(const FileHashes &h) const
{
    PartialDetails details;
    {
        QReadLocker l(&m_lock);
        const QString p = findPathLocked(h);
        if (!p.isEmpty()) return m_entries.value(p).ed2kParts;
        details = m_partialDetails;
    }
    // [up-1] a running download: only the trusted set its own parts are checked against
    QList<QByteArray> parts;
    if (details && details(h, nullptr, &parts)) return parts;
    return {};
}

bool Library::partialRanges(const FileHashes &h, QList<QPair<qint64, qint64>> *have) const
{
    PartialDetails details;
    {
        QReadLocker l(&m_lock);
        if (!findPathLocked(h).isEmpty()) return false;   // a complete shared file
        details = m_partialDetails;
    }
    return details && details(h, have, nullptr);
}

void Library::setPartialDetails(PartialDetails details)
{
    QWriteLocker l(&m_lock);
    m_partialDetails = std::move(details);
}

// [share-ed2k] round 2
void Library::setPartialLister(PartialLister lister)
{
    QWriteLocker l(&m_lock);
    m_partialLister = std::move(lister);
}

QList<SharedFile> Library::partialShares() const
{
    PartialLister lister;
    {
        QReadLocker l(&m_lock);
        lister = m_partialLister;
    }
    QList<SharedFile> out;
    if (!lister) return out;
    for (const SharedFile &f : lister()) {
        QReadLocker l(&m_lock);
        if (findPathLocked(f.hashes).isEmpty()) out << f;   // a complete shared file is not a partial one
    }
    return out;
}

QList<QByteArray> Library::aichPartHashes(const FileHashes &h) const
{
    QReadLocker l(&m_lock);
    const QString p = findPathLocked(h);
    return p.isEmpty() ? QList<QByteArray>() : m_entries.value(p).aichParts;
}

void Library::recordUpload(const FileHashes &h, qint64 bytes)
{
    QString path;
    {
        QWriteLocker l(&m_lock);
        path = findPathLocked(h);
        if (path.isEmpty()) return;
        Entry &e = m_entries[path];
        e.file.uploadedBytes += bytes;
        e.file.requests += 1;
    }
    m_dao->addUpload(path, bytes);
    scheduleUpdate();
}

void Library::setPartialProvider(PartialFinder finder, PartialReader reader)
{
    QWriteLocker l(&m_lock);
    m_partialFinder = std::move(finder);
    m_partialReader = std::move(reader);
}

// [iss-12] see library.h
QList<QPair<QString, QString>> Library::renamePaths(const QString &fromIn, const QString &toIn)
{
    const QString from = normPath(fromIn), to = normPath(toIn);
    QList<QPair<QString, QString>> moves;
    if (from.isEmpty() || to.isEmpty() || from == to) return moves;
    auto moved = [&](const QString &p) { return to + p.mid(from.size()); };
    {
        QWriteLocker l(&m_lock);
        QStringList keys;
        for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it)
            if (isUnder(it.key(), from)) keys << it.key();
        for (const QString &k : std::as_const(keys)) {
            Entry e = m_entries.take(k);
            unindexLocked(e);
            const QString np = moved(k);
            if (auto old = m_entries.find(np); old != m_entries.end()) {   // an entry of a file that was there once
                unindexLocked(*old);
                m_entries.erase(old);
            }
            e.file.path = np;
            e.file.name = QFileInfo(np).fileName().normalized(QString::NormalizationForm_C);   // [mac-1]
            e.file.type = mediaTypeForFileName(e.file.name);
            if (e.file.hashed) indexEntryLocked(e);
            m_entries.insert(np, e);
            moves << qMakePair(k, np);
        }
        for (auto it = m_spellings.begin(); it != m_spellings.end();)   // asked for under another spelling: no longer
            it = isUnder(it.key(), from) ? m_spellings.erase(it) : std::next(it);
    }
    // waiting to be hashed under the old name: under the new one
    auto requeue = [&](QStringList &q) {
        for (QString &p : q)
            if (isUnder(p, from)) p = moved(p);
    };
    requeue(m_hashQueue);
    requeue(m_promptQueue);
    for (QSet<QString> *set : {&m_queued, &m_priority, &m_storedAside}) {
        QStringList in;
        for (const QString &p : std::as_const(*set))
            if (isUnder(p, from)) in << p;
        for (const QString &p : std::as_const(in)) {
            set->remove(p);
            set->insert(moved(p));
        }
    }
    QList<QPair<QString, QString>> rows = moves;
    if (rows.isEmpty()) rows << qMakePair(from, to);   // a cached row of a file that is not listed (not shared)
    m_dao->renameFiles(rows);
    qCInfo(lcLibrary) << "renamed on the disk:" << userText(from) << "->" << userText(to) << "," << moves.size() << "shared files follow without hashing";
    if (!moves.isEmpty() && m_started) pushRemovalNow();   // the old name leaves every network at once
    return moves;
}

} // namespace mx
