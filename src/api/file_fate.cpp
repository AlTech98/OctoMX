// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [seed-611]: see mx/file_fate.h
#include "mx/file_fate.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QStorageInfo>

#ifndef Q_OS_WIN
#include <cerrno>
#include <dirent.h>
#endif
#include <QtCore/QFile>

#if defined(Q_OS_LINUX)
#include <sys/statvfs.h>
#elif defined(Q_OS_MACOS)
#include <sys/attr.h>
#include <sys/mount.h>
#include <unistd.h>
#include <uuid/uuid.h>
#endif

namespace mx {

namespace {
const QLatin1Char kIdMark('|');

bool sameRoot(const QString &a, const QString &b)
{
#ifdef Q_OS_WIN
    return a.compare(b, Qt::CaseInsensitive) == 0;
#else
    // a drive letter is the same in either case on every system (an entry noted on Windows, read in a test)
    const bool letter = a.size() >= 2 && a.at(1) == QLatin1Char(':');
    return a.compare(b, letter ? Qt::CaseInsensitive : Qt::CaseSensitive) == 0;
#endif
}

// network file systems: their identity is not ours to tell (the server's), they go by their root alone
bool networkFs(const QByteArray &type)
{
    static const char *const kinds[] = {"nfs", "nfs4", "cifs", "smb3", "smbfs", "fuse.sshfs", "9p", "afs", "ncpfs", "webdav", "davfs"};
    for (const char *k : kinds)
        if (type == k)
            return true;
    return false;
}

#if defined(Q_OS_LINUX)
// the file system UUID from /dev/disk/by-uuid (no special rights needed), else f_fsid where it is not 0. A device
// name (sdb1) changes at each plug and is never used
QString linuxIdentity(const QStorageInfo &st)
{
    const QString dev = QFileInfo(QString::fromLocal8Bit(st.device())).canonicalFilePath();
    if (!dev.isEmpty()) {
        const QDir byUuid(QStringLiteral("/dev/disk/by-uuid"));
        for (const QFileInfo &l : byUuid.entryInfoList(QDir::System | QDir::Files | QDir::NoDotAndDotDot))
            if (l.canonicalFilePath() == dev)
                return QStringLiteral("uuid:") + l.fileName();
    }
    struct statvfs sv;
    if (::statvfs(QFile::encodeName(st.rootPath()).constData(), &sv) == 0 && sv.f_fsid != 0)
        return QStringLiteral("fsid:") + QString::number(qulonglong(sv.f_fsid), 16);
    return QString();
}
#elif defined(Q_OS_MACOS)
// the volume UUID (getattrlist ATTR_VOL_UUID); none for a volume that has none
QString macIdentity(const QStorageInfo &st)
{
    struct attrlist al {};
    al.bitmapcount = ATTR_BIT_MAP_COUNT;
    al.volattr = ATTR_VOL_INFO | ATTR_VOL_UUID;
    struct __attribute__((packed)) {
        u_int32_t length;
        uuid_t uuid;
    } buf {};
    if (::getattrlist(QFile::encodeName(st.rootPath()).constData(), &al, &buf, sizeof buf, 0) != 0)
        return QString();
    uuid_t zero {};
    if (uuid_compare(buf.uuid, zero) == 0)
        return QString();
    uuid_string_t s;
    uuid_unparse_upper(buf.uuid, s);
    return QStringLiteral("uuid:") + QLatin1String(s);
}
#endif

QString identityOf(const QStorageInfo &st)
{
    if (!st.isValid() || networkFs(st.fileSystemType()))
        return QString();
#if defined(Q_OS_WIN)
    // Qt gives the volume GUID path ("\\?\Volume{...}\") of a local volume; a network drive has none
    const QString dev = QString::fromLocal8Bit(st.device());
    return dev.startsWith(QLatin1String("\\\\?\\Volume{")) ? QStringLiteral("guid:") + dev : QString();
#elif defined(Q_OS_LINUX)
    return linuxIdentity(st);
#elif defined(Q_OS_MACOS)
    return macIdentity(st);
#else
    return QString();
#endif
}

FateProbe::Root rootNow(const QString &root)
{
    const QStorageInfo st(root);
    if (!st.isValid() || !st.isReady() || !sameRoot(normalizedRoot(st.rootPath()), root))
        return FateProbe::Root::NotMounted;
    const QDir d(root);
    if (!d.isReadable() || d.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty())
        return FateProbe::Root::Empty;
    return FateProbe::Root::Answers;
}

QString identityNow(const QString &root)
{
    return identityOf(QStorageInfo(root));
}

// a folder that exists and can be looked into: a file missing in it is missing
bool canLookInto(const QFileInfo &d)
{
#ifdef Q_OS_WIN
    return d.isReadable();
#else
    return d.isReadable() && d.isExecutable();
#endif
}

// the place of the identity in a noted drive: after the last "|", when what follows is one of ours (a root that holds
// a "|" of its own stays whole)
int identityMark(const QString &noted)
{
    const int bar = noted.lastIndexOf(kIdMark);
    if (bar <= 0)
        return -1;
    const QStringView rest = QStringView(noted).mid(bar + 1);
    for (const char *k : {"uuid:", "fsid:", "guid:"})
        if (rest.startsWith(QLatin1String(k)))
            return bar;
    return -1;
}

// a link that is there while what it points to is not
bool danglingLink(const QString &path)
{
    const QFileInfo fi(path);
    return fi.isSymLink() && !fi.exists();
}
} // namespace

QString normalizedRoot(const QString &noted)
{
    QString r = noted.trimmed();
    if (const int bar = identityMark(r); bar > 0)
        r.truncate(bar);
    r.replace(QLatin1Char('\\'), QLatin1Char('/'));   // a root noted on Windows reads the same everywhere
    if (r.isEmpty())
        return r;
    if (r.size() >= 2 && r.at(1) == QLatin1Char(':') && r.at(0).isLetter()) {
        r[0] = r.at(0).toUpper();
        r = QDir::cleanPath(r.size() == 2 ? r + QLatin1Char('/') : r);
        return r.size() == 2 ? r + QLatin1Char('/') : r;   // "E:" -> "E:/"
    }
    if (r.startsWith(QLatin1String("//")))   // a network share: //server/share
        return QStringLiteral("//") + QDir::cleanPath(r.mid(2));
    return QDir::cleanPath(r);
}

QString volumeIdentityOf(const QString &noted)
{
    const QString n = noted.trimmed();
    const int bar = identityMark(n);
    return bar > 0 ? n.mid(bar + 1) : QString();
}

QString storageRootOf(const QString &path)
{
    const QStorageInfo st(QFileInfo(path).absolutePath());
    if (!st.isValid())
        return QString();
    const QString id = identityOf(st);
    const QString root = normalizedRoot(st.rootPath());
    return id.isEmpty() ? root : root + kIdMark + id;
}

namespace {
// a name in a listing: on Windows in any case (the file system does not tell names apart by it)
bool holdsName(const QSet<QString> &names, const QString &name)
{
    if (names.contains(name))
        return true;
#ifdef Q_OS_WIN
    for (const QString &n : names)
        if (n.compare(name, Qt::CaseInsensitive) == 0)
            return true;
#endif
    return false;
}
} // namespace

bool folderNames(const QString &dir, QSet<QString> *names)
{
    names->clear();
#ifdef Q_OS_WIN
    const QFileInfo d(dir);
    if (!d.isDir() || !d.isReadable())
        return false;
    for (const QString &n : QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        names->insert(n);
    return true;
#else
    DIR *d = ::opendir(QFile::encodeName(dir).constData());
    if (!d)
        return false;
    errno = 0;
    while (const dirent *e = ::readdir(d)) {
        const QString n = QFile::decodeName(e->d_name);
        if (n != QLatin1String(".") && n != QLatin1String(".."))
            names->insert(n);
        errno = 0;
    }
    const bool whole = errno == 0;
    ::closedir(d);
    if (!whole)
        names->clear();
    return whole;
#endif
}

QByteArray readWhole(const QString &path, ReadState *state, const QSet<QString> *names, qint64 maxSize)
{
    QFile f(path);
    if (f.open(QIODevice::ReadOnly) && f.size() <= maxSize) {
        QByteArray b = f.readAll();
        // an empty file opened is read (what a power cut leaves of a write without a sync: its content is damaged);
        // one with a size that gives no bytes is not
        if ((!b.isEmpty() || f.size() == 0) && f.error() == QFileDevice::NoError) {
            *state = ReadState::Read;
            return b;
        }
    }
    const QFileInfo fi(path);
    QSet<QString> own;
    if (!names) {
        if (!folderNames(fi.absolutePath(), &own)) {
            *state = ReadState::Unreadable;
            return QByteArray();
        }
        names = &own;
    }
    *state = holdsName(*names, fi.fileName()) ? ReadState::Unreadable : ReadState::Absent;
    return QByteArray();
}

FileFate fileFate(const QString &path, qint64 size, qint64 mtimeMs, const QString &noted)
{
    FateProbe p;
    p.root = rootNow;
    p.rootOf = storageRootOf;
    p.identity = identityNow;
    return fileFate(path, size, mtimeMs, noted, p);
}

FileFate fileFate(const QString &path, qint64 size, qint64 mtimeMs, const QString &noted, const FateProbe &probe)
{
    const QFileInfo fi(path);
    if (fi.exists())
        return fi.size() == size && fi.lastModified().toMSecsSinceEpoch() == mtimeMs ? FileFate::Same : FileFate::Changed;
    if (danglingLink(fi.absoluteFilePath()))
        return FileFate::Away;   // the link is there, what it points to is not: its drive may be away
    const QString r = normalizedRoot(noted), id = volumeIdentityOf(noted);
    if (r.isEmpty())
        return FileFate::Away;   // where it was cannot be told
    // the drive first: a drive that is not there, answers with nothing or is another one tells nothing about the file
    const FateProbe::Root state = probe.root ? probe.root(r) : FateProbe::Root::NotMounted;
    if (state != FateProbe::Root::Answers)
        return FileFate::Away;
    if (!id.isEmpty() && (!probe.identity || probe.identity(r) != id))
        return FileFate::Away;   // another drive at the same place (the next stick got the letter), or no identity now
    // the nearest folder that is there; a folder link on the way whose target is not there: away
    QString dir = fi.absolutePath();
    while (!QFileInfo::exists(dir)) {
        if (danglingLink(dir))
            return FileFate::Away;
        const QString up = QFileInfo(dir).absolutePath();
        if (up == dir)
            return FileFate::Away;
        dir = up;
    }
    if (probe.rootOf && !sameRoot(normalizedRoot(probe.rootOf(dir + QStringLiteral("/."))), r))
        return FileFate::Away;   // what is there now is on another drive (its mount point stayed, the drive went)
    if (!canLookInto(QFileInfo(dir)))
        return FileFate::Away;
    // not there is what the folder's listing says: a file (or folder) that a lock, a right or an I/O error kept from
    // being looked at is still named there
    QString child = fi.absoluteFilePath();
    while (QFileInfo(child).absolutePath() != dir) {
        const QString up = QFileInfo(child).absolutePath();
        if (up == child)
            return FileFate::Away;
        child = up;
    }
    QSet<QString> names;
    if (!folderNames(dir, &names) || holdsName(names, QFileInfo(child).fileName()))
        return FileFate::Away;
    return FileFate::Deleted;
}

} // namespace mx
