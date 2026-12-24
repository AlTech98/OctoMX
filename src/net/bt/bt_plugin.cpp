// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: BitTorrent plugin facade (main thread side).
#include "bt_plugin_impl.h"
#include "mx/seed_limit.h"
#include "bt_rename.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QHash>
#include <QtCore/QScopeGuard>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <functional>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/hasher.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/torrent_info.hpp>

#include "mx/background.h"
#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"

namespace mx {

NetworkPlugin *createBitTorrentPlugin(QObject *parent)
{
    return new bt::BtPlugin(parent);
}

namespace bt {

namespace {
constexpr qint64 kMaxTorrentFile = 32 * 1024 * 1024;

QString canonicalPath(const QString &path)
{
    const QFileInfo fi(path);
    const QString c = fi.canonicalFilePath();
    return c.isEmpty() ? QDir::cleanPath(fi.absoluteFilePath()) : c;
}
} // namespace

BtPlugin::BtPlugin(QObject *parent) : NetworkPlugin(parent)
{
    m_events = new BitTorrentEvents(this);
    m_status.net = Net::BitTorrent;
    m_status.state = ConnState::Disconnected;
    m_status.statusText = MX_TT("Offline");
    m_clock.start();
    m_hashPool.setMaxThreadCount(1);
    m_libraryPool.setMaxThreadCount(1);
    m_changedTimer.setInterval(250);
    connect(&m_changedTimer, &QTimer::timeout, this, &BtPlugin::flushChanged);
    m_cfgTimer.setSingleShot(true);
    m_cfgTimer.setInterval(300);
    connect(&m_cfgTimer, &QTimer::timeout, this, &BtPlugin::reloadConfig);
    m_rateTimer.setInterval(200);   // [bw-2] the budget moves every 100 ms (was polled once a second)
    connect(&m_rateTimer, &QTimer::timeout, this, &BtPlugin::pollRates);
    m_orphanTimer.setInterval(1000);   // [ask-612] names held while no download holds them
    connect(&m_orphanTimer, &QTimer::timeout, this, &BtPlugin::checkOrphans);
}

BtPlugin::~BtPlugin()
{
    delete m_hidden;   // [i2p-1] while the rest is still there
    m_cancelHashing->store(true);
    if (m_gate)
        m_gate->cancel(*m_gateJob);
    m_hashPool.waitForDone();
    m_libraryPool.waitForDone();
    if (m_worker) {
        Worker *w = m_worker;
        m_worker = nullptr;
        const int endMs = m_sessionEndMs;
        QMetaObject::invokeMethod(w, [w, endMs] {
            w->teardown(3000, endMs);
            delete w;
        }, Qt::BlockingQueuedConnection);
    }
    if (m_thread) {
        m_thread->quit();
        m_thread->wait();
        delete m_thread;
    }
}

template <typename F> void BtPlugin::toWorkerBlocking(F &&fn)
{
    if (m_worker)
        QMetaObject::invokeMethod(m_worker, std::forward<F>(fn), Qt::BlockingQueuedConnection);
}

// ------------------------------------------------------------------------------------------------ lifecycle
void BtPlugin::init(const PluginContext &ctx)
{
    if (m_inited)
        return;
    m_ctx = ctx;
    m_gate = ctx.library ? ctx.library->hashGate() : nullptr;   // [lt-1]
    m_dataDir = !ctx.dataDir.isEmpty() ? ctx.dataDir : ctx.profileDir + QStringLiteral("/bt");
    QDir().mkpath(m_dataDir);
    m_cfg = Config::fromSettings(ctx.settings);
    applyCtxToConfig();
    const QString ca = setupCaBundle();
    qCInfo(lcBt) << "HTTPS tracker CA source:" << (ca.isEmpty() ? QStringLiteral("(none found)") : userText(ca));
    loadNodes();

    m_thread = new QThread;
    m_thread->setObjectName(QStringLiteral("mx.bt.session"));
    m_worker = new Worker(this, this, m_dataDir);
    m_worker->setProfileClock(ctx.profileClock);   // [audit-611]
    m_worker->setHeldKnown(ctx.library != nullptr);   // [mine-614b] from the start, before its first list
    m_worker->moveToThread(m_thread);
    m_thread->start();
    Worker *w = m_worker;
    const Config cfg = m_cfg;
    const QStringList nodes = m_userNodes, trackers = m_userTrackers;
    m_inited = true;
    if (ctx.i2p)   // [i2p-1]
        connect(ctx.i2p, &I2p::changed, this, [this] {
            if (m_isHidden || !m_also.isEmpty())
                m_cfgTimer.start();
            if (m_isHidden)
                for (auto it = m_snap.begin(); it != m_snap.end(); ++it) {
                    showI2pWait(*it);
                    noteChanged(it.key());
                }
        });
    toWorkerBlocking([w, cfg, nodes, trackers] { w->init(cfg, nodes, trackers); });
    // deliver the restored torrents now, so torrents()/snapshot() are valid when init() returns
    m_restoring = true;
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
    m_restoring = false;

    if (ctx.settings) {
        connect(ctx.settings, &Settings::changed, this, [this](const QString &key, const QVariant &) {
            if (key.startsWith(QLatin1String("bt/")) || key.startsWith(QLatin1String("connection/"))
                || key.startsWith(QLatin1String("bandwidth/")))
                m_cfgTimer.start();
            if (key == keys::bt::SeedLibrary && m_haveShared)   // [net-3] on: seed them; off: stop at once
                QTimer::singleShot(0, this, [this] { setSharedFiles(m_lastShared); });
        });
    }
    m_changedTimer.start();
    m_rateTimer.start();
    pollRates();
    if (!QDir(Worker::torrentsDir(m_dataDir + QStringLiteral("/i2p"))).isEmpty())   // [i2p-1]
        makeHiddenSide();
}

void BtPlugin::start()
{
    if (!m_inited || m_started)
        return;
    m_started = true;
    m_cfg = Config::fromSettings(m_ctx.settings);
    applyCtxToConfig();
    Worker *w = m_worker;
    const Config cfg = m_cfg;
    toWorker([w, cfg] { w->goOnline(cfg); });
    m_status.state = ConnState::Connecting;
    m_status.statusText = MX_TT("Starting...");
    emit statusChanged(m_status);
    if (m_hidden)
        m_hidden->start();
}

void BtPlugin::stop()
{
    if (m_hidden)
        m_hidden->stop();
    if (!m_started)
        return;
    flushPrivateOrigins();   // [seed-611] the notes and the removals that wait for them, before the session stops
    failAllProbes(MX_TR("BitTorrent was stopped."));   // [parent-files]
    m_started = false;
    Worker *w = m_worker;
    // [safe-1] every torrent's resume data, as long as it takes (a last resort of 2 minutes for a
    // hung disk); 3 s after "Close now"
    const int wait = m_quitHurry ? 3000 : 120000;
    toWorkerBlocking([w, wait] { w->goOffline(wait); });
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
    m_map = NetworkMap();   // [maps-1]
}

void BtPlugin::prepareStop(bool closeNow)
{
    if (m_hidden) m_hidden->prepareStop(closeNow);
    if (closeNow) m_quitHurry = true;
    if (!m_started || m_quitPrepared || closeNow) return;
    m_quitPrepared = true;
    Worker *w = m_worker;
    if (w) w->armQuitSaving();
    toWorker([w] { w->beginOffline(); });
}

// [iss-11] estimates: a connected peer with its buffers in libtorrent ~40 KB, a torrent's record and
// state ~8 KB plus its piece hashes (20 bytes a piece)
QList<MemoryUse> BtPlugin::memoryUse() const
{
    qint64 torrents = 0, peers = 0, pieces = 0, seeds = 0;
    for (const BtPlugin *side : {static_cast<const BtPlugin *>(this), static_cast<const BtPlugin *>(m_hidden)}) {
        if (!side) continue;
        torrents += side->m_snap.size();
        seeds += side->m_seedTi.size();
        for (const TorrentSnapshot &t : side->m_snap) {
            peers += t.seeds + t.peers;
            pieces += t.numPieces;
        }
    }
    return {{QStringLiteral("BitTorrent torrents"), torrents, torrents * 8192 + pieces * 20},
            {QStringLiteral("BitTorrent library seeds"), seeds, 0},
            {QStringLiteral("BitTorrent peers"), peers, peers * 40 * 1024}};
}

bool BtPlugin::savePending() const
{
    return (m_hidden && m_hidden->savePending()) || (m_worker && m_quitPrepared && m_worker->quitSaving());
}

void BtPlugin::applyCtxToConfig()
{
    if (!m_ctx.clientName.isEmpty())
        m_cfg.clientName = m_ctx.clientName;
    if (!m_ctx.clientVersion.isEmpty())
        m_cfg.clientVersion = m_ctx.clientVersion;
    m_cfg.coreMapsPorts = m_ctx.coreMapsPorts;
    m_cfg.announcePort = m_announcePort;
    applyI2pConfig();   // [i2p-1]
}

// [diag-1] the core's port mapper forwarded (or lost) one of our ports: trackers and the DHT must
// get the external port when the router gave a different one
void BtPlugin::portMappingChanged(const PortMapping &m)
{
    if (m.proto != QLatin1String("TCP")) return;
    const int want = (m.result == PortMapping::Mapped && m.externalPort > 0 && m.externalPort != m.internalPort) ? m.externalPort : 0;
    if (want == m_announcePort) return;
    m_announcePort = want;
    qCInfo(lcBt) << "announcing port" << (want ? want : m.internalPort) << "(router mapping: internal" << m.internalPort
                 << "external" << m.externalPort << ")";
    if (m_inited) reloadConfig();
}

void BtPlugin::recheckConnectivity()
{
    for (const QString &id : m_order) reannounce(id);
}

void BtPlugin::wDiag(const QHash<QString, TorrentDiag> &torrents, const PluginDiagnostics &session)
{
    m_torrentDiag = torrents;
    m_sessionDiag = session;
    if (!m_started) m_sessionDiag.bindings.clear();
}

void BtPlugin::reloadConfig()
{
    const QStringList oldNodes = m_cfg.bootstrapNodes;
    m_cfg = Config::fromSettings(m_ctx.settings);
    applyCtxToConfig();
    Worker *w = m_worker;
    const Config cfg = m_cfg;
    toWorker([w, cfg] { w->applyConfig(cfg); });
    if (oldNodes != m_cfg.bootstrapNodes)
        emit serversChanged();
    pollRates();
}

void BtPlugin::pollRates()
{
    if (m_manualRates || !m_inited)
        return;
    int d = 0, u = 0;
    if (m_ctx.limiter) {
        d = m_ctx.limiter->budgetBps(RateLimiter::Down, Net::BitTorrent);
        u = m_ctx.limiter->budgetBps(RateLimiter::Up, Net::BitTorrent);
    }   // without a limiter (tests, tools): unlimited unless setRateLimits() is used
    if (m_isHidden)   // [i2p-1] the other side divides the budget
        return;
    if (m_hidden) {
        m_hidden->setRateLimits(splitBudget(d, 0), splitBudget(u, 1));
        d = d > 0 ? qMax(1024, d - m_hidden->m_appliedDown) : 0;
        u = u > 0 ? qMax(1024, u - m_hidden->m_appliedUp) : 0;
    }
    if (d == m_appliedDown && u == m_appliedUp)
        return;
    m_appliedDown = d;
    m_appliedUp = u;
    Worker *w = m_worker;
    toWorker([w, d, u] { w->setRateLimits(d, u); });
}

// [i2p-1] the part of the BitTorrent budget the I2P session gets: what it uses and a bit more, at most
// half while the normal session wants more than its part too
int BtPlugin::splitBudget(int budget, int dir) const
{
    if (budget <= 0)
        return 0;
    auto rate = [dir](const BtPlugin *p) { return dir ? p->m_status.rateUpBps : p->m_status.rateDownBps; };
    const int other = dir ? m_appliedUp : m_appliedDown;
    const bool otherWants = other > 0 && rate(this) > other * 0.9;
    return qBound(budget / 16, int(qMin<qint64>(qint64(rate(m_hidden)) * 5 / 4 + 4096, budget)), otherWants ? budget / 2 : budget * 15 / 16);
}

void BtPlugin::setRateLimits(int downBps, int upBps)
{
    m_manualRates = true;
    downBps = qMax(0, downBps);
    upBps = qMax(0, upBps);
    if (downBps == m_appliedDown && upBps == m_appliedUp)
        return;
    m_appliedDown = downBps;
    m_appliedUp = upBps;
    Worker *w = m_worker;
    toWorker([w, downBps, upBps] { w->setRateLimits(downBps, upBps); });
}

// ------------------------------------------------------------------------------------------------ servers
void BtPlugin::loadNodes()
{
    const QJsonObject o = QJsonDocument::fromJson(readFile(m_dataDir + QStringLiteral("/nodes.json"))).object();
    m_userNodes.clear();
    m_userTrackers.clear();
    for (const QJsonValue &v : o.value(QStringLiteral("nodes")).toArray())
        m_userNodes << v.toString();
    for (const QJsonValue &v : o.value(QStringLiteral("trackers")).toArray())
        m_userTrackers << v.toString();
}

void BtPlugin::saveNodes()
{
    QJsonObject o;
    o.insert(QStringLiteral("nodes"), QJsonArray::fromStringList(m_userNodes));
    o.insert(QStringLiteral("trackers"), QJsonArray::fromStringList(m_userTrackers));
    writeFileAtomic(m_dataDir + QStringLiteral("/nodes.json"), QJsonDocument(o).toJson());
}

QList<ServerEntry> BtPlugin::servers() const
{
    QList<ServerEntry> out;
    const ConnState dhtState = !m_started || !m_cfg.dht ? ConnState::Disconnected
                               : m_status.peers > 0     ? ConnState::Connected
                                                        : ConnState::Connecting;
    auto add = [&](const QString &addr, const TypedText &desc, bool isStatic, ConnState st) {
        ServerEntry e;
        e.net = Net::BitTorrent;
        e.id = addr;
        e.address = addr;
        QString host;
        int port = 0;
        e.name = parseHostPort(addr, &host, &port, 6881) ? host : addr;
        e.state = st;
        e.description = desc;
        e.ownDescription = true;   // [lang-1]
        e.isStatic = isStatic;
        // [core-5] a DHT row counts nodes, not users
        if (st == ConnState::Connected && !addr.contains(QLatin1String("://"))) {
            e.nodes = m_status.peers;
            e.description = MX_TT("%1, %2").arg(desc).arg(typedNoun(m_status.peers, MX_TR("node")));
        }
        out << e;
    };
    for (const QString &n : m_cfg.bootstrapNodes)
        add(n, MX_TT("DHT bootstrap router"), false, dhtState);
    for (const QString &n : m_userNodes)
        add(n, MX_TT("DHT node (user-added)"), true, dhtState);
    for (const QString &t : m_userTrackers)
        add(t, MX_TT("Tracker (added to all public torrents)"), true,
            m_started ? ConnState::Connected : ConnState::Disconnected);
    return out;
}

void BtPlugin::addServer(const QString &address, const QString &name)
{
    Q_UNUSED(name)
    const QString a = address.trimmed();
    if (a.startsWith(QLatin1String("udp://")) || a.startsWith(QLatin1String("http://"))
        || a.startsWith(QLatin1String("https://"))) {
        if (m_userTrackers.contains(a))
            return;
        m_userTrackers << a;
    } else {
        QString host;
        int port = 0;
        if (!parseHostPort(a, &host, &port, 6881))
            return;
        const QString norm = endpointString(host, port);
        if (m_userNodes.contains(norm) || m_cfg.bootstrapNodes.contains(norm))
            return;
        m_userNodes << norm;
        Worker *w = m_worker;
        toWorker([w, host, port] { w->addDhtNode(host, port); });
    }
    saveNodes();
    Worker *w = m_worker;
    const QStringList nodes = m_userNodes, trackers = m_userTrackers;
    toWorker([w, nodes, trackers] { w->setUserNodes(nodes, trackers); });
    emit serversChanged();
}

void BtPlugin::removeServer(const QString &id)
{
    if (m_userNodes.removeAll(id) || m_userTrackers.removeAll(id)) {
        saveNodes();
        Worker *w = m_worker;
        const QStringList nodes = m_userNodes, trackers = m_userTrackers;
        toWorker([w, nodes, trackers] { w->setUserNodes(nodes, trackers); });
        emit serversChanged();
        return;
    }
    if (m_cfg.bootstrapNodes.contains(id) && m_ctx.settings) {
        QStringList l = m_cfg.bootstrapNodes;
        l.removeAll(id);
        m_ctx.settings->setValue(QString(keys::bt::DhtBootstrapNodes), l);
        m_cfg.bootstrapNodes = l;
        emit serversChanged();
    }
}

void BtPlugin::connectServer(const QString &id)
{
    QString host;
    int port = 0;
    if (!parseHostPort(id, &host, &port, 6881))
        return;
    Worker *w = m_worker;
    toWorker([w, host, port] { w->addDhtNode(host, port); });
}

// [pubview] one torrent's state as the snapshot and the diagnostics of the session tell it. kind: BtOwnTorrent (a
// torrent the user added) or BtLibrarySeed (a shared file's own torrent, only OctoMX users know it). A tracker whose
// last announce succeeded is the only reply the diagnostics count: Confirmed by those trackers; else, with the DHT
// running, Sent (libtorrent announces to the DHT, the replies are not counted); else, seeding, InOurList; NotKnown
// only for the user's torrent that is not finished; args: the peers connected now
PublishInfo BtPlugin::torrentInfo(const BtPlugin *side, const QString &id, PublishReason kind) const
{
    const TorrentSnapshot sn = side->m_snap.value(id);
    if (sn.id.isEmpty())
        return PublishInfo::make(Net::BitTorrent, PublishState::NotPossible, PublishReason::BtNotInSession);
    if (sn.seedPaused)
        return PublishInfo::make(Net::BitTorrent, PublishState::NotPossible, PublishReason::BtSeedingPaused);
    if (!sn.notSeeding.isEmpty()) {   // the worker's words (seed limit, Keep seeding off, no longer shared)
        PublishInfo i = PublishInfo::make(Net::BitTorrent, PublishState::NotPossible, PublishReason::BtNotSeeding);
        i.args << sn.notSeeding;
        return i;
    }
    if (sn.paused)
        return PublishInfo::make(Net::BitTorrent, PublishState::NotPossible, PublishReason::BtTorrentPaused);
    const TorrentDiag dg = side->m_torrentDiag.value(id);
    if (dg.valid && dg.paused)
        return PublishInfo::make(Net::BitTorrent, PublishState::NotPossible, PublishReason::BtTorrentPaused);
    if (dg.valid && dg.queued)
        return PublishInfo::make(Net::BitTorrent, PublishState::Waiting, PublishReason::BtQueued);
    int working = 0, contacted = 0;
    for (const TrackerDiag &t : dg.trackers) {
        contacted += t.contacted;
        working += t.working;
    }
    PublishInfo i = PublishInfo::make(Net::BitTorrent, PublishState::NotKnown, kind);
    i.args << (sn.seeds + sn.peers);
    if (sn.files.size() == 1 && sn.uploadedBytes > 0)   // the torrent's count is this file's only for one file
        i.evidence.bytesUploaded = sn.uploadedBytes;
    if (working > 0) {
        i.state = PublishState::Confirmed;
        i.confirmedBy = working;
        i.outOf = contacted;
    } else if (dg.valid && dg.dhtEnabled && dg.dhtNodes > 0) {
        i.state = PublishState::Sent;
    } else if (dg.valid && dg.dhtEnabled) {
        i.state = PublishState::Waiting;   // the DHT has no nodes yet
        i.reason = PublishReason::BtNoDhtNodes;
        i.args.clear();
    } else if (kind == PublishReason::BtLibrarySeed || sn.finished) {
        // seeded in the session, no announce we know of: whoever has its hash connects ([pubview] part 4: the
        // user's own torrent too, so Shared Files and the Network column of Transfers agree)
        i.state = PublishState::InOurList;
    }
    return i;
}

// [pubview] a shared file is offered on BitTorrent by a torrent of the user's (a finished download, its file in a
// shared folder) or by its own library seed (bt/seedLibrary): the torrent's state; else why not
PublishInfo BtPlugin::publishInfo(const SharedFile &f) const
{
    buildOwnFiles();   // [seed-611] bt_norow.cpp
    const QString c = m_canon.value(f.path);
    QString own = m_ownFiles.value(QDir::cleanPath(f.path));
    if (own.isEmpty() && !c.isEmpty()) own = m_ownFiles.value(c);
    // [mine-614] a file of such a torrent that is not wanted now but complete in it (every piece that touches it had):
    // the torrent serves its pieces (libtorrent serves what it has, whatever the priority), so the column says the
    // torrent's state, not "seeding of shared files is off". At the size the torrent knows only
    if (own.isEmpty()) {
        for (const QString &k : {QDir::cleanPath(f.path), c})
            if (!k.isEmpty() && m_heldFiles.contains(k) && m_heldSizes.value(k, -1) == f.size) {
                own = m_heldFiles.value(k);
                break;
            }
    }
    if (!own.isEmpty()) {
        const BtPlugin *side = m_hidden && hiddenSide(own) ? m_hidden : this;
        const TorrentSnapshot sn = side->m_snap.value(own);
        // [seed-611] another file of its torrent left the list: the torrent seeds with all of its shared files or not
        if (!sn.unsharedFile.isEmpty() && sn.unsharedFile != c && sn.unsharedFile != QDir::cleanPath(f.path)) {
            // [net-611] G4 that file lies in a folder switched off for BitTorrent
            PublishInfo i = PublishInfo::make(Net::BitTorrent, PublishState::NotPossible,
                                              offByFolder(sn.unsharedFile) ? PublishReason::BtOtherFileFolderOff : PublishReason::BtOtherFileUnshared);
            i.args << QFileInfo(sn.unsharedFile).fileName();
            return i;
        }
        return torrentInfo(side, own, sn.noRow ? PublishReason::BtKeptTorrent : PublishReason::BtOwnTorrent);
    }
    if (c.isEmpty())   // not in the last list the library gave
        return PublishInfo::make(Net::BitTorrent, PublishState::NotKnown);
    if (m_seeds.hasPath(c))
        return torrentInfo(this, m_seeds.idOf(c), PublishReason::BtLibrarySeed);
    if (m_hashing.contains(c))
        return PublishInfo::make(Net::BitTorrent, PublishState::Waiting, PublishReason::BtHashingForTorrent);
    if (m_libraryDupes.contains(c))
        return PublishInfo::make(Net::BitTorrent, PublishState::NotPossible, PublishReason::BtDuplicateOfDownload);
    if (const auto e = m_endedWithRow.constFind(c); e != m_endedWithRow.cend()) {   // [seed-611] step 2
        PublishInfo i = PublishInfo::make(Net::BitTorrent, PublishState::NotPossible, PublishReason::BtEndedWithRow);
        i.args << e->other << e->folderOff;
        return i;
    }
    if (!m_seedWanted.contains(c))
        return PublishInfo::make(Net::BitTorrent, PublishState::Off, PublishReason::BtLibrarySeedingOff);
    return PublishInfo::make(Net::BitTorrent, PublishState::NotKnown);
}

void BtPlugin::setSharedFiles(const QList<SharedFile> &files)
{
    m_lastShared = files;
    m_haveShared = true;
    // [net-611] the torrents "only over I2P" follow the same list and the same folders: a file unshared or switched off
    // stops them too (before 6.11 that session got no list). It never seeds the library: that is the open session's
    if (m_hidden)
        m_hidden->setSharedFiles(files);
    const bool seedLibrary = !m_isHidden && m_ctx.settings && m_ctx.settings->value(QString(keys::bt::SeedLibrary)).toBool();
    // [net-611] G4 the library's choices, each folder also as its canonical path: the worker judges canonical paths,
    // and a torrent's files that the library does not list (not shared, or not read yet) too
    m_nets = FolderNets();
    if (m_ctx.library) {
        const FolderNets nets = m_ctx.library->folderNets();
        for (const QString &f : nets.folders()) {
            m_nets.put(f, nets.choiceOf(f));
            if (const QString c = QFileInfo(f).canonicalFilePath(); !c.isEmpty() && c != f && nets.choiceOf(c).isEmpty())
                m_nets.put(c, nets.choiceOf(f));
        }
    }
    QSet<QString> paths;
    QHash<QString, QString> canon;   // [hash-1] the disk is asked once per file, not for every file at every push
    for (const SharedFile &f : files)
        if (f.size > 0) {
            const QString c = *canon.insert(f.path, m_canon.contains(f.path) ? m_canon.value(f.path) : canonicalPath(f.path));
            if (!offByFolder(c) && !offByFolder(f.path))   // [net-611] G4 (the core leaves them out already: G1)
                paths.insert(c);
        }
    m_canon.swap(canon);
    m_sharedCanon = paths;   // [seed-611]
    ownFilesChanged();      // [seed-611] made again from the snapshots of now
    QHash<QString, qint64> sizeOf;   // [seed-611] canonical path -> size, as the library gives it
    for (const SharedFile &f : files)
        if (f.size > 0)
            sizeOf.insert(m_canon.value(f.path), f.size);
    sweepPrivateOrigins(sizeOf);  // [seed-611]
    sweepEndedWithRow();          // [seed-611] step 2
    // [net-3] a library file seeded as a torrent that is no longer shared (or every one of them, with
    // bt/seedLibrary off) stops being offered at once: its peers' rows end with the reason, the torrent
    // goes; a file still being hashed for it is dropped when the hash is done
    // [iss-47] B6 one whose folder is offline stays: the worker pauses it until the file is back in the list
    QList<QPair<QString, QString>> drop;
    QSet<QString> offlineSeeds;
    QList<QPair<QString, QString>> offered;   // [seed-611] its file is offered with the torrent it came from
    m_seeds.forEach([&](const QString &path, const QString &id) {
        if (!seedLibrary || (!paths.contains(path) && !m_offline.contains(path)))
            drop << qMakePair(path, id);
        else if (!paths.contains(path))
            offlineSeeds.insert(id);
        else if (offeredByOrigin(path, sizeOf.value(path, -1)))
            offered << qMakePair(path, id);
    });
    const TypedText why = seedLibrary ? MX_TT("Stopped: the file is no longer shared")
                                      : MX_TT("Stopped: shared files are not offered on BitTorrent any more");
    for (const auto &d : std::as_const(drop)) {
        //: Uploads: why an upload ended; the user switched this network off for the folder of the file in Shared Files
        const TypedText reason = seedLibrary && offByFolder(d.first) ? MX_TT("Stopped: its folder is switched off for this network") : why;   // [net-611] G4
        qCInfo(lcBt) << "not seeding" << userText(d.first) << "any more:" << reason.logged();
        Worker *w = m_worker;
        const QString id = d.second;
        toWorker([w, id, reason] { w->endUploads(id, reason); });
        removeTorrent(id, false);
    }
    for (const auto &d : std::as_const(offered)) {   // [seed-611] one an earlier version made beside the original
        qCInfo(lcBt) << "not seeding" << userText(d.first) << "as a torrent of its own any more: it is offered with the torrent it came from";
        Worker *w = m_worker;
        const QString id = d.second;
        //: Uploads, BitTorrent: why an upload ended; the shared file was also seeded as a torrent OctoMX made of it,
        //: and is now offered only with the torrent it was downloaded with
        toWorker([w, id] { w->endUploads(id, MX_TT("Stopped: the file is offered with the torrent it came from")); });
        removeTorrent(id, false);
    }
    // [seed-611] a torrent without its row with a file in a shared folder that is away waits for it, as a library seed
    for (auto it = m_snap.cbegin(); it != m_snap.cend(); ++it) {
        if (!it->noRow || m_offline.isEmpty())
            continue;
        const QDir dir(it->savePath);
        for (const TorrentFile &tf : it->files)
            if ((tf.priority > 0 || (tf.size > 0 && tf.done >= tf.size && !padFile(tf)))   // [mine-614b] one it has whole is served too
                && m_offline.contains(QDir::cleanPath(dir.filePath(QDir::fromNativeSeparators(tf.path))))) {
                offlineSeeds.insert(it.key());
                break;
            }
    }
    m_seedWanted = seedLibrary ? paths : QSet<QString>();
    for (auto it = m_libraryDupes.begin(); it != m_libraryDupes.end();)   // the download went, or its file
        it = paths.contains(it.key()) && m_snap.contains(it.value()) ? std::next(it) : m_libraryDupes.erase(it);
    // [mine-614b] the files of its torrents that are out of the list because a download of OctoMX holds them (it may
    // write into them): the library says so, at the same moment as the list (both are read on this thread, from one
    // state of it). Those are not unshared: the worker does not stop a torrent for them
    QSet<QString> held;
    if (m_ctx.library) {
        for (auto it = m_snap.cbegin(); it != m_snap.cend(); ++it) {
            if (!it->seededPath.isEmpty() || !it->hasMetadata)
                continue;
            const QDir dir(it->savePath);
            for (const TorrentFile &tf : it->files) {
                if (tf.size <= 0 || padFile(tf) || (tf.priority <= 0 && tf.done < tf.size))
                    continue;
                const QString p = QDir::cleanPath(dir.filePath(QDir::fromNativeSeparators(tf.path)));
                if (!m_ctx.library->heldForDownload(p))   // held, and shared by the user's rules
                    continue;
                const QString c = canonicalPath(p);
                if (offByFolder(p) || offByFolder(c))   // the user switched BitTorrent off for its folder: not held
                    continue;
                if (!c.isEmpty() && !paths.contains(c))
                    held.insert(c);
            }
        }
    }
    // finished downloads whose shared files left the list stop seeding (the worker knows their files)
    {
        Worker *w = m_worker;
        toWorker([w, paths, offlineSeeds, nets = m_nets, held, known = m_ctx.library != nullptr] {
            w->applySharing(paths, offlineSeeds, nets, held, known);
        });
    }
    if (!seedLibrary)
        return;
    if (m_privateFrozen) {   // [seed-611] which files came from private torrents cannot be told now
        qCWarning(lcBt) << "no shared file is seeded as a torrent of OctoMX: the files of private torrents cannot be read";
        return;
    }
    for (const SharedFile &f : files) {
        if (f.size <= 0)
            continue;
        const QString c = m_canon.value(f.path);
        if (m_seeds.hasPath(c) || m_hashing.contains(c) || m_libraryDupes.contains(c))
            continue;
        if (offeredByOrigin(c, f.size, f.path))   // [seed-611] with the torrent it came from, or a private torrent's
            continue;
        QString err;
        startSeed(f.path, &err, true);
    }
}

// [iss-47] audit point 4: kept for torrentTrace(); a torrent that went takes its trace along
void BtPlugin::wTraces(const QHash<QString, TorrentTrace> &traces)
{
    for (auto it = traces.cbegin(); it != traces.cend(); ++it)
        if (m_snap.contains(it.key()))
            m_traces.insert(it.key(), it.value());
}

// [iss-47] B6 the library's offline files (their folder is not there), before the list that leaves them out: in the
// spelling of the list that had them (the disk cannot be asked for the real path of a file that is not there)
void BtPlugin::setOfflineFiles(const QStringList &paths)
{
    m_lastOffline = paths;   // [net-611] for the session of the torrents only over I2P, also one made later
    if (m_hidden)
        m_hidden->setOfflineFiles(paths);
    QSet<QString> now;
    for (const QString &p : paths)
        now.insert(m_canon.contains(p) ? m_canon.value(p) : canonicalPath(p));
    if (now.size() != m_offline.size())
        qCInfo(lcBt) << "shared files offline:" << now.size();
    m_offline.swap(now);
}

void BtPlugin::cancelUpload(const QString &uploadId)
{
    // "bt:<infohash>/<n>:<ip:port>"
    const QString ep = uploadId.section(QLatin1Char(':'), 2);
    QString host;
    int port = 0;
    if (parseHostPort(ep, &host, &port, 0)) {
        Worker *w = m_worker;
        toWorker([w, host] { w->banPeerAddress(host); });
    }
    emit uploadFinished(uploadId);
}

// ------------------------------------------------------------------------------------------------ adding
QString BtPlugin::defaultSaveDir() const
{
    QString d;
    if (m_ctx.settings)
        d = m_ctx.settings->value(QString(keys::transfers::IncomingDir)).toString();
    if (d.isEmpty())
        d = m_ctx.profileDir.isEmpty() ? m_dataDir + QStringLiteral("/downloads") : m_ctx.profileDir + QStringLiteral("/downloads");
    return d;
}

QString BtPlugin::addTorrent(const QString &uri, const QByteArray &torrentFile, const QString &saveDir, bool paused,
                             const QList<int> &wantedFiles, QString *error)
{
    auto fail = [&](const QString &e) {
        if (error)
            *error = e;
        return QString();
    };
    if (!m_inited)
        return fail(MX_TR("BitTorrent plugin not initialised"));
    auto atp = std::make_shared<lt::add_torrent_params>();
    Record rec;
    rec.savePath = QDir::cleanPath(saveDir.isEmpty() ? defaultSaveDir() : saveDir);
    QByteArray bytes = torrentFile;
    const QString u = uri.trimmed();
    if (bytes.isEmpty() && !u.isEmpty() && !u.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)) {
        if (u.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) || u.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
            fetchUrl(u, saveDir, paused, wantedFiles);
            if (error)
                error->clear();
            return QString();   // pending → urlTorrentAdded / urlTorrentFailed
        }
        const QUrl url(u);
        const QString local = url.isLocalFile() ? url.toLocalFile() : u;
        if (!QFileInfo(local).isFile())
            return fail(MX_TR("Unsupported link or file not found: %1").arg(outsideText(u)));
        bytes = readFile(local, kMaxTorrentFile);
        if (bytes.isEmpty())
            return fail(MX_TR("Cannot read \"%1\"").arg(outsideText(local)));
    }
    if (!bytes.isEmpty()) {
        lt::error_code ec;
        *atp = lt::load_torrent_buffer(lt::span<char const>(bytes.constData(), bytes.size()), ec, lt::load_torrent_limits{});
        if (ec || !atp->ti)
            return fail(MX_TR("Invalid .torrent: %1").arg(QString::fromStdString(ec.message())));
    } else if (u.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)) {
        lt::error_code ec;
        lt::parse_magnet_uri(u.toStdString(), *atp, ec);
        if (ec)
            return fail(MX_TR("Invalid magnet link: %1").arg(QString::fromStdString(ec.message())));
        rec.uri = u;
        rec.name = QString::fromStdString(atp->name);
        // [parent-files] its metadata was fetched for "Files Of This Torrent..." (bt_probe.cpp): not fetched again
        if (const auto ti = cachedMeta(hexId(atp->info_hashes))) {
            atp->ti = std::make_shared<lt::torrent_info>(*ti);
            qCInfo(lcBt).noquote() << "magnet" << hexId(atp->info_hashes).left(8) << "starts with the metadata fetched before";
        }
        addExtraTrackers(*atp, m_cfg.extraTrackers);   // [trk-1]
    } else {
        return fail(MX_TR("Nothing to add (no magnet link and no .torrent data)"));
    }
    if (paused)
        atp->flags = (lt::torrent_flags::default_flags | lt::torrent_flags::paused) & ~lt::torrent_flags::auto_managed;
    else
        atp->flags = (lt::torrent_flags::default_flags | lt::torrent_flags::auto_managed) & ~lt::torrent_flags::paused;
    return addParams(atp, rec, torrentFile.isEmpty() ? bytes : torrentFile, wantedFiles, error);
}

QString BtPlugin::addParams(std::shared_ptr<lt::add_torrent_params> atp, Record rec, const QByteArray &torrentBytes,
                            const QList<int> &wanted, QString *error)
{
    const lt::info_hash_t ih = atp->ti ? atp->ti->info_hashes() : atp->info_hashes;
    if (!ih.has_v1() && !ih.has_v2()) {
        if (error)
            *error = MX_TR("No info-hash");
        return QString();
    }
    const QString id = hexId(ih);
    if (hiddenSide(id)) {   // [i2p-1] it is there over I2P only and stays so: nothing of it is announced openly
        if (error)
            error->clear();
        return id;
    }
    // [i2p-616] its record "only over I2P" is on the disk, but the hidden session does not have it (the record could not
    // be read at this start, [seed-611] keeps it as it is), and the engine may still say open (the program was killed
    // between the session's write and the engine's). Not added openly from a link, a .torrent, the engine's restart of it
    // or a shared file: it would be announced with the open peer id. A move from the hidden session (m_addHeld) is none
    if (!m_isHidden && !m_addHeld && !m_snap.contains(id) && hiddenRecordUnread(id)) {
        qCWarning(lcBt) << "torrent" << id.left(8) << "has a record only over I2P that was not read: not added openly";
        if (error)
            //: [i2p-616] the error of a torrent that is "Only Over I2P" but whose record could not be read at this start
            //: (a lock or a virus scanner on the file): it is not added to the normal network. Shown in the Transfers row
            //: (Error) or where the torrent was added
            *error = MX_TR("This torrent is only over I2P, and its record cannot be read now. It is tried again at the next start.");
        return QString();
    }
    if (m_snap.contains(id)) {
        // duplicate: merge trackers, keep everything else
        const std::vector<std::string> tr = atp->trackers;
        if (!tr.empty()) {
            Worker *w = m_worker;
            const bool link = !atp->ti;   // [trk-1]
            toWorker([w, id, tr, link] { w->mergeTrackers(id, tr, link); });
        }
        return id;
    }
    rec.id = id;
    m_pausedHere.remove(id);   // [i2p-2] a new add starts from what it is given (a move gives the pause after this)
    m_prioritySent.remove(id);
    m_wantedSent.remove(id);
    auto *open = m_isHidden ? qobject_cast<BtPlugin *>(parent()) : nullptr;
    if (open) open->m_hiddenLeft.remove(id);   // [i2p-616] in the hidden session again
    if (m_trackerEdits.contains(id))   // [trk-1] ([i2p-1] a torrent moved here brings its own in rec)
        rec.trackers = m_trackerEdits.take(id);
    else if (open && open->m_trackerEdits.contains(id))
        rec.trackers = open->m_trackerEdits.take(id);   // [i2p-1] changed before it was added, then added "only over I2P"
    // [iss-12] renamed before it was added (the worker takes each file where it is), also when it is then
    // added "only over I2P" (the names were given to the open side)
    if (m_nameEdits.contains(id))
        rec.names = m_nameEdits.take(id);
    else if (open && open->m_nameEdits.contains(id))
        rec.names = open->m_nameEdits.take(id);
    // [iss-12] the names of its files, decided before it can write: a .torrent now, a magnet link at its metadata
    // (it downloads nothing until then, Record::namesDecided); a library seed's file is the library's
    QString namesText;
    if (!rec.seededPath.isEmpty()) {
        rec.namesDecided = true;
    } else if (!rec.namesDecided && gateAnswer(id, m_addingFromUrl) == 1) {
        // [ask-612] the engine decides first (a .torrent now, a magnet link at its metadata): held from the add
        // (Worker::holdForNames), also over a restart (Record::engineNames)
        rec.engineNames = true;
        m_namesGated.insert(id, false);
        gateNoted();
    } else if (!rec.namesDecided && atp->ti && atp->ti->is_valid()) {
        const lt::file_storage &fs = atp->ti->layout();
        QMap<int, QPair<QString, qint64>> files;
        for (int i = 0; i < fs.num_files(); ++i)
            if (!fs.pad_file_at(lt::file_index_t(i)))
                files.insert(i, qMakePair(cleanRel(filePathOf(fs, rec.names, i)), qint64(fs.file_size(lt::file_index_t(i)))));
        QStringList told;
        const QMap<int, QString> free = freeNames(id, rec.savePath, files, &told);
        for (auto it = free.cbegin(); it != free.cend(); ++it) {
            if (it.value() == cleanRel(QString::fromStdString(fs.file_path(lt::file_index_t(it.key())))))
                rec.names.remove(it.key());
            else
                rec.names.insert(it.key(), it.value());
        }
        rec.namesDecided = true;
        namesText = namesNotice(told);
    }
    rec.i2p = m_addAlso ? 1 : 0;   // [i2p-1]
    if (m_addAlso)
        noteAlso(id, true);
    rec.added = QDateTime::currentDateTime();
    if (rec.name.isEmpty() && atp->ti)
        rec.name = QString::fromStdString(atp->ti->name());
    atp->save_path = rec.savePath.toStdString();
    atp->flags &= ~lt::torrent_flags::duplicate_is_error;
    if (!m_cfg.pex)
        atp->flags |= lt::torrent_flags::disable_pex;
    if (m_cfg.superSeeding)
        atp->flags |= lt::torrent_flags::super_seeding;
    // [str-1] a stream cache is never allocated in full
    const bool streamCache = !m_streamDir.isEmpty() && QDir::cleanPath(rec.savePath).startsWith(m_streamDir + QLatin1Char('/'));
    atp->storage_mode = (m_cfg.preallocate && !streamCache) ? lt::storage_mode_allocate : lt::storage_mode_sparse;
    atp->max_connections = m_cfg.maxConnectionsPerTorrent;
    atp->max_uploads = m_cfg.maxUploadsPerTorrent;
    stripWebSeeds(*atp, m_cfg.webSeeds);   // [net-3]
    if (!wanted.isEmpty() && !rec.namesDecided) {
        rec.wantFiles = wanted;   // [iss-12] given when its names are decided (Worker::decideNames)
    } else if (!wanted.isEmpty()) {
        int n = 0;
        if (atp->ti)
            n = atp->ti->num_files();
        else
            for (int i : wanted)
                n = qMax(n, i + 1);
        atp->file_priorities.assign(std::size_t(n), lt::dont_download);
        for (int i : wanted)
            if (i >= 0 && i < n && !(atp->ti && atp->ti->layout().pad_file_at(lt::file_index_t(i))))
                atp->file_priorities[std::size_t(i)] = lt::default_priority;
        atp->flags |= lt::torrent_flags::default_dont_download;
    }
    if (!m_isHidden && (m_addHeld || (atp->flags & lt::torrent_flags::paused)))   // [i2p-1] see Record::notRun
        rec.notRun = true;
    if (m_isHidden && !m_addHeld && !atp->ti)   // [i2p-1] a new magnet link, not one moved here: see Record::takeNothing
        rec.takeNothing = true;
    TorrentSnapshot snap = snapshotFromParams(*atp, rec);
    namesOnSnapshot(snap, rec.names);   // [iss-12] the next add sees them at once
    if (m_isHidden) snap.ranOpenly = false;
    if (m_started && !(atp->flags & lt::torrent_flags::paused) && rec.startAfter <= QDateTime::currentMSecsSinceEpoch()) {   // [i2p-1] see snapshotFromParams()
        snap.state = atp->ti ? TransferState::FindingSources : TransferState::FindingSources;
        snap.statusText = atp->ti ? MX_TR("Starting") : MX_TR("Fetching metadata");
    }
    showI2pWait(snap);
    m_snap.insert(id, snap);
    m_order.append(id);
    if (atp->ti && !rec.seededPath.isEmpty())
        m_seedTi.insert(id, atp->ti);   // [iss-9] the object libtorrent keeps: its hashes once in memory
    else if (atp->ti)
        m_pieceHashes.insert(id, v1PieceHashes(*atp->ti));
    if (!rec.seededPath.isEmpty())
        m_seeds.note(rec.seededPath, id);
    AddRequest req;
    req.id = id;
    req.atp = atp;
    req.rec = rec;
    req.torrentFile = torrentBytes;
    req.wantedFiles = wanted;
    req.held = m_addHeld;
    req.namesText = namesText;
    Worker *w = m_worker;
    toWorker([w, req] { w->addTorrent(req); });
    if (error)
        error->clear();
    return id;
}

void BtPlugin::fetchUrl(const QString &url, const QString &saveDir, bool paused, const QList<int> &wanted)
{
    if (!m_nam)
        m_nam = new QNetworkAccessManager(this);
    mx::netpolicy::applyTo(m_nam, m_ctx.settings);   // [net-2] .torrent files: through the proxy / the adapter
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("%1/%2").arg(m_cfg.clientName, m_cfg.clientVersion));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(60000);
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64 total) {
        if (got > kMaxTorrentFile || total > kMaxTorrentFile)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, url, saveDir, paused, wanted] {
        reply->deleteLater();
        QString err;
        if (reply->error() != QNetworkReply::NoError) {
            err = reply->errorString();
        } else {
            const QByteArray data = reply->readAll();
            m_addingFromUrl = url;   // [ask-612] the download that asked for this address holds its names
            const QString id = addTorrent(QString(), data, saveDir, paused, wanted, &err);
            m_addingFromUrl.clear();
            if (!id.isEmpty()) {
                emit m_events->urlTorrentAdded(url, id);
                return;
            }
            if (err.isEmpty())
                err = MX_TR("not a .torrent file");
        }
        qCInfo(lcBt) << "fetching" << userText(url) << "failed:" << err;
        emit m_events->urlTorrentFailed(url, err);
        emit m_events->torrentError(url, err);
    });
}

// ------------------------------------------------------------------------------------------------ commands
void BtPlugin::removeTorrent(const QString &id, bool deleteFiles)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->removeTorrent(id, deleteFiles);
    if (!m_snap.contains(id))
        return;
    if (m_isHidden)   // [i2p-616] see m_hiddenLeft
        if (auto *open = qobject_cast<BtPlugin *>(parent())) open->m_hiddenLeft.insert(id);
    // [seed-611] its files stay: a private torrent's are never offered with a torrent of OctoMX. Noted first: the
    // torrent leaves the session once the note is on the disk (flushPrivateOrigins)
    const bool afterNote = !deleteFiles && notePrivateOrigin(m_snap.value(id));
    m_rowlessEnded.remove(id);
    ownFilesChanged();
    m_snap.remove(id);
    m_traces.remove(id);   // [iss-47]
    m_order.removeAll(id);
    m_pieceHashes.remove(id);
    m_seedTi.remove(id);
    m_confirmed.remove(id);
    m_dirty.remove(id);
    m_seeds.forgetId(id);
    m_editsSent.remove(id);   // [flaky-1]
    m_resumedHere.remove(id);   // [flaky-1]
    m_pausedHere.remove(id);   // [i2p-2]
    m_prioritySent.remove(id);
    m_wantedSent.remove(id);
    m_namesGated.remove(id);   // [ask-612]
    m_namesGiven.remove(id);
    m_orphanSince.remove(id);
    Worker *w = m_worker;
    const bool quiet = m_moving.contains(id);   // [i2p-1] to the other session: nobody is told that it stopped
    if (afterNote)
        m_afterPrivateSave << [this, w, id, deleteFiles, quiet] { toWorker([w, id, deleteFiles, quiet] { w->removeTorrent(id, deleteFiles, quiet); }); };
    else
        toWorker([w, id, deleteFiles, quiet] { w->removeTorrent(id, deleteFiles, quiet); });
}

void BtPlugin::pauseTorrent(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->pauseTorrent(id);
    auto it = m_snap.find(id);
    if (it == m_snap.end())
        return;
    it->paused = true;
    m_pausedHere.insert(id);   // [i2p-2] keepPaused()
    if (!it->finished) {
        it->state = TransferState::Paused;
        it->statusText = MX_TR("Paused");
    }
    it->rateDownBps = it->rateUpBps = 0;
    noteChanged(id);
    Worker *w = m_worker;
    toWorker([w, id] { w->pauseTorrent(id); });
}

void BtPlugin::resumeTorrent(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->resumeTorrent(id);
    auto it = m_snap.find(id);
    if (it == m_snap.end())
        return;
    it->paused = false;
    m_pausedHere.remove(id);   // [i2p-2]
    if (!m_isHidden) {   // [i2p-1] it announces as soon as it runs: from now on it cannot become "only"
        it->ranOpenly = true;
        m_resumedHere.insert(id);   // [flaky-1] keepRanOpenly()
    }
    if (it->state == TransferState::Paused || it->state == TransferState::Error) {
        it->state = TransferState::FindingSources;
        it->statusText = MX_TR("Resuming");
    }
    noteChanged(id);
    Worker *w = m_worker;
    toWorker([w, id] { w->resumeTorrent(id); });
}

// [iss-5] see TorrentBackend::setSeedingPaused (the snapshot shows it at once, the worker applies it)
bool BtPlugin::setSeedingPaused(const QString &id, bool paused)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->setSeedingPaused(id, paused);
    auto it = m_snap.find(id);
    if (it == m_snap.end())
        return false;
    it->seedPaused = paused;
    if (paused)   // [i2p-2] keepPaused()
        m_pausedHere.insert(id);
    else
        m_pausedHere.remove(id);
    if (!paused && it->notSeeding == seedLimitReachedText())
        it->notSeeding.clear();   // [iss-47] the worker lets it seed again, the limit counted from now
    if (paused) {
        it->paused = true;
        it->rateDownBps = it->rateUpBps = 0;
        if (it->finished)
            it->statusText = MX_TR("Completed, paused");
    }
    noteChanged(id);
    Worker *w = m_worker;
    toWorker([w, id, paused] { w->setSeedingPaused(id, paused); });
    return true;
}

void BtPlugin::setWantedFiles(const QString &id, const QList<int> &indexes)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->setWantedFiles(id, indexes);
    if (!m_snap.contains(id))
        return;
    m_wantedSent.insert(id, indexes);   // [i2p-2]
    Worker *w = m_worker;
    toWorker([w, id, indexes] { w->setWantedFiles(id, indexes); });
}

void BtPlugin::setTorrentPriority(const QString &id, int priority)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->setTorrentPriority(id, priority);
    if (!m_snap.contains(id))
        return;
    m_prioritySent.insert(id, priority);   // [i2p-2]
    Worker *w = m_worker;
    toWorker([w, id, priority] { w->setPriority(id, priority); });
}

void BtPlugin::recheck(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->recheck(id);
    if (!m_snap.contains(id))
        return;
    Worker *w = m_worker;
    toWorker([w, id] { w->recheck(id); });
}

// [after-files]
void BtPlugin::dropFiles(const QString &id, const QList<int> &files)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->dropFiles(id, files);
    if (!m_snap.contains(id) || files.isEmpty())
        return;
    Worker *w = m_worker;
    toWorker([w, id, files] { w->dropFiles(id, files); });
}

void BtPlugin::dropFilesDone(const QString &id, bool removed)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->dropFilesDone(id, removed);
    if (!m_snap.contains(id))
        return;
    Worker *w = m_worker;
    toWorker([w, id, removed] { w->dropFilesDone(id, removed); });
}

// [engine-3] libtorrent move_storage (never overwrites: fail_if_exist) → torrentStorageMoved
bool BtPlugin::moveStorage(const QString &id, const QString &newSaveDir)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->moveStorage(id, newSaveDir);
    if (!m_snap.contains(id) || newSaveDir.trimmed().isEmpty())
        return false;
    if (m_renaming.contains(id) || m_snap.value(id).renaming)   // [iss-12] its files are moving
        return false;
    const QString dir = QDir::cleanPath(QDir(newSaveDir).absolutePath());
    if (!QDir().mkpath(dir))
        return false;
    Worker *w = m_worker;
    toWorker([w, id, dir] { w->moveStorage(id, dir); });
    return true;
}

// [net-611] the engine took up a cut move and leaves the torrent where it is
void BtPlugin::cutMoveSettled(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->cutMoveSettled(id);
    if (!m_snap.contains(id))
        return;
    Worker *w = m_worker;
    toWorker([w, id] { w->cutMoveSettled(id); });
}

void BtPlugin::wStorageMoved(const QString &id, const QString &path, bool ok, const QString &error)
{
    auto it = m_snap.find(id);
    if (ok && it != m_snap.end())
        it->savePath = path;
    qCInfo(lcBt).noquote() << "move storage" << id.left(8) << (ok ? "done:" : "failed:") << (ok ? userText(path) : error);
    emit m_events->torrentStorageMoved(id, path, ok, error);
}

void BtPlugin::reannounce(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->reannounce(id);
    if (!m_snap.contains(id))
        return;
    Worker *w = m_worker;
    toWorker([w, id] { w->reannounce(id); });
}

// [iss-51] Force Reannounce
bool BtPlugin::announceNow(const QString &id, std::function<void(const AnnounceResult &)> done)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->announceNow(id, std::move(done));
    if (!m_snap.contains(id))
        return false;
    m_announceAsked[id] << std::move(done);
    Worker *w = m_worker;
    toWorker([w, id] { w->announceNow(id); });
    return true;
}

void BtPlugin::wAnnounced(const QString &id, const AnnounceResult &r)
{
    const auto waiting = m_announceAsked.take(id);
    for (const auto &f : waiting)
        if (f) f(r);
}

// [trk-1] the rest is in bt_trackers.cpp
bool BtPlugin::requestTrackers(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->requestTrackers(id);
    if (!m_snap.contains(id))
        return false;
    Worker *w = m_worker;
    toWorker([w, id] { w->requestTrackers(id); });
    return true;
}

bool BtPlugin::editTrackers(const QString &id, const TrackerEdit &edit)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1] there the worker keeps only trackers inside I2P
        return h->editTrackers(id, edit);
    if (!m_snap.contains(id)) {
        m_trackerEdits.insert(id, edit);
        return true;
    }
    Worker *w = m_worker;
    toWorker([w, id, edit] { w->editTrackers(id, edit); });
    m_editsSent.insert(id, edit);   // [flaky-1]
    return true;
}

QByteArray BtPlugin::pieceHash(const QString &id, int piece) const
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->pieceHash(id, piece);
    if (const auto ti = m_seedTi.value(id)) {   // [iss-9]
        if (piece < 0 || piece >= ti->num_pieces() || !ti->info_hashes().has_v1())
            return QByteArray();
        const lt::sha1_hash h = ti->hash_for_piece(lt::piece_index_t(piece));
        return QByteArray(h.data(), int(h.size()));
    }
    const QByteArray &h = m_pieceHashes.value(id);
    if (piece < 0 || qint64(piece) * 20 + 20 > h.size())
        return QByteArray();
    return h.mid(piece * 20, 20);
}

void BtPlugin::reservePieces(const QString &id, const QList<int> &pieces, bool reserve)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->reservePieces(id, pieces, reserve);
    if (!m_snap.contains(id) || pieces.isEmpty())
        return;
    Worker *w = m_worker;
    toWorker([w, id, pieces, reserve] { w->reserve(id, pieces, reserve); });
}

// [dl-1] libtorrent's sequential_download flag + top priority for the first / last band pieces
bool BtPlugin::setDownloadOrder(const QString &id, bool sequential, bool firstLast)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->setDownloadOrder(id, sequential, firstLast);
    if (!m_snap.contains(id))
        return false;
    Worker *w = m_worker;
    toWorker([w, id, sequential, firstLast] { w->setOrder(id, sequential, firstLast); });
    return true;
}

// [str-1] streaming: libtorrent's piece deadlines (time-critical pieces) and piece priorities
bool BtPlugin::setStreamPieces(const QString &id, const QList<QPair<int, int>> &pieceDeadlines, bool restrict, int mode)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->setStreamPieces(id, pieceDeadlines, restrict, mode);
    if (!m_snap.contains(id))
        return false;
    Worker *w = m_worker;
    toWorker([w, id, pieceDeadlines, restrict, mode] { w->setStream(id, pieceDeadlines, restrict, mode); });
    return true;
}

bool BtPlugin::confirmPiecesOnDisk(const QString &id, const QList<int> &pieces)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->confirmPiecesOnDisk(id, pieces);
    // true also for a torrent that is not known at this moment (the session restarts): the caller
    // asks again, and must not take "unsupported" from it
    if (!m_worker)
        return true;
    Worker *w = m_worker;
    toWorker([w, id, pieces] { w->confirmOnDisk(id, pieces); });
    return true;
}

namespace {
// [flush-1] test seam MX_BT_TEST_FLUSH_ANSWER: "never" (no answer), "second" (none before the second ask),
// "late:<ms>" (each answer that much later). Asks counted per torrent on the facade's thread
QHash<QString, int> &flushSeamAsks()
{
    static QHash<QString, int> asks;
    static QString mode;
    if (const QString now = qEnvironmentVariable("MX_BT_TEST_FLUSH_ANSWER"); now != mode) {   // counted anew per mode
        mode = now;
        asks.clear();
    }
    return asks;
}
}

bool BtPlugin::flushTorrent(const QString &id)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->flushTorrent(id);
    if (!m_worker || !m_snap.contains(id))
        return false;
    ++flushSeamAsks()[id];
    Worker *w = m_worker;
    toWorker([w, id] { w->flush(id); });
    return true;
}

void BtPlugin::setStreamCacheDir(const QString &dir)
{
    if (m_hidden)
        m_hidden->setStreamCacheDir(dir);
    m_streamDir = QDir::cleanPath(dir);
    Worker *w = m_worker;
    const QString d = m_streamDir;
    toWorker([w, d] { w->setStreamCacheDir(d); });
}

void BtPlugin::injectPiece(const QString &id, int piece, const QByteArray &data)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->injectPiece(id, piece, data);
    Worker *w = m_worker;
    toWorker([w, id, piece, data] { w->inject(id, piece, data); });
}

void BtPlugin::addPeer(const QString &id, const QString &endpoint)
{
    if (BtPlugin *h = hiddenSide(id))   // [i2p-1]
        return h->addPeer(id, endpoint);
    Worker *w = m_worker;
    toWorker([w, id, endpoint] { w->addPeer(id, endpoint); });
}

// ------------------------------------------------------------------------------------------------ seeding local files
bool BtPlugin::startSeed(const QString &path, QString *error, bool background)
{
    const QFileInfo fi(path);
    auto fail = [&](const QString &e) {
        if (error)
            *error = e;
        return false;
    };
    if (!m_inited)
        return fail(MX_TR("BitTorrent plugin not initialised"));
    if (!fi.exists() || !fi.isFile())
        return fail(MX_TR("File not found: %1").arg(outsideText(path)));
    if (!fi.isReadable())
        return fail(MX_TR("File not readable: %1").arg(outsideText(path)));
    if (fi.size() <= 0)
        return fail(MX_TR("Cannot seed an empty file"));
    {
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly))
            return fail(MX_TR("Cannot open %1: %2").arg(outsideText(path), f.errorString()));
    }
    const QString c = canonicalPath(path);
    if (error)
        error->clear();
    const QString existing = m_seeds.idOf(c);
    if (!existing.isEmpty() && m_snap.contains(existing)) {
        QMetaObject::invokeMethod(this, [this, path, existing] { emit m_events->seedReady(path, existing); }, Qt::QueuedConnection);
        return true;
    }
    if (m_hashing.contains(c))
        return true;
    m_hashing.insert(c);
    ++m_counts.seedHashes;
    const QString name = fi.fileName();
    const qint64 size = fi.size();
    auto cancel = m_cancelHashing;
    const auto gate = background ? m_gate : nullptr;
    const auto job = m_gateJob;
    const QString creator = QStringLiteral("%1 %2").arg(m_cfg.clientName, m_cfg.clientVersion);
    (background ? m_libraryPool : m_hashPool).start([this, c, name, size, cancel, gate, job, background, creator] {
        if (background)
            mx::background::lowerThread(mx::background::Level::Idle);
        QString err;
        QByteArray out;
        // the program ends (nobody waits for an answer), or only the library stopped: then the file is
        // asked for again with the next list of shared files
        auto stopped = [&] {
            if (!cancel->load())
                QMetaObject::invokeMethod(this, [this, c] { m_hashing.remove(c); }, Qt::QueuedConnection);
        };
        try {
            constexpr qint64 Block = 2 * 1024 * 1024;
            if (gate)
                gate->onFile(*job, c);   // [hash-614b] its job is this file's now: a rename's hold on the last one does not stop it
            if (gate && gate->mustWait(*job) && !gate->wait(*job))
                return stopped();
            const QDateTime modified = QFileInfo(c).lastModified();
            mx::background::Reader in(Block);
            if (!in.open(c))
                throw std::runtime_error(in.errorString().toStdString());
            if (gate)
                gate->onFile(*job, c);   // [hash-612] the disk below it decides how fast too
            std::vector<lt::create_file_entry> files;
            files.emplace_back(name.toStdString(), size);
            lt::create_torrent ct(std::move(files), 0, lt::create_torrent::v1_only);
            const int n = ct.num_pieces();
            QByteArray buf(Block, Qt::Uninitialized);
            QElapsedTimer report, clock;
            report.start();
            clock.start();
            lt::hasher h;
            int piece = 0, inPiece = 0;
            qint64 hashed = 0;
            for (;;) {
                if (cancel->load())
                    return;
                if (gate && gate->mustWait(*job)) {   // paused: the file is not held open meanwhile
                    in.close();
                    if (!gate->wait(*job))
                        return stopped();
                    if (!in.open(c, hashed))
                        throw std::runtime_error(in.errorString().toStdString());
                    clock.start();
                }
                const qint64 got = in.read(buf.data());
                const qint64 readUs = clock.nsecsElapsed() / 1000;
                if (got < 0)
                    throw std::runtime_error(in.errorString().toStdString());
                if (got == 0)
                    break;
                for (qint64 at = 0; at < got && piece < n;) {
                    const int len = ct.piece_size(lt::piece_index_t(piece));
                    const int take = int(qMin<qint64>(got - at, len - inPiece));
                    h.update(buf.constData() + at, take);
                    at += take;
                    inPiece += take;
                    if (inPiece == len) {
                        ct.set_hash(lt::piece_index_t(piece++), h.final());
                        h.reset();
                        inPiece = 0;
                    }
                }
                hashed += got;
                if (report.elapsed() >= 250 || hashed >= size) {
                    report.restart();
                    QMetaObject::invokeMethod(this, [this, c, hashed, size] { emit m_events->seedProgress(c, hashed, size); },
                                              Qt::QueuedConnection);
                }
                if (gate && !gate->pace(*job, got, clock.nsecsElapsed() / 1000, readUs))
                    return stopped();
                clock.start();
            }
            in.close();
            const QFileInfo after(c);
            if (piece != n || hashed != size || after.size() != size || after.lastModified() != modified)
                throw std::runtime_error("the file changed while it was hashed");
            ct.set_creator(creator.toStdString().c_str());
            const lt::entry e = ct.generate();
            std::vector<char> v;
            lt::bencode(std::back_inserter(v), e);
            out = QByteArray(v.data(), int(v.size()));
        } catch (const std::exception &e) {
            err = QString::fromLocal8Bit(e.what());
        }
        if (cancel->load())
            return;
        QMetaObject::invokeMethod(this, [this, c, out, err] { onSeedHashed(c, out, err); }, Qt::QueuedConnection);
    });
    return true;
}

// [iss-9] both directions in step: an id is found without going through every seeded file
void BtPlugin::SeedIndex::note(const QString &path, const QString &id)
{
    ++m_steps;
    const auto it = m_byPath.constFind(path);
    if (it != m_byPath.constEnd()) {
        if (it.value() == id)
            return;
        m_byId.remove(it.value(), path);
    }
    m_byPath.insert(path, id);
    m_byId.insert(id, path);
}

void BtPlugin::SeedIndex::forgetId(const QString &id)
{
    for (const QString &p : m_byId.values(id)) {
        ++m_steps;
        m_byPath.remove(p);
    }
    m_byId.remove(id);
}

void BtPlugin::onSeedHashed(const QString &path, const QByteArray &torrent, const QString &error)
{
    m_hashing.remove(path);
    if (m_haveShared && !m_seedWanted.contains(path)) {   // [net-3] unshared while it was hashed
        qCInfo(lcBt) << "not seeding" << userText(path) << ": no longer shared";
        emit m_events->seedFailed(path, MX_TR("no longer shared"));
        return;
    }
    if (offeredByOrigin(path, QFileInfo(path).size())) {   // [seed-611] its torrent came meanwhile
        qCInfo(lcBt) << "not seeding" << userText(path) << "as a torrent of its own: it is offered with the torrent it came from";
        //: why a shared file is not seeded as a torrent of its own: it is offered with the torrent it was downloaded with
        emit m_events->seedFailed(path, MX_TR("offered with the torrent it came from"));
        return;
    }
    QString err = error;
    if (err.isEmpty()) {
        auto atp = std::make_shared<lt::add_torrent_params>();
        lt::error_code ec;
        *atp = lt::load_torrent_buffer(lt::span<char const>(torrent.constData(), torrent.size()), ec, lt::load_torrent_limits{});
        if (ec) {
            err = QString::fromStdString(ec.message());
        } else {
            // [bt-defaults] not auto-managed: a shared file seeds for as long as it is shared, outside libtorrent's
            // queue (see Worker::runAgain)
            // [bt-2] and not announced on the LAN (see add_torrent_alert in Worker::handleAlert)
            // [iss-47] round 3: nor by libtorrent on the DHT: they take turns there (Worker::libDhtTick)
            atp->flags = (lt::torrent_flags::default_flags | lt::torrent_flags::seed_mode
                          | lt::torrent_flags::upload_mode   // [lt-1] never written to
                          | lt::torrent_flags::disable_lsd | lt::torrent_flags::disable_dht)
                         & ~(lt::torrent_flags::paused | lt::torrent_flags::auto_managed);
            Record rec;
            rec.savePath = QFileInfo(path).absolutePath();
            rec.seededPath = path;
            // [net-3] the same torrent is already here (a finished download lying in a shared folder):
            // it stays the user's download, seeded under bt/seedCompleted and stopped when its file
            // leaves the shares, never taken over (and later removed) as a library seed
            const QString existing = hexId(atp->ti->info_hashes());
            if (m_snap.contains(existing) && !m_seeds.hasId(existing)) {   // [iss-9] one lookup, not a list per file
                m_libraryDupes.insert(path, existing);
                emit m_events->seedReady(path, existing);
                return;
            }
            const QString id = addParams(atp, rec, torrent, {}, &err);
            if (!id.isEmpty()) {
                m_seeds.note(path, id);
                qCInfo(lcBt) << "seeding" << userText(path) << "as" << id;
                emit m_events->seedReady(path, id);
                return;
            }
        }
    }
    qCInfo(lcBt) << "seedLocalFile" << userText(path) << "failed:" << err;
    emit m_events->seedFailed(path, err);
}

// ------------------------------------------------------------------------------------------------ worker → main
void BtPlugin::noteChanged(const QString &id)
{
    const qint64 now = m_clock.elapsed();
    const qint64 last = m_lastChanged.value(id, -100000);
    if (now - last >= 1000) {
        m_lastChanged.insert(id, now);
        m_dirty.remove(id);
        emit m_events->torrentChanged(id);
    } else {
        m_dirty.insert(id);
    }
}

void BtPlugin::flushChanged()
{
    if (m_dirty.isEmpty())
        return;
    const qint64 now = m_clock.elapsed();
    const QSet<QString> dirty = m_dirty;
    for (const QString &id : dirty) {
        if (!m_snap.contains(id)) {
            m_dirty.remove(id);
            continue;
        }
        if (now - m_lastChanged.value(id, -100000) >= 1000) {
            m_dirty.remove(id);
            m_lastChanged.insert(id, now);
            emit m_events->torrentChanged(id);
        }
    }
}

void BtPlugin::wTorrentAdded(const TorrentSnapshot &snap, const QString &seededPath)
{
    if (snap.i2pMode == 1 && m_restoring)   // [i2p-1]
        noteAlso(snap.id, true);
    if (!m_snap.contains(snap.id)) {
        if (!m_restoring)
            return;   // removed in the meantime
        m_order.append(snap.id);
    }
    TorrentSnapshot &s = m_snap[snap.id];
    s = snap;
    keepRanOpenly(s);   // [flaky-1]
    keepPaused(s);   // [i2p-2]
    keepNoRowWord(s);   // [mine-614e]
    showI2pWait(s);
    if (!seededPath.isEmpty())
        m_seeds.note(seededPath, snap.id);
    if (!m_confirmed.contains(snap.id)) {
        m_confirmed.insert(snap.id);
        emit m_events->torrentAdded(snap.id);
    } else {
        noteChanged(snap.id);
    }
}

// [iss-9] see WorkerSink::wLibraryBatch(). A seed the user's side removed meanwhile is not taken back
void BtPlugin::wLibraryBatch(const QList<RestoredSeed> &seeds, const QList<QPair<QString, QString>> &notRestored)
{
    for (const RestoredSeed &r : seeds) {
        const bool replaced = r.recordId != r.snap.id && m_snap.contains(r.recordId);   // the record held another torrent
        if (!m_snap.contains(r.snap.id) && !replaced)
            continue;
        if (replaced)
            forgetQuietly(r.recordId);
        ++m_counts.libraryArrived;
        m_restoring = replaced;
        wTorrentAdded(r.snap, r.seededPath);
        m_restoring = false;
        if (!r.seededPath.isEmpty())
            emit m_events->seedRestored(r.seededPath, r.snap.id);   // [pubview] B2
        if (r.snap.hasMetadata)
            wTorrentMetadata(r.snap.id, QByteArray(), r.snap, r.ti);
        if (m_haveShared && !r.seededPath.isEmpty()) {   // [seed-611] made by an earlier version beside the original
            const QString c = canonicalPath(r.seededPath);
            if (offeredByOrigin(c, QFileInfo(c).size())) {
                qCInfo(lcBt) << "not seeding" << userText(c) << "as a torrent of its own any more: it is offered with the torrent it came from";
                Worker *w = m_worker;
                const QString id = r.snap.id;
                //: Uploads, BitTorrent: why an upload ended; the shared file was also seeded as a torrent OctoMX made of
                //: it, and is now offered only with the torrent it was downloaded with
                toWorker([w, id] { w->endUploads(id, MX_TT("Stopped: the file is offered with the torrent it came from")); });
                removeTorrent(id, false);
            }
        }
    }
    for (const auto &g : notRestored) {   // as a bad record at the start: gone without a word, seeded again
        if (!m_snap.contains(g.second))
            continue;
        forgetQuietly(g.second);
        QString err;
        if (m_haveShared && m_seedWanted.contains(g.first) && !m_seeds.hasPath(g.first) && !m_libraryDupes.contains(g.first))
            startSeed(g.first, &err, true);
    }
}

// [iss-9] a torrent that was announced at the start and does not come: nobody counts its uploads twice
void BtPlugin::forgetQuietly(const QString &id)
{
    m_snap.remove(id);
    m_traces.remove(id);   // [iss-47]
    m_order.removeAll(id);
    m_pieceHashes.remove(id);
    m_seedTi.remove(id);
    m_confirmed.remove(id);
    m_metaEmitted.remove(id);
    m_dirty.remove(id);
    m_seeds.forgetId(id);
    m_resumedHere.remove(id);   // [flaky-1]
    m_pausedHere.remove(id);   // [i2p-2]
    m_prioritySent.remove(id);
    m_wantedSent.remove(id);
}

void BtPlugin::wTorrentMetadata(const QString &id, const QByteArray &pieceHashes, const TorrentSnapshot &snapIn,
                                const std::shared_ptr<const lt::torrent_info> &ti, bool decide, bool engine)
{
    TorrentSnapshot snap = snapIn;
    std::function<void()> decideNow;
    if (decide && !m_namesGiven.contains(id) && (engine || m_namesGated.contains(id) || gateAnswer(id) == 1)) {
        // [ask-612] the engine decides (decideNames): the worker holds it until then. engine: held at its add (a restart
        // since): the engine's rows may not be read yet, the session never decides it before them (checkOrphans)
        m_namesGated.insert(id, true);
        gateNoted();
        decide = false;
    } else if (decide && m_namesGiven.contains(id)) {   // [ask-612] the engine decided before the session asked
        const QMap<int, QString> given = m_namesGiven.take(id);
        if (m_snap.contains(id)) {
            m_snap[id] = snap;
            m_namesGated.insert(id, true);
            decideNames(id, given);
            snap = m_snap.value(id);
        }
        decide = false;
    }
    if (decide) {   // [iss-12] its names now, before it can write (the worker holds it until decideNames)
        QMap<int, QPair<QString, qint64>> files;
        for (int i = 0; i < snap.files.size(); ++i) {
            const QString p = cleanRel(QDir::fromNativeSeparators(snap.files.at(i).path));
            if (!p.startsWith(QLatin1String(".pad/")) && !p.contains(QLatin1String("/.pad/")))
                files.insert(i, qMakePair(p, snap.files.at(i).size));
        }
        QStringList told;
        const QMap<int, QString> free = freeNames(id, snap.savePath, files, &told);
        const QString text = namesNotice(told);
        if (!free.isEmpty())
            m_namesOverlay.insert(id, free);   // until the worker has them: what the engine sees from now on
        overlayNames(snap);
        Worker *w = m_worker;
        decideNow = [w, id, free, text] { w->decideNames(id, free, text); };
    }
    // [del-1] posted once the engine has heard of the metadata (torrentMetadata below): it notes then which of the
    // torrent's files and folders are on the disk before the download (they stay when it is deleted), and libtorrent
    // writes nothing before decideNames. Posted first, the worker and libtorrent made the torrent's folder while the
    // engine looked (under wine every time: the folder counted as there before, its files went one by one and its
    // folders stayed)
    const auto decideLater = qScopeGuard([this, &decideNow] {
        if (decideNow) toWorker(decideNow);
    });
    if (!m_snap.contains(id))
        return;
    if (ti) {   // [iss-9]
        m_seedTi.insert(id, ti);
        m_pieceHashes.remove(id);
    } else {
        m_pieceHashes.insert(id, pieceHashes);
    }
    const auto it = m_snap.insert(id, snap);
    keepRanOpenly(*it);   // [flaky-1]
    keepPaused(*it);   // [i2p-2]
    keepNoRowWord(*it);   // [mine-614e]
    showI2pWait(*it);
    if (!m_metaEmitted.contains(id)) {
        m_metaEmitted.insert(id);
        emit m_events->torrentMetadata(id);
    }
    noteChanged(id);
    // [parent-files] "Files Of This Torrent..." waited for this download's metadata (bt_probe.cpp)
    BtPlugin *open = openSide();
    if (open && open->m_waitMeta.contains(id)) {
        const QHash<quint32, QByteArray> waiting = open->m_waitMeta.take(id);
        QList<BundleFile> files;
        for (int i = 0; i < snap.files.size(); ++i) {
            const QString p = QDir::fromNativeSeparators(snap.files.at(i).path);
            if (p.startsWith(QLatin1String(".pad/")) || p.contains(QLatin1String("/.pad/"))) continue;
            BundleFile f;
            f.path = p;
            f.size = snap.files.at(i).size;
            f.index = i;
            files << f;
        }
        for (auto w = waiting.cbegin(); w != waiting.cend(); ++w) open->answerFiles(w.key(), w.value(), snap.name, files);
    }
}

// [flaky-1] resumed here, it ran openly from that moment on (resumeTorrent()). A snapshot the worker took before it got
// to the resume said "never ran", and the torrent could be made "only" (resumed, then "only" a second later): until the
// worker says so itself, the resume's word holds
void BtPlugin::keepRanOpenly(TorrentSnapshot &s)
{
    if (!m_resumedHere.contains(s.id)) return;
    if (s.ranOpenly) m_resumedHere.remove(s.id);
    else s.ranOpenly = true;
}

// [i2p-2] the user's pause holds until the user resumes: a report of the worker taken before it got to the pause (or
// one libtorrent made before it paused the torrent) does not set it back. Only the flag: what the worker reports of
// its state (a check that runs, say) is shown as it is
void BtPlugin::keepPaused(TorrentSnapshot &s) const
{
    if (m_pausedHere.contains(s.id))
        s.paused = true;
}

// [mine-614e] the plugin's word on the row (keepWithoutRow, takeRowBack) that the worker has not settled yet: a report
// the worker made before it took the word (on its way here, or made while the worker was busy) does not set it back
void BtPlugin::keepNoRowWord(TorrentSnapshot &s) const
{
    if (const auto w = m_noRowWord.constFind(s.id); w != m_noRowWord.cend())
        s.noRow = w->noRow;
}

void BtPlugin::wSnapshots(const QList<TorrentSnapshot> &snaps)
{
    for (const TorrentSnapshot &s : snaps) {
        auto it = m_snap.find(s.id);
        if (it == m_snap.end())
            continue;
        *it = s;
        keepRanOpenly(*it);   // [flaky-1]
        keepPaused(*it);   // [i2p-2]
        keepNoRowWord(*it);   // [mine-614e]
        overlayNames(*it);   // [iss-12]
        showI2pWait(*it);
        noteChanged(s.id);
    }
}

void BtPlugin::wPieces(const QString &id, const QList<int> &finished, const QList<int> &failed)
{
    auto it = m_snap.find(id);
    if (it != m_snap.end())
        for (int p : finished)
            if (p >= 0 && p < it->have.size())
                it->have.setBit(p);
    for (int p : finished)
        emit m_events->torrentPieceFinished(id, p);
    for (int p : failed)
        emit m_events->torrentPieceFailed(id, p);
}

void BtPlugin::wFlushed(const QString &id)
{
    const QString seam = qEnvironmentVariable("MX_BT_TEST_FLUSH_ANSWER");   // [flush-1] read each time (tests change it)
    if (!seam.isEmpty()) {
        if (seam == QLatin1String("never")) return;
        if (seam == QLatin1String("second") && flushSeamAsks().value(id) < 2) return;
        if (seam.startsWith(QLatin1String("late:"))) {
            QTimer::singleShot(seam.mid(5).toInt(), m_events, [ev = m_events, id] { emit ev->torrentFlushed(id); });
            return;
        }
    }
    emit m_events->torrentFlushed(id);
}

void BtPlugin::wPiecesOnDisk(const QString &id, const QList<int> &pieces)
{
    for (int p : pieces)
        emit m_events->torrentPieceOnDisk(id, p);
}

void BtPlugin::wTorrentFinished(const TorrentSnapshot &snap)
{
    auto it = m_snap.find(snap.id);
    if (it == m_snap.end())
        return;
    *it = snap;
    keepRanOpenly(*it);   // [flaky-1]
    keepPaused(*it);   // [i2p-2]
    keepNoRowWord(*it);   // [mine-614e]
    overlayNames(*it);   // [iss-12]
    showI2pWait(*it);
    it->finished = true;
    emit m_events->torrentFinished(snap.id);
}

void BtPlugin::wNoRowSettled(const QString &id, quint64 seq)
{
    if (const auto w = m_noRowWord.constFind(id); w != m_noRowWord.cend() && w->seq == seq)
        m_noRowWord.erase(w);
}

void BtPlugin::wTorrentRemoved(const QString &id)
{
    m_namesOverlay.remove(id);   // [iss-12]
    m_noRowWord.remove(id);   // [mine-614e]
    if (m_moving.remove(id)) {   // [i2p-1] its files are closed: the other session takes them
        BtPlugin *to = m_isHidden ? qobject_cast<BtPlugin *>(parent()) : m_hidden;
        Worker *w = to ? to->m_worker : nullptr;
        if (w)
            to->toWorker([w, id] { w->releaseTorrent(id); });
        return;
    }
    noteAlso(id, false);
    if (m_snap.contains(id))   // [seed-611] removed by the worker (its seed limit, a file of it deleted or changed)
        notePrivateOrigin(m_snap.value(id));
    m_rowlessEnded.remove(id);
    ownFilesChanged();
    m_seeds.forgetId(id);   // [lt-1] removed by the worker
    m_pausedHere.remove(id);   // [i2p-2]
    m_prioritySent.remove(id);
    m_wantedSent.remove(id);
    m_snap.remove(id);
    m_traces.remove(id);   // [iss-47]
    m_order.removeAll(id);
    m_pieceHashes.remove(id);
    m_seedTi.remove(id);
    m_metaEmitted.remove(id);
    m_confirmed.remove(id);
    emit m_events->torrentRemoved(id);
}

void BtPlugin::wTorrentError(const QString &id, const QString &text)
{
    auto it = m_snap.find(id);
    if (it != m_snap.end())
        it->errorText = text;
    emit m_events->torrentError(id, text);
}

void BtPlugin::wStatus(const NetworkStatus &st, int dhtNodes)
{
    Q_UNUSED(dhtNodes)
    NetworkStatus s = st;
    if (!m_started && s.state != ConnState::Disconnected)
        s.state = ConnState::Disconnected;
    const bool serversToo = (m_status.peers > 0) != (s.peers > 0);
    m_status = s;
    emit statusChanged(m_status);
    if (serversToo)
        emit serversChanged();
}

void BtPlugin::wUploads(const QList<TransferInfo> &changed, const QStringList &finished)
{
    for (const TransferInfo &t : changed)
        emit uploadChanged(t);
    for (const QString &id : finished)
        emit uploadFinished(id);
}

void BtPlugin::wLog(const QString &text)
{
    emit logMessage(text);
}

void BtPlugin::wAccountDiscovery(qint64 down, qint64 up)
{
    if (!m_ctx.limiter) return;
    if (down > 0) m_ctx.limiter->accountExempt(RateLimiter::Down, Net::BitTorrent, down, 0);
    if (up > 0) m_ctx.limiter->accountExempt(RateLimiter::Up, Net::BitTorrent, up, 0);
}

// [limit-616] the peers that take data, as uploads of the shared upload limit (with those of the I2P session)
void BtPlugin::wFlows(int upPeers)
{
    m_upFlows = upPeers;
    if (!m_ctx.limiter || m_manualRates || m_isHidden) return;
    m_ctx.limiter->reportFlows(RateLimiter::Up, Net::BitTorrent, upPeers + (m_hidden ? m_hidden->m_upFlows : 0));
}

void BtPlugin::wWaiting(qint64 down, qint64 up)
{
    if (!m_ctx.limiter || m_manualRates) return;
    if (down > 0) m_ctx.limiter->reportWaiting(RateLimiter::Down, Net::BitTorrent, down);
    if (up > 0) m_ctx.limiter->reportWaiting(RateLimiter::Up, Net::BitTorrent, up);
}

void BtPlugin::wAccount(qint64 wireDown, qint64 wireUp, qint64 payloadDown, qint64 payloadUp)
{
    if (!m_ctx.limiter)
        return;
    if (wireDown > 0)
        m_ctx.limiter->accountTraffic(RateLimiter::Down, Net::BitTorrent, wireDown, payloadDown);
    if (wireUp > 0)
        m_ctx.limiter->accountTraffic(RateLimiter::Up, Net::BitTorrent, wireUp, payloadUp);
}

} // namespace bt
} // namespace mx
