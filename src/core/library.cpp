// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/value_formats.h"
#include "core/library.h"
#include "core/profile_sweep.h"
#include "mx/file_fate.h"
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
#include <QtCore/QJsonDocument>
#include <QtCore/QLocale>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QScopeGuard>
#include <QtCore/QStandardPaths>
#include <QtCore/QThread>
#include <QtCore/QUuid>

#include <chrono>
#include <mutex>
#include <optional>
#include <thread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <sys/stat.h>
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
    // [net-611] folders with choices and unshared paths that are really deleted (on a drive that is there); the
    // identity of each folder with choices that is there; of the folders walked, when one with choices is deleted
    QStringList gone;
    QHash<QString, QString> ids;
    QHash<QString, QString> dirIds;   // identity -> folder
    bool walked = false;              // not cut short (a folder may have been unreadable or empty: see complete)
    QHash<QString, QString> drives;   // shared folder that is there -> its drive now (mx::storageRootOf)
    // [audit-611] complete: not cut short, every folder could be read, no shared folder lost all of its files at once
    // (a disk not mounted: an empty mount point). Only a complete scan forgets what is not shared any more.
    bool complete = false;
    QStringList unknown;   // folders whose files are not known now: unreadable
    QList<SharedFile> missing;   // cached files missing below a shared folder (90 days: awayFiles())
    QString gap;           // why not (no names)
    int stamped = 0, expired = 0;   // hash cache rows of files outside the shares: stamped now, gone after 90 days
};

struct Library::HashResult {
    QString path;
    bool ok = false;
    QString error;
    bool read = false;          // [hash-1] by a job (not from the hash cache)
    bool prompt = false;        // ... of m_promptPool
    bool busy = false;          // not read: a download is writing the file
    bool changed = false;       // [net-612] its size or time changed while it was read
    bool gone = false;          // [mine-614k] not opened, and not there (looked at on the job's thread)
    qint64 startedMs = 0;
    qint64 startedMono = 0;     // [mine-614j] the same moment on monoMs() (compared with the release, not with file times)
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
// [mine-614j] a clock that never steps back (the wall clock can: the network time, the user): when a path was let go
// of, when a scan started, when a reading began are compared on it
qint64 monoMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int minuteMs()
{
    bool ok = false;
    const int t = qEnvironmentVariableIntValue("MX_TEST_MINUTE_MS", &ok);
    return ok && t > 0 ? t : 60 * 1000;
}

// [mine-614k] how long a file a download let go of stays held while its readings are refused: five minutes, as
// mine-614b holds a file let go of when no scan comes. A virus scanner or a backup lets go of a file within seconds;
// longer, it is taken for one that cannot be read (hidden, and the next scan decides). On Windows a file another
// program keeps open without sharing is not told apart from a file without read rights: this ends its hold
qint64 refusedHoldMs()
{
    return 5 * qint64(minuteMs());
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

// [frag-611] OctoMX's own work files beside the downloads, never shared (also when hidden files are, whatever the user's
// patterns): a file a drop sets aside while libtorrent comes back (".<name>.octomx-<mark>", bt_drop.cpp) and the copy of
// a durable write (".<name>.octomx-copy", durable_file.cpp)
bool octomxWorkFile(const QString &name)
{
    static const QRegularExpression re(QStringLiteral("^\\..+\\.octomx-(copy|[0-9a-f]{8})$"), QRegularExpression::CaseInsensitiveOption);
    return re.match(name).hasMatch();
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

// every path that holds the content: one of two copies that leaves must not take the other one's hashes along
// [net-611] the folder above ("/a/b" -> "/a" -> "/"; "C:/a" -> "C:/"); empty above the top
QString parentDir(const QString &p)
{
    if (p.isEmpty() || p == QLatin1String("/") || (p.size() == 3 && p.endsWith(QLatin1String(":/")))) return QString();
    const qsizetype slash = p.lastIndexOf(QLatin1Char('/'));
    if (slash < 0) return QString();
    if (slash == 0) return QStringLiteral("/");
    if (p.at(slash - 1) == QLatin1Char(':')) return p.left(slash + 1);
    return p.left(slash);
}

// [net-611] a folder's identity on its volume, the same after a rename or a move on that volume: device and inode,
// on Windows the volume serial number and the file index. Empty when it cannot be read.
QString folderIdentity(const QString &path)
{
#ifdef Q_OS_WIN
    const HANDLE h = CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), 0,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return QString();
    BY_HANDLE_FILE_INFORMATION i;
    const bool ok = GetFileInformationByHandle(h, &i);
    CloseHandle(h);
    if (!ok || (i.nFileIndexHigh == 0 && i.nFileIndexLow == 0)) return QString();
    return QStringLiteral("%1:%2").arg(i.dwVolumeSerialNumber).arg((quint64(i.nFileIndexHigh) << 32) | i.nFileIndexLow);
#else
    struct stat st;
    if (::stat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISDIR(st.st_mode)) return QString();
    return QStringLiteral("%1:%2").arg(quint64(st.st_dev)).arg(quint64(st.st_ino));
#endif
}

// [net-611] really deleted, not away: the path is not there, and the nearest folder above it that is there (within its
// shared folder) can be read and holds something. A shared folder that is not there, or answers empty (a network drive
// that is not connected), or a folder that cannot be read: away, nothing is decided.
bool reallyGone(const QString &path, const QString &root)
{
    if (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) return false;
    QString a = parentDir(path);
    while (!a.isEmpty() && a != root && a.startsWith(root) && !QFileInfo(a).isDir()) a = parentDir(a);
    if (a.isEmpty() || !(a == root || a.startsWith(root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/'))))
        return false;
    const QDir d(a);
    if (!d.exists() || !d.isReadable()) return false;
    return !d.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty();
}

// [net-611] one drive: the same place and the same identity (none noted: the place alone, as mx::fileFate does)
bool sameDrive(const QString &noted, const QString &now)
{
    return !noted.isEmpty() && mx::normalizedRoot(noted) == mx::normalizedRoot(now)
           && (mx::volumeIdentityOf(noted).isEmpty() || mx::volumeIdentityOf(noted) == mx::volumeIdentityOf(now));
}

void addIndex(QMultiHash<QByteArray, QString> &idx, char kind, const QByteArray &h, const QString &path)
{
    if (h.isEmpty()) return;
    const QByteArray key = kind + h;
    if (!idx.contains(key, path)) idx.insert(key, path);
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
            if (key == keys::transfers::ShareCompleted || key == keys::transfers::IncomingDir)
                dropUnheldRestrictions();   // [net-611] the incoming folder may no longer be shared
            emit foldersChanged();
            startScan();
        } else if (key == keys::library::RescanIntervalMin) {
            const int min = m_settings->i(keys::library::RescanIntervalMin);
            if (min > 0) m_rescanTimer.start(min * minuteMs());
            else m_rescanTimer.stop();
        } else if (key == keys::library::HashThreads) {
            applyHashSettings();
            pumpHashQueue();
        } else if (key == keys::library::HashPaused || key == keys::library::HashGiveWay || key == keys::library::HashLimit
                   || key == keys::library::HashByDisk) {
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
    m_gate->setByDisk(m_settings->b(keys::library::HashByDisk));   // [hash-612c] off by default: as 6.11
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
    const bool giveWay = m_settings->b(keys::library::HashGiveWay);
    if (giveWay && m_load == HashGate::Load::Check) return MX_TR("slower while a download is checked");
    if (giveWay && m_load == HashGate::Load::Downloads) return MX_TR("slower while downloads run");
    // [hash-612] other programs use the disk, or memory is short; [hash-612c] only with library/hashByDisk
    if (m_settings->b(keys::library::HashByDisk) && m_gate->diskBusy()) return MX_TR("slower while the disk is busy");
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
    // [mine-614k] a library is started once: m_started stays true after stop(), so this never runs again (no state of
    // the looks to renew)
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
    loadFolderNets();   // [net-611] before any entry: each is stamped with them
    loadDriveNotes();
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
            stampLocked(e);   // [net-611]
            m_entries.insert(r.path, e);
            if (!e.offline) indexEntryLocked(e);
        }
    }
    entriesChanged();   // [iss-64]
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
    {   // [mine-614i] a look that runs gives nothing more (not waited for). [mine-614j] under its lock: once this
        // returns, no look posts anything (the application may be gone after it)
        std::lock_guard<std::mutex> l(m_look->mutex);
        m_look->stop = true;
    }
    m_gate->cancel();
    m_hashQueue.clear();
    m_promptQueue.clear();
    m_queued.clear();
    m_changedTries.clear();   // [net-612]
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
    // [timers-615] the wait ends with the next event (a hashed file's result arriving from its thread), not after a
    // sleep of 5 ms: 5,000 small files took 27 s with the sleep and 13 s without it. The timer bounds each wait
    QTimer tick;
    tick.start(5);
    while (!dl.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
        if (!m_scanning && !m_rescanPending && m_inFlight == 0 && m_hashQueue.isEmpty() && m_promptQueue.isEmpty())
            return true;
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
    if (octomxWorkFile(fi.fileName())) return false;   // [frag-611]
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
    dropUnheldRestrictions();   // [net-611] what only this shared folder held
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
    keepExcluded(p);   // [net-611] (before the row is written: see forgetExcluded)
    m_dao->setExcluded(p, true);
    {
        QWriteLocker l(&m_lock);
        for (auto it = m_entries.begin(); it != m_entries.end();) {
            if (it->shared && isUnder(it.key(), p)) {
                it = eraseEntryLocked(it);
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
                it = eraseEntryLocked(it);
            } else {
                ++it;
            }
        }
    }
    dequeue(gone);
    // [net-611] deleted here: the choices and exclusions of what is no longer on the disk go with it
    QStringList excludedGone;
    for (const QString &p : std::as_const(ps)) {
        for (const QString &f : m_nets.folders())
            if (isUnder(f, p) && !QFileInfo::exists(f)) forgetNetsAt(f, false);
        for (const QString &x : std::as_const(m_excluded))
            if (isUnder(x, p) && !QFileInfo::exists(x)) excludedGone << x;
    }
    forgetExcluded(excludedGone, "deleted in OctoMX");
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
    {
        QWriteLocker l(&m_lock);
        m_scanStartMs = monoMs();   // [mine-614b] [mine-614j]
    }
    m_rescanPending = false;
    MemoryWatch::note(QStringLiteral("library scan"));   // [iss-11]
    m_current.clear();
    emitProgress(QString());
    const QList<SharedFolder> folders = effectiveFolders();
    const QSet<QString> excluded = m_excluded;
    m_scanExcluded = excluded;   // [netcol-604] onScanDone: what was unshared while it ran
    const QStringList netFolders = m_nets.folders();   // [net-611] each looked at: there, gone, or away
    const QHash<QString, QString> netIds = m_netIds;
    const QHash<QString, DriveNote> notes = m_drives;
    const int session = m_session;
    const ProfileClock *profileClock = &m_db->clock();   // [audit-611] stamps and their 90 days: mx/profile_clock.h
    const bool probeSet = m_probeSet;
    const mx::FateProbe probe = m_probe;
    const QList<QRegularExpression> patterns = compilePatterns(m_settings->sl(keys::library::ExcludePatterns));
    const bool hidden = m_settings->b(keys::library::ShareHidden);
    const QStringList typeIds = sharedTypes();
    const QString otherExt = otherExtensions();
    const bool unlisted = m_settings->b(keys::library::ShareUnlistedTypes);
    const QString dbPath = m_db->path();
    std::atomic<bool> *cancel = &m_cancel;
    QSet<QString> busy;   // [up-1] files running downloads still write: not hashed, not shared
    QHash<qint64, QList<FileIdentity>> held;   // [del-611]
    {
        QReadLocker l(&m_lock);
        busy = m_busy;
        held = m_held;
    }
    m_db->flush(); // make our deferred hash results visible to the scanner's connection

    m_scanWatcher.setFuture(QtConcurrent::run(&m_scanPool, [=]() -> ScanResult * {
        background::lowerThread(background::Level::Low);
        auto *res = new ScanResult;
        QSet<QString> dirsSeen;   // [hash-1] (a list was searched for every folder)
        const QString conn = QStringLiteral("mxlib-scan-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QHash<QString, LibraryRecord> cache;
        QHash<QString, LibraryDao::Unshared> unshared;   // [audit-611] path -> outside the shares since (ms), its drive
        if (!dbPath.isEmpty()) {
            QSqlDatabase db = Database::openThreadConnection(dbPath, conn);
            if (db.isValid()) {
                cache = LibraryDao::loadAll(conn);
                unshared = LibraryDao::unsharedSince(conn);
            }
            db = QSqlDatabase();
            Database::closeThreadConnection(conn);
        }
        QSet<QString> unreadable;   // [audit-611] folders that could not be listed: what is below them is not known
        QStringList emptied;        // [audit-611] shared folders that have none of their cached files any more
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
                if (!sweep::listable(dir)) {   // [audit-611] its files are not known now (not gone)
                    unreadable.insert(dir);
                    continue;
                }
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
                    if (octomxWorkFile(fi.fileName())) continue;   // [frag-611]
                    if (fi.size() <= 0) continue;   // [hot-603b] an empty file is nothing to offer (an unwanted file of a torrent, often)
                    if (!fileMatchesSharedTypes(fi.fileName(), typeIds, otherExt, unlisted)) continue;   // [glue-3]
                    bool skip = false;
                    for (const QRegularExpression &re : patterns) {
                        if (re.match(fi.fileName()).hasMatch()) { skip = true; break; }
                    }
                    if (skip || seen.contains(path)) continue;
                    if (underAny(path, busy)) continue;   // [up-1] its hashes would be computed over a half-written file
                    if (const auto h = held.constFind(fi.size()); h != held.cend()) {   // [del-611] withheld, under another name
                        const FileIdentity id = fileIdentityOf(path);
                        bool isHeld = false;
                        for (const FileIdentity &x : *h) isHeld = isHeld || x.restricts(id);   // [net-611] a weak one too
                        if (isHeld) continue;
                    }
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
            // [audit-611] a folder whose every cached file is gone at once may be a disk that is not there (an empty
            // mount point): its drive now is not noted from this scan (the missing files themselves: see below). Asked
            // of the files themselves, not of this walk: another shared folder's walk may have taken them (one inside
            // the other, the same folder twice)
            if (!cancel->load() && !unreadable.contains(folder.path)) {
                bool any = false, there = false;
                for (auto c = cache.constBegin(); c != cache.constEnd() && !there; ++c)
                    if (isUnder(c.key(), folder.path) && (folder.recursive || QFileInfo(c.key()).absolutePath() == folder.path)) {
                        any = true;
                        there = QFileInfo::exists(c.key());
                    }
                if (any && !there) emptied << folder.path;
            }
        }
        // [net-611] folders with choices and unshared paths: there (a folder's identity is noted), really deleted, or away
        if (!cancel->load()) {
            auto driveOf = [&](const QString &dir) {   // the drive of this folder itself (not of the one above it)
                const QString p = dir + QStringLiteral("/.");
                return probeSet ? (probe.rootOf ? probe.rootOf(p) : QString()) : mx::storageRootOf(p);
            };
            for (const SharedFolder &f : folders)
                if (!res->offline.contains(f.path)) res->drives.insert(f.path, driveOf(f.path));
            QString profileDrive;
            if (!dbPath.isEmpty() && QFileInfo(dbPath).isFile()) profileDrive = driveOf(QFileInfo(dbPath).absolutePath());
            // the shared folder's drive is the noted one (or none is noted yet): what is below it can be looked at
            auto noted = [&](const QString &root) {
                const QString now = res->drives.value(root);
                const auto n = notes.constFind(root);
                return !now.isEmpty() && (n == notes.cend() || sameDrive(n->drive, now));
            };
            // the drive that a deletion below this shared folder is told on: the noted one of an earlier session, or
            // the profile's own drive; empty: nothing below it is removed in this session
            auto decidesOn = [&](const QString &root) -> QString {
                const QString now = res->drives.value(root);
                if (!noted(root)) return QString();
                const auto n = notes.constFind(root);
                if (n != notes.cend() && n->session < session) return n->drive;
                if (!profileDrive.isEmpty() && sameDrive(profileDrive, now)) return now;
                return QString();
            };
            auto rootOf = [&](const QString &p) -> QString {
                for (const SharedFolder &f : folders)
                    if (isUnder(p, f.path)) return f.path;
                return QString();
            };
            auto deleted = [&](const QString &p, const QString &root) {
                const QString drive = decidesOn(root);
                if (drive.isEmpty() || !reallyGone(p, root)) return false;
                const mx::FileFate fate = probeSet ? mx::fileFate(p, -1, -1, drive, probe) : mx::fileFate(p, -1, -1, drive);
                return fate == mx::FileFate::Deleted;
            };
            bool folderGone = false;
            auto look = [&](const QString &p, bool folder) {
                const QString root = rootOf(p);
                if (root.isEmpty() || res->offline.contains(root) || !noted(root)) return;   // unheld, or away
                if (folder && QFileInfo(p).isDir()) {
                    if (const QString id = folderIdentity(p); !id.isEmpty()) res->ids.insert(p, id);
                } else if (deleted(p, root)) {
                    res->gone << p;
                    if (folder && netIds.contains(p)) folderGone = true;
                }
            };
            for (const QString &p : netFolders) look(p, true);
            for (const QString &p : excluded) look(p, false);
            if (folderGone) {   // moved outside OctoMX? the folders walked now, by identity, on noted drives only
                const QSet<QString> ruled(netFolders.cbegin(), netFolders.cend());
                for (const QString &d : std::as_const(res->dirs)) {
                    if (cancel->load()) break;
                    if (ruled.contains(d) || !noted(rootOf(d))) continue;
                    if (const QString id = folderIdentity(d); !id.isEmpty() && !res->dirIds.contains(id)) res->dirIds.insert(id, d);
                }
            }
        }
        if (!cancel->load()) {
            res->walked = true;
            const QSet<QString> offline(res->offline.cbegin(), res->offline.cend());
            for (const QString &f : std::as_const(emptied)) {   // (net-611 notes the drive of a folder with files)
                const auto n = notes.constFind(f);
                if (n == notes.cend() || !sameDrive(n->drive, res->drives.value(f))) res->drives.remove(f);
            }
            // [audit-611] a folder that cannot be read: what is below it is not known, kept while it is so
            const QSet<QString> &unknown = unreadable;
            res->unknown = QStringList(unknown.cbegin(), unknown.cend());
            res->complete = unknown.isEmpty();
            if (!unreadable.isEmpty()) res->gap = QStringLiteral("%1 folders could not be read").arg(unreadable.size());
            const qint64 now = profileClock->now();
            QList<QPair<QString, LibraryRecord>> gone;   // stale rows, with the size and time they were stored with
            QStringList unstamp, expire;
            QList<QPair<QString, QString>> stamp;          // path, its drive
            auto underShares = [&](const QString &p) {
                for (const SharedFolder &f : folders)
                    if (isUnder(p, f.path) && (f.recursive || QFileInfo(p).absolutePath() == f.path)) return true;
                return false;
            };
            for (auto it = cache.constBegin(); it != cache.constEnd(); ++it) {
                if (seen.contains(it.key())) {
                    if (unshared.contains(it.key())) unstamp << it.key();
                    continue;
                }
                if (underAny(it.key(), offline) || underAny(it.key(), unknown)) continue;   // [iss-47] B6 kept for its return
                const auto u = unshared.constFind(it.key());
                if (!QFileInfo::exists(it.key())) {
                    // [audit-611] a file missing below a shared folder is not taken as deleted: its folder may be a
                    // drive mounted there that is not now (share/disk2 on Linux, a drive in a folder or a junction on
                    // Windows), which a scan cannot tell from a deletion. Its row is noted and goes after 90 days;
                    // until then its hashes keep its links, upload totals and ed3k tree (awayFiles()). Outside the
                    // shares: mx::fileFate tells a deletion on a drive that is there (noted with the stamp)
                    if (underShares(it.key())) {
                        SharedFile f;
                        f.path = it.key();
                        f.name = QFileInfo(it.key()).fileName();
                        f.size = it->size;
                        f.hashes = it->hashes;
                        f.hashed = true;
                        res->missing << f;
                    } else if (fileFate(it.key(), it->size, it->mtimeMs, u == unshared.constEnd() ? QString() : u->root) == FileFate::Deleted) {
                        res->stale << it.key();
                        gone << qMakePair(it.key(), it.value());
                        continue;
                    }
                }
                // [audit-611] a file outside the shares (unshared, hashed on request, or on a drive that is away) or
                // missing below them: its cached hashes only spare a new reading; kept 90 days from a scan that found
                // it so (what is below a folder that cannot be read was skipped above)
                if (underAny(it.key(), busy)) continue;
                if (u == unshared.constEnd()) stamp << qMakePair(it.key(), QFileInfo::exists(it.key()) ? storageRootOf(it.key()) : QString());
                // a stamp from the future (by the wall clock, before the profile had its clock): its days start again
                else if (u->since > now + ProfileClock::kFutureSlackMs) {
                    unstamp << it.key();
                    stamp << qMakePair(it.key(), u->root);
                } else if (now - qMax(u->since, profileClock->floor()) >= sweep::kAwayMs) {   // (ageMs(): mx/profile_clock.h)
                    expire << it.key();
                    if (!res->missing.isEmpty() && res->missing.constLast().path == it.key()) res->missing.removeLast();
                }
            }
            for (auto u = unshared.constBegin(); u != unshared.constEnd(); ++u)
                if (!cache.contains(u.key())) unstamp << u.key();
            // [audit-611] written here, in short transactions: a profile of 6.10 may hold tens of thousands of these
            if (!dbPath.isEmpty() && (!gone.isEmpty() || !stamp.isEmpty() || !unstamp.isEmpty() || !expire.isEmpty())) {
                const QString wconn = conn + QStringLiteral("-w");
                QSqlDatabase db = Database::openThreadConnection(dbPath, wconn);
                if (db.isValid()) {
                    const int pause = sweep::pauseMs();
                    sweep::inSlices(db, QStringLiteral("DELETE FROM library_files WHERE path=? AND size=? AND mtime=?"), int(gone.size()),
                                    [&](QSqlQuery &q, int i) {
                                        q.addBindValue(gone.at(i).first);
                                        q.addBindValue(gone.at(i).second.size);
                                        q.addBindValue(gone.at(i).second.mtimeMs);
                                    }, cancel, pause);
                    sweep::inSlices(db, QStringLiteral("DELETE FROM library_unshared WHERE path=?"), int(unstamp.size()),
                                    [&](QSqlQuery &q, int i) { q.addBindValue(unstamp.at(i)); }, cancel, pause);
                    sweep::inSlices(db, QStringLiteral("INSERT OR IGNORE INTO library_unshared (path, since, root) VALUES (?,?,?)"), int(stamp.size()),
                                    [&](QSqlQuery &q, int i) {
                                        q.addBindValue(stamp.at(i).first);
                                        q.addBindValue(now);
                                        q.addBindValue(stamp.at(i).second);
                                    }, cancel, pause);
                    sweep::inSlices(db, QStringLiteral("DELETE FROM library_unshared WHERE path=?"), int(gone.size()),
                                    [&](QSqlQuery &q, int i) { q.addBindValue(gone.at(i).first); }, cancel, pause);
                    // only while it is still stamped as long ago (shared again meanwhile: the stamp went)
                    sweep::inSlices(db, QStringLiteral("DELETE FROM library_files WHERE path=? AND EXISTS (SELECT 1 FROM library_unshared"
                                                       " WHERE path=? AND since<=?)"), int(expire.size()),
                                    [&](QSqlQuery &q, int i) {
                                        q.addBindValue(expire.at(i));
                                        q.addBindValue(expire.at(i));
                                        q.addBindValue(now - sweep::kAwayMs);
                                    }, cancel, pause);
                    sweep::inSlices(db, QStringLiteral("DELETE FROM library_unshared WHERE path=? AND since<=?"), int(expire.size()),
                                    [&](QSqlQuery &q, int i) { q.addBindValue(expire.at(i)); q.addBindValue(now - sweep::kAwayMs); }, cancel, pause);
                }
                db = QSqlDatabase();
                Database::closeThreadConnection(wconn);
                res->stamped = int(stamp.size());
                res->expired = int(expire.size());
            }
        } else {
            res->gap = QStringLiteral("the scan was cut short");
        }
        return res;
    }));
}

void Library::onScanDone()
{
    ScanResult *r = m_scanWatcher.result();
    m_scanning = false;
    QHash<QString, qint64> ended;   // [mine-614i] the holds this scan ends
    {   // [mine-614b] what was let go of before this scan started is in its list now, if it is there
        QWriteLocker l(&m_lock);
        for (auto it = m_released.begin(); it != m_released.end();)
            if (it.value() < m_scanStartMs) {
                ended.insert(it.key(), it.value());
                it = m_released.erase(it);
            } else {
                ++it;
            }
    }
    // [mine-614i] when a path was let go of whose hold this scan ends (the path or a folder above it), -1 if none
    auto releasedAt = [&ended](const QString &path) -> qint64 {
        if (ended.isEmpty()) return -1;
        for (QString q = path;;) {
            if (const auto it = ended.constFind(q); it != ended.cend()) return it.value();
            const qsizetype slash = q.lastIndexOf(QLatin1Char('/'));
            if (slash <= 0 || slash == q.size() - 1) return -1;
            q.truncate(slash);
        }
    };
    if (!r) return;
    if (m_stopped) {
        delete r;
        return;
    }
    // [net-611] choices and exclusions: a folder with choices found again at another place takes them along; what is
    // really deleted loses them; nothing of a scan that was cut short
    bool netsMoved = false;
    if (r->walked) {
        // the drive of each shared folder: noted when first found; another drive at its place is said once
        KvStore kv(m_db);
        for (auto it = r->drives.cbegin(); it != r->drives.cend(); ++it) {
            if (it.value().isEmpty()) continue;
            const auto n = m_drives.constFind(it.key());
            if (n == m_drives.cend()) {
                m_drives.insert(it.key(), DriveNote{it.value(), m_session});
                QJsonObject o{{QLatin1String("drive"), it.value()}, {QLatin1String("session"), m_session}};
                kv.put(QStringLiteral("folderDrives"), it.key(), QJsonDocument(o).toJson(QJsonDocument::Compact));
            } else if (!sameDrive(n->drive, it.value()) && !m_otherDriveSaid.contains(it.key())) {
                m_otherDriveSaid.insert(it.key());
                qCInfo(lcLibrary) << "another drive is at the place of" << userText(it.key())
                                  << "now: what was switched off or unshared below it is kept";
            }
        }
        dropUnheldDriveNotes();
        for (auto it = r->ids.cbegin(); it != r->ids.cend(); ++it)
            if (m_nets.choiceOf(it.key()).isEmpty() == false && m_netIds.value(it.key()) != it.value()) {
                m_netIds.insert(it.key(), it.value());
                saveFolderNet(it.key());
            }
        QStringList excludedGone;
        for (const QString &g : std::as_const(r->gone)) {
            if (m_excluded.contains(g)) excludedGone << g;   // (the scan's thread looked: deleted, not away)
            if (m_nets.choiceOf(g).isEmpty()) continue;
            const QString id = m_netIds.value(g);
            const QString to = id.isEmpty() ? QString() : r->dirIds.value(id);
            if (!to.isEmpty() && m_nets.choiceOf(to).isEmpty()) {
                const auto moved = m_nets.move(g, to);
                for (const auto &m : moved) {
                    KvStore(m_db).remove(QStringLiteral("folderNets"), m.first);
                    if (m_netIds.contains(m.first)) m_netIds.insert(m.second, m_netIds.take(m.first));
                    if (m_netUnknown.contains(m.first)) m_netUnknown.insert(m.second, m_netUnknown.take(m.first));
                    saveFolderNet(m.second);
                }
                netsMoved = true;
                qCInfo(lcLibrary) << "networks chosen for" << userText(g) << "follow it to" << userText(to);
            } else {
                forgetNetsAt(g, true);
                netsMoved = true;
            }
        }
        forgetExcluded(excludedGone, "deleted");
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
            // [mine-614h] a file let go of by a download before this scan started: what the scan found is what is there.
            // [mine-614i] settled when the scan gives its hashes (the same as the entry, or the cache's): one that is
            // to be read again stays hidden, and held, until it is read (onHashed)
            const auto ab = m_afterBusy.constFind(item.path);
            const bool settles = ab != m_afterBusy.cend() && ab->sinceMs < m_scanStartMs;
            if (it != m_entries.end() && it->file.size == item.size
                && it->file.mtime.toMSecsSinceEpoch() == item.mtimeMs) {
                if (settles && it->file.hashed) m_afterBusy.erase(ab);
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
            if (settles && e.file.hashed) m_afterBusy.erase(ab);   // [mine-614i]
            // [mine-614i] a file a download let go of that a scan while it was busy took out of the list (it skips busy
            // files), found again now and to be read: held for that download until it is read (mine-614b's hold ends
            // with this scan, the reading may take minutes)
            if (!e.file.hashed && ab == m_afterBusy.cend())
                if (const qint64 rel = releasedAt(item.path); rel >= 0) m_afterBusy.insert(item.path, AfterBusy{rel, true});
            stampLocked(e);   // [net-611]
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
                it = eraseEntryLocked(it);
                ++removed;
            } else {
                ++it;
            }
        }
    }
    entriesChanged();   // [iss-64]
    for (const QString &p : std::as_const(toQueue)) {
        if (m_queued.contains(p)) continue;
        m_queued.insert(p);
        m_hashQueue << p;
        ++m_hashTotal;
    }
    // (the stale cache rows went on the scan's thread: [audit-611])
    m_lastComplete = r->complete;
    if (r->walked) {
        noteUnknown(r->unknown);
        QWriteLocker l(&m_lock);
        m_missing = r->missing;
    }
    if (!r->complete && r->gap != m_lastGap) {   // [audit-611] once per reason, and at most once a day over restarts
        KvStore kv(m_db);
        const QList<QByteArray> said = kv.get(QStringLiteral("librarySaid"), QStringLiteral("gap")).split('\n');
        const qint64 at = said.value(0).toLongLong(), now = m_db->clock().now();
        if (said.value(1) != r->gap.toUtf8() || at <= 0 || at > now || now - at >= 24LL * 3600 * 1000) {
            kv.put(QStringLiteral("librarySaid"), QStringLiteral("gap"), QByteArray::number(now) + '\n' + r->gap.toUtf8());
            qCInfo(lcLibrary).noquote() << "the scan was not complete:" << r->gap
                                        << "- what may be below them is kept, and for 90 days what cannot be told by its place";
        }
    }
    m_lastGap = r->complete ? QString() : r->gap;
    if (r->stamped || r->expired)
        qCInfo(lcLibrary) << "hash cache: files outside the shares, noted now:" << r->stamped << "forgotten after 90 days:" << r->expired;
    updateWatcher(r->dirs);
    dropUnheldRestrictions();   // [net-611]
    if (netsMoved) {
        restampAll();
        emit folderNetsChanged();
        ++removed;   // pushed at once below: a folder whose choices went may offer more, one that took them less
    }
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
    m_listedOnce = true;
    emit scanListed();   // [del-611]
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
        QWriteLocker l(&m_lock);
        const auto it = m_entries.constFind(p);
        if (it != m_entries.constEnd() && it->file.hashed && it->file.size == fi.size()
            && it->file.mtime.toMSecsSinceEpoch() == fi.lastModified().toMSecsSinceEpoch()) {
            const bool shown = m_afterBusy.remove(p);   // [mine-614h] compared with the disk: the same
            if (shown) entriesChanged();   // [iss-64]
            const SharedFile f = it->file;
            QMetaObject::invokeMethod(this, [this, f, shown] {
                if (shown) scheduleUpdate();
                announce(f);
            }, Qt::QueuedConnection);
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
    r.startedMs = QDateTime::currentMSecsSinceEpoch();   // [mine-614i] the file was looked at now
    r.startedMono = monoMs();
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
        QMetaObject::invokeMethod(this, [this, r, job] {
            // [hash-614b] under the name it has when the result is taken, on the main thread: a rename moves the job
            // (Library::renamePaths, also on the main thread) up to that moment, its running entry and its marks with it
            HashResult x = r;
            if (const QString now = m_gate->pathOf(*job); !now.isEmpty()) x.path = now;
            onHashed(x);
        }, Qt::QueuedConnection);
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
    r.startedMono = monoMs();   // [mine-614j]
    // [hash-612] the disk below it decides how fast too. [hash-614] Known before the file is opened: a rename that holds
    // it (HashGate::hold) makes this job wait with the file closed, and the job reads on under the name the file has
    // then (pathOf: Library::renamePaths moved it), from where it was. Nothing is read twice
    const QFileInfo before(m_gate->startFile(job, path));
    r.size = before.size();
    r.mtimeMs = before.lastModified().toMSecsSinceEpoch();
    hash::MultiHasher h(hash::MultiHasher::Default);
    background::Reader in(Block);
    QByteArray buf(Block, Qt::Uninitialized);
    const auto openAt = [&](qint64 at) {
        for (;;) {
            if (m_gate->mustWait(job) && !m_gate->wait(job)) return false;
            const QString p = m_gate->pathOf(job);
            if (in.open(p, at)) {
                // [hash-614b] a whole rename between the look and the open (held, renamed, released): another file may
                // have the old name now. Listed as open from here on, so a rename after this waits for it
                if (m_gate->pathOf(job) == p) return true;
                in.close();
                continue;
            }
            if (!in.held()) {   // held between the look and the open: waits for the rename's end
                r.error = in.errorString();
                r.gone = !QFileInfo::exists(p);   // [mine-614k] refused, or not there any more
                return false;
            }
        }
    };
    if (!openAt(0)) return r;
    for (;;) {
        if (m_cancel.load(std::memory_order_relaxed)) return r;
        if (m_gate->mustWait(job)) {   // paused for a while, or a rename holds it: the file is not held open meanwhile
            const qint64 at = in.offset();
            in.close();
            if (!openAt(at)) return r;
            clock.start();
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
    const QString now = m_gate->pathOf(job);   // [hash-614] renamed meanwhile: the same file under its new name
    const QFileInfo after(now);
    if (after.size() != r.size || after.lastModified().toMSecsSinceEpoch() != r.mtimeMs) {
        r.error = MX_TR("file changed while hashing");
        r.changed = true;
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
    if (mediaTypeForFileName(now) == MediaType::Audio) r.media = readMediaInfo(now);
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

void Library::onHashed(const HashResult &result)
{
    --m_inFlight;
    HashResult r = result;
    bool busyStopped = false;   // [del-611]
    if (r.read) {
        m_running.remove(r.path);
        if (r.prompt) m_gate->setPromptJobs(--m_promptRunning);
        else --m_bulkRunning;
        // the read stopped because the file became busy: as a file found busy (not read again for an asker now)
        busyStopped = m_busyStopped.remove(r.path) && !r.ok;
        if (busyStopped) r.busy = true;
    }
    if (!r.ok && r.read && !r.prompt && !busyStopped && !m_stopped && m_priority.contains(r.path)) {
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
    if (r.ok) m_changedTries.remove(r.path);
    else if (r.changed && !m_stopped && !r.busy && !m_queued.contains(r.path)) queueChangedLater(r.path);   // [net-612]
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
        bool stale = false;   // [mine-614h]
        {
            QWriteLocker l(&m_lock);
            // [iss-64] what this reading changes of the counts: its own file (counted before and after)
            const quint64 gen = m_entriesGen.load();
            const int before = countedLocked(r.path);
            auto countAfter = qScopeGuard([&] {
                const int after = countedLocked(r.path);
                if (gen != m_entriesGen.load() || m_countedGen != gen || after == before) return;
                m_countShared += (after > 0) - (before > 0);
                m_countHashed += (after == 2) - (before == 2);
            });
            auto it = m_entries.find(r.path);
            if (it == m_entries.end() && priority) {
                Entry e;
                e.file.path = r.path;
                e.file.name = QFileInfo(r.path).fileName().normalized(QString::NormalizationForm_C);   // [mac-1] NFC (macOS: NFD names)
                e.file.type = mediaTypeForFileName(e.file.name);
                e.shared = isUnderSharedFolder(r.path);
                stampLocked(e);   // [net-611]
                it = m_entries.insert(r.path, e);
            } else if (it != m_entries.end() && priority && !it->shared) {
                it->shared = isUnderSharedFolder(r.path);
            }
            // [mine-614h] let go of by a download: offered again only with a reading of what is on the disk now (a read
            // that began before the download let go of it is of the file as it was then). [mine-614i] told by when the
            // read began (or the cache's row was looked up), not by looking at the file here on the main thread
            if (const auto ab = m_afterBusy.constFind(r.path); ab != m_afterBusy.cend()) {
                if (r.startedMono >= ab->sinceMs) m_afterBusy.erase(ab);
                else stale = true;
            }
            if (stale) {
                // read again below
            } else if (it != m_entries.end()) {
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
        if (stale && !m_stopped && !m_queued.contains(r.path)) {   // [mine-614h] the asker waits for this reading
            m_queued.insert(r.path);
            ++m_hashTotal;
            if (priority) {
                m_priority.insert(r.path);
                m_promptQueue << r.path;
            } else {
                m_hashQueue << r.path;
            }
        } else if (keep || priority) {
            store(r);
            announce(file);
        }
    } else if (!r.ok && !m_cancel) {
        qCInfo(lcLibrary) << "could not hash" << userText(r.path) << r.error;
        // [mine-614j] a file a download let go of that cannot be read: still hidden (what the library knows of it is from
        // before). [mine-614k] A refusal may last a moment (a virus scanner that opens a finished file without sharing
        // it, a backup, the read right taken for a while): still held, read again with growing pauses. Not held when it
        // is not there any more, or when readings were refused for refusedHoldMs(); a file that cannot be read for good
        // is dropped by the scan (it lists only what can be read), and its mark with it
        if (!r.changed) {
            std::optional<AfterBusy> retry;
            {
                QWriteLocker l(&m_lock);
                if (const auto ab = m_afterBusy.find(r.path); ab != m_afterBusy.end() && r.startedMono >= ab->sinceMs) {
                    const qint64 now = monoMs();
                    if (!ab->refused++) ab->refusedSinceMs = now;
                    if (r.gone || now - ab->refusedSinceMs >= refusedHoldMs()) ab->held = false;
                    else if (ab->held) retry = *ab;
                }
            }
            if (retry) refusedLater(r.path, *retry);
        }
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
        m_hashTotal = m_hashDone = 0;
        m_shownDone = m_shownTotal = 0;   // [iss-64]
        m_current.clear();
        if (!m_scanning) {
            countShown();   // [iss-64] all of them: N of N
            emit scanProgress(m_countShared, m_countShared, QString());
            emit scanFinished();
        }
    } else {
        emitProgress(m_current);
    }
    pumpHashQueue();
}

// [mine-614k] a file a download let go of whose reading was refused: read again after 1, 2, 4... s (at most 30 s
// between two), while its mark is the same one (not settled, not let go of again)
void Library::refusedLater(const QString &path, const AfterBusy &mark)
{
    const qint64 waitMs = qMin<qint64>(qint64(1000) << qMin(mark.refused - 1, 5), 30000);
    QTimer::singleShot(waitMs, Qt::CoarseTimer, this, [this, path, since = mark.sinceMs] {   // [timers-615] per file
        if (m_stopped || m_queued.contains(path) || m_running.contains(path)) return;
        {
            QReadLocker l(&m_lock);
            const auto ab = m_afterBusy.constFind(path);
            if (ab == m_afterBusy.cend() || ab->sinceMs != since || !ab->held) return;
        }
        qCInfo(lcLibrary) << "reading again (it was refused):" << userText(path);
        m_queued.insert(path);
        m_hashQueue << path;
        ++m_hashTotal;
        pumpHashQueue();
    });
}

// [net-612] a shared file that changed while it was read is read again once it has been still for a while: before, it
// stayed unhashed (not offered) until the next scan, an hour by default (a folder watch does not see a file written in
// place). A file that keeps changing (a log, another program's download) is tried after half a minute, then after
// twice the wait each time, at most an hour: never more often than the scans would
void Library::queueChangedLater(const QString &path)
{
    const int tries = ++m_changedTries[path];
    const qint64 waitMs = qMin(qint64(minuteMs()) / 2 << qMin(tries - 1, 7), qint64(minuteMs()) * 60);
    QTimer::singleShot(waitMs, this, [this, path] {
        if (m_stopped || m_queued.contains(path) || m_running.contains(path) || !m_changedTries.contains(path)) return;
        {
            QReadLocker l(&m_lock);
            const auto it = m_entries.constFind(path);
            // [mine-614i] hashed and still hidden after a download let go of it: those hashes are of the file as it was
            if (it == m_entries.constEnd() || !it->shared || it->offline || (it->file.hashed && !m_afterBusy.contains(path))) {
                m_changedTries.remove(path);   // gone, unshared, or read meanwhile (a scan)
                return;
            }
        }
        const QFileInfo fi(path);
        if (!fi.exists()) {
            m_changedTries.remove(path);
            return;
        }
        if (fi.lastModified().msecsTo(QDateTime::currentDateTime()) < minuteMs() / 6) {   // still being written
            queueChangedLater(path);
            return;
        }
        qCInfo(lcLibrary) << "hashing again (it changed while it was read):" << userText(path);
        m_queued.insert(path);
        m_hashQueue << path;
        ++m_hashTotal;
        pumpHashQueue();
        emitProgress(m_current);
    });
}

void Library::emitProgress(const QString &current)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!current.isEmpty() && now - m_lastProgressMs < 200) return;
    m_lastProgressMs = now;
    // [iss-64] the whole library: "Hashing 111 of 1001" after a restart with 110 of them hashed before (it said "1 of
    // 891", the files of this round only, and looked like all of them read again); nothing reads: (0, 0) as before
    int done = 0, total = 0;
    if (m_inFlight > 0 || !m_hashQueue.isEmpty() || !m_promptQueue.isEmpty()) {
        shownProgress(&done, &total, true);
    } else {
        m_shownDone = m_shownTotal = 0;
    }
    emit scanProgress(done, total, current);
}

// [iss-64] the shared files the first field counts, and how many of them are hashed: counted again only when the
// entries changed since (entriesChanged()); a finished reading counts its own file (onHashed)
void Library::countShown() const
{
    const quint64 gen = m_entriesGen.load();
    if (m_countedGen == gen) return;
    QReadLocker l(&m_lock);
    int shared = 0, hashed = 0;
    for (const Entry &e : m_entries)
        if (e.shared && !hiddenLocked(e)) {
            ++shared;
            if (e.file.hashed) ++hashed;
        }
    m_countShared = shared;
    m_countHashed = hashed;
    m_countedGen = gen;
}

int Library::countedLocked(const QString &path) const
{
    const auto it = m_entries.constFind(path);
    if (it == m_entries.constEnd() || !it->shared || hiddenLocked(*it)) return 0;
    return it->file.hashed ? 2 : 1;
}

// [iss-64] while it reads: done = the shared files hashed (the file being read is done + 1), total = the shared files
// (as "N files shared"), at least 1. Not back while the list does not get shorter (a changed file found by a scan is
// not hashed until it is read again), and below total until it ends (the last file: "N of N"). A file read again that
// is shared and offered meanwhile (with its hashes) is counted as hashed; one read for somebody who asked, outside the
// shares, is in neither number. keep: remembered for the next update (the status bar's own)
void Library::shownProgress(int *done, int *total, bool keep) const
{
    countShown();
    const int t = qMax(m_countShared, 1);
    int d = qMin(m_countHashed, t - 1);
    if (t >= m_shownTotal) d = qMax(d, qMin(m_shownDone, t - 1));
    if (keep) {
        m_shownDone = d;
        m_shownTotal = t;
    }
    *done = d;
    *total = t;
}

bool Library::isScanning() const
{
    return m_scanning || m_inFlight > 0 || !m_hashQueue.isEmpty() || !m_promptQueue.isEmpty();
}

QString Library::scanStatus() const
{
    // [iss-64] of the whole library (shownProgress)
    int done = 0, total = 0;
    const bool reading = m_inFlight > 0 || !m_hashQueue.isEmpty() || !m_promptQueue.isEmpty();
    if (reading) shownProgress(&done, &total, false);
    if (hashingNote() == QLatin1String("paused"))
        return MX_TR("Hashing paused at %1 of %2").arg(QString::number(done), QString::number(total));
    if (reading)
        return MX_TR("Hashing %1 of %2: %3").arg(QString::number(done + 1), QString::number(total), outsideText(m_current));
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

// [mine-614j] an entry leaves the list with its mark (a later entry of that name would take it and be hidden): every
// erase of an entry goes through here
QHash<QString, Library::Entry>::iterator Library::eraseEntryLocked(QHash<QString, Entry>::iterator it)
{
    unindexLocked(*it);
    m_afterBusy.remove(it.key());
    entriesChanged();   // [iss-64]
    return m_entries.erase(it);
}

void Library::unindexLocked(const Entry &e)
{
    const FileHashes &h = e.file.hashes;
    const std::pair<char, const QByteArray *> kinds[] = {{'e', &h.ed2k}, {'a', &h.aich}, {'s', &h.sha1},
                                                         {'t', &h.tth}, {'2', &h.sha256}, {'m', &h.md5}};
    for (const auto &k : kinds) {
        if (k.second->isEmpty()) continue;
        m_index.remove(k.first + *k.second, e.file.path);
    }
}

QString Library::findPathLocked(const FileHashes &h, quint32 deny) const
{
    const std::pair<char, const QByteArray *> kinds[] = {{'e', &h.ed2k}, {'s', &h.sha1}, {'t', &h.tth},
                                                         {'2', &h.sha256}, {'a', &h.aich}, {'m', &h.md5}};
    for (const auto &k : kinds) {
        if (k.second->isEmpty()) continue;
        const QByteArray key = k.first + *k.second;
        for (auto it = m_index.constFind(key); it != m_index.constEnd() && it.key() == key; ++it) {
            const auto e = m_entries.constFind(it.value());
            if (e != m_entries.constEnd() && e->shared && e->file.hashes.matches(h) && !hiddenLocked(*e)
                && !(e->file.netsOff & deny))   // [net-611] another copy that is on for this network, if there is one
                return it.value();
        }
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

void Library::setHeldFiles(const QList<FileIdentity> &files)   // [del-611]
{
    QHash<qint64, QList<FileIdentity>> by;
    for (const FileIdentity &f : files)
        if (f.known && f.size >= 0) by[f.size] << f;
    bool more = false;
    {
        QWriteLocker l(&m_lock);
        for (auto it = by.cbegin(); it != by.cend() && !more; ++it)
            for (const FileIdentity &f : it.value()) {
                bool had = false;
                for (const FileIdentity &o : m_held.value(it.key())) had = had || o.restricts(f);
                more = more || !had;
            }
        m_held = by;
    }
    if (more && m_started && !m_stopped) m_watchDebounce.start();   // a file of one may be listed under another name: looked at again
}

bool Library::isBusy(const QString &path) const
{
    QReadLocker l(&m_lock);
    return busyLocked(normPath(path));
}

bool Library::heldForDownload(const QString &path) const
{
    const QString p = normPath(path);
    // only a file the user shares (its folder, the types, not unshared): one the user took out while a download held
    // it is not held, it is unshared (main thread, as the rules)
    if (!isUnderSharedFolder(p)) return false;
    QReadLocker l(&m_lock);
    if (busyLocked(p) && !underAny(p, m_deleting)) return true;
    // [mine-614i] let go of and hidden until compared with the disk or read again (a long file, hashing paused): held for
    // exactly as long as it is hidden for that
    if (const auto ab = m_afterBusy.constFind(p); ab != m_afterBusy.cend() && ab->held) {
        const auto e = m_entries.constFind(p);
        if (e != m_entries.cend() && !e->offline) return true;   // a file of a folder that is away is not held
    }
    // let go of a moment ago, not listed again yet (the scan after it lists it); a limit if no scan comes
    const qint64 nowMs = monoMs();   // [mine-614j]
    for (QString q = p;;) {
        const auto it = m_released.constFind(q);
        if (it != m_released.cend() && nowMs - it.value() < 5 * 60 * 1000) return true;
        const qsizetype slash = q.lastIndexOf(QLatin1Char('/'));
        if (slash <= 0 || slash == q.size() - 1) return false;
        q.truncate(slash);
    }
}

void Library::setBusyPaths(const QSet<QString> &paths, const QSet<QString> &deleting)
{
    QSet<QString> norm, normDeleting;   // [del-611] normDeleting: the spellings of what a delete wants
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
        const bool del = deleting.contains(path);
        if (del) normDeleting.insert(p);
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
            if (isUnder(real, r.real)) {
                const QString spelled = joined(r.path, real.mid(r.real.size() + (r.real.endsWith(QLatin1Char('/')) ? 0 : 1)));
                norm.insert(spelled);
                if (del) normDeleting.insert(spelled);
            }
    }
    bool released = false, hidden = false;
    {
        QWriteLocker l(&m_lock);
        if (norm == m_busy && normDeleting == m_deleting) return;
        const qint64 nowMs = monoMs();   // [mine-614j] as m_released, the marks and the scans
        QSet<QString> letGo;   // [mine-614h]
        for (const QString &p : std::as_const(m_busy))
            if (!norm.contains(p)) {
                released = true;
                letGo.insert(p);
                if (!m_deleting.contains(p) && !normDeleting.contains(p)) m_released.insert(p, nowMs);   // [mine-614b]
            }
        for (const QString &p : std::as_const(norm)) m_released.remove(p);
        // [mine-614h] what the library knows of a file from before it was busy may be untrue now (a download wrote it,
        // cut a longer file of the user's to the torrent's size, completed a partial one): not offered until compared.
        // [mine-614i] not one of a folder that is away (offline: the scan that takes it back compares it); held for the
        // download that let go of it, not for a delete
        for (auto it = m_entries.constBegin(); !letGo.isEmpty() && it != m_entries.constEnd(); ++it)
            if (!it->offline && underAny(it.key(), letGo) && !underAny(it.key(), norm)) {
                const bool del = underAny(it.key(), m_deleting) || underAny(it.key(), normDeleting);
                m_afterBusy.insert(it.key(), AfterBusy{nowMs, !del});
                m_toLook.insert(it.key());
            }
        // [ver-1] a shared file that became busy (a finished download found damaged by Verify File):
        // every network stops offering it at once, as for an unshared file
        const QSet<QString> added = QSet<QString>(norm).subtract(m_busy);
        for (auto it = m_entries.constBegin(); !added.isEmpty() && it != m_entries.constEnd() && !hidden; ++it)
            if (it->shared && underAny(it.key(), added)) hidden = true;
        m_busy = norm;
        entriesChanged();   // [iss-64] (and the marks set above)
        // [del-611] a file a delete is to take is not read on: the read stops at its next block and closes the file (on
        // Windows it is open without FILE_SHARE_DELETE, the delete would fail). A file a download holds is read to its end
        // as before (a torrent added for a file being read: its hashes are kept) and only not offered
        const QSet<QString> stopNow = QSet<QString>(normDeleting).subtract(m_deleting);
        m_deleting = normDeleting;
        for (auto it = m_running.cbegin(); !stopNow.isEmpty() && it != m_running.cend(); ++it)
            if (it.value() && !it.value()->prompt && underAny(it.key(), stopNow)) {
                m_busyStopped.insert(it.key());
                m_gate->cancel(*it.value());
            }
    }
    lookAfterBusy();   // [mine-614h] before the lists the networks see change
    if (hidden && m_started) pushRemovalNow();
    else scheduleUpdate();   // the lists the networks see change at once (busy entries are left out)
    // a download that finished (or was removed and left its file): look at the folder again soon,
    // so the file is hashed as a whole and shared (the engine also asks for the hash on completion)
    if (released && m_started && !m_stopped) m_watchDebounce.start();
}

// [mine-614h] the entries a download let go of, compared with the disk (size and modification time, as the cache does):
// the same are offered again at once, without a read; the others stay hidden and are read again.
// [mine-614i] looked at on a thread of its own, never on the main thread (a network drive that does not answer would
// hold the window at every start and end of a download): the entries stay hidden until their look has answered. One
// look per entry and release; a look that does not answer is not waited for (not at the quit either: the thread is
// let go of and its answer dropped), the next ones go on beside it after a second, at most four at a time
void Library::lookAfterBusy()
{
    if (m_toLook.isEmpty() || m_stopped) return;
    const qint64 nowMs = monoMs();
    if (m_looksRunning > 0 && (nowMs - m_lookStartedMs < 1000 || m_looksRunning >= 4)) {
        if (!std::exchange(m_lookRetry, true))
            QTimer::singleShot(1000, this, [this] {
                m_lookRetry = false;
                lookAfterBusy();
            });
        return;
    }
    QList<LookResult> look;
    {
        QWriteLocker l(&m_lock);
        for (const QString &p : std::as_const(m_toLook)) {
            const auto ab = m_afterBusy.constFind(p);
            if (ab == m_afterBusy.cend()) continue;   // settled meanwhile (a reading, a scan)
            const auto e = m_entries.constFind(p);
            if (e == m_entries.constEnd()) {   // gone from the list meanwhile (a scan): nothing to hide
                m_afterBusy.erase(ab);
                continue;
            }
            if (e->offline || busyLocked(p)) continue;   // away: the scan that takes it back; busy again: at its release
            look << LookResult{p, ab->sinceMs, e->file.size, e->file.mtime.toMSecsSinceEpoch(), 0};
        }
        m_toLook.clear();
    }
    if (look.isEmpty()) return;
    ++m_looksRunning;
    m_lookStartedMs = nowMs;
    QPointer<Library> self(this);
    std::thread([self, look, state = m_look, hook = m_lookHook]() mutable {
        background::lowerThread(background::Level::Low);
        for (LookResult &k : look) {
            if (state->stop.load()) return;
            if (hook) hook(k.path);
            const QFileInfo fi(k.path);
            k.state = !fi.isFile() ? 2 : fi.size() == k.size && fi.lastModified().toMSecsSinceEpoch() == k.mtimeMs ? 0 : 1;
        }
        // [mine-614j] the flag and the post under one lock with stop(): never a post after stop() has returned
        std::lock_guard<std::mutex> l(state->mutex);
        if (state->stop.load()) return;
        QMetaObject::invokeMethod(qApp, [self, look] {
            if (self) self->tookLooks(look);
        }, Qt::QueuedConnection);
    }).detach();
}

// [mine-614i] the answers of a look, on the main thread
void Library::tookLooks(const QList<LookResult> &results)
{
    --m_looksRunning;
    if (m_stopped) return;
    int shown = 0;
    QStringList changed;
    {
        QWriteLocker l(&m_lock);
        for (const LookResult &k : results) {
            const auto ab = m_afterBusy.constFind(k.path);
            const auto e = m_entries.constFind(k.path);
            // marked again since (busy and let go of once more: that look decides), or the entry changed meanwhile
            if (ab == m_afterBusy.cend() || ab->sinceMs != k.sinceMs || e == m_entries.constEnd() || e->file.size != k.size
                || e->file.mtime.toMSecsSinceEpoch() != k.mtimeMs)
                continue;
            if (k.state == 0) {
                m_afterBusy.erase(ab);
                entriesChanged();   // [iss-64]
                ++shown;
            } else if (k.state == 1) {
                changed << k.path;
            }   // 2 not there: hidden until a scan drops it
        }
    }
    for (const QString &p : std::as_const(changed)) {
        // a read that runs: its result is compared with the disk (onHashed) and read again if it is of the file as it was
        if (m_running.contains(p) || m_queued.contains(p)) continue;
        m_queued.insert(p);
        m_hashQueue << p;
        ++m_hashTotal;
    }
    if (!changed.isEmpty()) {
        qCInfo(lcLibrary) << changed.size() << "file(s) changed while a download held them: not offered until read again";
        pumpHashQueue();
    }
    if (shown) scheduleUpdate();
    lookAfterBusy();   // marked while this one looked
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
QList<SharedFile> Library::awayFiles() const   // [audit-611]
{
    QList<SharedFile> out;
    QReadLocker l(&m_lock);
    for (const Entry &e : m_entries)
        if (e.shared && e.offline && e.file.hashed) out << e.file;
    out << m_missing;
    return out;
}

// [audit-611] since when each folder whose files are not known has been so (kv "libraryUnknown", kept over restarts):
// things that cannot be told by their place (hash links, ed3k trees, totals without a path) wait 90 days from the
// newest of them
void Library::noteUnknown(const QStringList &unknown)
{
    m_lastWalked = true;
    KvStore kv(m_db);
    const QString ns = QStringLiteral("libraryUnknown");
    const QSet<QString> now(unknown.cbegin(), unknown.cend());
    qint64 newest = 0;
    for (const QString &k : kv.keys(ns))
        if (!now.contains(k)) kv.remove(ns, k);
    for (const QString &f : unknown) {
        qint64 since = kv.get(ns, f).toLongLong();
        const qint64 at = m_db->clock().now();
        if (since <= 0 || since > at + ProfileClock::kFutureSlackMs) {   // (a time from another clock: it starts again)
            since = at;
            kv.put(ns, f, QByteArray::number(since));
        }
        newest = qMax(newest, qMax(since, m_db->clock().floor()));   // (counted from the clock's floor at most)
    }
    {
        QWriteLocker l(&m_lock);
        m_unknown = unknown;
    }
    m_holdUntil = newest > 0 ? newest + sweep::kAwayMs : 0;
}

QStringList Library::unknownFolders() const
{
    QReadLocker l(&m_lock);
    return m_unknown;
}

bool Library::pathlessMayGo() const
{
    return m_lastWalked && (m_holdUntil == 0 || m_db->clock().now() >= m_holdUntil);
}

QList<SharedFile> Library::sharedFiles() const
{
    return sharedFilesFor(0);
}

QList<SharedFile> Library::sharedFilesFor(quint32 deny) const
{
    QList<SharedFile> out;
    QReadLocker l(&m_lock);
    m_listed += m_entries.size();
    for (const Entry &e : m_entries)
        if (e.shared && e.file.hashed && !hiddenLocked(e) && !(e.file.netsOff & deny)) out << e.file;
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

bool Library::inSharedFolder(const QString &path) const
{
    return isUnderSharedFolder(normPath(path));
}

bool Library::inSharedFolderWithin(const QString &path, const QString &dir) const
{
    const QString p = normPath(path), d = normPath(dir);
    for (const SharedFolder &f : effectiveFolders())
        if (isUnder(f.path, d) && (f.recursive ? isUnder(p, f.path) : QFileInfo(p).absolutePath() == f.path)) return isUnderSharedFolder(p);
    return false;
}

bool Library::findByHash(const FileHashes &h, SharedFile *out) const
{
    return findByHashFor(h, out, 0);
}

// [net-611] a running download the partial provider serves, unless its folder is switched off for the asker
bool Library::partialFound(const FileHashes &h, SharedFile *out, quint32 deny) const
{
    PartialFinder finder;
    {
        QReadLocker l(&m_lock);
        finder = m_partialFinder;
    }
    if (!finder) return false;
    SharedFile f;
    if (!finder(h, &f) || (f.netsOff & deny)) return false;
    if (out) *out = f;
    return true;
}

bool Library::findByHashFor(const FileHashes &h, SharedFile *out, quint32 deny) const
{
    {
        QReadLocker l(&m_lock);
        const QString p = findPathLocked(h, deny);
        if (!p.isEmpty()) {
            if (out) *out = m_entries.value(p).file;
            return true;
        }
    }
    return partialFound(h, out, deny);
}

QByteArray Library::read(const FileHashes &h, qint64 offset, qint64 length)
{
    return readFor(h, offset, length, 0);
}

QByteArray Library::readFor(const FileHashes &h, qint64 offset, qint64 length, quint32 deny)
{
    QString path;
    PartialReader reader;
    {
        QReadLocker l(&m_lock);
        path = findPathLocked(h, deny);
        reader = m_partialReader;
    }
    if (path.isEmpty()) {
        if (!reader || (deny && !partialFound(h, nullptr, deny))) return QByteArray();
        return reader(h, offset, length);
    }
    if (offset < 0 || length <= 0) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (offset >= f.size()) return {};
    if (!f.seek(offset)) return {};
    return f.read(qMin<qint64>(length, 64 * 1024 * 1024));
}

QList<QByteArray> Library::ed2kPartHashes(const FileHashes &h) const
{
    return ed2kPartHashesFor(h, 0);
}

QList<QByteArray> Library::ed2kPartHashesFor(const FileHashes &h, quint32 deny) const
{
    PartialDetails details;
    {
        QReadLocker l(&m_lock);
        const QString p = findPathLocked(h, deny);
        if (!p.isEmpty()) return m_entries.value(p).ed2kParts;
        details = m_partialDetails;
    }
    // [up-1] a running download: only the trusted set its own parts are checked against
    QList<QByteArray> parts;
    if (details && (!deny || partialFound(h, nullptr, deny)) && details(h, nullptr, &parts)) return parts;
    return {};
}

bool Library::partialRanges(const FileHashes &h, QList<QPair<qint64, qint64>> *have) const
{
    return partialRangesFor(h, have, 0);
}

bool Library::partialRangesFor(const FileHashes &h, QList<QPair<qint64, qint64>> *have, quint32 deny) const
{
    PartialDetails details;
    {
        QReadLocker l(&m_lock);
        if (!findPathLocked(h, deny).isEmpty()) return false;   // a complete shared file
        details = m_partialDetails;
    }
    if (!details || (deny && !partialFound(h, nullptr, deny))) return false;
    return details(h, have, nullptr);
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
    return partialSharesFor(0);
}

QList<SharedFile> Library::partialSharesFor(quint32 deny) const
{
    PartialLister lister;
    {
        QReadLocker l(&m_lock);
        lister = m_partialLister;
    }
    QList<SharedFile> out;
    if (!lister) return out;
    for (const SharedFile &f : lister()) {
        if (f.netsOff & deny) continue;   // [net-611] downloaded into a folder switched off for the asker
        QReadLocker l(&m_lock);
        if (findPathLocked(f.hashes, deny).isEmpty()) out << f;   // a complete shared file is not a partial one
    }
    return out;
}

// [net-611] shared, only not for this network: the content is in the library (or downloading), every copy of it off
bool Library::offHereFor(const FileHashes &h, quint32 deny) const
{
    if (!deny || h.isEmpty()) return false;
    if (findByHashFor(h, nullptr, deny)) return false;
    return findByHashFor(h, nullptr, 0);
}

QList<QByteArray> Library::aichPartHashes(const FileHashes &h) const
{
    return aichPartHashesFor(h, 0);
}

QList<QByteArray> Library::aichPartHashesFor(const FileHashes &h, quint32 deny) const
{
    QReadLocker l(&m_lock);
    const QString p = findPathLocked(h, deny);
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
        // [mine-614h] [mine-614i] not compared yet: under its new name neither, from the same moment as its entry (a
        // network that looks it up by hash in between finds it hidden)
        QHash<QString, AfterBusy> marks;
        {
            QStringList in;
            for (auto it = m_afterBusy.cbegin(); it != m_afterBusy.cend(); ++it)
                if (isUnder(it.key(), from)) in << it.key();
            for (const QString &p : std::as_const(in)) marks.insert(moved(p), m_afterBusy.take(p));
        }
        for (const QString &k : std::as_const(keys)) {
            Entry e = m_entries.take(k);
            unindexLocked(e);
            const QString np = moved(k);
            if (auto old = m_entries.find(np); old != m_entries.end())   // an entry of a file that was there once
                eraseEntryLocked(old);   // [mine-614i] with its mark (a moved one comes with its own entry)
            e.file.path = np;
            e.file.name = QFileInfo(np).fileName().normalized(QString::NormalizationForm_C);   // [mac-1]
            e.file.type = mediaTypeForFileName(e.file.name);
            if (const auto mk = marks.constFind(np); mk != marks.cend()) m_afterBusy.insert(np, *mk);   // [mine-614i]
            if (e.file.hashed) indexEntryLocked(e);
            m_entries.insert(np, e);
            moves << qMakePair(k, np);
        }
        entriesChanged();   // [iss-64]
        // [mine-614i] looked at under the new name (a look that runs answers for the old one: dropped)
        for (auto it = marks.cbegin(); it != marks.cend(); ++it)
            if (m_afterBusy.contains(it.key())) m_toLook.insert(it.key());
        // [net-611] the choices of the folder and of those below it go with it
        for (const auto &m : m_nets.move(from, to)) {
            KvStore(m_db).remove(QStringLiteral("folderNets"), m.first);
            if (m_netIds.contains(m.first)) m_netIds.insert(m.second, m_netIds.take(m.first));
            if (m_netUnknown.contains(m.first)) m_netUnknown.insert(m.second, m_netUnknown.take(m.first));
        }
        for (const auto &m : std::as_const(moves)) stampLocked(m_entries[m.second]);
        for (auto it = m_spellings.begin(); it != m_spellings.end();)   // asked for under another spelling: no longer
            it = isUnder(it.key(), from) ? m_spellings.erase(it) : std::next(it);
    }
    // [hash-614] being read now (the rename held it: HashGate::hold, the job waits with the file closed): read on under
    // the new name from where it was, its result comes under that name
    {
        QStringList running;
        for (auto it = m_running.cbegin(); it != m_running.cend(); ++it)
            if (isUnder(it.key(), from)) running << it.key();
        for (const QString &k : std::as_const(running)) {
            const std::shared_ptr<HashGate::Job> job = m_running.take(k);
            const QString np = moved(k);
            if (job) m_gate->setPath(*job, np);   // also one that has not begun: it begins there (HashGate::startFile)
            m_running.insert(np, job);
        }
        QWriteLocker l(&m_lock);
        for (QSet<QString> *set : {&m_again, &m_busyStopped}) {
            QStringList in;
            for (const QString &p : std::as_const(*set))
                if (isUnder(p, from)) in << p;
            for (const QString &p : std::as_const(in)) {
                set->remove(p);
                set->insert(moved(p));
            }
        }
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
    for (const QString &f : m_nets.folders())   // [net-611] stored under the new names
        if (isUnder(f, to)) saveFolderNet(f);
    qCInfo(lcLibrary) << "renamed on the disk:" << userText(from) << "->" << userText(to) << "," << moves.size() << "shared files follow without hashing";
    lookAfterBusy();   // [mine-614i] the marks that moved
    if (!moves.isEmpty() && m_started) pushRemovalNow();   // the old name leaves every network at once
    return moves;
}

// ================================================================ [net-611] networks switched off for folders
QString Library::normPathOf(const QString &path) { return normPath(path); }

static const QString kNetsNs = QStringLiteral("folderNets");

void Library::loadFolderNets()
{
    m_nets = FolderNets();
    m_netIds.clear();
    m_netUnknown.clear();
    KvStore kv(m_db);
    for (const QString &key : kv.keys(kNetsNs)) {
        const QJsonObject o = QJsonDocument::fromJson(kv.get(kNetsNs, key)).object();
        QJsonObject unknown;
        const FolderNets::Choice c = FolderNets::fromJson(o, &unknown);
        const QString folder = normPath(key);
        if (c.isEmpty() && unknown.isEmpty()) {
            kv.remove(kNetsNs, key);
            continue;
        }
        m_nets.put(folder, c);
        if (const QString id = o.value(QLatin1String("id")).toString(); !id.isEmpty()) m_netIds.insert(folder, id);
        if (!unknown.isEmpty()) m_netUnknown.insert(folder, unknown);
    }
    if (!m_nets.isEmpty()) qCInfo(lcLibrary) << "folders with networks switched off:" << m_nets.size();
}

bool Library::forgetsWithFolder(const QString &folder) const
{
    const QString f = normPath(folder);
    if (f.isEmpty()) return false;
    QList<SharedFolder> rest;
    for (const SharedFolder &e : effectiveFolders())
        if (e.path != f) rest << e;
    auto held = [&](const QString &p) {
        for (const SharedFolder &e : std::as_const(rest))
            if (isUnder(p, e.path)) return true;
        return false;
    };
    for (const QString &c : m_nets.folders())
        if (isUnder(c, f) && !held(c)) return true;
    for (const QString &x : m_excluded)
        if (isUnder(x, f) && !held(x)) return true;
    return false;
}

// [net-611] the drives noted for the shared folders, and this session's number
void Library::loadDriveNotes()
{
    KvStore kv(m_db);
    m_session = kv.get(QStringLiteral("librarySession"), QStringLiteral("n")).toInt() + 1;
    kv.put(QStringLiteral("librarySession"), QStringLiteral("n"), QByteArray::number(m_session));
    m_drives.clear();
    m_otherDriveSaid.clear();
    for (const QString &key : kv.keys(QStringLiteral("folderDrives"))) {
        const QJsonObject o = QJsonDocument::fromJson(kv.get(QStringLiteral("folderDrives"), key)).object();
        const QString drive = o.value(QLatin1String("drive")).toString();
        if (!drive.isEmpty()) m_drives.insert(normPath(key), DriveNote{drive, o.value(QLatin1String("session")).toInt()});
    }
}

// a shared folder that leaves the settings takes its note along (added again later, it starts anew)
void Library::dropUnheldDriveNotes()
{
    QSet<QString> held;
    for (const SharedFolder &f : effectiveFolders()) held.insert(f.path);
    KvStore kv(m_db);
    for (auto it = m_drives.begin(); it != m_drives.end();) {
        if (held.contains(it.key())) {
            ++it;
            continue;
        }
        kv.remove(QStringLiteral("folderDrives"), it.key());
        it = m_drives.erase(it);
    }
}

void Library::saveFolderNet(const QString &folder)
{
    KvStore kv(m_db);
    const FolderNets::Choice c = m_nets.choiceOf(folder);
    const QJsonObject unknown = m_netUnknown.value(folder);
    if (c.isEmpty() && unknown.isEmpty()) {
        kv.remove(kNetsNs, folder);
        m_netIds.remove(folder);
        return;
    }
    QJsonObject o = FolderNets::toJson(c, unknown);
    if (const QString id = m_netIds.value(folder); !id.isEmpty()) o.insert(QLatin1String("id"), id);
    o.insert(QLatin1String("set"), QDateTime::currentMSecsSinceEpoch());
    kv.put(kNetsNs, folder, QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void Library::restampAll()
{
    QElapsedTimer t;
    t.start();
    QHash<QString, quint32> perFolder;   // one walk up per folder, not per file
    QWriteLocker l(&m_lock);
    for (Entry &e : m_entries) {
        const QString dir = parentDir(e.file.path);
        auto it = perFolder.constFind(dir);
        if (it == perFolder.constEnd()) it = perFolder.insert(dir, m_nets.offAt(dir));
        e.file.netsOff = *it;
    }
    if (t.elapsed() > 50) qCInfo(lcLibrary) << "networks of" << m_entries.size() << "files set again in" << t.elapsed() << "ms";
}

// (with or without its sub folders: a shared folder switched to "without sub folders" and back keeps their choices)
bool Library::underEffectiveFolder(const QString &path) const
{
    for (const SharedFolder &f : effectiveFolders())
        if (isUnder(path, f.path)) return true;
    return false;
}

void Library::forgetNetsAt(const QString &folder, bool notify)
{
    if (m_nets.choiceOf(folder).isEmpty() && !m_netUnknown.contains(folder)) return;
    m_nets.remove(folder);
    m_netUnknown.remove(folder);
    m_netIds.remove(folder);
    KvStore(m_db).remove(kNetsNs, folder);
    qCInfo(lcLibrary) << "networks chosen for" << userText(folder) << "removed: the folder is"
                      << (notify ? "deleted" : "no longer shared");
    if (notify) emit folderNetsForgotten(folder);
}

// The owner's rule: a restriction is kept for as long as it restricts something. A shared folder that is away keeps
// its choices and exclusions (it is still in the settings); one that left the settings takes them along.
void Library::dropUnheldRestrictions()
{
    bool nets = false;
    for (const QString &f : m_nets.folders())
        if (!underEffectiveFolder(f)) {
            forgetNetsAt(f, false);
            nets = true;
        }
    const QList<SharedFolder> roots = effectiveFolders();
    QStringList unheld;
    for (const QString &x : std::as_const(m_excluded)) {
        bool held = false;
        for (const SharedFolder &f : roots)
            if (isUnder(x, f.path)) { held = true; break; }
        if (!held) unheld << x;
    }
    forgetExcluded(unheld, "no shared folder holds them");
    dropUnheldDriveNotes();
    if (nets) {
        restampAll();
        emit folderNetsChanged();
    }
}

// [net-611] D5, and the clean-up of profiles of 6.10 and older (they never removed an entry of library_excluded): the
// entries go from memory at once and from the database on the scan's thread, through a connection of its own, in
// batches of 200 (one short transaction each, a pause between them), so that neither thousands of them nor a slow disk
// hold the window. Not finished at a stop: what is left is found again at the next start. A path unshared again
// meanwhile is kept (m_forget->keep, checked under its lock before each row goes)
void Library::forgetExcluded(const QStringList &paths, const char *why)
{
    if (paths.isEmpty()) return;
    for (const QString &p : paths) m_excluded.remove(p);
    {
        QMutexLocker l(&m_forget->m);
        for (const QString &p : paths) m_forget->keep.remove(p);
    }
    if (paths.size() == 1) qCInfo(lcLibrary) << "unshared" << userText(paths.first()) << "forgotten:" << why;
    else qCInfo(lcLibrary) << paths.size() << "unshared files and folders forgotten:" << why;
    emit foldersChanged();   // (a path unshared again from here on is kept)
    const QString dbPath = m_db->path();
    if (dbPath.isEmpty() || m_stopped) {
        m_dao->removeExcluded(paths);
        return;
    }
    const std::shared_ptr<ForgetJob> job = m_forget;
    std::atomic<bool> *cancel = &m_cancel;
    m_scanPool.start([job, dbPath, paths, cancel] {
        background::lowerThread(background::Level::Low);
        const QString conn = QStringLiteral("mxlib-forget-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        {
            QSqlDatabase db = Database::openThreadConnection(dbPath, conn);
            for (qsizetype at = 0; db.isValid() && at < paths.size() && !cancel->load(); at += 200) {
                if (at > 0) QThread::msleep(20);
                if (!db.transaction()) break;
                QSqlQuery q(db);
                q.prepare(QStringLiteral("DELETE FROM library_excluded WHERE path=?"));
                for (const QString &p : paths.mid(at, 200)) {
                    QMutexLocker l(&job->m);
                    if (job->keep.contains(p)) continue;
                    q.addBindValue(p);
                    q.exec();
                }
                if (!db.commit()) db.rollback();
            }
        }
        Database::closeThreadConnection(conn);
    });
}

// [net-611] unshared again: an entry that is being forgotten on the scan's thread stays
void Library::keepExcluded(const QString &path)
{
    QMutexLocker l(&m_forget->m);
    m_forget->keep.insert(path);
}

void Library::setFolderNet(const QStringList &foldersIn, Net n, bool on)
{
    if (!FolderNets::bit(n)) return;
    QStringList changed;
    for (const QString &in : foldersIn) {
        const QString f = normPath(in);
        if (f.isEmpty() || !underEffectiveFolder(f)) continue;
        if (!m_nets.set(f, n, on)) continue;
        saveFolderNet(f);
        changed << f;
    }
    if (changed.isEmpty()) return;
    // their identities (to find a folder again that is renamed or moved outside OctoMX), read on the scan's thread: a
    // network drive that does not answer must not hold the window
    QStringList need;
    for (const QString &f : std::as_const(changed))
        if (!m_nets.choiceOf(f).isEmpty() && !m_netIds.contains(f)) need << f;
    if (!need.isEmpty() && m_started && !m_stopped) {
        QPointer<Library> self(this);
        m_scanPool.start([self, need] {
            QHash<QString, QString> ids;
            for (const QString &f : need)
                if (const QString id = folderIdentity(f); !id.isEmpty()) ids.insert(f, id);
            QMetaObject::invokeMethod(qApp, [self, ids] {
                if (!self || self->m_stopped) return;
                for (auto it = ids.cbegin(); it != ids.cend(); ++it)
                    if (!self->m_nets.choiceOf(it.key()).isEmpty() && !self->m_netIds.contains(it.key())) {
                        self->m_netIds.insert(it.key(), it.value());
                        self->saveFolderNet(it.key());
                    }
            }, Qt::QueuedConnection);
        });
    }
    qCInfo(lcLibrary) << netName(n) << (on ? "switched on" : "switched off") << "for" << changed.size() << "folder(s):"
                      << userText(changed.first());
    restampAll();
    emit folderNetsChanged();
    if (!m_started) return;
    if (on) scheduleUpdate(true);
    else pushRemovalNow();   // every network hears it at once, as for an unshared file: uploads there end
}

} // namespace mx
