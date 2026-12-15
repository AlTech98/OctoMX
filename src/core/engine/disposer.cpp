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
// keeps a file
QString claimKey(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded();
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

// every file below `dir` is one of `own` and every folder one of `ownDirs` (a link or junction to a folder is not ours;
// [del2] nor an empty folder that is not one of the torrent's)
bool holdsOnly(const QString &dir, const QSet<QString> &own, const QSet<QString> &ownDirs)
{
    QDirIterator it(dir, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo f = it.nextFileInfo();
        const QString p = QDir::cleanPath(f.absoluteFilePath());
        if (f.isDir() && !isLink(f)) {
            if (!ownDirs.contains(p)) return false;
            continue;
        }
        if (!own.contains(p)) return false;
    }
    return true;
}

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
    return st;
}

QVariantMap stampsToVariant(const Stamps &s)
{
    QVariantMap m;
    for (auto it = s.cbegin(); it != s.cend(); ++it)
        m.insert(it.key(), QVariantList{it->size, it->mtimeMs, it->link, it->target});
    return m;
}

Stamps stampsFromVariant(const QVariantMap &m)
{
    Stamps s;
    for (auto it = m.cbegin(); it != m.cend(); ++it) {
        const QVariantList l = it->toList();
        if (l.size() != 4) continue;
        s.insert(it.key(), FileStamp{l.at(0).toLongLong(), l.at(1).toLongLong(), l.at(2).toBool(), l.at(3).toString()});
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
    p.path = m.value(QStringLiteral("path")).toString();
    p.adopted = m.value(QStringLiteral("adopted")).toBool();
    p.size = m.value(QStringLiteral("size")).toLongLong();
    p.held = m.value(QStringLiteral("held")).toLongLong();
    p.recDone = m.value(QStringLiteral("recDone")).toLongLong();
    p.ownPart = m.value(QStringLiteral("ownPart"), true).toBool();
    p.busy = m.value(QStringLiteral("busy")).toStringList();
    return p;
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
        QSet<QString> ownSet;
        QSet<QString> dirs;
        bool allTaken = true;   // every file of the download on the disk is one the delete takes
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
            const bool stays = !plan.ownKnown || pre.contains(rel);
            if (keptOnly && !stays) continue;   // only the files that stay are looked at
            if (!onDisk(p)) continue;
            const QFileInfo fi(p);
            // [del2] below a link or junction (the file is elsewhere), a folder at a file's path, a junction there
            if (stays || linkBetween(save, p, linkCache) || (fi.isDir() && !fi.isSymLink()) || fi.isJunction()) {
                kept << p;
                allTaken = false;
                continue;
            }
            if (!mayTake(fi)) {   // [del2] another download's, or changed later: stays, not shown as kept
                allTaken = false;
                continue;
            }
            own << p;
            ownSet.insert(p);
            if (stamps) stamps->insert(p, stampOf(p));
            di.bytes += plan.finished ? fi.size() : qMax<qint64>(0, plan.done.value(i));
        }
        if (keptOnly) break;
        if (!plan.parts.isEmpty() && onDisk(plan.parts)) {
            const QFileInfo pf(plan.parts);
            if (pf.isFile() && !isLink(pf) && mayTake(pf)) {
                own << plan.parts;
                if (stamps) stamps->insert(plan.parts, stampOf(plan.parts));
            }
        }
        if (!top.isEmpty() && plan.ownKnown && !plan.topExisted) {
            const QString topPath = QDir::cleanPath(dir.absoluteFilePath(top));
            const QFileInfo tf(topPath);
            if (kept.isEmpty() && allTaken && tf.isDir() && !isLink(tf) && !linkBetween(save, topPath, linkCache)
                && !claims.covers(topPath) && !claims.inside(topPath) && holdsOnly(topPath, ownSet, dirs)) {
                // the folder this download created, holding nothing but its files: it goes as one
                QStringList rest;
                for (const QString &p : std::as_const(own))
                    if (!p.startsWith(topPath + QLatin1Char('/'))) rest << p;
                own = QStringList{topPath} + rest;
                if (pruneDirs) {   // [del2] the torrent's own folders: what a later try may remove when it is empty
                    QStringList ds = dirs.values();
                    std::sort(ds.begin(), ds.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
                    *pruneDirs = ds;
                }
            } else if (pruneDirs) {
                // something else is in it: the files go one by one, then the folders they leave empty
                QStringList ds;
                for (const QString &d : std::as_const(dirs))
                    if (!linkBetween(save, d + QStringLiteral("/x"), linkCache)) ds << d;
                std::sort(ds.begin(), ds.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
                *pruneDirs = ds;
            }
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
                di.bytes = fi.size();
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
                di.bytes = qMin(fi.size(), qMax(plan.recDone, plan.held));
                if (!plan.ownPart) di.inPlaceFile = p;   // [slsk-1]
            }
        }
        if (keptOnly) own.clear();
        break;
    }
    }
    di.paths = own;
    di.kept = kept;
    di.trash = mode == ListMode::Full ? trash::availableForAll(own) : true;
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
        if (whole) {
            out << p;
            continue;
        }
        ++*skipped;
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
        if (p.offset < pos || p.length <= 0 || (p.sha1.isEmpty() && p.bytes.isEmpty())) return no("its ranges are not known");
        if (p.offset + p.length > size) return no("shorter than what the torrent has of it");
        if (!zero(pos, p.offset)) return no("data where the torrent has none");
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
            if (p.offset < pos || p.length <= 0 || (p.sha1.isEmpty() && p.bytes.isEmpty())) return kept("its ranges are not known");
            if (p.offset + p.length > size) return kept("shorter than what the torrent has of it");
            if (!zeroRange(f.fd, pos, p.offset, stop, &firstRead, path)) return kept("data where the torrent has none");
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
    const ProvenRemoveResult res = removeIfProven(save, path, [&](const ProvenReader &read, qint64 size) {
        if (size != r.size) {
            whyCheck = QStringLiteral("not the file libtorrent closed");
            return false;
        }
        return contentFits(read, size, r, stop, &whyCheck);
    });
    if (res.removed) return ContentVerdict::Deleted;
    if (why) *why = whyCheck.isEmpty() ? res.why : whyCheck;
    return ContentVerdict::Kept;
}
#endif

DisposeDone runDispose(const DisposeJob &job, const std::atomic<bool> *stop)
{
    DisposeDone out;
    QElapsedTimer t;
    t.start();
    QStringList paths = job.paths, prune = job.pruneDirs;
    if (job.planned) {
        out.refused = planProblem(job.plan);
        if (!out.refused.isEmpty()) return out;
        prune.clear();
        const DownloadDiskInfo di = listDisk(job.plan, &prune, ListMode::Dispose, job.limits, &out.stamps);
        paths = di.paths;
        out.folder = di.folder;
        if (job.listOnly) {
            out.paths = paths;
            out.pruneDirs = prune;
            out.listed = int(paths.size());
            out.listMs = t.elapsed();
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
        for (const QString &dir : std::as_const(prune)) {
            if (stop && stop->load()) break;
            if (QFileInfo(dir).isDir() && !isLink(QFileInfo(dir)) && QDir().rmdir(dir)) out.pruned << dir;
        }
        out.disposeMs = t.elapsed();
        out.stopped = stop && stop->load();
        return out;
    } else if (!job.stamps.isEmpty()) {
        paths = stillTheSame(job, &prune, &out.skipped);
        out.folder = job.save;
    } else if (!paths.isEmpty()) {
        out.folder = QFileInfo(paths.first()).absolutePath();
    }
    out.listed = int(paths.size());
    out.listMs = t.restart();
    out.result = job.direct ? trash::removeAllForGood(paths, stop) : trash::dispose(paths, job.forGood, stop);
    for (const QString &dir : std::as_const(prune)) {
        if (stop && stop->load()) break;
        if (QFileInfo(dir).isDir() && !isLink(QFileInfo(dir)) && QDir().rmdir(dir)) out.pruned << dir;   // only when empty
    }
    out.disposeMs = t.elapsed();
    out.stopped = stop && stop->load();
    return out;
}

Disposer::Disposer()
{
    m_pool.setMaxThreadCount(1);   // one delete at a time, in the order they were asked for
    m_pool.setObjectName(QStringLiteral("mx-dispose"));
}

Disposer::~Disposer()
{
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
        else d = runDispose(job, &m_stop);
        QMetaObject::invokeMethod(context, [job, d, done] { done(job, d); }, Qt::QueuedConnection);
        --m_pending;
    });
}

bool Disposer::wait(int ms)
{
    return m_pool.waitForDone(ms) && m_pending.load() == 0;
}

} // namespace mx::engine
