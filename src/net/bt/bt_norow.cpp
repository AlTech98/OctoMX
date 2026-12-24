// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [seed-611]: a shared file that came from a torrent is offered with that torrent, also once its row in Transfers
// is gone, and never with a second torrent that OctoMX makes of it (bt/seedLibrary).
//
// A torrent without its row (TorrentBackend::keepWithoutRow) is the torrent as it was: its record, its resume data, its
// .torrent, and its note in <torrents>/rowless.json, which says that it has no row and holds the size and time of each
// file it covers (a complete wanted file) as they were when the row went. Not a key of the record: 6.10 writes a record
// again with the keys it knows, and would turn such a torrent into a row without a word. The note is the only proof:
// nothing is recognised by its shape (a torrent whose row a crash lost has no note and is a row's torrent).
// The notes of all rowless torrents are one file, written with one sync for every row that went within
// kRowlessBatchMs (525 rows removed at once: one write, not 525). A torrent runs as a rowless one only once its note
// is on the disk; until then it is the row's torrent as before (a crash then: no note, it is a row's torrent again).
// It lives only while its files are on the disk: a covered file deleted or changed ends it, with its record, resume
// data, .torrent, part file and note (its other files stay where they are), also at a start when it happened while the
// program was closed. A file whose folder is away is not deleted: kept while the library lists it as offline (#47 B6,
// a shared folder that is not there), else for at most 90 days from when it was first seen away (mx::fileFate).
// It runs like a shared file's own torrent: outside libtorrent's queue, not on the LAN, on the DHT in the paced turns
// (never a private one). It seeds for as long as its files are shared (checkSharing, as a row's torrent), with
// bt/seedCompleted, the user's pause and the seed limits as before; the limit action "remove" holds it instead (no row
// to remove). From the next start a torrent held because its files are not shared stays out of the session until they
// are shared again. A covered file deleted or changed while its folder is there ends it for good (its files are kept).
//
// A private torrent's file is never offered with a torrent of OctoMX: not beside its torrent, with a row or without,
// and not once the torrent left the session with its files kept (private-files.json in the plugin's folder: path, size,
// time, drive, identity and info hash of each complete file). Asked by path, by identity (the file renamed, moved on
// its drive or hard linked) and by size and time (a copy, or one restored). An entry ends only when its file is
// deleted (mx::fileFate) and no shared file is it under another name; it restricts, so no end by time.
// What is left: a file renamed or moved while it is not shared, whose entry ended at a list of the library before it
// was shared again under the new name; a copy with another time (a tool that does not keep it); a file renamed and
// changed in size. Those can be seeded as a torrent of OctoMX (bt/seedLibrary, off by default).
#include "bt_common.h"
#include "bt_plugin_impl.h"
#include "bt_rename.h"
#include "bt_worker.h"
#include "mx/file_fate.h"
#include "mx/file_identity.h"
#include "mx/log_text.h"
#include "mx/ui_text.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryFile>
#include <QtCore/QThread>

#include <filesystem>

#include <libtorrent/torrent_info.hpp>

namespace mx {
namespace bt {

namespace {
// [seed-611] when this program began (a file written before it is no write of this run)
const qint64 kBeganMs = QDateTime::currentMSecsSinceEpoch();

QString canonicalOf(const QString &path)
{
    const QFileInfo fi(path);
    const QString c = fi.canonicalFilePath();
    return c.isEmpty() ? QDir::cleanPath(fi.absoluteFilePath()) : c;
}

QString privateOriginsFile(const QString &dataDir) { return dataDir + QStringLiteral("/private-files.json"); }
} // namespace

// ------------------------------------------------------------------------------------------------ worker
QString Worker::rowlessFile(const QString &dataDir)
{
    return torrentsDir(dataDir) + QStringLiteral("/rowless.json");
}

// {"v":1,"torrents":{"<id>":{"files":[{"path","size","mtime","root","awaySince"}]}}} (awaySince: a time of the clock of
// the profile, mx/profile_clock.h). An entry without its
// record goes at this start (deletePersisted removes the record first; the notes are written after)
//
// The file is there and cannot be read, or is of a later version (its "v" above ours): it is kept as it is and nothing
// runs from it without its row (the rows come back), nothing is written over it (m_rowlessFrozen). One that was read and
// is damaged (cut, rubbish) holds nothing: its torrents are rows' torrents again (the engine gives them their rows)
void Worker::loadRowless()
{
    m_rowStamps.clear();
    m_rowlessFrozen = false;
    ReadState state = ReadState::Read;
    const QByteArray bytes = readWhole(rowlessFile(m_dataDir), &state, m_recordsListed ? &m_recordNames : nullptr);
    if (state == ReadState::Absent)
        return;
    if (state == ReadState::Unreadable) {
        m_rowlessFrozen = true;
        qCWarning(lcBt) << "the notes of the torrents without a row cannot be read now: kept as they are, every torrent has its row";
        return;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (doc.isObject() && doc.object().value(QStringLiteral("v")).toInt(1) > 1) {
        m_rowlessFrozen = true;
        qCWarning(lcBt) << "the notes of the torrents without a row are of a later version: kept as they are, every torrent has its row";
        return;
    }
    if (!doc.isObject()) {
        qCWarning(lcBt) << "the notes of the torrents without a row are damaged:" << err.errorString() << ": every torrent has its row";
        rowlessChanged();
        return;
    }
    const QJsonObject all = doc.object().value(QStringLiteral("torrents")).toObject();
    int dropped = 0;
    for (auto t = all.begin(); t != all.end(); ++t) {
        // its record not there: a folder that was listed whole and does not name it (never one that could not be read)
        if (m_recordsListed && !m_recordNames.contains(t.key() + QStringLiteral(".json"))) {
            ++dropped;
            continue;
        }
        QMap<QString, RowStamp> stamps;
        for (const QJsonValue &v : t.value().toObject().value(QStringLiteral("files")).toArray()) {
            const QJsonObject o = v.toObject();
            RowStamp st;
            st.size = qint64(o.value(QStringLiteral("size")).toDouble(-1));
            st.mtimeMs = qint64(o.value(QStringLiteral("mtime")).toDouble());
            st.awaySinceMs = qint64(o.value(QStringLiteral("awaySince")).toDouble());
            st.root = o.value(QStringLiteral("root")).toString();
            const QString p = o.value(QStringLiteral("path")).toString();
            if (!p.isEmpty() && st.size >= 0)
                stamps.insert(p, st);
        }
        if (!stamps.isEmpty())
            m_rowStamps.insert(t.key(), stamps);
        else
            ++dropped;
    }
    if (dropped > 0) {
        qCInfo(lcBt) << dropped << "notes of torrents without a row whose records are gone were dropped";
        rowlessChanged();
    }
}

void Worker::readRowless(Record &rec)
{
    rec.noRow = m_rowStamps.contains(rec.id);
}

// [seed-611] audit-611 J. The files of a record whose .json is gone: deletePersisted removes the .json first (a .json
// left without its resume data and .torrent would bring a removed torrent back from its link), so a crash between the
// removes leaves the others; and the temporary files of an atomic write a crash cut (QSaveFile: <file>.XXXXXX). At the
// start, before anything writes there. Only names of these kinds are touched: a file of another kind (a later
// version's, the user's) stays. A part file (.<hash>.parts) is never touched here: it lies in a save folder, beside
// those of other programs with the same naming, and a removed row's part file belongs to the engine's removal
void Worker::cleanStrays()
{
    const QDir d(torrentsDir(m_dataDir));
    QSet<QString> names;   // a record is there when the folder names it; a folder that cannot be listed: nothing goes
    if (!folderNames(d.path(), &names))
        return;
    static const QRegularExpression kind(QStringLiteral("^([0-9a-f]{40}|[0-9a-f]{64})\\.(fastresume|torrent|norow|json)(\\.[A-Za-z0-9]{6})?$"));
    static const QRegularExpression cutNotes(QStringLiteral("^(rowless|unrestorable)\\.json\\.[A-Za-z0-9]{6}$"));
    int n = 0;
    for (const QString &fn : std::as_const(names)) {
        if (cutNotes.match(fn).hasMatch()) {
            n += QFile::remove(d.filePath(fn));
            continue;
        }
        const QRegularExpressionMatch m = kind.match(fn);
        if (!m.hasMatch())
            continue;
        const bool temp = !m.captured(3).isEmpty();
        const bool oldNote = m.captured(2) == QLatin1String("norow");   // one note a file: test builds before rowless.json
        if (!temp && !oldNote && (m.captured(2) == QLatin1String("json") || names.contains(m.captured(1) + QStringLiteral(".json"))))
            continue;
        if (QFile::remove(d.filePath(fn)))
            ++n;
    }
    // [seed-611] the temporary files of the plugin's own files in its folder (private-files.json, ended-with-row.json)
    // that a stop cut: written before this program began (the plugin may write one of them right now)
    QSet<QString> top;
    if (folderNames(m_dataDir, &top)) {
        static const QRegularExpression cutOwn(QStringLiteral("^(private-files|ended-with-row)\\.json\\.[A-Za-z0-9]{6}$"));
        for (const QString &fn : std::as_const(top)) {
            const QString p = QDir(m_dataDir).filePath(fn);
            if (cutOwn.match(fn).hasMatch() && QFileInfo(p).lastModified().toMSecsSinceEpoch() < kBeganMs - 2000 && QFile::remove(p))
                ++n;
        }
    }
    if (n > 0)
        qCInfo(lcBt) << n << "files of torrents whose records are gone, or cut writes, were removed";
}

// [seed-611] audit-611 J. A record restoreRecord() cannot restore and that is no library seed (those are deleted at
// once and seeded again): no resume data and no .torrent and no link (both lost to a crash or a damaged disk before the
// first save), a link that cannot be read, or a second record of a torrent another record holds. Only files that are
// really not there count (a folder listed whole does not name them): one that is there and cannot be opened or gives
// no bytes (a lock, rights, a virus scanner, an I/O error) is never a reason, such a record is not in m_failedNow.
// Nothing of it depends on a save folder or its drive (the records are read from the profile).
// It goes when all of these hold: it failed at this start and at the start before (unrestorable.json counts the starts
// in a row), the program ran for a day since it first failed (counted on the running clock, which a clock set ahead
// does not change), 30 days have passed on the clock of the profile since it first failed ("since", mx/profile_clock.h:
// a wall clock that is wrong ends nothing early), and its .json is not young: not written in the last 30 days by the
// wall clock, the only clock a file's time can be compared with (a record that fails is never written again; a newer
// version's record that an older one cannot read after a step back is young and stays; a time in the future is young)
void Worker::settleUnrestorable()
{
    constexpr qint64 kDeadMs = 30LL * 24 * 3600 * 1000;
    constexpr qint64 kRunningMs = 24LL * 3600 * 1000;
    const QString file = torrentsDir(m_dataDir) + QStringLiteral("/unrestorable.json");
    ReadState state = ReadState::Read;
    const QByteArray bytes = readWhole(file, &state);
    if (state == ReadState::Unreadable) {   // what was counted cannot be told now: nothing goes, nothing is written
        qCWarning(lcBt) << "the records that could not be restored before cannot be read now: none is removed";
        m_failedNow.clear();
        return;
    }
    const QJsonObject before = QJsonDocument::fromJson(bytes).object().value(QStringLiteral("records")).toObject();
    const qint64 now = profileNow();
    const qint64 wall = ProfileClock::wallMs();
    QJsonObject next;
    int gone = 0;
    for (const QString &id : std::as_const(m_failedNow)) {
        const QFileInfo fi(torrentsDir(m_dataDir) + QLatin1Char('/') + id + QStringLiteral(".json"));
        if (!fi.exists() || m_t.count(id))
            continue;
        const QJsonObject o = before.value(id).toObject();
        const int starts = o.value(QStringLiteral("starts")).toInt() + 1;
        const qint64 ranMs = qint64(o.value(QStringLiteral("ranMs")).toDouble());
        qint64 since = o.contains(QStringLiteral("since")) ? qint64(o.value(QStringLiteral("since")).toDouble()) : now;
        if (since > now + ProfileClock::kFutureSlackMs) since = now;   // (from another clock: anew)
        const bool young = wall - fi.lastModified().toMSecsSinceEpoch() < kDeadMs;
        if (starts >= 2 && ranMs >= kRunningMs && profileAge(since) >= kDeadMs && !young) {
            qCInfo(lcBt) << "record" << id << "cannot be restored at" << starts << "starts in a row, for" << ranMs / 3600000
                         << "hours of running, and was last written" << fi.lastModified().toString(Qt::ISODate) << ": it is removed";
            deletePersisted(id);
            ++gone;
            continue;
        }
        next.insert(id, QJsonObject{{QStringLiteral("starts"), starts}, {QStringLiteral("ranMs"), double(ranMs)}, {QStringLiteral("since"), double(since)}});
    }
    m_failedNow.clear();
    m_unrestorable = next;
    m_unrestorableAccountMs = next.isEmpty() ? -1 : m_clock.elapsed();
    if (next.isEmpty()) {
        if (state == ReadState::Read)
            QFile::remove(file);
    } else {
        writeFileAtomic(file, QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("records"), next}}).toJson(QJsonDocument::Compact), nullptr, false);
    }
    if (!next.isEmpty())
        qCInfo(lcBt) << next.size() << "records that cannot be restored are kept (they go after two starts in a row, a day of running, 30 days and 30 days without a write)";
    if (gone > 0)
        qCInfo(lcBt) << gone << "records that could not be restored were removed";
}

// the running time since the last account, to every record that fails (at the end and every few minutes; a crash
// loses at most that much, which only makes it wait longer)
void Worker::accountUnrestorable()
{
    if (m_unrestorableAccountMs < 0 || m_unrestorable.isEmpty())
        return;
    const qint64 nowMs = m_clock.elapsed();
    const qint64 add = nowMs - m_unrestorableAccountMs;
    m_unrestorableAccountMs = nowMs;
    for (auto it = m_unrestorable.begin(); it != m_unrestorable.end(); ++it) {
        QJsonObject o = it.value().toObject();
        o.insert(QStringLiteral("ranMs"), double(qint64(o.value(QStringLiteral("ranMs")).toDouble()) + add));
        it.value() = o;
    }
    writeFileAtomic(torrentsDir(m_dataDir) + QStringLiteral("/unrestorable.json"),
                    QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("records"), m_unrestorable}}).toJson(QJsonDocument::Compact), nullptr, false);
}

void Worker::cleanRecords()
{
    cleanStrays();
    settleUnrestorable();
}

void Worker::removeLeftPartFiles(const QStringList &folders, const QStringList &infoHashes)
{
    static const QRegularExpression hex(QStringLiteral("^([0-9a-f]{40}|[0-9a-f]{64})$"));
    QSet<QString> records;   // [seed-611] a record is there when the folder names it; one that cannot be listed: none go
    if (!folderNames(torrentsDir(m_dataDir), &records))
        return;
    int n = 0;
    for (const QString &h : infoHashes) {
        const QString id = h.toLower();
        if (!hex.match(id).hasMatch() || m_t.count(id) || m_libPendingIds.contains(id)
            || records.contains(id + QStringLiteral(".json")))
            continue;   // its torrent is here, or will be
        for (const QString &folder : folders) {
            const QFileInfo fi(QDir(folder).filePath(QLatin1Char('.') + id + QStringLiteral(".parts")));
            if (fi.isFile() && !fi.isSymLink() && QFile::remove(fi.absoluteFilePath()))
                ++n;
        }
    }
    if (n > 0)
        qCInfo(lcBt) << n << "part files of torrents that are gone were removed";
}

QMap<QString, Worker::RowStamp> Worker::stampsNow(Torrent &t)
{
    QMap<QString, RowStamp> stamps;
    if (!t.ti || !t.inSession)
        return stamps;
    const lt::file_storage &fs = t.ti->layout();
    std::vector<std::int64_t> progress;
    t.h.file_progress(progress, lt::torrent_handle::piece_granularity);
    const QString save = t.st.save_path.empty() ? t.rec.savePath : QString::fromStdString(t.st.save_path);
    // a queued torrent (paused by libtorrent's queue) may give no progress: a finished one has every wanted file
    const bool finished = reallyFinished(t);
    QHash<QString, QString> rootOfDir;   // one look at the drive a folder
    for (int i = 0; i < fs.num_files(); ++i) {
        const lt::file_index_t fi(i);
        // an empty file gives nothing and is never in the library's list: not covered
        if (fs.pad_file_at(fi) || fs.file_size(fi) <= 0)
            continue;
        const bool whole = std::size_t(i) < progress.size() && progress[std::size_t(i)] >= fs.file_size(fi);
        // [mine-614b] a file it does not want is covered when it has it whole: it serves its pieces
        const bool unwanted = std::size_t(i) < t.filePrio.size() && t.filePrio[std::size_t(i)] == lt::dont_download;
        if (unwanted ? !whole : (!whole && !finished))
            continue;
        const QString path = canonicalOf(QDir(save).filePath(filePathOf(fs, t.rec.names, i)));
        const QFileInfo info(path);
        if (!info.exists() || info.size() != fs.file_size(fi))
            continue;
        RowStamp st;
        st.size = info.size();
        st.mtimeMs = info.lastModified().toMSecsSinceEpoch();
        const QString dir = info.absolutePath();
        auto r = rootOfDir.find(dir);
        if (r == rootOfDir.end())
            r = rootOfDir.insert(dir, storageRootOf(path));
        st.root = *r;
        stamps.insert(path, st);
    }
    return stamps;
}

void Worker::rowlessChanged()
{
    if (m_rowlessFrozen)   // the file is kept as it is (loadRowless())
        return;
    m_rowlessDirty = true;
    if (m_rowlessFlushQueued)
        return;
    m_rowlessFlushQueued = true;
    QTimer::singleShot(kRowlessBatchMs, this, [this] {
        m_rowlessFlushQueued = false;
        flushRowless();
    });
}

// one synced write of every note; then the torrents noted since the last one run as rowless ones. A write that fails
// (a full disk) changes nothing: they stay the rows' torrents they were and it is tried again in 5 s
bool Worker::flushRowless()
{
    if (!m_rowlessDirty)
        return true;
    QJsonObject all;
    for (auto t = m_rowStamps.cbegin(); t != m_rowStamps.cend(); ++t) {
        QJsonArray files;
        for (auto it = t.value().cbegin(); it != t.value().cend(); ++it) {
            QJsonObject f{{QStringLiteral("path"), it.key()},
                          {QStringLiteral("size"), double(it.value().size)},
                          {QStringLiteral("mtime"), double(it.value().mtimeMs)},
                          {QStringLiteral("root"), it.value().root}};
            if (it.value().awaySinceMs > 0)
                f.insert(QStringLiteral("awaySince"), double(it.value().awaySinceMs));
            files.append(f);
        }
        all.insert(t.key(), QJsonObject{{QStringLiteral("files"), files}});
    }
    QString err;
    ++m_rowlessWrites;
    const bool ok = all.isEmpty() ? (!QFileInfo::exists(rowlessFile(m_dataDir)) || QFile::remove(rowlessFile(m_dataDir)))
                                  : writeFileAtomic(rowlessFile(m_dataDir),
                                                    QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("torrents"), all}}).toJson(QJsonDocument::Compact),
                                                    &err);
    if (!ok) {
        qCWarning(lcBt) << "cannot write the notes of the torrents without a row:" << err;
        if (!m_rowlessFlushQueued) {
            m_rowlessFlushQueued = true;
            QTimer::singleShot(5000, this, [this] {
                m_rowlessFlushQueued = false;
                flushRowless();
            });
        }
        return false;
    }
    m_rowlessDirty = false;
    const QSet<QString> now = std::exchange(m_rowlessPending, {});
    for (const QString &id : now)
        applyRowless(id);
    return true;
}

// [seed-611] the reviewer's third finding: without a row nothing in the window shows what a torrent gives, so it gives
// only while EVERY file it covers (each complete wanted file with bytes, as noted when the row went) is in the library's
// last list: a file never in the list is not shared. "?": it covers nothing that is noted (it waits, it is not ended)
QString Worker::rowlessUnshared(const Torrent &t) const
{
    const auto st = m_rowStamps.constFind(t.id);
    if (st == m_rowStamps.cend() || st->isEmpty())
        return QStringLiteral("?");
    for (auto it = st->cbegin(); it != st->cend(); ++it)
        // an empty file is never listed (a note of a test build); [mine-614b] one a download of OctoMX holds (the row that
        // takes it back) is not unshared
        if (it->size > 0 && !m_sharedPaths.contains(it.key()) && !m_heldPaths.contains(it.key()))
            return it.key();
    return QString();
}

bool Worker::rowlessMayRun(const Torrent &t) const
{
    return m_haveSharing && !m_offlineSeeds.contains(t.id) && rowlessUnshared(t).isEmpty();
}

void Worker::keepWithoutRow(const QString &id, quint64 seq)
{
    if (seq)
        m_noRowWordSeq.insert(id, seq);
    Torrent *t = find(id);
    if (defer(t, [this, id] { keepWithoutRow(id); }))
        return;
    if (m_rowlessPending.contains(id))   // noted already: applyRowless settles it
        return;
    if (!t || t->removing || librarySeed(*t) || t->rec.noRow) {
        noRowSettled(id);
        return;
    }
    if (t->swap.step != Torrent::Swap::None) {   // [frag-611] a drop of files runs: it ends first (no engine deletes then)
        swapRowGoes(*t);
        return;
    }
    if (m_rowlessFrozen) {   // its note could not be kept (BtPlugin::keepWithoutRow says no before this)
        qCInfo(lcBt) << "torrent" << id << "cannot be noted without its row now: it leaves with its row";
        removeTorrent(id, false);
        noRowSettled(id);
        return;
    }
    const QMap<QString, RowStamp> stamps = stampsNow(*t);
    if (stamps.isEmpty()) {   // none of its files is on the disk complete now: nothing to give, it leaves
        qCInfo(lcBt) << "torrent" << id << "has no complete file on the disk: it leaves with its row";
        t->rec.noRow = true;      // its part file goes with it (removeTorrent)
        removeTorrent(id, false);
        noRowSettled(id);
        return;
    }
    // first its note on the disk (flushRowless, with the others that go now), then it runs as a rowless torrent
    m_rowStamps.insert(id, stamps);
    m_rowlessPending.insert(id);
    rowlessChanged();
    refreshSoon(id);
}

// [mine-614e] the snapshots posted from now on show what the worker made of the plugin's last word on the row
void Worker::noRowSettled(const QString &id)
{
    if (const quint64 seq = m_noRowWordSeq.take(id))
        post([sink = m_sink, id, seq] { sink->wNoRowSettled(id, seq); });
}

void Worker::applyRowless(const QString &id)
{
    Torrent *t = find(id);
    if (!t || t->removing || !m_rowStamps.contains(id)) {
        noRowSettled(id);
        return;
    }
    t->rec.noRow = true;
    noRowSettled(id);
    const bool priv = t->ti && t->ti->priv();
    qCInfo(lcBt) << "torrent" << id << "stays without its row:" << m_rowStamps.value(id).size() << "files" << (priv ? "(private)" : "");
    if (t->inSession) {
        t->h.unset_flags(lt::torrent_flags::auto_managed);
        t->h.set_flags(lt::torrent_flags::disable_lsd | lt::torrent_flags::disable_dht);
        if (!priv)
            libDhtJoin(*t);
        const bool queued = (t->st.flags & lt::torrent_flags::paused) && (t->st.flags & lt::torrent_flags::auto_managed);
        if (queued && m_cfg.seedCompleted && !t->rec.seedLimitReached && !t->rec.seedPaused && !t->rec.notShared)
            runAgain(*t);
        // no resume data written for it: its note gives these flags at every start (restoreRecord, the add alert)
    }
    refreshSoon(id);
}

QList<int> Worker::foreignFiles(const QString &id, const QList<int> &indexes)
{
    QList<int> out;
    Torrent *t = find(id);
    const bool known = t && !t->removing && t->ti && t->ti->is_valid();
    const QString save = !known ? QString() : !t->rec.savePath.isEmpty() ? t->rec.savePath : QString::fromStdString(t->st.save_path);
    for (int i : indexes) {
        if (!known || save.isEmpty() || i < 0 || i >= t->ti->num_files()) {
            out << i;
            continue;
        }
        const QString path = QDir(save).filePath(filePathOf(t->ti->layout(), t->rec.names, i));
        if (!QFileInfo::exists(path))
            continue;   // nothing there to write over
        const QVariantMap origin = t->rec.origins.value(i);
        if (origin.isEmpty() || !FileIdentity::fromVariant(origin).sameFile(fileIdentityOf(path)))
            out << i;
    }
    return out;
}

// [own2-612] TorrentBackend::fileOrigins: the pieces it has and the blocks being written or written (writtenProgress:
// a block only asked of a peer may never come, and nothing of it is in the file), and the noted origins
TorrentBackend::FileOrigins Worker::fileOrigins(const QString &id)
{
    TorrentBackend::FileOrigins out;
    Torrent *t = find(id);
    if (!t || t->removing || !t->ti || !t->ti->is_valid() || !t->h.is_valid())
        return out;
    out.known = true;
    out.origins = t->rec.origins;
    std::vector<std::int64_t> fp;
    writtenProgress(*t, fp);
    out.written.reserve(qsizetype(fp.size()));
    for (std::int64_t v : fp) out.written << qint64(v);
    return out;
}

void Worker::wantLeftWord(const QString &id)
{
    if (Torrent *t = find(id))
        t->wantWord = true;
}

// [own2-612] TorrentBackend::leftWord, as removeTorrent takes the torrent out of the session: paused first, so no peer
// sends it a block any more (the handle's calls run in order on libtorrent's thread: the count below comes after the
// pause), then counted as fileOrigins counts (blocks being written are on the disk before its files are let go). Of a
// file it does not want what it wrote is in its .parts file: 0
void Worker::takeLeftWord(Torrent &t)
{
    TorrentBackend::FileOrigins out;
    if (t.ti && t.ti->is_valid() && t.h.is_valid()) {
        t.h.unset_flags(lt::torrent_flags::auto_managed);
        t.h.pause();
        std::vector<std::int64_t> fp;
        writtenProgress(t, fp);
        const std::vector<lt::download_priority_t> prio = t.h.get_file_priorities();
        out.known = true;
        out.origins = t.rec.origins;
        out.savePath = QString::fromStdString(t.h.status(lt::torrent_handle::query_save_path).save_path);
        out.written.reserve(qsizetype(fp.size()));
        for (std::size_t i = 0; i < fp.size(); ++i)
            out.written << (i < prio.size() && prio[i] == lt::dont_download ? 0 : qint64(fp[i]));
    }
    post([sink = m_sink, id = t.id, out] { sink->wLeftWord(id, out); });
}

void Worker::takeRowBack(const QString &id, quint64 seq)
{
    if (seq)
        m_noRowWordSeq.insert(id, seq);
    Torrent *t = find(id);
    // one held without its row (its files not shared, or the shared list not come yet) is not in the session: kept
    // for later, the call would wait as long as it is held, and the row's torrent with it. It is taken now (below)
    const bool heldRowless = t && t->later && !t->removing && t->rec.noRow;
    if (!heldRowless && defer(t, [this, id] { takeRowBack(id); }))
        return;
    if (t && m_rowlessPending.remove(id)) {   // not on the disk yet: it never ran without its row
        m_rowStamps.remove(id);
        rowlessChanged();
        qCInfo(lcBt) << "torrent" << id << "has its row again";
        noRowSettled(id);
        refreshSoon(id);
        return;
    }
    if (!t || t->removing || !t->rec.noRow) {
        noRowSettled(id);
        return;
    }
    t->rec.noRow = false;
    noRowSettled(id);
    m_rowStamps.remove(id);
    rowlessChanged();   // a row with a note left by a crash: the row wins (the engine takes the row back)
    qCInfo(lcBt) << "torrent" << id << "has its row again";
    if (t->later) {   // held while its files were not shared: as a row's torrent, in the session, paused
        t->later->flags = (t->later->flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed;
        releaseTorrent(id);
        return;
    }
    if (t->inSession) {
        t->h.unset_flags(lt::torrent_flags::disable_lsd | lt::torrent_flags::disable_dht);
        if (!(t->st.flags & lt::torrent_flags::paused))
            t->h.set_flags(lt::torrent_flags::auto_managed);
        t->resumeDirty = true;
    }
    refreshSoon(id);
}

// a covered file deleted or changed: the torrent can never give that file again, it ends (its files stay where they
// are; its part file goes with it, Worker::removeTorrent). A torrent the plugin lists in m_offlineSeeds has a file in a
// shared folder that is away (the library keeps those, #47 B6): it waits. A file away that the library does not know
// of: it waits 90 days from when it was first seen away (saved in the note)
void Worker::checkRowless()
{
    QStringList ends;
    const qint64 now = profileNow();   // [audit-611] awaySince and kAwayMaxMs are times of the profile's clock
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (!t.rec.noRow || t.removing || m_offlineSeeds.contains(kv.first))
            continue;
        auto st = m_rowStamps.find(kv.first);
        if (st == m_rowStamps.end())
            continue;
        bool noteChanged = false, end = false;
        for (auto it = st->begin(); it != st->end() && !end; ++it) {
            FileFate fate = fileFate(it.key(), it.value().size, it.value().mtimeMs, it.value().root);
            if (fate == FileFate::Away) {
                if (it.value().awaySinceMs <= 0 || it.value().awaySinceMs > now + ProfileClock::kFutureSlackMs) {   // (from another clock: anew)
                    it.value().awaySinceMs = now;
                    noteChanged = true;
                    qCInfo(lcBt) << "torrent" << kv.first << "without its row: the drive of" << userText(QFileInfo(it.key()).fileName())
                                 << "is not there, it waits for it at most 90 days";
                } else if (profileAge(it.value().awaySinceMs) > kAwayMaxMs) {
                    fate = FileFate::Deleted;
                }
            } else if (it.value().awaySinceMs > 0) {
                it.value().awaySinceMs = 0;
                noteChanged = true;
            }
            if (fate == FileFate::Deleted || fate == FileFate::Changed) {
                qCInfo(lcBt) << "torrent" << kv.first << "without its row ends:" << userText(QFileInfo(it.key()).fileName())
                             << (fate == FileFate::Changed ? "was changed" : "was deleted");
                post([sink = m_sink, id = kv.first, path = it.key()] { sink->wRowlessEnded(id, path); });
                end = true;
            }
        }
        if (end)
            ends << kv.first;
        else if (noteChanged)
            rowlessChanged();
    }
    for (const QString &id : std::as_const(ends)) {
        if (const Torrent *t = find(id); t && t->later) {   // never in this session: libtorrent cannot take its part file
            const QString save = QString::fromStdString(t->later->save_path);
            QFile::remove(QDir(save.isEmpty() ? t->rec.savePath : save).filePath(QLatin1Char('.') + id + QStringLiteral(".parts")));
        }
        endUploads(id, MX_TT("Stopped: the file is no longer shared"));
        removeTorrent(id, false);
    }
}

// applySharing(): a torrent without its row held since the start because its files were not shared
bool Worker::rowlessHeld(Torrent &t, QStringList *back)
{
    if (!(t.later && t.rec.noRow && t.rec.notShared && !t.removing))
        return false;
    m_unsharedFile.remove(t.id);
    if (const QString p = rowlessUnshared(t); !p.isEmpty() && p != QLatin1String("?"))
        m_unsharedFile.insert(t.id, p);
    if (rowlessMayRun(t))
        back->append(t.id);
    return true;
}

void Worker::releaseRowless(const QStringList &ids)
{
    for (const QString &id : ids) {
        Torrent *t = find(id);
        if (!t || !t->later)
            continue;
        t->rec.notShared = false;
        persistRecord(*t);
        if (m_cfg.seedCompleted && !t->rec.seedPaused && !t->rec.seedLimitReached)
            t->later->flags &= ~(lt::torrent_flags::paused | lt::torrent_flags::auto_managed);
        qCInfo(lcBt) << "torrent" << id << "without its row seeds again: its files are shared again";
        releaseTorrent(id);
    }
}

// ------------------------------------------------------------------------------------------------ plugin
bool BtPlugin::keepWithoutRow(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->keepWithoutRow(id);
    auto it = m_snap.find(id);
    if (it == m_snap.end() || !it->seededPath.isEmpty() || !it->hasMetadata || !it->finished || !m_haveShared
        || (m_worker && m_worker->rowlessFrozen()))
        return false;
    // [seed-611] only while EVERY complete wanted file with bytes is offered on BitTorrent now (until step 4: a file
    // the user does not share must not be given by a torrent nobody sees). Empty files are never listed and give
    // nothing; pad files are not in the snapshot
    QStringList shared;
    QString unshared;
    const QDir dir(it->savePath);
    for (const TorrentFile &tf : std::as_const(it->files)) {
        // [mine-614b] a file it does not want but has whole is served too: it counts as a wanted one
        if (tf.size <= 0 || padFile(tf) || (tf.priority <= 0 && tf.done < tf.size))
            continue;
        const QString p = QDir::cleanPath(dir.filePath(QDir::fromNativeSeparators(tf.path)));
        if (tf.done >= tf.size && sharedOnBitTorrent(p))
            shared << p;
        else if (unshared.isEmpty())
            unshared = p;
    }
    if (!unshared.isEmpty() && !shared.isEmpty()) {   // the user may expect it to go on: Shared Files says why it did not
        noteEndedWithRow(shared, unshared);
        qCInfo(lcBt) << "torrent" << id << "leaves with its row:" << userText(QFileInfo(unshared).fileName()) << "of it is not shared";
    }
    if (shared.isEmpty() || !unshared.isEmpty())
        return false;
    it->noRow = true;
    const quint64 seq = ++m_noRowSeq;   // [mine-614e] kept in its snapshot until the worker has settled it
    m_noRowWord.insert(id, {seq, true});
    ownFilesChanged();
    Worker *w = m_worker;
    toWorker([w, id, seq] { w->keepWithoutRow(id, seq); });
    noteChanged(id);
    return true;
}

// [seed-611] the shared files of a torrent that ended with its row because another file of it was not shared: Shared
// Files says so (PublishReason::BtEndedWithRow). <dataDir>/ended-with-row.json, {"v":1,"files":[{path, other, folderOff,
// size, mtime, root}]}. An entry explains, it restricts nothing: it goes when its file is deleted or changed, or when a
// torrent in the session has the file again
namespace {
QString endedWithRowFile(const QString &dataDir) { return dataDir + QStringLiteral("/ended-with-row.json"); }
} // namespace

void BtPlugin::loadEndedWithRow()
{
    if (std::exchange(m_endedLoaded, true))
        return;
    ReadState state = ReadState::Read;
    const QByteArray bytes = readWhole(endedWithRowFile(m_dataDir), &state);
    const QJsonDocument doc = QJsonDocument::fromJson(bytes);
    if (state == ReadState::Unreadable || (doc.isObject() && doc.object().value(QStringLiteral("v")).toInt(1) > 1)) {
        m_endedFrozen = true;   // kept as it is (it only explains: nothing waits for it)
        return;
    }
    if (state != ReadState::Read)
        return;
    if (!doc.isObject()) {   // damaged: the explanations are lost, the file is written anew with the next one
        qCWarning(lcBt) << "the explanations of torrents that ended with their rows are damaged: they are dropped";
        return;
    }
    for (const QJsonValue &v : doc.object().value(QStringLiteral("files")).toArray()) {
        const QJsonObject o = v.toObject();
        EndedWithRow e;
        e.other = o.value(QStringLiteral("other")).toString();
        e.folderOff = o.value(QStringLiteral("folderOff")).toBool();
        e.size = qint64(o.value(QStringLiteral("size")).toDouble(-1));
        e.mtimeMs = qint64(o.value(QStringLiteral("mtime")).toDouble());
        e.root = o.value(QStringLiteral("root")).toString();
        const QString p = o.value(QStringLiteral("path")).toString();
        if (!p.isEmpty() && e.size >= 0)
            m_endedWithRow.insert(p, e);
    }
}

void BtPlugin::saveEndedWithRow()
{
    if (m_endedFrozen || m_dataDir.isEmpty())
        return;
    QJsonArray a;
    for (auto it = m_endedWithRow.cbegin(); it != m_endedWithRow.cend(); ++it)
        a.append(QJsonObject{{QStringLiteral("path"), it.key()}, {QStringLiteral("other"), it->other},
                             {QStringLiteral("folderOff"), it->folderOff}, {QStringLiteral("size"), double(it->size)},
                             {QStringLiteral("mtime"), double(it->mtimeMs)}, {QStringLiteral("root"), it->root}});
    if (a.isEmpty()) {
        QFile::remove(endedWithRowFile(m_dataDir));
        return;
    }
    // it explains only: not worth a sync, but never cut: a temporary file beside it, then a rename over it (a stop leaves
    // the old file or the new one, at worst the temporary file, which Worker::cleanStrays removes at the next start)
    const QString path = endedWithRowFile(m_dataDir);
    QDir().mkpath(m_dataDir);
    const QByteArray data = QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("files"), a}}).toJson(QJsonDocument::Compact);
    QString tmpPath;
    {   // the object ends before the rename: QTemporaryFile::close() keeps the file open, and Windows renames no open file
        QTemporaryFile tmp(path + QStringLiteral(".XXXXXX"));
        tmp.setAutoRemove(false);
        if (!tmp.open() || tmp.write(data) != data.size() || !tmp.flush()) {
            qCWarning(lcBt) << "the explanations of torrents that ended with their rows could not be written:" << tmp.errorString();
            tmp.remove();
            return;
        }
        tmpPath = tmp.fileName();
    }
    std::error_code ec;   // replaces the file at once (POSIX rename; MoveFileExW with MOVEFILE_REPLACE_EXISTING on Windows)
    std::filesystem::rename(std::filesystem::path(QDir::toNativeSeparators(tmpPath).toStdWString()),
                            std::filesystem::path(QDir::toNativeSeparators(path).toStdWString()), ec);
    if (ec) {
        qCWarning(lcBt) << "the explanations of torrents that ended with their rows could not be written:" << QString::fromStdString(ec.message());
        QFile::remove(tmpPath);
    }
}

void BtPlugin::noteEndedWithRow(const QStringList &shared, const QString &unshared)
{
    loadEndedWithRow();
    for (const QString &p : shared) {
        const QString c = canonicalOf(p);
        const QFileInfo fi(c);
        EndedWithRow e;
        e.other = QFileInfo(unshared).fileName();
        e.folderOff = offByFolder(unshared) || offByFolder(canonicalOf(unshared));
        e.size = fi.size();
        e.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
        e.root = storageRootOf(c);
        m_endedWithRow.insert(c, e);
    }
    saveEndedWithRow();
}

// setSharedFiles: an entry whose file was deleted or changed, or that a torrent of the session has again, goes
void BtPlugin::sweepEndedWithRow()
{
    loadEndedWithRow();
    bool changed = false;
    for (auto it = m_endedWithRow.begin(); it != m_endedWithRow.end();) {
        const FileFate fate = fileFate(it.key(), it->size, it->mtimeMs, it->root);
        if (fate == FileFate::Deleted || fate == FileFate::Changed || !coveringTorrent(it.key(), -1).isEmpty()) {
            it = m_endedWithRow.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed)
        saveEndedWithRow();
}

void BtPlugin::afterSessionThread(std::function<void()> fn)
{
    QObject *back = this;
    toWorker([back, fn] { QMetaObject::invokeMethod(back, fn, Qt::QueuedConnection); });
}

void BtPlugin::removeLeftPartFiles(const QStringList &folders, const QStringList &infoHashes)
{
    QStringList gone;
    for (const QString &h : infoHashes)
        if (!holdsTorrent(h.toLower()))
            gone << h.toLower();
    if (gone.isEmpty() || folders.isEmpty())
        return;
    Worker *w = m_worker;
    toWorker([w, folders, gone] { w->removeLeftPartFiles(folders, gone); });
}

// every torrent the worker has is in m_snap from init() on (those held out of the session and the library seeds still
// to come at the start included), on the side that has it
bool BtPlugin::holdsTorrent(const QString &id) const
{
    return m_snap.contains(id) || (m_hidden && m_hidden->m_snap.contains(id));
}

bool BtPlugin::takeRowBack(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->takeRowBack(id);
    auto it = m_snap.find(id);
    if (it == m_snap.end() || !it->noRow)
        return false;
    it->noRow = false;
    const quint64 seq = ++m_noRowSeq;   // [mine-614e] see keepWithoutRow
    m_noRowWord.insert(id, {seq, false});
    Worker *w = m_worker;
    toWorker([w, id, seq] { w->takeRowBack(id, seq); });
    noteChanged(id);
    return true;
}

// [seed-611] TorrentBackend::foreignFiles: the session's thread knows the origins (Record::origins)
QList<int> BtPlugin::foreignFiles(const QString &id, const QList<int> &indexes)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->foreignFiles(id, indexes);
    QList<int> out = indexes;   // not answered (offline, no session): every one counts as somebody else's
    Worker *w = m_worker;
    if (w && !indexes.isEmpty() && w->thread() == QThread::currentThread())
        out = w->foreignFiles(id, indexes);
    else if (w && !indexes.isEmpty())
        QMetaObject::invokeMethod(w, [w, id, indexes, &out] { out = w->foreignFiles(id, indexes); }, Qt::BlockingQueuedConnection);
    return out;
}

// [own2-612] TorrentBackend::fileOrigins: as foreignFiles, from the session's thread (no look at the disk there)
TorrentBackend::FileOrigins BtPlugin::fileOrigins(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->fileOrigins(id);
    FileOrigins out;
    Worker *w = m_worker;
    if (w && w->thread() == QThread::currentThread())
        out = w->fileOrigins(id);
    else if (w)
        QMetaObject::invokeMethod(w, [w, id, &out] { out = w->fileOrigins(id); }, Qt::BlockingQueuedConnection);
    return out;
}

// [own2-612] TorrentBackend::wantLeftWord: before removeTorrent's own post to the worker (they run in order)
void BtPlugin::wantLeftWord(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->wantLeftWord(id);
    if (Worker *w = m_worker)
        toWorker([w, id] { w->wantLeftWord(id); });
}

TorrentBackend::FileOrigins BtPlugin::leftWord(const QString &id)
{
    if (m_leftWords.contains(id))
        return m_leftWords.take(id);
    return m_hidden ? m_hidden->leftWord(id) : FileOrigins();   // [i2p-1] it left that session
}

// THE question "is this file offered on BitTorrent", asked where a row is removed with its files kept and wherever a
// torrent's file is looked at: the library's last list, as setSharedFiles took it, without the files of a folder
// switched off for BitTorrent ([net-611] G4: the core leaves them out, G1, and setSharedFiles judges every file by the
// library's folders, as they are spelled there and canonical). The paths the session gets (applySharing) are the same
// set, so both answer alike. A path as the library spells it, or as the torrent does
bool BtPlugin::sharedOnBitTorrent(const QString &path) const
{
    if (m_canon.contains(path))
        return m_sharedCanon.contains(m_canon.value(path));
    return m_sharedCanon.contains(path) || m_sharedCanon.contains(canonicalOf(path));
}

void BtPlugin::buildOwnFiles() const
{
    if (m_ownBuilt.isValid() && m_ownBuilt.elapsed() < m_ownMaxAgeMs)
        return;
    m_ownFiles.clear();
    m_ownSizes.clear();
    m_heldFiles.clear();
    m_heldSizes.clear();
    // [mine-614b] two torrents with a file at the same path: the one that runs, then the smaller id (not the order of
    // the hash, which may differ from one build of the list to the next)
    QHash<QString, bool> stopped;
    const auto put = [&stopped](QHash<QString, QString> &files, QHash<QString, qint64> &sizes, const QString &p,
                                const QString &id, bool idStopped, qint64 size) {
        stopped.insert(id, idStopped);
        if (const auto old = files.constFind(p); old != files.cend()) {
            const bool oldStopped = stopped.value(old.value());
            if (oldStopped != idStopped ? idStopped : old.value() < id) return;
        }
        files.insert(p, id);
        sizes.insert(p, size);
    };
    for (const BtPlugin *side : {static_cast<const BtPlugin *>(this), static_cast<const BtPlugin *>(m_hidden)}) {
        if (!side) continue;
        for (auto it = side->m_snap.cbegin(); it != side->m_snap.cend(); ++it) {
            const TorrentSnapshot &sn = it.value();
            if (!sn.seededPath.isEmpty() || !sn.hasMetadata) continue;   // library seeds: m_seeds
            const QDir dir(sn.savePath);
            const bool runs = !sn.paused && sn.notSeeding.isEmpty();
            for (const TorrentFile &tf : sn.files)
                if (tf.priority > 0)
                    put(m_ownFiles, m_ownSizes, QDir::cleanPath(dir.filePath(QDir::fromNativeSeparators(tf.path))), it.key(), !runs, tf.size);
                else if (tf.size > 0 && tf.done >= tf.size && !padFile(tf))   // [mine-614] done counts whole pieces it has
                    put(m_heldFiles, m_heldSizes, QDir::cleanPath(dir.filePath(QDir::fromNativeSeparators(tf.path))), it.key(), !runs, tf.size);
        }
    }
    m_ownBuilt.start();
}

// the torrent in the session (not a library seed) that has this file, wanted, at this size (size < 0: any). The
// torrent's spelling of the path is looked up as the library lists the file and as its canonical path (publishInfo)
QString BtPlugin::coveringTorrent(const QString &canonPath, qint64 size, const QString &asListed) const
{
    buildOwnFiles();
    QString key = QDir::cleanPath(asListed.isEmpty() ? canonPath : asListed);
    QString id = m_ownFiles.value(key);
    if (id.isEmpty()) {
        key = canonPath;
        id = m_ownFiles.value(key);
    }
    if (id.isEmpty() || (size >= 0 && m_ownSizes.value(key, -1) != size))
        return QString();
    return id;
}

// {"v":1,"files":[{"path","size","mtime","root","torrent","identity":{...}}]}. The file is there and cannot be read, is
// damaged or of a later version: m_privateFrozen (see bt_plugin_impl.h)
void BtPlugin::loadPrivateOrigins()
{
    if (m_privateLoaded)
        return;
    m_privateLoaded = true;
    ReadState state = ReadState::Read;
    const QByteArray bytes = readWhole(privateOriginsFile(m_dataDir), &state);
    if (state == ReadState::Absent)
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes);
    if (state == ReadState::Unreadable || !doc.isObject() || doc.object().value(QStringLiteral("v")).toInt(1) > 1) {
        m_privateFrozen = true;
        qCWarning(lcBt) << "the files of private torrents"
                        << (state == ReadState::Unreadable ? "cannot be read now" : !doc.isObject() ? "are damaged" : "are of a later version")
                        << ": kept as they are, no shared file is seeded as a torrent of OctoMX";
        return;
    }
    for (const QJsonValue &v : doc.object().value(QStringLiteral("files")).toArray()) {
        const QJsonObject o = v.toObject();
        PrivateOrigin po;
        po.size = qint64(o.value(QStringLiteral("size")).toDouble(-1));
        po.mtimeMs = qint64(o.value(QStringLiteral("mtime")).toDouble());
        po.infoHash = o.value(QStringLiteral("torrent")).toString();
        po.root = o.value(QStringLiteral("root")).toString();
        po.ident = FileIdentity::fromVariant(o.value(QStringLiteral("identity")).toObject().toVariantMap());
        const QString p = o.value(QStringLiteral("path")).toString();
        if (!p.isEmpty() && po.size >= 0)
            m_privateOrigins.insert(p, po);
    }
    indexPrivateOrigins();
}

void BtPlugin::indexPrivateOrigins()
{
    m_privateBySize.clear();
    for (auto it = m_privateOrigins.cbegin(); it != m_privateOrigins.cend(); ++it)
        m_privateBySize.insert(it->size, it.key());
}

bool BtPlugin::savePrivateOrigins() const
{
    if (m_privateFrozen)   // kept as it is (the notes of this session are in memory: the library seeds nothing anyway)
        return true;
    QJsonArray a;
    for (auto it = m_privateOrigins.cbegin(); it != m_privateOrigins.cend(); ++it) {
        QJsonObject f{{QStringLiteral("path"), it.key()},
                      {QStringLiteral("size"), double(it.value().size)},
                      {QStringLiteral("mtime"), double(it.value().mtimeMs)},
                      {QStringLiteral("root"), it.value().root},
                      {QStringLiteral("torrent"), it.value().infoHash}};
        if (it.value().ident.known)
            f.insert(QStringLiteral("identity"), QJsonObject::fromVariantMap(it.value().ident.toVariant()));
        a.append(f);
    }
    if (a.isEmpty())   // nothing to keep: no file
        return !QFileInfo::exists(privateOriginsFile(m_dataDir)) || QFile::remove(privateOriginsFile(m_dataDir));
    QString err;
    if (writeFileAtomic(privateOriginsFile(m_dataDir), QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("files"), a}}).toJson(), &err))
        return true;
    qCWarning(lcBt) << "cannot write the files of private torrents:" << err;
    return false;
}

void BtPlugin::privateOriginsChanged()
{
    indexPrivateOrigins();
    m_privateDirty = true;
    if (std::exchange(m_privateFlushQueued, true))
        return;
    QTimer::singleShot(0, this, [this] {
        m_privateFlushQueued = false;
        flushPrivateOrigins();
    });
}

// the notes first, synced; then the removals of the private torrents they are for (a crash between: the torrent is
// still there at the next start and covers its files). A write that fails holds them and is tried again in 5 s
void BtPlugin::flushPrivateOrigins()
{
    if (m_privateDirty && !savePrivateOrigins()) {
        if (!std::exchange(m_privateFlushQueued, true))
            QTimer::singleShot(5000, this, [this] {
                m_privateFlushQueued = false;
                flushPrivateOrigins();
            });
        return;
    }
    m_privateDirty = false;
    const QList<std::function<void()>> then = std::exchange(m_afterPrivateSave, {});
    for (const auto &fn : then)
        fn();
}

// a private torrent leaves the session and its files stay: each complete file is noted as it is now, with its identity
bool BtPlugin::notePrivateOrigin(const TorrentSnapshot &sn)
{
    const QString skip = m_rowlessEnded.take(sn.id);   // changed or deleted: not the torrent's file any more
    if (!sn.isPrivate || !sn.hasMetadata || !sn.seededPath.isEmpty() || m_dataDir.isEmpty())
        return false;
    loadPrivateOrigins();
    const QDir dir(sn.savePath);
    int n = 0;
    for (const TorrentFile &tf : sn.files) {
        if (tf.priority <= 0 || tf.done < tf.size || tf.size <= 0)
            continue;
        const QFileInfo fi(dir.filePath(QDir::fromNativeSeparators(tf.path)));
        if (!fi.exists() || fi.size() != tf.size || canonicalOf(fi.absoluteFilePath()) == skip)
            continue;
        const QString c = canonicalOf(fi.absoluteFilePath());
        PrivateOrigin po;
        po.size = fi.size();
        po.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
        po.infoHash = sn.id;
        po.root = storageRootOf(c);
        po.ident = fileIdentityOf(c);
        m_privateOrigins.insert(c, po);
        ++n;
    }
    if (n == 0)
        return false;
    qCInfo(lcBt) << "private torrent" << sn.id << "left the session:" << n << "of its files are never offered with a torrent of OctoMX";
    privateOriginsChanged();
    return true;
}

namespace {
// the same time, as a copy keeps it: within 2 s (FAT keeps 2 s steps), or one hour off (FAT and summer time)
bool sameTimeAsCopy(qint64 a, qint64 b)
{
    const qint64 d = qAbs(a - b);
    return d <= 2000 || qAbs(d - 3600000) <= 2000;
}
} // namespace

// the entry that is this file under another name: the same identity (renamed, moved on its drive, a hard link), or
// the same size and time (a copy, one restored or on another drive: a hint, enough to say no; a false "no" costs only
// a seed of the library). Only entries of the file's size are looked at (most files: one hash lookup, no disk access)
QString BtPlugin::privateMatch(const QString &canonPath, qint64 size) const
{
    if (m_privateBySize.isEmpty())
        return QString();
    if (size < 0)
        size = QFileInfo(canonPath).size();
    const QStringList same = m_privateBySize.values(size);
    if (same.isEmpty())
        return QString();
    const FileIdentity id = fileIdentityOf(canonPath);
    const qint64 mtime = QFileInfo(canonPath).lastModified().toMSecsSinceEpoch();
    for (const QString &p : same) {
        const PrivateOrigin &po = m_privateOrigins[p];
        if ((id.known && po.ident.sameFile(id)) || sameTimeAsCopy(po.mtimeMs, mtime))
            return p;
    }
    return QString();
}

// a file of a private torrent that left the session (entries end only in sweepPrivateOrigins, when their file is gone)
bool BtPlugin::privateOrigin(const QString &canonPath, qint64 size) const
{
    // [net-611] the I2P session notes its private torrents itself: their files are not seeded openly either
    if (m_hidden && m_hidden->privateOrigin(canonPath, size))
        return true;
    const_cast<BtPlugin *>(this)->loadPrivateOrigins();
    if (m_privateOrigins.isEmpty())
        return false;
    if (m_privateOrigins.contains(canonPath))
        return true;
    const QString was = privateMatch(canonPath, size);
    if (was.isEmpty())
        return false;
    if (!std::exchange(m_privateMatchLogged, true))   // asked at every list of the library: said once
        qCInfo(lcBt) << "a shared file is a file of a private torrent under another name or a copy of it: it is not seeded as a torrent of OctoMX";
    return true;
}

// every entry, at each list of the library: one whose file was deleted (mx::fileFate: its folder was listed and does
// not name it) goes, unless a shared file of its size is it under another name (the entry follows it there). Changed
// or away: it stays (it restricts; no end by time)
void BtPlugin::sweepPrivateOrigins(const QHash<QString, qint64> &sharedSizes)
{
    loadPrivateOrigins();
    if (m_privateOrigins.isEmpty())
        return;
    QMultiHash<qint64, QString> bySize;   // the shared files of the sizes of the entries
    for (auto it = sharedSizes.cbegin(); it != sharedSizes.cend(); ++it)
        if (m_privateBySize.contains(it.value()))
            bySize.insert(it.value(), it.key());
    int gone = 0, followed = 0;
    QHash<QString, PrivateOrigin> moved;
    for (auto it = m_privateOrigins.begin(); it != m_privateOrigins.end();) {
        if (fileFate(it.key(), it->size, it->mtimeMs, it->root) != FileFate::Deleted) {
            ++it;
            continue;
        }
        QString now;
        for (const QString &c : bySize.values(it->size)) {
            if (m_privateOrigins.contains(c) || moved.contains(c))
                continue;
            const FileIdentity id = fileIdentityOf(c);
            if ((id.known && it->ident.sameFile(id)) || sameTimeAsCopy(it->mtimeMs, QFileInfo(c).lastModified().toMSecsSinceEpoch())) {
                now = c;
                break;
            }
        }
        if (!now.isEmpty()) {
            PrivateOrigin po = it.value();
            po.root = storageRootOf(now);
            po.mtimeMs = QFileInfo(now).lastModified().toMSecsSinceEpoch();
            moved.insert(now, po);
            ++followed;
        } else {
            ++gone;
        }
        it = m_privateOrigins.erase(it);
    }
    for (auto it = moved.cbegin(); it != moved.cend(); ++it)
        m_privateOrigins.insert(it.key(), it.value());
    if (followed > 0)
        qCInfo(lcBt) << followed << "files of private torrents are shared under another name: still never seeded as a torrent of OctoMX";
    if (gone > 0)
        qCInfo(lcBt) << gone << "files of private torrents were deleted: no longer noted";
    if (gone + followed > 0)
        privateOriginsChanged();
}

} // namespace bt
} // namespace mx
