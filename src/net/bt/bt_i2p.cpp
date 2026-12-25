// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] see bt_i2p.h
#include "bt_i2p.h"
#include "bt_plugin_impl.h"
#include "mx/ui_text.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRandomGenerator>
#include <QtCore/QUrl>

#include <libtorrent/fingerprint.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/torrent_flags.hpp>
#include <libtorrent/torrent_info.hpp>

namespace mx {
namespace bt {

bool isI2pTracker(const std::string &url)
{
    return QUrl(QString::fromStdString(url)).host().endsWith(QLatin1String(".i2p"), Qt::CaseInsensitive);
}

void applyI2pSettings(lt::settings_pack &p, const Config &c)
{
    using sp = lt::settings_pack;
    p.set_str(sp::i2p_hostname, c.i2pHost.toStdString());
    p.set_int(sp::i2p_port, c.i2pPort);
    p.set_bool(sp::allow_i2p_mixed, false);
    // [iss-10] issue #38: Settings, I2P; libtorrent's defaults (3 and 3) were what every session had until 5.15
    p.set_int(sp::i2p_inbound_length, c.i2pTunnels.inLength);
    p.set_int(sp::i2p_outbound_length, c.i2pTunnels.outLength);
    p.set_int(sp::i2p_inbound_quantity, c.i2pTunnels.inQuantity);
    p.set_int(sp::i2p_outbound_quantity, c.i2pTunnels.outQuantity);
    if (!c.i2pOnly) return;
    p.set_str(sp::listen_interfaces, std::string());
    p.set_str(sp::outgoing_interfaces, std::string());
    // (outgoing TCP stays on: libtorrent looks for no peer at all without it. Its lock is Worker::applyIpFilter())
    for (int off : {sp::enable_dht, sp::enable_lsd, sp::enable_upnp, sp::enable_natpmp, sp::enable_incoming_utp, sp::enable_outgoing_utp,
                    sp::enable_incoming_tcp})
        p.set_bool(off, false);
    p.set_str(sp::dht_bootstrap_nodes, std::string());
    p.set_int(sp::announce_port, 6881);   // I2P trackers want one, nothing listens on it
    // nothing in this session may look like the open one
    p.set_bool(sp::anonymous_mode, true);
    p.set_str(sp::peer_fingerprint, lt::generate_fingerprint("LT", 2, 1, 0, 0));
    p.set_str(sp::user_agent, std::string());
    p.set_str(sp::handshake_client_version, std::string());
    // the second lock for trackers and other web requests: what is not I2P goes to a proxy that does not exist. Not for
    // peers: libtorrent then opens a UDP socket for the proxy and refuses incoming I2P peers
    p.set_int(sp::proxy_type, sp::socks5);
    p.set_str(sp::proxy_hostname, "127.0.0.1");
    p.set_int(sp::proxy_port, 1);
    p.set_str(sp::proxy_username, std::string());
    p.set_str(sp::proxy_password, std::string());
    p.set_bool(sp::proxy_peer_connections, false);
    p.set_bool(sp::proxy_tracker_connections, true);
    p.set_bool(sp::proxy_hostnames, true);
}

void prepareI2p(lt::add_torrent_params &atp, const Config &c, const Record &rec)
{
    if (!c.i2pOnly && rec.i2p != 1) return;
    if (c.i2pOnly) {
        std::vector<std::string> keep;
        for (const std::string &t : atp.trackers)
            if (isI2pTracker(t)) keep.push_back(t);
        atp.trackers = keep;
        atp.tracker_tiers.clear();
        atp.url_seeds.clear();
        atp.peers.clear();
        atp.banned_peers.clear();
        atp.dht_nodes.clear();
        atp.flags |= lt::torrent_flags::i2p_torrent | lt::torrent_flags::disable_dht | lt::torrent_flags::disable_lsd;
        if (rec.takeNothing) atp.flags |= lt::torrent_flags::no_verify_files;   // see Record::takeNothing
    } else {
        atp.flags &= ~lt::torrent_flags::i2p_torrent;   // not "only": clearnet peers as before
    }
    if (atp.ti && atp.ti->priv()) return;   // a private torrent has the trackers it names
    for (const QString &t : c.i2pTrackers) {
        const std::string s = t.trimmed().toStdString();
        if (!isI2pTracker(s) || std::find(atp.trackers.begin(), atp.trackers.end(), s) != atp.trackers.end()) continue;
        atp.tracker_tiers.resize(atp.trackers.size(), 0);
        atp.trackers.push_back(s);
        atp.tracker_tiers.push_back(0);
    }
}

// ------------------------------------------------------------------------------------ the plugin's two sides
BtPlugin *BtPlugin::hiddenSide(const QString &id) const
{
    return m_hidden && m_hidden->m_snap.contains(id) ? m_hidden : nullptr;
}

// [i2p-616] a record "only over I2P" on the disk whose torrent the hidden session does not have (not read at this start)
bool BtPlugin::hiddenRecordUnread(const QString &id) const
{
    return !m_isHidden && !hiddenSide(id) && !m_hiddenLeft.contains(id) && hiddenRecordExists(m_dataDir, id);
}

// The session of the "Only" torrents: made when there is one.
void BtPlugin::makeHiddenSide()
{
    if (m_hidden || m_isHidden || !m_inited) return;
    m_hidden = new BtPlugin(this);
    m_hidden->m_isHidden = true;
    m_hidden->m_switchMinMs = m_switchMinMs;
    m_hidden->m_switchMaxMs = m_switchMaxMs;
    m_hidden->m_sessionEndMs = m_sessionEndMs;
    connect(m_hidden, &NetworkPlugin::uploadChanged, this, &NetworkPlugin::uploadChanged);
    connect(m_hidden, &NetworkPlugin::uploadFinished, this, &NetworkPlugin::uploadFinished);
    connect(m_hidden, &NetworkPlugin::logMessage, this, &NetworkPlugin::logMessage);
    connect(m_hidden, &NetworkPlugin::torrentFilesAnswer, this, &NetworkPlugin::torrentFilesAnswer);   // [parent-files]
    BitTorrentEvents *from = m_hidden->m_events, *to = m_events;
    connect(from, &TorrentEvents::torrentAdded, to, &TorrentEvents::torrentAdded);
    connect(from, &TorrentEvents::torrentMetadata, to, &TorrentEvents::torrentMetadata);
    connect(from, &TorrentEvents::torrentChanged, to, &TorrentEvents::torrentChanged);
    connect(from, &TorrentEvents::torrentPieceFinished, to, &TorrentEvents::torrentPieceFinished);
    connect(from, &TorrentEvents::torrentPieceFailed, to, &TorrentEvents::torrentPieceFailed);
    connect(from, &TorrentEvents::torrentPieceOnDisk, to, &TorrentEvents::torrentPieceOnDisk);
    connect(from, &TorrentEvents::torrentFlushed, to, &TorrentEvents::torrentFlushed);
    connect(from, &TorrentEvents::torrentFinished, to, &TorrentEvents::torrentFinished);
    connect(from, &TorrentEvents::torrentRemoved, to, &TorrentEvents::torrentRemoved);
    connect(from, &TorrentEvents::torrentError, to, &TorrentEvents::torrentError);
    connect(from, &TorrentEvents::torrentStorageMoved, to, &TorrentEvents::torrentStorageMoved);
    connect(from, &TorrentEvents::torrentTrackers, to, &TorrentEvents::torrentTrackers);   // [trk-1]
    connect(from, &TorrentEvents::torrentRenamed, to, &TorrentEvents::torrentRenamed);   // [iss-12]
    PluginContext ctx = m_ctx;
    ctx.dataDir = m_dataDir + QStringLiteral("/i2p");
    m_hidden->init(ctx);
    m_hidden->setStreamCacheDir(m_streamDir);
    if (!m_lastOffline.isEmpty())   // [net-611] the same list and folders as this session
        m_hidden->setOfflineFiles(m_lastOffline);
    if (m_haveShared)
        m_hidden->setSharedFiles(m_lastShared);
    if (m_started) m_hidden->start();
}

QStringList BtPlugin::torrents() const
{
    return m_hidden ? m_order + m_hidden->m_order : m_order;
}

QString BtPlugin::addTorrentI2p(const QString &uri, const QByteArray &torrentFile, const QString &saveDir, bool paused,
                                const QList<int> &wantedFiles, I2pMode mode, QString *error)
{
    if (mode == I2pMode::Only && !m_isHidden) {
        if (uri.trimmed().startsWith(QLatin1String("http"), Qt::CaseInsensitive)) {
            if (error) *error = MX_TR("Only over I2P: a .torrent file is not fetched from the web");
            return QString();
        }
        makeHiddenSide();
        if (!m_hidden) {
            if (error) *error = MX_TR("I2P is not supported");
            return QString();
        }
        const QString id = m_hidden->addTorrent(uri, torrentFile, saveDir, paused, wantedFiles, error);
        if (!id.isEmpty() && m_snap.contains(id)) {   // it is there openly: that one is not turned into a hidden one by adding it
            m_hidden->removeTorrent(id, false);
            if (error) *error = MX_TR("This torrent is in the list already, not limited to I2P");
            return QString();
        }
        return id;
    }
    m_addAlso = mode == I2pMode::Also;
    const QString id = addTorrent(uri, torrentFile, saveDir, paused, wantedFiles, error);
    m_addAlso = false;
    return id;
}

I2pMode BtPlugin::torrentI2pMode(const QString &id) const
{
    if (hiddenSide(id)) return I2pMode::Only;
    return m_also.contains(id) ? I2pMode::Also : I2pMode::Off;
}

bool BtPlugin::setTorrentI2pMode(const QString &id, I2pMode mode)
{
    BtPlugin *hidden = hiddenSide(id);
    if (!hidden && !m_snap.contains(id)) return false;
    if (torrentI2pMode(id) == mode) return true;
    // [i2p-616] issue #70: a torrent that ran openly may become "only" too (the user was told what that cannot undo:
    // what the normal network saw of it can tie it to the I2P address). It leaves the normal network as any other:
    // no "stopped" to its trackers, none of them, no DHT, PEX, LSD, uTP or web seed in the hidden session
    if (!hidden && mode == I2pMode::Only && m_snap.value(id).ranOpenly)
        qCInfo(lcBt) << "torrent" << id.left(8) << "ran openly: made \"only\" all the same";
    if (!hidden && mode != I2pMode::Only) {
        noteAlso(id, mode == I2pMode::Also);
        Worker *w = m_worker;
        const bool also = mode == I2pMode::Also;
        toWorker([w, id, also] { w->setI2pAlso(id, also); });
        return true;
    }
    // to the other session: what libtorrent needs to know is written down, the data stays where it is
    if (!hidden) makeHiddenSide();
    BtPlugin *from = hidden ? hidden : this, *to = hidden ? this : m_hidden;
    if (!to) return false;
    const TorrentSnapshot sn = from->m_snap.value(id);
    if (!sn.seededPath.isEmpty()) return false;   // a library file seeded as a torrent
    if (sn.renaming || from->m_renaming.contains(id)) return false;   // [iss-12] its files are moving: not now
    const QString base = Worker::torrentsDir(from->m_dataDir) + QLatin1Char('/') + id;
    const QByteArray torrent = sn.hasMetadata ? readFile(base + QStringLiteral(".torrent")) : QByteArray();
    const Record old = Record::fromVariant(QJsonDocument::fromJson(readFile(base + QStringLiteral(".json"))).object().toVariantMap());
    lt::add_torrent_params atp;
    lt::error_code ec;
    if (!torrent.isEmpty())
        atp = lt::load_torrent_buffer(lt::span<char const>(torrent.constData(), torrent.size()), ec, lt::load_torrent_limits{});
    if (torrent.isEmpty() || ec) {
        ec.clear();
        const QString uri = old.uri.isEmpty() ? QStringLiteral("magnet:?xt=urn:btih:") + id : old.uri;
        lt::parse_magnet_uri(uri.toStdString(), atp, ec);
    }
    if (ec) return false;
    Record rec;
    rec.uri = old.uri;
    rec.name = sn.origName.isEmpty() ? sn.name : sn.origName;   // [iss-12] the torrent's own name
    rec.savePath = sn.savePath;
    rec.seedPaused = sn.seedPaused;   // [i2p-2] the user paused its seeding: also there (the facade has it at once)
    rec.priority = from->m_prioritySent.contains(id) ? from->m_prioritySent.value(id) : old.priority;   // [i2p-2] see m_prioritySent
    // [trk-1] what the user changed goes along (the hidden session keeps only trackers inside I2P). [flaky-1] The last edit
    // sent to the worker first: the record holds it only once the worker got to it
    rec.trackers = from->m_editsSent.contains(id) ? from->m_editsSent.take(id) : old.trackers;
    rec.names = old.names;         // [iss-12] and the names it gave the files
    rec.namesTo = old.namesTo;
    rec.namesFrom = old.namesFrom;
    rec.namesDecided = old.namesDecided;   // decided once (a magnet link that waits for it: in the other session)
    rec.namesRun = old.namesRun;
    if (sn.paused && rec.namesRun)   // [i2p-2] paused just now: the record has the run state from before it (it runs at the next start)
        rec.namesRun = 3;
    rec.wantFiles = old.wantFiles;
    rec.startAfter = QDateTime::currentMSecsSinceEpoch() + m_switchMinMs
                     + QRandomGenerator::system()->bounded(qMax(1, m_switchMaxMs - m_switchMinMs));
    QList<int> wanted;
    bool all = true;
    for (int i = 0; i < sn.files.size(); ++i) {
        if (sn.files.at(i).priority > 0) wanted << i;
        else all = false;
    }
    if (from->m_wantedSent.contains(id)) {   // [i2p-2] see m_wantedSent
        wanted = from->m_wantedSent.value(id);
        all = true;
        for (int i = 0; i < sn.files.size(); ++i)
            all = all && wanted.contains(i);
        rec.wantFiles = all ? QList<int>() : wanted;   // a magnet link held for its names: given when they are decided
    }
    if (all) wanted.clear();
    atp.flags = sn.paused ? (lt::torrent_flags::default_flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed
                          : (lt::torrent_flags::default_flags | lt::torrent_flags::auto_managed) & ~lt::torrent_flags::paused;
    if (sn.finished && all && atp.ti) atp.flags |= lt::torrent_flags::seed_mode;   // complete: not read again as a whole
    if (!hidden) {   // the hidden record is on the disk before the open one goes: after a crash the open session finds it and keeps away
        Record first = rec;
        first.id = id;
        first.added = old.added;
        const QString there = Worker::torrentsDir(m_hidden->m_dataDir) + QLatin1Char('/') + id;
        QDir().mkpath(Worker::torrentsDir(m_hidden->m_dataDir));
        if ((!torrent.isEmpty() && !writeFileAtomic(there + QStringLiteral(".torrent"), torrent))
            || !writeFileAtomic(there + QStringLiteral(".json"), QJsonDocument(QJsonObject::fromVariantMap(first.toVariant())).toJson()))
            return false;
    }
    qCInfo(lcBt) << "torrent" << id.left(8) << (hidden ? "leaves" : "is now only used over") << "I2P";
    noteAlso(id, false);
    from->m_moving.insert(id);
    const bool userPaused = from->m_pausedHere.contains(id);   // [i2p-2]
    from->removeTorrent(id, false);
    to->m_addAlso = mode == I2pMode::Also;
    to->m_addHeld = true;   // until the other session has closed the files
    QString err;
    const QString got = to->addParams(std::make_shared<lt::add_torrent_params>(std::move(atp)), rec, torrent, wanted, &err);
    to->m_addHeld = to->m_addAlso = false;
    if (!got.isEmpty() && userPaused)   // [i2p-2] the user's pause goes along
        to->m_pausedHere.insert(id);
    return !got.isEmpty();
}

// The session has the SAM bridge while a torrent uses it and I2P is ready.
void BtPlugin::applyI2pConfig()
{
    m_cfg.i2pOnly = m_isHidden;
    m_cfg.i2pHost.clear();
    m_cfg.i2pPort = 0;
    m_cfg.i2pTrackers = m_ctx.settings ? m_ctx.settings->sl(keys::i2p::Trackers) : QStringList();
    m_cfg.i2pTunnels = m_ctx.i2p ? m_ctx.i2p->tunnels() : I2pTunnels::fromSettings(m_ctx.settings);   // [iss-10]
    if (m_isHidden) {
        m_cfg.extraTrackers.clear();
        m_cfg.autoTrackers.clear();   // [iss-4] never for a torrent only over I2P (they would be asked over I2P)
        m_cfg.webSeeds = m_cfg.dht = m_cfg.lsd = false;
        m_cfg.pex = true;      // between I2P peers only
        m_cfg.announcePort = 0;
    }
    if (!m_ctx.i2p || !m_ctx.i2p->ready() || (!m_isHidden && m_also.isEmpty())) return;
    m_cfg.i2pHost = m_ctx.i2p->samHost();
    m_cfg.i2pPort = m_ctx.i2p->samPort();
}

void BtPlugin::noteAlso(const QString &id, bool also)
{
    const bool had = m_also.isEmpty();
    if (also) m_also.insert(id);
    else m_also.remove(id);
    if (had != m_also.isEmpty()) m_cfgTimer.start();
}

// An "Only" torrent waits while there is no I2P: say so instead of "Finding sources".
void BtPlugin::showI2pWait(TorrentSnapshot &s) const
{
    s.i2pMode = m_isHidden ? 2 : m_also.contains(s.id) ? 1 : 0;
    if (!m_isHidden || s.paused || s.finished || s.state == TransferState::Verifying || (m_ctx.i2p && m_ctx.i2p->ready())) return;
    s.state = TransferState::FindingSources;
    s.statusText = m_ctx.i2p ? m_ctx.i2p->waitingText() : MX_TR("Waiting for I2P");
}

} // namespace bt
} // namespace mx
