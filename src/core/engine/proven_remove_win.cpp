// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [after2]: the Windows half of removeIfProven() (see proven_remove.h). Compiled empty elsewhere.
//
// One handle from the first look to the delete: opened with DELETE | GENERIC_READ | FILE_READ_ATTRIBUTES and share
// mode 0 (nobody else can open the file while we hold it, and a file open elsewhere cannot be opened here), without
// following a link (FILE_FLAG_OPEN_REPARSE_POINT). Its facts come from that handle, the check reads through it, and
// the delete is a disposition set on it (POSIX semantics where the file system has them). The file's resolved path
// must lie below the resolved save folder: that covers junctions and links on the way, including one made after
// the walk over the folders.
#include <QtCore/QtGlobal>

#ifdef Q_OS_WIN

#include "core/engine/proven_remove.h"

#include <QtCore/QDir>
#include <QtCore/QStringList>

#include <windows.h>

#include <cstddef>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace mx::engine {
namespace {

// FileDispositionInfoEx (Windows 10 1607 and later) is declared by the headers only for a newer NTDDI_VERSION than
// the project sets: its documented class value and structure, used as they are. An older system or a file system
// without it refuses the call, and the plain FileDispositionInfo is used then.
constexpr FILE_INFO_BY_HANDLE_CLASS kFileDispositionInfoEx = static_cast<FILE_INFO_BY_HANDLE_CLASS>(21);
constexpr DWORD kDispositionDelete = 0x1;          // FILE_DISPOSITION_FLAG_DELETE
constexpr DWORD kDispositionPosixSemantics = 0x2;  // FILE_DISPOSITION_FLAG_POSIX_SEMANTICS
struct DispositionInfoEx { DWORD Flags; };         // FILE_DISPOSITION_INFO_EX

// A handle closed on every way out
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE x) : h(x) {}
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    ~Handle() { if (valid()) CloseHandle(h); }
    bool valid() const { return h != INVALID_HANDLE_VALUE && h != nullptr; }
};

// Plain ASCII, no paths, no localized system text
QString errorText(const char *what, DWORD e)
{
    const char *name = nullptr;
    switch (e) {
    case ERROR_FILE_NOT_FOUND: name = "not found"; break;
    case ERROR_PATH_NOT_FOUND: name = "folder not found"; break;
    case ERROR_ACCESS_DENIED: name = "access denied"; break;
    case ERROR_SHARING_VIOLATION: name = "open elsewhere"; break;
    case ERROR_LOCK_VIOLATION: name = "locked"; break;
    case ERROR_INVALID_PARAMETER: name = "invalid parameter"; break;
    case ERROR_NOT_SUPPORTED: name = "not supported"; break;
    case ERROR_CANT_ACCESS_FILE: name = "cannot access"; break;
    case ERROR_CANT_RESOLVE_FILENAME: name = "cannot resolve the name"; break;
    default: break;
    }
    return name ? QStringLiteral("%1 failed: error %2 (%3)").arg(QLatin1String(what), QString::number(e), QLatin1String(name))
                : QStringLiteral("%1 failed: error %2").arg(QLatin1String(what), QString::number(e));
}

// The long path form: \\?\C:\... or \\?\UNC\server\share\... (no 260-character limit; no "." or ".." left)
std::wstring longForm(const QString &absolute)
{
    QString p = QDir::toNativeSeparators(QDir::cleanPath(absolute));
    if (p.startsWith(QLatin1String("\\\\?\\"))) return p.toStdWString();
    if (p.startsWith(QLatin1String("\\\\"))) p = QLatin1String("\\\\?\\UNC\\") + p.mid(2);
    else p = QLatin1String("\\\\?\\") + p;
    return p.toStdWString();
}

bool finalPath(HANDLE h, QString *out, DWORD *err)
{
    std::vector<wchar_t> buf(1024);
    for (int round = 0; round < 3; ++round) {
        const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), DWORD(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0) {
            // Windows answers a short buffer with the size it needs; wine with 0 and ERROR_MORE_DATA
            const DWORD e = GetLastError();
            if ((e == ERROR_MORE_DATA || e == ERROR_INSUFFICIENT_BUFFER) && buf.size() < 32770) { buf.resize(32770); continue; }
            *err = e;
            return false;
        }
        if (n < buf.size()) { *out = QString::fromWCharArray(buf.data(), int(n)); return true; }
        buf.resize(size_t(n) + 1);
    }
    *err = ERROR_INSUFFICIENT_BUFFER;
    return false;
}

// What must not change between the first look and the delete
struct Facts {
    DWORD attrs = 0;
    DWORD links = 0;
    qint64 size = 0;
    qint64 creation = 0;
    qint64 write = 0;
    qint64 change = 0;            // FILE_BASIC_INFO.ChangeTime (0 when the file system gives none)
    quint64 volume = 0;
    unsigned char id[16] = {};    // FILE_ID_INFO, else the 64-bit index in the first 8 bytes
    bool sameAs(const Facts &o) const
    {
        return attrs == o.attrs && links == o.links && size == o.size && creation == o.creation && write == o.write
               && change == o.change && volume == o.volume && std::memcmp(id, o.id, sizeof id) == 0;
    }
};

qint64 fileTime(const FILETIME &t) { return qint64((quint64(t.dwHighDateTime) << 32) | t.dwLowDateTime); }

bool readFacts(HANDLE h, Facts *f, QString *why)
{
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h, &bi)) { *why = errorText("GetFileInformationByHandle", GetLastError()); return false; }
    f->attrs = bi.dwFileAttributes;
    f->links = bi.nNumberOfLinks;
    f->size = qint64((quint64(bi.nFileSizeHigh) << 32) | bi.nFileSizeLow);
    f->creation = fileTime(bi.ftCreationTime);
    f->write = fileTime(bi.ftLastWriteTime);
    f->volume = bi.dwVolumeSerialNumber;
    const quint64 index = (quint64(bi.nFileIndexHigh) << 32) | bi.nFileIndexLow;
    std::memset(f->id, 0, sizeof f->id);
    std::memcpy(f->id, &index, sizeof index);
    FILE_ID_INFO idInfo;
    if (GetFileInformationByHandleEx(h, FileIdInfo, &idInfo, sizeof idInfo)) {
        f->volume = idInfo.VolumeSerialNumber;
        static_assert(sizeof idInfo.FileId.Identifier == 16, "FILE_ID_128");
        std::memcpy(f->id, idInfo.FileId.Identifier, 16);
    }
    FILE_BASIC_INFO basic;
    if (GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic)) f->change = basic.ChangeTime.QuadPart;
    return true;
}

// Each folder between the save folder and the file, opened without following a link: none may be a reparse point
// (a junction or a symbolic link). The save folder itself may be one: it is the user's choice, and the file's
// resolved path is compared with its resolved path.
bool foldersPlain(const QString &root, const QStringList &dirs, QString *why)
{
    QString at = root;
    for (const QString &d : dirs) {
        at += QLatin1Char('/') + d;
        Handle dir(CreateFileW(longForm(at).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!dir.valid()) { *why = errorText("opening a folder on the way", GetLastError()); return false; }
        BY_HANDLE_FILE_INFORMATION bi;
        if (!GetFileInformationByHandle(dir.h, &bi)) { *why = errorText("reading a folder on the way", GetLastError()); return false; }
        if (bi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { *why = QStringLiteral("a folder on the way is a link or junction"); return false; }
        if (!(bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { *why = QStringLiteral("a folder on the way is not a folder"); return false; }
    }
    return true;
}

// [frag-611] NTFS and ReFS never give a file ID to a second file: the NTFS file reference holds a sequence number
// that changes when its record is used again, ReFS IDs are 128 bits. There the ID and the volume are the file. The
// creation time is compared only elsewhere (FAT, exFAT: an ID there is the place of the entry and is used again).
// (Wine reports NTFS and gives the inode's change time as the creation time, which moves with every write.)
bool idsNeverReused(HANDLE h)
{
    wchar_t fs[MAX_PATH + 1] = {};
    if (!GetVolumeInformationByHandleW(h, nullptr, 0, nullptr, nullptr, nullptr, fs, MAX_PATH + 1)) return false;
    const QString name = QString::fromWCharArray(fs);
    return name.compare(QLatin1String("NTFS"), Qt::CaseInsensitive) == 0 || name.compare(QLatin1String("ReFS"), Qt::CaseInsensitive) == 0;
}

// Named data streams: libtorrent never writes one, so a named stream is someone else's data (a program's metadata,
// Zone.Identifier, a user's tool), and deleting the file would delete it too. Only the unnamed stream "::$DATA" may
// be there. A volume that cannot hold named streams (FAT, exFAT) needs no look; any other failure: the file stays.
bool onlyUnnamedStream(HANDLE h, QString *why)
{
    DWORD volumeFlags = 0;
    if (GetVolumeInformationByHandleW(h, nullptr, 0, nullptr, nullptr, &volumeFlags, nullptr, 0) && !(volumeFlags & FILE_NAMED_STREAMS))
        return true;
    std::vector<unsigned char> buf(4096);
    for (;;) {
        if (GetFileInformationByHandleEx(h, FileStreamInfo, buf.data(), DWORD(buf.size()))) break;
        const DWORD e = GetLastError();
        if (e == ERROR_HANDLE_EOF) return true;   // no stream at all
        if (e == ERROR_MORE_DATA && buf.size() < (1u << 20)) { buf.resize(buf.size() * 4); continue; }
        *why = errorText("listing the data streams", e);
        return false;
    }
    static const wchar_t kUnnamed[] = L"::$DATA";
    size_t at = 0;
    for (;;) {
        if (at + sizeof(FILE_STREAM_INFO) > buf.size()) { *why = QStringLiteral("listing the data streams: a malformed answer"); return false; }
        const auto *e = reinterpret_cast<const FILE_STREAM_INFO *>(buf.data() + at);
        const size_t nameChars = e->StreamNameLength / sizeof(wchar_t);
        if (at + offsetof(FILE_STREAM_INFO, StreamName) + e->StreamNameLength > buf.size()) {
            *why = QStringLiteral("listing the data streams: a malformed answer");
            return false;
        }
        if (nameChars != 7 || std::wmemcmp(e->StreamName, kUnnamed, 7) != 0) { *why = QStringLiteral("a named data stream"); return false; }
        if (e->NextEntryOffset == 0) return true;
        at += e->NextEntryOffset;
    }
}

// On a network drive the server's own processes are not bound by our share mode, and the client may answer the
// facts from its cache: the file stays
bool onNetworkDrive(HANDLE h)
{
    FILE_REMOTE_PROTOCOL_INFO info = {};
    return GetFileInformationByHandleEx(h, FileRemoteProtocolInfo, &info, sizeof info) != 0;
}

// The handle's resolved path below the resolved save folder, without upper and lower case
bool below(const QString &file, const QString &root)
{
    QString r = root;
    while (r.endsWith(QLatin1Char('\\'))) r.chop(1);
    return file.size() > r.size() + 1 && file.startsWith(r, Qt::CaseInsensitive) && file.at(r.size()) == QLatin1Char('\\');
}

ProvenRemoveResult stays(const QString &why) { return ProvenRemoveResult{false, why}; }

}   // namespace

ProvenRemoveResult removeIfProven(const QString &saveRoot, const QString &path, const ProvenCheck &check, const mx::FileIdentity *origin,
                                  qint64 *changed)
{
    if (!check) return stays(QStringLiteral("no check"));
    if (!QDir::isAbsolutePath(saveRoot) || !QDir::isAbsolutePath(path)) return stays(QStringLiteral("not an absolute path"));
    const QString root = QDir::cleanPath(QDir::fromNativeSeparators(saveRoot));
    const QString rel = QDir(root).relativeFilePath(QDir::cleanPath(QDir::fromNativeSeparators(path)));
    if (rel.isEmpty() || rel == QLatin1String(".") || rel.startsWith(QLatin1String("../")) || rel == QLatin1String("..")
        || QDir::isAbsolutePath(rel))
        return stays(QStringLiteral("not below the save folder"));
    QStringList dirs = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (dirs.isEmpty()) return stays(QStringLiteral("not below the save folder"));
    const QString name = dirs.takeLast();
    if (name == QLatin1String(".") || name == QLatin1String("..")) return stays(QStringLiteral("not a file name"));
    // "name:stream" would open a data stream of a file that may be the user's (the \\?\ form takes it as it is)
    if (rel.contains(QLatin1Char(':'))) return stays(QStringLiteral("a colon in the name"));

    // the save folder as the system resolves it (links followed: it may be a junction by the user's choice)
    QString rootFinal;
    {
        Handle r(CreateFileW(longForm(root).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!r.valid()) return stays(errorText("opening the save folder", GetLastError()));
        DWORD e = 0;
        if (!finalPath(r.h, &rootFinal, &e)) return stays(errorText("resolving the save folder", e));
    }
    QString why;
    if (!foldersPlain(root, dirs, &why)) return stays(why);

    Handle f(CreateFileW(longForm(root + QLatin1Char('/') + rel).c_str(), DELETE | GENERIC_READ | FILE_READ_ATTRIBUTES, 0, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!f.valid()) return stays(errorText("opening the file alone", GetLastError()));

    Facts before;
    if (!readFacts(f.h, &before, &why)) return stays(why);
    if (before.attrs & FILE_ATTRIBUTE_DIRECTORY) return stays(QStringLiteral("a folder"));
    if (before.attrs & FILE_ATTRIBUTE_REPARSE_POINT) return stays(QStringLiteral("a link or reparse point"));
    if (before.links != 1) return stays(QStringLiteral("more than one hard link"));
    if (origin) {   // [frag-611] the file libtorrent made (mx::fileIdentityOf takes the same facts)
        QByteArray id = origin->id;
        id.resize(int(sizeof before.id), '\0');
        if (origin->volume != before.volume || std::memcmp(id.constData(), before.id, sizeof before.id) != 0
            || (origin->birth != before.creation && !idsNeverReused(f.h)))
            return stays(QStringLiteral("not the file libtorrent made"));
    }
    if (before.attrs & FILE_ATTRIBUTE_READONLY) return stays(QStringLiteral("read-only"));
    if (GetFileType(f.h) != FILE_TYPE_DISK) return stays(QStringLiteral("not a disk file"));
    if (onNetworkDrive(f.h)) return stays(QStringLiteral("on a network drive"));
    if (!onlyUnnamedStream(f.h, &why)) return stays(why);
    {
        QString fileFinal;
        DWORD e = 0;
        if (!finalPath(f.h, &fileFinal, &e)) return stays(errorText("resolving the file", e));
        if (!below(fileFinal, rootFinal)) return stays(QStringLiteral("its resolved path is not below the save folder"));
    }

    if (changed) *changed = idsNeverReused(f.h) ? before.change : -1;   // [frag-611] -1: no real change time (FAT, exFAT)
#ifdef MX_FILE_IDENTITY_TEST_HOOKS
    if (changed && mx::testUntrustedChangeTimes()) *changed = -1;
#endif
    const HANDLE h = f.h;
    const ProvenReader read = [h](qint64 offset, char *buf, qint64 len) -> bool {
        if (offset < 0 || len < 0 || (len > 0 && !buf)) return false;
        qint64 done = 0;
        while (done < len) {
            OVERLAPPED ov = {};
            const quint64 at = quint64(offset + done);
            ov.Offset = DWORD(at & 0xffffffffu);
            ov.OffsetHigh = DWORD(at >> 32);
            const DWORD want = DWORD(qMin<qint64>(len - done, 1 << 20));
            DWORD got = 0;
            if (!ReadFile(h, buf + done, want, &got, &ov)) return false;   // an error, or the end (ERROR_HANDLE_EOF)
            if (got == 0) return false;                                     // a short read
            done += got;
        }
        return true;
    };
    if (!check(read, before.size)) return stays(QStringLiteral("the content does not prove it libtorrent's own"));

    Facts after;
    if (!readFacts(f.h, &after, &why)) return stays(why);
    if (!after.sameAs(before)) return stays(QStringLiteral("changed during the check"));
    // NTFS keeps the share mode per stream: ours binds the unnamed one, so a named stream may have been added while
    // the check ran (and the times need not show it). Looked at again right before the delete.
    if (!onlyUnnamedStream(f.h, &why)) return stays(why);

    // the delete, through this handle only
    DispositionInfoEx ex = {kDispositionDelete | kDispositionPosixSemantics};
    if (SetFileInformationByHandle(f.h, kFileDispositionInfoEx, &ex, sizeof ex))
        return ProvenRemoveResult{true, QStringLiteral("removed")};
    const DWORD exError = GetLastError();
    FILE_DISPOSITION_INFO d = {};
    d.DeleteFile = TRUE;
    if (SetFileInformationByHandle(f.h, FileDispositionInfo, &d, sizeof d))
        return ProvenRemoveResult{true, QStringLiteral("removed (on close; POSIX delete: error %1)").arg(exError)};
    return stays(errorText("the delete", GetLastError()));
}

}   // namespace mx::engine

#endif   // Q_OS_WIN
