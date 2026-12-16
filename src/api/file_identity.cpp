// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [frag-611]: the identity of a file (see mx/file_identity.h).
#include "mx/file_identity.h"

#include <QtCore/QFile>
#include <QtCore/QVariantList>

#include <atomic>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <linux/stat.h>
#elif defined(__APPLE__)
#include <sys/mount.h>
#include <cstring>
#endif
#endif

namespace mx {

QVariantMap FileIdentity::toVariant() const
{
    if (!known) return {};
    return QVariantMap{{QStringLiteral("vol"), QString::number(volume)},
                       {QStringLiteral("id"), QString::fromLatin1(id.toHex())},
                       {QStringLiteral("birth"), QString::number(birth)},
                       {QStringLiteral("size"), QString::number(size)},
                       {QStringLiteral("changed"), QString::number(changed)}};   // [frag-611]
}

FileIdentity FileIdentity::fromVariant(const QVariantMap &m)
{
    FileIdentity f;
    bool a = false, b = false;
    f.volume = m.value(QStringLiteral("vol")).toString().toULongLong(&a);
    f.id = QByteArray::fromHex(m.value(QStringLiteral("id")).toString().toLatin1());
    f.birth = m.value(QStringLiteral("birth")).toString().toLongLong(&b);
    f.size = m.value(QStringLiteral("size"), QStringLiteral("-1")).toString().toLongLong();
    f.changed = m.value(QStringLiteral("changed")).toString().toLongLong();   // [frag-611] 0: not noted (a record of 6.11 step 1)
    f.known = a && b && !f.id.isEmpty();
    if (!f.proves()) f = FileIdentity{};   // [frag-611] no birth time (POSIX): no origin
    return f;
}

// [net-611] the same, but one without a birth time is kept as a weak identity (for holding a file back only)
FileIdentity FileIdentity::restrictingFromVariant(const QVariantMap &m)
{
    FileIdentity f = fromVariant(m);
    if (f.known) return f;
    bool a = false, b = false;
    f.volume = m.value(QStringLiteral("vol")).toString().toULongLong(&a);
    f.id = QByteArray::fromHex(m.value(QStringLiteral("id")).toString().toLatin1());
    f.birth = m.value(QStringLiteral("birth")).toString().toLongLong(&b);
    f.size = m.value(QStringLiteral("size"), QStringLiteral("-1")).toString().toLongLong();
    f.changed = m.value(QStringLiteral("changed")).toString().toLongLong();
    f.known = a && b && !f.id.isEmpty();
    f.weak = f.known;
    if (!f.known) f = FileIdentity{};
    return f;
}

#ifdef MX_FILE_IDENTITY_TEST_HOOKS
namespace {
std::atomic<bool> g_noBirth{false};
std::atomic<bool> g_untrustedCtime{false};   // [frag-611]
}
void setTestNoBirthTimes(bool on) { g_noBirth = on; }
void setTestUntrustedChangeTimes(bool on) { g_untrustedCtime = on; }
bool testUntrustedChangeTimes() { return g_untrustedCtime; }
#endif

#if defined(_WIN32)
FileIdentity fileIdentityOf(const QString &path)
{
    FileIdentity f;
    QString p = QString(path).replace(QLatin1Char('/'), QLatin1Char('\\'));
    if (!p.startsWith(QLatin1String("\\\\"))) p.prepend(QLatin1String("\\\\?\\"));
    // no access to the data, every sharing mode: looking never stands in libtorrent's way
    HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(p.utf16()), FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return f;
    BY_HANDLE_FILE_INFORMATION bi;
    if (GetFileInformationByHandle(h, &bi) && !(bi.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        f.volume = bi.dwVolumeSerialNumber;
        const quint64 index = (quint64(bi.nFileIndexHigh) << 32) | bi.nFileIndexLow;
        f.id = QByteArray(reinterpret_cast<const char *>(&index), int(sizeof index));
        FILE_ID_INFO idInfo;
        if (GetFileInformationByHandleEx(h, FileIdInfo, &idInfo, sizeof idInfo)) {
            f.volume = idInfo.VolumeSerialNumber;
            f.id = QByteArray(reinterpret_cast<const char *>(&idInfo.FileId), int(sizeof idInfo.FileId));
        }
        f.birth = qint64((quint64(bi.ftCreationTime.dwHighDateTime) << 32) | bi.ftCreationTime.dwLowDateTime);
        f.size = qint64((quint64(bi.nFileSizeHigh) << 32) | bi.nFileSizeLow);
        FILE_BASIC_INFO basic;   // [frag-611] the change time
        if (GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic)) f.changed = qint64(basic.ChangeTime.QuadPart);
        wchar_t fs[MAX_PATH + 1] = {};   // [frag-611] idsUnique, as removeIfProven decides it
        if (GetVolumeInformationByHandleW(h, nullptr, 0, nullptr, nullptr, nullptr, fs, MAX_PATH + 1)) {
            const QString name = QString::fromWCharArray(fs);
            f.idsUnique = name.compare(QLatin1String("NTFS"), Qt::CaseInsensitive) == 0 || name.compare(QLatin1String("ReFS"), Qt::CaseInsensitive) == 0;
            f.ctimeTrusted = f.idsUnique;   // [frag-611] FAT and exFAT keep no change time
#ifdef MX_FILE_IDENTITY_TEST_HOOKS
            if (g_untrustedCtime) f.ctimeTrusted = false;
#endif
        }
        f.known = true;
    }
    CloseHandle(h);
    return f;
}
#else
namespace {
// what both ways below take from one look (the birth time is asked for apart)
FileIdentity fromStat(const struct stat &s)
{
    FileIdentity f;
    if (!S_ISREG(s.st_mode)) return f;
    f.volume = quint64(s.st_dev);
    const quint64 ino = quint64(s.st_ino);
    f.id = QByteArray(reinterpret_cast<const char *>(&ino), int(sizeof ino));
    f.size = qint64(s.st_size);
#if defined(__APPLE__)
    f.changed = qint64(s.st_ctimespec.tv_sec) * 1000000000LL + s.st_ctimespec.tv_nsec;   // [frag-611]
    f.birth = qint64(s.st_birthtimespec.tv_sec) * 1000000000LL + s.st_birthtimespec.tv_nsec;
#else
    f.changed = qint64(s.st_ctim.tv_sec) * 1000000000LL + s.st_ctim.tv_nsec;
#endif
    f.known = true;
    return f;
}

// the birth time (Linux: statx of the descriptor, or of the path without following a link)
void addBirth(FileIdentity &f, int fd, const char *path, int flags)
{
#if defined(__linux__) && defined(SYS_statx) && defined(STATX_BTIME)
    struct statx sx;
    if (::syscall(SYS_statx, fd, path, flags, STATX_BTIME | STATX_INO, &sx) == 0 && (sx.stx_mask & STATX_BTIME)) {
        const quint64 ino = quint64(sx.stx_ino);
        if (f.id == QByteArray(reinterpret_cast<const char *>(&ino), int(sizeof ino)))   // still the same file
            f.birth = qint64(sx.stx_btime.tv_sec) * 1000000000LL + sx.stx_btime.tv_nsec;
    }
#else
    (void)fd; (void)path; (void)flags;
#endif
#ifdef MX_FILE_IDENTITY_TEST_HOOKS
    if (g_noBirth) f.birth = 0;
#endif
    (void)f;
}

// [frag-611] the file systems with a real change time (mx/file_identity.h), of a descriptor or of a path
#if defined(__linux__)
bool trustedFs(const struct statfs &s)
{
    switch (quint32(s.f_type)) {
    case 0xEF53u:       // ext2, ext3, ext4
    case 0x58465342u:   // xfs
    case 0x9123683Eu:   // btrfs
    case 0xF2F52010u:   // f2fs
    case 0x2FC12FC1u:   // zfs
        return true;
    default:            // tmpfs (a write through a mapping moves no time there), vfat, exfat, ntfs3, fuseblk (ntfs-3g), fuse, nfs, cifs, overlay, anything else
        return false;
    }
}
#elif defined(__APPLE__)
bool trustedFs(const struct statfs &s)
{
    return std::strcmp(s.f_fstypename, "apfs") == 0 || std::strcmp(s.f_fstypename, "hfs") == 0;
}
#endif
void addTrust(FileIdentity &f, int fd, const char *path)
{
#if defined(__linux__) || defined(__APPLE__)
    struct statfs s;
    f.ctimeTrusted = (fd >= 0 ? ::fstatfs(fd, &s) : ::statfs(path, &s)) == 0 && trustedFs(s);
#else
    (void)fd; (void)path;
    f.ctimeTrusted = false;
#endif
#ifdef MX_FILE_IDENTITY_TEST_HOOKS
    if (g_untrustedCtime) f.ctimeTrusted = false;
#endif
}
} // namespace

FileIdentity fileIdentityOfFd(int fd)
{
    struct stat s;
    if (::fstat(fd, &s) != 0) return {};
    FileIdentity f = fromStat(s);
#if defined(__linux__)
    if (f.known) addBirth(f, fd, "", AT_EMPTY_PATH);
#else
    if (f.known) addBirth(f, fd, "", 0);
#endif
    if (f.known) addTrust(f, fd, nullptr);   // [frag-611]
    return f;
}

// [del-611] by the path, without opening the file: one without read permission has an identity too (a link: none)
FileIdentity fileIdentityOf(const QString &path)
{
    const QByteArray native = QFile::encodeName(path);
    struct stat s;
    if (::lstat(native.constData(), &s) != 0) return {};
    FileIdentity f = fromStat(s);
    if (f.known) addBirth(f, AT_FDCWD, native.constData(), AT_SYMLINK_NOFOLLOW);
    if (f.known) addTrust(f, -1, native.constData());   // [frag-611]
    return f;
}
#endif

} // namespace mx
