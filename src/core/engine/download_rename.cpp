// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] Rename... of a download (issue #43): the name shown and the name on the disk change, what
// identifies the download (its hashes, its sources, a torrent's info-hash and pieces) does not, and
// nothing is read or hashed again.
//
//   * an unfinished download of a part file (eD2k, Kad, Gnutella, Soulseek, HTTP, OctoMX, several of
//     them): its data is in <incomplete>/<id>.part, so only the name it gets when it is finished
//     changes (the record);
//   * a finished file of such a download: the file is renamed in its folder. The order survives a stop
//     at any moment: a marker <incomplete>/<id>.renaming ("from\nto\n", synced) is written first, then
//     the file is renamed and its folder synced, then the record is written; the next start reads the
//     marker and takes whichever of the two names is on the disk (resolveInterruptedRename). The marker
//     is in the profile (<profile>/renames/<id>.renaming), never beside the user's files, and a file is
//     renamed with mx::names::renameNoReplace (never over a file that appears meanwhile);
//   * a torrent (downloading or seeding): the BitTorrent backend renames its files
//     (TorrentBackend::renameTorrentFiles: libtorrent's rename_file, all or nothing, with its own
//     journal), the outcome comes back with TorrentEvents::torrentRenamed. The engine keeps a copy of
//     the names, given to the backend whenever it adds the torrent again.
//
// The networks keep the name they know: name searches and the names published with the hash links use
// networkName() (the name before the first rename); the library shares the file under its new name
// (Library::renamePaths, the hashes follow it).
#include "core/engine/download.h"

#include "core/library.h"
#include "core/log.h"
#include "mx/background.h"
#include "mx/durable_file.h"
#include "mx/file_names.h"
#include "mx/log_text.h"
#include "mx/ui_text.h"

#include <filesystem>
#include <system_error>

#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QTimer>

#include <cstdlib>

namespace mx::engine {

namespace {

QString quoted(const QString &n) { return QStringLiteral("'%1'").arg(n); }

bool padFile(const QString &p)
{
    return p.startsWith(QLatin1String(".pad/")) || p.contains(QLatin1String("/.pad/"));
}

// Rename one file in its folder, never over another one (also one that appears between the check and the
// rename: renameNoReplace is atomic); *error in plain words
bool renameOnDisk(const QString &from, const QString &to, QString *error, names::MoveResult *result)
{
    QString sys;
    const names::MoveResult r = names::renameNoReplace(from, to, &sys);
    *result = r;
    if (r == names::MoveResult::Done)
        return true;
    *error = names::moveResultText(r, sys);
    return false;
}

// [hash-614] how long a rename waits for our own readers to close the files it moves (one block of each: 2 MiB)
constexpr int kReadersWaitMs = 10000;

// [hash-614b] how long a rename may hold its paths at most: a BitTorrent rename whose answer never comes (BitTorrent
// switched off meanwhile) would keep the hashing of everything under them, and with it all of the library's, standing.
// MX_TEST_RENAME_HOLD_MS shortens it in the tests
int holdCeilingMs()
{
    bool ok = false;
    const int t = qEnvironmentVariableIntValue("MX_TEST_RENAME_HOLD_MS", &ok);
    return ok && t > 0 ? t : 60000;
}

const QString kMarkerMagic = QStringLiteral("OctoMX rename marker 1");

// The test seam of tst_engine_rename: MX_TEST_RENAME_CRASH_AFTER=<n> ends the process after n files of a
// rename (a plain file: 0 = after the marker, 1 = after the file, before the record)
void crashPoint(int filesDone)
{
    if (Q_LIKELY(!qEnvironmentVariableIsSet("MX_TEST_RENAME_CRASH_AFTER")))
        return;
    if (qEnvironmentVariableIntValue("MX_TEST_RENAME_CRASH_AFTER") == filesDone) {
        qCWarning(lcEngine) << "MX_TEST_RENAME_CRASH_AFTER: the process ends in the middle of a rename";
        std::_Exit(3);
    }
}

QString slashes(const QString &p) { return QDir::fromNativeSeparators(p); }

// as in download.cpp: the download's data is a torrent's
bool torrentData(bool hasTorrentStore, bool hasPart, const QString &partPath, const QString &torrentId)
{
    return hasTorrentStore || (!hasPart && partPath.isEmpty() && !torrentId.isEmpty());
}

} // namespace

// [hash-614] the hold of a rename on its paths: released when the rename has ended (or the download goes)
struct ReadHold {
    std::shared_ptr<HashGate> gate;
    std::vector<quint64> tokens;
    ~ReadHold()
    {
        for (quint64 t : tokens)
            gate->release(t);
    }
};

// `go` runs at once when none of our readers has a file at or under the paths open (true), else once they have closed
// them (false: the answer of the rename comes with renamed()). They close them at their next block (HashGate::hold);
// after kReadersWaitMs it goes on anyway and the system's answer decides. The hold stays until endReadHold(): no reader
// opens a file there meanwhile, and the library reads on under the new name once it knows it (Library::renamePaths)
bool Download::letReadersGo(const QStringList &paths, std::function<void()> go)
{
    endReadHold();
    Library *lib = m_host->library();
    const std::shared_ptr<HashGate> gate = lib ? lib->hashGate() : nullptr;
    if (!gate)
        return true;
    auto hold = std::make_shared<ReadHold>();
    hold->gate = gate;
    for (const QString &p : paths)
        if (!p.isEmpty())
            hold->tokens.push_back(gate->hold(p));
    m_readHold = hold;
    const auto openNow = [paths] {
        int n = 0;
        for (const QString &p : paths)
            n += p.isEmpty() ? 0 : background::openUnder(p);
        return n;
    };
    if (openNow() == 0)
        return true;
    m_renameWaiting = true;
    qCInfo(lcEngine) << m_rec.id << "the rename waits until the hashing has closed the files under" << userText(paths.value(0));
    auto *timer = new QTimer(this);
    timer->setInterval(20);
    auto since = std::make_shared<QElapsedTimer>();
    since->start();
    connect(timer, &QTimer::timeout, this, [this, timer, since, openNow, go] {
        const int open = openNow();
        if (open > 0 && since->elapsed() < kReadersWaitMs)
            return;
        timer->stop();
        timer->deleteLater();
        m_renameWaiting = false;
        if (open > 0)
            qCInfo(lcEngine) << m_rec.id << open << "files still open after" << since->elapsed() << "ms: renamed anyway";
        else
            qCInfo(lcEngine) << m_rec.id << "the hashing let go after" << since->elapsed() << "ms";
        go();
    });
    timer->start();
    return false;
}

bool Download::isOwnName(const QString &name, const QString &inner) const
{
    if (inner.isEmpty())
        return name == networkName();
    // a file or folder inside a torrent: its own name at that depth (before any rename)
    TorrentBackend *be = m_host->backend();
    const TorrentSnapshot sn = be && !m_torrentId.isEmpty() ? be->snapshot(m_torrentId) : TorrentSnapshot();
    const QString in = QDir::cleanPath(QDir::fromNativeSeparators(inner));
    const int depth = int(in.count(QLatin1Char('/')));
    for (int i = 0; i < sn.files.size(); ++i) {
        const QString now = QDir::fromNativeSeparators(sn.files.at(i).path);
        if (now != in && !now.startsWith(in + QLatin1Char('/')))
            continue;
        const QString own = QDir::fromNativeSeparators(sn.origPaths.value(i, sn.files.at(i).path));
        return own.section(QLatin1Char('/'), depth, depth) == name;
    }
    return false;
}

QString Download::originalName() const
{
    return m_origName.isEmpty() || m_origName == m_rec.name ? QString() : m_origName;
}

QString Download::renameMarkerPath() const
{
    const QString dir = m_host->renameMarkerDir();
    return dir.isEmpty() || m_rec.id.isEmpty() ? QString() : QDir(dir).filePath(m_rec.id + QStringLiteral(".renaming"));
}

bool Download::takenByOther(const QString &absPath) const
{
    return m_host->pathUsedByOther(this, QDir::cleanPath(absPath));
}

QString Download::torrentClash() const
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty() || isFinished())
        return QString();
    const TorrentSnapshot own = be->snapshot(m_torrentId);
    if (!own.hasMetadata || own.files.isEmpty() || own.savePath.isEmpty())
        return QString();
    const bool cs = names::caseSensitiveAt(own.savePath);
    auto key = [cs](const QString &save, const QString &rel) {
        return names::sameNameKey(QDir::cleanPath(QDir(save).filePath(QDir::fromNativeSeparators(rel))), cs);
    };
    QHash<QString, QString> mine;   // key -> path
    for (int i = 0; i < own.files.size(); ++i) {
        if (m_torrent && m_torrent->isPadFile(i))
            continue;
        mine.insert(key(own.savePath, own.files.at(i).path), QDir(own.savePath).filePath(QDir::fromNativeSeparators(own.files.at(i).path)));
    }
    for (const QString &id : be->torrents()) {
        if (id == m_torrentId)
            continue;
        const TorrentSnapshot sn = be->snapshot(id);
        if (sn.savePath.isEmpty())
            continue;
        if (!sn.seededPath.isEmpty()) {
            const QString k = names::sameNameKey(QDir::cleanPath(QDir::fromNativeSeparators(sn.seededPath)), cs);
            if (mine.contains(k))
                return mine.value(k);
        }
        for (const TorrentFile &f : sn.files) {
            const QString k = key(sn.savePath, f.path);
            if (mine.contains(k))
                return mine.value(k);
        }
    }
    return QString();
}

bool Download::canRename(QString *why) const
{
    auto no = [why](const QString &t) {
        if (why)
            *why = t;
        return false;
    };
    if (streamRestricts())
        return no(MX_TR("It is a stream: its cache is deleted when the stream ends."));
    if (m_removing)
        return no(MX_TR("It is being removed."));
    if (TransferState(m_rec.state) == TransferState::Cancelled)
        return no(MX_TR("It was cancelled."));
    if (m_completing)
        return no(MX_TR("It is being finished (moved to its folder) right now; rename it in a moment."));
    if (m_verify.running)
        return no(MX_TR("It is being verified now."));
    if (m_restartPending)
        return no(MX_TR("It is being restarted."));
    if (!m_movingTo.isEmpty())
        return no(MX_TR("It is being moved to another folder."));
    if (m_promoting)
        return no(MX_TR("Its data is being handed over to BitTorrent right now; rename it in a moment."));
    if (m_renaming || m_renameWaiting)
        return no(MX_TR("A rename of it runs already."));
    if (torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId)) {
        TorrentBackend *be = m_host->backend();
        const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
        if (sn.id.isEmpty())
            return no(MX_TR("The torrent is not in the BitTorrent session now (BitTorrent is off, or it was removed there)."));
        if (!sn.hasMetadata)
            return no(MX_TR("Its file list is not known yet: it can be renamed once BitTorrent has it."));
        if (sn.renaming)
            return no(MX_TR("A rename of it runs already."));
        return true;
    }
    if (isFinished()) {
        if (m_notOwned)
            return no(MX_TR("The file was in your library before this download; rename it in its folder."));
        if (m_rec.savePath.isEmpty() || !QFileInfo(m_rec.savePath).isFile())
            return no(MX_TR("Its file is not where OctoMX left it."));
    }
    return true;
}

bool Download::rename(const QString &newNameIn, const QString &inner, QString *error)
{
    auto fail = [error](const QString &t) {
        if (error)
            *error = t;
        return false;
    };
    QString why;
    if (!canRename(&why))
        return fail(why);
    const names::Problem p = names::problem(newNameIn);
    // the form of our working files is refused, except the item's own name (the one it had before a rename)
    if (p != names::Problem::None && !(p == names::Problem::Ours && isOwnName(newNameIn, inner)))
        return fail(names::problemText(p, newNameIn));
    const QString newName = newNameIn;
    m_keepNameIdx = -1;   // the user's own name wins over the one a promotion was to keep (keepNameInTorrent sets it back)
    if (torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId))
        return renameTorrentFiles(newName, inner, error);
    if (!inner.isEmpty())
        return fail(MX_TR("It is one file: there is nothing inside it to rename."));
    const QString old = m_rec.name;
    if (!isFinished()) {
        // its data is in <incomplete>/<id>.part: only the name it gets when it is finished changes
        if (newName == old)
            return fail(names::problemText(names::Problem::Unchanged, newName));
        const QString dir = m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir;
        if (takenByOther(QDir(dir).filePath(newName)))   // two downloads would finish into one name
            return fail(names::problemText(names::Problem::Taken, newName));
        if (m_origName.isEmpty())
            m_origName = old;
        else if (m_origName == newName)
            m_origName.clear();   // back to the name the networks know
        m_rec.name = newName;
        qCInfo(lcEngine) << m_rec.id << "renamed (unfinished):" << userText(old) << "->" << userText(newName);
        persist(true);
        markDirty(true);
        m_host->renamed(this, true, MX_TR("%1 is now called %2.").arg(outsideText(quoted(old)), outsideText(quoted(newName))));
        return true;
    }
    // a finished file: renamed in its folder
    const QString from = QDir::cleanPath(m_rec.savePath);
    const QString dir = QFileInfo(from).absolutePath();
    const QString oldLeaf = QFileInfo(from).fileName();
    const names::Problem t = names::checkTarget(dir, oldLeaf, newName);
    if (t != names::Problem::None)
        return fail(names::problemText(t, newName));
    const QString to = QDir(dir).filePath(newName);
    if (takenByOther(to))
        return fail(names::problemText(names::Problem::Taken, newName));
    // [hash-614] the library may be reading the file (hashing it): it lets go first
    if (!letReadersGo({from, to}, [this, from, to] {
            bool ok = false;
            QString text;
            if (!isFinished() || m_removing || QDir::cleanPath(m_rec.savePath) != from) {
                text = MX_TR("Cannot rename %1: %2. Nothing was changed.")
                           .arg(outsideText(quoted(QFileInfo(from).fileName())), programText(MX_TR("it changed meanwhile")));
            } else {
                text = renameFileNow(from, to, &ok);
            }
            endReadHold();
            m_host->renamed(this, ok, text);
            runAfterRename();
        }))
        return true;   // the answer comes with renamed()
    bool ok = false;
    const QString text = renameFileNow(from, to, &ok);
    endReadHold();
    if (!ok)
        return fail(text);
    m_host->renamed(this, true, text);
    return true;
}

// A finished file under its new name: the marker, the rename on the disk, the record and the library. The text for the
// user (*ok false: nothing was changed)
QString Download::renameFileNow(const QString &from, const QString &to, bool *ok)
{
    *ok = false;
    const QString dir = QFileInfo(from).absolutePath();
    const QString oldLeaf = QFileInfo(from).fileName(), newName = QFileInfo(to).fileName();
    const QString marker = renameMarkerPath();
    if (!marker.isEmpty()) {
        QDir().mkpath(QFileInfo(marker).absolutePath());
        QFile m(marker);
        if (!m.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return MX_TR("Cannot write in the profile folder (%1): nothing was renamed.").arg(QDir::toNativeSeparators(QFileInfo(marker).absolutePath()));
        m.write((kMarkerMagic + QLatin1Char('\n') + m_rec.id + QLatin1Char('\n') + from + QLatin1Char('\n') + to + QLatin1Char('\n')).toUtf8());
        durable::syncFile(m);
        m.close();
        durable::syncDir(QFileInfo(marker).absolutePath());
    }
    crashPoint(0);
    QString err;
    names::MoveResult result = names::MoveResult::Failed;
    if (!renameOnDisk(from, to, &err, &result)) {
        if (!marker.isEmpty())
            QFile::remove(marker);
        qCInfo(lcEngine) << m_rec.id << "rename of" << userText(from) << "to" << userText(newName) << "failed:" << err;
        // [hash-614] another program has it open (a player, a virus scanner that looks at a new file): it may let go soon
        if (result == names::MoveResult::Denied)
            return MX_TR("Cannot rename %1: %2. Nothing was changed. Close the program that has it open, or try again in a moment.")
                .arg(outsideText(quoted(oldLeaf)), maybeProgramText(err));
        return MX_TR("Cannot rename %1: %2. Nothing was changed.").arg(outsideText(quoted(oldLeaf)), maybeProgramText(err));
    }
    durable::syncDir(dir);
    durable::noteRenamed(from, to);
    crashPoint(1);
    finishFileRename(from, to);
    // the marker stays until the next start reads it (resolveInterruptedRename): the record is written
    // by the database when it can, and a stop before that must not lose the new name
    *ok = true;
    return MX_TR("%1 is now called %2.").arg(outsideText(quoted(oldLeaf)), outsideText(quoted(newName)));
}

// the file is under its new name: record, library and BitTorrent library seed follow (nothing is hashed)
void Download::finishFileRename(const QString &from, const QString &to)
{
    const QString old = m_rec.name;
    const QString newName = QFileInfo(to).fileName();
    if (m_origName.isEmpty())
        m_origName = old;
    else if (m_origName == newName)
        m_origName.clear();
    m_rec.name = newName;
    m_rec.savePath = to;
    // a BitTorrent seed of the file (Share in BitTorrent) takes the new name before the library's list
    // reaches the backend (it would make a new torrent of a file it does not know)
    if (TorrentBackend *be = m_host->backend())
        be->followRenamedFile(from, to);
    if (Library *lib = m_host->library())
        lib->renamePaths(from, to);
    if (m_awaitHashPaths.remove(from))
        m_awaitHashPaths.insert(to);   // a library hash still running is taken under the new name
    qCInfo(lcEngine) << m_rec.id << "renamed:" << userText(from) << "->" << userText(to);
    persist(true);
    markDirty(true);
}

void Download::resolveInterruptedRename()
{
    syncTorrentNames();   // a torrent: the names its backend has (a stop between its record and ours)
    const QString marker = renameMarkerPath();
    if (marker.isEmpty() || !QFileInfo::exists(marker))
        return;
    QFile m(marker);
    QStringList lines;
    if (m.open(QIODevice::ReadOnly))
        lines = QString::fromUtf8(m.readAll()).split(QLatin1Char('\n'));
    m.close();
    // only a marker of ours, of this download
    const bool ours = lines.value(0) == kMarkerMagic && lines.value(1) == m_rec.id;
    const QString from = ours ? lines.value(2) : QString(), to = ours ? lines.value(3) : QString();
    if (!from.isEmpty() && !to.isEmpty() && isFinished()) {
        bool fromThere = QFileInfo(from).isFile();
        bool toThere = QFileInfo(to).isFile();
        if (fromThere && toThere) {
            // cut between link() and unlink() (names::renameNoReplace on a file system without RENAME_NOREPLACE):
            // two names of one file, the old one goes
            std::error_code ec;
            if (std::filesystem::equivalent(std::filesystem::path(from.toStdWString()), std::filesystem::path(to.toStdWString()), ec) && !ec) {
                if (QFile::remove(from))
                    fromThere = false;
            } else if (QFileInfo(to).size() == 0 && QFileInfo(from).size() > 0 && QFile::remove(to)) {
                // cut between the placeholder and rename() (no hard links on that disk): the empty placeholder goes
                qCInfo(lcEngine) << m_rec.id << "an empty placeholder of a cut rename removed:" << userText(to);
                toThere = false;
            }
        }
        const QString cur = QDir::cleanPath(m_rec.savePath);
        if (toThere && !fromThere && cur != to) {
            qCInfo(lcEngine) << m_rec.id << "a rename was cut by a stop after the file got its new name: the record follows" << userText(to);
            finishFileRename(cur == from || cur.isEmpty() ? from : cur, to);
        } else if (fromThere && !toThere && cur != from && !QFileInfo(cur).isFile()) {
            qCInfo(lcEngine) << m_rec.id << "a rename was cut by a stop before the file was renamed: it keeps" << userText(from);
            m_rec.savePath = from;
            m_rec.name = QFileInfo(from).fileName();
            persist(true);
        }
    }
    QFile::remove(marker);
}

// ---------------------------------------------------------------------------------------------- torrents
bool Download::renameTorrentFiles(const QString &newName, const QString &innerIn, QString *error)
{
    auto fail = [error](const QString &t) {
        if (error)
            *error = t;
        return false;
    };
    TorrentBackend *be = m_host->backend();
    const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
    if (sn.id.isEmpty() || !sn.hasMetadata)
        return fail(MX_TR("Its file list is not known yet."));
    QStringList cur;
    QList<int> real;
    for (int i = 0; i < sn.files.size(); ++i) {
        cur << slashes(sn.files.at(i).path);
        const QString own = slashes(sn.origPaths.value(i, sn.files.at(i).path));
        if (!padFile(own) && !padFile(cur.last()))
            real << i;
    }
    if (real.isEmpty())
        return fail(MX_TR("It holds no files."));
    // what is renamed: a file (isFile) or a folder, by its path inside the save folder
    QString from;
    bool isFile = false;
    QString inner = slashes(innerIn);
    while (inner.endsWith(QLatin1Char('/')))
        inner.chop(1);
    while (inner.startsWith(QLatin1Char('/')))
        inner.remove(0, 1);
    if (inner.isEmpty()) {
        int one = -1;
        if (!m_rec.isBundle) {
            if (m_rec.hashes.btFileIndex >= 0 && real.contains(m_rec.hashes.btFileIndex))
                one = m_rec.hashes.btFileIndex;
            else if (real.size() == 1)
                one = real.first();
            else if (m_rec.wantedFiles.size() == 1 && real.contains(m_rec.wantedFiles.first()))
                one = m_rec.wantedFiles.first();
        }
        if (one >= 0) {
            from = cur.at(one);
            isFile = true;
        } else {
            const QString top = cur.at(real.first()).section(QLatin1Char('/'), 0, 0);
            for (int i : std::as_const(real))
                if (!cur.at(i).startsWith(top + QLatin1Char('/')))
                    return fail(MX_TR("Its files are not in one folder: rename them one by one (Select Files...)."));
            from = top;
        }
    } else {
        for (int i : std::as_const(real)) {
            if (cur.at(i) == inner) {
                isFile = true;
                break;
            }
        }
        if (!isFile) {
            bool any = false;
            for (int i : std::as_const(real))
                any = any || cur.at(i).startsWith(inner + QLatin1Char('/'));
            if (!any)
                return fail(MX_TR("There is no file or folder %1 in it.").arg(outsideText(quoted(innerIn))));
        }
        from = inner;
    }
    const QString parent = from.contains(QLatin1Char('/')) ? from.section(QLatin1Char('/'), 0, -2) : QString();
    const QString oldLeaf = from.section(QLatin1Char('/'), -1);
    const QString to = parent.isEmpty() ? newName : parent + QLatin1Char('/') + newName;
    if (newName == oldLeaf)
        return fail(names::problemText(names::Problem::Unchanged, newName));
    // inside the torrent: another of its files or folders has that name already
    const bool caseOnly = newName.compare(oldLeaf, Qt::CaseInsensitive) == 0;
    for (int i = 0; i < cur.size(); ++i) {
        const QString &c = cur.at(i);
        const bool mine = c == from || c.startsWith(from + QLatin1Char('/'));
        if (!mine && (c.compare(to, Qt::CaseInsensitive) == 0 || c.startsWith(to + QLatin1Char('/'), Qt::CaseInsensitive)) && !caseOnly)
            return fail(names::problemText(names::Problem::Exists, newName));
    }
    // on the disk
    const QString save = sn.savePath.isEmpty() ? (m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir) : sn.savePath;
    const QString dir = parent.isEmpty() ? save : QDir(save).filePath(parent);
    QString longest;
    QMap<int, QString> paths;
    QMap<int, QString> before;
    for (int i = 0; i < cur.size(); ++i) {
        const QString &c = cur.at(i);
        if (c == from || c.startsWith(from + QLatin1Char('/'))) {
            const QString rest = c.mid(from.size());
            if (rest.size() > longest.size())
                longest = rest;
            paths.insert(i, to + rest);
            before.insert(i, c);
        }
    }
    const names::Problem t = names::checkTarget(dir, oldLeaf, newName, longest);
    if (t != names::Problem::None)
        return fail(names::problemText(t, newName));
    // another download or torrent uses one of the new paths (also before it is on the disk)
    if (takenByOther(QDir(save).filePath(to)))
        return fail(names::problemText(names::Problem::Taken, newName));
    for (const QString &np : std::as_const(paths))
        if (takenByOther(QDir(save).filePath(np)))
            return fail(names::problemText(names::Problem::Taken, newName));
    // [hash-614] the library may be reading files of it (hashing them): it lets go first; BitTorrent renames them then
    const QString fromAbs = QDir::cleanPath(QDir(save).filePath(from)), toAbs = QDir::cleanPath(QDir(save).filePath(to));
    auto start = [this, paths, oldLeaf, before, fromAbs, toAbs, from, to, isFile]() -> QString {
        TorrentBackend *b = m_host->backend();
        QString err;
        if (!b || !b->renameTorrentFiles(m_torrentId, paths, &err))
            // [lang-1] "BitTorrent cannot ...": with the start of "Cannot rename %1: %2. Nothing was changed." this one would
            // read those sentences (and the plugin's "Cannot rename the file ...") as a name and a reason of someone else
            return MX_TR("BitTorrent cannot rename %1: %2.")
                .arg(outsideText(quoted(oldLeaf)), err.isEmpty() ? programText(MX_TR("it gave no reason")) : maybeProgramText(err));
        m_renaming = true;
        m_renameOld = oldLeaf;
        m_renameFrom = before;
        m_renameFromAbs = fromAbs;
        m_renameToAbs = toAbs;
        qCInfo(lcEngine) << m_rec.id << "renaming" << (isFile ? "file" : "folder") << userText(from) << "->" << userText(to) << "(" << paths.size() << "files)";
        markDirty(true);
        // [hash-614b] the hold lasts until BitTorrent's answer (onTorrentRenamed), and no longer than the ceiling
        if (m_readHold) {
            const int ceiling = holdCeilingMs();
            QTimer::singleShot(ceiling, this, [this, weak = std::weak_ptr<ReadHold>(m_readHold), ceiling] {
                if (const auto h = weak.lock(); h && h == m_readHold) {
                    qCInfo(lcEngine) << m_rec.id << "the rename has not ended after" << ceiling / 1000 << "s: the hashing of its files goes on";
                    endReadHold();
                }
            });
        }
        return QString();
    };
    m_renameIsKeep = false;   // keepNameInTorrent says so after this (also while the rename waits for the readers)
    if (!letReadersGo({fromAbs, toAbs}, [this, start, oldLeaf] {
            const QString err = m_removing ? MX_TR("Cannot rename %1: %2. Nothing was changed.")
                                                 .arg(outsideText(quoted(oldLeaf)), programText(MX_TR("it changed meanwhile")))
                                           : start();
            if (err.isEmpty())
                return;   // BitTorrent answers (onTorrentRenamed)
            endReadHold();
            if (std::exchange(m_renameIsKeep, false)) {   // the name a promoted download keeps: tried again, no message
                if (m_keepNameIdx >= 0) {
                    m_rec.name = m_keepName;
                    keepNameLater(err);
                }
            } else {
                m_host->renamed(this, false, err);
            }
            runAfterRename();
        })) {
        markDirty(true);
        return true;
    }
    const QString err = start();
    if (!err.isEmpty()) {
        endReadHold();
        return fail(err);
    }
    return true;
}

void Download::onTorrentRenamed(bool ok, const QString &error)
{
    m_offerKey.clear();   // [iss-47] its files have other names now
    const bool mine = m_renaming;
    const bool keep = std::exchange(m_renameIsKeep, false);
    m_renaming = false;
    // what did change on the disk (a failure is all or nothing, unless a file did not go back)
    bool partly = false;
    if (!ok && mine) {
        TorrentBackend *be = m_host->backend();
        const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
        for (auto it = m_renameFrom.cbegin(); it != m_renameFrom.cend(); ++it)
            partly = partly || (it.key() < sn.files.size() && slashes(sn.files.at(it.key()).path) != it.value());
    }
    adoptTorrentNames((ok || partly) && mine);
    if (mine)
        endReadHold();   // [hash-614] the library knows the new names: its readers go on under them
    if (!mine) {
        // a rename the backend finished on its own (the rest of one a stop cut), or free names it gave files before the
        // torrent could write (TorrentBackend::setKnownFiles): the record follows, the latter is told
        syncTorrentNames();
        if (ok && !error.isEmpty()) {
            qCInfo(lcEngine).noquote() << m_rec.id << userText(error);
            m_host->notice(this, error);
        }
        runAfterRename();
        return;
    }
    if (keep) {   // the name a promoted download keeps: no message, tried again when it failed
        m_renameFrom.clear();
        m_renameFromAbs.clear();
        m_renameToAbs.clear();
        if (ok) {
            qCInfo(lcEngine) << m_rec.id << "the torrent's file has the download's name:" << userText(m_rec.name);
            m_keepNameIdx = -1;
            persist(true);
        } else if (m_keepNameIdx >= 0) {
            m_rec.name = m_keepName;
            keepNameLater(error);
        }
        runAfterRename();
        return;
    }
    const QString newLeaf = QFileInfo(m_renameToAbs).fileName();
    Sentence text = ok ? Sentence(MX_TR("%1 is now called %2.")).user(quoted(m_renameOld)).user(quoted(newLeaf))
                  : partly ? Sentence(MX_TR("Cannot rename %1: %2. Some of its files have the new name; see the list of its files."))
                                 .user(quoted(m_renameOld)).both(maybeProgramText(error), userValuesIn(error, {m_renameOld, newLeaf}))
                  // [hash-614] another program has a file of it open: it may let go soon
                  : error.contains(names::moveResultText(names::MoveResult::Denied))
                      ? Sentence(MX_TR("Cannot rename %1: %2. Nothing was changed. Close the program that has it open, or try again in a moment."))
                            .user(quoted(m_renameOld)).both(maybeProgramText(error), userValuesIn(error, {m_renameOld, newLeaf}))
                      : Sentence(MX_TR("Cannot rename %1: %2. Nothing was changed."))
                            .user(quoted(m_renameOld)).both(maybeProgramText(error), userValuesIn(error, {m_renameOld, newLeaf}));
    qCInfo(lcEngine).noquote() << m_rec.id << (ok ? "rename done:" : "rename failed:") << text.logged();
    m_renameFrom.clear();
    m_renameFromAbs.clear();
    m_renameToAbs.clear();
    m_host->renamed(this, ok, text.shown());
    runAfterRename();
}

bool Download::isRenaming() const
{
    if (m_renaming || m_renameWaiting)
        return true;
    TorrentBackend *be = m_host->backend();
    return be && !m_torrentId.isEmpty() && be->snapshot(m_torrentId).renaming;
}

void Download::noteRemovalAfterRename(FileRemoval mode, bool keepIfFinished)
{
    m_removeMode = int(mode);
    m_removeKeepIfFinished = keepIfFinished;
    persist(true);
}

void Download::runAfterRename()
{
    const std::vector<std::function<void()>> ops = std::exchange(m_afterRename, {});
    if (ops.empty())
        return;
    QPointer<Download> guard(this);
    QTimer::singleShot(0, this, [ops] {   // after the answer is out (a removal may end this download)
        for (const auto &op : ops)
            op();
    });
}

bool Download::readTorrentNames(const TorrentSnapshot &sn)
{
    if (!sn.hasMetadata)
        return false;
    QMap<int, QString> names;
    for (auto it = sn.origPaths.cbegin(); it != sn.origPaths.cend(); ++it)
        if (it.key() >= 0 && it.key() < sn.files.size())
            names.insert(it.key(), slashes(sn.files.at(it.key()).path));
    const bool hadNames = !m_fileNames.isEmpty();
    bool changed = names != m_fileNames;
    m_fileNames = names;
    // the name the networks know: kept from the first rename on (originalName() hides it while it is the
    // name shown, after a rename back)
    if (!names.isEmpty() && m_origName.isEmpty() && !sn.origName.isEmpty()) {
        m_origName = sn.origName;
        changed = true;
    }
    if (names.isEmpty() && !hadNames)
        return changed;
    // the name shown: the torrent's folder, or the file of a download of one file
    QString shown;
    if (m_rec.isBundle) {
        shown = sn.name;
    } else {
        int one = m_rec.hashes.btFileIndex, first = -1;
        for (int i = 0; (one < 0 || one >= sn.files.size()) && i < sn.files.size(); ++i) {
            if (padFile(slashes(sn.files.at(i).path)))
                continue;
            if (first < 0)
                first = i;
            if (sn.files.at(i).priority > 0)
                one = i;
        }
        if (one < 0 || one >= sn.files.size())
            one = first;
        if (one >= 0)
            shown = QFileInfo(slashes(sn.files.at(one).path)).fileName();
        if (one >= 0 && !m_rec.savePath.isEmpty() && !sn.savePath.isEmpty()) {
            const QString at = QDir::cleanPath(QDir(sn.savePath).filePath(slashes(sn.files.at(one).path)));
            if (at != QDir::cleanPath(m_rec.savePath)) {
                m_rec.savePath = at;   // the file where it is now
                changed = true;
            }
        }
    }
    if (m_rec.isBundle && !m_rec.savePath.isEmpty() && !sn.savePath.isEmpty() && !sn.name.isEmpty()) {
        const QString at = QDir::cleanPath(QDir(sn.savePath).filePath(sn.name));
        if (at != QDir::cleanPath(m_rec.savePath)) {
            m_rec.savePath = at;   // its folder where it is now
            changed = true;
        }
    }
    if (!shown.isEmpty() && shown != m_rec.name) {
        m_rec.name = shown;
        changed = true;
    }
    if (m_rec.isBundle) {
        for (BundleFile &b : m_rec.files)
            if (b.index >= 0 && b.index < sn.files.size()) {
                const QString np = slashes(sn.files.at(b.index).path);
                if (b.path != np) {
                    b.path = np;
                    changed = true;
                }
            }
    }
    m_dirtyBlob = m_dirtyBlob || changed;
    return changed;
}

void Download::adoptTorrentNames(bool ok)
{
    TorrentBackend *be = m_host->backend();
    const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
    if (sn.id.isEmpty() || !sn.hasMetadata)
        return;
    if (m_torrent)
        m_torrent->refresh();
    readTorrentNames(sn);
    if (ok) {
        // where it is on the disk now
        if (!m_rec.savePath.isEmpty()) {
            const QString sp = QDir::cleanPath(m_rec.savePath);
            if (sp == m_renameFromAbs)
                m_rec.savePath = m_renameToAbs;
            else if (sp.startsWith(m_renameFromAbs + QLatin1Char('/')))
                m_rec.savePath = m_renameToAbs + sp.mid(m_renameFromAbs.size());
        }
        // the files that were on the disk before this download keep that mark under their new names
        for (auto it = m_renameFrom.cbegin(); it != m_renameFrom.cend(); ++it) {
            const QString np = sn.files.value(it.key()).path;
            for (QString &pre : m_preexisting)
                if (slashes(pre) == it.value())
                    pre = np;
        }
        // the library (a finished torrent in a shared folder): its entries and hashes follow
        if (Library *lib = m_host->library(); lib && !m_renameFromAbs.isEmpty())
            lib->renamePaths(m_renameFromAbs, m_renameToAbs);
        QStringList moved;
        for (const QString &p : std::as_const(m_awaitHashPaths))
            if (p == m_renameFromAbs || p.startsWith(m_renameFromAbs + QLatin1Char('/')))
                moved << p;
        for (const QString &p : std::as_const(moved))
            m_awaitHashPaths.insert(m_renameToAbs + p.mid(m_renameFromAbs.size()));
        m_host->sharingChanged();   // the files a running download writes, under their new names
    }
    persist(true);
    markDirty(true);
}

// At the start and whenever the backend reports the torrent: the names it has (a stop after its record and
// before ours, a rename it finished on its own) and where the files are; the record and the library follow.
// Also the one-time repair of a record OctoMX 5.2 to 5.15 wrote on Windows for a finished torrent of several
// files: its save path was the first file instead of the folder (completeTorrent cut the path at '/' only).
void Download::syncTorrentNames()
{
    if (m_renaming || m_torrentId.isEmpty() || m_removing || m_completing)
        return;
    TorrentBackend *be = m_host->backend();
    const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
    if (sn.id.isEmpty() || !sn.hasMetadata || sn.renaming || sn.files.isEmpty() || sn.savePath.isEmpty())
        return;
    const QString save = QDir::cleanPath(slashes(sn.savePath));
    bool changed = false;
    if (isFinished() && !m_rec.savePath.isEmpty()) {
        // decided by the disk and the record: the record's path is a file, the torrent's first one, and more files
        // of the torrent that are wanted lie beside it (a download of one file of a torrent, promoted or chosen,
        // keeps its file: its other files are not wanted or not on the disk)
        const QString rec = QDir::cleanPath(QString(m_rec.savePath).replace(QLatin1Char('\\'), QLatin1Char('/')));
        int othersThere = 0;
        for (int i = 1; i < sn.files.size(); ++i) {
            const QString p = slashes(sn.files.at(i).path);
            if (sn.files.at(i).priority > 0 && !padFile(p) && QFileInfo(save + QLatin1Char('/') + p).isFile())
                ++othersThere;
        }
        if (othersThere > 0 && QFileInfo(rec).isFile()) {
            // a Windows record holds '\' inside the path whatever system reads it now
            const QString own = QString(sn.origPaths.value(0, sn.files.first().path)).replace(QLatin1Char('\\'), QLatin1Char('/'));
            const QString now = QString(sn.files.first().path).replace(QLatin1Char('\\'), QLatin1Char('/'));
            for (const QString &first : {own, now}) {
                if (first.contains(QLatin1Char('/')) && rec == QDir::cleanPath(save + QLatin1Char('/') + first)) {
                    m_rec.savePath = save + QLatin1Char('/') + first.section(QLatin1Char('/'), 0, 0);
                    qCInfo(lcEngine) << m_rec.id << "repaired a record of an earlier version: its save path is the folder" << userText(m_rec.savePath);
                    changed = true;
                    break;
                }
            }
        }
    }
    QMap<int, QString> names;
    for (auto it = sn.origPaths.cbegin(); it != sn.origPaths.cend(); ++it)
        if (it.key() >= 0 && it.key() < sn.files.size())
            names.insert(it.key(), slashes(sn.files.at(it.key()).path));
    if (names != m_fileNames) {
        const QString before = QDir::cleanPath(m_rec.savePath), nameBefore = m_rec.name;
        readTorrentNames(sn);
        const QString after = QDir::cleanPath(m_rec.savePath);
        qCInfo(lcEngine) << m_rec.id << "the backend has other file names than the record: it follows them," << userText(nameBefore) << "->"
                         << userText(m_rec.name);
        if (before != after && !before.isEmpty() && !after.isEmpty()) {
            if (Library *lib = m_host->library())
                lib->renamePaths(before, after);
            m_host->sharingChanged();
        }
        changed = true;
    }
    if (changed) {
        m_dirtyBlob = true;
        persist(true);
        markDirty(true);
    }
}

void Download::giveTorrentNames(const QString &id)
{
    TorrentBackend *be = m_host->backend();
    if (!be || id.isEmpty() || be->torrents().contains(id))
        return;
    if (m_fileNames.isEmpty())
        return;
    QString err;
    if (!be->renameTorrentFiles(id, m_fileNames, &err))
        qCInfo(lcEngine).noquote() << m_rec.id << "the backend does not take the file names before adding the torrent:" << userPathsIn(err);
}

void Download::keepNameInTorrent(int fileIndex)
{
    if (m_keepNameIdx < 0) {   // the first try, right after the promotion
        if (m_origName.isEmpty() || m_rec.name.isEmpty())
            return;
        m_keepName = m_rec.name;
        m_keepNameIdx = fileIndex;
        m_keepNameTries = 0;
    }
    TorrentBackend *be = m_host->backend();
    const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
    if (sn.id.isEmpty() || fileIndex < 0 || fileIndex >= sn.files.size() || m_torrentId.isEmpty()) {
        m_keepNameIdx = -1;
        return;
    }
    const QString path = slashes(sn.files.at(fileIndex).path);
    if (QFileInfo(path).fileName() == m_keepName) {
        m_keepNameIdx = -1;
        return;
    }
    // test seam (tst_engine_rename_review): the first try fails as a check holding the file on Windows does
    if (m_keepNameTries == 0 && Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_KEEP_NAME_LATER")))
        return keepNameLater(QStringLiteral("MX_TEST_KEEP_NAME_LATER"));
    m_rec.name = QFileInfo(path).fileName();   // until the backend renamed it
    QString err;
    const int idx = m_keepNameIdx;
    const bool started = rename(m_keepName, path, &err);   // (rename() clears m_keepNameIdx: the user's own)
    m_keepNameIdx = idx;
    if (started) {
        m_renameIsKeep = true;
    } else {
        m_rec.name = m_keepName;
        keepNameLater(err);
    }
}

// Windows: the check after the promotion holds the file open, a rename waits for it to end
void Download::keepNameLater(const QString &why)
{
    if (++m_keepNameTries >= 20) {   // about a minute
        qCInfo(lcEngine).noquote() << m_rec.id << "the torrent's file keeps its own name:" << userValuesIn(why, {m_keepName, m_rec.name});
        m_keepNameIdx = -1;
        return;
    }
    qCInfo(lcEngine).noquote() << m_rec.id << "the torrent's file gets its name later:" << userValuesIn(why, {m_keepName, m_rec.name});
    QTimer::singleShot(3000, this, [this] {
        if (m_keepNameIdx >= 0 && !m_renaming) keepNameInTorrent(m_keepNameIdx);
    });
}

void Download::saveRenameState(QVariantMap &m) const
{
    if (!m_origName.isEmpty())
        m.insert(QStringLiteral("origName"), m_origName);
    if (!m_fileNames.isEmpty()) {
        QVariantMap n;
        for (auto it = m_fileNames.cbegin(); it != m_fileNames.cend(); ++it)
            n.insert(QString::number(it.key()), it.value());
        m.insert(QStringLiteral("fileNames"), n);
    }
}

void Download::restoreRenameState(const QVariantMap &m)
{
    m_origName = m.value(QStringLiteral("origName")).toString();
    m_fileNames.clear();
    const QVariantMap n = m.value(QStringLiteral("fileNames")).toMap();
    for (auto it = n.cbegin(); it != n.cend(); ++it) {
        bool ok = false;
        const int i = it.key().toInt(&ok);
        const QString p = it.value().toString();
        if (ok && i >= 0 && !p.isEmpty())
            m_fileNames.insert(i, p);
    }
}

} // namespace mx::engine
