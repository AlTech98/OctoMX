// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: libtorrent session worker (runs in its own thread).
#include "bt_worker.h"
#include "mx/seed_limit.h"
#include "bt_i2p.h"
#include "bt_pacing.h"
#include "bt_rename.h"            // [iss-12]
#include "mx/download_order.h"   // [dl-1]
#include "mx/durable_file.h"     // [safe-1]
#include "mx/log_text.h"
#include "mx/ui_text.h"

#include <QtCore/QDir>
#include <cerrno>
#include <climits>
#include <cstring>
#include <algorithm>
#include <future>
#include <thread>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRandomGenerator>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtCore/QUrl>

#include <libtorrent/alert_types.hpp>
#include <libtorrent/operations.hpp>
#include <libtorrent/socket_type.hpp>
#include <libtorrent/announce_entry.hpp>
#include <libtorrent/bdecode.hpp>
#include <libtorrent/bencode.hpp>
#include <libtorrent/hasher.hpp>
#include <libtorrent/ip_filter.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/peer_class.hpp>
#include <libtorrent/peer_info.hpp>
#include <libtorrent/read_resume_data.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/session_params.hpp>
#include <libtorrent/session_stats.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/write_resume_data.hpp>

#ifndef Q_OS_WIN
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mx {
namespace bt {

namespace {

constexpr lt::status_flags_t kStatusFlags = lt::torrent_handle::query_pieces | lt::torrent_handle::query_name
                                            | lt::torrent_handle::query_save_path;

QString qs(const std::string &s) { return QString::fromStdString(s); }

// [eng-1] a key of OctoMX's own in the resume data writeResume() writes (libtorrent ignores it, and drops it when it is
// read and written again): this resume data claims only pieces whose files were synced first. Resume data without
// it (written by 5.2 to 5.5, which synced nothing, by a later version before 6.01, or at the add) is not trusted:
// every file is synced once at the next save, as before 6.01
constexpr char kSyncedKey[] = "octomx-synced";

bool resumeSyncedMark(const QByteArray &resume)
{
    lt::error_code ec;
    const lt::bdecode_node n = lt::bdecode(lt::span<char const>(resume.constData(), resume.size()), ec);
    return !ec && n.type() == lt::bdecode_node::dict_t && n.dict_find_int_value(kSyncedKey, 0) == 1;
}

QString sessionFile(const QString &dataDir) { return dataDir + QStringLiteral("/session.dat"); }
QString recordFile(const QString &dataDir, const QString &id) { return Worker::torrentsDir(dataDir) + QLatin1Char('/') + id + QStringLiteral(".json"); }
QString resumeFile(const QString &dataDir, const QString &id) { return Worker::torrentsDir(dataDir) + QLatin1Char('/') + id + QStringLiteral(".fastresume"); }
QString seedUploadsFile(const QString &dataDir) { return dataDir + QStringLiteral("/seed-uploads.json"); }
QString torrentFile(const QString &dataDir, const QString &id) { return Worker::torrentsDir(dataDir) + QLatin1Char('/') + id + QStringLiteral(".torrent"); }

QByteArray toBytes(const std::vector<char> &v) { return QByteArray(v.data(), int(v.size())); }

bool isChecking(lt::torrent_status::state_t s)
{
    return s == lt::torrent_status::checking_files || s == lt::torrent_status::checking_resume_data;
}

bool needSave(const lt::torrent_status &st) { return st.need_save_resume_data != lt::resume_data_flags_t{}; }

// [safe-1] the files of a torrent on disk (pad files excluded)
QStringList payloadFiles(const lt::torrent_info &ti, const QMap<int, QString> &names, const std::string &savePath)
{
    QStringList out;
    const lt::file_storage &fs = ti.layout();
    for (const lt::file_index_t i : fs.file_range())
        if (!(fs.file_flags(i) & lt::file_storage::flag_pad_file))
            out << QString::fromStdString(diskPath(fs, names, i, savePath));   // [iss-12] renamed files where they are
    return out;
}

// [safe-1] test seam: a finished piece is "written, not synced" for the power cut journal
void notePieceWritten(const lt::torrent_info &ti, const QMap<int, QString> &names, const std::string &savePath, lt::piece_index_t piece)
{
    const lt::file_storage &fs = ti.layout();
    for (const lt::file_slice &s : fs.map_block(piece, 0, fs.piece_size(piece)))
        if (!(fs.file_flags(s.file_index) & lt::file_storage::flag_pad_file))
            durable::noteWritten(QString::fromStdString(diskPath(fs, names, s.file_index, savePath)), s.offset, s.size);
}

} // namespace

// ------------------------------------------------------------------------------------------------
QByteArray v1PieceHashes(const lt::torrent_info &ti)
{
    QByteArray out;
    if (!ti.info_hashes().has_v1() || !ti.is_valid())
        return out;
    const int n = ti.num_pieces();
    out.reserve(n * 20);
    for (int i = 0; i < n; ++i) {
        const lt::sha1_hash h = ti.hash_for_piece(lt::piece_index_t(i));
        out.append(h.data(), int(h.size()));
    }
    return out;
}

TorrentSnapshot snapshotFromParams(const lt::add_torrent_params &atp, const Record &rec)
{
    TorrentSnapshot s;
    s.id = rec.id;
    s.savePath = atp.save_path.empty() ? rec.savePath : qs(atp.save_path);
    s.added = rec.added;
    s.uploadedBytes = atp.total_uploaded;   // [ui-l]
    s.seededPath = rec.seededPath;
    s.i2pMode = rec.i2p;   // [i2p-1]
    s.ranOpenly = !rec.notRun;
    const auto ti = atp.ti;
    s.name = ti && ti->is_valid() ? qs(ti->name()) : (!atp.name.empty() ? qs(atp.name) : rec.name);
    if (s.name.isEmpty())
        s.name = rec.id;
    const bool userPaused = (atp.flags & lt::torrent_flags::paused) && !(atp.flags & lt::torrent_flags::auto_managed);
    s.paused = userPaused;
    s.seedPaused = rec.seedPaused;   // [iss-5]
    s.state = userPaused ? TransferState::Paused : TransferState::Queued;
    s.statusText = transferStateText(s.state);
    if (rec.startAfter > QDateTime::currentMSecsSinceEpoch())   // [i2p-1]
        s.statusText = MX_TR("Starts at %1: a change to or from I2P waits, so that it is not seen")
                           .arg(outsideText(QDateTime::fromMSecsSinceEpoch(rec.startAfter + 59999).toString(QStringLiteral("HH:mm"))));
    if (ti && ti->is_valid()) {
        s.hasMetadata = true;
        s.pieceLength = ti->piece_length();
        s.numPieces = ti->num_pieces();
        s.have.resize(s.numPieces);
        for (int i = 0; i < s.numPieces && i < int(atp.have_pieces.size()); ++i)
            if (atp.have_pieces[lt::piece_index_t(i)])
                s.have.setBit(i);
        const lt::file_storage &fs = ti->layout();
        for (int i = 0; i < fs.num_files(); ++i) {
            const lt::file_index_t fi(i);
            TorrentFile f;
            f.path = qs(fs.file_path(fi));
            f.size = fs.file_size(fi);
            f.offset = fs.file_offset(fi);
            int prio = 4;
            if (fs.pad_file_at(fi))
                prio = 0;
            else if (i < int(atp.file_priorities.size()))
                prio = int(static_cast<std::uint8_t>(atp.file_priorities[std::size_t(i)]));
            else if (atp.flags & lt::torrent_flags::default_dont_download)
                prio = 0;
            f.priority = prio;
            // estimate from the have bitfield (full pieces inside the file)
            if (f.size > 0 && s.pieceLength > 0) {
                const int first = int(f.offset / s.pieceLength);
                const int last = int((f.offset + f.size - 1) / s.pieceLength);
                qint64 done = 0;
                for (int p = first; p <= last && p < s.numPieces; ++p) {
                    if (!s.have.testBit(p))
                        continue;
                    const qint64 ps = qint64(p) * s.pieceLength;
                    const qint64 pe = qMin<qint64>(ps + ti->piece_size(lt::piece_index_t(p)), ti->total_size());
                    done += qMin(pe, f.offset + f.size) - qMax(ps, f.offset);
                }
                f.done = done;
            }
            if (prio > 0) {
                s.totalSize += f.size;
                s.totalDone += f.done;
            }
            s.files.append(f);
        }
        noteNamesIn(s, ti->layout(), qs(ti->name()), rec.names);   // [iss-12]
    }
    return s;
}

// ------------------------------------------------------------------------------------------------
Worker::Worker(QObject *sinkObject, WorkerSink *sink, const QString &dataDir)
    : m_sinkObj(sinkObject), m_sink(sink), m_dataDir(dataDir)
{
}

Worker::~Worker()
{
    if (m_ses) {
        m_ses->set_alert_notify([] {});
        lt::session_proxy proxy = m_ses->abort();
        m_ses.reset();
    }
}

void Worker::post(std::function<void()> fn)
{
    QObject *obj = m_sinkObj.data();
    if (!obj)
        return;
    QMetaObject::invokeMethod(obj, std::move(fn), Qt::QueuedConnection);
}

Worker::Torrent *Worker::find(const QString &id)
{
    auto it = m_t.find(id);
    return it == m_t.end() ? nullptr : &it->second;
}

bool Worker::defer(Torrent *t, std::function<void()> op)
{
    if (!t || t->inSession || t->removing)
        return false;
    t->pendingOps.push_back(std::move(op));
    return true;
}

Worker::Torrent *Worker::find(const lt::torrent_handle &h)
{
    auto it = m_byHandle.find(h);
    if (it == m_byHandle.end())
        return nullptr;
    return find(it->second);
}

// [lt-1] 0 (random) and "random ports": a port that works for TCP and UDP, chosen once per start. The
// same port on every address, so the port we tell the router, the trackers and the DHT is the right one
int Worker::listenPortFor(const Config &cfg)
{
    if (!cfg.randomizePorts && cfg.listenPort > 0)
        return cfg.listenPort;
    return pickListenPort(cfg.bindAddresses, cfg.ipv6);
}

// ------------------------------------------------------------------------------------------------ init
void Worker::init(const Config &cfg, const QStringList &userNodes, const QStringList &userTrackers)
{
    m_clock.start();
    m_cfg = cfg;
    m_userNodes = userNodes;
    m_userTrackers = userTrackers;
    QDir().mkpath(torrentsDir(m_dataDir));
    m_port = listenPortFor(cfg);

    lt::session_params sp;
    const QByteArray state = readFile(sessionFile(m_dataDir));
    if (!state.isEmpty()) {
        try {
            lt::error_code ec;
            lt::bdecode_node n = lt::bdecode(lt::span<char const>(state.constData(), state.size()), ec);
            if (!ec)
                sp = lt::read_session_params(n, lt::session_handle::save_dht_state);
            else
                qCWarning(lcBt) << "session.dat unreadable:" << qs(ec.message());
        } catch (const std::exception &e) {
            qCWarning(lcBt) << "session.dat rejected:" << e.what();
        }
    }
    sp.settings = makeSettingsPack(m_cfg, false, m_port, m_userNodes, m_downBps, m_upBps);
    sp.flags = lt::session::paused;
    m_ses = std::make_unique<lt::session>(std::move(sp));
    m_streamPeersKept = false;   // [str-1] a new session starts with the defaults
    m_ses->add_extension(makePacingPlugin(m_pacing));   // [bw-2] per-peer queue under a limit
    m_ses->add_extension(makeNamesWaitPlugin(m_namesWait));   // [iss-12] its seeds come back at once after the names
    m_ses->set_alert_notify([this] { scheduleAlerts(); });

    m_idxDhtNodes = lt::find_metric_idx("dht.dht_nodes");
    m_idxRecv = lt::find_metric_idx("net.recv_bytes");
    m_idxSent = lt::find_metric_idx("net.sent_bytes");
    m_idxRecvPayload = lt::find_metric_idx("net.recv_payload_bytes");
    m_idxSentPayload = lt::find_metric_idx("net.sent_payload_bytes");
    m_idxDhtIn = lt::find_metric_idx("dht.dht_bytes_in");
    m_idxDhtOut = lt::find_metric_idx("dht.dht_bytes_out");
    m_idxTrackerIn = lt::find_metric_idx("net.recv_tracker_bytes");
    m_idxTrackerOut = lt::find_metric_idx("net.sent_tracker_bytes");
    m_idxLimDownBytes = lt::find_metric_idx("net.limiter_down_bytes");   // [bw-2]
    m_idxDownPeers = lt::find_metric_idx("peer.num_peers_down_requests");
    m_idxUpPeers = lt::find_metric_idx("peer.num_peers_up_requests");
    m_idxLimUpBytes = lt::find_metric_idx("net.limiter_up_bytes");
    m_idxIncoming = lt::find_metric_idx("net.has_incoming_connections");
    m_idxDhtMsgIn = lt::find_metric_idx("dht.dht_messages_in");   // [diag-1]
    m_idxDhtDropped = lt::find_metric_idx("dht.dht_messages_in_dropped");   // [iss-47] round 3

    m_tick = new QTimer(this);
    m_tick->setInterval(1000);
    connect(m_tick, &QTimer::timeout, this, &Worker::tick);
    m_tick->start();
    // [bw-2] libtorrent's traffic reaches the shared budget (and the Bandwidth graph) every 100 ms:
    // once a second, its bytes came as one batch, so the graph's samples held 0, 1 or 2 seconds of it
    // and the other networks took the whole limit until the batch was charged, then stopped
    m_statsTimer = new QTimer(this);
    m_statsTimer->setInterval(100);
    m_statsTimer->setTimerType(Qt::PreciseTimer);
    connect(m_statsTimer, &QTimer::timeout, this, [this] { if (m_ses) m_ses->post_session_stats(); });
    m_statsTimer->start();
    m_saveTimer = new QTimer(this);
    m_saveTimer->setInterval(30000);
    connect(m_saveTimer, &QTimer::timeout, this, &Worker::periodicSave);
    m_saveTimer->start();
    m_stateTimer = new QTimer(this);
    m_stateTimer->setInterval(5 * 60000);
    connect(m_stateTimer, &QTimer::timeout, this, &Worker::saveSessionState);
    m_stateTimer->start();

    m_writtenTimer = new QTimer(this);   // [lt-1]
    m_writtenTimer->setSingleShot(true);
    connect(m_writtenTimer, &QTimer::timeout, this, &Worker::checkWritten);

    applyPeerClassFilter();
    if (m_cfg.i2pOnly)
        applyIpFilter();
    loadPersisted();
}

void Worker::loadPersisted()
{
    QDir d(torrentsDir(m_dataDir));
    const QStringList recs = d.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    QList<TorrentSnapshot> snaps;
    int loaded = 0;
    const QVariantMap sent = QJsonDocument::fromJson(readFile(seedUploadsFile(m_dataDir))).object().toVariantMap();   // [lt-1]
    for (auto it = sent.cbegin(); it != sent.cend(); ++it)
        m_seedUploads.insert(it.key(), it.value().toLongLong());
    // [iss-9] the records are read side by side: thousands of small files (one per torrent), and with a cold
    // disk cache most of the time goes to waiting for each of them
    QElapsedTimer clock;
    clock.start();
    std::vector<QJsonDocument> docs(std::size_t(recs.size()));
    {
        const int parts = int(qBound(qsizetype(1), recs.size() / 64, qsizetype(8)));
        std::vector<std::future<void>> readers;
        for (int p = 0; p < parts; ++p)
            readers.push_back(std::async(std::launch::async, [&recs, &docs, &d, p, parts] {
                for (qsizetype i = p; i < recs.size(); i += parts)
                    docs[std::size_t(i)] = QJsonDocument::fromJson(readFile(d.filePath(recs.at(i))));
            }));
        for (auto &r : readers)
            r.get();
    }
    const qint64 readMs = clock.elapsed();
    for (qsizetype i = 0; i < recs.size(); ++i) {
        const QString &fn = recs.at(i);
        const QJsonDocument &doc = docs[std::size_t(i)];
        Record rec = Record::fromVariant(doc.object().toVariantMap());
        if (rec.id.isEmpty())
            rec.id = QFileInfo(fn).completeBaseName();
        // [i2p-1] a change to "only over I2P" that a crash or a locked file left half done: the hidden side has it
        if (!m_cfg.i2pOnly && QFile::exists(recordFile(m_dataDir + QStringLiteral("/i2p"), rec.id))) {
            qCInfo(lcBt) << "torrent" << rec.id.left(8) << "is only used over I2P: its open record is removed";
            deletePersisted(rec.id);
            continue;
        }
        // [iss-9] a shared file seeded as a torrent (bt/seedLibrary): added after init(), a batch at a time
        // (restoreLibraryBatch()). There can be thousands, and the program's start waits for init(): the
        // session listens, and the user's own torrents are back, without waiting for them
        if (doc.isObject() && !rec.seededPath.isEmpty() && !m_cfg.i2pOnly && rec.startAfter <= 0 && !m_libPendingIds.contains(rec.id)) {
            m_libPendingIds.insert(rec.id);
            m_libQueue.push_back(rec);
            continue;
        }
        if (restoreRecord(rec, doc.isObject(), &snaps))
            ++loaded;
    }
    m_libTotal = int(m_libQueue.size());
    m_libDone = 0;
    m_addedInInit = loaded;
    for (auto it = m_seedUploads.begin(); it != m_seedUploads.end();)   // [lt-1] removed since ([iss-9] or still to come)
        it = m_t.count(it.key()) || m_droppedSeeds.contains(it.key()) || m_libPendingIds.contains(it.key()) ? std::next(it) : m_seedUploads.erase(it);
    qCInfo(lcBt) << "restored" << loaded << "torrents from" << userText(torrentsDir(m_dataDir)) << "in" << clock.elapsed() << "ms ("
                 << recs.size() << "records read in" << readMs << "ms)";
    // [iss-9] the library seeds still to come: what their records say (the uploads of all sessions are in
    // m_seedUploads), so torrents() and what they uploaded are complete when init() returns
    for (const Record &rec : m_libQueue) {
        TorrentSnapshot sn;
        sn.id = rec.id;
        sn.name = !rec.name.isEmpty() ? rec.name : QFileInfo(rec.seededPath).fileName();
        sn.savePath = rec.savePath;
        sn.seededPath = rec.seededPath;
        sn.added = rec.added;
        sn.uploadedBytes = m_seedUploads.value(rec.id);
        sn.i2pMode = rec.i2p;
        sn.ranOpenly = !rec.notRun;
        sn.seedPaused = rec.seedPaused;
        sn.state = TransferState::Queued;
        sn.statusText = transferStateText(sn.state);
        TorrentFile f;
        f.path = sn.name;
        sn.files << f;
        snaps.append(sn);
    }
    // hand the preliminary snapshots to the facade (it is blocked in init(); it will process them).
    // [iss-9] in one go: thousands of queued calls cost the main thread more than the work they carry
    struct Prelim {
        TorrentSnapshot snap;
        QByteArray hashes;
        std::shared_ptr<const lt::torrent_info> ti;
    };
    std::vector<Prelim> prelim;
    prelim.reserve(std::size_t(snaps.size()));
    for (const TorrentSnapshot &s : snaps) {
        const Torrent *t = find(s.id);
        const bool lib = t && librarySeed(*t);
        prelim.push_back({s, t && t->ti && !lib ? v1PieceHashes(*t->ti) : QByteArray(), lib ? t->ti : nullptr});
    }
    post([sink = m_sink, prelim = std::move(prelim)] {
        for (const Prelim &p : prelim) {
            sink->wTorrentAdded(p.snap, p.snap.seededPath);   // [iss-9] also of a library seed still to come
            if (p.snap.hasMetadata)
                sink->wTorrentMetadata(p.snap.id, p.hashes, p.snap, p.ti);
        }
    });
    if (m_libTotal > 0) {
        qCInfo(lcBt) << m_libTotal << "shared files seeded as torrents follow, at most" << kLibraryBatch << "at a time";
        m_libStartMs = m_clock.elapsed();
        scheduleLibraryBatch();
    }
}

// [iss-9] the restore of one record (its resume data, its .torrent): false when it is not added (and why is logged)
bool Worker::restoreRecord(Record rec, bool haveRecord, QList<TorrentSnapshot> *snaps, const RecordFiles *files)
{
    lt::add_torrent_params atp;
    bool haveResume = false;
    const QString recordId = rec.id;   // the files were read under this name
    const QByteArray fr = files ? files->resume : readFile(resumeFile(m_dataDir, rec.id));
    if (!fr.isEmpty()) {
        lt::error_code ec;
        atp = lt::read_resume_data(lt::span<char const>(fr.constData(), fr.size()), ec);
        haveResume = !ec;
        if (ec)
            qCWarning(lcBt) << "fastresume of" << rec.id << "rejected:" << qs(ec.message());
    }
    if (!haveRecord && (!haveResume || (atp.flags & lt::torrent_flags::seed_mode))) {
        m_droppedSeeds.insert(rec.id);
        deletePersisted(rec.id);   // [lt-1] a library seed whose record a crash took: the library seeds it again
        return false;
    }
    // the .torrent file: the metadata, and what belongs to it but not to its info part (trackers, web
    // seeds, piece layers). Resume data written before libtorrent 2.1 (an add that never got to its
    // first save) may not have them, they were part of the torrent_info then
    if (!atp.ti || (atp.trackers.empty() && atp.url_seeds.empty())) {
        const QByteArray tf = files ? files->torrent : readFile(torrentFile(m_dataDir, rec.id));
        if (!tf.isEmpty()) {
            lt::error_code ec;
            lt::add_torrent_params fromFile = lt::load_torrent_buffer(lt::span<char const>(tf.constData(), tf.size()), ec, lt::load_torrent_limits{});
            if (!ec) {
                if (!haveResume) {
                    atp = std::move(fromFile);
                } else {
                    if (!atp.ti) atp.ti = fromFile.ti;
                    if (atp.trackers.empty()) {
                        atp.trackers = fromFile.trackers;
                        atp.tracker_tiers = fromFile.tracker_tiers;
                    }
                    if (atp.url_seeds.empty()) atp.url_seeds = fromFile.url_seeds;
                    if (atp.merkle_trees.empty()) {
                        atp.merkle_trees = fromFile.merkle_trees;
                        atp.merkle_tree_mask = fromFile.merkle_tree_mask;
                        atp.verified_leaf_hashes = fromFile.verified_leaf_hashes;
                    }
                }
            }
        }
    }
    if (!haveResume && !atp.ti) {
        if (rec.uri.startsWith(QLatin1String("magnet:"))) {
            lt::error_code ec;
            lt::parse_magnet_uri(rec.uri.toStdString(), atp, ec);
            if (ec) {
                qCWarning(lcBt) << "cannot restore" << rec.id << ":" << qs(ec.message());
                return false;
            }
        } else {
            qCWarning(lcBt) << "cannot restore" << rec.id << ": no resume data, no metadata";
            if (!rec.seededPath.isEmpty()) {   // [lt-1] as above
                m_droppedSeeds.insert(rec.id);
                deletePersisted(rec.id);
            }
            return false;
        }
    }
    if (!haveResume) {
        atp.flags = (lt::torrent_flags::default_flags | lt::torrent_flags::auto_managed) & ~lt::torrent_flags::paused;
        if (!rec.seededPath.isEmpty())   // [lt-1] a crash took the resume data (see librarySeed())
            atp.flags |= lt::torrent_flags::seed_mode;
    }
    if (!rec.seededPath.isEmpty())   // [lt-1] a library file is never written to (seeds of earlier versions)
        atp.flags |= lt::torrent_flags::upload_mode;
    // [bt-defaults] a library seed runs outside libtorrent's queue (see runAgain()): also one that 6.00 added
    // auto-managed or that waited in the queue then. Paused and not auto-managed is a pause that stays (the
    // user's, or the file is no longer shared)
    if (!rec.seededPath.isEmpty() && (!(atp.flags & lt::torrent_flags::paused) || (atp.flags & lt::torrent_flags::auto_managed)))
        atp.flags &= ~(lt::torrent_flags::paused | lt::torrent_flags::auto_managed);
    if (atp.save_path.empty())
        atp.save_path = rec.savePath.toStdString();
    // reservations are never persisted: piece priorities are re-derived from file priorities
    atp.piece_priorities.clear();
    atp.flags &= ~lt::torrent_flags::duplicate_is_error;
    const QString id = hexId(atp.ti ? atp.ti->info_hashes() : atp.info_hashes);
    if (id != rec.id)
        qCWarning(lcBt) << "record" << rec.id << "holds torrent" << id;
    if (m_t.count(id))
        return false;
    rec.id = id;
    Torrent &t = m_t[id];
    t.id = id;
    t.rec = rec;
    // [eng-1] its resume data claims only pieces whose files were synced (it has the mark kSyncedKey): no sync of
    // every file at the next save (one fdatasync per file on the worker's thread at every start: thousands of
    // files held BitTorrent still for many seconds on a busy disk). A seed of a library file never syncs
    // (librarySeed()); resume data libtorrent rejects makes it sync everything again (fastresume_rejected_alert)
    if (haveResume && rec.seededPath.isEmpty() && resumeSyncedMark(fr)) {
        t.resumeTrusted = true;
        t.syncAll = false;
    }
    t.torrentFileWritten = files && id == recordId ? files->torrentExists : QFileInfo::exists(torrentFile(m_dataDir, id));
    if (atp.ti == nullptr || !atp.ti->priv()) {
        for (const QString &u : m_userTrackers)
            if (std::find(atp.trackers.begin(), atp.trackers.end(), u.toStdString()) == atp.trackers.end())
                atp.trackers.push_back(u.toStdString());
    }
    applyTrackerEdit(atp, rec.trackers);   // [trk-1]
    atp.max_connections = m_cfg.maxConnectionsPerTorrent;
    atp.max_uploads = m_cfg.maxUploadsPerTorrent;
    if (!m_cfg.pex)
        atp.flags |= lt::torrent_flags::disable_pex;
    stripWebSeeds(atp, m_cfg.webSeeds);   // [net-3] off: libtorrent must never see them
    // torrent::init() calls we_have() → piece_finished_alert for every piece in the resume
    // data; those are not new verifications, so they are not reported again
    t.replayed.assign(atp.have_pieces.size(), false);
    for (std::size_t i = 0; i < t.replayed.size(); ++i)
        t.replayed[i] = atp.have_pieces[lt::piece_index_t(int(i))];
    if (librarySeed(t))   // [lt-1]
        atp.total_uploaded = qMax<std::int64_t>(atp.total_uploaded, m_seedUploads.value(id));
    t.uploadedAtStart = atp.total_uploaded;   // [ui-l]
    if (rec.seedPaused   // [iss-5] the user paused its seeding: also when the resume data was lost or older
        || (rec.notShared && !rec.seededPath.isEmpty()))   // [iss-47] B6 a library seed whose folder is offline
        atp.flags = (atp.flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed;
    prepareI2p(atp, m_cfg, rec);
    applyNamesAt(t, atp);   // [iss-12] each file under the name it is found under
    if (rec.seededPath.isEmpty())
        restoreNamesState(t, atp);   // [iss-12]
    snaps->append(snapshotFromParams(atp, t.rec));
    if (atp.ti)
        t.ti = atp.ti;
    if (const qint64 wait = rec.startAfter - QDateTime::currentMSecsSinceEpoch(); wait > 0) {   // [i2p-1] see releaseTorrent()
        t.later = std::make_shared<lt::add_torrent_params>(std::move(atp));
        QTimer::singleShot(int(qMin<qint64>(wait, 24 * 3600000LL)), this, [this, id] { releaseTorrent(id); });
    } else if (rec.notShared && !rec.seededPath.isEmpty()) {
        // [iss-47] B6 a library seed whose folder was offline: libtorrent would find its file missing, forget its
        // pieces and read the whole file again when it is back. It is added when the file is in the list again
        // (applySharing())
        t.later = std::make_shared<lt::add_torrent_params>(std::move(atp));
        qCInfo(lcBt) << "library seed" << id << "waits for its folder";
    } else {
        sessionAdd(t, std::move(atp));   // [probe-604]
    }
    return true;
}

void Worker::scheduleLibraryBatch()
{
    if (m_libBatchPosted)
        return;
    m_libBatchPosted = true;
    // [probe-604] test seam (tests/bt/tst_bt_parent.cpp): each batch that much later, so a test can ask for a file list
    // before a library seed of the same torrent comes
    const int seamMs = qEnvironmentVariableIntValue("MX_TEST_LIBRARY_BATCH_DELAY_MS");
    if (seamMs > 0) {
        QTimer::singleShot(seamMs, this, [this] { restoreLibraryBatch(); });
        return;
    }
    QMetaObject::invokeMethod(this, [this] { restoreLibraryBatch(); }, Qt::QueuedConnection);
}

void Worker::sessionAdd(Torrent &t, lt::add_torrent_params atp, bool openly)
{
    if (m_probes.count(t.id)) {
        t.later = std::make_shared<lt::add_torrent_params>(std::move(atp));
        t.behindProbe = true;
        qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "waits for the fetch of its file list to leave the session";
        stopProbe(t.id);
        return;
    }
    if (openly)
        noteRunsOpenly(t, &atp);
    m_ses->async_add_torrent(std::move(atp));
}

// [iss-9] the next batch of the library seeds of the last session. The next one follows when libtorrent has
// added these (their add alerts are here): libtorrent's own queue never holds more than a batch, so a
// change of the settings (going online: listening) or a torrent the user adds meanwhile waits for one batch
// at most, and the main thread gets one batch of snapshots at a time
void Worker::restoreLibraryBatch()
{
    m_libBatchPosted = false;
    if (!m_ses || !m_libInFlight.isEmpty() || m_libQueue.empty())
        return;
    QList<RestoredSeed> items;
    QList<QPair<QString, QString>> gone;   // (seeded path, record id) of those that do not come
    std::vector<Record> batch;
    while (int(batch.size()) < kLibraryBatch && !m_libQueue.empty()) {
        Record rec = std::move(m_libQueue.front());
        m_libQueue.pop_front();
        ++m_libDone;
        if (m_libPendingIds.remove(rec.id))   // else removed meanwhile (removeTorrent())
            batch.push_back(std::move(rec));
    }
    // their files side by side: with a cold disk cache the time goes to waiting for each of them
    std::vector<RecordFiles> files(batch.size());
    {
        const QString dir = m_dataDir;
        const int parts = int(qBound(std::size_t(1), batch.size() / 8, std::size_t(8)));
        std::vector<std::future<void>> readers;
        for (int p = 0; p < parts; ++p)
            readers.push_back(std::async(std::launch::async, [&batch, &files, &dir, p, parts] {
                for (std::size_t i = std::size_t(p); i < batch.size(); i += std::size_t(parts)) {
                    files[i].resume = readFile(resumeFile(dir, batch[i].id));
                    files[i].torrent = readFile(torrentFile(dir, batch[i].id));
                    files[i].torrentExists = !files[i].torrent.isEmpty() || QFileInfo::exists(torrentFile(dir, batch[i].id));
                }
            }));
        for (auto &r : readers)
            r.get();
    }
    for (std::size_t i = 0; i < batch.size(); ++i) {
        const Record &rec = batch[i];
        QList<TorrentSnapshot> one;
        const Torrent *t = restoreRecord(rec, true, &one, &files[i]) && !one.isEmpty() ? find(one.first().id) : nullptr;
        if (!t) {
            gone.append(qMakePair(rec.seededPath, rec.id));
            continue;
        }
        if (!t->later)   // [iss-47] B6 one that waits for its folder is not added now
            m_libInFlight.insert(t->id);
        items.append({one.first(), t->ti, t->rec.seededPath, rec.id});
    }
    m_libBatchMs = m_clock.elapsed();
    if (!items.isEmpty() || !gone.isEmpty())
        post([sink = m_sink, items, gone] { sink->wLibraryBatch(items, gone); });
    if (m_libInFlight.isEmpty())   // none of them was added: the next batch at once
        libraryBatchLanded();
}

// [iss-9] the add alerts of the batch are here (or the batch had nothing to add)
void Worker::libraryBatchLanded()
{
    if (!m_libQueue.empty()) {
        scheduleLibraryBatch();
        return;
    }
    if (m_libTotal > 0) {
        qCInfo(lcBt) << "library seeds added:" << m_libDone << "of" << m_libTotal << "in" << (m_clock.elapsed() - m_libStartMs) << "ms";
        m_libTotal = m_libDone = 0;
        updateStatus();
    }
}

// ------------------------------------------------------------------------------------------------ persistence
bool Worker::inStreamCache(const QString &savePath) const
{
    return !m_streamDir.isEmpty() && QDir::cleanPath(savePath).startsWith(m_streamDir + QLatin1Char('/'));
}

void Worker::noteRunsOpenly(Torrent &t, const lt::add_torrent_params *atp)
{
    if (m_cfg.i2pOnly || !t.rec.notRun)
        return;
    // added: it runs unless it is paused by hand (paused and auto-managed is queued: libtorrent starts it by itself)
    if (atp && (atp->flags & lt::torrent_flags::paused) && !(atp->flags & lt::torrent_flags::auto_managed))
        return;
    t.rec.notRun = false;
    persistRecord(t);
}

void Worker::persistRecord(const Torrent &t)
{
    const QByteArray json = QJsonDocument(QJsonObject::fromVariantMap(t.rec.toVariant())).toJson(QJsonDocument::Indented);
    QString err;
    if (!writeFileAtomic(recordFile(m_dataDir, t.id), json, &err, !librarySeed(t)))
        qCWarning(lcBt) << "cannot write record" << t.id << err;
}

void Worker::deletePersisted(const QString &id)
{
    QFile::remove(recordFile(m_dataDir, id));
    QFile::remove(resumeFile(m_dataDir, id));
    QFile::remove(torrentFile(m_dataDir, id));
}

// [iss-12] A torrent held at its metadata (namesHeld) writes no resume data until its names are in effect: its
// .torrent is written now, so a stop meanwhile does not fetch the metadata again (restoreRecord() takes it)
void Worker::writeTorrentFileNow(Torrent &t)
{
    if (t.torrentFileWritten || !t.ti || !t.inSession)
        return;
    try {
        lt::add_torrent_params p;
        p.ti = std::make_shared<lt::torrent_info>(*t.ti);
        for (const lt::announce_entry &ae : t.h.trackers()) {
            p.trackers.push_back(ae.url);
            p.tracker_tiers.push_back(ae.tier);
        }
        for (const std::string &u : t.h.url_seeds())
            p.url_seeds.push_back(u);
        const std::vector<char> tf = lt::write_torrent_file_buf(p, {});
        QString err;
        if (writeFileAtomic(torrentFile(m_dataDir, t.id), toBytes(tf), &err))
            t.torrentFileWritten = true;
        else
            qCWarning(lcBt) << "cannot write the .torrent of" << t.id << userPathsIn(err);
    } catch (const std::exception &e) {
        qCInfo(lcBt) << "cannot export .torrent for" << t.id << e.what();   // the resume data has it once it is written
    }
}

void Worker::requestResume(Torrent &t, bool infoDict)
{
    if (!t.inSession || t.removing || (librarySeed(t) && !t.resumeDirty))   // [lt-1]
        return;
    // [iss-12] the priorities it has while its names are decided are not its own: the resume data on the disk
    // stays the one from before its metadata (the next start holds it again, Record::namesDecided)
    if (t.namesHeld)
        return;
    lt::resume_data_flags_t f = lt::torrent_handle::flush_disk_cache;
    if (infoDict)
        f |= lt::torrent_handle::save_info_dict;
    t.h.save_resume_data(f);
    ++m_resumePending;
    t.lastResumeMs = m_clock.elapsed();
}

void Worker::writeResume(const lt::add_torrent_params &p0)
{
    const QString id = hexId(p0.ti ? p0.ti->info_hashes() : p0.info_hashes);
    Torrent *t = find(id);
    if (!t || t->removing || t->namesHeld)   // [iss-12] see requestResume()
        return;
    lt::add_torrent_params p = p0;
    if (p.ti && !t->torrentFileWritten) {
        try {
            const std::vector<char> tf = lt::write_torrent_file_buf(p, {});
            writeFileAtomic(torrentFile(m_dataDir, id), toBytes(tf));
            t->torrentFileWritten = true;
        } catch (const std::exception &e) {
            qCInfo(lcBt) << "cannot export .torrent for" << id << e.what();
            t->torrentFileWritten = true;   // keep it in the fastresume instead
        }
    }
    p.piece_priorities.clear();   // reservations are not persisted
    // [iss-12] the priorities given when its names were decided reach libtorrent's own list only after a disk job: a
    // resume data taken before that would keep every file at 0
    if (t->prioGiven && p.ti && t->filePrio.size() == std::size_t(p.ti->num_files()))
        p.file_priorities = t->filePrio;
    // [lt-1] the resume data of a complete torrent claims every piece, also those libtorrent still holds in
    // its memory: not claimed before they are written
    for (const int i : t->unwritten)
        if (i < int(p.have_pieces.size()))
            p.have_pieces.clear_bit(lt::piece_index_t(i));
    const bool again = !t->unwritten.empty();
    // [safe-1] the pieces this resume data claims were finished before it was taken: their files are
    // synced to the disk now, so the resume file never claims a piece a power cut can take away
    // [lt-1] only the files that got something since: a sync costs 10 ms and more on a hard disk, and a
    // torrent can have thousands of files
    if (const auto ti = t->ti ? t->ti : t->h.torrent_file(); ti && !librarySeed(*t)) {
        // [eng-1] test seam (tst_bt_restart): MX_TEST_RESUME_MID_CHECK=k makes resume data that claims nothing while
        // every file is still to be synced read as taken in the middle of a check that found its first k pieces: what
        // libtorrent writes when it handles the save asked for at the add late, on a busy machine
        if (Q_UNLIKELY(qEnvironmentVariableIsSet("MX_TEST_RESUME_MID_CHECK")) && t->syncAll && p.have_pieces.none_set()
            && p.unfinished_pieces.empty() && !(p.flags & lt::torrent_flags::seed_mode)) {
            const int k = qBound(1, qEnvironmentVariableIntValue("MX_TEST_RESUME_MID_CHECK"), qMax(1, ti->num_pieces() - 1));
            p.have_pieces.clear();
            p.have_pieces.resize(k, true);
            qCWarning(lcBt) << "MX_TEST_RESUME_MID_CHECK: resume data taken as if" << k << "pieces were checked";
        }
        // a piece that is finished but not written yet is not claimed: it stays for the next time
        std::set<int> claimed;
        for (const int i : t->unsynced)
            if (i < int(p.have_pieces.size()) && p.have_pieces[lt::piece_index_t(i)])
                claimed.insert(i);
        if (t->syncAll && p.have_pieces.none_set() && p.unfinished_pieces.empty() && !(p.flags & lt::torrent_flags::seed_mode)) {
            // [eng-1] it claims nothing (seed mode would claim every piece): nothing to sync yet, every file is
            // synced with the first resume data that claims something. A torrent added over files already there
            // saved at its add, before its check found them, and synced every file then and again after the check
        } else if (t->syncAll) {
            // [eng-1] each file once per check, whatever the order of the saves and the check: libtorrent takes a save
            // asked for at the add after the check found some pieces when the machine is busy, and that save claims them
            for (const QString &f : payloadFiles(*ti, t->rec.names, p.save_path))
                if (!t->syncedInCheck.contains(f)) {
                    durable::syncPath(f);
                    t->syncedInCheck.insert(f);
                }
            t->syncAll = false;
            if (!t->inCheck)
                t->syncedInCheck.clear();
        } else {
            std::set<int> pieces = claimed;
            for (const auto &u : p.unfinished_pieces)
                pieces.insert(static_cast<int>(u.first));
            const lt::file_storage &fs = ti->layout();
            std::set<lt::file_index_t> files;
            for (const int i : pieces)
                if (i >= 0 && i < ti->num_pieces())
                    for (const lt::file_slice &s : fs.map_block(lt::piece_index_t(i), 0, fs.piece_size(lt::piece_index_t(i))))
                        if (!fs.pad_file_at(s.file_index))
                            files.insert(s.file_index);
            for (const lt::file_index_t f : files)
                durable::syncPath(QString::fromStdString(diskPath(fs, t->rec.names, f, p.save_path)));   // [iss-12]
        }
        for (const int i : claimed)
            t->unsynced.erase(i);
    }
    // [eng-1] the mark: the pieces it claims were synced above (a library seed syncs nothing: no mark). Only resume data
    // libtorrent takes as it is: a bitfield of every piece, or seed mode. Without one (it claims nothing) libtorrent checks
    // every file at the next add and what it finds was not synced; a shorter one (taken in the middle of a check) makes
    // it check the rest. Neither is trusted then: the pieces found are synced with the next resume data
    const auto info = p.ti ? p.ti : (t->ti ? t->ti : t->h.torrent_file());   // the save does not always carry it
    const bool whole = (p.flags & lt::torrent_flags::seed_mode)
                       || (info && !p.have_pieces.empty() && p.have_pieces.size() >= info->num_pieces());
    lt::entry e = lt::write_resume_data(p);
    if (!librarySeed(*t) && whole)
        e[kSyncedKey] = lt::entry::integer_type(1);
    std::vector<char> buf;
    lt::bencode(std::back_inserter(buf), e);
    QString err;
    if (!writeFileAtomic(resumeFile(m_dataDir, id), toBytes(buf), &err, !librarySeed(*t)))
        qCWarning(lcBt) << "cannot write fastresume" << id << err;
    else if (p.ti && t->rec.namesDecided && (!t->rec.wantFiles.isEmpty() || t->rec.namesRun)) {
        t->rec.wantFiles.clear();   // [iss-12] its priorities are in the resume data now (see restoreRecord())
        t->rec.namesRun = 0;        // and its run state
        persistRecord(*t);
    }
    t->resumeDirty = again;
}

void Worker::saveSeedUploads(bool exact)
{
    auto note = [this](const Torrent &t, qint64 sent) {
        if (!librarySeed(t) || t.removing || sent <= m_seedUploads.value(t.id))
            return;
        m_seedUploads.insert(t.id, sent);
        m_seedUploadsDirty = true;
    };
    if (exact) {
        for (const lt::torrent_status &st : m_ses->get_torrent_status([](const lt::torrent_status &s) { return s.all_time_upload > 0; }))
            if (const Torrent *t = find(st.handle))
                note(*t, st.all_time_upload);
    } else {
        for (const auto &kv : m_t)
            if (kv.second.haveStatus)
                note(kv.second, kv.second.st.all_time_upload);
    }
    if (!m_seedUploadsDirty)
        return;
    QJsonObject o;
    for (auto it = m_seedUploads.cbegin(); it != m_seedUploads.cend(); ++it)
        o.insert(it.key(), double(it.value()));
    QString err;
    if (writeFileAtomic(seedUploadsFile(m_dataDir), QJsonDocument(o).toJson(QJsonDocument::Compact), &err))
        m_seedUploadsDirty = false;
    else
        qCWarning(lcBt) << "cannot write what the shared files uploaded:" << err;
}

void Worker::saveSessionState()
{
    if (!m_ses)
        return;
    saveSeedUploads(true);   // [lt-1]
    try {
        const lt::session_params sp = m_ses->session_state(lt::session_handle::save_dht_state);
        const std::vector<char> buf = lt::write_session_params_buf(sp, lt::session_handle::save_dht_state);
        writeFileAtomic(sessionFile(m_dataDir), toBytes(buf));
    } catch (const std::exception &e) {
        qCWarning(lcBt) << "cannot save session state:" << e.what();
    }
}

int Worker::saveAllResume(int timeoutMs, bool all)
{
    if (!m_ses)
        return 0;
    int n = 0;
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (!t.inSession || t.removing)
            continue;
        if (librarySeed(t) ? !t.resumeDirty : (!all && t.haveStatus && !needSave(t.st) && !t.resumeDirty))
            continue;
        saveForQuit(t);
        ++n;
    }
    QElapsedTimer el;
    el.start();
    while (m_resumePending > 0 && el.elapsed() < timeoutMs) {
        m_ses->wait_for_alert(lt::milliseconds(100));
        drainAlerts();
    }
    if (m_resumePending > 0)
        qCWarning(lcBt) << m_resumePending << "resume data requests did not finish in" << timeoutMs << "ms";
    m_resumePending = 0;
    for (auto &kv : m_t)
        kv.second.saveAfterFlush = false;
    return n;
}

// [lt-1] what libtorrent holds in memory (verified pieces, parts of pieces) is written first: resume data
// claims only what was written, so all of that would be downloaded again
void Worker::saveForQuit(Torrent &t)
{
    if (t.saveAfterFlush)
        return;
    if (!t.ti || librarySeed(t) || !t.haveStatus || !t.st.has_metadata || isChecking(t.st.state) || (t.st.is_seeding && t.unwritten.empty())) {
        requestResume(t, true);
        return;
    }
    t.saveAfterFlush = true;   // cache_flushed_alert asks for the resume data
    ++m_resumePending;
    fence(t);
}

void Worker::periodicSave()
{
    saveSeedUploads(false);   // [lt-1]
    if (m_clock.elapsed() - m_tracesSavedMs >= 5 * 60000)   // [iss-47] at most every 5 minutes, and at the end
        saveTraces(false);
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (t.inSession && !t.removing && t.haveStatus && ((needSave(t.st) && !librarySeed(t)) || t.resumeDirty))
            requestResume(t, true);
    }
}

// ------------------------------------------------------------------------------------------------ online/offline/config
lt::settings_pack Worker::currentPack() const
{
    return makeSettingsPack(m_cfg, m_online, m_port, m_userNodes, m_downBps, m_upBps);
}

void Worker::applySettingsNow()
{
    if (m_ses)
        m_ses->apply_settings(currentPack());
}

void Worker::applyPeerClassFilter()
{
    if (!m_ses)
        return;
    lt::ip_filter f;
    const std::uint32_t global = 1u << static_cast<std::uint32_t>(lt::session::global_peer_class_id);
    const std::uint32_t local = 1u << static_cast<std::uint32_t>(lt::session::local_peer_class_id);
    f.add_rule(lt::make_address("0.0.0.0"), lt::make_address("255.255.255.255"), global);
    f.add_rule(lt::make_address("::"), lt::make_address("ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"), global);
    if (!m_cfg.limitLan) {
        // libtorrent's default: LAN peers are only in the (unlimited) local class
        const char *v4[][2] = {{"10.0.0.0", "10.255.255.255"}, {"172.16.0.0", "172.31.255.255"},
                               {"192.168.0.0", "192.168.255.255"}, {"169.254.0.0", "169.254.255.255"},
                               {"127.0.0.0", "127.255.255.255"}};
        for (auto &r : v4)
            f.add_rule(lt::make_address(r[0]), lt::make_address(r[1]), local);
        f.add_rule(lt::make_address("fe80::"), lt::make_address("febf:ffff:ffff:ffff:ffff:ffff:ffff:ffff"), local);
        f.add_rule(lt::make_address("::1"), lt::make_address("::1"), local);
    }
    m_ses->set_peer_class_filter(f);
    // [net-3] the upload slots (bt/maxUploads, bt/maxUploadsPerTorrent) count LAN peers too: libtorrent's
    // local class ignores unchoke slots by default, which let any number of LAN peers download at once
    lt::peer_class_info local_info = m_ses->get_peer_class(lt::session::local_peer_class_id);
    if (local_info.ignore_unchoke_slots) {
        local_info.ignore_unchoke_slots = false;
        m_ses->set_peer_class(lt::session::local_peer_class_id, local_info);
    }
}

void Worker::goOnline(const Config &cfg)
{
    if (!m_ses)
        return;
    const bool portChanged = cfg.listenPort != m_cfg.listenPort || cfg.randomizePorts != m_cfg.randomizePorts;
    const QStringList oldAuto = m_cfg.autoTrackers;
    m_cfg = cfg;
    if (portChanged)
        m_port = listenPortFor(cfg);
    applyAutoTrackersToAll(oldAuto);   // [iss-4]
    m_online = true;
    m_listenSinceMs = m_clock.elapsed();
    applySettingsNow();
    applyPeerClassFilter();
    m_ses->resume();
    qCInfo(lcBt) << "session online, listen" << userText(qs(currentPack().get_str(lt::settings_pack::listen_interfaces)));
    updateStatus();
}

void Worker::beginOffline()
{
    if (!m_ses)
        return;
    m_ses->pause();   // [safe-1] no more pieces arrive: the resume data saved now is the last word
    int n = 0;
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (!t.inSession || t.removing || (librarySeed(t) && !t.resumeDirty))
            continue;
        saveForQuit(t);
        ++n;
    }
    m_quitSaving = m_resumePending > 0;
    qCInfo(lcBt) << "quit: the session is paused, saving the resume data of" << n << "torrents";
}

void Worker::goOffline(int timeoutMs)
{
    if (!m_ses)
        return;
    m_ses->pause();   // [safe-1] first: nothing changes after the resume data below is taken
    saveTraces(true);   // [iss-47]
    const int n = saveAllResume(timeoutMs, true);
    m_quitSaving = false;
    saveSessionState();
    m_online = false;
    applySettingsNow();
    m_listen.clear();
    m_listenPort = 0;
    m_dhtNodes = 0;
    qCInfo(lcBt) << "session offline; saved resume data of" << n << "torrents";
    updateStatus();
}

bool Worker::teardown(int timeoutMs, int endLimitMs)
{
    if (!m_ses)
        return true;
    if (m_online) {
        goOffline(timeoutMs);
    } else {
        saveAllResume(timeoutMs, false);
        saveSessionState();
    }
    if (m_tick)
        m_tick->stop();
    if (m_saveTimer)
        m_saveTimer->stop();
    if (m_writtenTimer)
        m_writtenTimer->stop();
    if (m_stateTimer)
        m_stateTimer->stop();
    m_ses->set_alert_notify([] {});
    QElapsedTimer el;
    el.start();
    // [i2p-3] the session's threads end in a thread of their own, waited for up to endLimitMs. Nothing of the
    // session points into this worker any more (the alert notification is empty, the pacing state is shared)
    auto proxy = std::make_unique<lt::session_proxy>(m_ses->abort());
    m_ses.reset();   // does not wait while the proxy lives
    std::promise<void> ended;
    std::future<void> done = ended.get_future();
    std::thread([p = std::move(proxy), e = std::move(ended)]() mutable {
        p.reset();   // waits for the session's threads
        e.set_value();
    }).detach();
    const bool inTime = done.wait_for(std::chrono::milliseconds(qMax(0, endLimitMs))) == std::future_status::ready;
    if (inTime)
        qCInfo(lcBt) << "session destroyed in" << el.elapsed() << "ms";
    else
        qCWarning(lcBt) << "the session did not end in" << endLimitMs << "ms (an I2P router that does not answer?), left to end by itself";
    m_sinkObj = nullptr;
    return inTime;
}

void Worker::applyConfig(const Config &cfg)
{
    const bool portChanged = cfg.listenPort != m_cfg.listenPort || cfg.randomizePorts != m_cfg.randomizePorts;
    const bool lanChanged = cfg.limitLan != m_cfg.limitLan;
    const Config old = m_cfg;
    m_cfg = cfg;
    if (portChanged)
        m_port = listenPortFor(cfg);
    // [iss-10] issue #38: libtorrent reads the tunnel settings only when it opens its SAM session, which it does when
    // the bridge's address changes: no address for a moment, then the same one, and the session opens with the new
    // tunnels (the I2P peers of this session are dropped and found again)
    if (m_ses && !old.i2pHost.isEmpty() && old.i2pHost == cfg.i2pHost && old.i2pPort == cfg.i2pPort && old.i2pTunnels != cfg.i2pTunnels) {
        qCInfo(lcBt).noquote() << "I2P tunnels changed, the SAM session opens again:" << QString::fromLatin1(cfg.i2pTunnels.samOptions());
        lt::settings_pack none;
        none.set_str(lt::settings_pack::i2p_hostname, std::string());
        m_ses->apply_settings(none);
    }
    applySettingsNow();
    if (lanChanged)
        applyPeerClassFilter();
    applyAutoTrackersToAll(old.autoTrackers);   // [iss-4] turned on, or the list changed
    if (old.seedRatioLimit != cfg.seedRatioLimit || old.seedTimeLimitMin != cfg.seedTimeLimitMin)
        releaseSeedLimits();   // [iss-47]
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (!t.inSession)
            continue;
        if (old.maxConnectionsPerTorrent != cfg.maxConnectionsPerTorrent)
            t.h.set_max_connections(cfg.maxConnectionsPerTorrent);
        if (old.maxUploadsPerTorrent != cfg.maxUploadsPerTorrent)
            t.h.set_max_uploads(cfg.maxUploadsPerTorrent);
        if (old.pex != cfg.pex) {
            if (cfg.pex)
                t.h.unset_flags(lt::torrent_flags::disable_pex);
            else
                t.h.set_flags(lt::torrent_flags::disable_pex);
        }
    }
}

void Worker::setRateLimits(int downBps, int upBps)
{
    downBps = qMax(0, downBps);
    upBps = qMax(0, upBps);
    m_pacing->downBps.store(downBps);   // [bw-2] the pacing plugin applies it with the next block
    if (downBps == m_downBps && upBps == m_upBps)
        return;
    m_downBps = downBps;
    m_upBps = upBps;
    if (!m_ses)
        return;
    lt::settings_pack p;
    p.set_int(lt::settings_pack::download_rate_limit, downBps);
    p.set_int(lt::settings_pack::upload_rate_limit, upBps);
    applyRatePacing(p, downBps, upBps, m_upPeers);   // [bw-2]
    m_appliedSendBuf = p.get_int(lt::settings_pack::send_buffer_watermark);
    m_ses->apply_settings(std::move(p));
}

// [bw-2] the number of peers we download from / upload to (session counters, every 100 ms): the
// in-flight amount of the limit is split among them
void Worker::updatePacingPeers(int downPeers, int upPeers, qint64 recvBytes)
{
    m_pacing->downPeers.store(qMax(1, downPeers));
    m_upPeers = qMax(1, upPeers);
    // once a second: the in-flight time follows the round trip (bt_pacing.h adaptInflight)
    const qint64 now = m_clock.elapsed();
    if (m_pacingSinceMs < 0 || m_downBps <= 0 || downPeers <= 0) {
        // no limit, or nothing requested from any peer: start again from the default next time
        if (downPeers <= 0) m_pacing->inflightMs.store(int(kInflightSec * 1000));
        m_pacingSinceMs = now;
        m_pacingRecv0 = recvBytes;
    } else {
        if (now - m_pacingSinceMs >= 1000) {
            const double rate = double(qMax<qint64>(0, recvBytes - m_pacingRecv0)) * 1000.0 / double(now - m_pacingSinceMs);
            const double k = adaptInflight(m_pacing->inflightMs.load() / 1000.0, rate, m_downBps);
            m_pacing->inflightMs.store(int(k * 1000));
            m_pacingSinceMs = now;
            m_pacingRecv0 = recvBytes;
        }
    }
    if (!m_ses || m_upBps <= 0)
        return;
    lt::settings_pack p;
    applyRatePacing(p, m_downBps, m_upBps, m_upPeers);
    const int sendBuf = p.get_int(lt::settings_pack::send_buffer_watermark);
    if (sendBuf == m_appliedSendBuf)
        return;
    m_appliedSendBuf = sendBuf;
    lt::settings_pack q;
    q.set_int(lt::settings_pack::send_buffer_watermark, sendBuf);
    m_ses->apply_settings(std::move(q));
}


void Worker::setUserNodes(const QStringList &nodes, const QStringList &trackers)
{
    const QStringList newTrackers = [&] {
        QStringList l;
        for (const QString &t : trackers)
            if (!m_userTrackers.contains(t))
                l << t;
        return l;
    }();
    m_userNodes = nodes;
    m_userTrackers = trackers;
    if (!m_ses)
        return;
    lt::settings_pack p;
    p.set_str(lt::settings_pack::dht_bootstrap_nodes,
              currentPack().get_str(lt::settings_pack::dht_bootstrap_nodes));
    m_ses->apply_settings(std::move(p));
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (!t.inSession || (t.ti && t.ti->priv()))
            continue;
        for (const QString &u : newTrackers)
            if (t.rec.trackers.allows(u))   // [trk-1]
                t.h.add_tracker(lt::announce_entry(u.toStdString()));
    }
}

void Worker::addDhtNode(const QString &host, int port)
{
    if (m_ses)
        m_ses->add_dht_node({host.toStdString(), port});
}

// ------------------------------------------------------------------------------------------------ torrent commands
void Worker::addTorrent(const AddRequest &req)
{
    if (!m_ses || !req.atp)
        return;
    qint64 sentBefore = 0, atStart = 0;
    if (Torrent *old = find(req.id)) {
        if (!old->removing)
            return;   // duplicate: the facade already merged trackers
        // re-added while the old instance is still being removed: forget the old one now
        // [lt-1] nobody is told of that removal: the count goes on
        sentBefore = qMax<qint64>(old->st.all_time_upload, old->uploadedAtStart);
        atStart = old->uploadedAtStart;
        m_byHandle.erase(old->h);
        m_t.erase(req.id);
    }
    if (m_droppedSeeds.remove(req.id))
        sentBefore = atStart = m_seedUploads.value(req.id);
    Torrent &t = m_t[req.id];
    t.uploadedAtStart = atStart;
    t.id = req.id;
    t.rec = req.rec;
    t.ti = req.atp->ti;
    // persist first so that a crash right now still restores the torrent ([str-1] a stream's torrent
    // too: it survives a restart of the plugin; the stream service removes it at the next start)
    const bool streamCache = inStreamCache(t.rec.savePath);
    persistRecord(t);
    if (!req.torrentFile.isEmpty()) {
        writeFileAtomic(torrentFile(m_dataDir, req.id), req.torrentFile, nullptr, !librarySeed(t));
        t.torrentFileWritten = true;
    }
    lt::add_torrent_params atp = *req.atp;
    applyNamesAt(t, atp);   // [iss-12] the names the user gave its files, and the free names the facade decided
    if (!t.rec.namesDecided && t.rec.seededPath.isEmpty())
        holdForNames(t, atp);   // [iss-12] a magnet link: nothing is written until its names are decided
    if (!req.namesText.isEmpty())
        m_namesText.insert(req.id, req.namesText);   // [iss-12] the engine follows the names and tells them
    atp.total_uploaded = qMax<std::int64_t>(atp.total_uploaded, sentBefore);
    if (streamCache && atp.ti) {   // [str-1] a stream fetches nothing until the engine names the pieces players read
        atp.piece_priorities.assign(std::size_t(atp.ti->num_pieces()), lt::dont_download);
        t.streamOn = t.streamRestrict = true;
    }
    if (!atp.ti || !atp.ti->priv()) {
        for (const QString &u : m_userTrackers)
            if (std::find(atp.trackers.begin(), atp.trackers.end(), u.toStdString()) == atp.trackers.end())
                atp.trackers.push_back(u.toStdString());
    }
    applyTrackerEdit(atp, req.rec.trackers);   // [trk-1]
    prepareI2p(atp, m_cfg, t.rec);   // [i2p-1] after the edit: the hidden session keeps only trackers inside I2P
    try {
        writeFileAtomic(resumeFile(m_dataDir, req.id), toBytes(lt::write_resume_data_buf(atp)), nullptr, !librarySeed(t));
    } catch (const std::exception &e) {
        qCWarning(lcBt) << "cannot write initial resume data" << e.what();
    }
    if (req.held) {
        t.later = std::make_shared<lt::add_torrent_params>(std::move(atp));
    } else {
        sessionAdd(t, std::move(atp));   // [probe-604] (a fetch of its file list leaves first)
    }
}

void Worker::releaseTorrent(const QString &id)
{
    Torrent *t = find(id);
    if (!m_ses || !t || !t->later || t->behindProbe)   // [probe-604] behind a fetch: added when it has left
        return;
    // [i2p-1] moved to or from "only": the new session starts a random time later, so that the moment the
    // address leaves one side and the moment it comes to the other cannot be put together
    if (const qint64 wait = t->rec.startAfter - QDateTime::currentMSecsSinceEpoch(); wait > 0 && !t->removing) {
        QTimer::singleShot(int(qMin<qint64>(wait, 24 * 3600000LL)), this, [this, id] { releaseTorrent(id); });
        return;
    }
    if (t->rec.startAfter) {
        t->rec.startAfter = 0;
        persistRecord(*t);
    }
    const auto atp = std::exchange(t->later, nullptr);
    if (t->removing) {   // removed meanwhile
        m_t.erase(id);
        post([sink = m_sink, id] { sink->wTorrentRemoved(id); });
    } else {
        sessionAdd(*t, std::move(*atp));   // [probe-604]
    }
}

void Worker::setI2pAlso(const QString &id, bool also)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, also] { setI2pAlso(id, also); }))
        return;
    if (!t || !t->inSession)
        return;
    t->rec.i2p = also ? 1 : 0;
    persistRecord(*t);
    lt::add_torrent_params p;   // what prepareI2p() adds
    p.ti = std::const_pointer_cast<lt::torrent_info>(t->ti);
    prepareI2p(p, m_cfg, t->rec);
    std::vector<lt::announce_entry> tr = t->h.trackers();
    if (also)
        t->h.unset_flags(lt::torrent_flags::i2p_torrent);
    else
        for (const QString &u : m_cfg.i2pTrackers)
            tr.erase(std::remove_if(tr.begin(), tr.end(), [&](const lt::announce_entry &e) { return qs(e.url) == u; }), tr.end());
    for (const std::string &u : p.trackers)
        if (std::none_of(tr.begin(), tr.end(), [&](const lt::announce_entry &e) { return e.url == u; }))
            tr.emplace_back(u);
    t->h.replace_trackers(tr);
    t->resumeDirty = true;
}

// link: from a magnet link (an index), not from a .torrent file
void Worker::mergeTrackers(const QString &id, const std::vector<std::string> &trackers, bool link)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, trackers, link] { mergeTrackers(id, trackers, link); }))
        return;
    if (!t || !t->inSession || (link && t->ti && t->ti->priv()))   // [trk-1] never public trackers for a private torrent
        return;
    for (const std::string &u : trackers)
        if (t->rec.trackers.allows(qs(u))   // [trk-1] a tracker the user removed stays removed
            && (!m_cfg.i2pOnly || isI2pTracker(u)))   // [i2p-1] the hidden session knows only trackers inside I2P
            t->h.add_tracker(lt::announce_entry(u));
    t->resumeDirty = true;
}

void Worker::endUploads(const QString &id, const TypedText &why)
{
    QList<TransferInfo> changed;
    QStringList finished;
    for (auto it = m_up.begin(); it != m_up.end();) {
        if (it->second.info.hashes.btih.toHex() != id.toLatin1()) {
            ++it;
            continue;
        }
        TransferInfo fin = it->second.info;
        fin.rateUpBps = 0;
        fin.etaSec = -1;
        fin.state = TransferState::Error;
        fin.statusText = why;
        if (!fin.sources.isEmpty()) {
            fin.sources.first().rateBps = 0;
            fin.sources.first().statusText = why;
        }
        changed << fin;
        finished << fin.id;
        it = m_up.erase(it);
    }
    m_upMem.torrentGone(id);
    if (!finished.isEmpty())
        post([sink = m_sink, changed, finished] { sink->wUploads(changed, finished); });
}

namespace {
QString canonicalFile(const QString &path)
{
    const QFileInfo fi(path);
    const QString c = fi.canonicalFilePath();
    return c.isEmpty() ? QDir::cleanPath(fi.absoluteFilePath()) : c;
}
} // namespace

void Worker::applySharing(const QSet<QString> &sharedPaths, const QSet<QString> &offlineSeeds)
{
    m_sharedPaths = sharedPaths;
    m_offlineSeeds = offlineSeeds;   // [iss-47] B6
    m_haveSharing = true;
    QStringList back;
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        t.sharingChecked = false;
        if (t.later && t.rec.notShared && !t.rec.seededPath.isEmpty() && !t.removing && !m_offlineSeeds.contains(kv.first)) {
            back << kv.first;   // [iss-47] B6 held since the start (restoreRecord()): its file is in the list again
            continue;
        }
        checkSharing(t);
    }
    for (const QString &id : std::as_const(back)) {
        Torrent *t = find(id);
        t->rec.notShared = false;
        persistRecord(*t);
        if (!t->rec.seedPaused)
            t->later->flags &= ~lt::torrent_flags::paused;
        qCInfo(lcBt) << "library seed" << id << "seeds again: its folder is back";
        releaseTorrent(id);
    }
}

void Worker::checkSharing(Torrent &t)
{
    if (!m_haveSharing || t.sharingChecked || !t.inSession || t.removing || !t.ti || !t.haveStatus)
        return;
    t.sharingChecked = true;
    if (!t.rec.seededPath.isEmpty()) {   // [iss-47] B6
        checkOfflineSeed(t);
        return;
    }
    const QString save = qs(t.st.save_path);
    const lt::file_storage &fs = t.ti->layout();
    QStringList current;
    for (int i = 0; i < fs.num_files(); ++i) {
        const lt::file_index_t fi(i);
        if (fs.pad_file_at(fi) || (std::size_t(i) < t.filePrio.size() && t.filePrio[std::size_t(i)] == lt::dont_download))
            continue;
        current << canonicalFile(QDir(save).filePath(filePathOf(fs, t.rec.names, i)));   // [iss-12]
    }
    bool dirty = false;
    for (int i = int(t.rec.sharedFiles.size()) - 1; i >= 0; --i)   // moved or unwanted since: not this torrent's any more
        if (!current.contains(t.rec.sharedFiles.at(i))) {
            t.rec.sharedFiles.removeAt(i);
            dirty = true;
        }
    if (t.st.is_finished || t.st.is_seeding)
        for (const QString &p : std::as_const(current))
            if (m_sharedPaths.contains(p) && !t.rec.sharedFiles.contains(p)) {
                t.rec.sharedFiles << p;
                dirty = true;
            }
    QString gone;
    for (const QString &p : std::as_const(t.rec.sharedFiles))
        if (!m_sharedPaths.contains(p)) {
            gone = p;
            break;
        }
    if (!gone.isEmpty() && !t.rec.notShared) {
        t.rec.notShared = true;
        dirty = true;
        qCInfo(lcBt) << "not seeding" << t.id << "any more:" << userText(QFileInfo(gone).fileName()) << "is no longer shared";
        endUploads(t.id, MX_TT("Stopped: the file is no longer shared"));
        t.h.unset_flags(lt::torrent_flags::auto_managed);
        t.h.pause();
        t.resumeDirty = true;
    } else if (gone.isEmpty() && t.rec.notShared) {
        t.rec.notShared = false;
        dirty = true;
        if (m_cfg.seedCompleted && !t.rec.seedLimitReached && !t.rec.seedPaused) {   // [iss-5] nor one the user paused
            qCInfo(lcBt) << "seeding" << t.id << "again: its files are shared again";
            runAgain(t);
            t.resumeDirty = true;
        }
    }
    if (dirty)
        persistRecord(t);
}

// [iss-47] B6 a shared file seeded as a torrent is in the list, or the plugin removes its torrent, unless its folder is
// offline (the plugin says which): then it is kept, paused (notShared, saved: also after a restart) until the file is
// in the list again. Its pieces are known from before; one libtorrent lost meanwhile (it checked the missing file) is
// checked again
void Worker::checkOfflineSeed(Torrent &t)
{
    const bool listed = !m_offlineSeeds.contains(t.id);
    if (!listed && !t.rec.notShared) {
        t.rec.notShared = true;
        qCInfo(lcBt) << "library seed" << t.id << "paused: its folder is offline";
        endUploads(t.id, MX_TT("Stopped: the file is no longer shared"));
        t.h.unset_flags(lt::torrent_flags::auto_managed);
        t.h.pause();
        t.resumeDirty = true;
        persistRecord(t);
    } else if (listed && t.rec.notShared) {
        t.rec.notShared = false;
        persistRecord(t);
        if (t.rec.seedPaused)
            return;
        const bool whole = t.st.is_seeding || (t.ti && t.st.num_pieces >= t.ti->num_pieces());
        qCInfo(lcBt) << "library seed" << t.id << "seeds again: its folder is back" << (whole ? "" : "(checked again)");
        t.h.clear_error();
        if (!whole)
            t.h.force_recheck();
        runAgain(t);
        t.resumeDirty = true;
    }
}

// [iss-47] audit point 4 ---------------------------------------------------------------- traces
void Worker::noteTrace(Torrent &t)
{
    t.traceSaved = false;
    t.traceTold = false;
}

// written with the record: every 5 minutes (a library of 1,200 seeds is announced on the DHT about once in 15 minutes
// each), and all of them when the session goes offline
void Worker::saveTraces(bool all)
{
    m_tracesSavedMs = m_clock.elapsed();
    int n = 0;
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (t.traceSaved || t.removing)
            continue;
        t.traceSaved = true;
        persistRecord(t);
        ++n;
    }
    if (n > 0 && all)
        qCInfo(lcBt) << "traces saved of" << n << "torrents";
}

void Worker::tellTraces()
{
    QHash<QString, TorrentTrace> changed;
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (t.traceTold || t.removing)
            continue;
        t.traceTold = true;
        changed.insert(kv.first, t.rec.trace);
    }
    if (!changed.isEmpty())
        post([sink = m_sink, changed] { sink->wTraces(changed); });
}

void Worker::removeTorrent(const QString &id, bool deleteFiles, bool quiet)
{
    Torrent *t = find(id);
    if (!t && m_libPendingIds.remove(id)) {   // [iss-9] a library seed still to come: it never will
        if (m_seedUploads.remove(id))
            m_seedUploadsDirty = true;
        deletePersisted(id);
        post([sink = m_sink, id] { sink->wTorrentRemoved(id); });
        return;
    }
    if (!t)
        return;
    if (t->renamePending) {   // [iss-12] the rest of a cut rename comes first (pendingOps run in order)
        t->pendingOps.push_back([this, id, deleteFiles, quiet] { removeTorrent(id, deleteFiles, quiet); });
        t->rec.afterRename |= Record::kAfterRemove | (deleteFiles ? Record::kAfterDeleteFiles : 0) | (quiet ? Record::kAfterQuiet : 0);
        persistRecord(*t);
        return;
    }
    if (afterRename(t, [this, id, deleteFiles, quiet] { removeTorrent(id, deleteFiles, quiet); })) {   // [iss-12] then, under the new names
        t->rec.afterRename |= Record::kAfterRemove | (deleteFiles ? Record::kAfterDeleteFiles : 0) | (quiet ? Record::kAfterQuiet : 0);
        persistRecord(*t);   // a stop before the rename ends does not lose it
        return;
    }
    t->removing = true;
    t->quiet = quiet;
    t->deleteFiles = deleteFiles;
    leaveNamesWait(*t);   // [iss-12]
    if (m_seedUploads.remove(id))   // [lt-1] whoever is told of the removal keeps the count
        m_seedUploadsDirty = true;
    if (std::exchange(t->saveAfterFlush, false) && m_resumePending > 0)
        --m_resumePending;
    deletePersisted(id);
    for (auto it = m_up.begin(); it != m_up.end();) {
        if (it->second.info.hashes.btih.toHex() == id.toLatin1()) {
            const QString uid = it->second.info.id;
            post([sink = m_sink, uid] { sink->wUploads({}, {uid}); });
            it = m_up.erase(it);
        } else {
            ++it;
        }
    }
    m_upMem.torrentGone(id);
    if (t->later) {   // [i2p-1] waiting to start (see releaseTorrent()): it never was in this session
        const auto atp = std::exchange(t->later, nullptr);
        if (deleteFiles && m_ses) {   // its files go when its add alert comes; it never runs meanwhile
            atp->flags = (atp->flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed;
            atp->trackers.clear();
            atp->url_seeds.clear();
            atp->dht_nodes.clear();
            atp->peers.clear();
            t->behindProbe = false;
            sessionAdd(*t, std::move(*atp), false);   // [probe-604] behind a fetch of its file list: after it
        } else {
            m_t.erase(id);
            post([sink = m_sink, id] { sink->wTorrentRemoved(id); });
        }
        return;
    }
    if (t->inSession && quiet)
        t->h.replace_trackers({});   // [i2p-1] nobody is told that it stopped
    if (t->inSession)
        m_ses->remove_torrent(t->h, deleteFiles ? lt::session::delete_files : lt::remove_flags_t{});
    // else: removed when its add_torrent_alert arrives
    applyStreamPeers();   // [str-1]
}

// [str-1] A stream torrent fetches only the pieces a player reads: between two reads it is
// "finished" for libtorrent, which then closes its connections to seeds as redundant; reconnecting
// to the same seed waits for min_reconnect_time (60 s) and its next unchoke round, so a seek would
// stall that long. While a stream torrent exists those idle connections are kept.
// [iss-12] So too while a torrent is held with its metadata until the names of its files are decided (namesHeld:
// every file at priority 0, libtorrent takes it for finished). Not before its metadata: a magnet link that never gets
// it changes nothing. The seeds libtorrent drops the moment the metadata arrives come back at once (NamesWait)
// [rare-604] So too while a torrent has pieces reserved for other networks: when every piece it still misses is
// reserved, libtorrent takes it for finished and closed its seeds, and a finished torrent never dials a seed; given
// back, the pieces waited at least 60 s for the seed (one source that went silent held them again and again)
void Worker::applyStreamPeers()
{
    if (!m_ses)
        return;
    bool any = false;
    for (const auto &kv : m_t) {
        const Torrent &o = kv.second;
        if (o.removing)
            continue;
        if ((o.streamOn && o.streamRestrict) || o.namesHeld || !o.reserved.empty())   // [rare-604]
            any = true;
    }
    if (any == m_streamPeersKept)
        return;
    m_streamPeersKept = any;
    lt::settings_pack p;
    p.set_bool(lt::settings_pack::close_redundant_connections, !any);
    m_ses->apply_settings(std::move(p));
    qCInfo(lcBt) << (any ? "streams or torrents that wait for their names or for pieces from other networks: idle connections to seeds are kept"
                         : "no stream and no torrent that waits for its names or for pieces from other networks: redundant connections are closed again");
}

void Worker::pauseTorrent(const QString &id)
{
    Torrent *t = find(id);
    if (defer(t, [this, id] { pauseTorrent(id); }))
        return;
    if (afterRename(t, [this, id] { pauseTorrent(id); })) {   // [iss-12] once its files are under their new names
        t->rec.heldRun = 3;   // written down: a stop meanwhile does not lose it
        persistRecord(*t);
        return;
    }
    if (!t || !t->inSession)
        return;
    if (t->namesHeld || (!t->rec.namesDecided && t->rec.seededPath.isEmpty())) {   // [iss-12] its resume data waits: the record keeps it
        t->rec.namesRun = 3;
        persistRecord(*t);
    }
    t->h.unset_flags(lt::torrent_flags::auto_managed);
    t->h.pause();
    t->resumeDirty = true;
}

void Worker::resumeTorrent(const QString &id)
{
    Torrent *t = find(id);
    if (defer(t, [this, id] { resumeTorrent(id); }))
        return;
    if (afterRename(t, [this, id] { resumeTorrent(id); })) {   // [iss-12] once its files are under their new names
        t->rec.heldRun = 2;   // written down: a stop meanwhile does not lose it
        persistRecord(*t);
        return;
    }
    if (!t || !t->inSession)
        return;
    if (t->namesHeld || (!t->rec.namesDecided && t->rec.seededPath.isEmpty())) {   // [iss-12] see pauseTorrent()
        t->rec.namesRun = 2;
        persistRecord(*t);
    }
    if (t->naming == -1) {   // [iss-12] its names step failed: Resume tries it again now
        t->namingTries = 0;
        retryNames(id, true);
        t = find(id);
        if (!t)
            return;
    }
    t->h.clear_error();
    t->pauseAfterCheck = false;   // [ver-1] wanted to run now: not paused again after a check
    if (std::exchange(t->rec.seedPaused, false))   // [iss-5] it runs again (a damaged one fetches what it lost)
        persistRecord(*t);
    noteRunsOpenly(*t);
    runAgain(*t);
    t->resumeDirty = true;
}

// [bt-defaults] issue #46: a shared file offered as a torrent (bt/seedLibrary) is not auto-managed. In libtorrent's
// queue it counted against active_limit (500 torrents running, whatever Active seeds says) like every seed: with
// 1,176 shared files and 26 own torrents about 700 were always queued, a queued torrent refuses every peer and
// announces nothing, and which ones ran was chosen by libtorrent's seed rank, which cannot see who wants a queued
// one (measured: 19 of 34 shared files that peers asked for never ran in 40 minutes). Running costs no thread
// and next to no memory (all 1,202 running: 59 MiB, as with 500). The user's own torrents stay in the queue
// (Active seeds and Active downloads), now without 1,176 others in it
void Worker::runAgain(Torrent &t)
{
    if (!librarySeed(t))
        t.h.set_flags(lt::torrent_flags::auto_managed);
    t.h.resume();
}

// [iss-5] Pause on a finished torrent: no uploads, no announces as a seeder (libtorrent's pause tells the
// trackers "stopped" and closes every connection), its upload rows end now. Kept in the record, so it
// also holds for a torrent restored without resume data, and nothing but the user resumes it.
void Worker::setSeedingPaused(const QString &id, bool paused)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, paused] { setSeedingPaused(id, paused); }))
        return;
    if (afterRename(t, [this, id, paused] { setSeedingPaused(id, paused); })) {   // [iss-12] the record at once, the rest after it
        t->rec.seedPaused = paused;
        if (paused)
            t->rec.heldRun = t->rec.heldRun ? 3 : 0;   // held for the rename: it stays paused afterwards
        persistRecord(*t);
        return;
    }
    if (!t || !t->inSession || t->removing)
        return;
    if (t->rec.seedPaused != paused) {
        t->rec.seedPaused = paused;
        persistRecord(*t);
    }
    if (paused) {
        qCInfo(lcBt) << "seeding of" << t->id << "paused by the user";
        t->pauseAfterCheck = false;
        t->h.unset_flags(lt::torrent_flags::auto_managed);
        t->h.pause();
        endUploads(t->id, MX_TT("Stopped: seeding paused"));
    } else {
        t->h.clear_error();
        // [iss-47] a torrent the seeding limit stopped seeds again when the user resumes it: the limit counts from now
        if (t->rec.seedLimitReached) {
            const lt::torrent_status st = t->haveStatus ? t->st : t->h.status(kStatusFlags);
            t->rec.seedLimitReached = false;
            t->rec.seedBaseUpload = st.all_time_upload;
            t->rec.seedBaseSecs = std::chrono::duration_cast<std::chrono::seconds>(st.seeding_duration).count();
            persistRecord(*t);
            qCInfo(lcBt) << "seed limit of" << t->id << "lifted by the user: counted again from" << t->rec.seedBaseUpload << "bytes sent";
        }
        // the shared-files rule decides as before: a torrent it stopped stays stopped
        if (t->rec.seedLimitReached || t->rec.notShared || (!m_cfg.seedCompleted && t->rec.seededPath.isEmpty())) {
            qCInfo(lcBt) << "seeding of" << t->id << "no longer paused by the user, but it does not seed:"
                         << (t->rec.seedLimitReached ? "seed limit reached" : t->rec.notShared ? "not shared" : "seeding is off");
        } else {
            qCInfo(lcBt) << "seeding of" << t->id << "resumed by the user";
            noteRunsOpenly(*t);
            runAgain(*t);
        }
    }
    t->resumeDirty = true;
    refreshSoon(t->id);
}

namespace {
// [bundle-1] a file on the disk that holds no byte: empty (Windows: libtorrent opens a file it is told to want and does
// not size a sparse one), or one hole (Linux, macOS: it is truncated to its size, sparse). Unknown = it holds data.
bool holdsNoData(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.isFile() || fi.isSymLink())
        return false;
    if (fi.size() == 0)
        return true;
#if !defined(Q_OS_WIN) && defined(SEEK_DATA)
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const off_t at = ::lseek(fd, 0, SEEK_DATA);
    const int err = errno;
    ::close(fd);
    return at < 0 && err == ENXIO;
#else
    return false;
#endif
}
} // namespace

void Worker::applyWanted(Torrent &t, const QList<int> &indexes)
{
    if (!t.ti)
        return;
    t.waitingWish = false;   // [iss-47] round 3: a wish that waited is older than this one
    const lt::file_storage &fs = t.ti->layout();
    std::vector<lt::download_priority_t> v(std::size_t(fs.num_files()), lt::dont_download);
    for (int i : indexes)
        if (i >= 0 && i < fs.num_files() && !fs.pad_file_at(lt::file_index_t(i)))
            v[std::size_t(i)] = lt::default_priority;
    const bool wasLtFinished = t.haveStatus && t.st.is_finished;
    // newly wanted files that are not complete → the torrent is unfinished again, even if libtorrent
    // completes them before we ever sample an unfinished status (then torrentFinished fires again)
    {
        std::vector<std::int64_t> fp;
        t.h.file_progress(fp, lt::torrent_handle::piece_granularity);
        for (std::size_t i = 0; i < v.size(); ++i) {
            const bool was = i < t.filePrio.size() ? t.filePrio[i] != lt::dont_download : true;
            if (v[i] != lt::dont_download && !was && i < fp.size() && fp[i] < fs.file_size(lt::file_index_t(int(i))))
                t.finishedReported = false;
        }
    }
    // [bundle-1] a file that is no longer wanted and holds nothing, made by this session when it was wanted (a widening
    // or Select Files, before any of its data came), goes from the disk before libtorrent hears of it, and so do the
    // folders made for it that are empty now: libtorrent then keeps the edges of the pieces it shares with wanted files
    // in its part file, as for a file that was never wanted, and no empty or hollow file is left beside the wanted ones.
    // A file with any byte stays (libtorrent keeps it as it is), and so does a file that was on the disk before it was
    // wanted (the user's: a torrent seeded in place)
    {
        const std::vector<lt::download_priority_t> now = t.h.get_file_priorities();
        std::vector<std::int64_t> fp;
        t.h.file_progress(fp, lt::torrent_handle::piece_granularity);
        const std::string save = t.haveStatus && !t.st.save_path.empty() ? t.st.save_path : t.rec.savePath.toStdString();
        const QString saveDir = QDir::cleanPath(QString::fromStdString(save));
        bool removed = false;
        for (std::size_t i = 0; i < v.size(); ++i) {
            const bool was = i < now.size() ? now[i] != lt::dont_download : true;
            if (fs.pad_file_at(lt::file_index_t(int(i))) || fs.file_size(lt::file_index_t(int(i))) == 0)
                continue;
            const QString path = QDir::cleanPath(QString::fromStdString(diskPath(fs, t.rec.names, lt::file_index_t(int(i)), save)));
            if (v[i] != lt::dont_download && !was) {
                // made wanted now: remember it if it is not on the disk yet, with the folders libtorrent will make for it
                if (QFileInfo::exists(path))
                    continue;
                QStringList dirs;
                for (QString d = QFileInfo(path).absolutePath(); d.startsWith(saveDir + QLatin1Char('/')) && !QFileInfo::exists(d);
                     d = QFileInfo(d).absolutePath())
                    dirs << d;
                t.madeWanted[int(i)] = dirs;
                continue;
            }
            if (v[i] != lt::dont_download || !was)
                continue;
            const auto made = t.madeWanted.find(int(i));
            if (made == t.madeWanted.end())
                continue;
            const QStringList dirs = made->second;
            t.madeWanted.erase(made);
            if ((i < fp.size() && fp[i] > 0) || !holdsNoData(path) || !QFile::remove(path))
                continue;
            removed = true;
            qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "file" << i << "no longer wanted and empty: removed from the disk";
            for (const QString &d : dirs)   // deepest first; rmdir leaves a folder that holds anything
                if (!QDir().rmdir(d))
                    break;
        }
        // libtorrent's open handles of those files are closed before the priorities change (its disk jobs run in order):
        // a file wanted again later is made anew, not written into the removed one
        if (removed)
            askFlush(t);   // [flush-1] counted: an uncounted flush made an earlier answer count for a later ask
    }
    t.h.prioritize_files(v);
    t.syncAll = true;   // [lt-1] data may leave the part file for the files
    t.syncedInCheck.clear();
    t.filePrio = v;
    applyFirstLast(t);      // [dl-1] file priorities overwrite piece priorities: band pieces again
    applyReservations(t);   // file priorities overwrite piece priorities: re-assert reservations
    applyStreamPriorities(t);   // [str-1] ... and a stream's (else the whole file would be fetched)
    // status() is executed after the posted priority jobs → is_finished reflects the new wishes
    t.st = t.h.status(kStatusFlags);
    t.haveStatus = true;
    if (wasLtFinished && !t.st.is_finished)
        wakeTorrent(t);
    checkFinished(t);
    refreshSoon(t.id);   // file priorities reach the picker only after a disk job
    t.resumeDirty = true;
}

// [iss-47] round 3: libtorrent takes a wish of files when its disk job for it has run (until then get_file_priorities
// gives the one before). A file ticked and unticked before that job ran was made by the job afterwards and stayed, empty
// (libtorrent keeps a file that is there when it is unwanted out of its part file): a wish waits until the one before
// is taken, at most 10 s
bool Worker::wishInFlight(Torrent &t) const
{
    if (!t.inSession || !t.ti || t.filePrio.empty())
        return false;
    const std::vector<lt::download_priority_t> applied = t.h.get_file_priorities();
    for (std::size_t i = 0; i < t.filePrio.size() && i < applied.size(); ++i)
        if ((t.filePrio[i] != lt::dont_download) != (applied[i] != lt::dont_download))
            return true;
    return false;
}

void Worker::setWantedFiles(const QString &id, const QList<int> &indexes)
{
    Torrent *t = find(id);
    if (!t)
        return;
    if (!t->inSession || !t->ti || t->namesHeld) {   // [iss-12] held: applied once its names are decided
        t->pendingWanted = indexes;
        return;
    }
    if (t->waitingWish || wishInFlight(*t)) {   // [iss-47] round 3: after the wish before (the latest one wins)
        if (!t->waitingWish)
            t->waitingSinceMs = QDateTime::currentMSecsSinceEpoch();
        t->waitingWish = true;
        t->waitingWanted = indexes;
        return;
    }
    applyWanted(*t, indexes);
    requestResume(*t);
}

void Worker::setPriority(const QString &id, int priority)
{
    Torrent *t = find(id);
    if (!t)
        return;
    t->rec.priority = qBound(-1, priority, 1);
    persistRecord(*t);
    if (!t->inSession)
        return;
    if (priority > 0)
        t->h.queue_position_top();
    else if (priority < 0)
        t->h.queue_position_bottom();
}

void Worker::recheck(const QString &id)
{
    Torrent *t = find(id);
    if (defer(t, [this, id] { recheck(id); }))
        return;
    if (afterRename(t, [this, id] { recheck(id); })) {   // [iss-12] once its files are under their new names
        t->rec.afterRename |= Record::kAfterRecheck;   // written down: a stop meanwhile does not lose it
        persistRecord(*t);
        return;
    }
    if (t && t->inSession) {
        t->replayed.clear();
        t->unwritten.clear();
        ++t->checksAsked;
        t->checkRunning = true;   // [iss-5] the pieces it finds are on disk (see piece_finished_alert)
        t->syncedInCheck.clear();   // [eng-1] the user checks: the files may have changed since they were synced
        t->inCheck = true;
        // [ver-1] libtorrent checks a paused torrent only once it runs: let it run for the check, it is
        // paused again as soon as the check has ended (torrent_checked_alert), before it fetches anything
        const lt::torrent_status st = t->h.status({});
        t->recheckOfFinished = st.is_finished;
        if ((st.flags & lt::torrent_flags::paused) && !(st.flags & lt::torrent_flags::auto_managed)) {
            t->pauseAfterCheck = true;
            t->h.force_recheck();
            t->h.resume();
        } else {
            t->h.force_recheck();
        }
        t->finishedReported = false;
    }
}

// [after-files] Unwanted files of a finished torrent off the disk. libtorrent 2.1.3 has no way to move a file it no longer
// wants into its part file (mmap_storage / pread_storage set_file_priority: "this is not implemented yet", the file is
// used as it is when it exists). So: the pieces a file shares with wanted files are read (read_piece), libtorrent closes
// its files (flush_cache), the engine deletes the files it may (dropReleased, then dropFilesDone; nothing is deleted
// here), a check makes libtorrent forget every piece it had of it and look at the files
// anew (initialize: a missing unwanted file is kept in the part file from then on), and the shared pieces are written
// again (add_piece): their part of the gone file lands in the part file, the wanted files are complete and seeded as
// before. If a write fails, libtorrent fetches those pieces from peers as any missing piece; it never announces a piece
// it does not hold, the check saw to that. A file is never released before its shared pieces are in memory
void Worker::dropFiles(const QString &id, const QList<int> &files)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, files] { dropFiles(id, files); }))
        return;
    if (!t || !t->inSession || !t->ti || t->removing || t->renaming || t->naming > 0 || !t->rec.seededPath.isEmpty())
        return;
    if (t->drop.step == Torrent::Drop::Released) {   // the engine asks again (it started again): the same files
        post([sink = m_sink, snaps = QList<TorrentSnapshot>{makeSnapshot(*t)}] { sink->wSnapshots(snaps); });
        return;
    }
    if (t->drop.step != Torrent::Drop::None) {
        qCInfo(lcBt).noquote() << "torrent" << id.left(8) << "drops files already: asked again later";
        QTimer::singleShot(5000, this, [this, id, files] { dropFiles(id, files); });
        return;
    }
    const lt::file_storage &fs = t->ti->layout();
    // the wish as it was given (libtorrent reports a new one only once its disk job ran)
    const std::vector<lt::download_priority_t> prio = t->filePrio.empty() ? t->h.get_file_priorities() : t->filePrio;
    const lt::torrent_status st = t->h.status(lt::torrent_handle::query_pieces | lt::torrent_handle::query_save_path);
    if (!st.is_finished)
        return;   // the engine asks when it is finished
    const std::string save = st.save_path.empty() ? t->rec.savePath.toStdString() : st.save_path;
    QSet<int> going;
    for (int i : files)
        if (i >= 0 && i < fs.num_files() && !fs.pad_file_at(lt::file_index_t(i)) && std::size_t(i) < prio.size()
            && prio[std::size_t(i)] == lt::dont_download && QFileInfo(QString::fromStdString(diskPath(fs, t->rec.names, lt::file_index_t(i), save))).isFile())
            going.insert(i);
    if (going.isEmpty())
        return;
    auto had = [&](int p) { return p >= 0 && p < int(st.pieces.size()) && st.pieces[lt::piece_index_t(p)]; };
    Torrent::Drop d;
    d.step = Torrent::Drop::Reading;
    for (int i : std::as_const(going)) {
        d.files << i;
        const lt::file_index_t fi(i);
        if (fs.file_size(fi) <= 0)
            continue;
        const int a = static_cast<int>(fs.map_file(fi, 0, 1).piece);
        const int b = static_cast<int>(fs.map_file(fi, fs.file_size(fi) - 1, 1).piece);
        for (int p = a; p <= b && !d.recheck; ++p)
            d.recheck = had(p);
        // [after2] every had piece across an edge of the file is read: its slice is what the file must hold there
        const qint64 off = fs.file_offset(fi), end = off + fs.file_size(fi);
        for (int p = a; p <= b; ++p) {
            const qint64 ps = qint64(p) * fs.piece_length(), pe = ps + fs.piece_size(lt::piece_index_t(p));
            if (!had(p) || (ps >= off && pe <= end))
                continue;
            d.edges.emplace(p, std::vector<char>());
        }
        for (int p : {a, b}) {
            if (!had(p) || d.readd.count(p))
                continue;
            // a piece that holds bytes of a file that stays wanted
            bool shared = false;
            for (const lt::file_slice &sl : fs.map_block(lt::piece_index_t(p), 0, fs.piece_size(lt::piece_index_t(p)))) {
                const int f = static_cast<int>(sl.file_index);
                if (!fs.pad_file_at(sl.file_index) && !going.contains(f) && std::size_t(f) < prio.size() && prio[std::size_t(f)] != lt::dont_download)
                    shared = true;
            }
            if (shared) {
                d.edges.emplace(p, std::vector<char>());
                d.readd.insert(p);
            }
        }
    }
    std::sort(d.files.begin(), d.files.end());
    t->drop = d;
    qCInfo(lcBt).noquote() << "torrent" << id.left(8) << "drops" << d.files.size() << "unwanted files," << int(d.readd.size()) << "pieces shared with wanted files kept";
    if (d.edges.empty()) {
        t->drop.step = Torrent::Drop::Flushing;
        askFlush(*t);   // [flush-1]
        t->drop.flushAt = t->flushesAsked;
        return;
    }
    for (const auto &e : t->drop.edges)
        t->h.read_piece(lt::piece_index_t(e.first));
}

// the files are closed (cache_flushed_alert): the engine is told (the snapshot's dropReleased) and deletes what it may
void Worker::dropReleased(Torrent &t)
{
    t.drop.step = Torrent::Drop::Released;
    // [after2] what libtorrent holds of each file now that they are closed: the pieces it has, by hash or by bytes
    const lt::file_storage &fs = t.ti->layout();
    const lt::torrent_status st = t.h.status(lt::torrent_handle::query_pieces);
    t.drop.content.clear();
    for (int i : std::as_const(t.drop.files)) {
        TorrentFileContent c;
        c.index = i;
        c.known = true;
        const lt::file_index_t fi(i);
        const qint64 off = fs.file_offset(fi), size = fs.file_size(fi), end = off + size;
        if (size > 0) {
            const int a = static_cast<int>(fs.map_file(fi, 0, 1).piece);
            const int b = static_cast<int>(fs.map_file(fi, size - 1, 1).piece);
            for (int p = a; p <= b; ++p) {
                if (p >= int(st.pieces.size()) || !st.pieces[lt::piece_index_t(p)])
                    continue;   // not had: the file must be zero there
                const qint64 ps = qint64(p) * fs.piece_length(), pe = ps + fs.piece_size(lt::piece_index_t(p));
                TorrentContentPart part;
                part.offset = qMax(ps, off) - off;
                part.length = qMin(pe, end) - qMax(ps, off);
                if (ps >= off && pe <= end) {
                    if (!t.ti->v1()) {
                        c.known = false;
                        break;
                    }
                    const lt::sha1_hash h = t.ti->hash_for_piece(lt::piece_index_t(p));
                    part.sha1 = QByteArray(reinterpret_cast<const char *>(h.data()), int(h.size()));
                } else {
                    const auto e = t.drop.edges.find(p);
                    if (!t.drop.verified.count(p) || e == t.drop.edges.end() || qint64(e->second.size()) < pe - ps) {
                        c.known = false;
                        break;
                    }
                    part.bytes = QByteArray(e->second.data() + (qMax(ps, off) - ps), int(part.length));
                }
                c.parts << part;
            }
        }
        t.drop.content << c;
    }
    qCInfo(lcBt).noquote() << "torrent" << t.id.left(8) << "unwanted files closed for the engine to delete:" << t.drop.files.size();
    post([sink = m_sink, snaps = QList<TorrentSnapshot>{makeSnapshot(t)}] { sink->wSnapshots(snaps); });
}

// the engine has deleted what it may: a check if anything of them went that libtorrent had, then the kept pieces
void Worker::dropFilesDone(const QString &id, bool removed)
{
    Torrent *t = find(id);
    if (!t || t->drop.step != Torrent::Drop::Released)
        return;
    qCInfo(lcBt).noquote() << "torrent" << id.left(8) << "unwanted files" << (removed ? "went:" : "stay:") << t->drop.files.size();
    if (!removed || !t->drop.recheck) {
        t->drop = {};
        post([sink = m_sink, snaps = QList<TorrentSnapshot>{makeSnapshot(*t)}] { sink->wSnapshots(snaps); });
        return;
    }
    t->drop.step = Torrent::Drop::Checking;
    recheck(t->id);
}

void Worker::moveStorage(const QString &id, const QString &dir)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, dir] { moveStorage(id, dir); }))
        return;
    if (deferNames(t, [this, id, dir] { moveStorage(id, dir); }))   // [iss-12] once its names are decided
        return;
    if (t && t->renaming) {   // [iss-12] refused while its files move (the facade refuses it too)
        post([sink = m_sink, id, dir] {
            sink->wStorageMoved(id, dir, false, MX_TR("its files are being renamed now; move it in a moment"));
        });
        return;
    }
    if (!t || !t->inSession) {
        post([sink = m_sink, id, dir] { sink->wStorageMoved(id, dir, false, MX_TR("unknown torrent")); });
        return;
    }
    t->h.move_storage(dir.toStdString(), lt::move_flags_t::fail_if_exist);
}

// [safe-1] flush_cache is a job that waits for every write of the torrent that was queued before
// it; cache_flushed_alert follows
void Worker::flush(const QString &id)
{
    Torrent *t = find(id);
    if (defer(t, [this, id] { flush(id); }))
        return;
    if (!t || !t->inSession) {
        post([sink = m_sink, id] { sink->wFlushed(id); });
        return;
    }
    askFlush(*t);
    // [flush-1] its own answer, not one of a flush asked before it. Asked again while it waits: the first mark stays, so
    // that an answer libtorrent lost (its alert queue was full) is made up for by the next one, and never too early
    if (t->engineFlushAt == 0)
        t->engineFlushAt = t->flushesAsked;
}

void Worker::reannounce(const QString &id)
{
    Torrent *t = find(id);
    if (defer(t, [this, id] { reannounce(id); }))
        return;
    if (!t || !t->inSession)
        return;
    t->h.force_reannounce(0, -1, lt::torrent_handle::ignore_min_interval);
    if (m_online && m_cfg.dht)
        t->h.force_dht_announce();
}

// [iss-51] Force Reannounce (Transfers): every tracker and the DHT now, but a tracker only once the minimum interval it
// asked for is over (libtorrent's force_reannounce without ignore_min_interval waits for it); what was done goes back
void Worker::announceNow(const QString &id)
{
    Torrent *t = find(id);
    if (defer(t, [this, id] { announceNow(id); }))
        return;
    AnnounceResult r;
    if (t && t->inSession && !t->removing) {
        r.found = true;
        const lt::torrent_status st = t->h.status({});
        r.paused = bool(st.flags & lt::torrent_flags::paused);
        r.isPrivate = t->ti && t->ti->priv();
        if (!r.paused) {
            const auto now = lt::clock_type::now();
            for (const lt::announce_entry &e : t->h.trackers()) {
                bool any = false, later = false;
                lt::time_point32 soonest = (lt::time_point32::max)();
                for (const lt::announce_endpoint &ep : e.endpoints) {
                    if (!ep.enabled)
                        continue;
                    for (const lt::announce_infohash &ih : ep.info_hashes) {
                        any = true;
                        if (ih.min_announce > now) {
                            later = true;
                            soonest = std::min(soonest, ih.min_announce);
                        }
                    }
                }
                if (!any)
                    continue;
                if (later) {
                    ++r.trackersLater;
                    const qint64 ms = std::chrono::duration_cast<std::chrono::milliseconds>(soonest - now).count();
                    r.laterMs = r.laterMs > 0 ? std::min(r.laterMs, ms) : ms;
                } else {
                    ++r.trackersNow;
                }
            }
            t->h.force_reannounce(0, -1);
            if (m_online && m_cfg.dht && !r.isPrivate) {
                t->h.force_dht_announce();
                r.dht = true;
            }
        }
    }
    qCInfo(lcBt) << "force reannounce" << id.left(8) << ": trackers now" << r.trackersNow << ", later" << r.trackersLater
                 << ", DHT" << r.dht << (r.paused ? ", paused" : "");
    post([sink = m_sink, id, r] { sink->wAnnounced(id, r); });
}

lt::download_priority_t Worker::naturalPiecePriority(const Torrent &t, int piece) const
{
    if (!t.ti)
        return lt::default_priority;
    const lt::file_storage &fs = t.ti->layout();
    const std::vector<lt::file_slice> slices = fs.map_block(lt::piece_index_t(piece), 0, fs.piece_size(lt::piece_index_t(piece)));
    std::uint8_t best = 0;
    for (const lt::file_slice &s : slices) {
        if (fs.pad_file_at(s.file_index) || s.size == 0)
            continue;
        const std::size_t fi = std::size_t(static_cast<int>(s.file_index));
        const std::uint8_t p = fi < t.filePrio.size() ? static_cast<std::uint8_t>(t.filePrio[fi])
                                                      : static_cast<std::uint8_t>(lt::default_priority);
        best = std::max(best, p);
    }
    // [dl-1] first and last pieces first: the band pieces of wanted files go to the top
    if (best > 0 && t.firstLast && t.bandPieces.count(piece))
        best = static_cast<std::uint8_t>(lt::top_priority);
    // [str-1] streaming: the pieces a player waits for at the top; restrict: nothing else
    if (t.streamOn) {
        if (t.streamPieces.count(piece))
            return best > 0 ? lt::top_priority : lt::dont_download;
        if (t.streamRestrict)
            return lt::dont_download;
    }
    return lt::download_priority_t(best);
}

// [dl-1] qBittorrent's "Download first and last pieces first", per wanted file: the pieces covering
// the head and the tail band (mx::order: 1 % of the file, at least 4 MiB, at most a quarter) get the
// top priority; with the flag off they go back to the file's priority. Reserved pieces stay reserved.
void Worker::applyFirstLast(Torrent &t)
{
    if (!t.inSession || !t.ti)
        return;
    const lt::file_storage &fs = t.ti->layout();
    std::set<int> band;
    if (t.firstLast) {
        const qint64 L = fs.piece_length();
        for (int i = 0; i < fs.num_files(); ++i) {
            const lt::file_index_t fi(i);
            if (fs.pad_file_at(fi) || fs.file_size(fi) <= 0)
                continue;
            if (std::size_t(i) < t.filePrio.size() && t.filePrio[std::size_t(i)] == lt::dont_download)
                continue;
            const qint64 off = fs.file_offset(fi), len = fs.file_size(fi), end = off + len;
            const qint64 he = off + mx::order::headBandBytes(len), ts = end - mx::order::tailBandBytes(len);
            for (qint64 p = off / L; p <= (he - 1) / L; ++p) band.insert(int(p));
            for (qint64 p = ts / L; p <= (end - 1) / L; ++p) band.insert(int(p));
        }
    }
    std::set<int> touch = band;
    touch.insert(t.bandPieces.begin(), t.bandPieces.end());
    t.bandPieces = band;
    std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>> v;
    for (int p : touch) {
        if (p < 0 || p >= t.ti->num_pieces() || t.reserved.count(p))
            continue;
        v.emplace_back(lt::piece_index_t(p), naturalPiecePriority(t, p));
    }
    if (!v.empty())
        t.h.prioritize_pieces(v);
}

void Worker::setOrder(const QString &id, bool sequential, bool firstLast)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, sequential, firstLast] { setOrder(id, sequential, firstLast); }))
        return;
    if (deferNames(t, [this, id, sequential, firstLast] { setOrder(id, sequential, firstLast); }))   // [iss-12] once its names are decided
        return;
    if (!t || !t->inSession)
        return;
    const bool changed = t->seqOrder != sequential || t->firstLast != firstLast;
    t->seqOrder = sequential;
    t->firstLast = firstLast;
    if (sequential)
        t->h.set_flags(lt::torrent_flags::sequential_download);
    else
        t->h.unset_flags(lt::torrent_flags::sequential_download);
    applyFirstLast(*t);   // no metadata yet: onMetadata() applies it
    if (changed)
        qCInfo(lcBt).noquote() << "download order of" << id.left(8) << (sequential ? "sequential" : "normal")
                               << (firstLast ? "+ first and last pieces first" : "") << "(" << t->bandPieces.size() << "band pieces)";
}

// [str-1] streaming. mode 0: libtorrent's time-critical pieces (set_piece_deadline: requested from
// the fastest peers, re-requested from others when late) on top of the top priority; mode 1: the top
// priority only. With restrict every other piece gets priority 0 (nothing but what players read).
void Worker::setStream(const QString &id, const QList<QPair<int, int>> &pieces, bool restrict, int mode)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, pieces, restrict, mode] { setStream(id, pieces, restrict, mode); }))
        return;
    if (deferNames(t, [this, id, pieces, restrict, mode] { setStream(id, pieces, restrict, mode); }))   // [iss-12] once its names are decided
        return;
    if (!t || !t->inSession || !t->ti)
        return;
    const int n = t->ti->num_pieces();
    std::set<int> want;
    for (const auto &p : pieces)
        if (p.first >= 0 && p.first < n)
            want.insert(p.first);
    const bool wasOn = t->streamOn, wasRestrict = t->streamRestrict;
    const std::set<int> old = t->streamPieces;
    t->streamOn = !want.empty() || restrict;
    t->streamRestrict = restrict;
    t->streamPieces = want;
    const bool wasLtFinished = t->haveStatus && t->st.is_finished;
    // restrict: every piece, every time (a change of the file priorities by anyone resets libtorrent's
    // piece priorities; a piece left at its file priority would be fetched)
    if (restrict || wasOn != t->streamOn || wasRestrict != t->streamRestrict) {
        applyStreamPriorities(*t, true);
    } else {
        std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>> v;
        std::set<int> touch = old;
        touch.insert(want.begin(), want.end());
        for (int p : touch)
            if (!t->reserved.count(p) && (old.count(p) != want.count(p)))
                v.emplace_back(lt::piece_index_t(p), naturalPiecePriority(*t, p));
        if (!v.empty())
            t->h.prioritize_pieces(v);
    }
    for (int p : old)
        if (!want.count(p))
            t->h.reset_piece_deadline(lt::piece_index_t(p));
    if (mode == 0)
        for (const auto &p : pieces)
            if (want.count(p.first) && !t->reserved.count(p.first) && !t->h.have_piece(lt::piece_index_t(p.first)))
                t->h.set_piece_deadline(lt::piece_index_t(p.first), qMax(0, p.second));
    if (wasOn != t->streamOn)
        qCInfo(lcBt).noquote() << "stream" << id.left(8) << (t->streamOn ? (restrict ? "on (only what players read)" : "on") : "off")
                               << "mode" << (mode == 0 ? "deadlines" : "priorities");
    t->st = t->h.status(kStatusFlags);
    t->haveStatus = true;
    if (wasLtFinished && !t->st.is_finished)
        wakeTorrent(*t);   // a finished torrent drops its seeds: get them back for the new pieces
    refreshSoon(id);
    applyStreamPeers();
}

// [str-1] A piece libtorrent reports as finished was verified from its memory (the blocks wait in
// the write queue); the file gets them a moment later, on a slow disk or a busy machine a long
// moment. Who reads the file itself (a stream) must wait for that: the piece is read back through
// libtorrent (read_piece, served from that queue or from the file) and compared with the bytes of
// the files, again and again until they are the same.
namespace {
constexpr int kOnDiskTries = 80;   // about 17 s
int onDiskRetryMs(int tries) { return qMin(250, 10 * tries); }
// test seams: the first look at every piece waits this long (ms), and this many looks at every
// piece find the file without it (a write that is late)
int onDiskTestDelayMs() { return qEnvironmentVariableIntValue("MX_BT_ONDISK_TEST_DELAY_MS"); }
int onDiskTestMisses() { return qEnvironmentVariableIntValue("MX_BT_ONDISK_TEST_MISSES"); }
} // namespace

void Worker::confirmOnDisk(const QString &id, const QList<int> &pieces)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, pieces] { confirmOnDisk(id, pieces); }))
        return;
    if (!t || !t->inSession || !t->ti)
        return;
    const int n = t->ti->num_pieces();
    const qint64 now = m_clock.elapsed();
    for (int p : pieces) {
        if (p < 0 || p >= n)
            continue;
        auto it = t->onDiskAsk.find(p);
        if (it != t->onDiskAsk.end()) {
            // asked long ago and no answer (libtorrent drops alerts when its queue is full): again
            if (now - it->second.askedMs > 20000)
                readForOnDisk(id, p);
            continue;
        }
        if (t->h.have_piece(lt::piece_index_t(p)))
            askOnDisk(*t, p);
    }
}

void Worker::askOnDisk(Torrent &t, int piece)
{
    if (!t.inSession || !t.ti || t.onDiskAsk.count(piece))
        return;
    t.onDiskAsk[piece].askedMs = m_clock.elapsed();
    const int wait = onDiskTestDelayMs();
    if (wait <= 0) {
        t.h.read_piece(lt::piece_index_t(piece));
        return;
    }
    const QString id = t.id;
    QTimer::singleShot(wait, this, [this, id, piece] { readForOnDisk(id, piece); });
}

void Worker::readForOnDisk(const QString &id, int piece)
{
    Torrent *t = find(id);
    if (!t)
        return;
    auto it = t->onDiskAsk.find(piece);
    if (it == t->onDiskAsk.end())
        return;
    if (!t->inSession || t->removing) {
        t->onDiskAsk.erase(it);
        return;
    }
    it->second.askedMs = m_clock.elapsed();
    t->h.read_piece(lt::piece_index_t(piece));
}

// the part of the piece that lies in files libtorrent writes (a file that is not wanted keeps its
// share of a piece in the part file) is the same in those files
bool Worker::pieceIsInFiles(const Torrent &t, int piece, const char *data, int size) const
{
    if (!t.ti || !data || size <= 0)
        return false;
    const lt::file_storage &fs = t.ti->layout();
    const std::string save = t.haveStatus && !t.st.save_path.empty() ? t.st.save_path : t.rec.savePath.toStdString();
    const std::vector<lt::download_priority_t> prio = t.h.get_file_priorities();
    qint64 at = 0;
    for (const lt::file_slice &s : fs.map_block(lt::piece_index_t(piece), 0, size)) {
        const int fi = static_cast<int>(s.file_index);
        const bool skip = (fs.file_flags(s.file_index) & lt::file_storage::flag_pad_file)
                          || (fi < int(prio.size()) && prio[std::size_t(fi)] == lt::dont_download);
        if (!skip) {
            QFile f(QString::fromStdString(diskPath(fs, t.rec.names, s.file_index, save)));   // [iss-12]
            if (!f.open(QIODevice::ReadOnly | QIODevice::Unbuffered) || !f.seek(s.offset))
                return false;
            const QByteArray got = f.read(s.size);
            if (got.size() != s.size || std::memcmp(got.constData(), data + at, std::size_t(s.size)) != 0)
                return false;
        }
        at += s.size;
    }
    return at == size;
}

void Worker::applyStreamPriorities(Torrent &t, bool force)
{
    if (!t.inSession || !t.ti || (!t.streamOn && !force))
        return;
    const int n = t.ti->num_pieces();
    std::vector<lt::download_priority_t> v(static_cast<std::size_t>(n), lt::dont_download);
    for (int p = 0; p < n; ++p)
        v[std::size_t(p)] = t.reserved.count(p) ? lt::dont_download : naturalPiecePriority(t, p);
    t.h.prioritize_pieces(v);
}

void Worker::applyReservations(Torrent &t)
{
    if (!t.inSession || !t.ti || t.reserved.empty())
        return;
    std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>> v;
    for (int p : t.reserved)
        if (p >= 0 && p < t.ti->num_pieces())
            v.emplace_back(lt::piece_index_t(p), lt::dont_download);
    t.h.prioritize_pieces(v);
}

void Worker::reserve(const QString &id, const QList<int> &pieces, bool on)
{
    Torrent *t = find(id);
    if (defer(t, [this, id, pieces, on] { reserve(id, pieces, on); }))
        return;
    if (deferNames(t, [this, id, pieces, on] { reserve(id, pieces, on); }))   // [iss-12] once its names are decided
        return;
    if (!t)
        return;
    const int n = t->ti ? t->ti->num_pieces() : INT_MAX;
    std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>> v;
    const bool hadReserved = !t->reserved.empty();
    for (int p : pieces) {
        if (p < 0 || p >= n)
            continue;
        if (on) {
            if (t->inSession && t->ti && t->h.have_piece(lt::piece_index_t(p)))
                continue;
            if (t->reserved.insert(p).second)
                v.emplace_back(lt::piece_index_t(p), lt::dont_download);
        } else if (t->reserved.erase(p)) {
            v.emplace_back(lt::piece_index_t(p), naturalPiecePriority(*t, p));
        }
    }
    if (hadReserved != !t->reserved.empty())
        applyStreamPeers();   // [rare-604] before the priorities: libtorrent applies both in this order
    if (!v.empty() && t->inSession && t->ti) {
        const bool wasLtFinished = t->haveStatus && t->st.is_finished;
        t->h.prioritize_pieces(v);
        t->st = t->h.status(kStatusFlags);
        t->haveStatus = true;
        if (wasLtFinished && !t->st.is_finished)
            wakeTorrent(*t);
        refreshSoon(id);
    }
}

void Worker::inject(const QString &id, int piece, const QByteArray &data)
{
    Torrent *t = find(id);
    auto fail = [&] {
        if (t)
            notePieces(*t).pieceFail << piece;
        else
            post([sink = m_sink, id, piece] { sink->wPieces(id, {}, {piece}); });
    };
    if (!t || !t->ti || t->removing) {
        fail();
        flushPieceEvents();
        return;
    }
    const lt::torrent_info &ti = *t->ti;
    if (piece < 0 || piece >= ti.num_pieces() || data.size() != ti.piece_size(lt::piece_index_t(piece))) {
        qCInfo(lcBt) << "inject" << id << piece << ": bad index or size" << data.size();
        fail();
        flushPieceEvents();
        return;
    }
    if (t->inSession && t->h.have_piece(lt::piece_index_t(piece))) {
        if (!t->unwritten.count(piece))
            notePieces(*t).pieceDone << piece;   // no-op, but settle the caller's bookkeeping
        flushPieceEvents();
        return;
    }
    if (ti.info_hashes().has_v1()) {
        lt::hasher h(data.constData(), data.size());
        if (h.final() != ti.hash_for_piece(lt::piece_index_t(piece))) {
            qCInfo(lcBt) << "inject" << id << piece << ": SHA-1 mismatch, rejected before writing";
            fail();
            flushPieceEvents();
            return;
        }
    }
    if (!t->inSession || t->renaming || isChecking(t->h.status({}).state)) {   // [iss-12] also while its files move
        t->held[piece] = data;
        return;
    }
    Inject &inj = t->injected[piece];
    inj.data = data;
    inj.retries = 0;
    t->h.add_piece(lt::piece_index_t(piece), std::vector<char>(data.constBegin(), data.constEnd()));
}

void Worker::flushHeld(Torrent &t)
{
    if (t.held.empty())
        return;
    auto held = std::move(t.held);
    t.held.clear();
    for (auto &kv : held)
        inject(t.id, kv.first, kv.second);
}

void Worker::addPeer(const QString &id, const QString &endpoint)
{
    Torrent *t = find(id);
    QString host;
    int port = 0;
    if (!t || !parseHostPort(endpoint, &host, &port, 6881))
        return;
    lt::error_code ec;
    const lt::address a = lt::make_address(host.toStdString(), ec);
    if (ec)
        return;
    const lt::tcp::endpoint ep(a, std::uint16_t(port));
    if (t->removing)
        return;
    if (t->inSession)
        t->h.connect_peer(ep);
    else
        t->pendingPeers.push_back(ep);
}

void Worker::banPeerAddress(const QString &address)
{
    if (!m_ses)
        return;
    lt::error_code ec;
    lt::make_address(address.toStdString(), ec);
    if (ec)
        return;
    m_banned.insert(address);
    applyIpFilter();
}

// libtorrent quirk (2.0.15 and 2.1.3) (read in torrent.cpp / peer_list.cpp, verified by
// tst_bt_inject::unreserveHandsBackToPicker): when a torrent goes from "finished" (only priority-0
// pieces missing) back to "downloading" because priorities changed, the peer list's connect-candidate
// count is only recalculated inside connect_one_peer(), which the session only calls for torrents with
// candidates > 0. Seeds are not candidates while finished, so a torrent whose known peers are all
// seeds never reconnects. Adding one NEW peer entry makes candidates > 0 → connect_one_peer() →
// recalculation → the known seeds become candidates again. We add an RFC 5737 TEST-NET-1 address
// (never routable; the attempt just fails) and also re-announce.
void Worker::wakeTorrent(Torrent &t)
{
    if (!t.inSession)
        return;
    const std::uint32_t n = QRandomGenerator::global()->bounded(1u, 255u);
    const lt::address_v4 dummy(0xC0000200u | n);   // 192.0.2.n
    t.h.connect_peer(lt::tcp::endpoint(dummy, std::uint16_t(QRandomGenerator::global()->bounded(20000, 60000))));
    if (m_online) {
        t.h.force_reannounce(0, -1, lt::torrent_handle::ignore_min_interval);
        if (m_cfg.dht)
            t.h.force_dht_announce();
    }
}

void Worker::refreshSoon(const QString &id)
{
    for (int ms : {300, 1500}) {
        QTimer::singleShot(ms, this, [this, id] {
            Torrent *t = find(id);
            if (!t || !t->inSession || t->removing || t->namesHeld)   // [iss-12] held: every file at 0 on purpose
                return;
            const bool wasLtFinished = t->haveStatus && t->st.is_finished;
            t->st = t->h.status(kStatusFlags);
            t->haveStatus = true;
            if (wasLtFinished && !t->st.is_finished)
                wakeTorrent(*t);
            const std::vector<lt::download_priority_t> ltPrio = t->h.get_file_priorities();
            if (!t->filePrio.empty() && ltPrio != t->filePrio) {
                qCInfo(lcBt) << "file priorities of" << id << "not applied by libtorrent yet; re-applying";
                t->h.prioritize_files(t->filePrio);
                applyFirstLast(*t);   // [dl-1]
                applyReservations(*t);
                applyStreamPriorities(*t);   // [str-1]
            } else if (t->firstLast || t->streamOn) {
                // [dl-1] a file-priority job that landed after the band priorities overwrote them; [str-1] the same
                // for a stream's priorities
                applyFirstLast(*t);
                applyReservations(*t);
                applyStreamPriorities(*t);
            }
            checkFinished(*t);
            const QList<TorrentSnapshot> snaps{makeSnapshot(*t)};
            post([sink = m_sink, snaps] { sink->wSnapshots(snaps); });
        });
    }
}

void Worker::applyIpFilter()
{
    if (!m_ses)
        return;
    lt::ip_filter f;
    lt::error_code ec;
    if (m_cfg.i2pOnly) {   // [i2p-1] I2P peers have no IP address: nobody who has one is a peer here
        f.add_rule(lt::make_address("0.0.0.1"), lt::make_address("255.255.255.255"), lt::ip_filter::blocked);   // an incoming I2P stream has 0.0.0.0
        f.add_rule(lt::make_address("::"), lt::make_address("ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"), lt::ip_filter::blocked);
    }
    for (const QString &b : std::as_const(m_banned)) {
        const lt::address a = lt::make_address(b.toStdString(), ec);
        if (!ec)
            f.add_rule(a, a, lt::ip_filter::blocked);
    }
    m_ses->set_ip_filter(f);
}

// ------------------------------------------------------------------------------------------------ alerts
void Worker::scheduleAlerts()
{
    // called on a libtorrent thread
    if (!m_alertsPending.exchange(true))
        QMetaObject::invokeMethod(this, [this] { drainAlerts(); }, Qt::QueuedConnection);
}

void Worker::drainAlerts()
{
    m_alertsPending = false;
    if (!m_ses)
        return;
    std::vector<lt::alert *> alerts;
    m_ses->pop_alerts(&alerts);
    // [lt-1] the queue was full: a finished piece may be among the lost ones, the next resume data syncs
    // every file (this alert is the last of its batch, so it is looked for first)
    for (const lt::alert *a : alerts)
        if (a->type() == lt::alerts_dropped_alert::alert_type) {
            qCWarning(lcBt).noquote() << userText(qs(a->message()));
            for (auto &kv : m_t) {
                Torrent &t = kv.second;
                t.syncAll = true;
                t.syncedInCheck.clear();
                if (!t.ti || librarySeed(t))
                    continue;
                for (int i = 0; i < t.ti->num_pieces(); ++i)   // told again by checkWritten()
                    if (std::size_t(i) >= t.replayed.size() || !t.replayed[std::size_t(i)])
                        t.unwritten.insert(i);
                m_writtenTimer->start(10);
            }
        }
    for (lt::alert *a : alerts) {
        try {
            handleAlert(a);
        } catch (const std::exception &e) {
            qCWarning(lcBt) << "alert handler:" << e.what();
        }
    }
    flushPieceEvents();
}

// [lt-1] flush_cache() is a job that runs after every write asked for before it; cache_flushed_alert
// follows, in the order of the calls. libtorrent asks for one itself when a torrent is complete (after its
// last piece was verified, so it counts as well)
void Worker::askFlush(Torrent &t)
{
    ++t.flushesAsked;
    t.h.flush_cache();
}

void Worker::fence(Torrent &t)
{
    t.fenced = t.unwritten;
    t.fenceMs = m_clock.elapsed();
    // [iss-5] test seam: the flush is asked that much later (a disk busy with other checks), so the pieces of a
    // seed stay "unwritten" that long
    const int delayMs = qEnvironmentVariableIntValue("MX_BT_TEST_FLUSH_DELAY_MS");
    if (delayMs > 0) {
        t.fenceAt = ++t.flushesAsked;
        QTimer::singleShot(delayMs, this, [this, id = t.id] {
            if (Torrent *x = find(id); x && x->inSession && !x->removing)
                x->h.flush_cache();
        });
        return;
    }
    askFlush(t);
    t.fenceAt = t.flushesAsked;
}

void Worker::onFlushed(Torrent &t)
{
    t.flushesDone = qMin(t.flushesDone + 1, t.flushesAsked);
    if (t.fenceAt == 0 || t.flushesDone < t.fenceAt)
        return;
    t.fenceAt = 0;
    for (const int p : std::exchange(t.fenced, {}))
        if (t.unwritten.erase(p)) {
            notePieces(t).pieceDone << p;
            if (t.streamOn)
                askOnDisk(t, p);
        }
    t.wroteAll = t.unwritten.empty();
    m_writtenTimer->start(0);   // tells of them, and of the finished torrent
}

// [lt-1] a verified piece stays in libtorrent's download queue until its last block is written. A complete
// torrent has no such queue any more although the last pieces may still wait: there a flush tells
void Worker::checkWritten()
{
    if (!m_ses)
        return;
    bool more = false;
    const qint64 now = m_clock.elapsed();
    QStringList ids;
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (!t.inSession || t.removing) {
            t.unwritten.clear();
            continue;
        }
        if (!t.unwritten.empty()) {
            std::vector<lt::partial_piece_info> q;
            t.h.get_download_queue(q);
            const lt::torrent_status st = t.h.status(lt::torrent_handle::query_pieces);   // after the queue
            if (st.is_seeding) {
                if (t.fenceAt == 0 || now - t.fenceMs > 10000)
                    fence(t);
                continue;
            }
            std::set<int> waiting;
            for (const lt::partial_piece_info &pp : q)
                waiting.insert(static_cast<int>(pp.piece_index));
            for (auto it = t.unwritten.begin(); it != t.unwritten.end();) {
                const int p = *it;
                if (waiting.count(p)) {
                    ++it;
                    continue;
                }
                it = t.unwritten.erase(it);
                if (p >= int(st.pieces.size()) || !st.pieces[lt::piece_index_t(p)])   // writing it failed
                    continue;
                notePieces(t).pieceDone << p;
                if (t.streamOn)   // [str-1] a player may wait for it: told as soon as the files hold it
                    askOnDisk(t, p);
            }
            more = more || !t.unwritten.empty();
            t.wroteAll = t.unwritten.empty();
        }
        if (std::exchange(t.wroteAll, false))
            ids << kv.first;
    }
    flushPieceEvents();
    for (const QString &id : std::as_const(ids))
        if (Torrent *t = find(id))
            checkFinished(*t);
    if (more && !m_writtenTimer->isActive())
        m_writtenTimer->start(10);
}

// [iss-9] the torrents with piece events waiting: the alerts are drained ten times a second, and going
// through every torrent each time was most of the idle time with thousands of library seeds
Worker::Torrent &Worker::notePieces(Torrent &t)
{
    m_pieceEvents.insert(t.id);
    return t;
}

void Worker::flushPieceEvents()
{
    if (m_pieceEvents.isEmpty())
        return;
    const QSet<QString> ids = std::exchange(m_pieceEvents, {});
    m_pieceFlushSteps += ids.size();
    for (const QString &id : ids) {
        Torrent *found = find(id);
        if (!found)
            continue;
        Torrent &t = *found;
        if (!t.pieceDone.isEmpty() || !t.pieceFail.isEmpty()) {
            const QList<int> done = std::exchange(t.pieceDone, {});
            const QList<int> fail = std::exchange(t.pieceFail, {});
            post([sink = m_sink, id = t.id, done, fail] { sink->wPieces(id, done, fail); });
        }
        if (!t.pieceOnDisk.isEmpty()) {   // [str-1] after the finished pieces
            const QList<int> onDisk = std::exchange(t.pieceOnDisk, {});
            post([sink = m_sink, id = t.id, onDisk] { sink->wPiecesOnDisk(id, onDisk); });
        }
    }
}

void Worker::onMetadata(Torrent &t)
{
    if (t.metadataReported || !t.inSession)
        return;
    auto ti = t.h.torrent_file();
    if (!ti || !ti->is_valid())
        return;
    t.ti = ti;
    t.metadataReported = true;
    applyAutoTrackers(t);   // [iss-4] now it is known whether the torrent is private
    if (t.rec.takeNothing) {   // [i2p-1] libtorrent has started it without a check of the files: from now on as any other
        t.rec.takeNothing = false;
        persistRecord(t);
    }
    if (!m_cfg.webSeeds)
        for (const std::string &w : t.h.url_seeds())
            t.h.remove_url_seed(w);
    if (t.rec.name.isEmpty()) {
        t.rec.name = qs(ti->name());
        persistRecord(t);
    }
    // [iss-12] the names of its files are not decided: every file stays at priority 0 (holdForNames) until the
    // facade has decided them (wTorrentMetadata(decide) -> decideNames)
    const bool decide = !t.rec.namesDecided && t.rec.seededPath.isEmpty();
    if (decide) {
        t.namesHeld = true;
        writeTorrentFileNow(t);   // no resume data is written while it is held: a stop meanwhile keeps the metadata
        applyStreamPeers();
    } else {
        metadataPriorities(t);
    }
    // [iss-9] a library seed: the facade reads its piece hashes from libtorrent's own torrent_info (one copy)
    const bool lib = librarySeed(t);
    const QByteArray hashes = lib ? QByteArray() : v1PieceHashes(*ti);
    const std::shared_ptr<const lt::torrent_info> shared = lib ? ti : nullptr;
    const TorrentSnapshot snap = makeSnapshot(t);
    post([sink = m_sink, id = t.id, hashes, snap, shared, decide] { sink->wTorrentMetadata(id, hashes, snap, shared, decide); });
}

void Worker::metadataPriorities(Torrent &t, const std::vector<lt::download_priority_t> *given)
{
    t.filePrio = given ? *given : t.h.get_file_priorities();
    if (!t.pendingWanted.isEmpty()) {
        applyWanted(t, t.pendingWanted);
        t.pendingWanted.clear();
    }
    applyFirstLast(t);   // [dl-1] the band pieces are known now
    applyReservations(t);
    if (inStreamCache(t.rec.savePath) && !t.streamOn && t.ti) {   // [str-1] nothing until the engine names the pieces players read
        t.streamOn = t.streamRestrict = true;
        t.h.prioritize_pieces(std::vector<lt::download_priority_t>(std::size_t(t.ti->num_pieces()), lt::dont_download));
        applyStreamPeers();
    }
}

bool Worker::reallyFinished(const Torrent &t) const
{
    // [iss-12] held: nothing is wanted yet, it is not done; also when libtorrent's status has the metadata before the
    // metadata alert (onMetadata) is handled: its files are at 0 then too
    if (!t.haveStatus || !t.st.has_metadata || t.namesHeld || (!t.rec.namesDecided && t.rec.seededPath.isEmpty()))
        return false;
    if (!(t.st.is_finished || t.st.is_seeding))
        return false;
    if (isChecking(t.st.state) || !t.unwritten.empty())
        return false;
    // libtorrent's is_finished can be stale right after a priority change (file priorities reach the
    // picker only after a disk job): the files themselves are the ground truth
    if (t.inSession && t.ti && !t.st.is_seeding) {
        std::vector<std::int64_t> fp;
        t.h.file_progress(fp, lt::torrent_handle::piece_granularity);
        const lt::file_storage &fs = t.ti->layout();
        for (int i = 0; i < fs.num_files() && std::size_t(i) < fp.size(); ++i) {
            const lt::file_index_t fi(i);
            const bool wanted = !fs.pad_file_at(fi)
                                && (std::size_t(i) >= t.filePrio.size() || t.filePrio[std::size_t(i)] != lt::dont_download);
            if (wanted && fp[std::size_t(i)] < fs.file_size(fi))
                return false;
        }
    }
    for (int p : t.reserved) {
        if (naturalPiecePriority(t, p) == lt::dont_download)
            continue;
        const bool have = int(t.st.pieces.size()) > p ? t.st.pieces[lt::piece_index_t(p)] : false;
        if (!have)
            return false;
    }
    return true;
}

void Worker::checkFinished(Torrent &t)
{
    const bool fin = reallyFinished(t);
    if (fin && !t.finishedReported) {
        t.finishedReported = true;
        post([sink = m_sink, snap = makeSnapshot(t)] { sink->wTorrentFinished(snap); });
        requestResume(t);
        if (!m_cfg.seedCompleted && t.rec.seededPath.isEmpty()) {
            t.h.unset_flags(lt::torrent_flags::auto_managed);
            t.h.pause();
        }
    } else if (!fin && t.finishedReported && t.haveStatus && !(t.st.is_finished || t.st.is_seeding)) {
        t.finishedReported = false;   // more pieces wanted again (wanted files / recheck)
    }
}

void Worker::handleAlert(lt::alert *a)
{
    if (!m_probes.empty() && probeAlert(a))   // [parent-files]
        return;
    switch (a->type()) {
    case lt::add_torrent_alert::alert_type: {
        auto *aa = static_cast<lt::add_torrent_alert *>(a);
        const QString id = hexId(aa->params.ti ? aa->params.ti->info_hashes() : aa->params.info_hashes);
        if (m_libInFlight.remove(id) && m_libInFlight.isEmpty())   // [iss-9] the batch is in: the next one
            libraryBatchLanded();
        Torrent *t = find(id);
        if (aa->error) {
            const QString msg = qs(aa->error.message());
            qCWarning(lcBt) << "add failed" << id << msg;
            if (t && !t->inSession) {
                deletePersisted(id);
                m_t.erase(id);
            }
            post([sink = m_sink, id, msg] {
                sink->wTorrentError(id, msg);
                sink->wTorrentRemoved(id);
            });
            break;
        }
        if (!t) {   // unknown (should not happen) → drop it
            m_ses->remove_torrent(aa->handle);
            break;
        }
        t->h = aa->handle;
        t->inSession = true;
        m_byHandle[aa->handle] = id;
        if (t->removing) {
            if (t->quiet)
                t->h.replace_trackers({});
            m_ses->remove_torrent(t->h, t->deleteFiles ? lt::session::delete_files : lt::remove_flags_t{});
            break;
        }
        if (t->rec.i2p == 1)   // [i2p-1] "also": the .torrent or the resume data may have set it
            t->h.unset_flags(lt::torrent_flags::i2p_torrent);
        // [bt-2] a shared file offered as a torrent is not announced on the LAN (Local Service Discovery): libtorrent
        // announces the running torrents in turn, all of them every 5 minutes, one packet each, so 5,000 shared
        // files sent 17 multicast packets a second to every machine of the LAN (measured), for info hashes nobody
        // there knows. A LAN peer that downloads one still finds this seed: its own announce reaches the session,
        // which connects to it whatever this flag says (librarySeedsQuietOnTheLan). Also a seed added before 6.01,
        // whose resume data has no such flag
        // [iss-47] round 3: nor by libtorrent on the DHT: it announced every torrent once in 15 minutes, 1,200 library
        // seeds one every 0.75 s, and its own packets spent the DHT's send budget, so the queries of other nodes went
        // without an answer (measured: none of 617 in a minute, tst_bt_dht) and the user's own torrents waited behind
        // them. They take turns at a bounded rate instead (libDhtTick)
        if (librarySeed(*t)) {
            t->h.set_flags(lt::torrent_flags::disable_lsd | lt::torrent_flags::disable_dht);
            libDhtJoin(*t);
        }
        t->st = t->h.status(kStatusFlags);
        t->haveStatus = true;
        if (t->rec.priority > 0)
            t->h.queue_position_top();
        else if (t->rec.priority < 0)
            t->h.queue_position_bottom();
        const TorrentSnapshot snap = makeSnapshot(*t);
        post([sink = m_sink, snap, seeded = t->rec.seededPath] { sink->wTorrentAdded(snap, seeded); });
        if (const QString told = m_namesText.take(t->id); !told.isEmpty())   // [iss-12] its files got free names: the engine follows
            post([sink = m_sink, id = t->id, told, snap] { sink->wRenamed(id, true, told, snap); });
        if (t->st.has_metadata)
            onMetadata(*t);
        {
            auto ops = std::move(t->pendingOps);
            t->pendingOps.clear();
            const QString tid = t->id;
            for (auto &op : ops)
                op();
            t = find(tid);
            if (!t)
                break;
        }
        if (m_trackersAsked.remove(t->id))   // [rare-604]
            requestTrackers(t->id);
        for (const lt::tcp::endpoint &ep : t->pendingPeers)
            t->h.connect_peer(ep);
        t->pendingPeers.clear();
        if (!isChecking(t->st.state))
            flushHeld(*t);
        if (!librarySeed(*t))
            requestResume(*t);
        break;
    }
    case lt::metadata_received_alert::alert_type: {
        auto *ma = static_cast<lt::metadata_received_alert *>(a);
        if (Torrent *t = find(ma->handle)) {
            t->st = t->h.status(kStatusFlags);
            onMetadata(*t);
            requestResume(*t);
        }
        break;
    }
    case lt::state_update_alert::alert_type: {
        auto *su = static_cast<lt::state_update_alert *>(a);
        QList<TorrentSnapshot> snaps;
        QList<TransferInfo> upChanged;
        QSet<QString> refreshed, seenUp;
        const qint64 now = m_clock.elapsed();
        for (const lt::torrent_status &s : su->status) {
            Torrent *t = find(s.handle);
            if (!t || t->removing)
                continue;
            const bool wasChecking = t->haveStatus && isChecking(t->st.state);
            const bool wasLtFinished = t->haveStatus && t->st.is_finished;
            if (t->haveStatus && s.all_time_upload > t->st.all_time_upload) {   // [iss-47] it sent file data
                t->rec.trace.lastUploadMs = QDateTime::currentMSecsSinceEpoch();
                noteTrace(*t);
            }
            t->st = s;
            if (wasLtFinished && !s.is_finished && !isChecking(s.state) && !(s.flags & lt::torrent_flags::paused))
                wakeTorrent(*t);   // left "finished" (priorities changed): see wakeTorrent()
            t->haveStatus = true;
            if (s.has_metadata && !t->metadataReported)
                onMetadata(*t);
            if (wasChecking && !isChecking(s.state))
                flushHeld(*t);
            refreshPeers(*t, now, upChanged, seenUp);
            refreshQueue(*t);   // [ui-i]
            refreshed.insert(t->id);
            checkFinished(*t);
            snaps.append(makeSnapshot(*t));
        }
        sweepUploads(now, refreshed, seenUp, upChanged);
        if (!snaps.isEmpty())
            post([sink = m_sink, snaps] { sink->wSnapshots(snaps); });
        postDiag();   // [diag-1]
        break;
    }
    case lt::state_changed_alert::alert_type: {   // [iss-5] a check starts (also the one libtorrent does by itself)
        auto *sa = static_cast<lt::state_changed_alert *>(a);
        if (Torrent *t = find(sa->handle)) {
            if (isChecking(sa->state)) {
                if (!isChecking(sa->prev_state) && !t->checkRunning && !t->inCheck) {
                    t->syncedInCheck.clear();   // [eng-1] a check of its own starts
                    t->inCheck = true;
                }
                t->checkRunning = true;
            }
            else if (isChecking(sa->prev_state))   // out of a check (also one that did not end with torrent_checked)
                t->checkRunning = false;
            // [iss-12] out of the finished state it was in while its names were decided: see namesApplied
            if (t->recountAfterNames && sa->state == lt::torrent_status::downloading) {
                t->recountAfterNames = false;
                recountPeers();
            }
        }
        break;
    }
    case lt::piece_finished_alert::alert_type: {
        auto *pa = static_cast<lt::piece_finished_alert *>(a);
        if (Torrent *t = find(pa->handle)) {
            const int p = static_cast<int>(pa->piece_index);
            if (std::size_t(p) < t->replayed.size() && t->replayed[std::size_t(p)]) {
                t->replayed[std::size_t(p)] = false;
                break;
            }
            if (durable::powerCutTest())   // [safe-1] test seam
                if (const auto ti = t->h.torrent_file())
                    notePieceWritten(*ti, t->rec.names, t->haveStatus && !t->st.save_path.empty() ? t->st.save_path : t->rec.savePath.toStdString(),
                                     pa->piece_index);
            if (t->checkRunning) {
                // [iss-5] a check (recheck, or the one without resume data) posts piece_finished for every piece it
                // finds: read from the files, so already on disk. Taken for a downloaded piece waiting to be
                // written, it was left out of the piece map until a flush came back, while the check was already
                // reported done: Verify File called those intact pieces damaged (several checks at once: the disk
                // is busy, the flush late)
                notePieces(*t).pieceDone << p;
            } else {
                t->unsynced.insert(p);   // [lt-1]
                t->unwritten.insert(p);  // [lt-1] checkWritten() tells of it
                if (!m_writtenTimer->isActive())
                    m_writtenTimer->start(10);
            }
            t->injected.erase(p);
            if (int(t->st.pieces.size()) > p)
                t->st.pieces.set_bit(pa->piece_index);
            if (t->reserved.erase(p)) {
                // verified reserved piece: give it its normal priority back so it counts as wanted
                t->h.prioritize_pieces(std::vector<std::pair<lt::piece_index_t, lt::download_priority_t>>{
                    {pa->piece_index, naturalPiecePriority(*t, p)}});
                if (t->reserved.empty())
                    applyStreamPeers();   // [rare-604]
            }
            t->resumeDirty = true;
        }
        break;
    }
    case lt::read_piece_alert::alert_type: {   // [str-1] a verified piece, to compare with the files
        auto *ra = static_cast<lt::read_piece_alert *>(a);
        Torrent *t = find(ra->handle);
        if (!t)
            break;
        const int p = static_cast<int>(ra->piece);
        if (t->drop.step == Torrent::Drop::Reading && t->drop.edges.count(p)) {   // [after-files] a shared piece of a file that goes
            if (ra->error || ra->size != t->ti->piece_size(ra->piece)) {
                qCWarning(lcBt).noquote() << "torrent" << t->id.left(8) << "piece" << p << "could not be read: its unwanted files stay"
                                          << QString::fromStdString(ra->error.message());
                t->drop = {};
            } else {
                t->drop.edges[p].assign(ra->buffer.get(), ra->buffer.get() + ra->size);
                if (t->ti->v1()) {   // [after2] the bytes are what the torrent verified, or they prove nothing
                    lt::hasher h(ra->buffer.get(), ra->size);
                    if (h.final() == t->ti->hash_for_piece(ra->piece)) t->drop.verified.insert(p);
                }
                bool all = true;
                for (const auto &e : t->drop.edges)
                    all = all && !e.second.empty();
                if (all) {
                    t->drop.step = Torrent::Drop::Flushing;
                    askFlush(*t);   // [flush-1]
                    t->drop.flushAt = t->flushesAsked;
                }
            }
        }
        auto it = t->onDiskAsk.find(p);
        if (it == t->onDiskAsk.end())
            break;
        if (!ra->error && it->second.tries >= onDiskTestMisses() && pieceIsInFiles(*t, p, ra->buffer.get(), ra->size)) {
            if (it->second.tries > 0 && (++t->onDiskLate == 1 || t->onDiskLate % 200 == 0))
                qCInfo(lcBt).noquote() << QStringLiteral("torrent %1 piece %2 was verified before its file held it (%3 more looks); "
                                                         "%4 such pieces so far").arg(t->id.left(8), QString::number(p), QString::number(it->second.tries), QString::number(t->onDiskLate));
            t->onDiskAsk.erase(it);
            notePieces(*t).pieceOnDisk << p;
            break;
        }
        if (++it->second.tries > kOnDiskTries) {
            qCWarning(lcBt).noquote() << "torrent" << t->id.left(8) << "piece" << p << "is verified but its file does not hold it"
                                      << (ra->error ? QString::fromStdString(ra->error.message()) : QString());
            t->onDiskAsk.erase(it);
            break;
        }
        const QString id = t->id;
        QTimer::singleShot(onDiskRetryMs(it->second.tries), this, [this, id, p] { readForOnDisk(id, p); });
        break;
    }
    case lt::hash_failed_alert::alert_type: {
        auto *ha = static_cast<lt::hash_failed_alert *>(a);
        if (Torrent *t = find(ha->handle)) {
            const int p = static_cast<int>(ha->piece_index);
            auto it = t->injected.find(p);
            if (it != t->injected.end() && it->second.retries < 2) {
                // our data was pre-verified: a peer's bad block was mixed in. libtorrent resets the
                // piece asynchronously (disk clear): re-inject a little later.
                ++it->second.retries;
                const QString id = t->id;
                QTimer::singleShot(400, this, [this, id, p] {
                    Torrent *tt = find(id);
                    if (!tt || !tt->inSession)
                        return;
                    auto i2 = tt->injected.find(p);
                    if (i2 == tt->injected.end())
                        return;
                    tt->h.add_piece(lt::piece_index_t(p), std::vector<char>(i2->second.data.constBegin(), i2->second.data.constEnd()));
                });
            } else {
                if (it != t->injected.end())
                    t->injected.erase(it);
                notePieces(*t).pieceFail << p;
            }
        }
        break;
    }
    case lt::torrent_finished_alert::alert_type: {
        auto *fa = static_cast<lt::torrent_finished_alert *>(a);
        if (Torrent *t = find(fa->handle)) {
            t->st = t->h.status(kStatusFlags);
            t->haveStatus = true;
            checkFinished(*t);
            requestResume(*t);
        }
        break;
    }
    case lt::torrent_checked_alert::alert_type: {
        auto *ca = static_cast<lt::torrent_checked_alert *>(a);
        if (Torrent *t = find(ca->handle)) {
            const bool asked = t->checksDone < t->checksAsked;   // a recheck(), not the check at the add
            // [lt-1] the check found pieces no alert told of. [eng-1] Not the check at the add of resume data
            // libtorrent accepted: it claims only pieces that were synced (resumeTrusted)
            if (asked || !t->resumeTrusted)
                t->syncAll = true;
            t->resumeTrusted = false;   // a later check is a recheck
            t->inCheck = false;         // [eng-1] the next save with syncAll ends the files' once-per-check list
            t->checkRunning = false;   // [iss-5]
            if (asked) ++t->checksDone;   // [ver-1] a recheck() ended (not the check when it was added)
            if (t->recheckOfFinished) {
                t->recheckOfFinished = false;
                // the libtorrent quirk of wakeTorrent(): a finished torrent that lost pieces in the
                // check would never connect to the seeds it knows again
                if (!t->h.status({}).is_finished) wakeTorrent(*t);
            }
            if (t->drop.step == Torrent::Drop::Checking) {   // [after-files] the shared pieces written again
                const lt::torrent_status now = t->h.status(lt::torrent_handle::query_pieces);
                int put = 0, wrong = 0;
                for (auto &e : t->drop.edges) {
                    const lt::piece_index_t pi(e.first);
                    if (!t->drop.readd.count(e.first) || e.second.empty() || (e.first < int(now.pieces.size()) && now.pieces[pi]))
                        continue;
                    if (t->ti->v1() && !t->drop.verified.count(e.first)) {   // [after2] not the torrent's data: fetched again
                        ++wrong;
                        continue;
                    }
                    t->h.add_piece(pi, std::move(e.second));
                    ++put;
                }
                qCInfo(lcBt).noquote() << "torrent" << t->id.left(8) << "checked after its unwanted files went:" << put
                                       << "shared pieces written again," << wrong << "read with other data (fetched again)";
                t->drop = {};
            }
            if (t->pauseAfterCheck) {
                t->pauseAfterCheck = false;
                t->h.unset_flags(lt::torrent_flags::auto_managed);
                t->h.pause();
                t->resumeDirty = true;
            }
            t->st = t->h.status(kStatusFlags);
            // [lt-1] a library file that changed since it was hashed: the torrent is not a seed any more and
            // would be completed from other people, over the user's file. It goes, the library seeds the
            // file as it is now
            if (librarySeed(*t) && !t->removing && !t->st.is_seeding && !t->st.is_finished && !isChecking(t->st.state)) {
                qCInfo(lcBt) << "not seeding" << userText(t->rec.seededPath) << "any more: the file changed";
                removeTorrent(t->id, false);
                break;
            }
            // [dl-1] the check re-derives piece priorities from the file priorities: band pieces again
            if (t->firstLast) {
                applyFirstLast(*t);
                applyReservations(*t);
            }
            flushHeld(*t);
        }
        break;
    }
    case lt::torrent_paused_alert::alert_type:
    case lt::torrent_resumed_alert::alert_type: {
        auto *ta = static_cast<lt::torrent_alert *>(a);
        if (Torrent *t = find(ta->handle)) {
            if (t->resumeDirty)
                requestResume(*t);
            // [iss-12] paused for a rename: its files are let go now, they move
            if (a->type() == lt::torrent_paused_alert::alert_type && t->renaming && t->renaming->waitingPause) {
                t->renaming->waitingPause = false;
                renameNext(*t);
            }
        }
        break;
    }
    case lt::save_resume_data_alert::alert_type: {
        auto *ra = static_cast<lt::save_resume_data_alert *>(a);
        writeResume(ra->params);
        if (m_resumePending > 0)
            --m_resumePending;
        if (m_resumePending == 0)
            m_quitSaving = false;
        break;
    }
    case lt::save_resume_data_failed_alert::alert_type: {
        auto *ra = static_cast<lt::save_resume_data_failed_alert *>(a);
        if (m_resumePending > 0)
            --m_resumePending;
        if (m_resumePending == 0)
            m_quitSaving = false;
        if (ra->error != lt::errors::resume_data_not_modified)
            qCInfo(lcBt) << "save_resume_data failed:" << qs(ra->error.message());
        break;
    }
    case lt::torrent_removed_alert::alert_type: {
        auto *ra = static_cast<lt::torrent_removed_alert *>(a);
        const QString id = hexId(ra->info_hashes);
        m_byHandle.erase(ra->handle);
        auto it = m_t.find(id);
        if (it != m_t.end() && it->second.removing) {
            // [iss-12] the empty folder of a names step it was in; a move of that step still queued in libtorrent may make
            // it again a moment later: looked at once more then (only an empty folder goes)
            if (const QString stage = it->second.stage; !stage.isEmpty() && it->second.naming > 0)
                QTimer::singleShot(3000, this, [stage] { QDir().rmdir(stage); });
            removeStage(it->second);
            m_t.erase(it);
            post([sink = m_sink, id] { sink->wTorrentRemoved(id); });
        }
        break;
    }
    case lt::torrent_delete_failed_alert::alert_type: {
        auto *da = static_cast<lt::torrent_delete_failed_alert *>(a);
        if (da->error)   // libtorrent also posts this (with no error) for torrents without metadata
            qCWarning(lcBt) << "deleting files failed:" << qs(da->error.message());
        break;
    }
    case lt::torrent_error_alert::alert_type: {
        auto *ea = static_cast<lt::torrent_error_alert *>(a);
        if (Torrent *t = find(ea->handle)) {
            const QString msg = qs(ea->error.message()) + (ea->filename() && *ea->filename() ? QStringLiteral(" (%1)").arg(QString::fromUtf8(ea->filename())) : QString());
            post([sink = m_sink, id = t->id, msg] { sink->wTorrentError(id, msg); });
            t->resumeDirty = true;
        }
        break;
    }
    case lt::cache_flushed_alert::alert_type: {   // [safe-1]
        if (Torrent *t = find(static_cast<lt::cache_flushed_alert *>(a)->handle)) {
            onFlushed(*t);   // [lt-1]
            // [after-files] [flush-1] the files are deleted only after the drop's own flush, not an earlier one
            if (t->drop.step == Torrent::Drop::Flushing && t->ti && t->flushesDone >= t->drop.flushAt)
                dropReleased(*t);
            if (std::exchange(t->saveAfterFlush, false)) {
                if (m_resumePending > 0)
                    --m_resumePending;
                requestResume(*t);
                if (m_resumePending == 0)
                    m_quitSaving = false;
            }
            if (t->engineFlushAt > 0 && t->flushesDone >= t->engineFlushAt) {   // [flush-1] the answer to the engine's ask
                t->engineFlushAt = 0;
                post([sink = m_sink, id = t->id] { sink->wFlushed(id); });
            }
        }
        break;
    }
    case lt::storage_moved_alert::alert_type: {   // [engine-3]
        auto *ma = static_cast<lt::storage_moved_alert *>(a);
        if (Torrent *t = find(ma->handle); t && t->naming > 0) {   // [iss-12] a step of decideNames()
            if (!t->removing)
                namingStep(*t, true, QString());
        } else if (t) {
            const QString path = QString::fromUtf8(ma->storage_path());
            t->rec.savePath = path;
            t->syncAll = true;   // [lt-1] maybe a copy on another disk
            t->syncedInCheck.clear();
            persistRecord(*t);
            t->resumeDirty = true;
            requestResume(*t);
            post([sink = m_sink, id = t->id, path] { sink->wStorageMoved(id, path, true, QString()); });
        }
        break;
    }
    case lt::storage_moved_failed_alert::alert_type: {
        auto *ma = static_cast<lt::storage_moved_failed_alert *>(a);
        if (Torrent *t = find(ma->handle); t && t->naming > 0) {   // [iss-12] a step of decideNames()
            if (!t->removing)
                namingStep(*t, false, ma->error ? qs(ma->error.message()) : MX_TR("the folder is taken"));
        } else if (t) {
            // fail_if_exist reports a collision with an empty error code ("Success")
            QString msg = !ma->error ? MX_TR("a file of that name already exists at the target") : qs(ma->error.message());
            if (ma->file_path() && *ma->file_path()) msg += QStringLiteral(" (%1)").arg(QString::fromUtf8(ma->file_path()));
            post([sink = m_sink, id = t->id, msg] { sink->wStorageMoved(id, QString(), false, msg); });
        }
        break;
    }
    case lt::file_renamed_alert::alert_type: {   // [iss-12]
        auto *ra = static_cast<lt::file_renamed_alert *>(a);
        onFileRenamed(ra->handle, static_cast<int>(ra->index), QString::fromUtf8(ra->new_name()), nullptr);
        break;
    }
    case lt::file_rename_failed_alert::alert_type: {   // [iss-12]
        auto *ra = static_cast<lt::file_rename_failed_alert *>(a);
        const lt::error_code ec = ra->error;
        onFileRenamed(ra->handle, static_cast<int>(ra->index), QString(), &ec);
        break;
    }
    case lt::file_error_alert::alert_type: {
        auto *ea = static_cast<lt::file_error_alert *>(a);
        if (Torrent *t = find(ea->handle)) {
            const QString msg = QStringLiteral("%1: %2").arg(QString::fromUtf8(ea->filename()), qs(ea->error.message()));
            post([sink = m_sink, id = t->id, msg] { sink->wTorrentError(id, msg); });
        }
        break;
    }
    case lt::performance_alert::alert_type:
        qCDebug(lcBt).noquote() << userText(qs(a->message()));
        break;
    case lt::fastresume_rejected_alert::alert_type: {
        qCInfo(lcBt).noquote() << userText(qs(a->message()));
        // [eng-1] libtorrent checks every piece itself now: what it finds may not be synced
        if (Torrent *t = find(static_cast<lt::torrent_alert *>(a)->handle)) {
            t->resumeTrusted = false;
            t->syncAll = true;
            t->syncedInCheck.clear();
        }
        break;
    }
    case lt::metadata_failed_alert::alert_type:
    case lt::dht_bootstrap_alert::alert_type:
        qCInfo(lcBt).noquote() << userText(qs(a->message()));
        break;
    case lt::listen_succeeded_alert::alert_type: {
        auto *la = static_cast<lt::listen_succeeded_alert *>(a);
        if (la->socket_type == lt::socket_type_t::tcp || la->socket_type == lt::socket_type_t::tcp_ssl) {
            m_listen.insert(QStringLiteral("%1:%2").arg(qs(la->address.to_string())).arg(la->port));
            m_listenPort = la->port;
        }
        // [iss-10] libtorrent's sentence names our address: the same words, the address marked
        qCInfo(lcBt).noquote() << "successfully listening on" << QString::fromLatin1(lt::socket_type_name(la->socket_type))
                               << userText(QStringLiteral("%1:%2").arg(qs(la->address.to_string())).arg(la->port));
        updateStatus();
        break;
    }
    case lt::listen_failed_alert::alert_type: {
        auto *lf = static_cast<lt::listen_failed_alert *>(a);
        m_listenFailed = true;   // [lt-1]
        m_listenError = qs(lf->error.message());
        m_listenErrorPort = lf->port;
        const QString msg = QStringLiteral("listening on %1 (%2 %3) failed: [%4] %5")
                                .arg(userText(QString::fromUtf8(lf->listen_interface())), QString::fromLatin1(lt::socket_type_name(lf->socket_type)),
                                     userText(QStringLiteral("%1:%2").arg(qs(lf->address.to_string())).arg(lf->port)),
                                     QString::fromLatin1(lt::operation_name(lf->op)), m_listenError);
        qCWarning(lcBt).noquote() << msg;
        post([sink = m_sink, msg] { sink->wLog(QStringLiteral("BitTorrent: ") + msg); });
        break;
    }
    case lt::external_ip_alert::alert_type: {
        auto *ea = static_cast<lt::external_ip_alert *>(a);
        m_externalIp = qs(ea->external_address.to_string());
        break;
    }
    case lt::portmap_alert::alert_type:
    case lt::portmap_error_alert::alert_type: {
        // [iss-10] libtorrent's sentence names our local address: the same facts, the address marked
        QString msg;
        if (auto *pm = lt::alert_cast<lt::portmap_alert>(a)) {
            msg = QStringLiteral("successfully mapped port using %1 on %2: external port %3/%4")
                      .arg(pm->map_transport == lt::portmap_transport::natpmp ? QStringLiteral("NAT-PMP") : QStringLiteral("UPnP"),
                           userText(qs(pm->local_address.to_string())),
                           pm->map_protocol == lt::portmap_protocol::udp ? QStringLiteral("UDP") : QStringLiteral("TCP"))
                      .arg(pm->external_port);
        } else if (auto *pe = lt::alert_cast<lt::portmap_error_alert>(a)) {
            msg = QStringLiteral("could not map port using %1 on %2: %3")
                      .arg(pe->map_transport == lt::portmap_transport::natpmp ? QStringLiteral("NAT-PMP") : QStringLiteral("UPnP"),
                           userText(qs(pe->local_address.to_string())), qs(pe->error.message()));
        }
        diagAlert(a);
        qCInfo(lcBt).noquote() << msg;
        post([sink = m_sink, msg] { sink->wLog(QStringLiteral("BitTorrent: ") + msg); });
        break;
    }
    case lt::tracker_error_alert::alert_type:
    case lt::tracker_warning_alert::alert_type:
    case lt::scrape_failed_alert::alert_type: {
        // [iss-10] the torrent's id, the tracker's link and what the tracker said marked, libtorrent's error words not
        auto *ta = static_cast<lt::tracker_alert *>(a);
        QString what;
        if (auto *e = lt::alert_cast<lt::tracker_error_alert>(a))
            what = QStringLiteral("tracker error (%1 in a row): %2%3").arg(QString::number(e->times_in_row), qs(e->error.message()),
                       std::strlen(e->failure_reason()) ? QStringLiteral(", the tracker says ") + userText(QString::fromUtf8(e->failure_reason())) : QString());
        else if (auto *w = lt::alert_cast<lt::tracker_warning_alert>(a))
            what = QStringLiteral("tracker warning: ") + userText(QString::fromUtf8(w->warning_message()));
        else if (auto *f = lt::alert_cast<lt::scrape_failed_alert>(a))
            what = QStringLiteral("scrape failed: %1 %2").arg(qs(f->error.message()), userText(QString::fromUtf8(f->error_message())));
        const Torrent *t = find(ta->handle);
        qCDebug(lcBt).noquote() << "torrent" << (t ? t->id.left(8) : QStringLiteral("?")) << userText(QString::fromUtf8(ta->tracker_url())) << what;
        diagAlert(a);
        break;
    }
    case lt::tracker_reply_alert::alert_type: {
        // [iss-47] one line per torrent and answer: its id, the tracker marked, the peers it named
        auto *ta = static_cast<lt::tracker_reply_alert *>(a);
        const Torrent *t = find(ta->handle);
        qCDebug(lcBt).noquote() << "torrent" << (t ? t->id.left(8) : QStringLiteral("?")) << userText(QString::fromUtf8(ta->tracker_url()))
                                << "tracker answered:" << ta->num_peers << "peers";
        diagAlert(a);
        break;
    }
    case lt::peer_connect_alert::alert_type:        // [diag-1]
    case lt::peer_disconnected_alert::alert_type:
    case lt::peer_error_alert::alert_type:
    case lt::incoming_connection_alert::alert_type:
    case lt::dht_reply_alert::alert_type:
        diagAlert(a);
        break;
    case lt::session_stats_alert::alert_type: {
        auto *sa = static_cast<lt::session_stats_alert *>(a);
        const auto c = sa->counters();
        const qint64 now = m_clock.elapsed();
        if (m_idxDhtNodes >= 0)
            m_dhtNodes = int(c[m_idxDhtNodes]);
        if (m_idxIncoming >= 0 && c[m_idxIncoming] > 0)
            m_incoming = true;
        if (m_idxDhtMsgIn >= 0)
            m_dhtMsgIn = qint64(c[m_idxDhtMsgIn]);
        if (m_idxDhtDropped >= 0)   // [iss-47] round 3
            m_dhtDropped = qint64(c[m_idxDhtDropped]);
        if (m_idxDhtIn >= 0) m_dhtBytesIn = qint64(c[m_idxDhtIn]);
        if (m_idxDhtOut >= 0) m_dhtBytesOut = qint64(c[m_idxDhtOut]);
        const qint64 recv = m_idxRecv >= 0 ? c[m_idxRecv] : 0;
        const qint64 sent = m_idxSent >= 0 ? c[m_idxSent] : 0;
        const qint64 recvP = m_idxRecvPayload >= 0 ? c[m_idxRecvPayload] : 0;
        const qint64 sentP = m_idxSentPayload >= 0 ? c[m_idxSentPayload] : 0;
        // [bw-2] stats come every 100 ms; the rates of the status line stay one-second figures
        const bool statusDue = m_lastRecv < 0 || now - m_lastStatsMs >= 900;
        if (statusDue && m_lastRecv >= 0 && now > m_lastStatsMs) {
            const qint64 dr = qMax<qint64>(0, recv - m_lastRecv), ds = qMax<qint64>(0, sent - m_lastSent);
            const double dt = (now - m_lastStatsMs) / 1000.0;
            m_rateDown = int(dr / dt);
            m_rateUp = int(ds / dt);
        }
        // [glue-3] the Bandwidth graph gets everything libtorrent moved (peers incl. protocol, DHT,
        // trackers) with the payload part, since the last stats alert
        auto metric = [&c](int idx) -> qint64 { return idx >= 0 ? qint64(c[idx]) : 0; };
        const qint64 otherRecv = metric(m_idxDhtIn) + metric(m_idxTrackerIn);
        const qint64 otherSent = metric(m_idxDhtOut) + metric(m_idxTrackerOut);
        const qint64 wireRecv = recv + otherRecv;
        const qint64 wireSent = sent + otherSent;
        if (m_lastWireRecv >= 0) {
            const qint64 wr = qMax<qint64>(0, wireRecv - m_lastWireRecv), ws = qMax<qint64>(0, wireSent - m_lastWireSent);
            const qint64 pr = qMax<qint64>(0, recvP - m_lastRecvPayload), ps = qMax<qint64>(0, sentP - m_lastSentPayload);
            // [bw-2] DHT and trackers find peers: counted for the graph, never charged to the limits
            const qint64 xr = qBound<qint64>(0, otherRecv - m_lastOtherRecv, wr), xs = qBound<qint64>(0, otherSent - m_lastOtherSent, ws);
            if (wr || ws)
                post([sink = m_sink, wr, ws, pr, ps, xr, xs] {
                    sink->wAccount(wr - xr, ws - xs, pr, ps);
                    sink->wAccountDiscovery(xr, xs);
                });
        }
        m_lastOtherRecv = otherRecv;
        m_lastOtherSent = otherSent;
        if (m_idxDownPeers >= 0 && m_idxUpPeers >= 0)   // [bw-2]
            updatePacingPeers(int(metric(m_idxDownPeers)), int(metric(m_idxUpPeers)), recv);
        {   // [bw-2] held back by the limit: the shared budget gives libtorrent an equal share
            const qint64 qd = metric(m_idxLimDownBytes), qu = metric(m_idxLimUpBytes);
            if (qd > 0 || qu > 0)
                post([sink = m_sink, qd, qu] { sink->wWaiting(qd, qu); });
        }
        m_lastWireRecv = wireRecv;
        m_lastWireSent = wireSent;
        m_lastRecvPayload = recvP;
        m_lastSentPayload = sentP;
        if (statusDue) {
            m_lastRecv = recv;
            m_lastSent = sent;
            m_lastStatsMs = now;
            updateStatus();
        }
        break;
    }
    default:
        break;
    }
}

// ------------------------------------------------------------------------------------------------ periodic
void Worker::tick()
{
    if (!m_ses)
        return;
    m_ses->post_torrent_updates(kStatusFlags);   // [bw-2] session stats: m_statsTimer
    tellTraces();   // [iss-47]
    const qint64 now = m_clock.elapsed();
    checkListening(now);   // [lt-1]
    // [iss-9] an add alert of the library batch that never came (the alert queue was full): go on
    if (!m_libInFlight.isEmpty() && now - m_libBatchMs > 10000) {
        qCWarning(lcBt) << m_libInFlight.size() << "library seeds were not confirmed by libtorrent in 10 s, going on";
        m_libInFlight.clear();
        libraryBatchLanded();
    }
    libDhtTick(now);     // [iss-47] round 3
    applyDhtBudget();
    QStringList toRemove;
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (!t.inSession || t.removing)
            continue;
        // [net-3] libtorrent refreshes the status of a torrent only when it changes: an idle seed's seeding
        // time would never reach bt/seedTimeLimitMin. Look at it every 10 s while such a limit is set
        if (m_cfg.seedTimeLimitMin > 0 && t.haveStatus && t.st.is_seeding && !(t.st.flags & lt::torrent_flags::paused)
            && now - t.lastSeedLookMs > 10000) {
            t.lastSeedLookMs = now;
            t.st = t.h.status(kStatusFlags);
        }
        findPeersNow(t, now);   // [lt-1]
        if (t.waitingWish && (!wishInFlight(t) || QDateTime::currentMSecsSinceEpoch() - t.waitingSinceMs > 10000)) {   // [iss-47] round 3
            t.waitingWish = false;
            applyWanted(t, t.waitingWanted);
            requestResume(t);
        }
        enforceSeedLimits(t);
        checkSharing(t);   // [net-3] a torrent restored or finished since the last shared list
        if (t.rec.seedLimitReached && m_cfg.seedLimitAction == QLatin1String("remove") && t.haveStatus
            && t.st.is_seeding && t.rec.seededPath.isEmpty())
            toRemove << t.id;
        // resume data for torrents that changed (piece progress) at most every 30 s via periodicSave;
        // structural changes (pause/priorities/trackers) are saved within ~1 s
        if (t.resumeDirty && now - t.lastResumeMs > 1000 && !(t.haveStatus && needSave(t.st) && now - t.lastResumeMs < 30000))
            requestResume(t);
    }
    for (const QString &id : toRemove) {
        qCInfo(lcBt) << "seed limit reached, removing" << id;
        removeTorrent(id, false);
    }
}

// [iss-47] round 3 ---------------------------------------------------------- library seeds on the DHT
// A shared file seeded as a torrent is announced on the DHT by this worker, one at a time, never more often than one
// every kLibDhtMinGapMs: 30 a minute. With few of them each comes every 15 minutes, as libtorrent does it; with more,
// one round takes longer (1,200: 40 minutes, 5,000: 2 hours 47 minutes, 20,000: 11 hours 7 minutes). Why 30: a DHT
// node keeps an announced peer for 30 to 45 minutes (libtorrent: 45), so 1,200 seeds, the size that was reported, stay
// findable all the time; and 30 announces a minute send at most 3.3 KB/s (an announce on the internet is 20 to 50
// get_peers queries of 104 bytes and 8 announce_peer of 161: 3.4 to 6.5 KB), well inside the DHT's budget, whose
// default (8,000 B/s) then stays free for answers (applyDhtBudget). A seed that does not run (paused, its file not
// shared or its folder away) lets its turn pass without using it. The user's own torrents are libtorrent's: they keep
// its schedule and are announced at once when they start (findPeersNow)
namespace {
constexpr qint64 kLibDhtMinGapMs = 2000;
constexpr qint64 kLibDhtRoundMs = 15 * 60 * 1000;
constexpr int kAnswersBps = 8000;          // what the DHT's budget keeps for answers: libtorrent's whole default
constexpr int kAnnounceBytes = 8000;       // one announce, at most (6.5 KB measured from the messages, rounded up)
constexpr int kUpkeepBps = 1000;           // the routing table's own refresh and pings
} // namespace

qint64 Worker::libDhtGapMs() const
{
    const qint64 n = qint64(m_libDht.size());
    return n > 0 ? qMax(kLibDhtMinGapMs, kLibDhtRoundMs / n) : 0;
}

void Worker::libDhtJoin(Torrent &t)
{
    if (m_libDhtIds.contains(t.id))   // also one removed and added again: its place is kept
        return;
    m_libDhtIds.insert(t.id);
    m_libDht.push_back(t.id);
    // its turn as counted now: after the ones before it
    const qint64 wait = qMax<qint64>(0, m_libDhtNextMs - m_clock.elapsed()) + libDhtGapMs() * qint64(m_libDht.size() - 1);
    t.rec.trace.libDueMs = QDateTime::currentMSecsSinceEpoch() + wait;
    t.traceTold = false;   // told, not saved: the turn is counted anew at every start
}

void Worker::libDhtTick(qint64 nowMs)
{
    if (!m_online || !m_cfg.dht || m_dhtNodes <= 0 || m_libDht.empty() || nowMs < m_libDhtNextMs)
        return;
    for (size_t tries = m_libDht.size(); tries > 0 && !m_libDht.empty(); --tries) {
        const QString id = m_libDht.front();
        m_libDht.pop_front();
        Torrent *t = find(id);
        if (!t || t->removing || !librarySeed(*t)) {   // gone: out of the turns
            m_libDhtIds.remove(id);
            continue;
        }
        m_libDht.push_back(id);
        const bool runs = t->inSession && t->haveStatus && t->st.is_seeding && !(t->st.flags & lt::torrent_flags::paused)
                          && !isChecking(t->st.state);
        if (!runs)
            continue;
        // as libtorrent announces a torrent (torrent::dht_announce): as a seed, with the port of announce_port, else
        // the one the packet comes from while incoming uTP is on, else the listen port (port 0: the node takes it)
        lt::dht::announce_flags_t flags = lt::dht::announce::seed;
        const int port = m_cfg.announcePort > 0 ? m_cfg.announcePort : 0;
        if (port == 0 && currentPack().get_bool(lt::settings_pack::enable_incoming_utp))
            flags |= lt::dht::announce::implied_port;
        t->st.info_hashes.for_each([&](const lt::sha1_hash &ih, lt::protocol_version) { m_ses->dht_announce(ih, port, flags); });
        const qint64 gap = libDhtGapMs();
        m_libDhtNextMs = nowMs + gap;
        const qint64 epoch = QDateTime::currentMSecsSinceEpoch();
        t->rec.trace.libAnnouncedMs = epoch;
        t->rec.trace.libDueMs = epoch + gap * qint64(m_libDht.size());
        noteTrace(*t);
        return;
    }
}

// libtorrent answers other nodes only while its DHT send budget is not spent, and its own queries take from it too:
// the budget is what is kept for answers plus what this session's announces may send
void Worker::applyDhtBudget()
{
    if (!m_ses || !m_online || !m_cfg.dht)
        return;
    int own = 0;
    for (const auto &kv : m_t)
        own += !kv.second.removing && !librarySeed(kv.second);
    const qint64 libPerMin = m_libDht.empty() ? 0 : 60000 / libDhtGapMs();
    const int budget = int(kAnswersBps + kUpkeepBps + libPerMin * kAnnounceBytes / 60 + qint64(own) * kAnnounceBytes * 1000 / kLibDhtRoundMs);
    if (m_dhtBudgetBps > 0 && qAbs(budget - m_dhtBudgetBps) < 500)
        return;
    lt::settings_pack p;
    p.set_int(lt::settings_pack::dht_upload_rate_limit, budget);
    m_ses->apply_settings(std::move(p));
    if (m_dhtBudgetBps < 0)
        qCInfo(lcBt) << "DHT send budget" << budget << "B/s:" << m_libDht.size() << "library seeds take turns," << own << "own torrents";
    m_dhtBudgetBps = budget;
}

// [lt-1] libtorrent looks for peers on the DHT one torrent after the other, 15 minutes for all of them: a
// new download (a magnet link has nothing else to find its metadata with) waited for its turn behind every
// seed, minutes with a thousand of them. A running download without peers asks at once, then after 1, 2,
// 4, 8 and every 15 minutes
void Worker::findPeersNow(Torrent &t, qint64 nowMs)
{
    if (!m_online || !m_cfg.dht || m_dhtNodes <= 0 || librarySeed(t) || !t.haveStatus)
        return;
    if ((t.st.flags & lt::torrent_flags::paused) || isChecking(t.st.state) || (t.ti && t.ti->priv())) {
        t.seedAnnounced = false;
        return;
    }
    // [iss-47] round 3: the user's own seed is announced as soon as it runs. libtorrent puts every torrent that starts
    // into one queue and takes one from it every 0.75 s with 1,200 torrents: a seed of the user waited behind every
    // library seed of the start (they are in that queue too, and only skipped when their turn comes)
    if (t.st.is_finished) {
        if (!t.seedAnnounced) {
            t.seedAnnounced = true;
            t.h.force_dht_announce();
        }
        return;
    }
    if (t.st.num_peers > 0) {
        t.dhtAsks = 0;
        t.nextDhtAskMs = qMax(t.nextDhtAskMs, nowMs + 60000);
        return;
    }
    if (nowMs < t.nextDhtAskMs)
        return;
    t.nextDhtAskMs = nowMs + qMin<qint64>(15, 1 << qMin(t.dhtAsks, 4)) * 60000;
    ++t.dhtAsks;
    t.h.force_dht_announce();
}

// [lt-1] the port cannot be used (another program, or reserved by the system): libtorrent gives up for
// good, and without a listen socket there is no DHT and no tracker announce. Another port then
void Worker::checkListening(qint64 nowMs)
{
    if (!m_online || nowMs - m_listenSinceMs < 3000 || currentPack().get_str(lt::settings_pack::listen_interfaces).empty())
        return;
    if (!m_listenFailed)
        return;
    m_listenFailed = false;   // set again when the other port fails too
    if (m_ses->is_listening())
        return;
    const int port = pickListenPort(m_cfg.bindAddresses, m_cfg.ipv6);
    m_listenSinceMs = nowMs;
    if (port <= 0) {
        m_listenFailed = true;
        m_listenSinceMs = nowMs + 27000;
        return;
    }
    const QString msg = QStringLiteral("cannot listen on port %1 (%2), using port %3 until the next start").arg(QString::number(m_port), m_listenError, QString::number(port));
    qCWarning(lcBt).noquote() << msg;
    post([sink = m_sink, msg] { sink->wLog(QStringLiteral("BitTorrent: ") + msg); });
    m_port = port;
    applySettingsNow();
}

// [iss-47] the seeding limits, counted from the last time the user let a torrent they had stopped seed again
bool Worker::seedLimitHolds(const Torrent &t, const lt::torrent_status &st) const
{
    if (m_cfg.seedRatioLimit > 0) {
        const qint64 base = qMax<qint64>(1, st.total_wanted);
        if (double(st.all_time_upload - t.rec.seedBaseUpload) / double(base) >= m_cfg.seedRatioLimit)
            return true;
    }
    return m_cfg.seedTimeLimitMin > 0
           && std::chrono::duration_cast<std::chrono::seconds>(st.seeding_duration).count() - t.rec.seedBaseSecs
                  >= qint64(m_cfg.seedTimeLimitMin) * 60;
}

// [iss-47] the limits were changed in Settings: a torrent the old limit stopped seeds again when the new one is not
// reached (a higher limit, or none); a lower one keeps it stopped
void Worker::releaseSeedLimits()
{
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (!t.inSession || t.removing || !t.rec.seedLimitReached)
            continue;
        if (seedLimitHolds(t, t.haveStatus ? t.st : t.h.status(kStatusFlags)))
            continue;
        t.rec.seedLimitReached = false;
        persistRecord(t);
        if (t.rec.notShared || t.rec.seedPaused || !m_cfg.seedCompleted) {
            qCInfo(lcBt) << "seed limit of" << t.id << "no longer reached, but it does not seed:"
                         << (t.rec.notShared ? "not shared" : t.rec.seedPaused ? "paused by the user" : "seeding is off");
        } else {
            qCInfo(lcBt) << "seed limit of" << t.id << "no longer reached: it seeds again";
            runAgain(t);
        }
        t.resumeDirty = true;
        refreshSoon(t.id);
    }
}

void Worker::enforceSeedLimits(Torrent &t)
{
    if (!t.haveStatus || t.rec.seedLimitReached || !t.rec.seededPath.isEmpty())
        return;
    if (!t.st.is_seeding || (t.st.flags & lt::torrent_flags::paused))
        return;
    if (!seedLimitHolds(t, t.st))
        return;
    t.rec.seedLimitReached = true;
    persistRecord(t);
    if (m_cfg.seedLimitAction != QLatin1String("remove")) {
        qCInfo(lcBt) << "seed limit reached, pausing" << t.id;
        t.h.unset_flags(lt::torrent_flags::auto_managed);
        t.h.pause();
        t.resumeDirty = true;
    }
}

// ------------------------------------------------------------------------------------------------ snapshots
// [engine-4] where the swarm's peers come from, for the Transfers tree: DHT, each tracker, PEX, LSD
// and the web seeds of the torrent (TorrentSnapshot::channels)
void Worker::refreshChannels(Torrent &t, qint64 nowMs, const std::vector<lt::peer_info> &peers)
{
    t.channels.clear();
    if (!t.inSession)
        return;
    int fromDht = 0, fromTracker = 0, fromPex = 0, fromLsd = 0, webConnected = 0;
    for (const lt::peer_info &pi : peers) {
        if (pi.source & lt::peer_info::dht) ++fromDht;
        if (pi.source & lt::peer_info::tracker) ++fromTracker;
        if (pi.source & lt::peer_info::pex) ++fromPex;
        if (pi.source & lt::peer_info::lsd) ++fromLsd;
        if (pi.connection_type == lt::peer_info::web_seed || pi.connection_type == lt::peer_info::http_seed) ++webConnected;
    }
    // [lang-1] review 2: a host name is the tracker's or the web seed's own, every other name a text of ours
    auto row = [](const QString &name, const QString &conn, const TypedText &status, Net net = Net::BitTorrent, bool host = false) {
        TransferSource r;
        r.net = net;
        r.user.net = net;
        r.user.name = name;
        r.ownName = !host;
        r.connection = conn;
        r.ownConnection = true;
        r.statusText = status;
        return r;
    };
    const bool paused = (t.st.flags & lt::torrent_flags::paused) != lt::torrent_flags_t{};
    if (m_cfg.dht) {
        TypedText st;
        if (!m_online || paused) st = MX_TT("Idle");
        else if (fromDht > 0) st = MX_TN("%n peer connected", "%n peers connected", fromDht);
        else if (m_dhtNodes > 0) st = MX_TT("Waiting for Network Reply... (%1)").arg(typedNoun(m_dhtNodes, MX_TR("node")));
        else st = MX_TT("Connecting to the DHT...");
        t.channels << row(QStringLiteral("DHT"), QStringLiteral("DHT"), st);
    }
    // tracker states change slowly; asking libtorrent for them is a round trip to its thread
    if (t.trackerRows.isEmpty() || nowMs - t.lastTrackersMs >= 5000) {
        t.lastTrackersMs = nowMs;
        t.trackerRows.clear();
        t.webSeeds.clear();
        if (t.ti && m_cfg.webSeeds)
            for (const std::string &w : t.h.url_seeds())
                t.webSeeds << qs(w);
        t.diag.trackers.clear();   // [diag-1]
        int n = 0;
        for (const lt::announce_entry &ae : t.h.trackers()) {
            if (++n > 12) break;
            const QString url = qs(ae.url);
            QString host = QUrl(url).host();
            if (host.isEmpty()) host = url.left(40);
            bool updating = false, working = false, contacted = false;
            int seeds = -1, leechers = -1, fails = 0;
            QString err;
            for (const lt::announce_endpoint &ep : ae.endpoints) {
                const lt::announce_infohash &ih = ep.info_hashes[lt::protocol_version::V1];
                fails = qMax(fails, int(ih.fails));
                updating = updating || ih.updating;
                if (ih.start_sent) contacted = true;
                if (ih.start_sent && ih.fails == 0) working = true;
                if (ih.last_error && err.isEmpty()) err = qs(ih.message.empty() ? ih.last_error.message() : ih.message);
                seeds = qMax(seeds, ih.scrape_complete);
                leechers = qMax(leechers, ih.scrape_incomplete);
            }
            TypedText st;
            if (working) {
                st = (seeds >= 0 || leechers >= 0) ? MX_TT("Working (%1, %2)").arg(typedNoun(qMax(0, seeds), MX_TR("seed"))).arg(typedNoun(qMax(0, leechers), MX_TR("peer")))
                                                   : MX_TT("Working");
            } else if (updating) {
                st = MX_TT("Waiting for Network Reply...");
            } else if (!err.isEmpty()) {
                st = MX_TT("Unavailable (%1)").user(err.left(60));   // the tracker's or libtorrent's words
            } else {
                st = contacted ? MX_TT("Not working") : MX_TT("Not contacted yet");
            }
            t.trackerRows << row(host, MX_TR("Tracker"), st, Net::BitTorrent, true);
            // [diag-1]
            TrackerDiag td = t.trk.value(url);
            td.host = host;
            td.url = url;
            td.contacted = contacted || td.contacted;
            td.working = working;
            td.updating = updating;
            td.fails = fails;
            td.seeds = seeds;
            td.leechers = leechers;
            if (td.error.isEmpty()) td.error = err.left(80);
            if (working) {   // one endpoint answered (an IPv6 one failing is no problem)
                td.dnsFailed = false;
                td.error.clear();
            }
            t.diag.trackers << td;
        }
    }
    t.channels << t.trackerRows;
    if (fromTracker > 0 && !t.trackerRows.isEmpty())
        t.channels.last().statusText = MX_TT("%1, %2 via trackers").arg(t.channels.last().statusText.toTyped()).arg(typedNoun(fromTracker, MX_TR("peer")));   // [lang-1] review 2
    if (fromPex > 0)
        t.channels << row(MX_TR("Peer exchange"), QStringLiteral("PEX"), MX_TN("%n peer connected", "%n peers connected", fromPex));
    if (fromLsd > 0)
        t.channels << row(MX_TR("Local peers"), QStringLiteral("LSD"), MX_TN("%n peer connected", "%n peers connected", fromLsd));
    if (t.ti && webConnected == 0 && m_cfg.webSeeds) {
        int n = 0;
        for (const QString &url : std::as_const(t.webSeeds)) {
            if (++n > 6) break;
            const QString host = QUrl(url).host().isEmpty() ? url.left(40) : QUrl(url).host();
            t.channels << row(host, MX_TR("Web seed"), paused ? MX_TT("Idle") : MX_TT("Not connected"), Net::Http, true);
        }
    }
}

void Worker::refreshPeers(Torrent &t, qint64 nowMs, QList<TransferInfo> &upChanged, QSet<QString> &seenUp)
{
    t.sources.clear();
    std::vector<lt::peer_info> peers;
    if (t.inSession && t.st.num_peers > 0)
        t.h.get_peer_info(peers);
    refreshChannels(t, nowMs, peers);
    {   // [diag-1] what the connected peers do for us
        TorrentDiag &dg = t.diag;
        dg.connectedNow = dg.seedsConnected = dg.chokingUs = dg.interesting = dg.slowPeers = 0;
        dg.fromPex = dg.fromLsd = 0;
        t.encPeers = t.plainPeers = t.utpPeers = 0;
        for (const lt::peer_info &pi : peers) {
            if (pi.flags & (lt::peer_info::connecting | lt::peer_info::handshake)) continue;
            if (pi.connection_type == lt::peer_info::standard_bittorrent) {   // [enc-1] web seeds are HTTP
                if (pi.flags & (lt::peer_info::rc4_encrypted | lt::peer_info::plaintext_encrypted)) ++t.encPeers;
                else ++t.plainPeers;
                if (pi.flags & lt::peer_info::utp_socket) ++t.utpPeers;
            }
            ++dg.connectedNow;
            if (pi.flags & lt::peer_info::seed) ++dg.seedsConnected;
            if (pi.flags & lt::peer_info::interesting) {
                ++dg.interesting;
                if (pi.flags & lt::peer_info::remote_choked) ++dg.chokingUs;
                else if (pi.down_speed < 2048) ++dg.slowPeers;
            }
            if (pi.source & lt::peer_info::pex) ++dg.fromPex;
            if (pi.source & lt::peer_info::lsd) ++dg.fromLsd;
        }
    }
    if (peers.empty())
        return;
    const QByteArray btih = QByteArray::fromHex(t.id.toLatin1());
    for (const lt::peer_info &pi : peers) {
        const bool overI2p = bool(pi.flags & lt::peer_info::i2p_socket);   // [i2p-1] no IP address: the hash of its I2P address
        const QString addr = overI2p ? QString::fromLatin1(QByteArray(pi.i2p_destination().data(), 8).toHex()) + QStringLiteral(".i2p:0")
                                     : endpointString(qs(pi.remote_endpoint().address().to_string()), pi.remote_endpoint().port());
        TransferSource src;
        src.net = Net::BitTorrent;
        src.user.net = Net::BitTorrent;
        src.user.id = addr;
        src.user.address = addr;
        src.client = qs(pi.client);
        src.user.name = src.client.isEmpty() ? addr : src.client;
        if (pi.connection_type == lt::peer_info::web_seed || pi.connection_type == lt::peer_info::http_seed) {
            src.net = Net::Http;   // [engine-4] a web seed is an HTTP server, listed as such
            src.user.net = Net::Http;
            src.user.name = MX_TR("Web seed %1").arg(outsideText(addr));
            src.ownName = true;   // [lang-1]
        }
        src.bytes = pi.total_download;
        src.rateBps = pi.down_speed;
        QString conn = overI2p ? QStringLiteral("I2P") : (pi.flags & lt::peer_info::utp_socket) ? QStringLiteral("uTP") : QStringLiteral("TCP");
        if (pi.flags & (lt::peer_info::rc4_encrypted | lt::peer_info::plaintext_encrypted))
            conn = MX_TR("%1 (encrypted)").arg(conn);   // [lang-1] review 2: one text
        src.connection = conn;
        src.ownConnection = true;
        // [core-5] the original WinMX wording of the Transfers window (UI_SPEC 8.7), not libtorrent states
        if (pi.flags & lt::peer_info::connecting)
            src.statusText = MX_TT("Connecting to Remote User");
        else if (pi.flags & lt::peer_info::handshake)
            src.statusText = MX_TT("Connected, Negotiating...");
        else if (pi.down_speed > 0)
            src.statusText = MX_TT("Transferring");
        else if ((pi.flags & lt::peer_info::interesting) && (pi.flags & lt::peer_info::remote_choked))
            src.statusText = MX_TT("Remotely Queued");
        else if (pi.flags & lt::peer_info::interesting)
            src.statusText = MX_TT("Waiting for Network Reply...");
        else if (pi.flags & lt::peer_info::seed)
            src.statusText = MX_TT("Connected (complete source)");
        else
            src.statusText = MX_TT("Connected, Negotiating...");
        t.sources.append(src);

        // uploads: one row per peer currently receiving data from us
        const QString uid = QStringLiteral("bt:%1:%2").arg(t.id, addr);
        auto it = m_up.find(uid);
        // [engine-4] payload only: protocol chatter (handshake, bitfield, keep-alives) is no upload row
        // [core-5] a reconnect of the same peer starts libtorrent's counter again; [iss-1] libtorrent starts it at
        // what it sent the peer before, in whole KiB (peer_list.cpp, prev_amount_upload): only a counter below
        // that is a new one
        const bool reset = it != m_up.end() && pi.total_upload < (it->second.lastTotal & ~qint64(1023));
        const bool active = pi.payload_up_speed > 0
                            || (it != m_up.end() && (reset ? pi.total_upload > 0 : pi.total_upload > it->second.lastTotal));
        if (it == m_up.end() && !active)
            continue;
        if (it == m_up.end()) {
            it = m_up.emplace(uid, UpRow{}).first;
            TransferInfo &ti = it->second.info;
            ti.id = m_upMem.newId(uid);   // [iss-1] never the id of an ended row the core may still show
            ti.isUpload = true;
            // the same connection goes on, or libtorrent continues the counter of the peer's last link (in KiB):
            // only what follows
            it->second.base = m_upMem.takeBase(uid, pi.total_upload);
            ti.added = QDateTime::currentDateTime();
            ti.networks = {Net::BitTorrent};
            ti.hashes.btih = btih;
        }
        UpRow &row = it->second;
        if (reset)
            row.base += row.lastTotal;
        row.peerSeed = bool(pi.flags & lt::peer_info::seed);
        row.peerProgressPpm = pi.progress_ppm;
        row.peerRateBps = pi.payload_up_speed;   // what we sent it: a lower bound of its download speed
        row.lastSeenMs = nowMs;
        seenUp.insert(uid);
        if (active)
            row.lastActiveMs = nowMs;
        // [iss-1] a peer that still wants pieces from us keeps its row while we send it nothing (our
        // choker gives the upload slots to other peers in turn, it asks the other seeds for a while):
        // it waits for its next turn, as the queued uploads of the other networks
        const bool wants = bool(pi.flags & lt::peer_info::remote_interested);
        const bool chokedByUs = bool(pi.flags & lt::peer_info::choked);
        if (wants)
            row.lastWantedMs = nowMs;
        TransferInfo &ti = row.info;
        ti.name = torrentName(t);   // [iss-12] renamed: the name on the disk
        ti.savePath = qs(t.st.save_path);
        ti.size = t.ti ? t.ti->total_size() : 0;
        ti.isBundle = t.ti && t.ti->num_files() > 1;
        const qint64 before = ti.done;
        const int beforeRate = ti.rateUpBps, beforeDown = ti.rateDownBps;
        const TransferState beforeState = ti.state;
        ti.done = row.base + pi.total_upload;   // [core-5] every byte sent to this peer, not 0 after a reconnect
        ti.rateUpBps = pi.payload_up_speed;
        ti.rateDownBps = pi.payload_down_speed;   // [iss-48] how fast this peer sends to us (its Down Speed in the uploads list)
        if (pi.payload_up_speed <= 0 && wants && chokedByUs) {
            ti.state = TransferState::Queued;
            ti.statusText = MX_TT("Queued");
        } else {
            ti.state = TransferState::Transferring;
            ti.statusText = pi.payload_up_speed > 0 ? MX_TT("Uploading") : MX_TT("Uploading (waiting)");
        }
        ti.peer = src.user;
        TransferSource us = src;
        us.bytes = ti.done;
        us.rateBps = pi.payload_up_speed;
        us.statusText = ti.statusText;
        ti.sources = {us};
        ti.sourcesTotal = ti.sourcesActive = 1;
        row.lastTotal = pi.total_upload;
        if (!row.announced || before != ti.done || beforeRate != ti.rateUpBps || beforeDown != ti.rateDownBps || beforeState != ti.state) {
            row.announced = true;
            upChanged.append(ti);
        }
    }
}

void Worker::sweepUploads(qint64 nowMs, const QSet<QString> &refreshed, const QSet<QString> &seenUp,
                          QList<TransferInfo> &upChanged)
{
    QStringList finished;
    for (auto it = m_up.begin(); it != m_up.end();) {
        const QString &uid = it->first;
        const QString tid = uid.section(QLatin1Char(':'), 1, 1);
        const bool gone = refreshed.contains(tid) && !seenUp.contains(uid);
        // [iss-1] idle: nothing sent for 15 s and the peer does not want anything more from us
        const bool idle = nowMs - qMax(it->second.lastActiveMs, it->second.lastWantedMs) > 15000;
        if (gone || idle) {
            // [core-5] a sensible end state with the real byte count: the peer got (or has) the
            // whole file: "Complete"; it left or stopped asking halfway: "Disconnected" /
            // "Stopped (Idle)". An upload that never sent a byte leaves no row (UploadTracker).
            TransferInfo fin = it->second.info;
            // a peer that finishes drops the link at once (two seeds have nothing to say), often
            // before our next look: it counts as finished when the rest of the torrent fitted, at
            // the speed it was downloading, into the time since we last saw it
            const UpRow &ur = it->second;
            const qint64 remaining = fin.size > 0 ? fin.size * qint64(1000000 - qBound(0, ur.peerProgressPpm, 1000000)) / 1000000 : -1;
            const bool finishedAndLeft = gone && remaining >= 0 && ur.peerRateBps > 0
                                         && remaining <= qint64(ur.peerRateBps) * qMax<qint64>(1000, nowMs - ur.lastSeenMs) / 1000 * 2;
            fin.rateUpBps = 0;
            fin.etaSec = -1;
            if (!fin.sources.isEmpty())
                fin.sources.first().rateBps = 0;
            if ((fin.size > 0 && fin.done >= fin.size) || it->second.peerSeed || finishedAndLeft) {
                fin.state = TransferState::Completed;
                fin.statusText = transferStateTyped(TransferState::Completed);
            } else {
                fin.state = TransferState::Cancelled;
                fin.statusText = gone ? MX_TT("Disconnected") : MX_TT("Stopped (Idle)");
            }
            if (!fin.sources.isEmpty())
                fin.sources.first().statusText = fin.statusText;
            upChanged.append(fin);
            finished << fin.id;
            // the peer may still be connected (it stopped wanting pieces), or come back (libtorrent keeps its
            // counter): the bytes of this row are not counted again by the next one
            m_upMem.ended(uid, it->second.lastTotal);
            it = m_up.erase(it);
        } else {
            ++it;
        }
    }
    if (!upChanged.isEmpty() || !finished.isEmpty())
        post([sink = m_sink, upChanged, finished] { sink->wUploads(upChanged, finished); });
    upChanged.clear();
}

// [ui-i] the pieces libtorrent is receiving right now: in its download queue with at least one block
// requested from a peer (or web seed) or being written; a partial piece nobody sends is not
void Worker::refreshQueue(Torrent &t)
{
    const bool running = t.inSession && t.ti && t.st.has_metadata && m_online && !(t.st.flags & lt::torrent_flags::paused)
                         && !t.st.is_seeding && !isChecking(t.st.state);
    if (!running) {
        t.downloading.clear();
        return;
    }
    const int n = t.ti->num_pieces();
    QBitArray bits(n);
    std::vector<lt::partial_piece_info> q;
    t.h.get_download_queue(q);
    for (const lt::partial_piece_info &pp : q) {
        const int p = int(static_cast<int>(pp.piece_index));
        if (p >= 0 && p < n && (pp.requested > 0 || pp.writing > 0))
            bits.setBit(p);
    }
    t.downloading = bits;
}

TorrentSnapshot Worker::makeSnapshot(Torrent &t, bool withFiles)
{
    TorrentSnapshot s;
    const lt::torrent_status &st = t.st;
    // [iss-12] paused only while a rename moves its files: shown as it was
    lt::torrent_flags_t flags = st.flags;
    if (t.renaming && t.renaming->heldPause) {
        flags &= ~lt::torrent_flags::paused;
        if (t.renaming->wasAuto)
            flags |= lt::torrent_flags::auto_managed;
    }
    // [i2p-1] running in the normal session (announced, peers may have seen its pieces): it can no longer
    // become "only"; noted on the disk at once
    if (!m_cfg.i2pOnly && t.rec.notRun && t.haveStatus && t.inSession && !(st.flags & lt::torrent_flags::paused)) {
        t.rec.notRun = false;
        persistRecord(t);
    }
    s.ranOpenly = !m_cfg.i2pOnly && !t.rec.notRun;
    s.id = t.id;
    s.added = t.rec.added;
    s.checksDone = t.checksDone;   // [ver-1]
    if (t.drop.step == Torrent::Drop::Released) {   // [after-files]
        s.dropReleased = t.drop.files;
        s.dropContent = t.drop.content;   // [after2]
    }
    if (isChecking(st.state)) s.checkPpm = int(st.progress_ppm);
    s.name = !st.name.empty() ? qs(st.name) : (t.ti ? qs(t.ti->name()) : t.rec.name);
    if (s.name.isEmpty())
        s.name = t.id;
    s.savePath = !st.save_path.empty() && !t.naming ? qs(st.save_path) : t.rec.savePath;   // [iss-12] decideNames() moves it for a moment
    s.hasMetadata = t.ti && t.ti->is_valid();
    if (s.hasMetadata) {
        const lt::torrent_info &ti = *t.ti;
        s.pieceLength = ti.piece_length();
        s.numPieces = ti.num_pieces();
        s.have.resize(s.numPieces);
        if (int(st.pieces.size()) == s.numPieces) {
            for (int i = 0; i < s.numPieces; ++i)
                if (st.pieces[lt::piece_index_t(i)] && !t.unwritten.count(i))
                    s.have.setBit(i);
        }
        // [ui-i] what arrives now (nothing while paused or offline)
        if (t.downloading.size() == s.numPieces && m_online && !(flags & lt::torrent_flags::paused))
            s.downloading = t.downloading;
        if (withFiles) {
            std::vector<std::int64_t> fp;
            if (t.inSession)
                t.h.file_progress(fp, lt::torrent_handle::piece_granularity);
            if (t.filePrio.empty() && t.inSession)
                t.filePrio = t.h.get_file_priorities();
            // [iss-12] held until its names are decided: the priorities it gets then
            const std::vector<lt::download_priority_t> held = t.namesHeld ? wantedPriorities(t) : std::vector<lt::download_priority_t>();
            const std::vector<lt::download_priority_t> &prio = t.namesHeld ? held : t.filePrio;
            const lt::file_storage &fs = ti.layout();
            for (int i = 0; i < fs.num_files(); ++i) {
                const lt::file_index_t fi(i);
                TorrentFile f;
                f.path = qs(fs.file_path(fi));
                f.size = fs.file_size(fi);
                f.offset = fs.file_offset(fi);
                f.priority = fs.pad_file_at(fi) ? 0
                             : (std::size_t(i) < prio.size() ? int(static_cast<std::uint8_t>(prio[std::size_t(i)])) : 4);
                f.done = std::size_t(i) < fp.size() ? fp[std::size_t(i)] : 0;
                if (f.priority > 0) {
                    s.totalSize += f.size;
                    s.totalDone += f.done;
                }
                s.files.append(f);
            }
        }
    }
    noteNames(t, s);   // [iss-12]
    const bool userPaused = (flags & lt::torrent_flags::paused) && !(flags & lt::torrent_flags::auto_managed);
    const bool queued = (flags & lt::torrent_flags::paused) && (flags & lt::torrent_flags::auto_managed);
    s.paused = userPaused;
    s.finished = reallyFinished(t);
    // [iss-5] why a finished torrent does not seed (the user's pause first: it holds whatever else changes)
    s.seedPaused = s.finished && t.rec.seedPaused;
    if (s.finished && userPaused && !t.rec.seedPaused && t.rec.seededPath.isEmpty())
        s.notSeeding = t.rec.notShared ? MX_TR("no longer shared")
                       : t.rec.seedLimitReached ? seedLimitReachedText()   // [iss-47] the engine offers Resume for it
                       : !m_cfg.seedCompleted ? MX_TR("seeding of finished torrents is off (Settings, Torrent Seeding)")
                                              : QString();
    // a paused torrent gets no further status updates: do not keep showing its last rate
    const bool moving = m_online && !(flags & lt::torrent_flags::paused);
    s.rateDownBps = moving ? st.download_payload_rate : 0;
    s.rateUpBps = moving ? st.upload_payload_rate : 0;
    s.uploadedBytes = qMax<qint64>(st.all_time_upload, t.uploadedAtStart);   // [ui-l] no status yet: what the resume data says
    s.seededPath = t.rec.seededPath;
    s.uploadedSession = s.uploadedBytes - t.uploadedAtStart;
    s.seeds = st.num_seeds;
    s.peers = qMax(0, st.num_peers - st.num_seeds);
    s.seedsTotal = st.num_complete;
    s.peersTotal = st.num_incomplete;
    s.sources = t.sources;
    s.channels = t.channels;   // [engine-4]
    if (t.naming == -1)
        s.errorText = t.namingError;   // [iss-12] why it waits (retryNames())
    if (st.errc) {
        s.errorText = qs(st.errc.message());
        s.state = TransferState::Error;
        s.statusText = MX_TR("Error: %1").arg(maybeProgramText(s.errorText));
        return s;
    }
    const int pct = s.totalSize > 0 ? int(s.totalDone * 100 / s.totalSize) : int(st.progress_ppm / 10000);
    if (isChecking(st.state)) {
        s.state = TransferState::Verifying;
        s.statusText = MX_TR("Checking %1%").arg(int(st.progress_ppm / 10000));
    } else if (userPaused) {
        s.state = s.finished ? TransferState::Completed : TransferState::Paused;
        s.statusText = s.finished ? (t.rec.seedPaused ? MX_TR("Completed, paused")
                                     : !s.notSeeding.isEmpty() ? MX_TR("Completed, not seeding: %1").arg(programText(s.notSeeding))
                                                               : MX_TR("Completed"))
                                  : MX_TR("Paused (%1%)").arg(pct);
    } else if (queued) {
        s.state = s.finished ? TransferState::Completed : TransferState::Queued;
        s.statusText = s.finished ? MX_TR("Completed (queued for seeding)") : MX_TR("Locally Queued");
    } else if (!m_online) {
        s.state = s.finished ? TransferState::Completed : TransferState::Queued;
        s.statusText = MX_TR("Offline");
    } else if (s.finished) {
        s.state = TransferState::Seeding;
        s.statusText = st.num_peers > 0 ? MX_TR("Seeding to %1").arg(countNoun(st.num_peers, MX_TR("peer"))) : MX_TR("Seeding");
    } else if (st.state == lt::torrent_status::downloading_metadata) {
        s.state = TransferState::FindingSources;
        s.statusText = MX_TR("Fetching metadata (%1)").arg(countNoun(st.num_peers, MX_TR("peer")));
    } else if (st.is_finished && !t.reserved.empty()) {
        s.state = TransferState::Transferring;
        s.statusText = MX_TR("%1%, waiting for %2 from other networks").arg(pct).arg(countNoun(t.reserved.size(), MX_TR("piece")));
    } else if (st.download_payload_rate > 0) {
        s.state = TransferState::Transferring;
        s.statusText = MX_TR("Downloading %1% from %2 (%3)").arg(pct).arg(countNoun(st.num_peers, MX_TR("peer")), countNoun(st.num_seeds, MX_TR("seed")));
    } else if (st.num_peers > 0) {
        s.state = TransferState::Connecting;
        s.statusText = MX_TR("%1%, connected to %2").arg(pct).arg(countNoun(st.num_peers, MX_TR("peer")));
    } else {
        s.state = TransferState::FindingSources;
        s.statusText = MX_TR("%1%, looking for peers").arg(pct);
    }
    return s;
}

void Worker::updateStatus()
{
    NetworkStatus ns;
    ns.net = Net::BitTorrent;
    int active = 0;
    bool anyPeer = false;
    for (const auto &kv : m_t) {
        if (kv.second.removing)
            continue;
        ++active;
        if (kv.second.haveStatus && kv.second.st.num_peers > 0)
            anyPeer = true;
    }
    active += int(m_libPendingIds.size());   // [iss-9] they are the user's torrents too, only not added yet
    if (!m_online) {
        ns.state = ConnState::Disconnected;
        ns.statusText = MX_TT("Offline, %1").arg(typedNoun(active, MX_TR("torrent")));
    } else {
        const bool up = (!m_listen.isEmpty() && (!m_cfg.dht || m_dhtNodes > 0)) || anyPeer;
        ns.state = up ? ConnState::Connected : ConnState::Connecting;
        if (m_cfg.dht)
            ns.statusText = MX_TT("DHT: %1, %2").arg(typedNoun(m_dhtNodes, MX_TR("node"))).arg(typedNoun(active, MX_TR("torrent")));
        else
            ns.statusText = MX_TT("DHT off, %1").arg(typedNoun(active, MX_TR("torrent")));
        if (m_listen.isEmpty())   // [lang-1] review 2: whole texts, the part before a text of ours
            ns.statusText = MX_TT("%1, not listening").arg(ns.statusText.toTyped());
    }
    if (m_libTotal > 0)   // [iss-9] the shared files of the last session are being added
        ns.statusText = MX_TT("%1, adding shared files (%2 of %3)").arg(ns.statusText.toTyped()).num(m_libDone).num(m_libTotal);
    ns.peers = m_dhtNodes;
    ns.firewalled = !m_incoming;
    ns.listenPort = m_listenPort;
    ns.externalAddress = m_externalIp;
    ns.rateDownBps = m_rateDown;
    ns.rateUpBps = m_rateUp;
    post([sink = m_sink, ns, n = m_dhtNodes] { sink->wStatus(ns, n); });
    // [iss-47] round 3: what the DHT did, for the Connection Test and the local API
    DhtCounts dc;
    if (m_ses && m_cfg.dht) {
        dc.messagesIn = m_dhtMsgIn;
        dc.queriesDropped = m_dhtDropped;
        dc.bytesIn = m_dhtBytesIn;
        dc.bytesOut = m_dhtBytesOut;
        dc.sendBudgetBps = m_dhtBudgetBps > 0 ? m_dhtBudgetBps : 8000;   // 8,000: libtorrent's default
        dc.librarySeeds = int(m_libDht.size());
        dc.libraryGapMs = int(libDhtGapMs());
    }
    post([sink = m_sink, dc] { sink->wDhtCounts(dc); });
}


// ------------------------------------------------------------------------------------------------ [diag-1] connection test
namespace {
// "timed out" / "refused" / "handshake" / "banned" / "" (not a failure: a normal disconnect)
QString failureKind(const lt::error_code &e, lt::operation_t op)
{
    namespace le = lt::errors;
    if (e.category() == lt::libtorrent_category()) {
        switch (e.value()) {
        case le::timed_out_no_handshake:
        case le::no_incoming_encrypted:
        case le::no_rc4_mode:
        case le::invalid_info_hash:
        case le::sync_hash_not_found:
        case le::invalid_encryption_constant:
        case le::unsupported_encryption_mode:
        case le::unsupported_encryption_mode_selected:
            return QStringLiteral("handshake");
        case le::peer_banned:
        case le::self_connection:
        case le::banned_by_ip_filter:
            return QStringLiteral("banned");
        case le::timed_out:
            return op == lt::operation_t::connect ? QStringLiteral("timed out") : QString();
        default:
            break;
        }
    }
    if (op != lt::operation_t::connect) return QString();
    if (e == boost::asio::error::timed_out || e == boost::asio::error::host_unreachable || e == boost::asio::error::network_unreachable)
        return QStringLiteral("timed out");
    if (e == boost::asio::error::connection_refused || e == boost::asio::error::connection_reset)
        return QStringLiteral("refused");
    return QStringLiteral("other");
}
} // namespace

void Worker::diagAlert(lt::alert *a)
{
    const qint64 now = m_clock.elapsed();
    switch (a->type()) {
    case lt::peer_connect_alert::alert_type: {
        auto *pa = static_cast<lt::peer_connect_alert *>(a);
        Torrent *t = find(pa->handle);
        if (pa->direction == lt::peer_connect_alert::direction_t::out) {
            ++m_connectOk;
            if (t) {
                ++t->diag.connectAttempts;
                ++t->rec.trace.outgoing;   // [iss-47]
                noteTrace(*t);
            }
        } else if (t) {
            ++t->diag.fromIncoming;
            const qint64 epoch = QDateTime::currentMSecsSinceEpoch();   // [iss-47]
            ++t->rec.trace.incoming;
            if (t->rec.trace.firstIncomingMs == 0) t->rec.trace.firstIncomingMs = epoch;
            t->rec.trace.lastIncomingMs = epoch;
            noteTrace(*t);
        }
        break;
    }
    case lt::peer_disconnected_alert::alert_type:
    case lt::peer_error_alert::alert_type: {
        auto *pa = static_cast<lt::peer_alert *>(a);
        lt::error_code ec;
        lt::operation_t op;
        if (a->type() == lt::peer_disconnected_alert::alert_type) {
            auto *d = static_cast<lt::peer_disconnected_alert *>(a);
            ec = d->error;
            op = d->op;
        } else {
            auto *d = static_cast<lt::peer_error_alert *>(a);
            ec = d->error;
            op = d->op;
        }
        const QString kind = failureKind(ec, op);
        if (kind.isEmpty()) break;
        ++m_connectFailed;
        Torrent *t = find(pa->handle);
        if (!t) break;
        // a failed outgoing attempt is an attempt too (peer_connect_alert only reports successes)
        if (kind != QLatin1String("banned") || op == lt::operation_t::connect) ++t->diag.connectAttempts;
        if (kind == QLatin1String("timed out")) ++t->diag.failedTimeout;
        else if (kind == QLatin1String("refused")) ++t->diag.failedRefused;
        else if (kind == QLatin1String("handshake")) ++t->diag.failedHandshake;
        else if (kind == QLatin1String("banned")) ++t->diag.failedBanned;
        else ++t->diag.failedOther;
        break;
    }
    case lt::incoming_connection_alert::alert_type: {
        auto *ia = static_cast<lt::incoming_connection_alert *>(a);
        // TCP and uTP apart: only a TCP connection proves the TCP port is open
        if (ia->socket_type == lt::socket_type_t::utp || ia->socket_type == lt::socket_type_t::utp_ssl) m_incomingUtpMs.push_back(now);
        else m_incomingMs.push_back(now);
        break;
    }
    case lt::dht_reply_alert::alert_type: {
        auto *da = static_cast<lt::dht_reply_alert *>(a);
        if (Torrent *t = find(da->handle)) {
            ++t->diag.dhtLookups;
            t->diag.dhtPeers += da->num_peers;
            t->diag.fromDht += da->num_peers;
            // [iss-47] the port it was announced with: libtorrent's announce_port, else implied (the DHT takes the
            // packet's source port) while incoming uTP is on (torrent::dht_announce()), else the listen port
            const lt::settings_pack pack = currentPack();
            const int ap = pack.get_int(lt::settings_pack::announce_port);
            t->rec.trace.dhtReplyMs = QDateTime::currentMSecsSinceEpoch();
            t->rec.trace.dhtReplyPeers = da->num_peers;
            t->rec.trace.announcedPort = ap > 0 ? ap : pack.get_bool(lt::settings_pack::enable_incoming_utp) ? 0 : m_listenPort;
            noteTrace(*t);
            qCDebug(lcBt) << "torrent" << t->id.left(8) << "announced on the DHT:" << da->num_peers << "peers in the answer, port"
                          << t->rec.trace.announcedPort;
        }
        break;
    }
    case lt::tracker_reply_alert::alert_type: {
        auto *ta = static_cast<lt::tracker_reply_alert *>(a);
        if (Torrent *t = find(ta->handle)) {
            TrackerDiag &td = t->trk[qs(ta->tracker_url())];
            td.contacted = true;
            td.dnsFailed = false;
            td.error.clear();
            td.peersReturned = ta->num_peers;
            t->diag.fromTrackers += ta->num_peers;
            t->rec.trace.trackerOkMs = QDateTime::currentMSecsSinceEpoch();   // [iss-47]
            noteTrace(*t);
        }
        break;
    }
    case lt::tracker_error_alert::alert_type: {
        auto *ta = static_cast<lt::tracker_error_alert *>(a);
        if (Torrent *t = find(ta->handle)) {
            TrackerDiag &td = t->trk[qs(ta->tracker_url())];
            td.contacted = true;
            const lt::error_code &e = ta->error;
            td.dnsFailed = e == boost::asio::error::host_not_found || e == boost::asio::error::host_not_found_try_again
                           || e == boost::asio::error::no_data || e == boost::asio::error::no_recovery
                           || qs(e.message()).contains(QLatin1String("resolve"), Qt::CaseInsensitive)
                           || qs(e.message()).contains(QLatin1String("host not found"), Qt::CaseInsensitive);
            const QString reason = qs(ta->failure_reason());
            td.error = (td.dnsFailed ? MX_TR("name does not resolve: ") : QString()) + (reason.isEmpty() ? qs(e.message()) : reason);
            t->rec.trace.trackerErrorMs = QDateTime::currentMSecsSinceEpoch();   // [iss-47] its words, not its address
            t->rec.trace.trackerError = td.error.left(300);
            noteTrace(*t);
        }
        break;
    }
    case lt::portmap_alert::alert_type: {
        auto *pa = static_cast<lt::portmap_alert *>(a);
        PortMapping m;
        m.net = Net::BitTorrent;
        m.proto = pa->map_protocol == lt::portmap_protocol::udp ? QStringLiteral("UDP") : QStringLiteral("TCP");
        m.internalPort = m_listenPort;
        m.externalPort = pa->external_port;
        m.method = pa->map_transport == lt::portmap_transport::upnp ? QStringLiteral("UPnP") : QStringLiteral("NAT-PMP");
        m.result = PortMapping::Mapped;
        m.when = QDateTime::currentDateTime();
        m_ownMaps.insert(QStringLiteral("%1/%2/%3").arg(m.proto).arg(static_cast<int>(pa->mapping)).arg(m.method), m);
        break;
    }
    case lt::portmap_error_alert::alert_type: {
        auto *pa = static_cast<lt::portmap_error_alert *>(a);
        if (!m_online) break;   // removal while going offline: not a mapping failure
        PortMapping m;
        m.net = Net::BitTorrent;
        m.proto = QStringLiteral("TCP/UDP");
        m.internalPort = m_listenPort;
        m.method = pa->map_transport == lt::portmap_transport::upnp ? QStringLiteral("UPnP") : QStringLiteral("NAT-PMP");
        m.result = PortMapping::Failed;
        m.error = mx::TypedText::either(qs(pa->error.message()));   // [lang-1] libtorrent's text: ours only when one of our texts whole
        m.when = QDateTime::currentDateTime();
        m_ownMaps.insert(QStringLiteral("err/%1/%2").arg(static_cast<int>(pa->mapping)).arg(m.method), m);
        break;
    }
    default:
        break;
    }
}

void Worker::postDiag()
{
    const qint64 now = m_clock.elapsed();
    auto prune = [now](std::vector<qint64> &v) {
        v.erase(std::remove_if(v.begin(), v.end(), [now](qint64 t) { return now - t > 15 * 60 * 1000; }), v.end());
    };
    prune(m_incomingMs);
    prune(m_incomingUtpMs);
    QHash<QString, TorrentDiag> out;
    bool anyActive = false;
    int encPeers = 0, plainPeers = 0, utpPeers = 0;   // [enc-1]
    for (auto &kv : m_t) {
        Torrent &t = kv.second;
        if (t.removing || !t.haveStatus) continue;
        TorrentDiag d = t.diag;
        d.valid = true;
        d.hasMetadata = t.st.has_metadata;
        const bool paused = (t.st.flags & lt::torrent_flags::paused) != lt::torrent_flags_t{};
        const bool autoManaged = (t.st.flags & lt::torrent_flags::auto_managed) != lt::torrent_flags_t{};
        d.queued = paused && autoManaged && !t.st.is_finished && m_online;
        d.paused = paused && !d.queued;
        d.activeSec = std::chrono::duration_cast<std::chrono::seconds>(t.st.active_duration).count();
        d.knownPeers = t.st.list_peers;
        d.knownSeeds = t.st.list_seeds;
        d.downBps = t.st.download_payload_rate;
        d.dhtNodes = m_cfg.dht ? m_dhtNodes : -1;
        d.dhtEnabled = m_cfg.dht && m_online;
        if (t.st.num_peers == 0) d.connectedNow = d.seedsConnected = d.chokingUs = d.interesting = d.slowPeers = 0;
        if (t.st.num_peers > 0) { encPeers += t.encPeers; plainPeers += t.plainPeers; utpPeers += t.utpPeers; }
        if (!paused && !t.st.is_finished) anyActive = true;
        out.insert(t.id, d);
    }
    PluginDiagnostics s;
    s.valid = true;
    if (m_online) {
        const int port = m_listenPort > 0 ? m_listenPort : m_port;
        PortBinding tcp, udp;
        tcp.proto = QStringLiteral("TCP");
        udp.proto = QStringLiteral("UDP");
        tcp.port = udp.port = port;
        tcp.purpose = QStringLiteral("peers");
        udp.purpose = m_cfg.utp ? MX_TR("DHT and uTP peers") : QStringLiteral("DHT");
        tcp.ok = udp.ok = !m_listen.isEmpty();
        if (m_listen.isEmpty()) {
            tcp.error = udp.error = m_listenError.isEmpty() ? MX_TT("not listening yet") : TypedText::either(m_listenError);   // libtorrent's words
            if (m_listenErrorPort > 0) tcp.port = udp.port = m_listenErrorPort;
        }
        tcp.mapByCore = udp.mapByCore = m_cfg.coreMapsPorts;
        s.bindings << tcp;
        if (m_cfg.dht || m_cfg.utp) s.bindings << udp;
    }
    if (!m_cfg.coreMapsPorts) s.ownMappings = m_ownMaps.values();
    const int in15 = int(m_incomingMs.size());
    s.incomingConnections = in15 + int(m_incomingUtpMs.size());
    if (in15 > 0) {
        s.tcpIn = Reach::Yes;
        s.tcpEvidence = MX_TT("%1 in the last 15 min").arg(typedNoun(in15, MX_TR("incoming TCP peer connection")));
    } else if (m_online && anyActive && m_clock.elapsed() > 15 * 60 * 1000 && m_connectOk > 20) {
        s.tcpIn = Reach::No;
        s.tcpEvidence = MX_TT("no incoming peer connection in 15 min while downloading");
    }
    if (!m_incomingUtpMs.empty()) {
        s.udpIn = Reach::Yes;
        s.udpEvidence = MX_TT("%1 in the last 15 min").arg(typedNoun(qint64(m_incomingUtpMs.size()), MX_TR("incoming uTP connection")));
    } else if (m_cfg.dht && m_dhtNodes > 50 && m_dhtMsgIn > 0) {
        s.udpEvidence = MX_TT("DHT answers arrive (outgoing UDP works); no incoming uTP connection yet");
    }
    s.externalAddress = m_externalIp;
    s.externalSeenBy = MX_TT("BitTorrent peers and trackers");
    s.dhtNodes = m_cfg.dht && m_online ? m_dhtNodes : -1;
    s.dhtReplies = m_idxDhtMsgIn >= 0 ? int(qMin<qint64>(m_dhtMsgIn, INT_MAX)) : -1;
    s.connectAttempts = m_connectOk + m_connectFailed;
    s.connectOk = m_connectOk;
    if (m_cfg.announcePort > 0 && m_cfg.announcePort != m_listenPort)
        s.items << DiagItem{QStringLiteral("bitTorrent.announce"), MX_TT("Announced port"), DiagLevel::Ok,
                            TypedText::outside(QString::number(m_cfg.announcePort)), MX_TT("the router's external port for %1").num(m_listenPort), ShownText()};
    // [iss-47] round 3: queries of other DHT nodes that went without an answer (libtorrent's send budget was spent).
    // Shown only when there are any
    if (m_cfg.dht && m_online && m_dhtDropped > 0) {
        DiagItem d;
        d.id = QStringLiteral("bitTorrent.dhtDropped");
        d.check = /*: Connection Test, BitTorrent group: the name of a row. The DHT is the part of BitTorrent that finds peers
                     without a tracker; other computers ask this one there and should get an answer */
            MX_TT("DHT questions not answered");
        d.level = DiagLevel::Limited;
        d.result = /*: Connection Test, BitTorrent, "DHT questions not answered": %n questions of other DHT nodes went
                      without an answer since BitTorrent started */
            MX_TN("%n not answered", "%n not answered", qMin<qint64>(m_dhtDropped, INT_MAX));
        d.details = /*: Connection Test, BitTorrent, "DHT questions not answered", details. %n: every DHT message that came
                       in since BitTorrent started (answers to this computer and questions of others) */
            MX_TN("of %n DHT message received", "of %n DHT messages received", qMin<qint64>(m_dhtMsgIn, INT_MAX));
        d.explain = /*: Connection Test, BitTorrent, "DHT questions not answered", the explanation. "Also seed shared library
                       files as torrents" is the name of a setting (Settings, BitTorrent): keep it as translated there */
            MX_TT("Other computers of the DHT asked this one and got no answer, because what BitTorrent may send on the DHT "
                  "was used up. A computer that gets no answer forgets this one, and your torrents are found less often. A "
                  "few now and then do no harm. If the number keeps growing, turn off \"Also seed shared library files as "
                  "torrents\" or share fewer files, and tell us in a bug report.");
        s.items << d;
    }
    {   // [enc-1] protocol encryption (MSE / PE) of the connected peers
        DiagItem e;
        e.id = QStringLiteral("bitTorrent.encryption");
        e.check = MX_TT("Encryption");
        const int all = encPeers + plainPeers;
        const TypedText mode = m_cfg.encryption == QLatin1String("forced") ? MX_TT("required")
                               : m_cfg.encryption == QLatin1String("disabled") ? MX_TT("disabled") : MX_TT("preferred");
        if (m_cfg.encryption == QLatin1String("disabled")) {
            e.level = DiagLevel::Off;
            e.result = MX_TT("Off");
        } else {
            e.level = all > 0 ? DiagLevel::Ok : DiagLevel::Unknown;
            e.result = all > 0 ? /*: Connection Test, BitTorrent, Encryption. %n: connected peers whose connection is encrypted; %1: all connected peers ("12 peers") */ MX_TN("%n of %1 encrypted", "%n of %1 encrypted", encPeers).arg(typedNoun(all, MX_TR("peer"))) : MX_TT("No peers connected");
        }
        e.details = all > 0 ? MX_TT("protocol encryption %1, %2 over uTP").arg(mode).num(utpPeers)
                            : MX_TT("protocol encryption %1").arg(mode);
        e.explain = MX_TT("BitTorrent protocol encryption (MSE) hides the content of peer connections from simple filtering "
                                   "by a provider. It does not hide your IP address from the peers and it is not anonymity. "
                                   "Trackers and DHT are not encrypted.");
        s.items << e;
    }
    post([sink = m_sink, out, s] { sink->wDiag(out, s); });
}

} // namespace bt
} // namespace mx
