// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [del-1]: the files of a deleted download go on a thread of their own (see disposer.h).
#include "core/engine/disposer.h"
#include "core/engine/proven_remove.h"

#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QTimeZone>
#include <QtCore/QSet>

#include <QtCore/QCryptographicHash>
#include <QtCore/QThread>

#include <algorithm>
#include <limits>

#ifdef Q_OS_WIN
#include <windows.h>
#include <winioctl.h>   // [own2-612] FSCTL_QUERY_ALLOCATED_RANGES
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#if defined(Q_OS_LINUX)
#include <sys/vfs.h>
#elif defined(Q_OS_MACOS) || defined(Q_OS_DARWIN)
#include <sys/mount.h>
#endif
#include <unistd.h>
#endif

namespace mx::engine {

namespace {
// [del2] the latest time the file's content or its entry changed, as far as the system tells: modification, metadata
// change (Linux: a rename, cp -p, chmod), birth (a copy made now keeps an old modification time) and, on Windows, the
// NTFS change time (a move into the folder). A file copied or moved into the path after a time is seen as newer.
qint64 changedAtMs(const QFileInfo &fi)
{
    qint64 t = 0;
    for (const QDateTime &d : {fi.lastModified(), fi.metadataChangeTime(), fi.birthTime()})
        if (d.isValid()) t = qMax(t, d.toMSecsSinceEpoch());
#ifdef Q_OS_WIN
    const std::wstring path = QDir::toNativeSeparators(fi.absoluteFilePath()).toStdWString();
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        FILE_BASIC_INFO info{};
        if (GetFileInformationByHandleEx(h, FileBasicInfo, &info, sizeof info)) {
            // 100 ns steps since 1601
            const qint64 ms = (info.ChangeTime.QuadPart - 116444736000000000LL) / 10000;
            t = qMax(t, ms);
        }
        CloseHandle(h);
    } else {
        t = std::numeric_limits<qint64>::max();   // cannot be looked at: newer than any limit, it stays
    }
#endif
    return t;
}

bool onDisk(const QString &p)
{
    const QFileInfo fi(p);
    return fi.exists() || fi.isSymLink();
}

bool isLink(const QFileInfo &fi)
{
    return fi.isSymLink() || fi.isJunction();
}

Qt::CaseSensitivity pathCase()
{
#ifdef Q_OS_WIN
    return Qt::CaseInsensitive;
#else
    return Qt::CaseSensitive;
#endif
}

// strictly below `base` (both cleaned, '/')
bool below(const QString &base, const QString &abs)
{
    const QString b = base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/');
    return abs.size() > b.size() && abs.startsWith(b, pathCase());
}

// a folder between `base` and `abs` (base itself not) is a symbolic link or a junction
bool linkBetween(const QString &base, const QString &abs, QHash<QString, bool> &cache)
{
    for (QString d = QFileInfo(abs).path(); below(base, d); d = QFileInfo(d).path()) {
        auto it = cache.constFind(d);
        if (it == cache.constEnd()) it = cache.insert(d, isLink(QFileInfo(d)));
        if (*it) return true;
    }
    return false;
}

// [del2] claims are compared without case on every system (macOS, FAT and SMB under Linux): a claim too many only
// keeps a file. [del-611] and in one normal form (macOS takes a name written decomposed, NFD, and composed, NFC, for one
// file; a torrent's names come in either)
QString claimKey(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).normalized(QString::NormalizationForm_C).toCaseFolded();
}

struct Claims {
    QSet<QString> exact;
    QStringList keys;   // every claim, for "a claim below"
    explicit Claims(const QStringList &paths)
    {
        for (const QString &p : paths) {
            if (p.isEmpty()) continue;
            const QString k = claimKey(p);
            exact.insert(k);
            keys << k;
        }
    }
    // the path is claimed, or lies in a claimed folder
    bool covers(const QString &abs) const
    {
        // the path and each folder above it: a few look-ups, also with the files of hundreds of downloads claimed
        for (QString d = claimKey(abs);;) {
            if (exact.contains(d)) return true;
            const QString up = QFileInfo(d).path();
            if (up.size() >= d.size()) return false;
            d = up;
        }
    }
    // something claimed lies in this folder
    bool inside(const QString &dir) const
    {
        const QString k = claimKey(dir);
        for (const QString &c : keys)
            if (below(k, c)) return true;
        return false;
    }
};

bool rootLike(const QString &abs)
{
    const QString c = QDir::cleanPath(abs);
    if (c == QLatin1String("/")) return true;
    if (c.size() >= 2 && c.size() <= 3 && c.at(1) == QLatin1Char(':')) return true;   // "C:", "C:/"
    if (c.startsWith(QLatin1String("//"))) return c.count(QLatin1Char('/')) <= 3;        // "//server/share"
    return false;
}

// an absolute file path of a plan (Finished, Partial, parts): absolute, already clean, not a root, with a name
bool safeAbsolute(const QString &path)
{
    const QString p = QDir::fromNativeSeparators(path);
    return !p.isEmpty() && QDir::isAbsolutePath(p) && QDir::cleanPath(p) == p && !rootLike(p) && !QFileInfo(p).fileName().isEmpty()
           && !p.split(QLatin1Char('/')).contains(QStringLiteral(".."));
}

QVariantList toList(const QList<qint64> &v)
{
    QVariantList out;
    out.reserve(v.size());
    for (qint64 x : v) out << x;
    return out;
}
} // namespace

QString pathKey(const QString &path)
{
    const QString c = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
    return c.toCaseFolded();
#elif defined(Q_OS_MACOS)
    return c.normalized(QString::NormalizationForm_C).toCaseFolded();   // [del-611] as APFS and HFS+ compare names
#else
    return c;
#endif
}

bool safeRelative(const QString &rel)
{
    if (rel.isEmpty() || rel.startsWith(QLatin1Char('/')) || rel.startsWith(QLatin1Char('\\')) || QDir::isAbsolutePath(rel)) return false;
#ifdef Q_OS_WIN
    if (rel.contains(QLatin1Char(':'))) return false;   // a drive letter or a stream (on Linux ':' is a character of names)
#endif
    QString parts = rel;
    parts.replace(QLatin1Char('\\'), QLatin1Char('/'));
    for (const QString &part : parts.split(QLatin1Char('/')))
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String("..")) return false;
    return true;
}

mx::FileFate fateWithoutNote(const QString &path, const QString &home, bool restricts)   // [del-611]
{
    using mx::FileFate;
    const QFileInfo fi(path);
    if (fi.exists()) return FileFate::Same;
    const auto dangling = [](const QString &p) {
        const QFileInfo l(p);
        return l.isSymLink() && !l.exists();
    };
    const auto lookable = [](const QFileInfo &d) {
#ifdef Q_OS_WIN
        return d.isReadable();
#else
        return d.isReadable() && d.isExecutable();
#endif
    };
    if (dangling(fi.absoluteFilePath())) return FileFate::Away;
    QString dir = QDir::cleanPath(fi.absolutePath());
    const bool folderThere = QFileInfo::exists(dir);
    if (folderThere && !lookable(QFileInfo(dir))) return FileFate::Away;
    if (folderThere && !restricts) return FileFate::Deleted;
    while (!QFileInfo::exists(dir)) {
        if (dangling(dir)) return FileFate::Away;
        const QString up = QDir::cleanPath(QFileInfo(dir).absolutePath());
        if (up == dir) return FileFate::Away;   // nothing of it is there: a drive letter or a share that is not there
        dir = up;
    }
    const QFileInfo d(dir);
    if (!lookable(d) || (!folderThere && QDir(dir).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)))
        return FileFate::Away;   // an empty folder above it may be where a drive is mounted when it is there
    // the nearest folder that is there is where drives are mounted (/media, /media/<user>, /mnt, /run/media/<user>,
    // /Volumes): the drive below it may be away
    const QString above = QDir::cleanPath(QFileInfo(dir).absolutePath());
    for (const char *m : {"/media", "/mnt", "/run/media", "/Volumes"})
        // also when that folder itself is not there (no drive mounted yet; /media on a Mac): then the nearest one lies above it
        if (dir == QLatin1String(m)
            || (path.startsWith(QLatin1String(m) + QLatin1Char('/')) && (dir == QLatin1String("/") || QLatin1String(m).startsWith(dir + QLatin1Char('/')))))
            return FileFate::Away;
    for (const char *m : {"/media", "/run/media"})
        if (above == QLatin1String(m)) return FileFate::Away;
    const QString homeRoot = home.isEmpty() ? QString() : mx::storageRootOf(home + QStringLiteral("/."));
    const QString here = mx::storageRootOf(dir + QStringLiteral("/."));
    if (homeRoot.isEmpty() || here.isEmpty() || mx::normalizedRoot(here) != mx::normalizedRoot(homeRoot)
        || mx::volumeIdentityOf(here) != mx::volumeIdentityOf(homeRoot))
        return FileFate::Away;
    return FileFate::Deleted;
}

QString planProblem(const DiskPlan &plan)
{
    switch (plan.kind) {
    case DiskPlan::Kind::None:
        return {};
    case DiskPlan::Kind::Torrent: {
        const QString save = QDir::fromNativeSeparators(plan.save);
        if (save.isEmpty() || !QDir::isAbsolutePath(save) || QDir::cleanPath(save) != save) return QStringLiteral("its folder is not a clean absolute path");
        if (plan.done.size() > plan.files.size()) return QStringLiteral("damaged");
        for (const QString &rel : plan.files) {
            if (!safeRelative(rel) || !below(save, QDir::cleanPath(QDir(save).absoluteFilePath(rel))))
                return QStringLiteral("a file path that is not below its folder: ") + rel;
        }
        for (const QString &rel : plan.preexisting)
            if (!safeRelative(rel)) return QStringLiteral("a kept path that is not below its folder: ") + rel;
        if (!plan.parts.isEmpty()) {
            const QFileInfo pf(plan.parts);
            if (!safeAbsolute(plan.parts) || pathKey(pf.path()) != pathKey(save) || !pf.fileName().startsWith(QLatin1Char('.'))
                || !pf.fileName().endsWith(QLatin1String(".parts")))
                return QStringLiteral("its .parts path is not in its folder");
        }
        return {};
    }
    case DiskPlan::Kind::Finished:
    case DiskPlan::Kind::Partial:
        if (!plan.path.isEmpty() && !safeAbsolute(plan.path)) return QStringLiteral("its path is not a clean absolute file path");
        return {};
    }
    return QStringLiteral("damaged");
}

FileStamp stampOf(const QString &path)
{
    FileStamp st;
    const QFileInfo fi(path);
    if (isLink(fi)) {
        st.link = true;
        st.target = fi.symLinkTarget();
        return st;
    }
    if (!fi.exists()) return st;
    st.size = fi.isDir() ? -2 : fi.size();
    st.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    if (!fi.isDir()) st.id = mx::fileIdentityOf(path);   // [del-611]
    st.fresh = true;
    return st;
}

QVariantMap stampsToVariant(const Stamps &s)
{
    QVariantMap m;
    for (auto it = s.cbegin(); it != s.cend(); ++it)
        m.insert(it.key(), QVariantList{it->size, it->mtimeMs, it->link, it->target, it->id.toVariant()});   // [del-611] its identity
    return m;
}

Stamps stampsFromVariant(const QVariantMap &m)
{
    Stamps s;
    for (auto it = m.cbegin(); it != m.cend(); ++it) {
        const QVariantList l = it->toList();
        if (l.size() != 4 && l.size() != 5) continue;   // [del-611] 6.10 wrote 4 (no identity: such a file is never deleted)
        FileStamp st;
        st.size = l.at(0).toLongLong();
        st.mtimeMs = l.at(1).toLongLong();
        st.link = l.at(2).toBool();
        st.target = l.at(3).toString();
        if (l.size() == 5) st.id = mx::FileIdentity::fromVariant(l.at(4).toMap());
        s.insert(it.key(), st);
    }
    return s;
}

QVariantMap DiskPlan::toVariant() const
{
    QVariantMap m;
    m.insert(QStringLiteral("kind"), int(kind));
    m.insert(QStringLiteral("finished"), finished);
    m.insert(QStringLiteral("total"), total);
    m.insert(QStringLiteral("save"), save);
    m.insert(QStringLiteral("files"), files);
    m.insert(QStringLiteral("done"), toList(done));
    m.insert(QStringLiteral("pre"), preexisting);
    m.insert(QStringLiteral("ownKnown"), ownKnown);
    m.insert(QStringLiteral("topExisted"), topExisted);
    m.insert(QStringLiteral("parts"), parts);
    if (!unproven.isEmpty()) {   // [own2-612]
        m.insert(QStringLiteral("unproven"), unproven);
        m.insert(QStringLiteral("takenMs"), takenMs);
    }
    m.insert(QStringLiteral("path"), path);
    m.insert(QStringLiteral("adopted"), adopted);
    m.insert(QStringLiteral("size"), size);
    m.insert(QStringLiteral("held"), held);
    m.insert(QStringLiteral("recDone"), recDone);
    m.insert(QStringLiteral("ownPart"), ownPart);
    m.insert(QStringLiteral("busy"), busy);
    return m;
}

DiskPlan DiskPlan::fromVariant(const QVariantMap &m)
{
    DiskPlan p;
    const int k = m.value(QStringLiteral("kind")).toInt();
    p.kind = k >= int(Kind::None) && k <= int(Kind::Partial) ? Kind(k) : Kind::None;
    p.finished = m.value(QStringLiteral("finished")).toBool();
    p.total = m.value(QStringLiteral("total")).toLongLong();
    p.save = m.value(QStringLiteral("save")).toString();
    p.files = m.value(QStringLiteral("files")).toStringList();
    for (const QVariant &v : m.value(QStringLiteral("done")).toList()) p.done << v.toLongLong();
    p.preexisting = m.value(QStringLiteral("pre")).toStringList();
    p.ownKnown = m.value(QStringLiteral("ownKnown")).toBool();
    p.topExisted = m.value(QStringLiteral("topExisted")).toBool();
    p.parts = m.value(QStringLiteral("parts")).toString();
    p.unproven = m.value(QStringLiteral("unproven")).toMap();   // [own2-612]
    p.takenMs = m.value(QStringLiteral("takenMs")).toLongLong();
    p.path = m.value(QStringLiteral("path")).toString();
    p.adopted = m.value(QStringLiteral("adopted")).toBool();
    p.size = m.value(QStringLiteral("size")).toLongLong();
    p.held = m.value(QStringLiteral("held")).toLongLong();
    p.recDone = m.value(QStringLiteral("recDone")).toLongLong();
    p.ownPart = m.value(QStringLiteral("ownPart"), true).toBool();
    p.busy = m.value(QStringLiteral("busy")).toStringList();
    return p;
}

namespace {
#if !defined(Q_OS_WIN)
bool holesTrusted(int fd);   // (below)
#endif
// [own2-612] the file holds only zeros and is exactly `size` bytes long (libtorrent sets a file to its full size when it
// maps it: mmap storage; one of 0 bytes is taken before, provenOwn). A link never; a read error or a stop (looked at
// every MiB): no. The ranges the file system says hold no data (a sparse file, space allocated and never written) are not
// read where that is known to be right: SEEK_DATA / SEEK_HOLE on the file systems of holesTrusted (Linux, macOS APFS),
// FSCTL_QUERY_ALLOCATED_RANGES of a sparse file (Windows); elsewhere every byte is read
bool allZero(const QString &path, qint64 size, const std::atomic<bool> *stop)
{
    constexpr qint64 kChunk = 1 << 20;
    static const QByteArray none(int(kChunk), '\0');
    const int slowMs = qEnvironmentVariableIntValue("MX_TEST_SLOW_ZERO_READ_MS");   // tests: a slow disk
    QByteArray buf(int(kChunk), Qt::Uninitialized);
    const auto stopped = [stop, slowMs] {
        if (slowMs > 0) QThread::msleep(ulong(slowMs));
        return stop && stop->load();
    };
#if defined(Q_OS_WIN)
    const std::wstring wpath = QDir::toNativeSeparators(path).toStdWString();
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    struct Close { HANDLE h; ~Close() { CloseHandle(h); } } close{h};
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER len{};
    if (!GetFileInformationByHandle(h, &info) || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
        || !GetFileSizeEx(h, &len) || len.QuadPart != size)
        return false;
    // the ranges that hold data; not a sparse file, or not told: the whole file
    QList<QPair<qint64, qint64>> ranges;
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_SPARSE_FILE)) ranges = {qMakePair(qint64(0), size)};
    FILE_ALLOCATED_RANGE_BUFFER in{};
    in.FileOffset.QuadPart = 0;
    in.Length.QuadPart = size;
    while (ranges.isEmpty()) {
        FILE_ALLOCATED_RANGE_BUFFER out[64];
        DWORD got = 0;
        const BOOL ok = DeviceIoControl(h, FSCTL_QUERY_ALLOCATED_RANGES, &in, sizeof in, out, sizeof out, &got, nullptr);
        const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && err != ERROR_MORE_DATA) {
            ranges = {qMakePair(qint64(0), size)};
            break;
        }
        const int n = int(got / sizeof(FILE_ALLOCATED_RANGE_BUFFER));
        for (int k = 0; k < n; ++k) ranges << qMakePair(qint64(out[k].FileOffset.QuadPart), qint64(out[k].FileOffset.QuadPart + out[k].Length.QuadPart));
        if (ok || n == 0) break;
        const qint64 next = ranges.last().second;
        if (next >= size) break;
        in.FileOffset.QuadPart = next;
        in.Length.QuadPart = size - next;
    }
    for (const auto &r : std::as_const(ranges)) {
        for (qint64 at = r.first; at < qMin(r.second, size);) {
            if (stopped()) return false;
            OVERLAPPED ov{};
            ov.Offset = DWORD(quint64(at) & 0xffffffffu);
            ov.OffsetHigh = DWORD(quint64(at) >> 32);
            DWORD n = 0;
            if (!ReadFile(h, buf.data(), DWORD(qMin(kChunk, qMin(r.second, size) - at)), &n, &ov) || n == 0) return false;
            if (memcmp(buf.constData(), none.constData(), n) != 0) return false;
            at += n;
        }
    }
    return true;
#else
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct Close { int fd; ~Close() { ::close(fd); } } close{fd};
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size != size) return false;
    const bool skipHoles = holesTrusted(fd);
    for (off_t pos = 0; pos < st.st_size;) {
        off_t data = pos, end = st.st_size;
#if defined(SEEK_DATA) && defined(SEEK_HOLE)
        if (skipHoles) data = ::lseek(fd, pos, SEEK_DATA);
        if (skipHoles && data < 0 && errno == ENXIO) return true;   // nothing but holes from here
        if (data < 0) data = pos;                                   // not told: every byte is read
        else if (skipHoles) {
            if (const off_t hole = ::lseek(fd, data, SEEK_HOLE); hole > data) end = hole;
        }
#endif
        for (off_t at = data; at < end;) {
            if (stopped()) return false;
            const ssize_t n = ::pread(fd, buf.data(), size_t(qMin<qint64>(kChunk, end - at)), at);
            if (n <= 0) return false;
            if (memcmp(buf.constData(), none.constData(), size_t(n)) != 0) return false;
            at += n;
        }
        pos = end;
    }
    return true;
#endif
}

// [own2-612] a file of DiskPlan::unproven is the download's: the one libtorrent made (its noted identity), one made after
// the plan while libtorrent could still write it (its birth time; none known: not proven), or an empty one for a file of
// 0 bytes, or one of only zeros (read only where `read`). A link never. atPlan: the look when the plan is taken (what is
// there now came before it: no identity read). Born after the plan counts only up to limits.notAfterMs and bornByMs
bool provenOwn(const QString &path, const QFileInfo &fi, const QVariantMap &how, qint64 takenMs, bool atPlan, bool read,
               const ListLimits &limits)
{
    if (isLink(fi) || !fi.isFile()) return false;
    // [own2-612] empty: a file of 0 bytes in the torrent; or one of a file it wanted, still at 0 bytes (libtorrent on
    // Windows makes the file before it gives it its size): nothing in it anybody could lose
    if (fi.size() == 0 && (how.value(QStringLiteral("empty")).toBool() || how.contains(QStringLiteral("zeros")))) return true;
    if (read && how.contains(QStringLiteral("zeros")) && allZero(path, how.value(QStringLiteral("zeros")).toLongLong(), limits.stop))
        return true;
    const QVariantMap origin = how.value(QStringLiteral("origin")).toMap();
    const bool after = how.value(QStringLiteral("after")).toBool() && takenMs > 0 && !atPlan && !limits.noBirthProof;
    if (origin.isEmpty() && !after) return false;
    const mx::FileIdentity now = mx::fileIdentityOf(path);
    if (!origin.isEmpty() && mx::FileIdentity::fromVariant(origin).sameFile(now)) return true;
    if (!after || !now.known || now.birth == 0) return false;
#if defined(Q_OS_WIN)
    // [own2-612] wine gives a file's last change as its creation time (a file written to after the plan would look born
    // after it): no birth time there
    static const bool wine = [] {
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll && GetProcAddress(ntdll, "wine_get_version");
    }();
    if (wine) return false;
    const qint64 bornMs = now.birth / 10000 - 11644473600000LL;   // 100 ns since 1601
#else
    const qint64 bornMs = now.birth / 1000000;                    // ns since 1970
#endif
    // [own2-612] a margin for the clocks: the plan's time and the file system's birth time are not read from one clock
    // everywhere (Windows: a file written just before the plan was seen born 1 to 2 ms after it, under wine)
    constexpr qint64 kBornSlackMs = 100;
    return bornMs > takenMs + kBornSlackMs && (limits.notAfterMs <= 0 || bornMs <= limits.notAfterMs) && (limits.bornByMs <= 0 || bornMs <= limits.bornByMs);
}
} // namespace

int applyLeftWord(DiskPlan &plan, const QList<qint64> &written, const QMap<int, QVariantMap> &origins, const QString &savePath)
{
    if (savePath.isEmpty() || plan.save.isEmpty() || pathKey(savePath) != pathKey(plan.save)) return -1;   // [own2-612] Q3
    int proved = 0;
    for (auto it = plan.unproven.begin(); it != plan.unproven.end();) {
        QVariantMap how = it->toMap();
        bool ok = false;
        const int i = how.value(QStringLiteral("index")).toInt(&ok);
        if (!ok || i < 0) {
            ++it;
            continue;
        }
        if (how.contains(QStringLiteral("after")) && i < written.size() && written.at(i) > 0) {   // wanted then, written since
            it = plan.unproven.erase(it);
            ++proved;
            continue;
        }
        how.remove(QStringLiteral("after"));
        if (!how.contains(QStringLiteral("origin")) && origins.contains(i)) how.insert(QStringLiteral("origin"), origins.value(i));
        *it = how;
        ++it;
    }
    return proved;
}

DownloadDiskInfo listDisk(const DiskPlan &plan, QStringList *pruneDirs, ListMode mode, const ListLimits &limits, Stamps *stamps)
{
    DownloadDiskInfo di;
    di.known = true;
    di.finished = plan.finished;
    di.total = plan.total;
    if (!planProblem(plan).isEmpty()) return di;   // [del2] when in doubt, the files stay
    const bool keptOnly = mode == ListMode::KeptOnly;
    const Claims claims(limits.claims);
    // [del2] a file the delete may take: not claimed by another download, not changed after the limit (links: stay)
    const auto mayTake = [&](const QFileInfo &fi) {
        if (claims.covers(fi.absoluteFilePath())) return false;
        if (limits.notAfterMs > 0 && (isLink(fi) || changedAtMs(fi) > limits.notAfterMs)) return false;
        return true;
    };
    QStringList own, kept;
    switch (plan.kind) {
    case DiskPlan::Kind::None:
        break;
    case DiskPlan::Kind::Torrent: {
        di.torrent = true;
        const QString save = QDir::fromNativeSeparators(plan.save);
        const QDir dir(save);
        di.folder = dir.absolutePath();
        const QSet<QString> pre(plan.preexisting.cbegin(), plan.preexisting.cend());
        QHash<QString, bool> linkCache;
        QString top;
        QSet<QString> dirs;
        for (int i = 0; i < plan.files.size(); ++i) {
            const QString &rel = plan.files.at(i);
            const QString p = QDir::cleanPath(dir.absoluteFilePath(rel));
            if (rel.contains(QLatin1Char('/'))) {
                if (top.isEmpty()) top = rel.section(QLatin1Char('/'), 0, 0);
                // [del2] ends also where a path stops getting shorter (the old loop never ended at "/")
                for (QString d = QFileInfo(rel).path(); !d.isEmpty() && d != QLatin1String("."); ) {
                    dirs.insert(QDir::cleanPath(dir.absoluteFilePath(d)));
                    const QString up = QFileInfo(d).path();
                    if (up.size() >= d.size()) break;
                    d = up;
                }
            }
            bool stays = !plan.ownKnown || pre.contains(rel);
            // [own2-612] nothing of it written by this download: it goes only as proven its own
            const auto up = stays ? plan.unproven.constEnd() : plan.unproven.constFind(rel);
            if (keptOnly && !stays && up == plan.unproven.constEnd()) continue;   // only the files that stay are looked at
            if (!onDisk(p)) continue;
            const QFileInfo fi(p);
            if (up != plan.unproven.constEnd() && !provenOwn(p, fi, up->toMap(), plan.takenMs, keptOnly, mode == ListMode::Dispose || limits.readContent, limits))
                stays = true;
            // [del2] below a link or junction (the file is elsewhere), a folder at a file's path, a junction there
            if (stays || linkBetween(save, p, linkCache) || (fi.isDir() && !fi.isSymLink()) || fi.isJunction()) {
                kept << p;
                continue;
            }
            if (keptOnly) continue;
            if (!mayTake(fi)) continue;   // [del2] another download's, or changed later: stays, not shown as kept
            own << p;
            if (stamps) stamps->insert(p, stampOf(p));
            di.bytes += trash::allocatedSize(p);   // [del-611] what its delete frees (a sparse file: what was written)
        }
        if (keptOnly) break;
        if (!plan.parts.isEmpty() && onDisk(plan.parts)) {
            const QFileInfo pf(plan.parts);
            if (pf.isFile() && !isLink(pf) && mayTake(pf)) {
                own << plan.parts;
                if (stamps) stamps->insert(plan.parts, stampOf(plan.parts));
                di.bytes += trash::allocatedSize(plan.parts);   // [del-611] freed too (not counted as a file of the question)
            }
        }
        if (!top.isEmpty() && plan.ownKnown && !plan.topExisted && pruneDirs) {
            // [del-611] never a folder as one (a delete is for good): the files go one by one, then the torrent's own
            // folders that are empty then, deepest first; whatever else is in them stays, and so do they
            QStringList ds;
            for (const QString &d : std::as_const(dirs))
                if (!linkBetween(save, d + QStringLiteral("/x"), linkCache) && !isLink(QFileInfo(d))) ds << d;
            std::sort(ds.begin(), ds.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
            *pruneDirs = ds;
        }
        break;
    }
    case DiskPlan::Kind::Finished: {
        const QString &p = plan.path;
        if (!p.isEmpty() && onDisk(p)) {
            const QFileInfo fi(p);
            di.folder = fi.absolutePath();
            if (plan.adopted) {
                kept << p;
            } else if (keptOnly) {
                break;
            } else if (fi.isFile() && !fi.isJunction() && (plan.size <= 0 || fi.size() == plan.size)) {
                if (!mayTake(fi)) break;
                own << p;
                if (stamps) stamps->insert(p, stampOf(p));
                di.bytes = trash::allocatedSize(p);   // [del-611] what its delete frees
            } else {
                kept << p;
            }
        }
        break;
    }
    case DiskPlan::Kind::Partial: {
        const QString &p = plan.path;
        if (keptOnly && plan.ownPart) break;
        if (!p.isEmpty() && onDisk(p)) {
            const QFileInfo fi(p);
            di.folder = fi.absolutePath();
            if ((fi.isDir() && !fi.isSymLink()) || fi.isJunction()) {   // [del2] never a folder
                kept << p;
            } else if (keptOnly || mayTake(fi)) {
                own << p;
                if (stamps) stamps->insert(p, stampOf(p));
                di.bytes = trash::allocatedSize(p);   // [del-611] what its delete frees
                if (!plan.ownPart) di.inPlaceFile = p;   // [slsk-1]
            }
        }
        if (keptOnly) own.clear();
        break;
    }
    }
    di.paths = own;
    di.kept = kept;
    return di;
}

namespace {
// [del2] the stamped paths that are still what they were; a folder goes as one only when every file in it is one of
// them, else its files that are go one by one and its folders when they are empty
QStringList stillTheSame(const DisposeJob &job, QStringList *prune, int *skipped)
{
    const Claims claims(job.limits.claims);
    QHash<QString, bool> linkCache;
    const QString save = QDir::fromNativeSeparators(job.save);
    QStringList out;
    const auto fileOk = [&](const QString &p) {
        const auto it = job.stamps.constFind(p);
        if (it == job.stamps.constEnd() || claims.covers(p)) return false;
        if (!save.isEmpty() && (!below(save, p) || linkBetween(save, p, linkCache))) return false;
        return stampOf(p) == *it;
    };
    for (const QString &raw : job.paths) {
        const QString p = QDir::cleanPath(QDir::fromNativeSeparators(raw));
        const QFileInfo fi(p);
        if (!onDisk(p)) continue;
        if (job.stamps.contains(p)) {
            if (fileOk(p)) out << p;
            else ++*skipped;
            continue;
        }
        if (!fi.isDir() || isLink(fi) || claims.covers(p) || claims.inside(p)
            || (!save.isEmpty() && (!below(save, p) || linkBetween(save, p, linkCache)))) {
            ++*skipped;
            continue;
        }
        // a folder that was to go as one; [del2] its folders: only the torrent's own (the job's pruneDirs) are removed
        QSet<QString> ownDirs;
        for (const QString &d : job.pruneDirs) ownDirs.insert(QDir::cleanPath(QDir::fromNativeSeparators(d)));
        QStringList files, dirs;
        if (ownDirs.contains(p)) dirs << p;
        bool whole = ownDirs.contains(p);
        QDirIterator it(p, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QFileInfo f = it.nextFileInfo();
            const QString fp = QDir::cleanPath(f.absoluteFilePath());
            if (f.isDir() && !isLink(f)) {
                if (ownDirs.contains(fp)) dirs << fp;
                else whole = false;
                continue;
            }
            if (fileOk(fp) && !linkBetween(p, fp, linkCache)) files << fp;
            else whole = false;
        }
        // [del-611] never as one (6.10 wrote a torrent's top folder into its delete): its files that are still what they
        // were, then its own folders when they are empty
        if (!whole) ++*skipped;
        out << files;
        std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
        if (prune) {
            QStringList rest;
            for (const QString &d : std::as_const(*prune))
                if (!dirs.contains(d)) rest << d;
            *prune = dirs + rest;
        }
    }
    return out;
}
} // namespace

// ============================================================================ [after2] the content rule

std::function<void(const QString &path)> g_contentReadHook;

// the content rule through a reader (Windows: the handle of removeIfProven); every byte is read
bool contentFits(const std::function<bool(qint64, char *, qint64)> &read, qint64 size, const ContentRule &r,
                 const std::atomic<bool> *stop, QString *why)
{
    auto no = [why](const char *w) {
        if (why) *why = QString::fromLatin1(w);
        return false;
    };
    if (size > r.maxSize) return no("larger than the torrent's file");
    if (size == 0) return r.emptyOk && r.maxSize > 0 ? true : no("empty");
    QList<ContentPart> ps = r.parts;
    std::sort(ps.begin(), ps.end(), [](const ContentPart &x, const ContentPart &y) { return x.offset < y.offset; });
    QByteArray buf(1 << 20, Qt::Uninitialized);
    bool first = true, verified = false;
    const auto chunk = [&](qint64 at, qint64 n) {
        if (stop && stop->load()) return false;
        if (!read(at, buf.data(), n)) return false;
        if (first) {
            first = false;
            if (g_contentReadHook) g_contentReadHook(QString());
        }
        return true;
    };
    const auto zero = [&](qint64 from, qint64 to) {
        for (qint64 cur = from; cur < to;) {
            const qint64 n = qMin<qint64>(buf.size(), to - cur);
            if (!chunk(cur, n)) return false;
            for (qint64 k = 0; k < n; ++k)
                if (buf.at(k) != 0) return false;
            cur += n;
        }
        return true;
    };
    qint64 pos = 0;
    for (const ContentPart &p : std::as_const(ps)) {
        if (p.offset < pos || p.length <= 0 || (!p.written && p.sha1.isEmpty() && p.bytes.isEmpty())) return no("its ranges are not known");
        if (p.written && !r.origin.proves()) return no("its ranges are not known");   // [frag-611] blocks: only with an origin that proves
        if (p.written && r.changeSince == 3) return no("its file system keeps no change time");   // [frag-611]
        if (p.written && r.changeSince == 2) return no("written to after libtorrent's last write");   // [frag-611]
        if (p.written && r.changeSince != 1) return no("libtorrent's last write is not known");
        if (p.offset + p.length > size) return no("shorter than what the torrent has of it");
        if (!zero(pos, p.offset)) return no("data where the torrent has none");
        if (p.written) {   // libtorrent's own writes (the caller compared the origin): not read
            verified = true;
            pos = p.offset + p.length;
            continue;
        }
        QCryptographicHash h(QCryptographicHash::Sha1);
        for (qint64 done = 0; done < p.length;) {
            const qint64 n = qMin<qint64>(buf.size(), p.length - done);
            if (!chunk(p.offset + done, n)) return no("other data where the torrent has a piece");
            if (!p.sha1.isEmpty()) h.addData(QByteArrayView(buf.constData(), n));
            else if (QByteArrayView(buf.constData(), n) != QByteArrayView(p.bytes).mid(done, n)) return no("other data where the torrent has a piece");
            done += n;
        }
        if (!p.sha1.isEmpty() ? h.result() != p.sha1 : p.bytes.size() != p.length) return no("other data where the torrent has a piece");
        verified = true;
        pos = p.offset + p.length;
    }
    if (!zero(pos, size)) return no("data where the torrent has none");
    return verified ? true : no("nothing of it to verify");
}

#if !defined(Q_OS_WIN)
namespace {
qint64 nsOf(const struct timespec &t) { return qint64(t.tv_sec) * 1000000000LL + t.tv_nsec; }
#if defined(Q_OS_MACOS) || defined(Q_OS_DARWIN)
const struct timespec &mtimOf(const struct stat &s) { return s.st_mtimespec; }
const struct timespec &ctimOf(const struct stat &s) { return s.st_ctimespec; }
#else
const struct timespec &mtimOf(const struct stat &s) { return s.st_mtim; }
const struct timespec &ctimOf(const struct stat &s) { return s.st_ctim; }
#endif
bool sameFile(const struct stat &s, const ContentRule &r)
{
    return r.identity && quint64(s.st_dev) == r.dev && quint64(s.st_ino) == r.ino && qint64(s.st_size) == r.size
           && nsOf(mtimOf(s)) == r.mtimeNs && nsOf(ctimOf(s)) == r.ctimeNs;
}
struct Fd {
    int fd = -1;
    ~Fd() { if (fd >= 0) ::close(fd); }
};
// holes are skipped only on local file systems whose SEEK_HOLE is known to be right (ext4, xfs, btrfs, tmpfs, apfs);
// elsewhere (FUSE, NFS, others) every byte is read (reviewer: a hole reported over data would count as zero)
bool holesTrusted(int fd)
{
#if defined(Q_OS_LINUX)
    struct statfs fs;
    if (::fstatfs(fd, &fs) != 0) return false;
    switch (static_cast<unsigned long>(fs.f_type)) {
    case 0xEF53UL:       // ext2/3/4
    case 0x58465342UL:   // xfs
    case 0x9123683EUL:   // btrfs
    case 0x01021994UL:   // tmpfs
        return true;
    default:
        return false;
    }
#elif defined(Q_OS_MACOS) || defined(Q_OS_DARWIN)
    struct statfs fs;
    return ::fstatfs(fd, &fs) == 0 && qstrcmp(fs.f_fstypename, "apfs") == 0 && (fs.f_flags & MNT_LOCAL);
#else
    Q_UNUSED(fd)
    return false;
#endif
}
// [from, to) of fd: every byte zero; holes skipped where the system names them, never taken as proof
bool zeroRange(int fd, qint64 from, qint64 to, const std::atomic<bool> *stop, bool *firstRead, const QString &path)
{
    const bool skipHoles = holesTrusted(fd);
    QByteArray buf(1 << 20, Qt::Uninitialized);
    qint64 cur = from;
    while (cur < to) {
        if (stop && stop->load()) return false;
        qint64 dataEnd = to;
#ifdef SEEK_DATA
        const off_t d = skipHoles ? ::lseek(fd, off_t(cur), SEEK_DATA) : off_t(-1);
        if (skipHoles && d < 0 && errno == ENXIO) return true;   // no data from here to the end of the file
        if (d >= 0) {
            if (qint64(d) >= to) return true;
            cur = qMax(cur, qint64(d));
            const off_t h = ::lseek(fd, off_t(cur), SEEK_HOLE);
            if (h > off_t(cur)) dataEnd = qMin(to, qint64(h));
        }
#endif
        while (cur < dataEnd) {
            if (stop && stop->load()) return false;
            const qint64 n = qMin<qint64>(buf.size(), dataEnd - cur);
            const ssize_t got = ::pread(fd, buf.data(), size_t(n), off_t(cur));
            if (got != ssize_t(n)) return false;   // a short read: not known
            for (qint64 k = 0; k < n; ++k)
                if (buf.at(k) != 0) return false;
            cur += n;
            if (*firstRead) {
                *firstRead = false;
                if (g_contentReadHook) g_contentReadHook(path);
            }
        }
    }
    return true;
}
bool partFits(int fd, const ContentPart &p, const std::atomic<bool> *stop, bool *firstRead, const QString &path)
{
    QByteArray buf(1 << 20, Qt::Uninitialized);
    QCryptographicHash h(QCryptographicHash::Sha1);
    qint64 done = 0;
    while (done < p.length) {
        if (stop && stop->load()) return false;
        const qint64 n = qMin<qint64>(buf.size(), p.length - done);
        const ssize_t got = ::pread(fd, buf.data(), size_t(n), off_t(p.offset + done));
        if (got != ssize_t(n)) return false;
        if (!p.sha1.isEmpty()) h.addData(QByteArrayView(buf.constData(), n));
        else if (QByteArrayView(buf.constData(), n) != QByteArrayView(p.bytes).mid(done, n)) return false;
        done += n;
        if (*firstRead) {
            *firstRead = false;
            if (g_contentReadHook) g_contentReadHook(path);
        }
    }
    if (!p.sha1.isEmpty()) return h.result() == p.sha1;
    return p.bytes.size() == p.length;
}
} // namespace

bool takeIdentity(const QString &path, ContentRule *rule)
{
    struct stat s {};
    if (::lstat(QFile::encodeName(path).constData(), &s) != 0 || !S_ISREG(s.st_mode)) return false;
    rule->identity = true;
    rule->dev = quint64(s.st_dev);
    rule->ino = quint64(s.st_ino);
    rule->size = qint64(s.st_size);
    rule->mtimeNs = nsOf(mtimOf(s));
    rule->ctimeNs = nsOf(ctimOf(s));
    rule->takenMs = QDateTime::currentMSecsSinceEpoch();
    return true;
}

ContentVerdict deleteByContent(const QString &saveIn, const QString &pathIn, const ContentRule &r, const std::atomic<bool> *stop, QString *why)
{
    auto kept = [why](const char *w) {
        if (why) *why = QString::fromLatin1(w);
        return ContentVerdict::Kept;
    };
    const QString save = QDir::cleanPath(QDir::fromNativeSeparators(saveIn));
    const QString path = QDir::cleanPath(QDir::fromNativeSeparators(pathIn));
    if (save.isEmpty() || !r.identity || r.maxSize < 0) return kept("not known");
    const QString rel = QDir(save).relativeFilePath(path);
    if (rel.isEmpty() || rel == QLatin1String(".") || rel.startsWith(QLatin1String("..")) || QDir::isAbsolutePath(rel)) return kept("not below its folder");
    const QStringList parts = rel.split(QLatin1Char('/'));
    for (const QString &c : parts)   // the same check of the path as on Windows (':' opens a stream there)
        if (c.isEmpty() || c == QLatin1String(".") || c == QLatin1String("..") || c.contains(QLatin1Char(':'))) return kept("not a clean path");
    // at least 2 s after the file was taken: a file another program is starting changes in that time
    const qint64 wait = r.takenMs + 2000 - QDateTime::currentMSecsSinceEpoch();
    if (wait > 0) QThread::msleep(quint64(qMin<qint64>(wait, 2000)));
    if (stop && stop->load()) return kept("stopped");
    Fd dir;
    dir.fd = ::open(QFile::encodeName(save).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir.fd < 0) return kept("its folder cannot be opened");
    for (int i = 0; i + 1 < parts.size(); ++i) {   // down without following a link
        const int n = ::openat(dir.fd, QFile::encodeName(parts.at(i)).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (n < 0) return kept("a folder on the way is a link or gone");
        ::close(dir.fd);
        dir.fd = n;
    }
    const QByteArray name = QFile::encodeName(parts.last());
    Fd f;
    f.fd = ::openat(dir.fd, name.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (f.fd < 0) return kept("cannot be opened");
    struct stat a {};
    if (::fstat(f.fd, &a) != 0 || !S_ISREG(a.st_mode)) return kept("not a plain file");
    if (a.st_nlink != 1) return kept("more than one hard link");
    if (!sameFile(a, r)) return kept("not the file libtorrent closed");
    // [frag-611] the file libtorrent made: the same device, inode and birth time as when it was first seen
    const mx::FileIdentity now = mx::fileIdentityOfFd(f.fd);
    if (r.origin.known && !r.origin.sameFile(now)) return kept("not the file libtorrent made");
    // [frag-611] on this descriptor: nobody changed it after libtorrent's last write that the worker noted (the change
    // time; the modification time can be set back by any copy program)
    ContentRule rch = r;
    rch.changeSince = !now.ctimeTrusted ? 3 : r.origin.changed == 0 || now.changed == 0 ? 0 : now.changed == r.origin.changed ? 1 : 2;
    {   // extended attributes (a resource fork on the Mac, user.* on Linux): data the content check does not see.
        // libtorrent writes none; the labels the system adds by itself are no data (security.*, a folder's default access
        // list, the Mac's quarantine, provenance (on every file a program makes there) and last use)
        QByteArray names(65536, Qt::Uninitialized);
#if defined(Q_OS_MACOS) || defined(Q_OS_DARWIN)
        const ssize_t n = ::flistxattr(f.fd, names.data(), size_t(names.size()), 0);
#else
        const ssize_t n = ::flistxattr(f.fd, names.data(), size_t(names.size()));
#endif
        if (n < 0 && errno != ENOTSUP) return kept("its attributes cannot be read");
        for (const QByteArray &a2 : names.left(qMax<ssize_t>(n, 0)).split('\0')) {
            if (a2.isEmpty() || a2.startsWith("security.") || a2.startsWith("system.posix_acl_") || a2 == "com.apple.quarantine"
                || a2 == "com.apple.provenance" || a2 == "com.apple.lastuseddate#PS") continue;
            return kept("it has extended attributes");
        }
    }
    const qint64 size = qint64(a.st_size);
    if (size > r.maxSize) return kept("larger than the torrent's file");
    if (size == 0) {
        if (!r.emptyOk || r.maxSize <= 0) return kept("empty");
    } else {
        // the content: the had ranges as verified, zero elsewhere, at least one verified
        QList<ContentPart> ps = r.parts;
        std::sort(ps.begin(), ps.end(), [](const ContentPart &x, const ContentPart &y) { return x.offset < y.offset; });
        bool firstRead = true, verified = false;
        qint64 pos = 0;
        for (const ContentPart &p : std::as_const(ps)) {
            if (p.offset < pos || p.length <= 0 || (!p.written && p.sha1.isEmpty() && p.bytes.isEmpty())) return kept("its ranges are not known");
            if (p.written && !r.origin.proves()) return kept("its ranges are not known");   // [frag-611] blocks: only with an origin that proves
            if (p.written && rch.changeSince == 3) return kept("its file system keeps no change time");   // [frag-611]
            if (p.written && rch.changeSince == 2) return kept("written to after libtorrent's last write");   // [frag-611]
            if (p.written && rch.changeSince != 1) return kept("libtorrent's last write is not known");
            if (p.offset + p.length > size) return kept("shorter than what the torrent has of it");
            if (!zeroRange(f.fd, pos, p.offset, stop, &firstRead, path)) return kept("data where the torrent has none");
            if (p.written) {   // libtorrent's own writes (the origin is compared above): not read
                verified = true;
                pos = p.offset + p.length;
                continue;
            }
            if (!partFits(f.fd, p, stop, &firstRead, path)) return kept("other data where the torrent has a piece");
            verified = true;
            pos = p.offset + p.length;
        }
        if (!zeroRange(f.fd, pos, size, stop, &firstRead, path)) return kept("data where the torrent has none");
        if (!verified) return kept("nothing of it to verify");
    }
    if (stop && stop->load()) return kept("stopped");
    struct stat b {}, c {};
    if (::fstat(f.fd, &b) != 0 || !sameFile(b, r)) return kept("changed while it was read");
    if (::fstatat(dir.fd, name.constData(), &c, AT_SYMLINK_NOFOLLOW) != 0 || c.st_dev != b.st_dev || c.st_ino != b.st_ino)
        return kept("replaced while it was read");
#if defined(Q_OS_LINUX)
    // no other program has it open (a write lease is refused then); held over the unlink. Linux only: the Mac's newer
    // headers define F_SETLEASE too, with another argument and other rules
    if (::fcntl(f.fd, F_SETLEASE, F_WRLCK) != 0) return kept("open in another program");
#endif
    const int rc = ::unlinkat(dir.fd, name.constData(), 0);
#if defined(Q_OS_LINUX)
    ::fcntl(f.fd, F_SETLEASE, F_UNLCK);
#endif
    if (rc != 0) return kept("could not be deleted");
    return ContentVerdict::Deleted;
}
#else
// Windows: the open, the checks of the handle and the delete through it are removeIfProven() (proven_remove.h, its own
// file); the content rule is the same, read through its reader
bool takeIdentity(const QString &path, ContentRule *rule)
{
    const QFileInfo fi(path);
    if (!fi.isFile() || fi.isSymLink() || fi.isJunction()) return false;
    rule->identity = true;
    rule->size = fi.size();
    rule->mtimeNs = fi.lastModified(QTimeZone::UTC).toMSecsSinceEpoch() * 1000000LL;
    rule->takenMs = QDateTime::currentMSecsSinceEpoch();
    return true;
}
ContentVerdict deleteByContent(const QString &saveIn, const QString &pathIn, const ContentRule &r, const std::atomic<bool> *stop, QString *why)
{
    const QString save = QDir::cleanPath(QDir::fromNativeSeparators(saveIn));
    const QString path = QDir::cleanPath(QDir::fromNativeSeparators(pathIn));
    if (save.isEmpty() || !r.identity || r.maxSize < 0) {
        if (why) *why = QStringLiteral("not known");
        return ContentVerdict::Kept;
    }
    const qint64 wait = r.takenMs + 2000 - QDateTime::currentMSecsSinceEpoch();
    if (wait > 0) QThread::msleep(quint64(qMin<qint64>(wait, 2000)));
    QString whyCheck;
    qint64 changed = 0;
    const ProvenRemoveResult res = removeIfProven(save, path, [&](const ProvenReader &read, qint64 size) {
        if (size != r.size) {
            whyCheck = QStringLiteral("not the file libtorrent closed");
            return false;
        }
        // [frag-611] the change time on the handle against libtorrent's last write that the worker noted
        ContentRule rc = r;
        rc.changeSince = changed < 0 ? 3 : r.origin.changed == 0 || changed == 0 ? 0 : changed == r.origin.changed ? 1 : 2;
        return contentFits(read, size, rc, stop, &whyCheck);
    }, r.origin.known ? &r.origin : nullptr, &changed);   // [frag-611] compared on the handle before the check
    if (res.removed) return ContentVerdict::Deleted;
    if (why) *why = whyCheck.isEmpty() ? res.why : whyCheck;
    return ContentVerdict::Kept;
}
#endif

namespace {
// [del-611] each path for good, a stamped one only when it is still exactly that (trash::removeFile checks it through the
// handle that deletes it on Windows); a path not what it was stays and counts as skipped
trash::Result removeStamped(const QStringList &paths, const Stamps &stamps, const std::atomic<bool> *stop, int *skipped)
{
    trash::Result r;
    for (const QString &p : paths) {
        if (stop && stop->load()) break;
        trash::Expect e;
        const auto it = stamps.constFind(p);
        if (it != stamps.constEnd()) {
            e.size = it->size;
            e.mtimeMs = it->mtimeMs;
            e.link = it->link;
            e.id = it->id;   // [del-611] the same file, compared on the handle (Windows) or right before unlink
        }
        QString err;
        bool later = false;
        switch (trash::removeFile(p, it != stamps.constEnd() ? &e : nullptr, &err, &later)) {
        case trash::Outcome::Removed:
            r.deleted << p;
            break;
        case trash::Outcome::Gone:
            break;
        case trash::Outcome::Changed:
            ++r.changed;
            ++*skipped;
            break;
        case trash::Outcome::Failed: {
            r.failed << p;
            r.errors << err;   // [del-611] names the file and the system's code ("Windows error 32: ...")
            if (later) r.again << p;
            break;
        }
        }
    }
    return r;
}

// [del-611] the folders that are empty now, deepest first (never a link); a folder that is not empty only because what
// this delete just removed still has its name (Windows without POSIX deletes: the name goes when another program's
// handle closes) is in *wait: a later try removes it. [own2-612] So is one that holds only such names but is open in
// another program so that it cannot go now (Windows: a listing of it; also OctoMX's own look at withheld files,
// sweepRecords(), under wine), and a folder above it: before, both stayed without a word
// [own3-613] goneBefore: names earlier tries (or the last session) removed there; one counts only while it really is
// being deleted (trash::deletePending): a file the user put there under that name is the user's
void pruneEmpty(const QStringList &dirs, const QStringList &deleted, const std::atomic<bool> *stop, QStringList *pruned, QStringList *wait,
                const QStringList &goneBefore = {})
{
    QSet<QString> gone;
    for (const QString &p : deleted) gone.insert(pathKey(p));
    for (const QString &p : goneBefore)
        if (trash::deletePending(p)) gone.insert(pathKey(p));
    QStringList sorted = dirs;
    std::sort(sorted.begin(), sorted.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
    for (const QString &dir : std::as_const(sorted)) {
        if (stop && stop->load()) break;
        bool notEmpty = false, held = false;
        if (trash::removeEmptyDir(dir, &notEmpty, &held)) {
            *pruned << dir;
            gone.insert(pathKey(dir));   // [own2-612] (without POSIX deletes its name may stay until a listing of it ends)
            continue;
        }
        if (!(notEmpty || held) || !wait) continue;
        bool onlyOurs = true;
        QDirIterator it(dir, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        while (it.hasNext() && onlyOurs) onlyOurs = gone.contains(pathKey(it.next()));
        if (onlyOurs) {
            *wait << dir;
            gone.insert(pathKey(dir));
        }
    }
}
} // namespace

DisposeDone runDispose(const DisposeJob &job, const std::atomic<bool> *stop, const std::atomic<bool> *closing)
{
    bool cut = false;   // [own2-612] a read for a proof was ended by `closing`
    DisposeDone out;
    QElapsedTimer t;
    t.start();
    QStringList paths = job.paths, prune = job.pruneDirs;
    // [del-611] the folder of the data and its drive: not there (deleted, or on a drive that is away, #47), or on another
    // drive than when the delete was asked for (a copy of the folder on another stick at the same letter or place):
    // nothing is looked at or deleted, the caller decides. Also before every later try
    {
        QString folder = job.planned ? (job.plan.kind == DiskPlan::Kind::Torrent ? job.plan.save : QFileInfo(job.plan.path).absolutePath())
                                     : job.save;
        if (folder.isEmpty() && !job.paths.isEmpty()) folder = QFileInfo(job.paths.first()).absolutePath();
        folder = QDir::cleanPath(folder);
        if (!folder.isEmpty() && !QFileInfo::exists(folder)) {
            out.folder = folder;
            out.folderGone = !job.drive.isEmpty() && mx::fileFate(folder, -1, 0, job.drive) == mx::FileFate::Deleted;
            out.away = !out.folderGone;
            return out;
        }
        if (!folder.isEmpty()) {
            out.drive = mx::storageRootOf(folder + QStringLiteral("/."));
            if (!job.drive.isEmpty()
                && (out.drive.isEmpty() || mx::normalizedRoot(out.drive) != mx::normalizedRoot(job.drive)
                    || mx::volumeIdentityOf(out.drive) != mx::volumeIdentityOf(job.drive))) {
                out.folder = folder;
                out.away = true;
                out.otherDrive = true;
                return out;
            }
        }
    }
    if (job.planned) {
        out.refused = planProblem(job.plan);
        if (!out.refused.isEmpty()) return out;
        prune.clear();
        ListLimits limits = job.limits;
        limits.stop = closing ? closing : stop;   // [own2-612] a long read (DiskPlan::unproven "zeros") ends: the file stays
        const DownloadDiskInfo di = listDisk(job.plan, &prune, ListMode::Dispose, limits, &out.stamps);
        cut = limits.stop && limits.stop->load();   // (not everything may have been looked at)
        paths = di.paths;
        out.folder = di.folder;
        // [del-611] a delete of an earlier session looked at now: its files are told from others only by their drive
        if (job.resumed && (job.drive.isEmpty() || mx::volumeIdentityOf(job.drive).isEmpty())) {
            out.unproven = paths;
            out.listed = int(paths.size());
            out.listMs = t.elapsed();
            return out;
        }
        if (job.listOnly) {
            out.paths = paths;
            out.pruneDirs = prune;
            out.listed = int(paths.size());
            out.listMs = t.elapsed();
            out.stopped = cut;   // [own2-612] not everything was looked at (it waits in pending-deletes.json)
            return out;
        }
    } else if (!job.content.isEmpty()) {   // [after2] by content only, deleted here through the descriptors
        const QStringList same = job.stamps.isEmpty() ? job.paths : stillTheSame(job, &prune, &out.skipped);
        out.folder = job.save;
        out.listed = int(job.paths.size());
        out.listMs = t.restart();
        for (const QString &raw : job.paths) {
            const QString p = QDir::cleanPath(QDir::fromNativeSeparators(raw));
            QString why;
            const auto it = job.content.constFind(p);
            if (it == job.content.constEnd()) why = QStringLiteral("no rule");
            else if (!same.contains(p)) why = QStringLiteral("claimed, changed or below a link");
            else if (deleteByContent(job.save, p, *it, stop, &why) == ContentVerdict::Deleted) {
                out.result.deleted << p;
                continue;
            }
            out.kept << p;
            out.keptWhy << why;
        }
        pruneEmpty(prune, out.result.deleted, stop, &out.pruned, nullptr);   // [del-611]
        out.disposeMs = t.elapsed();
        out.stopped = stop && stop->load();
        return out;
    } else if (!job.stamps.isEmpty()) {
        // [del-611] a stamp of an earlier session that does not tell which file it was: not deleted, not compared
        DisposeJob j = job;
        for (int i = int(j.paths.size()) - 1; i >= 0; --i) {
            const auto it = j.stamps.constFind(QDir::cleanPath(QDir::fromNativeSeparators(j.paths.at(i))));
            if (it != j.stamps.constEnd() && !it->fresh && !it->link && it->size != -2 && !it->proves()) out.unproven.prepend(j.paths.takeAt(i));
        }
        paths = stillTheSame(j, &prune, &out.skipped);
        out.folder = job.save;
    } else if (!paths.isEmpty()) {
        out.folder = QFileInfo(paths.first()).absolutePath();
    }
    if (job.dirsOnly) {   // [own3-613] never through a link, never outside its folder
        const QString save = QDir::cleanPath(QDir::fromNativeSeparators(job.save));
        QHash<QString, bool> linkCache;
        QStringList own;
        for (const QString &d : std::as_const(prune)) {
            const QString c = QDir::cleanPath(QDir::fromNativeSeparators(d));
            if (!save.isEmpty() && below(save, c) && !linkBetween(save, c, linkCache)) own << c;
        }
        prune = own;
        paths.clear();
        out.folder = job.save;
    }
    out.listed = int(paths.size());
    out.listMs = t.restart();
    // [del-611] for good, file by file (a folder in paths is refused), each only as it was looked at; a stamp of an
    // earlier session only when it tells which file it was
    const Stamps &stamps = job.planned ? out.stamps : job.stamps;
    for (int i = int(paths.size()) - 1; i >= 0; --i) {
        const auto it = stamps.constFind(paths.at(i));
        if (it != stamps.constEnd() && !it->fresh && !it->link && !it->proves()) out.unproven.prepend(paths.takeAt(i));
    }
    out.result = removeStamped(paths, stamps, stop, &out.skipped);
    pruneEmpty(prune, out.result.deleted, stop, &out.pruned, &out.waitDirs, job.goneBefore);
    out.disposeMs = t.elapsed();
    out.stopped = (stop && stop->load()) || cut;
    return out;
}

Disposer::Disposer()
{
    m_pool.setMaxThreadCount(1);   // one delete at a time, in the order they were asked for
    m_pool.setObjectName(QStringLiteral("mx-dispose"));
}

Disposer::~Disposer()
{
    m_closing = true;   // [own2-612]
    m_stop = true;
    m_pool.clear();
    m_pool.waitForDone();
}

void Disposer::submit(const DisposeJob &job, QObject *context, std::function<void(const DisposeJob &, const DisposeDone &)> done)
{
    ++m_pending;
    // context outlives the jobs: its owner destroys the Disposer (which waits for them) first; a call still queued
    // when context goes is dropped with it
    m_pool.start([this, job, context, done = std::move(done)] {
        DisposeDone d;
        if (m_stop.load()) d.stopped = true;
        else d = runDispose(job, &m_stop, &m_closing);
        QMetaObject::invokeMethod(context, [job, d, done] { done(job, d); }, Qt::QueuedConnection);
        --m_pending;
    });
}

bool Disposer::wait(int ms)
{
    return m_pool.waitForDone(ms) && m_pending.load() == 0;
}

} // namespace mx::engine
