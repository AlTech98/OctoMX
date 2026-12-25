// SPDX-License-Identifier: GPL-3.0-or-later
// [parent-files] OctoMX: the file list of a torrent for "Files Of This Torrent..." (NetworkPlugin::requestTorrentFiles).
//
// From what costs least: a torrent of ours whose metadata is here (or comes: a download that fetches it), the metadata
// kept from an earlier fetch (kMetaKeep, kMetaKeepMs), the .torrent file of a web index (ask.torrentUrls, through the
// proxy or the adapter as every web request of the plugin, BtPlugin::fetchUrl), and with ask.swarm the swarm: a
// metadata-only fetch ("probe").
//
// A probe is a torrent that libtorrent holds only to get the info dictionary from peers (ut_metadata, BEP 9): it is
// added from the magnet link (the trackers and peer hints of every source's link, bt/extraTrackers and the user's
// trackers), in upload mode (libtorrent asks for no piece, so not one byte of file data comes), every file at "do not
// download", not paused, not auto managed (the download queue does not hold it back), never a duplicate of a torrent
// of the session (duplicate_is_error), its save path a folder that is never made. It is not in the worker's torrent
// table: no record, no resume data, no .torrent written, no snapshot (not in Transfers), no upload row; it is removed
// from the session the moment its metadata is here, when it gives up (kProbeMs) or when nobody waits for it any more.
// At most kMaxProbes at once per session, the others wait in turn. It runs in the session the torrent would be
// downloaded in: while new torrents go only over I2P, in the I2P session (no .torrent is fetched from the web then).
// The proxy, the adapter and the other connection rules are the session's own. The metadata stays kept, so the
// download that may follow starts with it (BtPlugin::addTorrent) instead of fetching it again.
#include "bt_plugin_impl.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <libtorrent/alert_types.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/torrent_flags.hpp>
#include <libtorrent/torrent_info.hpp>

#include "bt_i2p.h"
#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"

namespace mx {
namespace bt {

namespace {
constexpr qint64 kMaxTorrentBytes = 32 * 1024 * 1024;   // as BtPlugin::fetchUrl

QList<BundleFile> filesOf(const lt::torrent_info &ti)
{
    QList<BundleFile> out;
    const lt::file_storage &fs = ti.layout();
    out.reserve(fs.num_files());
    for (int i = 0; i < fs.num_files(); ++i) {
        const lt::file_index_t fi(i);
        if (fs.pad_file_at(fi)) continue;
        BundleFile f;
        f.path = QDir::fromNativeSeparators(QString::fromStdString(fs.file_path(fi)));
        f.size = fs.file_size(fi);
        f.index = i;
        out << f;
    }
    return out;
}

QList<BundleFile> filesOf(const TorrentSnapshot &sn)
{
    QList<BundleFile> out;
    for (int i = 0; i < sn.files.size(); ++i) {
        const QString p = QDir::fromNativeSeparators(sn.files.at(i).path);
        if (p.startsWith(QLatin1String(".pad/")) || p.contains(QLatin1String("/.pad/"))) continue;
        BundleFile f;
        f.path = p;
        f.size = sn.files.at(i).size;
        f.index = i;
        out << f;
    }
    return out;
}

// the torrent asked for: its v1 hash, else its v2 hash; an ask that names none takes what its address gives
bool sameTorrent(const lt::info_hash_t &ih, const TorrentFilesAsk &ask)
{
    if (ask.hashes.btih.size() == 20 && ih.has_v1())
        return QByteArray(reinterpret_cast<const char *>(ih.v1.data()), 20) == ask.hashes.btih;
    if (ask.btmh.size() == 32 && ih.has_v2())
        return QByteArray(reinterpret_cast<const char *>(ih.v2.data()), 32) == ask.btmh;
    return ask.id().isEmpty();
}

QString magnetFor(const TorrentFilesAsk &ask)
{
    QStringList xt;
    if (ask.hashes.btih.size() == 20) xt << QStringLiteral("xt=urn:btih:") + QString::fromLatin1(ask.hashes.btih.toHex());
    if (ask.btmh.size() == 32) xt << QStringLiteral("xt=urn:btmh:1220") + QString::fromLatin1(ask.btmh.toHex());
    return xt.isEmpty() ? QString() : QStringLiteral("magnet:?") + xt.join(QLatin1Char('&'));
}
} // namespace

// ------------------------------------------------------------------------------------------------ facade
bool BtPlugin::newTorrentsI2pOnly() const
{
    return m_ctx.settings && m_ctx.settings->s(keys::i2p::TorrentMode) == QLatin1String("only");
}

std::shared_ptr<const lt::torrent_info> BtPlugin::cachedMeta(const QString &id)
{
    auto it = m_meta.find(id);
    if (it == m_meta.end()) return nullptr;
    if (QDateTime::currentMSecsSinceEpoch() - it->atMs > kMetaKeepMs) {
        m_meta.erase(it);
        return nullptr;
    }
    return it->ti;
}

void BtPlugin::keepMeta(const std::shared_ptr<const lt::torrent_info> &ti, const QString &alsoId)
{
    if (!ti) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    while (m_meta.size() >= kMetaKeep) {   // the oldest goes
        auto oldest = m_meta.begin();
        for (auto it = m_meta.begin(); it != m_meta.end(); ++it)
            if (it->atMs < oldest->atMs) oldest = it;
        m_meta.erase(oldest);
    }
    const QString id = hexId(ti->info_hashes());
    m_meta.insert(id, Meta{ti, now});
    if (!alsoId.isEmpty() && alsoId != id) m_meta.insert(alsoId, Meta{ti, now});   // a hybrid asked for by its v2 hash
}

void BtPlugin::answerFiles(quint32 token, const QByteArray &askId, const QString &name, const QList<BundleFile> &files)
{
    FileHashes h;
    h.btih = askId;
    emit torrentFilesAnswer(token, h, name, files, QString());
}

void BtPlugin::answerFailure(quint32 token, const QByteArray &askId, const QString &why)
{
    FileHashes h;
    h.btih = askId;
    emit torrentFilesAnswer(token, h, QString(), {}, why);
}

void BtPlugin::requestBundleFiles(const FileHashes &h)
{
    // automatic asks (a search classifying its rows): only what is here, never the swarm
    if (h.btih.size() != 20) return;
    const QString id = QString::fromLatin1(h.btih.toHex());
    QList<BundleFile> files;
    const TorrentSnapshot sn = snapshot(id);
    if (sn.hasMetadata) files = filesOf(sn);
    else if (const auto ti = cachedMeta(id)) files = filesOf(*ti);
    if (files.isEmpty()) return;
    QTimer::singleShot(0, this, [this, h, files] { emit bundleFiles(h, files); });
}

void BtPlugin::requestTorrentFiles(const TorrentFilesAsk &ask)
{
    const QByteArray askId = ask.id();
    const QString id = askId.isEmpty() ? QString() : QString::fromLatin1(askId.toHex());
    const quint32 token = ask.token;
    if (!id.isEmpty() && !(ask.swarm && m_probeOwnForTests)) {
        // a torrent of ours (a download, a seed; the I2P session's too)
        const TorrentSnapshot sn = snapshot(id);
        if (sn.hasMetadata) {
            const QList<BundleFile> files = filesOf(sn);
            const QString name = sn.name;
            QTimer::singleShot(0, this, [this, token, askId, name, files] { answerFiles(token, askId, name, files); });
            return;
        }
        if (!sn.id.isEmpty() || torrents().contains(id)) {
            // it fetches its metadata itself (a probe would clash with it): the answer comes with wTorrentMetadata
            if (!ask.swarm) m_waitMeta[id].insert(token, askId);
            return;
        }
        if (const auto ti = cachedMeta(id)) {
            const QList<BundleFile> files = filesOf(*ti);
            const QString name = QString::fromStdString(ti->name());
            QTimer::singleShot(0, this, [this, token, askId, name, files] { answerFiles(token, askId, name, files); });
            return;
        }
    }
    if (!ask.swarm) {
        // the .torrent of a web index: not while new torrents go only over I2P (no web request then, as addTorrentI2p)
        if (!ask.torrentUrls.isEmpty() && !newTorrentsI2pOnly() && !m_urlReplies.contains(token))
            fetchTorrentUrl(ask, 0);
        return;
    }
    if (id.isEmpty()) {
        QTimer::singleShot(0, this, [this, token, askId] {
            answerFailure(token, askId, MX_TR("The swarm cannot be asked: the torrent's info hash is not known."));
        });
        return;
    }
    if (!m_started) {
        QTimer::singleShot(0, this, [this, token, askId] { answerFailure(token, askId, MX_TR("BitTorrent is not connected.")); });
        return;
    }
    BtPlugin *side = this;
    // in the session a new torrent would be in: nothing of it is asked openly. [i2p-616] Nor for a torrent whose record
    // "only over I2P" is there but was not read at this start
    if (newTorrentsI2pOnly() || hiddenRecordUnread(id)) {
        makeHiddenSide();
        side = m_hidden;
        if (!side) {
            QTimer::singleShot(0, this, [this, token, askId] { answerFailure(token, askId, MX_TR("I2P is not supported")); });
            return;
        }
    }
    side->startProbe(token, askId, ask);
}

void BtPlugin::cancelTorrentFiles(quint32 token)
{
    if (QNetworkReply *r = m_urlReplies.take(token)) {
        r->disconnect(this);
        r->abort();
        r->deleteLater();
    }
    for (auto it = m_waitMeta.begin(); it != m_waitMeta.end();) {
        it->remove(token);
        it = it->isEmpty() ? m_waitMeta.erase(it) : std::next(it);
    }
    QStringList ended;
    for (auto it = m_probeWants.begin(); it != m_probeWants.end(); ++it) {
        it->tokens.remove(token);
        it->askIds.remove(token);
        if (it->tokens.isEmpty()) ended << it.key();
    }
    for (const QString &id : std::as_const(ended)) {
        qCInfo(lcBt).noquote() << "metadata fetch" << id.left(8) << "cancelled: nobody waits for it";
        endProbe(id, nullptr, QString());
    }
    if (m_hidden) m_hidden->cancelTorrentFiles(token);
}

void BtPlugin::fetchTorrentUrl(const TorrentFilesAsk &ask, int which)
{
    if (which >= ask.torrentUrls.size()) return;
    const QString url = ask.torrentUrls.at(which);
    const QUrl u(url);
    if (u.scheme() != QLatin1String("http") && u.scheme() != QLatin1String("https")) {
        fetchTorrentUrl(ask, which + 1);
        return;
    }
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    netpolicy::applyTo(m_nam, m_ctx.settings);   // [net-2] through the proxy / the adapter
    QNetworkRequest req{u};
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("%1/%2").arg(m_cfg.clientName, m_cfg.clientVersion));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(30000);
    QNetworkReply *reply = m_nam->get(req);
    const quint32 token = ask.token;
    m_urlReplies.insert(token, reply);
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64 total) {
        if (got > kMaxTorrentBytes || total > kMaxTorrentBytes) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, ask, which, token] {
        reply->deleteLater();
        if (m_urlReplies.value(token) != reply) return;
        m_urlReplies.remove(token);
        const QByteArray askId = ask.id();
        QString err;
        if (reply->error() != QNetworkReply::NoError) {
            err = reply->errorString();
        } else {
            const QByteArray data = reply->readAll();
            lt::error_code ec;
            lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(data.constData(), data.size()), ec,
                                                                 lt::load_torrent_limits{});
            if (ec || !atp.ti) {
                err = MX_TR("not a .torrent file");
            } else if (!sameTorrent(atp.ti->info_hashes(), ask)) {
                err = MX_TR("it is another torrent");
            } else {
                std::shared_ptr<const lt::torrent_info> ti = atp.ti;
                keepMeta(ti, askId.isEmpty() ? QString() : QString::fromLatin1(askId.toHex()));
                QByteArray found = askId;
                if (found.isEmpty()) {   // named only by its address: its own id
                    const lt::info_hash_t ih = ti->info_hashes();
                    found = ih.has_v1() ? QByteArray(reinterpret_cast<const char *>(ih.v1.data()), 20)
                                        : QByteArray(reinterpret_cast<const char *>(ih.v2.data()), 20);
                }
                qCInfo(lcBt).noquote() << "file list from a .torrent address:" << QString::fromLatin1(found.toHex().left(8))
                                       << ti->num_files() << "files";
                answerFiles(token, found, QString::fromStdString(ti->name()), filesOf(*ti));
                return;
            }
        }
        qCInfo(lcBt).noquote() << "the .torrent of" << userText(ask.torrentUrls.at(which)) << "could not be fetched:" << err;
        if (which + 1 < ask.torrentUrls.size()) {
            fetchTorrentUrl(ask, which + 1);
            return;
        }
        answerFailure(token, askId, MX_TR("The .torrent file could not be fetched: %1").arg(maybeProgramText(err)));
    });
}

void BtPlugin::startProbe(quint32 token, const QByteArray &askId, const TorrentFilesAsk &ask)
{
    // the magnet links of the sources: one whose hash is this torrent's, the trackers and peers of all
    auto atp = std::make_shared<lt::add_torrent_params>();
    bool have = false;
    QStringList links = ask.links;
    links << magnetFor(ask);
    for (const QString &l : std::as_const(links)) {
        if (!l.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)) continue;
        lt::error_code ec;
        lt::add_torrent_params p;
        lt::parse_magnet_uri(l.toStdString(), p, ec);
        if (ec || !sameTorrent(p.info_hashes, ask)) continue;
        if (!have) {
            *atp = std::move(p);
            have = true;
            continue;
        }
        for (const std::string &t : p.trackers)
            if (std::find(atp->trackers.begin(), atp->trackers.end(), t) == atp->trackers.end()) atp->trackers.push_back(t);
        atp->peers.insert(atp->peers.end(), p.peers.begin(), p.peers.end());
    }
    if (!have) {
        QTimer::singleShot(0, this, [this, token, askId] {
            answerFailure(token, askId, MX_TR("The swarm cannot be asked: the torrent's info hash is not known."));
        });
        return;
    }
    const QString id = hexId(atp->info_hashes);
    ProbeWant &w = m_probeWants[id];
    w.tokens.insert(token);
    w.askIds.insert(token, askId);
    if (w.atp) return;   // already asked for (another window): it answers both
    addExtraTrackers(*atp, m_cfg.extraTrackers);
    atp->tracker_tiers.resize(atp->trackers.size(), 0);
    atp->url_seeds.clear();   // a web seed has no metadata to give
    atp->save_path = QDir(m_dataDir).filePath(QStringLiteral("probe")).toStdString();   // never made: nothing is written
    atp->flags = (lt::torrent_flags::default_flags | lt::torrent_flags::upload_mode | lt::torrent_flags::default_dont_download
                  | lt::torrent_flags::duplicate_is_error)
                 & ~(lt::torrent_flags::paused | lt::torrent_flags::auto_managed);
    if (!m_cfg.pex) atp->flags |= lt::torrent_flags::disable_pex;
    atp->max_connections = 40;
    atp->max_uploads = 0;
    w.atp = atp;
    m_probeQueue << id;
    launchProbes();
}

void BtPlugin::launchProbes()
{
    while (m_probeRunning < kMaxProbes && !m_probeQueue.isEmpty()) {
        const QString id = m_probeQueue.takeFirst();
        auto it = m_probeWants.find(id);
        if (it == m_probeWants.end() || it->running) continue;
        it->running = true;
        ++m_probeRunning;
        it->timer = new QTimer(this);
        it->timer->setSingleShot(true);
        connect(it->timer, &QTimer::timeout, this, [this, id] {
            qCInfo(lcBt).noquote() << "metadata fetch" << id.left(8) << "gave up after" << m_probeMs / 1000 << "s";
            endProbe(id, nullptr,
                     MX_TR("No peer of the swarm sent the file list within %1 s.").arg(QString::number(m_probeMs / 1000)));
        });
        it->timer->start(m_probeMs);
        qCInfo(lcBt).noquote() << "metadata fetch" << id.left(8) << "starts:" << it->atp->trackers.size() << "trackers,"
                               << it->atp->peers.size() << "peers named" << (m_isHidden ? "(I2P session)" : "");
        Worker *wk = m_worker;
        auto atp = it->atp;
        toWorker([wk, id, atp] { wk->startProbe(id, atp); });
    }
}

void BtPlugin::endProbe(const QString &id, const std::shared_ptr<const lt::torrent_info> &ti, const QString &failure)
{
    ProbeWant w = m_probeWants.take(id);
    m_probeQueue.removeAll(id);
    if (w.timer) {
        w.timer->stop();
        w.timer->deleteLater();
    }
    if (w.running) {
        --m_probeRunning;
        Worker *wk = m_worker;
        toWorker([wk, id] { wk->stopProbe(id); });
    }
    if (ti) {
        keepMeta(ti, id);
        const QList<BundleFile> files = filesOf(*ti);
        const QString name = QString::fromStdString(ti->name());
        for (quint32 t : std::as_const(w.tokens)) answerFiles(t, w.askIds.value(t), name, files);
    } else if (!failure.isEmpty()) {
        for (quint32 t : std::as_const(w.tokens)) answerFailure(t, w.askIds.value(t), failure);
    }
    launchProbes();
}

void BtPlugin::failAllProbes(const QString &why)
{
    for (const QString &id : m_probeWants.keys()) endProbe(id, nullptr, why);
}

void BtPlugin::wProbeDone(const QString &id, const std::shared_ptr<const lt::torrent_info> &ti, const QString &failure)
{
    if (!m_probeWants.contains(id)) {   // nobody waits any more: kept for a download all the same
        if (ti) keepMeta(ti, id);
        return;
    }
    qCInfo(lcBt).noquote() << "metadata fetch" << id.left(8) << (ti ? "answered:" : "failed:")
                           << (ti ? QString::number(ti->num_files()) + QStringLiteral(" files") : failure);
    endProbe(id, ti, ti ? QString() : MX_TR("The swarm could not be asked: %1").arg(maybeProgramText(failure)));
}

void BtPlugin::wProbeGone(const QString &id)
{
    Q_UNUSED(id)
}

// ------------------------------------------------------------------------------------------------ worker
void Worker::startProbe(const QString &id, std::shared_ptr<lt::add_torrent_params> atpIn)
{
    if (!m_ses || !atpIn) return;
    if (auto old = m_probes.find(id); old != m_probes.end()) {
        // a fetch of it that was cancelled is still leaving the session: this one starts when it has left
        if (old->second.stopping) m_probeRestart[id] = atpIn;
        return;
    }
    if (find(id)) {   // the torrent came meanwhile: it fetches its own metadata
        post([sink = m_sink, id] { sink->wProbeDone(id, nullptr, QStringLiteral("the torrent is in the list")); });
        return;
    }
    lt::add_torrent_params atp = *atpIn;
    for (const QString &u : std::as_const(m_userTrackers))
        if (std::find(atp.trackers.begin(), atp.trackers.end(), u.toStdString()) == atp.trackers.end()) {
            atp.trackers.push_back(u.toStdString());
            atp.tracker_tiers.resize(atp.trackers.size(), 0);
        }
    prepareI2p(atp, m_cfg, Record());   // [i2p-1] the I2P session: I2P trackers only, no DHT
    m_probes[id] = Probe();
    ++m_probesInSession;
    m_ses->async_add_torrent(std::move(atp));
}

void Worker::stopProbe(const QString &id)
{
    if (m_probeRestart.erase(id)) return;   // the start that waited is cancelled; the old one is leaving already
    auto it = m_probes.find(id);
    if (it == m_probes.end() || it->second.stopping) return;
    it->second.stopping = true;
    if (it->second.inSession && m_ses) m_ses->remove_torrent(it->second.h);   // no files to delete: none was made
}

bool Worker::probeAlert(lt::alert *a)
{
    auto probeOf = [this](const lt::torrent_handle &h) -> QString {
        auto it = m_probeByHandle.find(h);
        return it == m_probeByHandle.end() ? QString() : it->second;
    };
    auto gone = [this](const QString &id) {
        m_probes.erase(id);
        --m_probesInSession;
        post([sink = m_sink, id] { sink->wProbeGone(id); });
        if (Torrent *t = find(id); t && t->behindProbe) {   // [probe-604] the torrent that waited for it to leave
            t->behindProbe = false;
            if (auto atp = std::exchange(t->later, nullptr))
                sessionAdd(*t, std::move(*atp), !t->removing);   // removing: added paused to delete its files
        }
        auto again = m_probeRestart.find(id);
        if (again != m_probeRestart.end()) {   // asked for again while it left
            std::shared_ptr<lt::add_torrent_params> atp = again->second;
            m_probeRestart.erase(again);
            startProbe(id, atp);
        }
    };
    switch (a->type()) {
    case lt::add_torrent_alert::alert_type: {
        auto *aa = static_cast<lt::add_torrent_alert *>(a);
        const QString id = hexId(aa->params.ti ? aa->params.ti->info_hashes() : aa->params.info_hashes);
        auto it = m_probes.find(id);
        if (it == m_probes.end() || it->second.inSession) return false;
        if (aa->error) {
            const QString msg = QString::fromStdString(aa->error.message());
            qCInfo(lcBt).noquote() << "metadata fetch" << id.left(8) << "not added:" << msg;
            const bool cancelled = it->second.stopping;   // nobody waits for its answer (a new start may follow)
            if (!cancelled) post([sink = m_sink, id, msg] { sink->wProbeDone(id, nullptr, msg); });
            gone(id);
            return true;
        }
        it->second.h = aa->handle;
        it->second.inSession = true;
        m_probeByHandle[aa->handle] = id;
        if (it->second.stopping) m_ses->remove_torrent(aa->handle);
        return true;
    }
    case lt::metadata_received_alert::alert_type: {
        auto *ma = static_cast<lt::metadata_received_alert *>(a);
        const QString id = probeOf(ma->handle);
        if (id.isEmpty()) return false;
        std::shared_ptr<const lt::torrent_info> ti = ma->handle.torrent_file();
        const lt::torrent_status st = ma->handle.status(lt::status_flags_t{});
        qCInfo(lcBt).noquote() << "metadata fetch" << id.left(8) << "has the metadata; file data received:" << st.total_payload_download;
        m_ses->remove_torrent(ma->handle);
        m_probes[id].stopping = true;
        post([sink = m_sink, id, ti] { sink->wProbeDone(id, ti, ti ? QString() : QStringLiteral("no metadata")); });
        return true;
    }
    case lt::torrent_removed_alert::alert_type: {
        auto *ra = static_cast<lt::torrent_removed_alert *>(a);
        const QString id = probeOf(ra->handle);
        if (id.isEmpty()) return false;
        m_probeByHandle.erase(ra->handle);
        gone(id);
        return true;
    }
    default: {
        // its other alerts (peers, trackers, state, files) are none of the torrents' business
        auto *ta = dynamic_cast<lt::torrent_alert *>(a);
        return ta && !probeOf(ta->handle).isEmpty();
    }
    }
}

} // namespace bt
} // namespace mx
