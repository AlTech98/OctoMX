// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] Renaming the files of a torrent on the disk (issue #43): see bt_rename.h.
#include "bt_rename.h"
#include "bt_common.h"
#include "bt_plugin_impl.h"
#include "bt_worker.h"
#include "mx/durable_file.h"
#include "mx/file_names.h"
#include "mx/ui_text.h"
#include "mx/log_text.h"
#include "mx/trash.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <system_error>

#include <libtorrent/load_torrent.hpp>

#include <libtorrent/alert_types.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/settings_pack.hpp>
#include <libtorrent/torrent_info.hpp>

namespace mx {
namespace bt {

// ------------------------------------------------------------------------------------------------ helpers
QString cleanRel(const QString &path)
{
    QString p = QDir::cleanPath(QDir::fromNativeSeparators(path));
    while (p.startsWith(QLatin1String("./")))
        p.remove(0, 2);
    while (p.endsWith(QLatin1Char('/')))
        p.chop(1);
    return p;
}

QString namesNotice(const QStringList &told)
{
    if (told.isEmpty())
        return QString();
    return MX_TR("A file of that name in this folder belongs to another download, another torrent or the library: this torrent "
                 "writes %1.")
        .arg(outsideText(told.join(QStringLiteral(", "))));
}

QString filePathOf(const lt::file_storage &fs, const QMap<int, QString> &names, int i)
{
    const auto it = names.constFind(i);
    if (it != names.cend())
        return QDir::toNativeSeparators(it.value());
    return QString::fromStdString(fs.file_path(lt::file_index_t(i)));
}

std::string diskPath(const lt::file_storage &fs, const QMap<int, QString> &names, lt::file_index_t i, const std::string &save)
{
    const auto it = names.constFind(static_cast<int>(i));
    if (it == names.cend())
        return fs.file_path(i, save);
    return QDir::toNativeSeparators(QDir(QString::fromStdString(save)).filePath(it.value())).toStdString();
}

QString shownName(const lt::file_storage &fs, const QMap<int, QString> &names)
{
    if (fs.num_files() <= 0)
        return QString();
    const QString first = cleanRel(filePathOf(fs, names, 0));
    if (fs.num_files() == 1)
        return QFileInfo(first).fileName();
    return first.section(QLatin1Char('/'), 0, 0);
}

void noteNamesIn(TorrentSnapshot &s, const lt::file_storage &fs, const QString &ownName, const QMap<int, QString> &names)
{
    if (names.isEmpty())
        return;
    s.origName = ownName;
    s.name = shownName(fs, names);
    for (int i = 0; i < s.files.size() && i < fs.num_files(); ++i) {
        const auto it = names.constFind(i);
        if (it == names.cend())
            continue;
        s.origPaths.insert(i, QString::fromStdString(fs.file_path(lt::file_index_t(i))));
        s.files[i].path = QDir::toNativeSeparators(it.value());
    }
}

namespace {

// the record, synced (a library seed's record is written plainly otherwise: a rename must not be lost)
void writeRecordSynced(const QString &dataDir, const QString &id, const Record &rec)
{
    const QByteArray json = QJsonDocument(QJsonObject::fromVariantMap(rec.toVariant())).toJson(QJsonDocument::Indented);
    QString err;
    if (!writeFileAtomic(Worker::torrentsDir(dataDir) + QLatin1Char('/') + id + QStringLiteral(".json"), json, &err, true))
        qCWarning(lcBt) << "cannot write record" << id << userPathsIn(err);
}

// [eng-1] test seam (tst_bt_rename): MX_TEST_RENAME_CRASH_AT_END ends the process right after the record that ends a
// rename (no namesTo any more) is on the disk: the folders the rename emptied must be gone by then
void crashAtEndSeam()
{
    if (Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_RENAME_CRASH_AT_END"))) {
        qCWarning(lcBt) << "MX_TEST_RENAME_CRASH_AT_END: the process ends after the record of the rename's end";
        std::_Exit(3);
    }
}

bool isFileThere(const QString &path)
{
    const QFileInfo fi(path);
    return fi.isFile() || fi.isSymLink();
}

QString describe(const lt::error_code &ec, const QString &file)
{
    QString why = QString::fromLocal8Bit(ec.message().c_str());
    if (ec == boost::system::errc::file_exists)
        why = MX_TR("a file of that name is there already (it is never overwritten)");
    else if (ec == boost::system::errc::permission_denied || ec == boost::system::errc::operation_not_permitted)
        why = MX_TR("access denied (the file may be open in another program, or the disk is read-only): %1").arg(outsideText(why));
    else if (ec == boost::system::errc::read_only_file_system)
        why = MX_TR("the disk is read-only");
    else if (ec == boost::system::errc::no_space_on_device)
        why = MX_TR("the disk is full");
    // [lang-1] "the file": the engine's "Cannot rename %1: %2. Nothing was changed." holds this text; with the same
    // start this one would read every such sentence as a file name and a reason of someone else
    return MX_TR("Cannot rename the file \"%1\": %2").arg(outsideText(QFileInfo(file).fileName()), maybeProgramText(why));
}

} // namespace

bool applyNames(lt::add_torrent_params &atp, Record &rec, QMap<int, QString> *rest)
{
    if (rest)
        rest->clear();
    const bool cut = !rec.namesTo.isEmpty();
    bool changed = cut;
    if (!atp.ti || !atp.ti->is_valid()) {
        // no metadata yet: the names as they were last confirmed (libtorrent applies them when the metadata comes)
        QMap<int, QString> use = rec.names;
        if (cut) {
            use = rec.namesTo;
            rec.names = use;
            rec.namesTo.clear();
        }
        atp.renamed_files.clear();
        for (auto it = use.cbegin(); it != use.cend(); ++it)
            atp.renamed_files[lt::file_index_t(it.key())] = QDir::toNativeSeparators(it.value()).toStdString();
        return changed;
    }
    const lt::file_storage &fs = atp.ti->layout();
    const QString save = QString::fromStdString(atp.save_path.empty() ? rec.savePath.toStdString() : atp.save_path);
    QMap<int, QString> fromResume;
    for (const auto &kv : atp.renamed_files)
        fromResume.insert(static_cast<int>(kv.first), cleanRel(QString::fromStdString(kv.second)));
    QMap<int, QString> names;
    for (int i = 0; i < fs.num_files(); ++i) {
        const QString own = cleanRel(QString::fromStdString(fs.file_path(lt::file_index_t(i))));
        // where the file can be: the name a rename goes to, the confirmed one, libtorrent's own, the torrent's own
        QStringList cands;
        auto add = [&cands](const QString &p) {
            if (!p.isEmpty() && !cands.contains(p))
                cands << p;
        };
        add(rec.namesTo.value(i));
        add(rec.names.value(i));
        add(fromResume.value(i));
        add(own);
        if (!cut && !rec.names.contains(i) && !fromResume.contains(i))
            continue;   // never renamed: libtorrent's own path, as before
        const qint64 want = fs.file_size(lt::file_index_t(i));
        if (!rec.namesTo.contains(i) && rec.names.contains(i)) {
            // a confirmed name is where the file is: a file under its old name is not this torrent's (another
            // torrent's, the user's: never taken, see decideNames)
            names.insert(i, rec.names.value(i));
            continue;
        }
        if (rec.namesTo.contains(i)) {
            // a stop inside names::renameNoReplace's fallbacks (file systems without RENAME_NOREPLACE): the new
            // name and the old one are one file (link() + unlink() cut): the old name goes; or the new name is
            // an empty placeholder (no hard links: the placeholder, then rename() cut) beside the whole file under
            // the old one: the placeholder goes. Only for this pair, the record names both
            const QString toAbs = QDir(save).filePath(rec.namesTo.value(i));
            for (const QString &c : std::as_const(cands)) {
                if (c == rec.namesTo.value(i))
                    continue;
                const QString fromAbs = QDir(save).filePath(c);
                if (!isFileThere(fromAbs) || !isFileThere(toAbs))
                    continue;
                std::error_code ec;
                if (std::filesystem::equivalent(std::filesystem::path(fromAbs.toStdWString()), std::filesystem::path(toAbs.toStdWString()), ec) && !ec) {
                    if (QFile::remove(fromAbs))
                        qCInfo(lcBt).noquote() << "torrent" << rec.id.left(8) << "one file under two names after a stop: the old name goes,"
                                               << userText(c);
                } else if (QFileInfo(toAbs).size() == 0 && QFileInfo(fromAbs).size() > 0 && want > 0) {
                    if (QFile::remove(toAbs))
                        qCInfo(lcBt).noquote() << "torrent" << rec.id.left(8) << "an empty placeholder of a cut rename removed:"
                                               << userText(rec.namesTo.value(i));
                }
            }
        }
        // [iss-12] more than one there (a copy a full disk cut, a stray file): the one of the torrent's size,
        // else the longest; never a shorter file over a complete one. Equal: the order above
        QString pick;
        qint64 best = -1;
        for (const QString &c : std::as_const(cands)) {
            const QFileInfo fi(QDir(save).filePath(c));
            if (!fi.isFile() && !fi.isSymLink())
                continue;
            const qint64 sz = fi.size();
            if (pick.isEmpty() || (sz == want && best != want) || (best != want && sz > best)) {
                pick = c;
                best = sz;
            }
        }
        if (pick.isEmpty())   // nothing on the disk yet: the name it is meant to have
            pick = cut ? rec.namesTo.value(i, own) : rec.names.value(i, fromResume.value(i, own));
        if (pick != own)
            names.insert(i, pick);
        if (cut && rest && rec.namesTo.value(i, own) != pick)
            rest->insert(i, rec.namesTo.value(i, own));
    }
    if (names != rec.names) {
        if (!rec.names.isEmpty() || !names.isEmpty())
            qCInfo(lcBt) << "torrent" << rec.id.left(8) << "files under the names found on the disk:" << names.size() << "renamed";
        rec.names = names;
        changed = true;
    }
    rec.namesTo.clear();
    atp.renamed_files.clear();
    for (auto it = names.cbegin(); it != names.cend(); ++it)
        atp.renamed_files[lt::file_index_t(it.key())] = QDir::toNativeSeparators(it.value()).toStdString();
    return changed;
}

void pruneEmptyDirs(const QString &save, const QStringList &oldRelPaths)
{
    // every folder the old paths were in, up to (not including) the save folder, the deepest first: a
    // folder of two emptied sub folders goes too
    const QString root = QDir::cleanPath(QDir(save).absolutePath());
    QSet<QString> dirs;
    for (const QString &rel : oldRelPaths) {
        QString dir = QFileInfo(QDir(root).filePath(cleanRel(rel))).absolutePath();
        while (dir.startsWith(root + QLatin1Char('/')) && !dirs.contains(dir)) {
            dirs.insert(dir);
            dir = QFileInfo(dir).absolutePath();
        }
    }
    QStringList deepFirst(dirs.cbegin(), dirs.cend());
    std::sort(deepFirst.begin(), deepFirst.end(), [](const QString &a, const QString &b) {
        const int da = int(a.count(QLatin1Char('/'))), db = int(b.count(QLatin1Char('/')));
        return da != db ? da > db : a < b;
    });
    // [del-611] through the delete helper: never a link or what it leads to; the system refuses a folder that is not empty
    for (const QString &dir : std::as_const(deepFirst)) {
        QDir d(dir);
        if (d.exists() && d.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))
            trash::removeEmptyDir(dir);
    }
}

// ------------------------------------------------------------------------------------------------ worker
void Worker::applyNamesAt(Torrent &t, lt::add_torrent_params &atp)
{
    QMap<int, QString> rest;
    // a rename a stop cut held this torrent: the run state it had (or the user asked for meanwhile) comes back,
    // whatever the resume data saved at the stop says; when files of it still have to move (below), it is added
    // paused and the rest of the rename gives that state back at its end (renameFiles, finishRename)
    auto giveRunBack = [this, &t, &atp] {
        if (!t.rec.heldRun)
            return;
        switch (t.rec.heldRun) {
        case 1: atp.flags &= ~(lt::torrent_flags::paused | lt::torrent_flags::auto_managed); break;
        case 2: atp.flags = (atp.flags & ~lt::torrent_flags::paused) | lt::torrent_flags::auto_managed; break;
        default: atp.flags = (atp.flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed; break;
        }
        qCInfo(lcBt) << "torrent" << t.id.left(8) << "held for a rename when OctoMX stopped: its run state comes back (" << t.rec.heldRun << ")";
        t.rec.heldRun = 0;
        writeRecordSynced(m_dataDir, t.id, t.rec);
    };
    // asked for during a rename a stop cut: done after the rest of the rename (queued behind it, held while it runs)
    auto pushAfter = [this, &t] {
        if (!t.rec.afterRename)
            return;
        const QString id = t.id;
        const int after = t.rec.afterRename;
        t.pendingOps.push_back([this, id, after] {
            Torrent *x = find(id);
            if (!x)
                return;
            if (after & Record::kAfterRecheck) {
                x->rec.afterRename &= ~Record::kAfterRecheck;
                persistRecord(*x);
                recheck(id);   // held again (and written down) if the rename still runs
            }
            if (after & Record::kAfterRemove)
                removeTorrent(id, after & Record::kAfterDeleteFiles, after & Record::kAfterQuiet);
        });
    };
    if (t.rec.names.isEmpty() && t.rec.namesTo.isEmpty() && t.rec.namesFrom.isEmpty() && atp.renamed_files.empty()) {
        giveRunBack();
        return pushAfter();
    }
    // a rename a stop cut: the folders its files came from (removed below once they are empty)
    QStringList oldPaths = t.rec.namesFrom.values();   // [eng-1] where they were before it (records of 6.01 and newer)
    if (!t.rec.namesTo.isEmpty() && atp.ti && atp.ti->is_valid())
        for (auto it = t.rec.namesTo.cbegin(); it != t.rec.namesTo.cend(); ++it)
            if (it.key() >= 0 && it.key() < atp.ti->layout().num_files())
                oldPaths << t.rec.names.value(it.key(), QString::fromStdString(atp.ti->layout().file_path(lt::file_index_t(it.key()))));
    bool changed = applyNames(atp, t.rec, &rest);
    // [eng-1] the rename ends here: its emptied folders go before the record says it ended, so a stop at any moment
    // leaves either a record that names them or no such folder (the rename's own end does the same, finishRename)
    if (rest.isEmpty()) {
        if (!oldPaths.isEmpty()) {
            const QString save = QString::fromStdString(atp.save_path.empty() ? t.rec.savePath.toStdString() : atp.save_path);
            pruneEmptyDirs(save, oldPaths);
            durable::syncDir(save);
        }
        changed = changed || !t.rec.namesFrom.isEmpty();
        t.rec.namesFrom.clear();
    }
    if (changed) {
        writeRecordSynced(m_dataDir, t.id, t.rec);
        if (rest.isEmpty() && !oldPaths.isEmpty())
            crashAtEndSeam();
    }
    if (rest.isEmpty() || !t.rec.heldRun)
        giveRunBack();
    else   // held from the start: the rest of the rename need not wait for a pause
        atp.flags = (atp.flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed;
    if (!rest.isEmpty()) {
        // a rename that a stop cut: its other files follow once the torrent is in the session
        qCInfo(lcBt) << "torrent" << t.id.left(8) << "a rename was cut by a stop:" << rest.size() << "files are renamed now";
        const QString id = t.id;
        t.renamePending = true;
        t.pendingOps.push_back([this, id, rest, oldPaths] {
            if (Torrent *x = find(id))
                x->renamePending = false;
            renameFiles(id, rest, true);
            if (Torrent *x = find(id); x && x->renaming) {
                x->renaming->oldPaths << oldPaths;   // also the folders of the files renamed before the stop
            } else if (x && x->inSession && x->rec.heldRun) {   // not started: the run state comes back now
                const int run = std::exchange(x->rec.heldRun, 0);
                writeRecordSynced(m_dataDir, x->id, x->rec);
                if (run == 2) {
                    x->h.set_flags(lt::torrent_flags::auto_managed);
                    x->h.resume();
                } else if (run == 1) {
                    x->h.resume();
                }
            }
        });
    }
    pushAfter();
}

QString Worker::torrentName(const Torrent &t) const
{
    if (t.ti && t.ti->is_valid() && !t.rec.names.isEmpty())
        return shownName(t.ti->layout(), t.rec.names);
    return t.st.name.empty() ? t.rec.name : QString::fromStdString(t.st.name);
}

void Worker::noteNames(const Torrent &t, TorrentSnapshot &s) const
{
    s.renaming = bool(t.renaming) || t.renamePending;
    if (t.ti && t.ti->is_valid())
        noteNamesIn(s, t.ti->layout(), QString::fromStdString(t.ti->name()), t.rec.names);
}

void Worker::renameFiles(const QString &id, const QMap<int, QString> &paths, bool quiet)
{
    Torrent *t = find(id);
    QStringList values;   // the names in the texts below, marked in the log
    for (auto it = paths.cbegin(); it != paths.cend(); ++it)
        values << QDir::toNativeSeparators(cleanRel(it.value())) << QFileInfo(it.value()).fileName();
    auto fail = [this, id, quiet, t, &values](const QString &why) {
        qCInfo(lcBt).noquote() << "torrent" << id.left(8) << "not renamed:" << userValuesIn(why, values);
        if (quiet)
            return;
        const TorrentSnapshot snap = t ? makeSnapshot(*t) : TorrentSnapshot();
        post([sink = m_sink, id, why, snap] { sink->wRenamed(id, false, why, snap); });
    };
    if (!t || t->removing)
        return fail(MX_TR("the torrent is not there any more"));
    if (swapDefer(t, [this, id, paths, quiet] { renameFiles(id, paths, quiet); }))   // [frag-611] D4: after the drop
        return;
    if (defer(t, [this, id, paths, quiet] { renameFiles(id, paths, quiet); }))
        return;   // added a moment ago: as soon as libtorrent has it
    if (deferNames(t, [this, id, paths, quiet] { renameFiles(id, paths, quiet); }))
        return;   // [iss-12] once its names are decided
    if (!t->ti || !t->ti->is_valid())
        return fail(MX_TR("its file list is not known yet"));
    if (t->renaming)
        return fail(MX_TR("a rename of it runs already"));
    const lt::file_storage &fs = t->ti->layout();
    const QString save = t->haveStatus && !t->st.save_path.empty() ? QString::fromStdString(t->st.save_path) : t->rec.savePath;
    auto r = std::make_shared<Torrent::Renaming>();
    r->before = t->rec.names;
    r->quiet = quiet;
    QMap<int, QString> target = t->rec.names;
    QSet<QString> newPaths;
    // [iss-12] what the other torrents of this session use in that folder, also before it is on the disk:
    // their files, the folders they are in, libtorrent's part file
    const bool cs = names::caseSensitiveAt(save);
    auto key = [cs](const QString &abs) { return names::sameNameKey(QDir::cleanPath(QDir::fromNativeSeparators(abs)), cs); };
    QSet<QString> others;   // files and folders; files only
    const QSet<QString> otherFiles = otherTorrentFiles(t, cs, &others);
    for (auto it = paths.cbegin(); it != paths.cend(); ++it) {
        const int i = it.key();
        const QString np = cleanRel(it.value());
        if (i < 0 || i >= fs.num_files() || np.isEmpty() || np.startsWith(QLatin1String("../")) || np == QLatin1String("..")
            || QDir::isAbsolutePath(np))
            return fail(MX_TR("no such file in the torrent, or a path outside its folder"));
        const QString cur = cleanRel(filePathOf(fs, t->rec.names, i));
        if (np == cur)
            continue;
        values << QDir::toNativeSeparators(cur) << QFileInfo(cur).fileName();
        if (newPaths.contains(np.toLower()))
            return fail(MX_TR("two files would get the same name"));
        newPaths.insert(np.toLower());
        // a case-only change is the same file on a disk that does not tell case apart: libtorrent decides
        if (np.compare(cur, Qt::CaseInsensitive) != 0 && (isFileThere(QDir(save).filePath(np)) || QFileInfo(QDir(save).filePath(np)).isDir()))
            return fail(MX_TR("\"%1\" is there already (it is never overwritten)").arg(QDir::toNativeSeparators(np)));
        // the file under its present name is another torrent's (this one was stopped before it wrote, see
        // Download::torrentClash): it is not moved, neither by us nor by libtorrent
        if (otherFiles.contains(key(QDir(save).filePath(cur))) && isFileThere(QDir(save).filePath(cur)))
            return fail(MX_TR("the file \"%1\" on the disk is another torrent's: remove this download (that file is kept) or add it again in another folder")
                            .arg(QDir::toNativeSeparators(cur)));
        const QString nk = key(QDir(save).filePath(np));
        bool usedByOther = others.contains(nk) || otherFiles.contains(nk);
        for (QString up = QFileInfo(QDir::cleanPath(QDir(save).filePath(np))).absolutePath(); !usedByOther && up.startsWith(QDir::cleanPath(save) + QLatin1Char('/'));
             up = QFileInfo(up).absolutePath())
            usedByOther = otherFiles.contains(key(up));   // a folder of ours where another torrent has a file
        if (usedByOther)
            return fail(MX_TR("another torrent uses \"%1\" in this folder (it is never overwritten)").arg(QDir::toNativeSeparators(np)));
        r->todo.push_back({i, np});
        r->newPaths << np;
        for (const QString &part : cur.split(QLatin1Char('/')) + np.split(QLatin1Char('/')))
            if (!r->logValues.contains(part))
                r->logValues << part;
        target.insert(i, np);   // explicit, also a torrent's own name (an empty map would mean no rename runs)
    }
    if (r->todo.empty()) {
        if (!quiet) {
            const TorrentSnapshot snap = makeSnapshot(*t);
            post([sink = m_sink, id, snap] { sink->wRenamed(id, true, QString(), snap); });
        }
        return;
    }
    // a running or queued torrent is held first: libtorrent then has no file of it open, no peer reads or writes
    // one while it is moved, and the auto manager does not start it meanwhile (torrent_paused_alert goes on, see
    // handleAlert). The run state it gets back is written with the names it goes to, so a stop of any kind
    // cannot leave it paused: the next add gives it back (applyNamesAt)
    if (t->inSession) {
        const lt::torrent_status st = t->h.status({});
        const bool autoManaged = bool(st.flags & lt::torrent_flags::auto_managed), paused = bool(st.flags & lt::torrent_flags::paused);
        if (autoManaged || !paused) {
            r->heldPause = true;
            r->wasAuto = autoManaged;
            r->waitingPause = !paused;
            t->rec.heldRun = autoManaged ? 2 : 1;
        } else if (t->rec.heldRun) {   // the rest of a rename a stop cut: added held (applyNamesAt), the state is in the record
            r->heldPause = true;
            r->wasAuto = t->rec.heldRun == 2;
        }
    }
    // the names it goes to are on the disk before the first file is touched (see applyNames), and where the files
    // were ([eng-1]: the rest of a cut rename keeps the places from before the stop)
    t->rec.namesTo = target;
    for (const auto &x : r->todo)
        if (!t->rec.namesFrom.contains(x.first))
            t->rec.namesFrom.insert(x.first, cleanRel(filePathOf(fs, t->rec.names, x.first)));
    for (int i : t->rec.origins.keys())   // [frag-611] before OctoMX renames them (the rename changes them too)
        lookOrigin(*t, i, Look::Rule);
    t->notesDirty = false;
    writeRecordSynced(m_dataDir, t->id, t->rec);
    if (Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_RENAME_CRASH_AFTER"))) {   // test seam: a crash after N files
        r->crashAfter = qEnvironmentVariableIntValue("MX_TEST_RENAME_CRASH_AFTER");
    }
    t->renaming = r;
    qCInfo(lcBt) << "torrent" << id.left(8) << "renaming" << r->todo.size() << "files";
    if (r->heldPause) {
        t->h.unset_flags(lt::torrent_flags::auto_managed);
        if (r->waitingPause) {
            t->h.pause();
            QTimer::singleShot(15000, this, [this, id] {   // libtorrent always answers; never wait for ever
                Torrent *x = find(id);
                if (x && x->renaming && x->renaming->waitingPause) {
                    x->renaming->waitingPause = false;
                    renameNext(*x);
                }
            });
            return;
        }
    }
    renameNext(*t);
}

bool Worker::afterRename(Torrent *t, std::function<void()> op)
{
    if (!t || !t->renaming)
        return false;
    t->renaming->after.push_back(std::move(op));
    return true;
}

// One file: OctoMX renames it on the disk without ever replacing a file (mx::names::renameNoReplace), then
// libtorrent takes the new name (the old file is gone: it only changes its mapping, it never copies)
void Worker::renameNext(Torrent &t)
{
    if (!t.renaming)
        return;
    Torrent::Renaming &r = *t.renaming;
    if (r.waitingPause)
        return;
    if (r.crashAfter >= 0 && int(r.done.size()) >= r.crashAfter && !r.undoing) {
        qCWarning(lcBt) << "MX_TEST_RENAME_CRASH_AFTER: the process ends in the middle of a rename";
        std::_Exit(3);
    }
    if (r.todo.empty())
        return finishRename(t);
    if (!t.inSession || !t.ti || !t.ti->is_valid()) {
        // the session stops: what is renamed stays so, the record keeps the names it goes to, the next
        // start finishes the rename (applyNames)
        r.error = QStringLiteral("OctoMX stopped in the middle of the rename: it is finished at the next start");
        r.cut = true;
        r.todo.clear();
        return finishRename(t);
    }
    const lt::file_storage &fs = t.ti->layout();
    const int i = r.todo.front().first;
    const QString np = r.todo.front().second;
    const QString save = t.haveStatus && !t.st.save_path.empty() ? QString::fromStdString(t.st.save_path) : t.rec.savePath;
    const QString oldRel = cleanRel(filePathOf(fs, t.rec.names, i));
    const QString oldAbs = QDir(save).filePath(oldRel), newAbs = QDir(save).filePath(np);
    if (isFileThere(oldAbs)) {
        QDir().mkpath(QFileInfo(newAbs).absolutePath());
        QString sys;
        const names::MoveResult mr = names::renameNoReplace(oldAbs, newAbs, &sys);
        if (mr != names::MoveResult::Done)
            return renameFailed(t, MX_TR("Cannot rename the file \"%1\": %2").arg(outsideText(QFileInfo(oldAbs).fileName()), maybeProgramText(names::moveResultText(mr, sys))));
    } else {
        const QFileInfo n(newAbs);
        if ((n.exists() || n.isSymLink()) && oldRel.compare(np, Qt::CaseInsensitive) != 0)   // never take a file that is not ours
            return renameFailed(t, MX_TR("Cannot rename the file \"%1\": %2")
                                       .arg(outsideText(QFileInfo(oldAbs).fileName()),
                                            programText(MX_TR("a file or folder of that name is there already (it is never overwritten)"))));
    }
    r.inFlight = i;
    t.h.rename_file(lt::file_index_t(i), QDir::toNativeSeparators(np).toStdString());
}

void Worker::renameFailed(Torrent &t, const QString &err)
{
    Torrent::Renaming &r = *t.renaming;
    r.inFlight = -1;
    if (!r.undoing) {
        // all or nothing: the files renamed before it go back to their names, the last one first
        qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << userValuesIn(err, r.logValues) << "- the" << r.done.size()
                               << "files renamed before go back";
        r.undoing = true;
        r.error = err;
        r.todo.clear();
        for (auto it = r.done.rbegin(); it != r.done.rend(); ++it)
            r.todo.push_back(*it);
        r.done.clear();
        t.rec.namesTo = r.before;
        for (const auto &x : r.todo)   // explicit, also a torrent's own name (an empty map would mean no rename runs)
            t.rec.namesTo.insert(x.first, x.second);
        if (t.ti && t.ti->is_valid())   // [eng-1] the undo empties the new folders: where each file is now
            for (const auto &x : r.todo)
                t.rec.namesFrom.insert(x.first, cleanRel(filePathOf(t.ti->layout(), t.rec.names, x.first)));
        writeRecordSynced(m_dataDir, t.id, t.rec);
    } else {
        // a file that does not go back: it stays where it is (the record says where), the others go on
        qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "undo of a rename:" << userValuesIn(err, r.logValues);
        r.stuck << err;
        if (!r.todo.empty())
            r.todo.erase(r.todo.begin());
    }
    renameNext(t);
}

void Worker::onFileRenamed(const lt::torrent_handle &h, int index, const QString &newName, const lt::error_code *ec)
{
    Torrent *t = find(h);
    if (!t || !t->ti)
        return;
    const lt::file_storage &fs = t->ti->layout();
    if (index < 0 || index >= fs.num_files())
        return;
    if (t->naming > 0) {   // [iss-12] decideNames(): only libtorrent's mapping changes (the record has the names already)
        if (ec && t->naming == 2) {
            t->naming = 3;
            t->namingText = QString::fromLocal8Bit(ec->message().c_str());
        }
        return;
    }
    const std::shared_ptr<Torrent::Renaming> r = t->renaming;
    const bool ours = r && r->inFlight == index && !r->todo.empty() && r->todo.front().first == index;
    const QString old = cleanRel(filePathOf(fs, t->rec.names, index));
    const QString own = cleanRel(QString::fromStdString(fs.file_path(lt::file_index_t(index))));
    if (!ec) {
        const QString np = ours ? r->todo.front().second : cleanRel(newName);
        if (np == own)
            t->rec.names.remove(index);
        else
            t->rec.names.insert(index, np);
        t->sharingChecked = false;
        if (!ours) {   // not one of ours (libtorrent's own): kept
            writeRecordSynced(m_dataDir, t->id, t->rec);
            return;
        }
        r->oldPaths << old;
        if (!r->undoing)
            r->done.push_back({index, old});
        r->todo.erase(r->todo.begin());
        r->inFlight = -1;
        renameNext(*t);
        return;
    }
    if (!ours)
        return;
    // libtorrent did not take the name (the file is under the new name already): it goes back first
    const QString save = QString::fromStdString(t->st.save_path);
    const QString newAbs = QDir(save).filePath(r->todo.front().second), oldAbs = QDir(save).filePath(old);
    if (isFileThere(newAbs) && !isFileThere(oldAbs))
        names::renameNoReplace(newAbs, oldAbs);
    renameFailed(*t, describe(*ec, oldAbs));
}

void Worker::finishRename(Torrent &t)
{
    const std::shared_ptr<Torrent::Renaming> r = std::exchange(t.renaming, nullptr);
    if (!r)
        return;
    // cut: the names it goes to, the run state it gets back and what was asked for meanwhile stay in the record;
    // the next add finishes the rename, gives the run state back and does the rest (applyNamesAt)
    const int run = t.rec.heldRun;
    // [eng-1] the folders it emptied go first, then the record says it ended: a stop between the two left an empty
    // folder of the old name that no start removed (the record no longer named it)
    const QString save = t.haveStatus && !t.st.save_path.empty() ? QString::fromStdString(t.st.save_path) : t.rec.savePath;
    pruneEmptyDirs(save, r->oldPaths + r->newPaths + t.rec.namesFrom.values());   // a folder made for a file that did not move goes too
    durable::syncDir(save);
    if (!r->cut) {
        t.rec.namesTo.clear();
        t.rec.namesFrom.clear();
        t.rec.heldRun = 0;
        t.rec.afterRename = 0;   // done below (r->after)
    }
    for (int i : t.rec.origins.keys())   // [frag-611] OctoMX renamed them: their change times again
        lookOrigin(t, i, Look::Ours);
    t.notesDirty = false;
    writeRecordSynced(m_dataDir, t.id, t.rec);
    if (!r->cut)
        crashAtEndSeam();
    if (t.inSession) {
        t.resumeDirty = true;   // libtorrent's own copy of the names, in the resume data
        requestResume(t, true);
        if (r->heldPause && !r->cut) {   // it runs again as before (or as the user asked meanwhile: run 3 = paused)
            if (run == 2) {
                t.h.set_flags(lt::torrent_flags::auto_managed);
                t.h.resume();
            } else if (run == 1) {
                t.h.resume();
            }
        }
        t.sharingChecked = false;
        checkSharing(t);
        flushHeld(t);   // pieces of other networks that waited
    }
    const bool ok = !r->undoing && !r->cut;
    QString text = r->error;
    if (!r->stuck.isEmpty())
        text += QStringLiteral(" (%1 could not be renamed back: %2)").arg(r->stuck.size()).arg(r->stuck.join(QStringLiteral("; ")));
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << (ok ? "renamed:" : "rename undone:") << userText(torrentName(t))
                           << userValuesIn(text, r->logValues);
    // also the rest of a rename a stop cut (quiet): the engine takes the names from torrentRenamed
    const TorrentSnapshot snap = makeSnapshot(t);
    post([sink = m_sink, id = t.id, ok, text, snap] { sink->wRenamed(id, ok, text, snap); });
    // what was asked for while it ran (a removal last of all may end this torrent); a cut one keeps it in the
    // record for the next start instead
    if (!r->cut)
        for (const auto &op : r->after)
            op();
}

void Worker::followSeed(const QString &id, const QString &to)
{
    const QString leaf = QFileInfo(to).fileName();
    auto apply = [&](Record &rec) {
        rec.seededPath = to;
        rec.names.insert(0, leaf);
        writeRecordSynced(m_dataDir, id, rec);
    };
    Torrent *t = find(id);
    if (!t) {
        for (Record &rec : m_libQueue)   // [iss-9] a library seed that is not in the session yet
            if (rec.id == id)
                apply(rec);
        return;
    }
    if (t->ti && t->ti->is_valid() && cleanRel(QString::fromStdString(t->ti->layout().file_path(lt::file_index_t(0)))) == leaf)
        t->rec.names.remove(0);
    else
        t->rec.names.insert(0, leaf);
    t->rec.seededPath = to;
    writeRecordSynced(m_dataDir, id, t->rec);
    // the file is under its new name already: libtorrent only takes the name (its file handle is let go first)
    if (t->inSession && t->ti)
        t->h.rename_file(lt::file_index_t(0), leaf.toStdString());
    else if (t->later)
        t->later->renamed_files[lt::file_index_t(0)] = leaf.toStdString();
    t->resumeDirty = true;
    qCInfo(lcBt) << "library seed" << id.left(8) << "follows its file to" << userText(to);
    const TorrentSnapshot snap = makeSnapshot(*t);
    post([sink = m_sink, snap] { sink->wSnapshots({snap}); });
}


// ------------------------------------------------------------------------------- the other torrents' files
// The files (and with `folders` the folders they are in) the other torrents of this session use, also before
// they are on the disk: their files under their names, libtorrent's part file, the name of one without metadata
QSet<QString> Worker::otherTorrentFiles(const Torrent *self, bool cs, QSet<QString> *folders) const
{
    auto key = [cs](const QString &abs) { return names::sameNameKey(QDir::cleanPath(QDir::fromNativeSeparators(abs)), cs); };
    QSet<QString> files;
    for (const auto &kv : m_t) {
        const Torrent &o = kv.second;
        if (&o == self || o.removing)
            continue;
        const QString oSave = o.haveStatus && !o.st.save_path.empty() && !o.naming ? QString::fromStdString(o.st.save_path) : o.rec.savePath;
        files.insert(key(QDir(oSave).filePath(QStringLiteral(".") + o.id + QStringLiteral(".parts"))));
        if (!o.rec.seededPath.isEmpty())
            files.insert(key(o.rec.seededPath));
        if (!o.ti || !o.ti->is_valid()) {
            files.insert(key(QDir(oSave).filePath(o.rec.name)));
            continue;
        }
        const lt::file_storage &ofs = o.ti->layout();
        const QString top = QDir::cleanPath(oSave);
        for (int k = 0; k < ofs.num_files(); ++k) {
            if (ofs.pad_file_at(lt::file_index_t(k)))
                continue;
            QString p = QDir::cleanPath(QDir(oSave).filePath(cleanRel(filePathOf(ofs, o.rec.names, k))));
            files.insert(key(p));
            if (folders)
                while (p.startsWith(top + QLatin1Char('/'))) {
                    folders->insert(key(p));
                    p = QFileInfo(p).absolutePath();
                }
        }
    }
    return files;
}

// ------------------------------------------------------------------------------- names decided before a byte
// A torrent whose names are not decided (Record::namesDecided: a magnet link, or a record of a stop before the
// decision) is added so that every file has priority 0 in libtorrent: nothing of it can be written. At its
// metadata the facade decides the names (BtPlugin::freeNames) and decideNames() puts them in effect, then the
// files get the priorities wanted (Record::wantFiles, Select Files, streaming, ...)
void Worker::holdForNames(Torrent &t, lt::add_torrent_params &atp)
{
    atp.file_priorities.clear();
    atp.flags |= lt::torrent_flags::default_dont_download;
    if (!t.inNamesWait) {   // the seeds it loses at its metadata come back at once (NamesWait)
        t.waitIh = atp.ti ? atp.ti->info_hashes() : atp.info_hashes;
        m_namesWait->add(t.waitIh);
        t.inNamesWait = true;
        t.namesWaitSeq = ++m_namesWaitSeq;   // [frag-611] see namesWaitEnds
    }
    qCInfo(lcBt) << "torrent" << t.id.left(8) << "downloads nothing until the names of its files are decided";
}

void Worker::leaveNamesWait(Torrent &t)
{
    if (std::exchange(t.leaveWaitAtDownloading, false))
        applyStreamPeers();   // [frag-611] finished torrents may dial again
    if (!std::exchange(t.inNamesWait, false))
        return;
    m_namesWait->remove(t.waitIh);
}

// [frag-611] The names are in effect, and libtorrent applies the priorities with a job of its disk thread: until then the
// torrent is finished for it and tells its peers it is upload-only. A source closes such a connection (libtorrent's
// close_redundant_connections, the default: "uninteresting upload-only peer", or "upload-only" from a seed), and a
// finished torrent dials a source that is no seed again and again; a connection ended outside NamesWait is dialled again
// only after min_reconnect_time (60 s, longer after each). So the torrent stays in NamesWait until libtorrent reports it
// downloading and 5 s more (a close already on its way). Without that report it is looked at after 30 s (it may have
// nothing to download), and then every 5 s while libtorrent has not taken the priorities, 5 minutes at most and not
// with an error: [late-612] it left after 30 s whatever libtorrent had, and a disk job later than that (a loaded
// computer) let it dial its source while still finished, the source closed the connection as upload-only, and the
// download began 60 s after the priorities came
void Worker::namesWaitEnds(Torrent &t, bool downloading, qint64 lookUntil)
{
    constexpr int kAfterDownloadingMs = 5000;
    constexpr int kLongestMs = 30000;
    constexpr qint64 kLookMs = 5 * 60 * 1000;
    if (!t.inNamesWait)
        return;
    if (!downloading)
        t.leaveWaitAtDownloading = true;
    const bool again = lookUntil > 0;
    if (!again)
        lookUntil = m_clock.elapsed() + kLookMs;
    QTimer::singleShot(downloading || again ? kAfterDownloadingMs : kLongestMs, this,
                       [this, id = t.id, seq = t.namesWaitSeq, downloading, lookUntil] {
        Torrent *x = find(id);
        if (!x || x->removing || x->namesHeld || !x->inNamesWait || x->namesWaitSeq != seq)
            return;
        if (!downloading && x->leaveWaitAtDownloading && x->inSession && x->h.is_valid()) {   // [late-612]
            const lt::torrent_status st = x->h.status({});
            if (!st.errc && wishInFlight(*x) && m_clock.elapsed() < lookUntil) {   // still finished for libtorrent
                namesWaitEnds(*x, false, lookUntil);
                return;
            }
            if (!st.errc && !st.is_finished) {   // it downloads: as at the report (a close may be on its way)
                x->leaveWaitAtDownloading = false;
                namesWaitEnds(*x, true);
                applyStreamPeers();
                return;
            }
        }
        leaveNamesWait(*x);
    });
}

void Worker::removeStage(Torrent &t)
{
    if (t.stage.isEmpty())
        return;
    QDir().rmdir(t.stage);   // only an empty folder goes: nothing of it is ever written there
    t.stage.clear();
}

std::vector<lt::download_priority_t> Worker::wantedPriorities(const Torrent &t) const
{
    std::vector<lt::download_priority_t> v;
    if (!t.ti || !t.ti->is_valid())
        return v;
    const lt::file_storage &fs = t.ti->layout();
    // [bundle-1] a wish given while it was held (Select Files, "nothing yet" of a fallback to a part file) is the one
    // it gets: every file wanted for a moment would make libtorrent create each file (Linux: hollow, full size;
    // Windows: empty), and they would stay after the wish took the unwanted ones back
    const QList<int> &want = !t.pendingWanted.isEmpty() ? t.pendingWanted : t.rec.wantFiles;
    v.assign(std::size_t(fs.num_files()), want.isEmpty() ? lt::default_priority : lt::dont_download);
    for (int i : want)
        if (i >= 0 && i < fs.num_files())
            v[std::size_t(i)] = lt::default_priority;
    for (int i = 0; i < fs.num_files(); ++i)
        if (fs.pad_file_at(lt::file_index_t(i)))
            v[std::size_t(i)] = lt::dont_download;
    return v;
}

// At the start: a torrent whose names were not decided is held again (nothing of it was written); one that was
// decided but whose resume data is from before its metadata gets the files it was to fetch; the empty folder of a
// decideNames() that a stop cut goes (libtorrent's part file, if it was taken there, comes back)
void Worker::restoreNamesState(Torrent &t, lt::add_torrent_params &atp)
{
    // Pause or Resume while no resume data of it could be written: the user's wish, whatever the resume data says
    if (t.rec.namesRun == 3)
        atp.flags = (atp.flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed;
    else if (t.rec.namesRun == 2)
        atp.flags = (atp.flags & ~lt::torrent_flags::paused) | lt::torrent_flags::auto_managed;
    const QString save = QString::fromStdString(atp.save_path.empty() ? t.rec.savePath.toStdString() : atp.save_path);
    const QString stage = QDir(save).filePath(QStringLiteral(".%1.names").arg(t.id));
    if (QFileInfo(stage).isDir()) {
        const QString part = QStringLiteral(".%1.parts").arg(t.id);
        if (QFileInfo::exists(QDir(stage).filePath(part)) && !QFileInfo::exists(QDir(save).filePath(part)))
            QFile::rename(QDir(stage).filePath(part), QDir(save).filePath(part));
        QDir().rmdir(stage);
    }
    if (!t.rec.namesDecided) {
        holdForNames(t, atp);
        return;
    }
    if (!atp.file_priorities.empty() || t.rec.wantFiles.isEmpty())
        return;
    int n = atp.ti && atp.ti->is_valid() ? atp.ti->num_files() : 0;
    if (n == 0)
        for (int i : std::as_const(t.rec.wantFiles))
            n = qMax(n, i + 1);
    atp.file_priorities.assign(std::size_t(n), lt::dont_download);
    for (int i : std::as_const(t.rec.wantFiles))
        if (i >= 0 && i < n && !(atp.ti && atp.ti->is_valid() && atp.ti->layout().pad_file_at(lt::file_index_t(i))))
            atp.file_priorities[std::size_t(i)] = lt::default_priority;
    atp.flags |= lt::torrent_flags::default_dont_download;
}

bool Worker::deferNames(Torrent *t, std::function<void()> op)
{
    if (!t || !t->namesHeld || t->removing)
        return false;
    t->pendingOps.push_back(std::move(op));
    return true;
}

void Worker::decideNames(const QString &id, const QMap<int, QString> &freeNames, const QString &text)
{
    Torrent *t = find(id);
    if (!t || t->removing || !t->namesHeld || t->naming || !t->ti || !t->ti->is_valid())
        return;   // gone, or added again meanwhile (that one asks again at its metadata)
    const lt::file_storage &fs = t->ti->layout();
    QMap<int, QString> changes;
    for (auto it = freeNames.cbegin(); it != freeNames.cend(); ++it) {
        if (it.key() < 0 || it.key() >= fs.num_files() || fs.pad_file_at(lt::file_index_t(it.key())))
            continue;
        const QString to = cleanRel(it.value());
        if (to.isEmpty() || to == cleanRel(filePathOf(fs, t->rec.names, it.key())))
            continue;
        changes.insert(it.key(), to);
        if (to == cleanRel(QString::fromStdString(fs.file_path(lt::file_index_t(it.key())))))
            t->rec.names.remove(it.key());
        else
            t->rec.names.insert(it.key(), to);
    }
    t->rec.namesDecided = true;
    // on the disk before libtorrent takes them: a stop now finds the names in the record (applyNames: a confirmed
    // name is where the file is) and nothing of the torrent was written under another one
    writeRecordSynced(m_dataDir, t->id, t->rec);
    QStringList values;
    for (const QString &p : std::as_const(changes))
        values << QDir::toNativeSeparators(p) << QFileInfo(p).fileName();
    qCInfo(lcBt).noquote() << "torrent" << id.left(8) << "names decided," << changes.size() << "files get free names"
                           << userValuesIn(text, values);
    if (changes.isEmpty()) {
        namesApplied(*t);
        return;
    }
    // libtorrent's rename_file moves a file that is under the old name (another torrent's, a download's): the save
    // path goes to an empty folder first (reset_save_path_unchecked: nothing on the disk moves), the files get
    // their names there (only the mapping changes) and the save path comes back; libtorrent's disk jobs of the
    // torrent run in this order, and nothing is written meanwhile (every file has priority 0)
    t->namingText = text;
    t->namingChanges = changes;
    startNaming(*t);
}

// The first step: libtorrent's save path to the empty folder (it makes it). A file or a folder with something in it
// under that name is not used (a file there would take a rename)
void Worker::startNaming(Torrent &t)
{
    const QString save = !t.rec.savePath.isEmpty() ? t.rec.savePath : QString::fromStdString(t.st.save_path);
    t.stage = QDir(save).filePath(QStringLiteral(".%1.names").arg(t.id));
    t.naming = 1;
    const QFileInfo fi(t.stage);
    if (fi.exists() && !(fi.isDir() && QDir(t.stage).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))) {
        const QString name = fi.fileName();
        t.stage.clear();   // not ours: never removed
        namingStep(t, false, QStringLiteral("\"%1\" is in the way").arg(name));
        return;
    }
    t.h.move_storage(QDir::toNativeSeparators(t.stage).toStdString(), lt::move_flags_t::reset_save_path_unchecked);
}

// A failed step, tried again: at once (Resume), or by the timer of namingStep() while the tries last
void Worker::retryNames(const QString &id, bool now)
{
    Torrent *t = find(id);
    if (!t || t->removing || !t->inSession || t->naming != -1 || !t->namesHeld)
        return;
    qCInfo(lcBt) << "torrent" << id.left(8) << "the names step is tried again" << (now ? "(Resume)" : "(timer)");
    startNaming(*t);
}

// The steps of decideNames(): the save path is in the empty folder (1: the names change, the path goes back) or back
// (2: done); ok = false: a step failed, the torrent stays held and the steps run again (retryNames(): after 10 s,
// 30 s, 90 s and 270 s, at Resume, at the next start: the names are in the record); the row says why it waits
void Worker::namingStep(Torrent &t, bool ok, const QString &why)
{
    // the test seam of tst_engine_names: MX_TEST_NAMES_STEP=wait:<ms> holds the step for that long once its folder is
    // made; fail2: the first way back of each torrent counts as failed (the folder is there then)
    const QString seam = Q_LIKELY(!qEnvironmentVariableIsSet("MX_TEST_NAMES_STEP")) ? QString() : qEnvironmentVariable("MX_TEST_NAMES_STEP");
    if (ok && t.naming == 1 && seam.startsWith(QLatin1String("wait:")) && !(t.namingSeam & 1)) {
        t.namingSeam |= 1;
        QTimer::singleShot(seam.mid(5).toInt(), this, [this, id = t.id] {
            if (Torrent *x = find(id); x && !x->removing && x->naming == 1)
                namingStep(*x, true, QString());
        });
        return;
    }
    if (ok && t.naming == 2 && seam == QLatin1String("fail2") && !(t.namingSeam & 2)) {
        t.namingSeam |= 2;
        namingStep(t, false, QStringLiteral("the test seam"));
        return;
    }
    if (ok && t.naming == 1) {
        const std::vector<lt::download_priority_t> want = wantedPriorities(t);   // [mine-612]
        for (auto it = t.namingChanges.cbegin(); it != t.namingChanges.cend(); ++it) {
            t.h.rename_file(lt::file_index_t(it.key()), QDir::toNativeSeparators(it.value()).toStdString());
            if (std::size_t(it.key()) < want.size() && want[std::size_t(it.key())] == lt::dont_download)
                t.partsCheck = true;
        }
        t.naming = 2;
        t.h.move_storage(QDir::toNativeSeparators(t.rec.savePath).toStdString(), lt::move_flags_t::reset_save_path_unchecked);
        return;
    }
    QString reason = why;
    if (t.naming == 3) {   // a file did not take its name (onFileRenamed): libtorrent would write under the old one
        ok = false;
        reason = t.namingText;
    }
    if (!ok) {
        static const int pauses[] = {10, 30, 90, 270};   // seconds
        const int tries = int(sizeof(pauses) / sizeof(pauses[0]));
        const int next = t.namingTries < tries ? pauses[t.namingTries] : 0;
        qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "cannot give its files the decided names now:" << userPathsIn(reason)
                                  << "- it downloads nothing until they are, tried again in" << next << "s (0: at Resume or the next start)";
        t.naming = -1;
        removeStage(t);
        const QString save = QDir::toNativeSeparators(!t.rec.savePath.isEmpty() ? t.rec.savePath : QString::fromStdString(t.st.save_path));
        t.namingError = MX_TR("Cannot prepare the names in %1: %2").arg(outsideText(save), maybeProgramText(reason));
        post([sink = m_sink, id = t.id, msg = t.namingError] { sink->wTorrentError(id, msg); });
        if (next > 0) {
            ++t.namingTries;
            QTimer::singleShot(next * 1000, this, [this, id = t.id] { retryNames(id, false); });
        }
        return;
    }
    namesApplied(t);
}

void Worker::recountPeers()
{
    // max_failcount set to another value and back: every torrent's list of peers counts its candidates again, nothing
    // else changes. Both are applied in this order on libtorrent's thread
    const int fails = m_ses->get_settings().get_int(lt::settings_pack::max_failcount);
    lt::settings_pack p;
    p.set_int(lt::settings_pack::max_failcount, fails + 1);
    m_ses->apply_settings(p);
    p.set_int(lt::settings_pack::max_failcount, fails);
    m_ses->apply_settings(p);
}

void Worker::namesApplied(Torrent &t)
{
    t.naming = 0;
    t.namingTries = 0;
    t.namingChanges.clear();
    removeStage(t);
    // [mine-612] a file it does not want has a free name now (one of the user's was at its old name): libtorrent checks
    // the torrent again before it gets a priority, and so keeps what it writes of that file (the pieces it shares with
    // wanted files) in its part file; without that it made the file under the new name, as long as the torrent (Linux:
    // hollow; Windows: up to the last piece written), beside the user's. Nothing of the torrent was written yet: the
    // check reads only what is under its names (files the user said to use). A check of libtorrent's that still runs
    // decided under the old names and libtorrent does not start another meanwhile (torrent::force_recheck: a check
    // that runs, not paused, or one that reads its resume data): the names take effect when it has ended (the
    // state_changed_alert). A paused one waiting in its check takes the new check at once.
    // Not Worker::recheck(): that is the user's Verify File (counted for the engine, checksAsked, and a paused torrent
    // is run for it). libtorrent's force_recheck ends the torrent's connections (NamesWait brings its seeds back) and
    // puts it last in libtorrent's queue: its place is given back. The order holds: the check is asked in this turn of
    // the worker, before the priorities below; libtorrent takes both in that order on its thread, the torrent is in its
    // check from then on and fetches nothing until the check (initialize, under the new names) has ended. A check
    // asked after a piece came would be too late: the piece is in the file under the new name then (tst_engine_exist
    // untickedMineMagnet: a check 1 s after the priorities made the "(2)" file)
    t.partsWait = false;
    if (t.partsCheck && t.inSession && t.h.is_valid()) {
        const lt::torrent_status st = t.h.status({});
        const bool checkRuns = st.state == lt::torrent_status::checking_resume_data
                               || (st.state == lt::torrent_status::checking_files && !(st.flags & lt::torrent_flags::paused) && !st.errc);
        if (checkRuns) {
            t.partsWait = true;
            qCInfo(lcBt) << "torrent" << t.id.left(8) << "a file it does not want got a free name: its check that runs ends first";
            return;
        }
        t.partsCheck = false;
        const lt::queue_position_t place = st.queue_position;
        t.h.force_recheck();
        if (place >= lt::queue_position_t{0})
            t.h.queue_position_set(place);
        qCInfo(lcBt) << "torrent" << t.id.left(8) << "a file it does not want got a free name: checked again, its part file keeps"
                     << "what it shares with wanted files";
    }
    namesWaitEnds(t, false);   // [frag-611] not before libtorrent has the priorities
    if (!t.namingError.isEmpty()) {   // it waited after a failed step: the row's error goes
        t.namingError.clear();
        post([sink = m_sink, id = t.id] { sink->wTorrentError(id, QString()); });
    }
    const QString text = std::exchange(t.namingText, QString());
    t.namesHeld = false;
    const std::vector<lt::download_priority_t> want = wantedPriorities(t);
    if (t.ti && t.ti->is_valid() && t.rec.seededPath.isEmpty() && !t.streamOn) {   // [frag-611] before libtorrent can write
        const std::string now = t.h.status(lt::torrent_handle::query_save_path).save_path;
        const std::string save = now.empty() ? t.rec.savePath.toStdString() : now;
        if (noteAbsent(t, t.ti->layout(), want, save))
            persistRecord(t);
    }
    // [frag-611] test seam of tst_engine_names: MX_TEST_NAMES_LATE=<ms> gives libtorrent the priorities that long later (a
    // disk job of libtorrent's that waits: the torrent is still finished for it meanwhile)
    if (const int late = Q_LIKELY(!qEnvironmentVariableIsSet("MX_TEST_NAMES_LATE")) ? 0 : qEnvironmentVariableIntValue("MX_TEST_NAMES_LATE"); late > 0) {
        qCInfo(lcBt) << "MX_TEST_NAMES_LATE: torrent" << t.id.left(8) << "gets its priorities in" << late << "ms";
        QTimer::singleShot(late, this, [this, id = t.id, want] {
            if (Torrent *x = find(id); x && !x->removing && x->inSession)
                x->h.prioritize_files(want);
        });
    } else {
        t.h.prioritize_files(want);
    }
    t.prioGiven = true;
    metadataPriorities(t, &want);   // libtorrent's own list has them only after a disk job
    // libtorrent took it for finished (nothing was wanted) and let its seeds go: they may be connected at once
    // (NamesWait), but its list of peers counted them as no candidates while it was finished and counts again only
    // when something changes in it. The wake below adds an address that makes it count, in the open session only
    // (the I2P session takes no such address): the count is asked for when libtorrent takes it out of finished
    // (state_changed_alert, after the disk job of the priorities)
    t.recountAfterNames = true;
    wakeTorrent(t);
    const QString id = t.id;
    {
        auto ops = std::move(t.pendingOps);
        t.pendingOps.clear();
        for (auto &op : ops)
            op();
    }
    Torrent *x = find(id);
    if (!x || x->removing)
        return;
    const TorrentSnapshot snap = makeSnapshot(*x);
    post([sink = m_sink, id, snap, text] { sink->wNamesDecided(id, snap, text); });
    requestResume(*x);
    applyStreamPeers();   // [str-1] the idle connections to seeds, as before when none waits any more
}

// ------------------------------------------------------------------------------------------------ facade
BtPlugin *BtPlugin::openSide() const
{
    auto *open = m_isHidden ? qobject_cast<BtPlugin *>(parent()) : nullptr;
    return open ? open : const_cast<BtPlugin *>(this);
}

void BtPlugin::setKnownFiles(KnownFiles knownFiles)
{
    openSide()->m_knownFiles = std::move(knownFiles);
}

// [ask-612] see TorrentBackend::setNamesGate
void BtPlugin::setNamesGate(NamesGate gate)
{
    openSide()->m_namesGate = std::move(gate);
}

int BtPlugin::gateAnswer(const QString &id, const QString &fromUrl) const
{
    const BtPlugin *open = openSide();
    return open->m_namesGate ? open->m_namesGate(id, fromUrl) : -1;   // no engine: nobody can tell
}

void BtPlugin::gateNoted()
{
    if (!m_orphanTimer.isActive())
        m_orphanTimer.start();
}

// [ask-612] A torrent whose names wait (m_namesGated, the session asked) while the gate answers 0 for kOrphanMs: no
// download holds it any more (its row went, or it never held it: a stop at the wrong moment, a record of a row that is
// gone). Nobody can be asked: its folder is looked at off the main thread, and a file or folder of its names that is
// there gets a free name beside it ("name (2).ext"); nothing of the user's is written into. The other torrents' and rows'
// files get free names on top, as at any decision (decideGiven)
void BtPlugin::checkOrphans()
{
    constexpr qint64 kOrphanMs = 10000;
    if (m_namesGated.isEmpty()) {
        m_orphanTimer.stop();
        m_orphanSince.clear();
        return;
    }
    const qint64 now = m_clock.elapsed();
    QStringList due;
    for (auto it = m_namesGated.cbegin(); it != m_namesGated.cend(); ++it) {
        const QString &id = it.key();
        const auto s = m_snap.constFind(id);
        if (!it.value() || s == m_snap.cend() || !s->hasMetadata || m_orphanLooking.contains(id) || gateAnswer(id) != 0) {
            m_orphanSince.remove(id);
            continue;
        }
        const qint64 since = m_orphanSince.value(id, -1);
        if (since < 0)
            m_orphanSince.insert(id, now);
        else if (now - since >= kOrphanMs)
            due << id;
    }
    for (const QString &id : std::as_const(due)) {
        m_orphanSince.remove(id);
        const TorrentSnapshot s = m_snap.value(id);
        QList<QPair<int, QString>> files;
        for (int i = 0; i < s.files.size(); ++i) {
            const QString p = cleanRel(QDir::fromNativeSeparators(s.files.at(i).path));
            if (!p.startsWith(QLatin1String(".pad/")) && !p.contains(QLatin1String("/.pad/")))
                files << qMakePair(i, p);
        }
        const QString save = QDir::cleanPath(QDir::fromNativeSeparators(s.savePath));
        if (files.isEmpty() || save.isEmpty())
            continue;
        qCInfo(lcBt) << "torrent" << id.left(8) << "waits for its names, and no download holds them: they are decided here";
        m_orphanLooking.insert(id);
        QPointer<BtPlugin> self(this);
        QThreadPool::globalInstance()->start([self, id, files, save] {
            QMap<int, QString> names;
            int in = 0;
            for (const auto &f : files) {
                const QFileInfo fi(save + QLatin1Char('/') + f.second);
                if (!fi.exists() && !fi.isSymLink())
                    continue;
                ++in;
                const QString dirRel = f.second.contains(QLatin1Char('/')) ? f.second.section(QLatin1Char('/'), 0, -2) : QString();
                const QString dir = dirRel.isEmpty() ? save : save + QLatin1Char('/') + dirRel;
                const QString leaf = f.second.section(QLatin1Char('/'), -1);
                const QString free = names::freeName(dir, leaf);
                if (free != leaf)
                    names.insert(f.first, dirRel.isEmpty() ? free : dirRel + QLatin1Char('/') + free);
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, id, names, in] {
                if (!self)
                    return;
                self->m_orphanLooking.remove(id);
                if (!self->m_namesGated.value(id) || self->gateAnswer(id) != 0)
                    return;   // held again meanwhile (its row came back), or gone
                qCInfo(lcBt) << "torrent" << id.left(8) << in << "file(s) of its names are in its folder:" << names.size()
                             << "get free names beside them";
                self->decideNames(id, names);
            });
        });
    }
}

// [mine-612] see TorrentBackend::torrentIdOfFile: as addTorrent reads a .torrent (libtorrent's limits), the id as it
// gives it
QString BtPlugin::torrentIdOfFile(const QString &path, QString *v1) const
{
    if (v1) v1->clear();
    QFile f(path);
    const lt::load_torrent_limits limits;
    if (!f.open(QIODevice::ReadOnly) || f.size() <= 0 || f.size() > limits.max_buffer_size)
        return QString();
    const QByteArray bytes = f.readAll();
    lt::error_code ec;
    const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(bytes.constData(), bytes.size()), ec, limits);
    if (ec || !atp.ti || !atp.ti->is_valid())
        return QString();
    const lt::info_hash_t ih = atp.ti->info_hashes();
    if (v1 && ih.has_v1() && ih.has_v2()) *v1 = toHex(ih.v1);
    return hexId(ih);
}

bool BtPlugin::namesWait(const QString &id) const
{
    if (const BtPlugin *h = hiddenSide(id))
        return h->m_namesGated.contains(id);
    return m_namesGated.contains(id);
}

bool BtPlugin::decideNames(const QString &id, const QMap<int, QString> &names)
{
    if (BtPlugin *h = hiddenSide(id))
        return h->decideNames(id, names);
    const auto it = m_namesGated.constFind(id);
    if (it == m_namesGated.cend())
        return false;
    const bool asked = it.value();
    m_namesGated.remove(id);
    const auto s = m_snap.constFind(id);
    if (!asked || s == m_snap.cend() || !s->hasMetadata) {   // the session asks later (wTorrentMetadata): these are used then
        m_namesGiven.insert(id, names);
        return true;
    }
    decideGiven(id, names);
    return true;
}

// The names of a held torrent now: the engine's, and on top the free names of the files of other rows and torrents
// (freeNames, as at any decision); the worker puts them in effect (Worker::decideNames) before a byte is written
void BtPlugin::decideGiven(const QString &id, const QMap<int, QString> &given)
{
    auto s = m_snap.find(id);
    if (s == m_snap.end() || !s->hasMetadata)
        return;
    QMap<int, QPair<QString, qint64>> files;
    for (int i = 0; i < s->files.size(); ++i) {
        const QString p = cleanRel(QDir::fromNativeSeparators(s->files.at(i).path));
        if (p.startsWith(QLatin1String(".pad/")) || p.contains(QLatin1String("/.pad/")))
            continue;
        files.insert(i, qMakePair(given.contains(i) ? cleanRel(given.value(i)) : p, s->files.at(i).size));
    }
    QStringList told;
    QMap<int, QString> all;
    for (auto it = given.cbegin(); it != given.cend(); ++it)
        if (files.contains(it.key()))
            all.insert(it.key(), cleanRel(it.value()));
    const QMap<int, QString> free = freeNames(id, s->savePath, files, &told);
    for (auto it = free.cbegin(); it != free.cend(); ++it)
        all.insert(it.key(), it.value());
    const QString text = namesNotice(told);
    if (!all.isEmpty()) {
        m_namesOverlay.insert(id, all);
        overlayNames(*s);
    }
    qCInfo(lcBt) << "torrent" << id.left(8) << "names decided by the engine:" << given.size() << "given," << free.size() << "free names";
    Worker *w = m_worker;
    toWorker([w, id, all, text] { w->decideNames(id, all, text); });
    noteChanged(id);
}

// [iss-12] see TorrentBackend::setKnownFiles. The other torrents are those of both sessions as the facade has them
// (their names decided, a torrent added a moment ago included); one without metadata is named when its metadata
// comes, and sees this one then
QMap<int, QString> BtPlugin::freeNames(const QString &id, const QString &save, const QMap<int, QPair<QString, qint64>> &files,
                                       QStringList *told) const
{
    QMap<int, QString> out;
    if (save.isEmpty() || files.isEmpty())
        return out;
    const BtPlugin *open = openSide();
    const QString root = QDir::cleanPath(QDir::fromNativeSeparators(save));
    const bool cs = names::caseSensitiveAt(root);
    auto key = [cs](const QString &abs) { return names::sameNameKey(QDir::cleanPath(QDir::fromNativeSeparators(abs)), cs); };
    struct Other {
        qint64 size = 0;
        bool complete = false;
        QString id;   // the (first) torrent that has it
    };
    QHash<QString, Other> others;
    for (const BtPlugin *side : {open, static_cast<const BtPlugin *>(open->m_hidden)}) {
        if (!side)
            continue;
        for (auto it = side->m_snap.cbegin(); it != side->m_snap.cend(); ++it) {
            const TorrentSnapshot &s = it.value();
            if (it.key() == id || !s.hasMetadata || s.savePath.isEmpty())
                continue;
            for (const TorrentFile &f : s.files) {
                const QString p = cleanRel(QDir::fromNativeSeparators(f.path));
                if (p.startsWith(QLatin1String(".pad/")) || p.contains(QLatin1String("/.pad/")))
                    continue;   // never written
                const Other o{f.size, f.done >= f.size, it.key()};
                const QString k = key(QDir(s.savePath).filePath(p));
                auto at = others.find(k);
                if (at == others.end())
                    others.insert(k, o);
                else if (!o.complete || o.size != at->size)
                    at->complete = false;   // two of them there already: complete only if both are
            }
        }
    }
    QSet<QString> mine;   // this torrent's files under the names they have now, then the free ones
    QStringList paths;
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        paths << root + QLatin1Char('/') + it.value().first;
        mine.insert(key(paths.last()));
    }
    const QList<qint64> known = open->m_knownFiles ? open->m_knownFiles(id, paths) : QList<qint64>();
    auto knownAt = [&](const QString &path) { return open->m_knownFiles ? open->m_knownFiles(id, {path}).value(0, -1) : qint64(-1); };
    int n = -1;
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        ++n;
        const QString rel = it.value().first;
        const qint64 size = it.value().second;
        const QString k = key(paths.at(n));
        bool give = false;
        QString sharedWith;   // the same name and size: taken as its data (checked, rewritten where it differs)
        if (const auto o = others.constFind(k); o != others.cend()) {
            give = !(o->complete && o->size == size);   // another torrent's, unless both have the same complete file
            if (!give)
                sharedWith = QStringLiteral("torrent ") + o->id.left(8);
        } else {
            give = known.value(n, -1) != -1 && known.value(n, -1) != size;   // another row's or the library's, of another size
            if (known.value(n, -1) == size)
                sharedWith = QStringLiteral("a download or a library file");
        }
        if (!sharedWith.isEmpty())
            qCInfo(lcBt).noquote() << "torrent" << id.left(8) << "takes" << userText(QDir::toNativeSeparators(paths.at(n)))
                                   << "as its data (checked, rewritten where it differs): the same name and size as a file of"
                                   << sharedWith;
        if (!give)
            continue;
        const QString dirRel = rel.contains(QLatin1Char('/')) ? rel.section(QLatin1Char('/'), 0, -2) : QString();
        const QString dir = dirRel.isEmpty() ? root : root + QLatin1Char('/') + dirRel;
        const QString leaf = rel.section(QLatin1Char('/'), -1);
        QStringList taken{leaf};
        QString cand;
        for (int tries = 0; tries < 500 && cand.isEmpty(); ++tries) {
            const QString c = names::freeName(dir, leaf, taken);   // not on the disk
            if (c == leaf)
                break;   // none left: as in 5.15
            const QString cp = dir + QLatin1Char('/') + c;
            if (others.contains(key(cp)) || mine.contains(key(cp)) || knownAt(cp) != -1)
                taken << c;
            else
                cand = c;
        }
        if (cand.isEmpty())
            continue;
        out.insert(it.key(), dirRel.isEmpty() ? cand : dirRel + QLatin1Char('/') + cand);
        mine.insert(key(dir + QLatin1Char('/') + cand));
        if (told)
            *told << QStringLiteral("\"%1\" as \"%2\"").arg(leaf, cand);
    }
    return out;
}

// [iss-12] names (index -> path in the torrent) shown in a snapshot as the worker will show them
void namesOnSnapshot(TorrentSnapshot &s, const QMap<int, QString> &names)
{
    if (!s.hasMetadata)
        return;
    for (auto f = names.cbegin(); f != names.cend(); ++f) {
        if (f.key() < 0 || f.key() >= s.files.size())
            continue;
        const QString to = QDir::toNativeSeparators(f.value());
        if (s.files.at(f.key()).path == to)
            continue;
        if (!s.origPaths.contains(f.key()))
            s.origPaths.insert(f.key(), s.files.at(f.key()).path);
        s.files[f.key()].path = to;
        if (s.files.size() == 1) {   // a torrent of one file is shown by its name
            if (s.origName.isEmpty())
                s.origName = s.name;
            s.name = QFileInfo(f.value()).fileName();
        }
    }
}

void BtPlugin::overlayNames(TorrentSnapshot &s) const
{
    const auto it = m_namesOverlay.constFind(s.id);
    if (it != m_namesOverlay.cend())
        namesOnSnapshot(s, *it);
}

void BtPlugin::wNamesDecided(const QString &id, const TorrentSnapshot &snap, const QString &text)
{
    m_namesOverlay.remove(id);
    if (!text.isEmpty()) {   // the engine follows the names and tells them (as after a rename the backend made)
        wRenamed(id, true, text, snap);
        return;
    }
    auto it = m_snap.find(id);
    if (it == m_snap.end() || snap.id != id)
        return;
    *it = snap;
    keepRanOpenly(*it);   // [i2p-2] as every report of the worker
    keepPaused(*it);
    keepNoRowWord(*it);   // [mine-614e]
    showI2pWait(*it);
    noteChanged(id);
}

bool BtPlugin::renameTorrentFiles(const QString &id, const QMap<int, QString> &paths, QString *error)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->renameTorrentFiles(id, paths, error);
    auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (paths.isEmpty())
        return fail(MX_TR("nothing to rename"));
    for (auto it = paths.cbegin(); it != paths.cend(); ++it) {
        const QString p = cleanRel(it.value());
        if (it.key() < 0 || p.isEmpty() || p == QLatin1String("..") || p.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(p))
            return fail(MX_TR("a path outside the torrent's folder"));
    }
    if (!m_snap.contains(id)) {
        // not added yet: the names hold from the moment it is (Download::startTorrent gives them first); kept
        // on the open side, where an add "only over I2P" looks too
        BtPlugin *keep = this;
        if (auto *open = m_isHidden ? qobject_cast<BtPlugin *>(parent()) : nullptr)
            keep = open;
        QMap<int, QString> &n = keep->m_nameEdits[id];
        for (auto it = paths.cbegin(); it != paths.cend(); ++it)
            n.insert(it.key(), cleanRel(it.value()));
        return true;
    }
    const TorrentSnapshot &sn = m_snap[id];
    if (!sn.hasMetadata)
        return fail(MX_TR("its file list is not known yet"));
    if (m_renaming.contains(id) || sn.renaming)
        return fail(MX_TR("a rename of it runs already"));
    for (auto it = paths.cbegin(); it != paths.cend(); ++it)
        if (it.key() >= sn.files.size())
            return fail(MX_TR("no such file in the torrent"));
    m_renaming.insert(id);
    m_snap[id].renaming = true;
    Worker *w = m_worker;
    toWorker([w, id, paths] { w->renameFiles(id, paths, false); });
    if (error)
        error->clear();
    return true;
}

bool BtPlugin::followRenamedFile(const QString &from, const QString &to)
{
    QString id = m_seeds.idOf(from);
    if (id.isEmpty())
        id = m_seeds.idOf(QDir::cleanPath(QFileInfo(from).absoluteFilePath()));
    if (id.isEmpty() || QFileInfo(from).absolutePath() != QFileInfo(to).absolutePath()) {
        // a downloaded torrent's file that a library list had as a duplicate: it follows too
        if (m_libraryDupes.contains(from))
            m_libraryDupes.insert(to, m_libraryDupes.take(from));
        return false;
    }
    m_seeds.forgetId(id);
    m_seeds.note(to, id);
    m_canon.remove(from);
    if (m_snap.contains(id))
        m_snap[id].seededPath = to;
    Worker *w = m_worker;
    toWorker([w, id, to] { w->followSeed(id, to); });
    return true;
}

void BtPlugin::wRenamed(const QString &id, bool ok, const QString &error, const TorrentSnapshot &snap)
{
    m_renaming.remove(id);
    if (m_snap.contains(id) && snap.id == id) {
        // a downloaded torrent's files that a library list had as duplicates follow their new names
        const TorrentSnapshot &before = m_snap[id];
        for (int i = 0; i < before.files.size() && i < snap.files.size(); ++i) {
            const QString from = QDir(before.savePath).filePath(QDir::fromNativeSeparators(before.files.at(i).path));
            const QString to = QDir(snap.savePath).filePath(QDir::fromNativeSeparators(snap.files.at(i).path));
            if (from != to && m_libraryDupes.contains(from))
                m_libraryDupes.insert(to, m_libraryDupes.take(from));
        }
        TorrentSnapshot &s = m_snap[id];
        s = snap;
        keepRanOpenly(s);   // [i2p-2] as every report of the worker
        keepPaused(s);
        keepNoRowWord(s);   // [mine-614e]
        overlayNames(s);
        s.renaming = false;
        showI2pWait(s);
        emit m_events->torrentChanged(id);
    }
    emit m_events->torrentRenamed(id, ok, error);
}

} // namespace bt
} // namespace mx
