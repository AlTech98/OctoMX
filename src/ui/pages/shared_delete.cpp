// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"
#include "ui/pages/shared_delete.h"

#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSet>
#include <QtCore/QStorageInfo>
#include <QtGui/QFontMetrics>

#include <algorithm>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

#include "mx/trash.h"
#include "ui/kit/format.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"

namespace mx::ui::shdel {

std::function<bool(const QString &dir)> g_seamLinkedDir;   // [del-611]

namespace {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)   // [mac-1] APFS / HFS+ ignore case by default
constexpr Qt::CaseSensitivity kCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kCase = Qt::CaseSensitive;
#endif

QString norm(const QString &p)
{
    if (p.isEmpty())
        return p;
    return QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(p).absoluteFilePath()));
}

// the real place, links resolved (the deepest part that exists, plus the rest)
QString canon(const QString &p)
{
    const QString n = norm(p);
    QString head = n, tail;
    while (!head.isEmpty()) {
        const QString c = QFileInfo(head).canonicalFilePath();
        if (!c.isEmpty())
            return tail.isEmpty() ? c : QDir::cleanPath(c + QLatin1Char('/') + tail);
        const QString up = QFileInfo(head).absolutePath();
        if (up == head)
            break;
        tail = tail.isEmpty() ? QFileInfo(head).fileName() : QFileInfo(head).fileName() + QLatin1Char('/') + tail;
        head = up;
    }
    return n;
}

bool same(const QString &a, const QString &b)
{
    return !a.isEmpty() && !b.isEmpty() && a.compare(b, kCase) == 0;
}

// a == dir or a is below dir
bool under(const QString &a, const QString &dir)
{
    if (a.isEmpty() || dir.isEmpty())
        return false;
    if (same(a, dir))
        return true;
    const QString d = dir.endsWith(QLatin1Char('/')) ? dir : dir + QLatin1Char('/');
    return a.startsWith(d, kCase);
}

// both spellings: as given and with links resolved
bool underAny(const QString &a, const QString &dir)
{
    return under(norm(a), norm(dir)) || under(canon(a), canon(dir));
}

QString shown(const QString &p)
{
    return fmt::elideMiddle(QDir::toNativeSeparators(p), QFontMetrics(normalFont()), S(300));
}

QString q(const QString &p)
{
    return QStringLiteral("\"%1\"").arg(shown(p));
}

bool exists(const QString &p)
{
    const QFileInfo fi(p);
    return fi.exists() || fi.isSymLink();
}

// [del-611] the walk below a chosen folder: never into a link, a junction, a mounted folder, or (Linux, macOS) another
// drive or a bind mount
struct Walk {
    quint64 device = 0;          // the chosen folder's
    QSet<QString> mounts;        // where something is mounted (a bind mount too)
    explicit Walk(const QString &top)
    {
#ifndef Q_OS_WIN
        struct stat st {};
        if (::lstat(QFile::encodeName(top).constData(), &st) == 0) device = quint64(st.st_dev);
#endif
        for (const QStorageInfo &v : QStorageInfo::mountedVolumes()) mounts.insert(QDir::cleanPath(v.rootPath()));
        Q_UNUSED(top);
    }
    bool enters(const QFileInfo &d) const
    {
        if (d.isSymLink() || d.isJunction()) return false;
        const QString p = QDir::cleanPath(d.absoluteFilePath());
        if (g_seamLinkedDir && trash::redirected() && g_seamLinkedDir(p)) return false;
        if (mounts.contains(p)) return false;
#ifndef Q_OS_WIN
        struct stat st {};
        if (::lstat(QFile::encodeName(p).constData(), &st) != 0 || quint64(st.st_dev) != device) return false;
#endif
        return true;
    }
};

// files of a selection item, for the uploads that are known by name and size only
QList<QPair<QString, qint64>> filesOf(const QString &path)
{
    QList<QPair<QString, qint64>> out;
    const QFileInfo fi(path);
    if (fi.isDir() && !fi.isSymLink()) {
        QDirIterator it(path, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QFileInfo f = it.nextFileInfo();
            out << qMakePair(f.fileName(), f.size());
        }
    } else if (fi.isFile()) {
        out << qMakePair(fi.fileName(), fi.size());
    }
    return out;
}
} // namespace

Plan plan(const QList<Item> &items, const Context &ctx)
{
    Plan p;
    QStringList paths;
    QStringList shownFiles;
    for (const Item &it : items) {
        if (it.path.isEmpty() || !exists(it.path))
            continue;   // gone already: nothing to do for it
        const QString n = norm(it.path);
        QString root;
        for (const QString &r : ctx.roots)
            if (under(n, norm(r)) && (root.isEmpty() || norm(r).size() > root.size()))
                root = norm(r);
        if (root.isEmpty()) {
            p.refusal = QObject::tr("%1 is not inside one of your shared folders, so OctoMX does not delete it.").arg(q(it.path));
            return p;
        }
        // a link on the way (a linked folder inside the share) must not lead the delete out of it
        const QString parent = QFileInfo(n).absolutePath();
        if (!same(n, root) && !under(canon(parent), canon(root))) {
            p.refusal = QObject::tr("%1 is reached through a link that leads outside your shared folders, so OctoMX does not "
                                    "delete it.").arg(q(it.path));
            return p;
        }
        if (!ctx.incoming.isEmpty() && (underAny(ctx.incoming, it.path))) {
            p.refusal = QObject::tr("%1 is your incoming folder, where downloads are saved, or holds it. OctoMX does not delete it; "
                                    "you can delete single files in it.").arg(q(it.path));
            return p;
        }
        const struct { QString dir; const char *why; } guarded[] = {
            {ctx.incomplete, QT_TRANSLATE_NOOP("QObject", "%1 is, holds or lies in the folder of unfinished downloads. OctoMX does not delete it.")},
            {ctx.profile, QT_TRANSLATE_NOOP("QObject", "%1 is, holds or lies in OctoMX's profile folder (its settings and lists). OctoMX does not delete it.")},
            {ctx.program, QT_TRANSLATE_NOOP("QObject", "%1 is, holds or lies in the folder of the OctoMX program. OctoMX does not delete it.")},
        };
        for (const auto &g : guarded)
            if (!g.dir.isEmpty() && (underAny(g.dir, it.path) || underAny(it.path, g.dir))) {
                p.refusal = QObject::tr(g.why).arg(q(it.path));
                return p;
            }
        QList<QPair<QString, qint64>> files;
        bool filesListed = false;
        for (const Busy &b : ctx.busy) {
            bool hit = false;
            if (!b.path.isEmpty()) {
                hit = underAny(b.path, it.path) || underAny(it.path, b.path);
            } else if (b.upload && !b.name.isEmpty()) {
                if (!filesListed) {
                    files = filesOf(it.path);
                    filesListed = true;
                }
                for (const auto &f : std::as_const(files))
                    hit = hit || (same(f.first, b.name) && (b.size < 0 || f.second == b.size));
            }
            if (!hit)
                continue;
            if (b.upload)
                p.refusal = QObject::tr("%1 is being sent to %2 right now. Cancel that upload on the Transfers page, or wait until it "
                                        "has finished, then delete it.")
                                .arg(q(it.path), b.who.isEmpty() ? QObject::tr("another user") : b.who);
            else
                p.refusal = QObject::tr("%1 holds the data of the download \"%2\", which is still on the Transfers page. Remove that "
                                        "download there first: it can delete its file too.")
                                .arg(q(it.path), b.name);
            return p;
        }
        paths << n;
        if (QFileInfo(n).isDir() && !QFileInfo(n).isSymLink())
            for (const QString &f : it.shown) shownFiles << norm(f);   // [del-611]
        if (it.folder)
            for (const QString &r : ctx.roots)
                if (same(n, norm(r)) && !p.roots.contains(norm(r)))
                    p.roots << norm(r);
    }
    // nothing below another selected item
    std::sort(paths.begin(), paths.end(), [](const QString &a, const QString &b) { return a.size() < b.size(); });
    for (const QString &x : std::as_const(paths)) {
        bool inside = false;
        for (const QString &y : std::as_const(p.paths))
            inside = inside || under(x, y);
        if (!inside)
            p.paths << x;
    }
    // [del-611] what goes: a chosen file, or the files the list shows in a chosen folder, each as it is now; a folder
    // goes only when it is empty afterwards (never a link in it, never through one)
    QSet<QString> shownKeys;
    for (const QString &f : std::as_const(shownFiles)) shownKeys.insert(kCase == Qt::CaseInsensitive ? f.toCaseFolded() : f);
    const auto key = [](const QString &x) { return kCase == Qt::CaseInsensitive ? x.toCaseFolded() : x; };
    QSet<QString> taken;
    const auto take = [&](const QString &f) {
        const QFileInfo fi(f);
        const bool link = fi.isSymLink() || fi.isJunction();
        if (!link && !fi.isFile()) return;
        if (taken.contains(key(f))) return;
        taken.insert(key(f));
        Target t;
        t.path = f;
        t.link = link;
        if (!link) {
            t.size = fi.size();
            t.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
            t.id = mx::fileIdentityOf(f);   // [del-611]
        }
        p.targets << t;
        p.bytes += trash::allocatedSize(f);
    };
    for (const QString &x : std::as_const(p.paths)) {
        const QFileInfo fi(x);
        if (!fi.isDir() || fi.isSymLink() || fi.isJunction()) {
            take(x);   // chosen by itself: the user's choice (a link: the link goes)
            continue;
        }
        // [del-611] folder by folder, never through a link, a junction or a mount (QDirIterator enters junctions)
        const Walk walk(x);
        const QString within = canon(x);
        const int before = int(p.targets.size());
        QStringList dirs{x}, todo{x};
        while (!todo.isEmpty()) {
            const QString dir = todo.takeLast();
            const QFileInfoList entries = QDir(dir).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
            for (const QFileInfo &f : entries) {
                const QString fp = norm(f.absoluteFilePath());
                const bool link = f.isSymLink() || f.isJunction();
                if (f.isDir() && !link) {
                    if (walk.enters(f)) {
                        dirs << fp;
                        todo << fp;
                    } else {
                        ++p.linked;
                    }
                    continue;
                }
                if (link && f.isDir()) {   // a linked folder (a junction, a link to a folder): stays, not entered
                    ++p.linked;
                    continue;
                }
                if (shownKeys.contains(key(fp)))
                    take(fp);
                else
                    ++p.others;
            }
        }
        for (int i = before; i < p.targets.size(); ++i) p.targets[i].within = within;
        std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
        p.dirs << dirs;
    }
    p.files = int(p.targets.size());
    return p;
}

DeleteTexts texts(const QList<Item> &items, const Plan &p)
{
    DeleteTexts t;
    t.forGood = true;   // [del-611] every delete is permanent
    const QString effectOne = QObject::tr("It leaves OctoMX's shared files and the disk: it is deleted permanently and cannot be brought back.");
    const QString effectMany = QObject::tr("They leave OctoMX's shared files and the disk: they are deleted permanently and cannot be brought back.");
    const QString amount = QObject::tr("%n file(s), %1", nullptr, p.files).arg(fmt::size(p.bytes));
    // [del-611] what of the chosen folders stays
    const QString stays = p.others > 0 ? QObject::tr("%n other file(s) in it that the list does not show (hidden, not read yet or left out "
                                                     "by the filter) stay on the disk, and so does the folder.", nullptr, p.others)
                                       : QString();
    if (p.paths.size() == 1) {
        const QString path = p.paths.first();
        const bool folder = QFileInfo(path).isDir() && !QFileInfo(path).isSymLink();
        const bool root = p.roots.contains(path);
        t.target = shown(path);
        if (!folder) {
            t.title = QObject::tr("Delete File");
            t.question = QObject::tr("Delete the file \"%1\" from your disk?").arg(QFileInfo(path).fileName());
            t.details = fmt::size(p.bytes);
            t.button = QObject::tr("Delete File");
        } else if (root) {
            t.title = QObject::tr("Delete Shared Folder");
            t.question = QObject::tr("Delete the shared folder below and the files of it that the list shows from your disk?");
            t.target = QFileInfo(path).fileName().isEmpty() ? shown(path) : QFileInfo(path).fileName();
            t.boldTarget = true;
            t.details = QObject::tr("In %1. This is one of your shared folders. Deleting it removes the share AND deletes its files "
                                    "(%2) from the disk.").arg(shown(QFileInfo(path).absolutePath()), amount);
            if (!stays.isEmpty())
                t.details += QLatin1Char(' ') + stays;
            t.hint = QObject::tr("To stop sharing it without deleting anything, use Unshare Folder instead.");
            t.button = QObject::tr("Delete Folder");
        } else {
            t.title = QObject::tr("Delete Folder");
            t.question = QObject::tr("Delete this folder and the files in it that the list shows from your disk?");
            t.target = QFileInfo(path).fileName();
            t.boldTarget = true;
            t.details = QObject::tr("In %1: %2.").arg(shown(QFileInfo(path).absolutePath()), amount);
            if (!stays.isEmpty())
                t.details += QLatin1Char(' ') + stays;
            t.hint = QObject::tr("To stop sharing it without deleting anything, use Un-share Folder instead.");
            t.button = QObject::tr("Delete Folder");
        }
        t.effect = folder ? effectMany : effectOne;
    } else {
        t.title = QObject::tr("Delete Files");
        t.question = QObject::tr("Delete these %n items from your disk?", nullptr, int(p.paths.size()));
        QStringList lines;
        for (int i = 0; i < p.paths.size() && i < 6; ++i) {
            const QFileInfo fi(p.paths.at(i));
            lines << (fi.isDir() && !fi.isSymLink() ? QObject::tr("%1 (folder)").arg(shown(p.paths.at(i))) : shown(p.paths.at(i)));
        }
        if (p.paths.size() > 6)
            lines << QObject::tr("and %n more", nullptr, int(p.paths.size() - 6));
        t.target = lines.join(QLatin1Char('\n'));
        t.details = QObject::tr("%1 in all.").arg(amount);
        if (p.others > 0)   // [del-611]
            t.details += QLatin1Char(' ') + QObject::tr("%n other file(s) in the chosen folders that the list does not show stay on the disk.",
                                                        nullptr, p.others);
        t.effect = effectMany;
        if (!p.roots.isEmpty()) {
            t.boldTarget = true;
            t.warning = p.roots.size() == 1 ? QObject::tr("One of them is a shared folder: its share is removed and its content deleted.")
                                            : QObject::tr("%n of them are shared folders: their shares are removed and their content deleted.", nullptr, int(p.roots.size()));
            t.hint = QObject::tr("To stop sharing a folder without deleting anything, use Unshare Folder instead.");
        }
        t.button = QObject::tr("Delete %n Items", nullptr, int(p.paths.size()));
    }
    Q_UNUSED(items)
    return t;
}

Outcome run(const Plan &p)
{
    Outcome o;
    for (const Target &t : p.targets) {
        // [del-611] found in a chosen folder: its folder must still lie there, links resolved (a folder on the way made a
        // link or a junction since the question: it stays)
        if (!t.within.isEmpty() && !under(canon(QFileInfo(t.path).absolutePath()), t.within)) {
            ++o.changed;
            continue;
        }
        trash::Expect e;
        e.size = t.size;
        e.mtimeMs = t.mtimeMs;
        e.link = t.link;
        e.id = t.id;   // [del-611]
        QString err;
        switch (trash::removeFile(t.path, &e, &err)) {
        case trash::Outcome::Removed:
            o.deleted << t.path;
            break;
        case trash::Outcome::Gone:
            break;
        case trash::Outcome::Changed:
            ++o.changed;
            break;
        case trash::Outcome::Failed: {
            o.failed << t.path;
            o.errors << err;   // the file and the system's code (Windows: "Windows error 32: ...")
            break;
        }
        }
    }
    // [del-611] only the folders that held a file deleted now (and the folders above it up to the chosen one), when they
    // are empty after it: an empty folder the user made stays
    QSet<QString> held;
    const auto k = [](const QString &x) { return kCase == Qt::CaseInsensitive ? x.toCaseFolded() : x; };
    QSet<QString> listed;
    for (const QString &d : p.dirs) listed.insert(k(d));
    for (const QString &f : std::as_const(o.deleted))
        for (QString d = norm(QFileInfo(f).absolutePath()); listed.contains(k(d)) && !held.contains(k(d));) {
            held.insert(k(d));
            const QString up = norm(QFileInfo(d).absolutePath());
            if (up == d) break;
            d = up;
        }
    for (const QString &d : p.dirs)
        if (held.contains(k(d)) && trash::removeEmptyDir(d)) o.removedDirs << d;
    return o;
}

} // namespace mx::ui::shdel
