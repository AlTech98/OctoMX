// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] see mx/file_names.h
#include "mx/file_names.h"
#include "mx/ui_text.h"   // [lang-1] the texts shown are MX_TR (translated where they are shown)

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mx::names {

namespace {

bool reservedBase(const QString &base)
{
    static const QRegularExpression re(QStringLiteral("^(CON|PRN|AUX|NUL|COM[1-9\u00B9\u00B2\u00B3]|LPT[1-9\u00B9\u00B2\u00B3])$"),
                                       QRegularExpression::CaseInsensitiveOption);   // also COM¹ to COM³ (Windows reserves them)
    return re.match(base.trimmed()).hasMatch();
}

// the part before the first dot: Windows reserves "CON", "CON.txt" and "CON.tar.gz" alike
QString firstBase(const QString &name)
{
    const int dot = name.indexOf(QLatin1Char('.'));
    return dot < 0 ? name : name.left(dot);
}

bool fits(const QString &name)
{
    return name.size() <= kMaxNameChars && name.toUtf8().size() <= kMaxNameBytes;
}

// the forms of the working files of OctoMX and libtorrent beside the downloads (see mx/file_names.h)
bool oursForm(const QString &name)
{
    static const QRegularExpression re(QStringLiteral("(\\.part|\\.part\\.moving|\\.renaming|\\.parts|\\.part\\.met|\\.!mx)$|^\\..*\\.octomx-copy$"),
                                       QRegularExpression::CaseInsensitiveOption);
    return re.match(name).hasMatch();
}

QString swapCase(const QString &s)
{
    QString o = s;
    for (QChar &c : o) c = c.isUpper() ? c.toLower() : c.isLower() ? c.toUpper() : c;
    return o;
}

} // namespace

QString repaired(const QString &nameIn)
{
    static const QRegularExpression bad(QStringLiteral("[<>:\"|?*\\x00-\\x1f]"));
    QString n = nameIn;
    n.replace(bad, QStringLiteral("_"));
    n = n.trimmed();
    while (n.endsWith(QLatin1Char('.')) || n.endsWith(QLatin1Char(' '))) n.chop(1);
    if (n.isEmpty() || n == QLatin1String(".") || n == QLatin1String("..")) return n;
    const QString base = firstBase(n);
    if (reservedBase(base)) n.insert(base.size(), QLatin1Char('_'));
    if (!fits(n)) {
        // cut before the extension (a short one only: "name.part1.rar" keeps ".rar")
        const QFileInfo fi(n);
        QString ext = fi.suffix();
        if (ext.size() > 16 || ext.size() >= n.size() - 1) ext.clear();
        QString stem = ext.isEmpty() ? n : n.left(n.size() - ext.size() - 1);
        const QString tail = ext.isEmpty() ? QString() : QLatin1Char('.') + ext;
        while (!stem.isEmpty() && !fits(stem + tail)) {
            stem.chop(1);
            if (!stem.isEmpty() && stem.at(stem.size() - 1).isHighSurrogate()) stem.chop(1);   // never half a character
        }
        n = stem.trimmed();
        while (n.endsWith(QLatin1Char('.')) || n.endsWith(QLatin1Char(' '))) n.chop(1);
        n += tail;
    }
    return n;
}

Problem problem(const QString &name)
{
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) return Problem::Folder;
    const QString t = name.trimmed();
    if (t == QLatin1String(".") || t == QLatin1String("..")) return Problem::Dots;
    const QString r = repaired(name);
    if (r.isEmpty()) return Problem::Empty;
    if (r == QLatin1String(".") || r == QLatin1String("..")) return Problem::Dots;
    if (oursForm(r)) return Problem::Ours;
    return r == name ? Problem::None : Problem::Repaired;
}

int maxPathLength()
{
#if defined(Q_OS_WIN)
    return 259;
#else
    return 4095;
#endif
}

int pathLength(const QString &path)
{
#if defined(Q_OS_WIN)
    return int(QDir::toNativeSeparators(path).size());
#else
    return int(path.toUtf8().size());
#endif
}

bool caseSensitiveAt(const QString &dirIn, const QString &sampleIn)
{
    QString dir = QDir::cleanPath(dirIn);
    QString sample = sampleIn;
    if (sample.isEmpty() || swapCase(sample) == sample) {
        // the folder's own name, seen from its parent
        const QFileInfo fi(dir);
        sample = fi.fileName();
        dir = fi.absolutePath();
    }
    const QString other = swapCase(sample);
    if (sample.isEmpty() || other == sample || !QFileInfo::exists(QDir(dir).filePath(sample))) {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        return false;
#else
        return true;
#endif
    }
    if (!QFileInfo::exists(QDir(dir).filePath(other))) return true;
    // both spellings answer: one entry under two names (case-insensitive), unless both are listed
    const QStringList listed = QDir(dir).entryList({}, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    return listed.contains(sample) && listed.contains(other);
}

Problem checkTarget(const QString &dir, const QString &oldName, const QString &newName, const QString &longestInside)
{
    if (newName == oldName) return Problem::Unchanged;
    const bool caseOnly = newName.compare(oldName, Qt::CaseInsensitive) == 0;
    if (caseOnly && !caseSensitiveAt(dir, oldName)) return Problem::CaseOnly;
    const QString target = QDir(dir).filePath(newName);
    if (!caseOnly || caseSensitiveAt(dir, oldName)) {
        const QFileInfo fi(target);
        if (fi.exists() || fi.isSymLink()) return Problem::Exists;
        // the same name in another Unicode form (or case, where the disk does not tell it apart)
        const bool cs = caseSensitiveAt(dir, oldName);
        const QString key = sameNameKey(newName, cs), oldKey = sameNameKey(oldName, cs);
        if (key != oldKey) {
            const QStringList listed = QDir(dir).entryList({}, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
            for (const QString &e : listed)
                if (e != oldName && sameNameKey(e, cs) == key) return Problem::Exists;
        }
    }
    const QString oldLong = QDir(dir).filePath(longestInside.isEmpty() ? oldName : oldName + QLatin1Char('/') + longestInside);
    const QString newLong = QDir(dir).filePath(longestInside.isEmpty() ? newName : newName + QLatin1Char('/') + longestInside);
    if (pathLength(newLong) > maxPathLength() && pathLength(newLong) > pathLength(oldLong)) return Problem::PathTooLong;
    return Problem::None;
}

QString freeName(const QString &dir, const QString &name, const QStringList &taken)
{
    const QFileInfo fi(name);
    QString base = fi.completeBaseName();
    QString ext = fi.suffix();
    if (base.isEmpty()) {
        base = name;
        ext.clear();
    }
    auto free = [&](const QString &n) {
        const QFileInfo f(QDir(dir).filePath(n));
        return !f.exists() && !f.isSymLink() && !taken.contains(n, Qt::CaseInsensitive);
    };
    if (free(name)) return name;
    for (int i = 2; i < 10000; ++i) {
        const QString n = ext.isEmpty() ? QStringLiteral("%1 (%2)").arg(base, QString::number(i))
                                       : QStringLiteral("%1 (%2).%3").arg(base, QString::number(i), ext);
        if (free(n)) return n;
    }
    return name;
}

QString problemText(Problem p, const QString &name)
{
    switch (p) {
    case Problem::None: return QString();
    case Problem::Empty: return MX_TR("The new name is empty.");
    case Problem::Dots: return QStringLiteral("\"%1\" is not a name a file can have.").arg(name);
    case Problem::Folder:
        return MX_TR("A name cannot hold \"/\" or \"\\\": this renames the file where it is, it does not move it to another folder.");
    case Problem::Repaired: return QStringLiteral("\"%1\" holds characters or a form no disk of every system takes.").arg(name);
    case Problem::Unchanged: return MX_TR("The name is the same as now.");
    case Problem::Exists: return MX_TR("A file or folder named \"%1\" is there already: it is never overwritten.").arg(outsideText(name));
    case Problem::CaseOnly:
        return MX_TR("Only upper and lower case change, and this disk does not tell them apart: rename it to another name first.");
    case Problem::PathTooLong: return MX_TR("With the name \"%1\" a path would be longer than the system takes.").arg(outsideText(name));
    case Problem::Ours:
        return QStringLiteral("\"%1\" has the form of a working file of OctoMX or BitTorrent (a part file, a marker): choose another name.").arg(name);
    case Problem::Taken:
        return MX_TR("Another download in this folder uses the name \"%1\" (now or when it is finished): it is never overwritten.").arg(outsideText(name));
    }
    return QString();
}

QString sameNameKey(const QString &name, bool caseSensitive)
{
    const QString n = name.normalized(QString::NormalizationForm_C);
    return caseSensitive ? n : n.toCaseFolded();
}

namespace {

MoveResult fromSystem(
#if defined(Q_OS_WIN)
    unsigned long e
#else
    int e
#endif
    , QString *systemText)
{
#if defined(Q_OS_WIN)
    if (systemText) systemText->clear();
    switch (e) {
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS: return MoveResult::Exists;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: return MoveResult::Denied;
    case ERROR_WRITE_PROTECT: return MoveResult::ReadOnly;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL: return MoveResult::Full;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: return MoveResult::Missing;
    case ERROR_NOT_SAME_DEVICE: return MoveResult::OtherVolume;
    default: break;
    }
    if (systemText) *systemText = MX_TR("system error %1").arg(QString::number(e));
    return MoveResult::Failed;
#else
    if (systemText) *systemText = QString::fromLocal8Bit(std::strerror(e));
    switch (e) {
    case EEXIST:
    case ENOTEMPTY: return MoveResult::Exists;
    case EACCES:
    case EPERM:
    case EBUSY:
    case ETXTBSY: return MoveResult::Denied;
    case EROFS: return MoveResult::ReadOnly;
    case ENOSPC:
#ifdef EDQUOT
    case EDQUOT:
#endif
        return MoveResult::Full;
    case ENOENT: return MoveResult::Missing;
    case EXDEV: return MoveResult::OtherVolume;
    default: return MoveResult::Failed;
    }
#endif
}

#if !defined(Q_OS_WIN)
// Where the file system has no atomic "rename, no replace": a hard link (a file), else the name taken
// first by a new empty folder (a folder) or an empty placeholder file created with O_EXCL, which the
// rename then replaces (only our own placeholder can be at the name by then)
MoveResult fallbackNoReplace(const QByteArray &f, const QByteArray &t, QString *systemText)
{
    struct stat st {};
    if (::lstat(f.constData(), &st) != 0) return fromSystem(errno, systemText);
    if (S_ISDIR(st.st_mode)) {
        if (::mkdir(t.constData(), 0700) != 0) return fromSystem(errno, systemText);
        if (::rename(f.constData(), t.constData()) == 0) return MoveResult::Done;
        const int e = errno;
        ::rmdir(t.constData());
        return fromSystem(e, systemText);
    }
    if (::link(f.constData(), t.constData()) == 0) {
        if (::unlink(f.constData()) == 0) return MoveResult::Done;
        const int e = errno;
        ::unlink(t.constData());   // the second name of the same file, never another file
        return fromSystem(e, systemText);
    }
    const int le = errno;
    if (le == EEXIST || le == ENOENT || le == EACCES || le == EROFS || le == ENOSPC || le == EXDEV) return fromSystem(le, systemText);
    // no hard links here (FAT, some network disks): the placeholder
    const int fd = ::open(t.constData(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return fromSystem(errno, systemText);
    ::close(fd);
    if (::rename(f.constData(), t.constData()) == 0) return MoveResult::Done;
    const int e = errno;
    ::unlink(t.constData());
    return fromSystem(e, systemText);
}
#endif

} // namespace

MoveResult renameNoReplace(const QString &from, const QString &to, QString *systemText)
{
    if (systemText) systemText->clear();
#if defined(Q_OS_WIN)
    const std::wstring f = QDir::toNativeSeparators(from).toStdWString(), t = QDir::toNativeSeparators(to).toStdWString();
    // no MOVEFILE_REPLACE_EXISTING: an existing target is an error; no MOVEFILE_COPY_ALLOWED: never a copy
    if (::MoveFileExW(f.c_str(), t.c_str(), MOVEFILE_WRITE_THROUGH)) return MoveResult::Done;
    return fromSystem(::GetLastError(), systemText);
#else
    const QByteArray f = QFile::encodeName(from), t = QFile::encodeName(to);
#if defined(Q_OS_MACOS)
    if (::renamex_np(f.constData(), t.constData(), RENAME_EXCL) == 0) return MoveResult::Done;
    const int e = errno;
    if (e != ENOTSUP && e != EINVAL) return fromSystem(e, systemText);
#else
    if (::renameat2(AT_FDCWD, f.constData(), AT_FDCWD, t.constData(), RENAME_NOREPLACE) == 0) return MoveResult::Done;
    const int e = errno;
    if (e != EINVAL && e != ENOSYS && e != EOPNOTSUPP) return fromSystem(e, systemText);
#endif
    return fallbackNoReplace(f, t, systemText);
#endif
}

QString moveResultText(MoveResult r, const QString &systemText)
{
    switch (r) {
    case MoveResult::Done: return QString();
    case MoveResult::Exists: return MX_TR("a file or folder of that name is there already (it is never overwritten)");
    case MoveResult::Denied: return MX_TR("access denied (the file may be open in another program, or the folder is read-only)");
    case MoveResult::ReadOnly: return MX_TR("the disk is read-only");
    case MoveResult::Full: return MX_TR("the disk is full");
    case MoveResult::Missing: return MX_TR("the file is not where OctoMX left it");
    case MoveResult::OtherVolume: return MX_TR("the new place is on another disk (a rename never copies)");
    case MoveResult::Failed: break;
    }
    return systemText.isEmpty() ? MX_TR("the system refused it") : systemText;
}

} // namespace mx::names
