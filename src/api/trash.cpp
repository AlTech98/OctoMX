// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: deleting a user's files [ui-j], for good [del-611] (see mx/trash.h).
#include "mx/trash.h"
#include "mx/ui_text.h"

#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QFileInfo>
#include <QtCore/QSet>
#include <QtCore/QStorageInfo>   // [del-611] removeTree: mount points

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>

#include <string>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <linux/stat.h>
#endif
#endif

namespace mx::trash {

std::function<QString(const QString &path)> g_seamHeld;   // [del-611]

namespace {
QString osRoot()
{
    return qEnvironmentVariable("MX_OS_ROOT");
}

bool isRootLike(const QString &abs)
{
    const QString c = QDir::cleanPath(QDir::fromNativeSeparators(abs));
    if (c.isEmpty() || c == QLatin1String("/"))
        return true;
    // "C:" / "C:/" and "//server/share"
    if (c.size() <= 3 && c.size() >= 2 && c.at(1) == QLatin1Char(':'))
        return true;
    if (c.startsWith(QLatin1String("//")) && c.mid(2).count(QLatin1Char('/')) <= 1)
        return true;
    return false;
}

// empty, relative or a root: refused (nothing is looked at)
bool refused(const QString &path)
{
    const QFileInfo fi(path);
    return path.isEmpty() || fi.isRelative() || isRootLike(fi.absoluteFilePath());
}

QString seamReason(const QString &path)
{
    if (!g_seamHeld || osRoot().isEmpty()) return QString();
    return g_seamHeld(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
}

#ifdef Q_OS_WIN
// FileDispositionInfoEx (Windows 10 1607 and later) is declared by the headers only for a newer NTDDI_VERSION than the
// project sets: its documented class value and flags (as in core/engine/proven_remove_win.cpp)
constexpr FILE_INFO_BY_HANDLE_CLASS kFileDispositionInfoEx = static_cast<FILE_INFO_BY_HANDLE_CLASS>(21);
constexpr DWORD kDispositionDelete = 0x1;          // FILE_DISPOSITION_FLAG_DELETE
constexpr DWORD kDispositionPosixSemantics = 0x2;  // FILE_DISPOSITION_FLAG_POSIX_SEMANTICS
struct DispositionInfoEx { DWORD Flags; };         // FILE_DISPOSITION_INFO_EX

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE x) : h(x) {}
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    ~Handle() { if (valid()) CloseHandle(h); }
    bool valid() const { return h != INVALID_HANDLE_VALUE && h != nullptr; }
};

// the system's text of an error code (trimmed)
QString systemText(DWORD code)
{
    wchar_t *buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                                   reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    const QString text = n > 0 && buf ? QString::fromWCharArray(buf, int(n)).trimmed() : QString();
    if (buf) LocalFree(buf);
    return text;
}

QString winError(DWORD code)
{
    const QString text = systemText(code);
    return text.isEmpty() ? QStringLiteral("Windows error %1").arg(code) : QStringLiteral("Windows error %1: %2").arg(code).arg(text);
}

// the long form (\\?\C:\... or \\?\UNC\server\...): no 260-character limit, no "." or ".." left
std::wstring longForm(const QString &path)
{
    QString p = QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    if (p.startsWith(QLatin1String("\\\\?\\"))) return p.toStdWString();
    if (p.startsWith(QLatin1String("\\\\"))) p = QLatin1String("\\\\?\\UNC\\") + p.mid(2);
    else p = QLatin1String("\\\\?\\") + p;
    return p.toStdWString();
}

// opened for deletion without following a link, every other handle allowed (libtorrent's, an indexer's, with
// FILE_SHARE_DELETE); a handle without FILE_SHARE_DELETE elsewhere makes this fail with error 32
HANDLE openForDelete(const QString &path)
{
    return CreateFileW(longForm(path).c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}

// the delete through the handle: POSIX-style where the system has it, else the classic one; 0 or the error
DWORD deleteThrough(HANDLE h)
{
    DispositionInfoEx ex = {kDispositionDelete | kDispositionPosixSemantics};
    if (SetFileInformationByHandle(h, kFileDispositionInfoEx, &ex, sizeof ex)) return 0;
    const DWORD exError = GetLastError();
    // a folder that is not empty: the same answer from the classic call
    if (exError == ERROR_DIR_NOT_EMPTY) return exError;
    FILE_DISPOSITION_INFO d = {};
    d.DeleteFile = TRUE;
    if (SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d)) return 0;
    return GetLastError();
}

// 0 when the path can be opened for deletion now, else GetLastError()
DWORD deleteOpenError(const QString &path)
{
    Handle h(openForDelete(path));
    return h.valid() ? 0 : GetLastError();
}

// true when the path, or a file below it, cannot be opened for deletion now; *why says which and the code
bool anyHeld(const QString &path, QString *why)
{
    const QFileInfo fi(path);
    if (fi.isDir() && !fi.isSymLink() && !fi.isJunction()) {
        // links below are not followed (no FollowSymlinks); at most 20,000 files are looked at
        QDirIterator it(fi.absoluteFilePath(), QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        int looked = 0, held = 0;
        QString first;
        DWORD code = 0;
        while (it.hasNext() && looked < 20000) {
            const QString f = it.next();
            ++looked;
            if (const DWORD e = deleteOpenError(f)) {
                if (held++ == 0) {
                    first = f;
                    code = e;
                }
            }
        }
        if (held > 0) {
            *why = QStringLiteral("%1 of its %2 files cannot be opened for deletion, first %3: %4")
                       .arg(held).arg(looked).arg(QDir::toNativeSeparators(first), winError(code));
            return true;
        }
        if (const DWORD e = deleteOpenError(fi.absoluteFilePath())) {
            *why = QStringLiteral("the folder cannot be opened for deletion: %1").arg(winError(e));
            return true;
        }
        *why = QStringLiteral("none of its %1 files is held now").arg(looked);
        return false;
    }
    if (const DWORD e = deleteOpenError(fi.absoluteFilePath())) {
        *why = winError(e);
        return true;
    }
    *why = QStringLiteral("it can be opened for deletion now");
    return false;
}

qint64 msOf(const FILETIME &t)
{
    const qint64 v = qint64((quint64(t.dwHighDateTime) << 32) | t.dwLowDateTime);
    return (v - 116444736000000000LL) / 10000;   // 100 ns steps since 1601
}
#endif
} // namespace

bool redirected()
{
    return !osRoot().isEmpty();
}

QString seamDir()
{
    const QString r = osRoot();
    return r.isEmpty() ? QString() : QDir(QDir::fromNativeSeparators(r)).filePath(QStringLiteral("trash"));
}

namespace {
#ifdef Q_OS_WIN
// [del-611] the file behind the handle is the one noted (as core/engine/proven_remove_win.cpp compares it): the volume
// and the file ID (FILE_ID_INFO, else the 64-bit index); the creation time too, except on NTFS and ReFS, which never
// give an ID to a second file (and where wine gives the change time as the creation time)
bool sameIdentity(HANDLE h, const BY_HANDLE_FILE_INFORMATION &bi, const FileIdentity &want)
{
    quint64 volume = bi.dwVolumeSerialNumber;
    const quint64 index = (quint64(bi.nFileIndexHigh) << 32) | bi.nFileIndexLow;
    QByteArray id(reinterpret_cast<const char *>(&index), int(sizeof index));
    FILE_ID_INFO idInfo;
    if (GetFileInformationByHandleEx(h, FileIdInfo, &idInfo, sizeof idInfo)) {
        volume = idInfo.VolumeSerialNumber;
        id = QByteArray(reinterpret_cast<const char *>(&idInfo.FileId), int(sizeof idInfo.FileId));
    }
    if (volume != want.volume || id != want.id) return false;
    const qint64 birth = qint64((quint64(bi.ftCreationTime.dwHighDateTime) << 32) | bi.ftCreationTime.dwLowDateTime);
    if (birth == want.birth) return true;
    wchar_t fs[MAX_PATH + 1] = {};
    if (!GetVolumeInformationByHandleW(h, nullptr, 0, nullptr, nullptr, nullptr, fs, MAX_PATH + 1)) return false;
    const QString name = QString::fromWCharArray(fs);
    return name.compare(QLatin1String("NTFS"), Qt::CaseInsensitive) == 0 || name.compare(QLatin1String("ReFS"), Qt::CaseInsensitive) == 0;
}
#else
// [del-611] the birth time of the file at the path, no link followed (ns since the epoch; 0 where there is none), as
// mx::fileIdentityOf() takes it
qint64 birthOf(const QByteArray &native, const struct stat &st)
{
#if defined(__APPLE__)
    Q_UNUSED(native);
    return qint64(st.st_birthtimespec.tv_sec) * 1000000000LL + st.st_birthtimespec.tv_nsec;
#elif defined(__linux__) && defined(SYS_statx) && defined(STATX_BTIME)
    Q_UNUSED(st);
    struct statx sx;
    if (::syscall(SYS_statx, AT_FDCWD, native.constData(), AT_SYMLINK_NOFOLLOW, STATX_BTIME, &sx) == 0 && (sx.stx_mask & STATX_BTIME))
        return qint64(sx.stx_btime.tv_sec) * 1000000000LL + sx.stx_btime.tv_nsec;
    return 0;
#else
    Q_UNUSED(native);
    Q_UNUSED(st);
    return 0;
#endif
}
#endif
} // namespace

Outcome removeFile(const QString &path, const Expect *expect, QString *error, bool *again)
{
    const auto fail = [&](const QString &why, bool later) {
        if (error) *error = why;
        if (again) *again = later;
        return Outcome::Failed;
    };
    if (refused(path)) return fail(MX_TR("refused: %1").arg(outsideText(path)), false);
    const QString abs = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    const QString shown = QDir::toNativeSeparators(abs);
#ifdef Q_OS_WIN
    Handle h(openForDelete(abs));
    if (!h.valid()) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return Outcome::Gone;
        return fail(MX_TR("cannot delete %1").arg(shown) + QStringLiteral(" (") + winError(e) + QLatin1Char(')'), true);
    }
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h.h, &bi)) {
        const DWORD e = GetLastError();
        return fail(MX_TR("cannot delete %1").arg(shown) + QStringLiteral(" (") + winError(e) + QLatin1Char(')'), true);
    }
    const bool link = bi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
    if ((bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !link) return Outcome::Changed;   // never a folder here
    if (expect) {
        const qint64 size = qint64((quint64(bi.nFileSizeHigh) << 32) | bi.nFileSizeLow);
        if (expect->link != link || (!link && (size != expect->size || msOf(bi.ftLastWriteTime) != expect->mtimeMs)))
            return Outcome::Changed;
        if (!link && expect->id.known && !sameIdentity(h.h, bi, expect->id)) return Outcome::Changed;   // [del-611]
    }
    if (!link && (bi.dwFileAttributes & FILE_ATTRIBUTE_READONLY))
        return fail(MX_TR("%1 is read-only and was not deleted").arg(shown), false);
    if (const QString why = seamReason(abs); !why.isEmpty()) return fail(why, true);
    if (const DWORD e = deleteThrough(h.h))
        return fail(MX_TR("cannot delete %1").arg(shown) + QStringLiteral(" (") + winError(e) + QLatin1Char(')'), true);
    return Outcome::Removed;
#else
    const QByteArray native = QFile::encodeName(abs);
    struct stat st {};
    if (::lstat(native.constData(), &st) != 0) {
        const int e = errno;
        if (e == ENOENT) return Outcome::Gone;
        return fail(MX_TR("cannot delete %1").arg(shown) + QStringLiteral(" (") + QString::fromLocal8Bit(std::strerror(e)) + QLatin1Char(')'), true);
    }
    const bool link = S_ISLNK(st.st_mode);
    if (S_ISDIR(st.st_mode)) return Outcome::Changed;   // never a folder here
    if (expect) {
#if defined(Q_OS_MACOS) || defined(Q_OS_DARWIN)
        const qint64 ms = qint64(st.st_mtimespec.tv_sec) * 1000 + st.st_mtimespec.tv_nsec / 1000000;
#else
        const qint64 ms = qint64(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
#endif
        if (expect->link != link || (!link && (qint64(st.st_size) != expect->size || ms != expect->mtimeMs))) return Outcome::Changed;
        // [del-611] the same file: device and inode, and the birth time where one was noted
        if (!link && expect->id.known) {
            const quint64 ino = quint64(st.st_ino);
            if (expect->id.volume != quint64(st.st_dev) || expect->id.id != QByteArray(reinterpret_cast<const char *>(&ino), int(sizeof ino))
                || (expect->id.birth != 0 && birthOf(native, st) != expect->id.birth))
                return Outcome::Changed;
        }
    }
    if (const QString why = seamReason(abs); !why.isEmpty()) return fail(why, true);
    if (::unlink(native.constData()) != 0) {
        const int e = errno;
        if (e == ENOENT) return Outcome::Gone;
        // a busy file or a file system error may pass; a refused permission or a read-only file system does not
        const bool later = e != EACCES && e != EPERM && e != EROFS;
        return fail(MX_TR("cannot delete %1").arg(shown) + QStringLiteral(" (") + QString::fromLocal8Bit(std::strerror(e)) + QLatin1Char(')'), later);
    }
    return Outcome::Removed;
#endif
}

bool deletePending(const QString &path)
{
#ifdef Q_OS_WIN
    const QString abs = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    Handle h(CreateFileW(longForm(abs).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (h.valid() || GetLastError() != ERROR_ACCESS_DENIED) return false;
    // ERROR_ACCESS_DENIED is also a refused right: only the NT status tells a delete pending (0xC0000056)
    using LastStatus = LONG(WINAPI *)();
    static const auto last = reinterpret_cast<LastStatus>(
        reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetLastNtStatus")));
    return last && last() == LONG(0xC0000056);
#else
    Q_UNUSED(path)
    return false;
#endif
}

bool removeEmptyDir(const QString &dir, bool *notEmpty, bool *held)
{
    if (notEmpty) *notEmpty = false;
    if (held) *held = false;
    if (refused(dir)) return false;
    const QString abs = QDir::cleanPath(QFileInfo(dir).absoluteFilePath());
#ifdef Q_OS_WIN
    if (!seamReason(abs).isEmpty()) {   // [own2-612] tests
        if (held) *held = true;
        return false;
    }
    Handle h(openForDelete(abs));
    if (!h.valid()) {
        // [own2-612] open elsewhere without FILE_SHARE_DELETE (wine's FindFirstFile, a command prompt in it): not now
        if (held) *held = GetLastError() == ERROR_SHARING_VIOLATION;
        return false;
    }
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h.h, &bi)) return false;
    if (!(bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (bi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    const DWORD e = deleteThrough(h.h);   // a folder with anything in it is refused by the system
    if (e == ERROR_DIR_NOT_EMPTY && notEmpty) *notEmpty = true;
    if (e == ERROR_SHARING_VIOLATION && held) *held = true;   // [own2-612]
    return e == 0;
#else
    const QByteArray native = QFile::encodeName(abs);
    struct stat st {};
    if (::lstat(native.constData(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    if (!seamReason(abs).isEmpty()) {   // [own2-612] tests (as a folder open without FILE_SHARE_DELETE on Windows)
        if (held) *held = true;
        return false;
    }
    if (::rmdir(native.constData()) == 0) return true;
    if ((errno == ENOTEMPTY || errno == EEXIST) && notEmpty) *notEmpty = true;
    return false;
#endif
}

Result removeAll(const QStringList &paths, const std::atomic<bool> *stop)
{
    Result r;
    for (const QString &p : paths) {
        if (stop && stop->load()) break;
        QString err;
        bool later = false;
        switch (removeFile(p, nullptr, &err, &later)) {
        case Outcome::Removed:
            r.deleted << p;
            break;
        case Outcome::Gone:
            break;
        case Outcome::Changed:   // a folder: refused here
            r.failed << p;
            r.errors << MX_TR("%1 is a folder and was not deleted").arg(QDir::toNativeSeparators(p));
            break;
        case Outcome::Failed:
            r.failed << p;
            r.errors << err;
            if (later) r.again << p;
            break;
        }
    }
    return r;
}

QString heldReason(const QString &path)
{
#ifdef Q_OS_WIN
    QString why;
    anyHeld(path, &why);
    return why;
#else
    Q_UNUSED(path)
    return QString();
#endif
}

qint64 sizeOnDisk(const QString &path, int *files)
{
    const QFileInfo fi(path);
    int n = 0;
    qint64 total = 0;
    if (fi.isSymLink()) {
        n = 1;
    } else if (fi.isDir()) {
        QDirIterator it(fi.absoluteFilePath(), QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QFileInfo f = it.nextFileInfo();
            ++n;
            if (!f.isSymLink())
                total += f.size();
        }
    } else if (fi.exists()) {
        n = 1;
        total = fi.size();
    }
    if (files) *files = n;
    return total;
}

namespace {
qint64 allocatedOfFile(const QString &path)
{
#ifdef Q_OS_WIN
    DWORD high = 0;
    const DWORD low = GetCompressedFileSizeW(longForm(path).c_str(), &high);
    if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return QFileInfo(path).size();
    return qint64((quint64(high) << 32) | low);
#else
    struct stat st {};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    return qint64(st.st_blocks) * 512;
#endif
}
} // namespace

qint64 allocatedSize(const QString &path)
{
    const QFileInfo fi(path);
    if (fi.isSymLink() || fi.isJunction()) return 0;
    if (!fi.isDir()) return fi.exists() ? allocatedOfFile(fi.absoluteFilePath()) : 0;
    qint64 total = 0;
    QDirIterator it(fi.absoluteFilePath(), QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo f = it.nextFileInfo();
        if (!f.isSymLink()) total += allocatedOfFile(f.absoluteFilePath());
    }
    return total;
}

// ------------------------------------------------------------------------------------------------ [del-611] the safe walk
namespace {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
constexpr Qt::CaseSensitivity kTreeCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kTreeCase = Qt::CaseSensitive;
#endif

QString canonOf(const QString &p)
{
    return QDir::cleanPath(QFileInfo(p).canonicalFilePath());
}

bool within(const QString &canon, const QString &top)
{
    if (canon.isEmpty() || top.isEmpty()) return false;
    return canon.compare(top, kTreeCase) == 0 || canon.startsWith(top.endsWith(QLatin1Char('/')) ? top : top + QLatin1Char('/'), kTreeCase);
}

enum class Kind { Gone, File, Link, LinkDir, Dir, Foreign, Special };

struct Walker {
    QString top;              // absolute, clean
    QString canonTop;         // links resolved
    quint64 volume = 0;       // the top's drive
    bool ok = false;
    QSet<QString> mounts;     // where something is mounted (Linux, macOS: a bind mount too)

    explicit Walker(const QString &dir)
    {
        top = QDir::cleanPath(QFileInfo(dir).absoluteFilePath());
        if (refused(top)) return;
        if (kind(top, true) != Kind::Dir) return;
        canonTop = canonOf(top);
        if (canonTop.isEmpty()) return;
#ifndef Q_OS_WIN
        for (const QStorageInfo &v : QStorageInfo::mountedVolumes()) mounts.insert(QDir::cleanPath(v.rootPath()));
#endif
        ok = true;
    }

    // what is at the path, never following a link; atTop: the top's drive is noted
    Kind kind(const QString &path, bool atTop = false, qint64 *size = nullptr, qint64 *mtimeMs = nullptr)
    {
#ifdef Q_OS_WIN
        Handle h(CreateFileW(longForm(path).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!h.valid()) return Kind::Gone;
        BY_HANDLE_FILE_INFORMATION bi;
        if (!GetFileInformationByHandle(h.h, &bi)) return Kind::Gone;
        const bool dir = bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
        if (bi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            FILE_ATTRIBUTE_TAG_INFO tag = {};
            // a reparse point that names another place (a symbolic link, a junction, a mounted volume): a link; a
            // folder that cannot say which kind it is: not entered either
            if (!GetFileInformationByHandleEx(h.h, FileAttributeTagInfo, &tag, sizeof tag)) return dir ? Kind::LinkDir : Kind::Link;
            if (IsReparseTagNameSurrogate(tag.ReparseTag)) return dir ? Kind::LinkDir : Kind::Link;
        }
        if (size) *size = qint64((quint64(bi.nFileSizeHigh) << 32) | bi.nFileSizeLow);
        if (mtimeMs) *mtimeMs = msOf(bi.ftLastWriteTime);
        if (!dir) return Kind::File;
        if (atTop) volume = bi.dwVolumeSerialNumber;
        else if (bi.dwVolumeSerialNumber != volume) return Kind::Foreign;
        return Kind::Dir;
#else
        struct stat st {};
        if (::lstat(QFile::encodeName(path).constData(), &st) != 0) return Kind::Gone;
        if (S_ISLNK(st.st_mode)) {
            struct stat to {};
            return ::stat(QFile::encodeName(path).constData(), &to) == 0 && S_ISDIR(to.st_mode) ? Kind::LinkDir : Kind::Link;
        }
#if defined(Q_OS_MACOS) || defined(Q_OS_DARWIN)
        const qint64 ms = qint64(st.st_mtimespec.tv_sec) * 1000 + st.st_mtimespec.tv_nsec / 1000000;
#else
        const qint64 ms = qint64(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
#endif
        if (size) *size = qint64(st.st_size);
        if (mtimeMs) *mtimeMs = ms;
        if (S_ISREG(st.st_mode)) return Kind::File;
        if (!S_ISDIR(st.st_mode)) return Kind::Special;
        if (atTop) {
            volume = quint64(st.st_dev);
            return Kind::Dir;
        }
        if (quint64(st.st_dev) != volume || mounts.contains(QDir::cleanPath(path))) return Kind::Foreign;
        return Kind::Dir;
#endif
    }

    // the entries of one folder (rel: the folder below the top, empty for the top)
    QList<TreeEntry> entriesOf(const QString &rel)
    {
        QList<TreeEntry> out;
        const QString dir = rel.isEmpty() ? top : top + QLatin1Char('/') + rel;
        const QStringList names = QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
        for (const QString &n : names) {
            TreeEntry e;
            e.rel = rel.isEmpty() ? n : rel + QLatin1Char('/') + n;
            switch (kind(top + QLatin1Char('/') + e.rel, false, &e.size, &e.mtimeMs)) {
            case Kind::Gone: continue;
            case Kind::File: break;
            case Kind::Link: e.link = true; e.size = -1; break;
            case Kind::LinkDir: e.link = e.foreign = true; e.size = -1; break;   // never removed, never entered
            case Kind::Dir: e.dir = true; break;
            case Kind::Foreign: e.foreign = true; break;
            case Kind::Special: e.special = true; break;
            }
            out << e;
        }
        return out;
    }
};
} // namespace

TreeListing listTree(const QString &top)
{
    TreeListing l;
    Walker w(top);
    if (!w.ok) return l;
    l.ok = true;
    QStringList todo{QString()};
    while (!todo.isEmpty()) {
        const QString rel = todo.takeFirst();
        for (const TreeEntry &e : w.entriesOf(rel)) {
            l.entries << e;
            if (e.dir) todo << e.rel;
            if (e.foreign) ++l.notEntered;
        }
    }
    return l;
}

TreeOutcome removeTree(const QString &top, const std::function<bool(const TreeEntry &)> &accept, bool removeTop, bool readOnlyToo)
{
    TreeOutcome o;
    Walker w(top);
    if (!w.ok) return o;
    QStringList dirs;   // entered folders below the top
    QList<TreeEntry> dirEntries;
    QStringList todo{QString()};
    while (!todo.isEmpty()) {
        const QString rel = todo.takeFirst();
        for (const TreeEntry &e : w.entriesOf(rel)) {
            if (e.dir) {
                todo << e.rel;
                dirEntries << e;
                continue;
            }
            if (e.foreign || e.special || (accept && !accept(e))) {
                ++o.kept;
                continue;
            }
            const QString path = w.top + QLatin1Char('/') + e.rel;
            // its folder must still lie below the top, links resolved: a folder on the way that became a link or a junction
            // since it was entered leads elsewhere, and what is there stays
            if (!within(canonOf(QFileInfo(path).absolutePath()), w.canonTop)) {
                ++o.kept;
                continue;
            }
#ifdef Q_OS_WIN
            if (readOnlyToo && !e.link) {
                const DWORD attrs = GetFileAttributesW(longForm(path).c_str());
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT))
                    SetFileAttributesW(longForm(path).c_str(), attrs & ~DWORD(FILE_ATTRIBUTE_READONLY));
            }
#else
            Q_UNUSED(readOnlyToo)
#endif
            Expect x;
            x.link = e.link;
            x.size = e.size;
            x.mtimeMs = e.mtimeMs;
            QString err;
            bool later = false;
            switch (removeFile(path, &x, &err, &later)) {
            case Outcome::Removed: ++o.removed; break;
            case Outcome::Gone: break;
            case Outcome::Changed: ++o.kept; break;
            case Outcome::Failed:
                ++o.kept;
                o.errors << err;
                o.again = o.again || later;
                break;
            }
        }
    }
    // the folders, the deepest first: only an empty one goes (a folder is never deleted with what is in it)
    std::sort(dirEntries.begin(), dirEntries.end(), [](const TreeEntry &a, const TreeEntry &b) { return a.rel.count(QLatin1Char('/')) > b.rel.count(QLatin1Char('/')); });
    for (const TreeEntry &e : std::as_const(dirEntries)) {
        if (accept && !accept(e)) {
            ++o.kept;
            continue;
        }
        const QString path = w.top + QLatin1Char('/') + e.rel;
        if (!within(canonOf(path), w.canonTop)) {
            ++o.kept;
            continue;
        }
        if (removeEmptyDir(path)) ++o.dirsRemoved;
    }
    if (removeTop && canonOf(w.top).compare(w.canonTop, kTreeCase) == 0 && removeEmptyDir(w.top)) {
        ++o.dirsRemoved;
        o.topRemoved = true;
    }
    return o;
}

} // namespace mx::trash
