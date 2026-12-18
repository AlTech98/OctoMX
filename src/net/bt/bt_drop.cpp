// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [frag-611]: files of a torrent that go while it downloads (Worker::Torrent::Swap).
//
// libtorrent 2.1.3 cannot forget a piece it has while the torrent runs, and it cannot move a file it no longer wants into
// its part file. 6.10 deleted unticked files at the completion and then checked the whole torrent. Here, while it runs:
//   1. every piece that touches a file that goes is held at priority 0 (nothing more is written into those files); the
//      pieces it has across an edge of such a file are read (at most kSwapMemory at a time): the hash of each file's slice
//      for the engine's check of the file, and the bytes of those it shares with a wanted file into the sidecar
//      <id>.dropedges, synced. Not enough free space for it, or more than kSidecarMax: nothing happens now (the files go
//      at the completion, as before)
//   2. a flush, then resume data, edited: no piece that touches a file that goes is claimed (have, verified, unfinished,
//      v2 leaf hashes). A check of the edit (editProblem) looks once more that no claimed piece maps to such a file; if it
//      fails the edit is not used: the files are released as they are and the whole torrent is checked after the delete
//      (fullCheck, the safe way, as 6.10)
//   3. the record notes the drop (Record::drop, with a mark), then the edited resume data with the same mark is written,
//      both synced; then the torrent leaves the session (libtorrent closes its files) and comes back with it at once
//   4. the snapshot releases the files to the engine (dropReleased, a new dropSerial): its rules and its disposer delete
//      what may go; then (dropFilesDone) the pieces of the sidecar are written back with add_piece, which checks their
//      hash: their part of a gone file lands in the part file, the wanted file is whole again. When all are back the
//      holds end, the sidecar and the note go
// A crash: before the edited resume data is on the disk nothing has changed (the note without its mark in the resume
// data is dropped with the sidecar at the start). After it the next start takes the drop up where it stood (the release
// again, then the pieces of the sidecar). A drop with fullCheck that a crash cut: the whole torrent is checked at the
// start, then the pieces of the sidecar are written back.
// While the edges are away the snapshot shows them as had (they are in the wanted files, verified, and come back the
// same): the row, the library and the engine see no step back; peers do not see them until they are back.
#include "bt_worker.h"
#include "bt_rename.h"
#include "mx/durable_file.h"
#include "mx/file_identity.h"
#include "mx/file_names.h"
#include "mx/log_text.h"

#include <functional>

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRandomGenerator>
#include <QtCore/QStorageInfo>
#include <QtCore/QThread>

#include <libtorrent/alert_types.hpp>
#include <libtorrent/bdecode.hpp>
#include <libtorrent/bencode.hpp>
#include <libtorrent/hasher.hpp>
#include <libtorrent/peer_info.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/write_resume_data.hpp>

namespace mx {
namespace bt {

namespace {
constexpr qint64 kSwapMemory = 64LL << 20;        // edge pieces in memory at a time (read, and written back)
constexpr qint64 kSidecarMax = 2LL << 30;         // a larger sidecar: the files wait for the completion
constexpr qint64 kSpaceMargin = 256LL << 20;      // free space left beside the sidecar
constexpr qint64 kLateMax = 128LL << 20;          // [drop-612] late pieces read from the disk at most (the rest: the file stays)
constexpr qint64 kSwapEveryMs = 30000;            // at most once in 30 s per torrent (it closes every connection)
constexpr char kDropMarkKey[] = "octomx-drop";    // in the edited resume data: the drop of Record::drop it belongs to
constexpr char kSyncedKeyD[] = "octomx-synced";   // as writeResume() (bt_worker.cpp)

QString resumeFileD(const QString &dataDir, const QString &id) { return Worker::torrentsDir(dataDir) + QLatin1Char('/') + id + QStringLiteral(".fastresume"); }

bool isCheckingD(lt::torrent_status::state_t s)
{
    return s == lt::torrent_status::checking_files || s == lt::torrent_status::checking_resume_data;
}

std::pair<int, int> piecesOf(const lt::file_storage &fs, lt::file_index_t fi)
{
    const qint64 size = fs.file_size(fi);
    if (size <= 0) return {0, -1};
    return {static_cast<int>(fs.map_file(fi, 0, 1).piece), static_cast<int>(fs.map_file(fi, size - 1, 1).piece)};
}

QVariantList intList(const std::set<int> &s)
{
    QVariantList l;
    for (int i : s) l << i;
    return l;
}

std::set<int> intSet(const QVariant &v)
{
    std::set<int> s;
    for (const QVariant &x : v.toList()) s.insert(x.toInt());
    return s;
}

QVariantMap contentToVariant(const TorrentFileContent &c)
{
    QVariantList parts;
    for (const TorrentContentPart &p : c.parts)
        parts << QVariant(QVariantList{p.offset, p.length, QString::fromLatin1(p.sha1.toHex()), p.written});
    return {{QStringLiteral("i"), c.index}, {QStringLiteral("known"), c.known}, {QStringLiteral("parts"), parts},
            {QStringLiteral("origin"), c.origin}, {QStringLiteral("at"), c.at}};
}

TorrentFileContent contentFromVariant(const QVariantMap &m)
{
    TorrentFileContent c;
    c.index = m.value(QStringLiteral("i"), -1).toInt();
    c.known = m.value(QStringLiteral("known")).toBool();
    c.origin = m.value(QStringLiteral("origin")).toMap();
    c.at = m.value(QStringLiteral("at")).toString();
    for (const QVariant &v : m.value(QStringLiteral("parts")).toList()) {
        const QVariantList l = v.toList();
        if (l.size() != 4) {
            c.known = false;
            continue;
        }
        TorrentContentPart p;
        p.offset = l.at(0).toLongLong();
        p.length = l.at(1).toLongLong();
        p.sha1 = QByteArray::fromHex(l.at(2).toString().toLatin1());
        p.written = l.at(3).toBool();
        c.parts << p;
    }
    return c;
}

// [frag-611] what is wrong with an edited resume data: a piece it claims (have, verified, unfinished) that maps to a file
// that goes, a v2 leaf hash of such a file. Empty: nothing
QString editProblem(const lt::add_torrent_params &p, const lt::torrent_info &ti, const QSet<int> &going)
{
    const lt::file_storage &fs = ti.layout();
    auto touches = [&](lt::piece_index_t pi) {
        for (const lt::file_slice &s : fs.map_block(pi, 0, fs.piece_size(pi)))
            if (s.size > 0 && going.contains(static_cast<int>(s.file_index))) return true;
        return false;
    };
    for (lt::piece_index_t pi(0); pi < p.have_pieces.end_index() && pi < ti.end_piece(); ++pi)
        if (p.have_pieces[pi] && touches(pi)) return QStringLiteral("piece %1 claimed in a file that goes").arg(static_cast<int>(pi));
    for (lt::piece_index_t pi(0); pi < p.verified_pieces.end_index() && pi < ti.end_piece(); ++pi)
        if (p.verified_pieces[pi] && touches(pi)) return QStringLiteral("piece %1 verified in a file that goes").arg(static_cast<int>(pi));
    for (const auto &u : p.unfinished_pieces)
        if (u.first < ti.end_piece() && touches(u.first)) return QStringLiteral("blocks of piece %1 kept in a file that goes").arg(static_cast<int>(u.first));
    for (int f : going)
        if (f < int(p.verified_leaf_hashes.size()) && p.verified_leaf_hashes[lt::file_index_t(f)].count() > 0)
            return QStringLiteral("leaf hashes kept of a file that goes");
    return {};
}
} // namespace

qint64 Worker::newDropSerial()
{
    static qint64 last = 0;
    last = qMax(last + 1, QDateTime::currentMSecsSinceEpoch());
    return last;
}

QString Worker::sidecarFile(const QString &id) const { return torrentsDir(m_dataDir) + QLatin1Char('/') + id + QStringLiteral(".dropedges"); }

QString Worker::dropMarkOf(const QByteArray &resume)
{
    lt::error_code ec;
    const lt::bdecode_node n = lt::bdecode(lt::span<char const>(resume.constData(), resume.size()), ec);
    if (ec || n.type() != lt::bdecode_node::dict_t) return {};
    return QString::fromStdString(std::string(n.dict_find_string_value(kDropMarkKey)));
}

// a sidecar whose record is gone or no longer notes a drop: nothing will ever read it
void Worker::dropStaleSidecars()
{
    const QDir d(torrentsDir(m_dataDir));
    for (const QString &fn : d.entryList({QStringLiteral("*.dropedges")}, QDir::Files)) {
        const QString id = QFileInfo(fn).completeBaseName();
        bool keep = false;
        QFile rf(d.filePath(id + QStringLiteral(".json")));
        if (rf.open(QIODevice::ReadOnly)) {
            const QVariantMap m = QJsonDocument::fromJson(rf.readAll()).object().toVariantMap();
            keep = !m.value(QStringLiteral("drop")).toMap().isEmpty();
        }
        if (keep) continue;
        QFile::remove(d.filePath(fn));
        qCInfo(lcBt) << "torrent" << id.left(8) << "a drop's sidecar without its note: removed";
    }
}

QString Worker::swapRefusal(const Torrent &t, const lt::torrent_status &st) const
{
    if (!t.ti || !t.inSession) return QStringLiteral("not in the session");
    if (t.ti->priv()) return QStringLiteral("a private torrent: at the completion");
    if (!t.ti->v1()) return QStringLiteral("no v1 hashes: at the completion");
    if (isCheckingD(st.state) || t.checkRunning) return QStringLiteral("being checked");
    if (t.renaming || t.naming > 0 || t.namesHeld || t.renamePending) return QStringLiteral("its files are being named or renamed");
    if (t.streamOn) return QStringLiteral("streamed or previewed");
    if (st.moving_storage) return QStringLiteral("being moved");
    if (!t.injected.empty() || !t.held.empty()) return QStringLiteral("pieces from other networks on their way");
    if (librarySeed(t) || !t.rec.seededPath.isEmpty()) return QStringLiteral("a shared file's seed");
    if (t.rec.noRow || t.rowlessAfterSwap || m_rowlessPending.contains(t.id)) return QStringLiteral("without its row");   // [seed-611]
    if (m_clock.elapsed() - t.lastSwapMs < kSwapEveryMs) return QStringLiteral("dropped files less than 30 s ago");
    if (!t.rec.drop.isEmpty()) return QStringLiteral("a drop of files waits for the folder of a file it set aside");   // [frag-611] D2
    return {};
}

// Step 1. false: nothing began (the caller answers "nothing now")
bool Worker::startSwap(Torrent &t, const QList<int> &going0, const lt::torrent_status &st, const std::string &save)
{
    const lt::file_storage &fs = t.ti->layout();
    const std::vector<lt::download_priority_t> prio = t.filePrio.empty() ? t.h.get_file_priorities() : t.filePrio;
    auto had = [&](int p) { return p >= 0 && p < int(st.pieces.size()) && st.pieces[lt::piece_index_t(p)]; };
    auto wanted = [&](int f) { return !fs.pad_file_at(lt::file_index_t(f)) && (std::size_t(f) >= prio.size() || prio[std::size_t(f)] != lt::dont_download); };
    // only files libtorrent made (an origin): any other would stay by the engine's rules (no cut for nothing)
    QSet<int> going;
    for (int i : going0)
        if (t.rec.absent.contains(i) && t.rec.origins.contains(i) && mx::FileIdentity::fromVariant(t.rec.origins.value(i)).known)
            going.insert(i);
    if (going.isEmpty()) return false;
    Torrent::Swap s;
    s.step = Torrent::Swap::Reading;
    s.startedMs = m_clock.elapsed();
    for (int i : going) s.files << i;
    std::sort(s.files.begin(), s.files.end());
    // [drop3-612] test seam of tst_bt_drop: the first edge piece shared with a wanted file is taken for one not had yet
    // (blocks asked for before the holds complete it before the pause: it is not read now, it is late)
    int lateEdge = Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_DROP_LATE_EDGE")) ? -2 : -1;
    auto sharedWithWanted = [&](int p) {
        for (const lt::file_slice &sl : fs.map_block(lt::piece_index_t(p), 0, fs.piece_size(lt::piece_index_t(p))))
            if (sl.size > 0 && !going.contains(static_cast<int>(sl.file_index)) && wanted(static_cast<int>(sl.file_index))) return true;
        return false;
    };
    for (int i : std::as_const(s.files)) {
        const lt::file_index_t fi(i);
        const auto [a, b] = piecesOf(fs, fi);
        const qint64 off = fs.file_offset(fi), end = off + fs.file_size(fi);
        for (int p = a; p <= b; ++p) {
            s.touch.insert(p);
            const qint64 ps = qint64(p) * fs.piece_length(), pe = ps + fs.piece_size(lt::piece_index_t(p));
            if (!had(p) || (ps >= off && pe <= end)) continue;
            if (lateEdge == -2 && sharedWithWanted(p)) {
                lateEdge = p;
                qCWarning(lcBt) << "MX_TEST_DROP_LATE_EDGE: piece" << p << "is taken for one that comes after the edges were read";
                continue;
            }
            s.edges.insert(p);   // neighbouring files that go share it once
            for (const lt::file_slice &sl : fs.map_block(lt::piece_index_t(p), 0, fs.piece_size(lt::piece_index_t(p))))
                if (sl.size > 0 && !going.contains(static_cast<int>(sl.file_index)) && wanted(static_cast<int>(sl.file_index)))
                    s.readd.insert(p);
        }
    }
    for (int p : s.readd) {
        s.at[p] = {s.sidecarSize, fs.piece_size(lt::piece_index_t(p))};
        s.sidecarSize += fs.piece_size(lt::piece_index_t(p));
    }
    if (s.sidecarSize > kSidecarMax) {
        qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "files to drop: the pieces they share would need" << s.sidecarSize
                               << "bytes aside (more than 2 GB): at the completion";
        return false;
    }
    const QStorageInfo si(torrentsDir(m_dataDir));
    const qint64 free = si.isValid() && si.isReady() ? si.bytesAvailable() : -1;
    if (s.sidecarSize > 0 && free >= 0 && free < s.sidecarSize + kSpaceMargin) {
        qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "files to drop: not enough free space for the" << s.sidecarSize
                               << "bytes of the pieces they share (" << free << "free ): at the completion";
        return false;
    }
    // free space not known (wine's drive Z:, some network drives): the sidecar is written and synced before anything
    // changes, a write that fails ends the drop there (swapAbort: the files go at the completion)
    if (s.sidecarSize > 0 && free < 0)
        qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "files to drop: the free space of the profile's drive is not known";
    // complete wanted files whose edge pieces are written back: their time is put back afterwards (the same bytes)
    std::vector<std::int64_t> fp;
    t.h.file_progress(fp, lt::torrent_handle::piece_granularity);
    for (int p : s.readd)
        for (const lt::file_slice &sl : fs.map_block(lt::piece_index_t(p), 0, fs.piece_size(lt::piece_index_t(p)))) {
            const int f = static_cast<int>(sl.file_index);
            if (sl.size <= 0 || going.contains(f) || !wanted(f) || std::size_t(f) >= fp.size() || fp[std::size_t(f)] < fs.file_size(sl.file_index))
                continue;
            const QString path = QString::fromStdString(diskPath(fs, t.rec.names, sl.file_index, save));
            const QFileInfo fi(path);
            if (fi.isFile()) s.neighbours.insert(path, {fi.size(), fi.lastModified().toMSecsSinceEpoch()});
        }
    QFile::remove(sidecarFile(t.id));
    if (s.sidecarSize > 0) {
        QFile f(sidecarFile(t.id));
        if (!f.open(QIODevice::WriteOnly) || !f.resize(s.sidecarSize)) {
            qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "files to drop: the sidecar cannot be made:" << f.errorString();
            QFile::remove(sidecarFile(t.id));
            return false;
        }
    }
    for (int p : s.edges) s.toRead.push_back(p);
    t.swap = std::move(s);
    swapApplyHolds(t);
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "drops" << t.swap.files.size() << "unwanted files while it runs:"
                           << int(t.swap.touch.size()) << "pieces held," << int(t.swap.edges.size()) << "edge pieces read,"
                           << int(t.swap.readd.size()) << "of them written back afterwards (" << t.swap.sidecarSize << "bytes aside )";
    swapReadNext(t);
    return true;
}

// the peers it connected to itself (their listen address is known): connected again at once when it is back. The resume
// data keeps peers too, but not one that failed once, and a seed does not connect to a downloading peer it has dropped
void Worker::swapKeepPeers(Torrent &t)
{
    std::vector<lt::peer_info> peers;
    t.h.get_peer_info(peers);
    for (const lt::peer_info &pi : peers) {
        const lt::tcp::endpoint ep = pi.remote_endpoint();
        if ((pi.flags & lt::peer_info::outgoing_connection) && ep.port() != 0
            && std::find(t.pendingPeers.begin(), t.pendingPeers.end(), ep) == t.pendingPeers.end())
            t.pendingPeers.push_back(ep);
    }
}

void Worker::swapApplyHolds(Torrent &t)
{
    if (t.swap.step == Torrent::Swap::None || !t.inSession || !t.ti) return;
    std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>> v;
    for (int p : t.swap.touch)
        if (p >= 0 && p < t.ti->num_pieces()) v.emplace_back(lt::piece_index_t(p), lt::dont_download);
    if (!v.empty()) t.h.prioritize_pieces(v);
}

void Worker::swapReadNext(Torrent &t)
{
    Torrent::Swap &s = t.swap;
    while (!s.toRead.empty() && (s.reading == 0 || s.readingBytes + t.ti->piece_size(lt::piece_index_t(s.toRead.front())) <= kSwapMemory)) {
        const int p = s.toRead.front();
        s.toRead.pop_front();
        ++s.reading;
        s.readingBytes += t.ti->piece_size(lt::piece_index_t(p));
        t.h.read_piece(lt::piece_index_t(p));
    }
    if (s.toRead.empty() && s.reading == 0 && s.step == Torrent::Swap::Reading) {
        if (s.sidecarSize > 0 && !durable::syncPath(sidecarFile(t.id))) {   // nothing changed yet
            swapAbort(t, QStringLiteral("the sidecar cannot be synced"));
            return;
        }
        s.step = Torrent::Swap::Flushing;
        writtenProgress(t, s.flushProgress);
        ++s.flushes;
        flushAndSettle(t);   // the files being written are looked at before the drop's own looks
        s.flushAt = t.flushesAsked;
    }
}

void Worker::swapPieceRead(Torrent &t, const lt::read_piece_alert &ra)
{
    Torrent::Swap &s = t.swap;
    const int p = static_cast<int>(ra.piece);
    --s.reading;
    s.readingBytes -= t.ti->piece_size(ra.piece);
    if (ra.error || ra.size != t.ti->piece_size(ra.piece)) {
        swapAbort(t, QStringLiteral("piece %1 could not be read: %2").arg(QString::number(p), QString::fromStdString(ra.error.message())));
        return;
    }
    // the bytes are what the torrent verified, or nothing of them counts
    lt::hasher h(ra.buffer.get(), ra.size);
    if (h.final() != t.ti->hash_for_piece(ra.piece)) {
        swapAbort(t, QStringLiteral("piece %1 read with other bytes than the torrent's").arg(p));
        return;
    }
    const lt::file_storage &fs = t.ti->layout();
    const qint64 ps = qint64(p) * fs.piece_length();
    for (const lt::file_slice &sl : fs.map_block(ra.piece, 0, ra.size)) {
        const int f = static_cast<int>(sl.file_index);
        if (sl.size <= 0 || !t.swap.files.contains(f)) continue;
        const qint64 from = fs.file_offset(sl.file_index) + sl.offset - ps;
        s.slices[{p, f}] = QCryptographicHash::hash(QByteArrayView(ra.buffer.get() + from, sl.size), QCryptographicHash::Sha1);
    }
    if (const auto at = s.at.find(p); at != s.at.end()) {
        QFile f(sidecarFile(t.id));
        if (!f.open(QIODevice::ReadWrite) || !f.seek(at->second.first) || f.write(ra.buffer.get(), ra.size) != ra.size) {
            swapAbort(t, QStringLiteral("the sidecar cannot be written: ") + f.errorString());
            return;
        }
    }
    swapReadNext(t);
}

// before anything was released or edited: the holds end, the files wait for the completion (as before 6.11)
void Worker::swapAbort(Torrent &t, const QString &why)
{
    qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "files not dropped now (at the completion):" << why;
    const std::set<int> touch = t.swap.touch;
    t.swap = {};
    QFile::remove(sidecarFile(t.id));
    const bool marked = t.rec.drop.contains(QStringLiteral("mark"));
    if (!t.rec.drop.isEmpty()) {
        t.rec.drop.clear();
        persistRecord(t);
    }
    if (marked && t.inSession)   // [frag-611] the edited resume data with its mark may be on the disk (a flush again after it): replaced
        requestResume(t, false);
    if (t.inSession && t.ti) {
        std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>> v;
        for (int p : touch)
            if (!t.reserved.count(p)) v.emplace_back(lt::piece_index_t(p), naturalPiecePriority(t, p));
        if (!v.empty()) t.h.prioritize_pieces(v);
    }
    t.lastDropSerial = newDropSerial();   // the answer: nothing goes now
    swapRunOps(t);
    swapRowlessNow(t);
    post([sink = m_sink, snaps = QList<TorrentSnapshot>{makeSnapshot(t)}] { sink->wSnapshots(snaps); });
}

// Step 2: written up to here; the resume data that follows the flush is the one to edit
void Worker::swapFlushed(Torrent &t)
{
    if (Q_UNLIKELY(qEnvironmentVariableIntValue("MX_TEST_DROP_CRASH_AT") == 1)) {   // [frag-611] test seam
        qCWarning(lcBt) << "MX_TEST_DROP_CRASH_AT=1: the process ends with the sidecar written, nothing else";
        std::_Exit(3);
    }
    t.swap.step = Torrent::Swap::Saving;
    t.h.save_resume_data(lt::torrent_handle::flush_disk_cache | lt::torrent_handle::save_info_dict);
    ++m_resumePending;
    t.swap.saveAt = ++t.resumeAsked;
    t.lastResumeMs = m_clock.elapsed();
}

void Worker::swapResumeFailed(Torrent &t)
{
    swapAbort(t, QStringLiteral("no resume data"));
}

// [frag-611] a file that goes got blocks since the last flush (blocks asked for before the holds still come for a few
// seconds): flushed and saved again, at most 8 times (then the engine's check keeps the file: on doubt no)
bool Worker::swapFlushAgain(Torrent &t)
{
    Torrent::Swap &s = t.swap;
    std::vector<std::int64_t> now;
    writtenProgress(t, now);
    bool grew = false;
    for (int i : std::as_const(s.files))
        grew = grew || (std::size_t(i) < now.size() && std::size_t(i) < s.flushProgress.size() && now[std::size_t(i)] > s.flushProgress[std::size_t(i)]);
    if (!grew || s.flushes >= 8)
        return false;
    s.step = Torrent::Swap::Flushing;
    s.flushProgress = std::move(now);
    ++s.flushes;
    flushAndSettle(t);
    s.flushAt = t.flushesAsked;
    return true;
}

void Worker::swapResume(Torrent &t, const lt::add_torrent_params &p0)
{
    Torrent::Swap &s = t.swap;
    // blocks asked for before the holds still come for a few seconds: a file that goes got some after the flush, so
    // this resume data does not tell of them (the engine's check would find "data where the torrent has none" and keep
    // the file). Flushed and saved again until nothing more came, at most 8 times (then the check keeps it: on doubt no)
    if (swapFlushAgain(t))
        return;
    const lt::file_storage &fs = t.ti->layout();
    const QSet<int> going(s.files.cbegin(), s.files.cend());
    // the content of each file that goes: what the resume data before the edit claims (pieces, blocks of pieces not had)
    s.content.clear();
    // [drop-612] test seam: a whole piece of the first file that goes taken for one this resume data does not tell of (as
    // one that came between it and the removal)
    int lateTest = -1;
    if (Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_DROP_LATE_PIECE")) && !s.files.isEmpty()) {
        const lt::file_index_t fi(s.files.first());
        const auto [a, b] = piecesOf(fs, fi);
        for (int p = a; p <= b && lateTest < 0; ++p) {
            const qint64 ps = qint64(p) * fs.piece_length(), pe = ps + fs.piece_size(lt::piece_index_t(p));
            if (ps >= fs.file_offset(fi) && pe <= fs.file_offset(fi) + fs.file_size(fi) && lt::piece_index_t(p) < p0.have_pieces.end_index()
                && p0.have_pieces[lt::piece_index_t(p)])
                lateTest = p;
        }
        qCWarning(lcBt) << "MX_TEST_DROP_LATE_PIECE: piece" << lateTest << "is left out of the content";
        s.lateTest = lateTest;
    }
    for (int i : std::as_const(s.files)) {
        TorrentFileContent c;
        c.index = i;
        c.known = true;
        if (t.rec.absent.contains(i)) c.origin = t.rec.origins.value(i);
        const lt::file_index_t fi(i);
        const qint64 off = fs.file_offset(fi), size = fs.file_size(fi), end = off + size;
        const auto [a, b] = piecesOf(fs, fi);
        for (int p = a; p <= b; ++p) {
            const lt::piece_index_t pi(p);
            const qint64 ps = qint64(p) * fs.piece_length(), pe = ps + fs.piece_size(pi);
            const bool had = pi < p0.have_pieces.end_index() && p0.have_pieces[pi] && !t.unwritten.count(p) && p != lateTest;
            if (!had) {
                const auto u = p0.unfinished_pieces.find(pi);
                if (u == p0.unfinished_pieces.end()) continue;
                for (int bl = 0; bl < u->second.size(); ++bl) {
                    if (!u->second.get_bit(bl)) continue;
                    const qint64 bs = ps + qint64(bl) * lt::default_block_size, be = qMin(pe, bs + lt::default_block_size);
                    const qint64 from = qMax(bs, off), to = qMin(be, end);
                    if (from >= to) continue;
                    TorrentContentPart part;
                    part.offset = from - off;
                    part.length = to - from;
                    part.written = true;
                    if (!c.parts.isEmpty() && c.parts.back().written && c.parts.back().offset + c.parts.back().length == part.offset)
                        c.parts.back().length += part.length;
                    else
                        c.parts << part;
                }
                continue;
            }
            TorrentContentPart part;
            part.offset = qMax(ps, off) - off;
            part.length = qMin(pe, end) - qMax(ps, off);
            if (ps >= off && pe <= end) {
                const lt::sha1_hash h = t.ti->hash_for_piece(pi);
                part.sha1 = QByteArray(reinterpret_cast<const char *>(h.data()), int(h.size()));
            } else {
                const auto sl = s.slices.find({p, i});
                if (sl == s.slices.end()) {
                    // [frag-611] had now, not when the edges were read: blocks asked for before the holds completed it.
                    // libtorrent wrote it (the flush before this resume data put every block of it on the disk), so its
                    // bytes in this file count as libtorrent's blocks, as those of a piece it does not have (only with an
                    // origin, compared by the engine). Not written back: the edit takes the piece, a wanted neighbour
                    // fetches it again
                    part.written = true;
                    if (!c.parts.isEmpty() && c.parts.back().written && c.parts.back().offset + c.parts.back().length == part.offset)
                        c.parts.back().length += part.length;
                    else
                        c.parts << part;
                    continue;
                }
                part.sha1 = sl->second;
            }
            c.parts << part;
        }
        s.content << c;
    }
    // the edit
    lt::add_torrent_params p = p0;
    for (const int i : t.unwritten)
        if (i < int(p.have_pieces.size())) p.have_pieces.clear_bit(lt::piece_index_t(i));
    for (int q : s.touch) {
        const lt::piece_index_t pi(q);
        if (pi < p.have_pieces.end_index()) p.have_pieces.clear_bit(pi);
        if (pi < p.verified_pieces.end_index()) p.verified_pieces.clear_bit(pi);
        p.unfinished_pieces.erase(pi);
    }
    for (int f : going)
        if (f < int(p.verified_leaf_hashes.size())) p.verified_leaf_hashes[lt::file_index_t(f)].clear();
    if (!t.filePrio.empty()) p.file_priorities = t.filePrio;
    // [frag-611] test seams: an edit that keeps a piece of a file that goes (the check must find it), and no check
    if (Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_DROP_BAD_EDIT")) && !s.touch.empty()) {
        int bad = *s.touch.begin();   // one that is not written back afterwards (that would mend it)
        for (int q : s.touch)
            if (!s.readd.count(q) && q < p0.have_pieces.size() && p0.have_pieces[lt::piece_index_t(q)]) {
                bad = q;
                break;
            }
        if (lt::piece_index_t(bad) < p.have_pieces.end_index()) p.have_pieces.set_bit(lt::piece_index_t(bad));
        qCWarning(lcBt) << "MX_TEST_DROP_BAD_EDIT: the edited resume data claims piece" << bad;
    }
    QString problem = editProblem(p, *t.ti, going);
    if (Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_DROP_NO_CHECK")) && !problem.isEmpty()) {
        qCWarning(lcBt).noquote() << "MX_TEST_DROP_NO_CHECK: the edit is used although" << problem;
        problem.clear();
    }
    s.mark = QString::number(QRandomGenerator::global()->generate64(), 16);
    QVariantList contents;
    for (const TorrentFileContent &c : std::as_const(s.content)) contents << contentToVariant(c);
    QVariantList at;
    for (const auto &e : s.at) at << QVariant(QVariantList{e.first, e.second.first, e.second.second});
    QVariantMap nb;
    for (auto it = s.neighbours.cbegin(); it != s.neighbours.cend(); ++it) nb.insert(it.key(), QVariantList{it.value().first, it.value().second});
    QVariantList files;
    for (int i : std::as_const(s.files)) files << i;
    t.rec.drop = QVariantMap{{QStringLiteral("mark"), s.mark}, {QStringLiteral("check"), !problem.isEmpty()}, {QStringLiteral("files"), files},
                             {QStringLiteral("touch"), intList(s.touch)}, {QStringLiteral("at"), at}, {QStringLiteral("content"), contents},
                             {QStringLiteral("neighbours"), nb}};
    if (!problem.isEmpty()) {
        // the safe way: the files are released as they are, the whole torrent is checked after the delete
        qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "the edited resume data is not used (" << problem << "): a check of the whole torrent follows the delete";
        s.fullCheck = true;
        t.settleAskedMs = m_clock.elapsed();
        takeGrowth(t);   // blocks asked for before the holds may still have come after the flush: libtorrent's
        for (int i : std::as_const(s.files))   // the last look before the release (after the flush)
            lookOrigin(t, i, Look::Rule);
        t.notesDirty = false;
        persistRecord(t);   // with "check": a crash from here on is followed by a check at the start
        swapRelease(t);
        return;
    }
    // the note first, then the edited resume data with its mark, both synced; only then does anything change
    {
        const QByteArray json = QJsonDocument(QJsonObject::fromVariantMap(t.rec.toVariant())).toJson(QJsonDocument::Indented);
        QString err;
        if (!writeFileAtomic(torrentsDir(m_dataDir) + QLatin1Char('/') + t.id + QStringLiteral(".json"), json, &err, true)) {
            t.rec.drop.clear();
            swapAbort(t, QStringLiteral("the record cannot be written: ") + userPathsIn(err));
            return;
        }
    }
    if (Q_UNLIKELY(qEnvironmentVariableIntValue("MX_TEST_DROP_CRASH_AT") == 2)) {   // [frag-611] test seam
        qCWarning(lcBt) << "MX_TEST_DROP_CRASH_AT=2: the process ends with the note written, the edited resume data not";
        std::_Exit(3);
    }
    lt::entry e = lt::write_resume_data(p);
    e[kDropMarkKey] = s.mark.toStdString();
    if (!p.have_pieces.empty() && p.have_pieces.size() >= t.ti->num_pieces()) e[kSyncedKeyD] = lt::entry::integer_type(1);
    std::vector<char> buf;
    lt::bencode(std::back_inserter(buf), e);
    QString err;
    if (!writeFileAtomic(resumeFileD(m_dataDir, t.id), QByteArray(buf.data(), int(buf.size())), &err, true)) {
        t.rec.drop.clear();
        swapAbort(t, QStringLiteral("the resume data cannot be written: ") + userPathsIn(err));
        return;
    }
    if (Q_UNLIKELY(qEnvironmentVariableIntValue("MX_TEST_DROP_CRASH_AT") == 3)) {   // [frag-611] test seam
        qCWarning(lcBt) << "MX_TEST_DROP_CRASH_AT=3: the process ends after the edited resume data is on the disk";
        std::_Exit(3);
    }
    if (const int ms = qEnvironmentVariableIntValue("MX_TEST_DROP_SLOW_SYNC_MS"); Q_UNLIKELY(ms > 0)) {   // [stay-612] test seam
        qCWarning(lcBt) << "MX_TEST_DROP_SLOW_SYNC_MS: the synced writes of the drop take" << ms << "ms";
        QThread::msleep(ulong(ms));
    }
    // [frag-611] the two synced writes take a while (long under wine): blocks that came meanwhile are not in the content
    // just written. Flushed, saved and edited again (the note and the resume data with the mark are written again; a
    // crash before that finds the older content, and the check keeps the file)
    if (swapFlushAgain(t))
        return;
    // blocks asked for before the holds still come after the flush, until it leaves the session: a file whose progress
    // grew since the flush is being written, it is looked at and settled when libtorrent has closed it (swapRemoved)
    t.settleAskedMs = m_clock.elapsed();
    takeGrowth(t);
    // what was verified and not written yet is told again when libtorrent replays it
    s.edited = std::make_shared<lt::add_torrent_params>(std::move(p));
    s.lastSnap = makeSnapshot(t);
    s.step = Torrent::Swap::Removing;
    swapKeepPeers(t);
    m_byHandle.erase(t.h);
    t.inSession = false;
    swapStopTrackers(t);   // [drop-612] then out of the session
}

// [drop-612] Out of the session and back, the torrent sends its trackers a "stopped" (the one that leaves) and a "started"
// (the one that comes back) on two connections: a tracker could get the start first, and then drop us on the stop until
// the next announce (often 30 minutes). So the torrent is paused first (libtorrent sends the stop to every tracker it
// told of its start; no ask more than the removal would send) and leaves the session when each has answered it. A stop
// that failed (libtorrent waits 1 s for it, bt_common.cpp) may still reach its tracker: then not before 2 s after the
// pause. 3 s at most. The pause also ends every connection: what libtorrent got until then is what it writes, taken
// right after it (the late pieces, the files' growth). Paused also without a tracker
void Worker::swapStopTrackers(Torrent &t)
{
    constexpr int kStopWaitMs = 3000;
    Torrent::Swap &s = t.swap;
    s.stopWait.clear();
    try {
        for (const lt::announce_entry &ae : t.h.trackers())
            for (const lt::announce_endpoint &ep : ae.endpoints)
                for (const lt::announce_infohash &ih : ep.info_hashes)
                    if (ih.start_sent) s.stopWait.insert(ae.url);
    } catch (const std::exception &) {
    }
    s.stopSince = m_clock.elapsed();
    s.stopFailed = false;
    s.stopFailedAt = -1;
    // [drop3-612] test seam of tst_bt_drop: the pause (and with it the stop) leaves late, as on a busy machine
    if (const int late = qEnvironmentVariableIntValue("MX_TEST_DROP_PAUSE_LATE"); Q_UNLIKELY(late > 0)) {
        qCWarning(lcBt) << "MX_TEST_DROP_PAUSE_LATE: the pause leaves" << late << "ms late";
        QThread::msleep(late);
    }
    t.h.unset_flags(lt::torrent_flags::auto_managed);
    t.h.pause();   // the calls below reach libtorrent's network thread after it: no peer, no block any more
    // [drop-612] blocks counted since the last look (they came before the pause): libtorrent's writes, the files that
    // got them are noted as being written (their change is libtorrent's at the look in swapRemoved, not another program's)
    t.settleAskedMs = m_clock.elapsed();
    takeGrowth(t);
    const lt::file_storage &fs = t.ti->layout();
    // [drop-612] blocks asked for before the holds came until the pause: a piece of a file that goes that libtorrent has
    // by now or was fetching may be on the disk without the resume data of the edit telling of it (a whole piece came:
    // the file stayed for good, "data where the torrent has none"). Looked at on the disk when libtorrent has closed the
    // files (swapLateContent)
    s.late.clear();
    {
        const lt::torrent_status now = t.h.status(lt::torrent_handle::query_pieces);
        std::vector<lt::partial_piece_info> queue;
        t.h.get_download_queue(queue);
        std::set<int> busy;
        for (const lt::partial_piece_info &pp : queue) busy.insert(static_cast<int>(pp.piece_index));
        for (int q : s.touch)
            if (busy.count(q) || t.unwritten.count(q) || (q < int(now.pieces.size()) && now.pieces[lt::piece_index_t(q)])) s.late.insert(q);
        stayingBlocks(t, now, queue);
    }
    if (Q_UNLIKELY(qEnvironmentVariableIntValue("MX_TEST_DROP_LATE_PIECE") == 2) && s.lateTest >= 0) {   // [drop-612] test seam
        const lt::file_index_t fi(s.files.first());
        QFile f(QString::fromStdString(diskPath(fs, t.rec.names, fi, s.edited->save_path.empty() ? t.rec.savePath.toStdString() : s.edited->save_path)));
        const qint64 at = qint64(s.lateTest) * fs.piece_length() - fs.file_offset(fi) + 100;
        if (f.open(QIODevice::ReadWrite) && f.seek(at)) f.write(QByteArray(16, char(0x5a)));
        qCWarning(lcBt) << "MX_TEST_DROP_LATE_PIECE=2: other bytes in piece" << s.lateTest << "of the file";
    }
    if (s.stopWait.empty()) {
        swapStopped(t, false);
        return;
    }
    m_swapStopping[t.h] = t.id;
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "paused for the drop: it leaves the session when its" << int(s.stopWait.size())
                           << "trackers have the stop";
    QTimer::singleShot(kStopWaitMs, this, [this, id = t.id, h = t.h] {
        if (Torrent *x = find(id); x && x->h == h) swapStopped(*x, true);
    });
}

// [stay-612] the files that stay go on downloading until the pause: blocks and whole pieces of them that came after the
// resume data of the edit are on the disk, and the torrent that comes back would not know them (fetched again while the
// file is wanted; a file unticked after that holds data the torrent has none of, and a drop keeps it for good). They are
// what libtorrent wrote by the pause (its writes are done when it has left the session); the torrent that comes back is
// told of them as blocks of pieces it does not have: a piece with all of its blocks is checked by its hash at the add,
// a block is checked with its piece, as every block. The pieces of the files that go are not touched (s.touch)
void Worker::stayingBlocks(Torrent &t, const lt::torrent_status &now, const std::vector<lt::partial_piece_info> &queue)
{
    Torrent::Swap &s = t.swap;
    if (!s.edited || !t.ti)
        return;
    lt::add_torrent_params &e = *s.edited;
    const lt::file_storage &fs = t.ti->layout();
    int pieces = 0, blocks = 0;
    auto add = [&](int q, const std::function<bool(int)> &written) {
        const lt::piece_index_t pi(q);
        if (s.touch.count(q) || (pi < e.have_pieces.end_index() && e.have_pieces[pi]))
            return;
        const int n = (fs.piece_size(pi) + lt::default_block_size - 1) / lt::default_block_size;
        lt::bitfield &bf = e.unfinished_pieces[pi];
        if (bf.size() != n) {
            lt::bitfield grown(n, false);
            for (int b = 0; b < qMin(n, bf.size()); ++b)
                if (bf.get_bit(b)) grown.set_bit(b);
            bf = std::move(grown);
        }
        for (int b = 0; b < n; ++b)
            if (!bf.get_bit(b) && written(b)) {
                bf.set_bit(b);
                ++blocks;
            }
        if (bf.none_set())
            e.unfinished_pieces.erase(pi);
    };
    for (int q = 0; q < int(now.pieces.size()); ++q)
        if (now.pieces[lt::piece_index_t(q)]) {
            const int before = blocks;
            add(q, [](int) { return true; });
            pieces += blocks > before ? 1 : 0;
        }
    for (const lt::partial_piece_info &pp : queue)
        add(static_cast<int>(pp.piece_index), [&pp](int b) {
            return b < pp.blocks_in_piece && (pp.blocks[b].state == lt::block_info::writing || pp.blocks[b].state == lt::block_info::finished);
        });
    if (blocks > 0)
        qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "came after the resume data of the drop, in the files that stay:" << blocks << "blocks ("
                               << pieces << "pieces whole, checked when it comes back)";
}

void Worker::swapStopAlert(lt::alert *a)
{
    constexpr qint64 kStopFailWaitMs = 2000;
    constexpr qint64 kAfterErrorMs = 1000;   // [drop3-612] after the error itself (libtorrent's limit for a stop: 1 s)
    lt::torrent_handle h;
    std::string url;
    bool failed = false;
    if (auto *r = lt::alert_cast<lt::tracker_reply_alert>(a)) {
        h = r->handle;
        url = r->tracker_url();
    } else if (auto *e = lt::alert_cast<lt::tracker_error_alert>(a)) {
        h = e->handle;
        url = e->tracker_url();
        failed = true;
        // [drop3-612] when the error came, on the worker's clock (the alert may be handled later on a busy machine)
        const qint64 age = qMax<qint64>(0, lt::total_milliseconds(lt::clock_type::now() - a->timestamp()));
        if (const auto it = m_swapStopping.find(e->handle); it != m_swapStopping.end())
            if (Torrent *t = find(it->second); t && t->h == e->handle)
                t->swap.stopFailedAt = qMax(t->swap.stopFailedAt, m_clock.elapsed() - age);
    } else {
        return;
    }
    const auto it = m_swapStopping.find(h);
    if (it == m_swapStopping.end()) return;
    Torrent *t = find(it->second);
    if (!t || !(t->h == h)) {
        m_swapStopping.erase(it);
        return;
    }
    t->swap.stopWait.erase(url);
    t->swap.stopFailed = t->swap.stopFailed || failed;
    if (!t->swap.stopWait.empty()) return;
    // [drop3-612] 2 s after the stop was sent: counted from the error (it comes 1 s after the stop left), and not before
    // 2 s after the pause was asked. Counted from the ask alone, a stop that left late (a busy machine: the pause and the
    // stop reach libtorrent's network thread later) was followed by the start 1.6 s after it (tst_bt_drop
    // trackerStopBeforeStart(slowStop) in a full run)
    const qint64 now = m_clock.elapsed();
    qint64 left = 0;
    if (t->swap.stopFailed) {
        left = kStopFailWaitMs - (now - t->swap.stopSince);
        if (t->swap.stopFailedAt >= 0) left = qMax(left, kAfterErrorMs - (now - t->swap.stopFailedAt));
    }
    if (left <= 0) {
        swapStopped(*t, false);
        return;
    }
    QTimer::singleShot(int(left), this, [this, id = t->id, h] {
        if (Torrent *x = find(id); x && x->h == h) swapStopped(*x, false);
    });
}

void Worker::swapStopped(Torrent &t, bool timeUp)
{
    m_swapStopping.erase(t.h);
    if (t.swap.step != Torrent::Swap::Removing || t.swap.removeAsked) return;
    t.swap.removeAsked = true;
    if (timeUp) qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "a tracker did not answer the stop in 3 s: it leaves the session now";
    m_ses->remove_torrent(t.h);
}

// out of the session, its files closed. libtorrent decides when it checks the resume data whether a file at priority 0
// that is missing uses the part file: one that is there is written into as long as the torrent runs (the shared pieces
// written back would make a file that went again). So each file that goes is under another name in its folder while
// libtorrent comes back, and under its own name again when libtorrent has decided (swapSettled); then the engine deletes
// it. The names are noted first. One that cannot be renamed (another program holds it on Windows): after the delete the
// whole torrent is checked, which decides again (the safe way)
void Worker::swapRemoved(Torrent &t)
{
    Torrent::Swap &s = t.swap;
    s.step = Torrent::Swap::Adding;
    // every write libtorrent had queued is done (its files are closed): a flush asked for before the removal is answered
    // by no alert any more, so it counts as done now, and the files being written are looked at now
    t.flushesDone = t.flushesAsked;
    t.fenceAt = 0;
    if (std::exchange(t.saveAfterFlush, false) && m_resumePending > 0)   // a quit's save: the swap wrote the resume data
        --m_resumePending;
    settleOrigins(t);   // libtorrent writes none of its files any more: those being written are noted now
    if (t.engineFlushAt > 0) {
        t.engineFlushAt = 0;
        post([sink = m_sink, id = t.id] { sink->wFlushed(id); });
    }
    {
        const lt::file_storage &fs = t.ti->layout();
        const std::string save = s.edited->save_path.empty() ? t.rec.savePath.toStdString() : s.edited->save_path;
        swapLateContent(t, save);   // [drop-612] before the renames: every file under its name
        for (int i : std::as_const(s.files)) {
            lookOrigin(t, i, Look::Rule);   // the last look before OctoMX renames it (libtorrent has closed it)
            const QString path = QString::fromStdString(diskPath(fs, t.rec.names, lt::file_index_t(i), save));
            if (QFileInfo(path).isFile()) s.aside.insert(path, asideName(path, s.mark));
            else qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "file" << i << "that goes is not under its name: nothing to set aside";
        }
        QVariantMap a;
        for (auto it = s.aside.cbegin(); it != s.aside.cend(); ++it) a.insert(it.key(), it.value());
        t.rec.drop.insert(QStringLiteral("aside"), a);
        persistRecord(t);
        for (auto it = s.aside.begin(); it != s.aside.end();) {
            const mx::FileIdentity before = mx::fileIdentityOf(it.key());
            if (QFileInfo::exists(it.value()) || !QFile::rename(it.key(), it.value())) {
                qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "a file that goes cannot be set aside: a check of the whole torrent follows the delete";
                s.fullCheck = true;
                it = s.aside.erase(it);
                continue;
            }
            noteRenamedOrigin(t, t.ti, save, it.key(), it.value(), before);   // OctoMX's rename: its change time (D5)
            ++it;
        }
        if (s.fullCheck) t.rec.drop.insert(QStringLiteral("check"), true);
        persistRecord(t);   // with the change times of the renames
    }
    lt::add_torrent_params atp = *s.edited;
    s.edited.reset();
    atp.flags &= ~lt::torrent_flags::duplicate_is_error;
    // the flags of resume data taken from a running torrent lack the subscription to status updates (torrent::flags())
    atp.flags |= lt::torrent_flags::update_subscribe;
    t.replayed.assign(atp.have_pieces.size(), false);
    for (std::size_t i = 0; i < t.replayed.size(); ++i)
        t.replayed[i] = atp.have_pieces[lt::piece_index_t(int(i))];
    t.unwritten.clear();
    t.resumeTrusted = true;   // its pieces were synced before (writeResume of the same save)
    t.syncAll = false;
    t.inCheck = true;
    sessionAdd(t, std::move(atp), false);
}

// [drop-612] libtorrent has closed the files (out of the session): each piece of a file that goes that it had or fetched
// after the resume data of the edit, and that the content does not hold as verified, is read from the disk (from every
// file it touches). Its bytes are the torrent's (its v1 hash): each file that goes holds its slice of it as verified,
// in place of blocks counted for it. Anything else (a piece not whole, a file that is not there, other bytes) adds
// nothing: the engine's check keeps such a file, as before. The engine reads the slice again before it deletes
void Worker::swapLateContent(Torrent &t, const std::string &save)
{
    Torrent::Swap &s = t.swap;
    if (s.late.empty() || !t.ti) return;
    const lt::file_storage &fs = t.ti->layout();
    const QSet<int> going(s.files.cbegin(), s.files.cend());
    auto contentOf = [&](int f) -> TorrentFileContent * {
        for (TorrentFileContent &c : s.content)
            if (c.index == f && c.known) return &c;
        return nullptr;
    };
    // [drop3-612] a file that stays and is wanted: a piece it shares with a file that goes is written back after the add
    auto stays = [&](int f) {
        return !going.contains(f) && !fs.pad_file_at(lt::file_index_t(f)) && (std::size_t(f) >= t.filePrio.size() || t.filePrio[std::size_t(f)] != lt::dont_download);
    };
    int added = 0;
    std::vector<int> back;   // [drop3-612] the pieces put into the sidecar now
    qint64 read = 0;
    for (int p : s.late) {
        const lt::piece_index_t pi(p);
        const qint64 ps = qint64(p) * fs.piece_length(), size = fs.piece_size(pi);
        const std::vector<lt::file_slice> slices = fs.map_block(pi, 0, int(size));
        bool open = false;   // a file that goes holds part of it that the content does not hold as verified
        bool edge = false;   // [drop3-612] a file that stays holds part of it, and it is not written back yet
        for (const lt::file_slice &sl : slices) {
            const int f = static_cast<int>(sl.file_index);
            if (sl.size <= 0) continue;
            if (!going.contains(f)) {
                edge = edge || (stays(f) && !s.readd.count(p));
                continue;
            }
            const TorrentFileContent *c = contentOf(f);
            bool verified = false;
            for (const TorrentContentPart &part : c ? c->parts : QList<TorrentContentPart>())
                verified = verified || (!part.written && part.offset < sl.offset + sl.size && sl.offset < part.offset + part.length);
            open = open || (c && !verified);
        }
        if (!open && !edge) continue;
        if (read + size > kLateMax) {
            qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "files that go: more late pieces than are read now (their files stay)";
            break;
        }
        read += size;
        QByteArray buf(int(size), '\0');
        bool ok = true;
        for (const lt::file_slice &sl : slices) {
            if (sl.size <= 0 || fs.pad_file_at(sl.file_index)) continue;   // a pad file: zeros
            QFile f(QString::fromStdString(diskPath(fs, t.rec.names, sl.file_index, save)));
            const qint64 at = fs.file_offset(sl.file_index) + sl.offset - ps;
            if (!f.open(QIODevice::ReadOnly) || !f.seek(sl.offset) || f.read(buf.data() + at, sl.size) != sl.size) {
                ok = false;
                break;
            }
        }
        if (!ok || lt::hasher(buf.constData(), int(size)).final() != t.ti->hash_for_piece(pi)) continue;
        // [drop3-612] the piece came after the resume data and part of it is in a file that goes: the torrent that comes
        // back cannot check it (that file is set aside) and fetched it again, from a source that may not come back for
        // a long time (engine_widen_files untickedFragmentsGo(late): 14649 bytes of a wanted file missing for 120 s). It
        // goes to the sidecar and is written back after the add, as an edge piece read at the start
        if (edge && s.sidecarSize + size <= kSidecarMax) {
            QFile f(sidecarFile(t.id));
            if (f.open(QIODevice::ReadWrite) && f.seek(s.sidecarSize) && f.write(buf) == size) {
                s.at[p] = {s.sidecarSize, int(size)};
                s.sidecarSize += size;
                s.readd.insert(p);
                back.push_back(p);
            }
        }
        if (!open) continue;
        for (const lt::file_slice &sl : slices) {
            TorrentFileContent *c = contentOf(static_cast<int>(sl.file_index));
            if (sl.size <= 0 || !c || !going.contains(c->index)) continue;
            TorrentContentPart part;
            part.offset = sl.offset;
            part.length = sl.size;
            part.sha1 = QCryptographicHash::hash(QByteArrayView(buf.constData() + (fs.file_offset(sl.file_index) + sl.offset - ps), sl.size),
                                                 QCryptographicHash::Sha1);
            const qint64 from = part.offset, to = part.offset + part.length;
            QList<TorrentContentPart> out;
            bool clash = false;
            for (const TorrentContentPart &q : std::as_const(c->parts)) {
                if (q.offset + q.length <= from || q.offset >= to) {
                    out << q;
                    continue;
                }
                if (!q.written) {   // verified already (not looked at above for this file): left as it is
                    clash = true;
                    break;
                }
                if (q.offset < from) {
                    TorrentContentPart l = q;
                    l.length = from - q.offset;
                    out << l;
                }
                if (q.offset + q.length > to) {
                    TorrentContentPart r = q;
                    r.offset = to;
                    r.length = q.offset + q.length - to;
                    out << r;
                }
            }
            if (clash) continue;
            out << part;
            std::sort(out.begin(), out.end(), [](const TorrentContentPart &x, const TorrentContentPart &y) { return x.offset < y.offset; });
            c->parts = out;
        }
        ++added;
    }
    s.late.clear();
    if (!back.empty()) {
        // [drop3-612] on the disk before the record names them (written with the names set aside, swapRemoved); a sync
        // that fails: they are not written back, fetched again as before
        if (durable::syncPath(sidecarFile(t.id))) {
            QVariantList at;
            for (const auto &e : s.at) at << QVariant(QVariantList{e.first, e.second.first, e.second.second});
            t.rec.drop.insert(QStringLiteral("at"), at);
            qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "files that go:" << int(back.size()) << "pieces that came after the resume data and are shared with wanted files are written back afterwards";
        } else {
            for (int p : back) {
                s.at.erase(p);
                s.readd.erase(p);
            }
        }
    }
    if (added == 0) return;
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "files that go:" << added << "pieces that came after the resume data are in their content";
    QVariantList contents;
    for (const TorrentFileContent &c : std::as_const(s.content)) contents << contentToVariant(c);
    t.rec.drop.insert(QStringLiteral("content"), contents);   // written with the names set aside (swapRemoved)
}

// back in the session (the add alert ran): the holds again; libtorrent's check of the resume data follows
void Worker::swapAdded(Torrent &t)
{
    t.swap.step = Torrent::Swap::Settling;
    swapApplyHolds(t);
    applyReservations(t);
    if (t.streamOn) applyStreamPriorities(t);
    if (Q_UNLIKELY(qEnvironmentVariableIntValue("MX_TEST_DROP_CRASH_AT") == 4)) {   // [frag-611] test seam
        qCWarning(lcBt) << "MX_TEST_DROP_CRASH_AT=4: the process ends when the torrent is back with the edited resume data";
        std::_Exit(3);
    }
}

// [frag-611] the name a file that goes has while libtorrent comes back: hidden (a dot name, beside it on the same drive) and
// never taken by the library (Library: OctoMX's own work files, also when hidden files are shared)
QString Worker::asideName(const QString &path, const QString &mark)
{
    const QFileInfo fi(path);
    return fi.absoluteDir().filePath(QLatin1Char('.') + fi.fileName() + QStringLiteral(".octomx-") + mark.left(8));
}

bool Worker::swapPutBack(Torrent &t)
{
    bool all = true;
    if (Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_DROP_NAME_TAKEN")))   // [frag-611] test seam: the user's new file
        for (auto it = t.swap.aside.cbegin(); it != t.swap.aside.cend(); ++it) {
            QFile f(it.key());
            if (!QFileInfo::exists(it.key()) && f.open(QIODevice::WriteOnly)) f.write("the user's new file");
        }
    QHash<int, QString> stuck;   // a file that could not be put back: where it is
    QMap<QString, QString> away;   // D2: its folder is not there (a drive away): the entry stays until it is back
    const lt::file_storage *fs = t.ti ? &t.ti->layout() : nullptr;
    const std::string save = t.haveStatus && !t.st.save_path.empty() ? t.st.save_path : t.rec.savePath.toStdString();
    auto indexOf = [&](const QString &path) {
        for (int i : std::as_const(t.swap.files))
            if (fs && QString::fromStdString(diskPath(*fs, t.rec.names, lt::file_index_t(i), save)) == path) return i;
        return -1;
    };
    for (auto it = t.swap.aside.cbegin(); it != t.swap.aside.cend(); ++it) {
        if (!QFileInfo::exists(it.value())) {
            if (!QFileInfo::exists(it.key()) && !QFileInfo(QFileInfo(it.key()).absolutePath()).isDir()) away.insert(it.key(), it.value());
            continue;   // put back before (a stop came after it), or gone
        }
        const int i = indexOf(it.key());
        if (i >= 0) lookOrigin(t, i, Look::Other, it.value());   // D5: a write under the hidden name is somebody else's
        const mx::FileIdentity before = mx::fileIdentityOf(it.value());
        if ((i >= 0 && t.swap.taken.count(i)) || QFileInfo::exists(it.key()) || !QFile::rename(it.value(), it.key())) {
            // [frag-611] its name is taken (somebody made a file there meanwhile) or the rename failed: it stays where it
            // is, and the engine is told that place (TorrentFileContent::at): it goes from there by the same rules, or
            // stays there. Nothing is written back into that name (D1)
            qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "a file that goes cannot be put back under its name: it is decided where it is:" << userText(it.value());
            all = false;
            if (i >= 0) stuck.insert(i, it.value());
            continue;
        }
        if (t.ti) noteRenamedOrigin(t, t.ti, save, it.key(), it.key(), before);   // OctoMX's own rename (only if unchanged before)
    }
    t.swap.aside = away;
    if (away.isEmpty()) {
        t.rec.drop.remove(QStringLiteral("aside"));
    } else {
        QVariantMap a;
        for (auto it = away.cbegin(); it != away.cend(); ++it) a.insert(it.key(), it.value());
        t.rec.drop.insert(QStringLiteral("aside"), a);
    }
    if (!stuck.isEmpty()) {   // with the content in the record: a stop before the engine decided finds it there again
        QVariantList contents;
        for (TorrentFileContent &c : t.swap.content) {
            if (stuck.contains(c.index)) c.at = stuck.value(c.index);
            contents << contentToVariant(c);
        }
        t.rec.drop.insert(QStringLiteral("content"), contents);
        QVariantList taken;
        for (int i : t.swap.taken) taken << i;
        t.rec.drop.insert(QStringLiteral("taken"), taken);
    }
    t.notesDirty = false;
    persistRecord(t);
    return all;
}

// libtorrent has checked the resume data (torrent_checked): the files under their names again, then to the engine
void Worker::swapSettled(Torrent &t)
{
    if (const int ms = qEnvironmentVariableIntValue("MX_TEST_DROP_HOLD_ASIDE_MS"); Q_UNLIKELY(ms > 0) && !t.swap.testHeld) {
        t.swap.testHeld = true;   // [frag-611] test seam: the files stay aside a while (a wish, a removal, a quit meanwhile)
        QTimer::singleShot(ms, this, [this, id = t.id] {
            if (Torrent *x = find(id); x && x->swap.step == Torrent::Swap::Settling) swapSettled(*x);
        });
        return;
    }
    swapPutBack(t);
    if (!t.swap.aside.isEmpty()) {   // D2: the folder of a file set aside is not there
        swapWait(t);
        return;
    }
    swapRelease(t);
    swapRunPutBackOps(t);   // D4: a wish or a removal asked meanwhile, with every file under its name
}

// [frag-611] review D2: the folder of a file set aside is not there (a drive away): nothing is decided now. The drop's note
// stays (its mark stays in the resume data, a start takes it up again), the pieces are as the edit left them; it is
// taken up when the folder is back (swapLookAway, every 10 s), or at the next start
void Worker::swapWait(Torrent &t)
{
    Torrent::Swap s = std::move(t.swap);
    t.swap = {};
    if (t.inSession && t.ti) {
        std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>> v;
        for (int p : s.touch)
            if (!t.reserved.count(p)) v.emplace_back(lt::piece_index_t(p), naturalPiecePriority(t, p));
        if (!v.empty()) t.h.prioritize_pieces(v);
    }
    qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "the folder of a file set aside by a drop is not there: the drop waits for it ("
                              << int(s.aside.size()) << "files )";
    persistRecord(t);
    t.lastDropSerial = newDropSerial();   // the answer: nothing goes now
    swapRunOps(t);
    post([sink = m_sink, snaps = QList<TorrentSnapshot>{makeSnapshot(t)}] { sink->wSnapshots(snaps); });
}

// [frag-611] D2: a drop that waits for a folder: taken up (put back, released) once every folder is there again
void Worker::swapLookAway(Torrent &t, qint64 nowMs)
{
    if (t.swap.step != Torrent::Swap::None || t.rec.drop.isEmpty() || !t.inSession || !t.ti
        || isCheckingD(t.st.state) || nowMs - t.awayLookMs < 10000)
        return;
    const QVariantMap aside = t.rec.drop.value(QStringLiteral("aside")).toMap();
    if (aside.isEmpty()) return;
    t.awayLookMs = nowMs;
    for (auto it = aside.cbegin(); it != aside.cend(); ++it)
        if (!QFileInfo(QFileInfo(it.key()).absolutePath()).isDir()) return;
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "the folder of a file set aside is back: the drop is taken up";
    swapRecover(t);
    swapSettled(t);
}

// [frag-611] review D4: a move, rename or check while a drop runs comes after it (the files under their names again)
bool Worker::swapDefer(Torrent *t, std::function<void()> op)
{
    if (!t || t->swap.step == Torrent::Swap::None) return false;
    t->swapOps.push_back(std::move(op));
    return true;
}

// [frag-611] a start that takes a drop up: the pieces it holds are held from the add on (piece priorities are not kept in
// the resume data). Before, libtorrent asked peers for them until the add alert set the holds, and wrote what came into
// the neighbours (a write of its own, before the write back: their change time moved)
void Worker::swapHoldInParams(lt::add_torrent_params &atp, const QVariant &touchV)
{
    const std::set<int> touch = intSet(touchV);
    if (touch.empty() || !atp.ti) return;
    const lt::file_storage &fs = atp.ti->layout();
    const int n = atp.ti->num_pieces();
    if (int(atp.piece_priorities.size()) != n) {
        atp.piece_priorities.assign(std::size_t(n), lt::dont_download);
        for (const lt::file_index_t f : fs.file_range()) {
            if (fs.pad_file_at(f) || fs.file_size(f) == 0) continue;
            const std::size_t fi = std::size_t(static_cast<int>(f));
            const lt::download_priority_t prio = fi < atp.file_priorities.size() ? atp.file_priorities[fi]
                                                 : (atp.flags & lt::torrent_flags::default_dont_download) ? lt::dont_download : lt::default_priority;
            if (prio == lt::dont_download) continue;
            const int first = static_cast<int>(fs.map_file(f, 0, 1).piece);
            const int last = static_cast<int>(fs.map_file(f, fs.file_size(f) - 1, 1).piece);
            for (int p = first; p <= last; ++p)
                if (atp.piece_priorities[std::size_t(p)] < prio) atp.piece_priorities[std::size_t(p)] = prio;
        }
    }
    for (int p : touch)
        if (p >= 0 && p < n) atp.piece_priorities[std::size_t(p)] = lt::dont_download;
}

bool Worker::swapAsideNow(const Torrent &t) const
{
    return t.swap.step == Torrent::Swap::Removing || t.swap.step == Torrent::Swap::Adding || t.swap.step == Torrent::Swap::Settling;
}

// the ops put off (D4), in the order they were asked: those of the put back first. Later (from the event loop): the
// step that runs them ends first
void Worker::swapRunOps(Torrent &t)
{
    auto ops = std::move(t.putBackOps);
    t.putBackOps.clear();
    for (auto &op : t.swapOps) ops.push_back(std::move(op));
    t.swapOps.clear();
    for (auto &op : ops) QTimer::singleShot(0, this, std::move(op));
}

void Worker::swapRunPutBackOps(Torrent &t)
{
    auto ops = std::move(t.putBackOps);
    t.putBackOps.clear();
    for (auto &op : ops) QTimer::singleShot(0, this, std::move(op));
}

// [frag-611] review D4: the torrent is removed while a drop runs, or before a drop a stop cut is taken up: its files under
// their names again first, the drop ends here. A file whose name is taken stays under its hidden name; with its files
// deleted it goes too (it is the torrent's)
void Worker::swapForRemoval(Torrent &t, bool deleteFiles)
{
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "removed while files of it are dropped: they are put back under their names first";
    if (t.swap.step == Torrent::Swap::None) {   // not taken up yet: what the record notes
        const QVariantMap d = t.rec.drop;
        for (const QVariant &v : d.value(QStringLiteral("files")).toList()) t.swap.files << v.toInt();
        const QVariantMap aside = d.value(QStringLiteral("aside")).toMap();
        for (auto it = aside.cbegin(); it != aside.cend(); ++it) t.swap.aside.insert(it.key(), it.value().toString());
        t.swap.taken = intSet(d.value(QStringLiteral("taken")));
        for (const QVariant &v : d.value(QStringLiteral("content")).toList()) t.swap.content << contentFromVariant(v.toMap());
    }
    if (!t.swap.aside.isEmpty()) swapPutBack(t);
    QStringList left;
    for (auto it = t.swap.aside.cbegin(); it != t.swap.aside.cend(); ++it) left << it.value();
    for (const TorrentFileContent &c : std::as_const(t.swap.content))
        if (!c.at.isEmpty() && QFileInfo::exists(c.at)) left << c.at;
    for (const QString &f : std::as_const(left)) {
        if (deleteFiles && QFile::remove(f)) continue;
        qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "a file of a drop stays under its hidden name:" << userText(f);
    }
    QFile::remove(sidecarFile(t.id));
    t.rec.drop.clear();
    t.swap = {};
    swapRunOps(t);   // a move or a check after the removal finds no torrent
}


void Worker::swapRelease(Torrent &t)
{
    Torrent::Swap &s = t.swap;
    s.step = Torrent::Swap::Released;
    s.serial = newDropSerial();
    t.lastDropSerial = s.serial;
    s.lastSnap.reset();
    for (TorrentFileContent &c : s.content)   // the origins as noted last (a change by somebody else took one away)
        c.origin = t.rec.absent.contains(c.index) ? t.rec.origins.value(c.index) : QVariantMap();
    qint64 blockBytes = 0;
    int withOrigin = 0;
    for (const TorrentFileContent &c : std::as_const(s.content)) {
        withOrigin += c.origin.isEmpty() ? 0 : 1;
        for (const TorrentContentPart &cp : c.parts) blockBytes += cp.written ? cp.length : 0;
    }
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "unwanted files" << (s.fullCheck ? "released (a check follows):" : "out of the torrent while it runs:")
                           << s.files.size() << "(" << withOrigin << "made by libtorrent," << blockBytes << "bytes in blocks of pieces it does not have )";
    if (t.rowlessAfterSwap) {   // [seed-611] its row went: no engine deletes, nothing goes, the pieces are written back
        qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "its row went while files were dropped: they stay";
        swapFilesDone(t, false);
        return;
    }
    post([sink = m_sink, snaps = QList<TorrentSnapshot>{makeSnapshot(t)}] { sink->wSnapshots(snaps); });
}

// [seed-611] the row goes while a drop runs (keepWithoutRow): without its row when the drop has ended. Released
// already: the engine decides on those files and answers (dropFilesDone) before its row goes
void Worker::swapRowGoes(Torrent &t)
{
    t.rowlessAfterSwap = true;
}

void Worker::swapRowlessNow(Torrent &t)
{
    if (!std::exchange(t.rowlessAfterSwap, false))
        return;
    const QString id = t.id;
    QTimer::singleShot(0, this, [this, id] { keepWithoutRow(id); });
}

// the engine has deleted what it may
void Worker::swapFilesDone(Torrent &t, bool removed)
{
    Torrent::Swap &s = t.swap;
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "unwanted files" << (removed ? "went:" : "stay:") << s.files.size();
    // [frag-611] a file decided where it is (its name held another file) that stays: under a free name of its own beside
    // it, so that it is no hidden file nothing knows of (review D1)
    if (t.ti) {
        const lt::file_storage &fs = t.ti->layout();
        const std::string save = t.haveStatus && !t.st.save_path.empty() ? t.st.save_path : t.rec.savePath.toStdString();
        for (TorrentFileContent &c : s.content) {
            if (c.at.isEmpty() || !QFileInfo(c.at).isFile() || c.index < 0 || c.index >= fs.num_files()) continue;
            // only a file the torrent had whole: the library may hash and offer the visible name later. An incomplete one keeps
            // the hidden name, which is never shared (Library: OctoMX's own work files)
            qint64 verified = 0;
            for (const TorrentContentPart &cp : std::as_const(c.parts)) verified += cp.written ? 0 : cp.length;
            const qint64 whole = fs.file_size(lt::file_index_t(c.index));
            if (whole <= 0 || verified != whole || QFileInfo(c.at).size() != whole) {   // the size: cut short by another program
                qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "file" << c.index
                                          << "of a drop is incomplete and stays under its hidden name (it is never shared):" << userText(c.at);
                continue;
            }
            const QFileInfo named(QString::fromStdString(diskPath(fs, t.rec.names, lt::file_index_t(c.index), save)));
            const QString to = QDir(named.absolutePath()).filePath(mx::names::freeName(named.absolutePath(), named.fileName()));
            if (mx::names::renameNoReplace(c.at, to) == mx::names::MoveResult::Done) {
                qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "file" << c.index << "of a drop stays and its name holds another file: it is now" << userText(to);
                c.at.clear();
            } else {
                qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "file" << c.index << "of a drop stays under its hidden name:" << userText(c.at);
            }
        }
    }
    if (Q_UNLIKELY(qEnvironmentVariableIntValue("MX_TEST_DROP_CRASH_AT") == 5)) {   // [frag-611] test seam
        qCWarning(lcBt) << "MX_TEST_DROP_CRASH_AT=5: the process ends after the delete, before the pieces are written back";
        std::_Exit(3);
    }
    if (s.fullCheck) {
        s.step = Torrent::Swap::Checking;
        recheck(t.id);
        return;
    }
    s.step = Torrent::Swap::Readding;
    for (auto it = s.readd.begin(); it != s.readd.end();)   // D1: nothing into a name that holds another file
        it = swapTouchesTaken(t, *it) ? s.readd.erase(it) : std::next(it);
    for (int p : s.readd) s.readdQueue.push_back(p);
    s.pendingReadd = s.readd;
    swapNoteOwnWrites(t);
    swapReaddNext(t);
}

// [frag-611] D1: the piece reaches into a file that goes whose name holds another file now
bool Worker::swapTouchesTaken(const Torrent &t, int piece) const
{
    if (t.swap.taken.empty() || !t.ti) return false;
    const lt::file_storage &fs = t.ti->layout();
    for (const lt::file_slice &sl : fs.map_block(lt::piece_index_t(piece), 0, fs.piece_size(lt::piece_index_t(piece))))
        if (sl.size > 0 && t.swap.taken.count(static_cast<int>(sl.file_index))) return true;
    return false;
}

// [frag-611] review D6: the files the pieces written back reach into (other than those that go) change by OctoMX's own
// write: noted as OctoMX's at the end, after the flush (swapEnd), when each is still the file noted right before. Not
// looked at by the rule here: libtorrent opens a file it writes with a truncate to its size, which moves its change time
// too (at a start that takes a drop up, before anything is written back)
void Worker::swapNoteOwnWrites(Torrent &t)
{
    Torrent::Swap &s = t.swap;
    if (!t.ti) return;
    const lt::file_storage &fs = t.ti->layout();
    const std::string save = t.haveStatus && !t.st.save_path.empty() ? t.st.save_path : t.rec.savePath.toStdString();
    for (int p : s.readd)
        for (const lt::file_slice &sl : fs.map_block(lt::piece_index_t(p), 0, fs.piece_size(lt::piece_index_t(p)))) {
            const int f = static_cast<int>(sl.file_index);
            if (sl.size <= 0 || s.files.contains(f) || s.ownWrites.count(f) || !t.rec.origins.contains(f)) continue;
            const mx::FileIdentity o = mx::FileIdentity::fromVariant(t.rec.origins.value(f));
            if (o.sameFile(mx::fileIdentityOf(QString::fromStdString(diskPath(fs, t.rec.names, lt::file_index_t(f), save))))) s.ownWrites.insert(f);
        }
}

void Worker::swapChecked(Torrent &t)
{
    Torrent::Swap &s = t.swap;
    s.step = Torrent::Swap::Readding;
    s.fullCheck = true;
    const lt::torrent_status now = t.h.status(lt::torrent_handle::query_pieces);
    for (auto it = s.readd.begin(); it != s.readd.end();)   // D1
        it = swapTouchesTaken(t, *it) ? s.readd.erase(it) : std::next(it);
    for (int p : s.readd)
        if (!(p < int(now.pieces.size()) && now.pieces[lt::piece_index_t(p)])) {
            s.readdQueue.push_back(p);
            s.pendingReadd.insert(p);
        }
    swapNoteOwnWrites(t);
    swapReaddNext(t);
}

void Worker::swapReaddNext(Torrent &t)
{
    Torrent::Swap &s = t.swap;
    if (!t.inSession) return;
    QFile f(sidecarFile(t.id));
    const bool open = f.open(QIODevice::ReadOnly);
    while (!s.readdQueue.empty()) {
        const int p = s.readdQueue.front();
        const auto at = s.at.find(p);
        const qint64 size = at == s.at.end() ? 0 : at->second.second;
        if (s.readdBytes > 0 && s.readdBytes + size > kSwapMemory) break;
        s.readdQueue.pop_front();
        if (t.h.have_piece(lt::piece_index_t(p))) {   // fetched meanwhile
            s.pendingReadd.erase(p);
            continue;
        }
        std::vector<char> buf(std::size_t(qMax<qint64>(0, size)));
        const bool read = open && at != s.at.end() && f.seek(at->second.first) && f.read(buf.data(), size) == size;
        // review D3: add_piece writes first and checks after: bytes that are not the piece's (a damaged sidecar) would be
        // in the wanted files already. Hashed here, before anything is written
        const bool same = read && t.ti->v1() && lt::hasher(buf.data(), int(size)).final() == t.ti->hash_for_piece(lt::piece_index_t(p));
        if (!same) {
            qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "piece" << p << (read ? "in the sidecar is not the torrent's" : "cannot be read from the sidecar")
                                      << ": nothing written, a check of the whole torrent";
            s.readdQueue.clear();
            s.pendingReadd.clear();
            s.fullCheck = true;
            s.step = Torrent::Swap::Checking;
            s.readd.clear();   // nothing to write back after the check: libtorrent fetches what is missing
            recheck(t.id);
            return;
        }
        s.readdBytes += size;
        t.h.add_piece(lt::piece_index_t(p), std::move(buf), lt::torrent_handle::overwrite_existing);
    }
    if (s.pendingReadd.empty() && s.readdQueue.empty() && !s.endFlush) {
        // their bytes are verified, perhaps not yet written: the end (file times, the sidecar removed) after a flush
        s.endFlush = true;
        askFlush(t);
        s.flushAt = t.flushesAsked;
    }
}

void Worker::swapPieceDone(Torrent &t, int piece, bool ok)
{
    Torrent::Swap &s = t.swap;
    if (!s.pendingReadd.erase(piece)) return;
    s.readdBytes = qMax<qint64>(0, s.readdBytes - t.ti->piece_size(lt::piece_index_t(piece)));
    if (!ok) {
        // the bytes of the sidecar are not the torrent's: the whole torrent is checked (the safe way)
        qCWarning(lcBt).noquote() << "torrent" << t.id.left(8) << "piece" << piece << "from the sidecar failed its hash: a check of the whole torrent";
        s.readdQueue.clear();
        s.pendingReadd.clear();
        s.readd.clear();
        s.fullCheck = true;
        s.step = Torrent::Swap::Checking;
        recheck(t.id);
        return;
    }
    swapReaddNext(t);
}

void Worker::swapEnd(Torrent &t, const QString &how)
{
    Torrent::Swap s = std::move(t.swap);
    t.swap = {};
    t.lastSwapMs = m_clock.elapsed();
    if (t.inSession && t.ti) {
        std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>> v;
        for (int p : s.touch)
            if (!t.reserved.count(p)) v.emplace_back(lt::piece_index_t(p), naturalPiecePriority(t, p));
        if (!v.empty()) t.h.prioritize_pieces(v);
    }
    // the complete wanted files the edges were written into hold the same bytes: their time as before
    int times = 0;
    if (!s.fullCheck)
        for (auto it = s.neighbours.cbegin(); it != s.neighbours.cend(); ++it) {
            QFile f(it.key());
            if (QFileInfo(it.key()).size() != it.value().first || !f.open(QIODevice::ReadWrite)) continue;
            if (f.setFileTime(QDateTime::fromMSecsSinceEpoch(it.value().second), QFileDevice::FileModificationTime)) {
                ++times;
                f.close();
                // OctoMX's own change of the file's time: noted, else it would count as somebody else's write
                if (t.ti) {
                    const lt::file_storage &fs = t.ti->layout();
                    const std::string save = t.haveStatus && !t.st.save_path.empty() ? t.st.save_path : t.rec.savePath.toStdString();
                    for (int i = 0; i < fs.num_files(); ++i)
                        if (QString::fromStdString(diskPath(fs, t.rec.names, lt::file_index_t(i), save)) == it.key())
                            lookOrigin(t, i, Look::Ours);
                }
            }
        }
    for (int f : s.ownWrites)   // D6: the write back is over and flushed: OctoMX's own change
        lookOrigin(t, f, Look::Ours);
    QFile::remove(sidecarFile(t.id));
    t.rec.drop.clear();
    persistRecord(t);
    // a file of the drop that is wanted again and still there: its pieces were forgotten, a check finds them
    bool recheckNow = false;
    if (!s.fullCheck && t.inSession && t.ti) {
        const lt::file_storage &fs = t.ti->layout();
        const std::string save = t.haveStatus && !t.st.save_path.empty() ? t.st.save_path : t.rec.savePath.toStdString();
        for (int i : std::as_const(s.files))
            if (std::size_t(i) < t.filePrio.size() && t.filePrio[std::size_t(i)] != lt::dont_download
                && QFileInfo(QString::fromStdString(diskPath(fs, t.rec.names, lt::file_index_t(i), save))).isFile())
                recheckNow = true;
    }
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "drop of unwanted files done:" << int(s.readd.size()) << "shared pieces" << how
                           << "(" << times << "file times kept )" << (recheckNow ? "; a file of it is wanted again: checked" : "");
    const int asked = t.resumeAsked;
    requestResume(t);
    // D4: a move, rename or check put off runs when that save has answered (its writing syncs the files: under Windows
    // a move at the same moment found them open)
    if (t.resumeAsked > asked && !(t.putBackOps.empty() && t.swapOps.empty())) t.swapOpsAt = t.resumeAsked;
    else swapRunOps(t);
    if (recheckNow) recheck(t.id);
    post([sink = m_sink, snaps = QList<TorrentSnapshot>{makeSnapshot(t)}] { sink->wSnapshots(snaps); });
    swapRowlessNow(t);
}

// at the add after a start: a drop that a crash cut (Record::drop). Its resume data has the mark: it was in effect, the
// release and the writing back follow. "check": the whole torrent is checked first (the delete may have begun)
void Worker::swapRecover(Torrent &t)
{
    const QVariantMap d = t.rec.drop;
    Torrent::Swap s;
    s.recovered = true;
    s.mark = d.value(QStringLiteral("mark")).toString();
    for (const QVariant &v : d.value(QStringLiteral("files")).toList()) s.files << v.toInt();
    s.touch = intSet(d.value(QStringLiteral("touch")));
    for (const QVariant &v : d.value(QStringLiteral("at")).toList()) {
        const QVariantList l = v.toList();
        if (l.size() != 3) continue;
        s.at[l.at(0).toInt()] = {l.at(1).toLongLong(), l.at(2).toInt()};
        s.readd.insert(l.at(0).toInt());
    }
    for (const QVariant &v : d.value(QStringLiteral("content")).toList()) s.content << contentFromVariant(v.toMap());
    const QVariantMap nb = d.value(QStringLiteral("neighbours")).toMap();
    for (auto it = nb.cbegin(); it != nb.cend(); ++it) {
        const QVariantList l = it.value().toList();
        if (l.size() == 2) s.neighbours.insert(it.key(), {l.at(0).toLongLong(), l.at(1).toLongLong()});
    }
    const QVariantMap aside = d.value(QStringLiteral("aside")).toMap();
    for (auto it = aside.cbegin(); it != aside.cend(); ++it) s.aside.insert(it.key(), it.value().toString());
    s.taken = intSet(d.value(QStringLiteral("taken")));
    s.startedMs = m_clock.elapsed();
    s.fullCheck = d.value(QStringLiteral("check")).toBool();
    t.swap = std::move(s);
    swapApplyHolds(t);
    // as after the add of a drop: put back and released when libtorrent has checked the resume data; with "check" the
    // whole torrent is checked after the delete
    t.swap.step = Torrent::Swap::Settling;
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "a drop of files a stop cut: taken up (" << t.swap.files.size() << "files,"
                           << int(t.swap.readd.size()) << "pieces to write back" << (t.swap.fullCheck ? ", a check of the whole torrent after the delete )" : ")");
}

// [frag-611] point 3: while edges are away the snapshot shows them as the wanted files have them
void Worker::swapMask(const Torrent &t, TorrentSnapshot &s) const
{
    const Torrent::Swap &w = t.swap;
    if (w.step == Torrent::Swap::None || w.fullCheck || !t.ti || s.have.size() != t.ti->num_pieces()) return;
    if (w.step == Torrent::Swap::Reading || w.step == Torrent::Swap::Flushing || w.step == Torrent::Swap::Saving) return;   // still had
    const lt::file_storage &fs = t.ti->layout();
    for (int p : w.readd) {
        if (p < 0 || p >= s.have.size() || s.have.testBit(p)) continue;
        s.have.setBit(p);
        for (const lt::file_slice &sl : fs.map_block(lt::piece_index_t(p), 0, fs.piece_size(lt::piece_index_t(p)))) {
            const int f = static_cast<int>(sl.file_index);
            if (sl.size <= 0 || f >= s.files.size() || w.files.contains(f)) continue;
            TorrentFile &tf = s.files[f];
            tf.done = qMin(tf.size, tf.done + sl.size);
            if (tf.priority > 0) s.totalDone += sl.size;
        }
    }
    s.totalDone = qMin(s.totalDone, s.totalSize);
}

} // namespace bt
} // namespace mx
