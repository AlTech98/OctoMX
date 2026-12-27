// SPDX-License-Identifier: GPL-3.0-or-later
// Net::Overlay: lifecycle, peers, hello, control dispatch, signed envelopes, presence, status.
#include "overlay_plugin_impl.h"
#include "mx/disk_writer.h"
#include "i2p_node.h"

#include "overlay_transfer.h"

#include <QtCore/QDir>
#include <algorithm>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QRandomGenerator>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtCore/QSet>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkInterface>

#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"

namespace mx::ovl {

namespace {

// [lang-1] round 5: the connection types of Settings (src/ui/speed_limits.cpp, the schema's choices) are texts of
// ours: a user row ("%1, %2, in") or a join line with one of them shows it in the user's language, since that
// place takes a text of ours whole ("2.5 Gbit" -> "2,5 Gbit", "Cable" -> "Cavo"); any other line type stays as sent
[[maybe_unused]] QStringList lineTypeTexts()
{
    return {MX_TR("Unknown"), MX_TR("DSL"),  MX_TR("4G"),   MX_TR("VDSL"),     MX_TR("Satellite"), MX_TR("FTTC"),    MX_TR("Cable"),
            MX_TR("5G"),      MX_TR("FTTB"), MX_TR("FTTH"), MX_TR("2.5 Gbit"), MX_TR("5 Gbit"),    MX_TR("10 Gbit+")};
}

constexpr int kEnvelopeHeader = 2 + 32 + 64;
constexpr qint64 kMaxClockSkewMs = 10 * 60 * 1000;

QByteArray signedPart(const QString &topic, const QByteArray &body)
{
    // the protocol identifier and a newline: every node verifies this prefix (identifier kept for
    // compatibility, byte for byte)
    QByteArray m = QByteArray(kOverlayProtocol) + '\n';
    m += topic.toUtf8();
    m += '\n';
    m += body;
    return m;
}

// Parse + verify a signed pub-sub envelope. Thread-safe (used by the librats validator).
bool parseEnvelope(const QString &topic, const QByteArray &raw, int maxBytes, bool checkFresh,
                   QString *userId, QJsonObject *body)
{
    if (raw.size() < kEnvelopeHeader + 10 || raw.size() > maxBytes) return false;
    if (raw[0] != 'S' || raw[1] != char(kWireVersion)) return false;
    const QByteArray pub = raw.mid(2, 32);
    const QByteArray sig = raw.mid(34, 64);
    const QByteArray b = raw.mid(kEnvelopeHeader);
    if (!verifySignature(pub, signedPart(topic, b), sig)) return false;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(b, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return false;
    const QJsonObject o = doc.object();
    if (jStr(o, "t", 32).isEmpty() || !isHex(jStr(o, "id", 64))) return false;
    if (checkFresh) {
        const qint64 ts = jInt(o, "ts", 0);
        if (qAbs(nowMs() - ts) > kMaxClockSkewMs) return false;
    }
    if (userId) *userId = QString::fromLatin1(pub.toHex());
    if (body) *body = o;
    return true;
}

int maxBytesForTopic(const QString &topic)
{
    if (topic.startsWith(QLatin1String("mx/room/"))) return 8 * 1024;
    if (topic == QLatin1String(kTopicRelay)) return 16 * 1024;
    return 32 * 1024;
}

ChatEvents *events(QObject *o) { return static_cast<ChatEvents *>(o); }

} // namespace

// Exposed to the other overlay_*.cpp files.
bool overlayParseEnvelope(const QString &topic, const QByteArray &raw, QString *userId, QJsonObject *body)
{
    return parseEnvelope(topic, raw, maxBytesForTopic(topic), false, userId, body);
}

OverlayPlugin::OverlayPlugin(QObject *parent) : OverlayApi(parent)
{
    m_events = new ChatEvents(this);
    m_status.net = Net::Overlay;
    m_status.state = ConnState::Disconnected;
    m_status.statusText = MX_TT("Not connected");
    m_tick.setInterval(250);
    connect(&m_tick, &QTimer::timeout, this, &OverlayPlugin::tick);
    m_gapTimer.setSingleShot(true);   // [i2p-1]
    connect(&m_gapTimer, &QTimer::timeout, this, &OverlayPlugin::start);
    m_upRetry.setSingleShot(true);   // [timers-615]
    m_upRetry.setTimerType(Qt::PreciseTimer);
    connect(&m_upRetry, &QTimer::timeout, this, &OverlayPlugin::retryUploads);
    m_readPool = new QThreadPool(this);
    m_readPool->setMaxThreadCount(2);
    chatInit();
}

OverlayPlugin::~OverlayPlugin()
{
    m_readPool->waitForDone();
    stop();
    if (m_node) m_node->waitStopped(3000);
    qDeleteAll(m_uploads);
    m_uploads.clear();
}

int OverlayPlugin::capabilities() const
{
    if (hiddenMode()) return CanChat;   // [i2p-1]
    return CanSearch | CanFindSources | CanFetchRanges | CanServe | CanBrowse | CanChat | CanHashLinks;
}

QVariant OverlayPlugin::setting(const QString &key, const QVariant &def) const
{
    if (!m_ctx.settings) return def;
    const QVariant v = m_ctx.settings->value(key);
    return v.isValid() ? v : def;
}

QString OverlayPlugin::connectionLabel() const
{
    if (hiddenMode()) return QStringLiteral("Unknown");   // [i2p-1]
    QString c = setting(QString(keys::identity::Connection), QStringLiteral("DSL")).toString();
    // [ui-h] Settings > Queuing: report another connection type while this many uploads run here
    int active = 0;
    for (const UploadSession *u : m_uploads)
        if (u && u->active) ++active;
    c = reportedConnectionType(c, setting(QString(keys::queue::ChangeSpeedWhenBusy), false).toBool(),
                               setting(QString(keys::queue::ChangeSpeedThreshold), 2).toInt(),
                               setting(QString(keys::queue::ChangedSpeed), QStringLiteral("DSL")).toString(), active);
    return cleanText(c, 24);
}

static QString shownName(const QString &screenName, const QString &userId)
{
    QString base = cleanName(screenName);
    static const QRegularExpression suffix(QStringLiteral("_\\d{5}$"));
    base.remove(suffix);
    if (base.isEmpty()) base = QStringLiteral("Guest");
    return base + QLatin1Char('_') + idSuffix(userId);
}

void OverlayPlugin::updateDisplayName()
{
    QString name = m_screenName;
    if (hiddenMode()) {   // never the open one
        name = setting(QString(keys::i2p::HiddenName), QString()).toString();
        if (shownName(name, m_userId).compare(shownName(m_screenName, m_userId), Qt::CaseInsensitive) == 0) name.clear();
    }
    m_displayName = shownName(name, m_userId);
}

// ------------------------------------------------------------------------------------- [i2p-1] I2P
static QJsonObject identitiesUsed(const QString &dir)
{
    QByteArray asked;   // [freeze-611] the newest content asked for, before the writer has written it
    if (diskwriter::pending(dir + QStringLiteral("/identities.json"), &asked)) return QJsonDocument::fromJson(asked.left(4096)).object();
    QFile f(dir + QStringLiteral("/identities.json"));
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.read(4096)).object() : QJsonObject();
}

void OverlayPlugin::takeIdentity()
{
    m_mode = i2pModeFrom(setting(QString(keys::i2p::OverlayMode), QString()).toString());
    m_dataDir = hiddenMode() && !m_openDir.isEmpty() ? m_openDir + QStringLiteral("-i2p") : m_openDir;
    m_id = Identity();
    QString err;
    if (!m_dataDir.isEmpty() && !m_id.loadOrCreate(m_dataDir, &err)) {
        qCWarning(lcOverlay) << "identity:" << userText(err);
        Q_EMIT logMessage(QStringLiteral("OctoMX overlay: cannot create identity: %1").arg(userText(err)));
    }
    m_userId = m_id.userId();
    if (hiddenMode()) takeCoarseShift();   // [i2p-2]
    updateDisplayName();
    m_t = m_baseT;
    if (hiddenMode()) {   // a round trip takes seconds
        for (int *t : {&m_t.dialWaitMs, &m_t.pmAckMs, &m_t.pmRelayAckMs, &m_t.pingWaitMs}) *t *= 4;
        m_t.requestTimeoutMs *= 3;
    }
    m_ctx.library = hiddenMode() ? nullptr : m_library;
    // one identity does not go as the other comes: the moment would connect them
    const QJsonObject used = identitiesUsed(m_openDir);
    const qint64 other = static_cast<qint64>(used.value(hiddenMode() ? QStringLiteral("open") : QStringLiteral("hidden")).toDouble());
    m_notBeforeMs = 0;
    if (other > 0 && m_t.identityGapMaxMs > 0) {
        const int gap = m_t.identityGapMinMs + int(QRandomGenerator::system()->bounded(qMax(1, m_t.identityGapMaxMs - m_t.identityGapMinMs)));
        m_notBeforeMs = qMin(other, nowMs()) + gap;
    }
}

// [i2p-2] the shift of the coarse clock (wireNow()) belongs to the hidden identity: kept in identities.json with
// its user id, drawn again only for a new one (or without a profile, for this run)
void OverlayPlugin::takeCoarseShift()
{
    const QJsonObject kept = identitiesUsed(m_openDir).value(QStringLiteral("hiddenClock")).toObject();
    const qint64 shift = static_cast<qint64>(kept.value(QStringLiteral("shift")).toDouble());
    if (!m_openDir.isEmpty() && kept.value(QStringLiteral("user")).toString() == m_userId && -shift >= kCoarseShiftMinMs && -shift <= kCoarseShiftMaxMs) {
        m_coarseShiftMs = shift;
        return;
    }
    m_coarseShiftMs = -(kCoarseShiftMinMs + qint64(QRandomGenerator::system()->bounded(quint32(kCoarseShiftMaxMs - kCoarseShiftMinMs + 1))));
    if (m_openDir.isEmpty()) return;
    QJsonObject used = identitiesUsed(m_openDir);
    used.insert(QStringLiteral("hiddenClock"), QJsonObject{{QStringLiteral("user"), m_userId}, {QStringLiteral("shift"), static_cast<double>(m_coarseShiftMs)}});
    diskwriter::replace(m_openDir + QStringLiteral("/identities.json"), QJsonDocument(used).toJson(QJsonDocument::Compact));   // [freeze-611]
}

void OverlayPlugin::noteIdentityUsed()
{
    if (m_openDir.isEmpty()) return;
    m_usedNotedMs = nowMs();
    QJsonObject used = identitiesUsed(m_openDir);
    used.insert(hiddenMode() ? QStringLiteral("hidden") : QStringLiteral("open"), static_cast<double>(m_usedNotedMs));
    // [freeze-611] written by the writer's thread: on a busy disk its sync held the window up to 1.7 s (measured)
    diskwriter::replace(m_openDir + QStringLiteral("/identities.json"), QJsonDocument(used).toJson(QJsonDocument::Compact));
}

// [i2p-1] the time in what is sent: hidden, in steps of 30 s, so a clock that is off by some seconds does
// not show the same offset under both identities (the checks allow minutes)
// [i2p-1] Hidden, the time in what is sent is not this computer's: its offset would match the open identity's (a
// clock that is off by a few seconds, or by hours). It follows the median of the others' clocks (see
// notePeerClock()), in steps of 30 s.
// [i2p-2] Before any usable time was heard (a first peer that stays silent, or tells 0 or a time more than 10
// minutes off, gets only this): the own clock made coarse, never exact. The clock moved back by a shift between 30 s
// and 4.5 minutes, then down to a step of 30 s, so between 30 s and 5 minutes behind the own clock:
// * never ahead of it: the others refuse a topic or MOTD more than 5 minutes ahead of their clock, and a clock that
//   is itself a few minutes fast still gets them through; never behind by more than 5 minutes, so the 10 minute
//   window takes it from a clock a few minutes slow too;
// * the shift goes in before the rounding: the moment the value steps tells the clock plus the shift, not the clock;
//   a larger step would hide nothing more (one step seen tells the same), and 30 s steps look like the others' time;
// * one shift per hidden identity, kept with it (takeCoarseShift()): the same in every message and every run, so
//   averaging messages or restarts gains nothing; a new hidden identity draws a new one
qint64 OverlayPlugin::wireNow() const
{
    qint64 n = localNow();
    if (!hiddenMode()) return n;
    if (m_peerClock.isEmpty()) {
        const qint64 c = n + m_coarseShiftMs;
        return c - c % kCoarseStepMs;
    }
    QList<qint64> v = m_peerClock.values();
    std::sort(v.begin(), v.end());
    n += v.at(v.size() / 2);
    return n - n % 30000;
}

void OverlayPlugin::notePeerClock(const QString &user, qint64 ts)
{
    if (!hiddenMode() || ts <= 0 || user == m_userId) return;
    const qint64 off = ts - localNow();
    if (qAbs(off) > kMaxClockSkewMs) return;   // a time the checks would refuse anyway
    if (m_peerClock.size() >= 64 && !m_peerClock.contains(user)) m_peerClock.erase(m_peerClock.begin());
    m_peerClock.insert(user, off);
}

// What the hidden identity says and hears: being there, rooms and private messages. Everything else
// (searches, sources, files, hash links, whois, browse, port tests) is about the open side and does not
// exist for it, so it has no answer that could differ from another hidden user's.
bool OverlayPlugin::speaks(const QString &what) const
{
    return !hiddenMode() || overI2p(what);   // the list is in i2p_node.cpp: the I2P side of "also" uses it too
}

void OverlayPlugin::changeMode()
{
    if (i2pModeFrom(setting(QString(keys::i2p::OverlayMode), QString()).toString()) == m_mode) return;
    const bool was = m_running || m_gapTimer.isActive();
    const QList<Room> rooms = m_rooms.values();   // nothing of one identity is carried over to the other
    for (const Room &r : rooms) leaveRoom(r.id);
    stop();
    if (m_node) {
        m_node->waitStopped(3000);
        delete m_node;
    }
    for (auto it = m_outPms.begin(); it != m_outPms.end(); ++it) pmStatus(*it, PmDelivery::NotDelivered, MX_TR("the connection mode changed"));
    m_outPms.clear();
    m_pmPartners.clear();
    m_pmVerdicts.clear();
    m_pmVerdictOrder.clear();
    m_users.clear();
    m_heldPresence.clear();   // [i2p-3] (stop() did, and nothing came since: said here too)
    m_rooms.clear();
    m_find.clear();
    m_directory.clear();
    chatInit();
    takeIdentity();
    loadHashLinks();
    if (!hiddenMode() && !m_haveSharedList && m_library) m_allShared = m_library->sharedFiles();   // the core gives none to a hidden network
    if (m_haveSharedList || !m_allShared.isEmpty()) applyShared();
    qCInfo(lcOverlay) << "OctoMX network mode:" << (hiddenMode() ? "only over I2P" : m_mode == I2pMode::Also ? "also over I2P" : "normal");
    Q_EMIT events(m_events)->roomListChanged();
    if (was) start();
}

void OverlayPlugin::applyShared()
{
    useShared(hiddenMode() ? QList<SharedFile>() : m_allShared);
}

// The core pings a user by connecting to the address he announced. Not from the hidden identity.
bool OverlayPlugin::ping(quint32 token, const SearchSource &)
{
    if (!hiddenMode()) return false;
    QTimer::singleShot(0, this, [this, token] { Q_EMIT pingResult(token, -1); });
    return true;
}

void OverlayPlugin::makeNode()
{
    // [i2p-1] first contact through the trackers only when the user allows it: they see the I2P address
    const QStringList trackers = setting(QString(keys::i2p::OverlayTrackers), false).toBool() ? setting(QString(keys::i2p::Trackers), QStringList()).toStringList() : QStringList();
    if (hiddenMode()) {
        auto *n = new I2pNode(m_ctx.i2p, this);
        n->setTrackers(trackers);
        m_node = n;
    } else if (m_mode == I2pMode::Also && m_ctx.i2p) {
        m_node = new BothNode(m_ctx.i2p, trackers, this);
    } else {
        m_node = new RatsNode(this);
    }
}

void OverlayPlugin::init(const PluginContext &ctx)
{
    m_ctx = ctx;
    m_slots = ctx.uploadSlots;   // [net-3]
    if (m_slots) connect(m_slots, &UploadSlots::slotsFreed, this, [this] { if (m_running) { promoteQueue(); sendQueuePositions(); } });
    m_dataDir = ctx.dataDir.isEmpty() && !ctx.profileDir.isEmpty() ? ctx.profileDir + QStringLiteral("/overlay")
                                                                    : ctx.dataDir;
    m_screenName = ctx.screenName;
    if (m_ctx.settings) {
        const QString s = m_ctx.settings->s(QString(keys::identity::ScreenName));
        if (!s.isEmpty()) m_screenName = s;
        connect(m_ctx.settings, &Settings::changed, this, [this](const QString &key, const QVariant &v) {
            if (key == QLatin1String(keys::identity::ScreenName) && !v.toString().isEmpty()) {
                m_screenName = v.toString();
                updateDisplayName();
                if (m_running) {
                    announcePresence();
                    for (Room &r : m_rooms) if (r.joined) roomHeartbeat(r);
                }
            } else if (key == QLatin1String(keys::identity::Connection) && m_running) {
                announcePresence();
                for (Room &r : m_rooms) if (r.joined) roomHeartbeat(r);   // [set-1] the room lists too
                m_announcedConn = connectionLabel();
            } else if (key == keys::i2p::OverlayMode) {   // [i2p-1]
                QTimer::singleShot(0, this, &OverlayPlugin::changeMode);
            } else if (key == keys::i2p::HiddenName && hiddenMode()) {
                updateDisplayName();
                if (m_running) {
                    announcePresence();
                    for (Room &r : m_rooms) if (r.joined) roomHeartbeat(r);
                }
            }
        });
    }
    m_openDir = m_dataDir;
    m_library = ctx.library;
    m_baseT = m_t;
    takeIdentity();
    if (!hiddenMode()) {
        m_openUser = localUser();
    } else {   // the open identity still names the user on the other networks
        Identity open;
        if (open.loadOrCreate(m_openDir)) {
            m_openUser.net = Net::Overlay;
            m_openUser.id = open.userId();
            m_openUser.name = shownName(m_screenName, m_openUser.id);
        }
    }
    loadHashLinks();
}

void OverlayPlugin::start()
{
    if (m_running) return;
    if (!m_id.isValid()) {
        // no data dir (tests without profile): ephemeral identity in a temp-like dir is not allowed
        // (tests must pass a profile): refuse to start.
        m_status.state = ConnState::Error;
        m_status.statusText = MX_TT("No identity (no profile directory)");
        Q_EMIT statusChanged(m_status);
        return;
    }
    if (const qint64 wait = m_notBeforeMs - nowMs(); wait > 0) {   // [i2p-1]
        m_gapTimer.start(int(wait));
        m_status.state = ConnState::Connecting;
        m_status.statusText = MX_TT("Waiting until %1, so that your two identities are not seen to follow each other")
                                  .num(QDateTime::fromMSecsSinceEpoch(m_notBeforeMs + 59999).toString(QStringLiteral("HH:mm")));
        Q_EMIT statusChanged(m_status);
        return;
    }
    RatsNodeConfig cfg;
    cfg.protocol = m_testOpts.protocol.isEmpty() ? QString::fromLatin1(kOverlayProtocol) : m_testOpts.protocol;
    const bool randomPorts = setting(QString(keys::connection::RandomizePorts), false).toBool();
    cfg.listenPort = m_testOpts.listenPort >= 0 ? static_cast<quint16>(m_testOpts.listenPort)
                     : randomPorts ? 0
                                   : static_cast<quint16>(setting(QString(keys::connection::TcpPort), 6699).toInt());
    if (!hiddenMode()) {   // [net-2] no OctoMX network through a proxy; with a chosen adapter every socket is bound to it
        // (librats takes an address, not an interface name; IPv6 off: IPv4 only)
        const mx::netpolicy::Verdict v = mx::netpolicy::verdict(Net::Overlay, m_ctx.settings);
        bool ok = true;
        QString why, logWhy;
        cfg.bindAddress = mx::netpolicy::bindAddressFor(m_ctx.settings, &ok, &why, &logWhy);
        if (!v.allowed || !ok) {
            m_status.state = ConnState::Error;
            // [lang-1] review 3: bindAddressFor() gives its reason as plain text (the adapter's name inside): read whole
            m_status.statusText = v.allowed ? TypedText::untyped(why) : v.reason.toTyped();
            Q_EMIT statusChanged(m_status);
            Q_EMIT logMessage(QStringLiteral("OctoMX overlay: %1").arg(v.allowed ? logWhy : v.logReason));   // [iss-10] the adapter marked
            return;
        }
    }
    cfg.dataDir = m_dataDir;
#ifdef MX_TEST_HOOKS   // [release] fault-injection hooks only exist when CMake option MX_TEST_HOOKS is ON
    {   // [engine-3] hidden test hook: corrupt the bytes we serve in "start-end"
        const QStringList r = setting(QString(keys::overlay::TestCorruptUploads), QString()).toString().split(QLatin1Char('-'));
        m_corruptStart = m_corruptEnd = 0;
        if (r.size() == 2 && r[0].toLongLong() >= 0 && r[1].toLongLong() > r[0].toLongLong()) {
            m_corruptStart = r[0].toLongLong();
            m_corruptEnd = r[1].toLongLong();
            qCWarning(lcOverlay) << "TEST HOOK: corrupting served bytes" << m_corruptStart << "-" << m_corruptEnd;
        }
    }
#else
    if (!setting(QString(keys::overlay::TestCorruptUploads), QString()).toString().isEmpty())
        qCWarning(lcOverlay) << "TEST HOOK unavailable: built without MX_TEST_HOOKS, overlay/testCorruptUploads ignored";
#endif
    cfg.maxPeers = setting(QString(keys::overlay::MaxPeers), 50).toInt();
    cfg.peerTarget = qMin(cfg.maxPeers, 30);
    cfg.dht = m_testOpts.dht;
    cfg.mdns = m_testOpts.mdns && setting(QString(keys::connection::BindInterface), QString()).toString().trimmed().isEmpty();
    cfg.pex = m_testOpts.pex;
    cfg.reconnect = m_testOpts.reconnect;
    {   // [ovl-2] instance tests on a shared host: no DHT rendezvous and no LAN discovery, so test
        // nodes find only their bootstrap peers and never meet real users (MX_OVERLAY_DISCOVERY=0)
        const QByteArray disc = qgetenv("MX_OVERLAY_DISCOVERY").trimmed().toLower();
        if (disc == "0" || disc == "off" || disc == "false") {
            cfg.dht = false;
            cfg.mdns = false;
            cfg.pex = false;
            cfg.reconnect = false;
            qCInfo(lcOverlay) << "discovery off (MX_OVERLAY_DISCOVERY): bootstrap peers only";
        }
        // MX_OVERLAY_FIREWALLED=1: behave like a node behind a NAT without a forwarded port (refuse direct
        // inbound links, announce no address, no hole punch): only connect-back and relayed circuits reach it
        if (qgetenv("MX_OVERLAY_FIREWALLED") == "1") {
            m_testOpts.firewalled = true;
            m_testOpts.advertise = false;
            qCInfo(lcOverlay) << "simulating a firewalled node (MX_OVERLAY_FIREWALLED)";
        }
    }
    cfg.relayServe = setting(QString(keys::overlay::Relay), true).toBool();
    // [diag-1] the core's port mapper forwards our ports when it can (PluginContext::coreMapsPorts)
    cfg.portMapping = !m_ctx.coreMapsPorts && setting(QString(keys::connection::Upnp), false).toBool();
    m_wantPort = cfg.listenPort;
    cfg.punch = !m_testOpts.firewalled;   // [ovl-2] the test firewall: a NAT that no punch opens
    cfg.json = false;
    cfg.pubsub = true;
    cfg.channels = {QString::fromLatin1(kCtlChannel), QString::fromLatin1(kDataChannel)};
    if (!m_node) {
        makeNode();   // [i2p-1]
        m_node->setMeter(m_ctx.limiter, Net::Overlay, QString::fromLatin1(kDataChannel));   // [glue-3] [bw-2] only file data is charged
        connect(m_node, &RatsNode::peerConnected, this, &OverlayPlugin::onPeerConnected);
        connect(m_node, &RatsNode::peerDisconnected, this, &OverlayPlugin::onPeerDisconnected);
        connect(m_node, &RatsNode::peerRerouted, this, [this](const QString &id) {
            qCDebug(lcOverlay) << "peer" << id.left(8) << "moved to another link";
            sendHello(id);
            // [ovl-2] librats: what was sent on the replaced route may not have arrived. Ask again for
            // what is still unanswered (duplicates are harmless: answers are matched by request id)
            for (auto it = m_browse.begin(); it != m_browse.end(); ++it)
                if (it->nodeId == id && it->got == 0) {
                    QJsonObject q;
                    q[QStringLiteral("t")] = QStringLiteral("browse_req");
                    q[QStringLiteral("v")] = kWireVersion;
                    q[QStringLiteral("rid")] = it->rid;
                    sendRaw(id, q);
                }
            for (const WhoisReq &w : std::as_const(m_whois))
                if (nodeForUser(w.user.id) == id) {
                    QJsonObject q;
                    q[QStringLiteral("t")] = QStringLiteral("whois_req");
                    q[QStringLiteral("v")] = kWireVersion;
                    q[QStringLiteral("rid")] = w.rid;
                    sendRaw(id, q);
                }
            for (auto &src : m_sources)
                if (src && src->nodeId() == id) src->linkMoved();
            // [bw-2] and our own answers to it (the asker drops duplicates)
            for (const SentAnswer &a : std::as_const(m_sentAnswers))
                if (a.nodeId == id && nowMs() - a.ms < 10000) sendRaw(id, a.msg);
        });
        connect(m_node, &RatsNode::bytesReceived, this, &OverlayPlugin::onBytes);
        connect(m_node, &RatsNode::topicMessage, this, &OverlayPlugin::onTopic);
        connect(m_node, &RatsNode::peerWritable, this, [this](const QString &id) {
            for (UploadSession *s : m_uploads)
                if (s->nodeId == id) pumpUpload(s);
        });
    }
    QString err;
    if (!m_node->start(cfg, &err)) {
        m_status.state = ConnState::Error;
        m_status.statusText = MX_TT("Cannot start: %1").maybe(err);
        Q_EMIT statusChanged(m_status);
        return;
    }
    m_running = true;
    m_startedAt.start();
    m_onlineSinceMs = nowMs();
    if (hiddenMode()) m_onlineSinceMs = 0;   // [i2p-1] not told: an open user came or left at that moment
    noteIdentityUsed();
    m_sawInbound = false;
    m_lastPresenceMs = m_lastHeartbeatMs = m_lastDirectoryMs = 0;
    m_lastBootstrapMs = 0;
    subscribeTopic(QString::fromLatin1(kTopicPresence), 32 * 1024);
    subscribeTopic(QString::fromLatin1(kTopicRooms), 32 * 1024);
    subscribeTopic(QString::fromLatin1(kTopicSearch), 32 * 1024);
    subscribeTopic(QString::fromLatin1(kTopicRelay), 16 * 1024);
    subscribeTopic(QString::fromLatin1(kTopicHashLinks), 32 * 1024);
    for (Room &r : m_rooms)
        if (r.joined) subscribeTopic(r.topicStr, 8 * 1024);
    m_tick.start();
    m_relayTopics.clear();
    relayRoomTopics();   // [ovl-2] the default rooms at once, announced ones as they come
    dialBootstrap();
    qCInfo(lcOverlay) << "overlay node" << m_node->nodeId().left(8) << "user" << userText(m_displayName) << "port"
                      << m_node->listenPort();
    Q_EMIT logMessage(QStringLiteral("OctoMX overlay: %1 listening on port %2").arg(userText(m_displayName), QString::number(m_node->listenPort())));
    updateStatus(true);
}

void OverlayPlugin::stop()
{
    m_hlUsersSinceMs = 0;   // [iss-47] B11 links published from now on are held until users are here again
    // [i2p-1] the times heard by this identity, in this run. [i2p-2] Forgotten after the bye, which follows them
    // too (it used to go with the own clock)
    // [i2p-3] and the presences it holds for later links: the other identity never passes on what this one heard
    auto forgetClock = [this] {
        m_peerClock.clear();
        m_heldPresence.clear();
    };
    if (m_gapTimer.isActive()) {   // [i2p-1]
        m_gapTimer.stop();
        updateStatus(true);
    }
    if (!m_running) return forgetClock();
    noteIdentityUsed();
    // tell rooms + presence we leave (best effort: the node is torn down right after)
    for (Room &r : m_rooms)
        if (r.joined) publishSigned(r.topicStr, newBody("part"));
    publishSigned(QString::fromLatin1(kTopicPresence), newBody("bye"));
    forgetClock();
    m_running = false;
    m_tick.stop();
    finishSearches(true);
    for (auto it = m_browse.begin(); it != m_browse.end(); ++it)
        Q_EMIT browseFailed(it.key(), it->user, MX_TR("Disconnected"));
    m_browse.clear();
    m_whois.clear();
    for (auto &list : m_pending)
        for (Pending &p : list)
            if (p.done) p.done(false);
    m_pending.clear();
    const QList<UploadSession *> ups = m_uploads.values();
    for (UploadSession *s : ups) closeUpload(s, QStringLiteral("stopped"), false);
    for (auto &src : m_sources)
        if (src) src->fail(MX_TT("Disconnected"));
    if (m_node) m_node->stop();
    m_peers.clear();
    m_nodeUser.clear();
    for (auto it = m_users.begin(); it != m_users.end(); ++it) {
        if (it->online) {
            it->online = false;
            Q_EMIT events(m_events)->userPresence(userRefFor(it.key()), false, it->files, it->conn);
        }
        it->direct = false;
    }
    for (Room &r : m_rooms) {
        if (!r.members.isEmpty()) {
            r.members.clear();
            Q_EMIT events(m_events)->roomUsersChanged(r.id);
        }
    }
    saveHashLinks();
    updateStatus(true);
    Q_EMIT serversChanged();
}

// ------------------------------------------------------------------------------------- peers
void OverlayPlugin::onPeerConnected(const RatsPeer &p)
{
    qCDebug(lcOverlay) << "peer up" << p.id.left(8) << userText(p.address) << (p.inbound ? "in" : "out") << p.transport;
    if (m_testOpts.firewalled && p.inbound && p.transport != QLatin1String("relay")) {
        // [ovl-2] tests: behave like a node behind a NAT without a forwarded port
        qCDebug(lcOverlay) << "firewalled (test): refusing direct inbound link from" << p.id.left(8);
        m_node->disconnectPeer(p.id);
        return;
    }
    PeerState &st = m_peers[p.id];
    st.address = p.address;
    st.inbound = p.inbound;
    st.transport = p.transport;   // [diag-1]
    st.connectedMs = nowMs();
    st.lastRxMs = st.connectedMs;
    st.lastPingMs = 0;
    st.hello = false;
    st.presenceSyncLeft = kPresenceSyncMax;   // [i2p-3]
    if (p.inbound) m_sawInbound = true;
    if (p.inbound && p.transport != QLatin1String("relay") && p.transport != QLatin1String("i2p")) {   // [diag-1]
        if (p.transport == QLatin1String("udp")) m_inboundUdp = true;
        else m_inboundTcp = true;
    }
    sendHello(p.id);   // [i2p-2] hidden with no time heard: the coarse time (wireNow()), so it no longer waits for the other's
    // [ovl-2] queued messages wait for the peer's verified hello (flushPending in onHello): a link that
    // drops right after it came up (a firewall, a lost duplicate) used to swallow them as "sent"
    Q_EMIT serversChanged();
}

void OverlayPlugin::onPeerDisconnected(const QString &nodeId, const QString &reason)
{
    // a quick restart of the same peer (same node id) may already have a newer live link
    const bool still = m_node && m_node->isConnected(nodeId);
    qCDebug(lcOverlay) << "peer down" << nodeId.left(8) << reason << (still ? "(another link is live)" : "");
    if (still) return;
    dropPeer(nodeId, reason);
}

void OverlayPlugin::dropPeer(const QString &nodeId, const QString &)
{
    if (!m_peers.contains(nodeId)) return;
    m_peers.remove(nodeId);
    m_lastPeerLostMs = nowMs();
    const QString uid = m_nodeUser.take(nodeId);
    if (!uid.isEmpty()) {
        auto it = m_users.find(uid);
        if (it != m_users.end() && it->nodeId == nodeId) {
            it->direct = false;
            // [ovl-2] the last link to a direct peer went: they quit, crashed or lost their connection.
            // Offline within seconds, unless they answer a ping through the mesh (still reachable via
            // other users); older nodes cannot answer, they come back with their next presence.
            if (it->online) {
                if (it->has("ping") && !m_peers.isEmpty()) startPing(uid);
                else userWentOffline(uid, MX_TT("connection lost"));
            }
        }
    }
    dropPeerUploads(nodeId);
    for (auto &src : m_sources)
        if (src && src->nodeId() == nodeId) src->peerGone();
    // [ovl-2] a browse that got nothing yet: ask once more (reconnecting, connect-back, relay)
    QList<quint32> again;
    for (auto it = m_browse.begin(); it != m_browse.end(); ++it)
        if (it->nodeId == nodeId && it->got == 0 && !it->resent) {
            it->resent = true;
            again << it.key();
        }
    for (quint32 id : again) sendBrowseRequest(id);
    Q_EMIT serversChanged();
}

QStringList OverlayPlugin::ourAddresses() const
{
    QStringList out;
    if (!m_node || !m_testOpts.advertise) return out;
    if (!m_node->i2pAddress().isEmpty()) out << m_node->i2pAddress();   // [i2p-1] first: an old node skips it
    if (hiddenMode()) return out;
    const quint16 port = m_node->listenPort();
    if (!m_testOpts.publicFirst.isEmpty()) out << m_testOpts.publicFirst;
    for (const QString &a : m_node->observedAddresses())
        if (!out.contains(a)) out << a;
    QStringList loop;
    for (const QHostAddress &ha : QNetworkInterface::allAddresses()) {
        if (ha.protocol() != QAbstractSocket::IPv4Protocol) continue;
        const QString s = QStringLiteral("%1:%2").arg(ha.toString()).arg(port);
        if (ha.isLoopback()) loop << s;
        else if (!out.contains(s)) out << s;
    }
    out += loop;
    while (out.size() > 8) out.removeLast();
    return out;
}

void OverlayPlugin::rememberAnswer(const QString &nodeId, const QJsonObject &msg)
{
    const qint64 now = nowMs();
    while (!m_sentAnswers.isEmpty() && (now - m_sentAnswers.first().ms >= 10000 || m_sentAnswers.size() >= 64))
        m_sentAnswers.removeFirst();
    m_sentAnswers.append(SentAnswer{nodeId, msg, now});
}

void OverlayPlugin::sendRaw(const QString &nodeId, const QJsonObject &msg)
{
    if (!m_node || !speaks(jStr(msg, "t", 32))) return;
    m_node->sendBytes(nodeId, QString::fromLatin1(kCtlChannel), encodeControl(msg));
}

void OverlayPlugin::sendUrgent(const QString &nodeId, const QJsonObject &msg)
{
    if (!m_node || !speaks(jStr(msg, "t", 32))) return;
    m_node->sendBytesUrgent(nodeId, QString::fromLatin1(kCtlChannel), encodeControl(msg));
}

void OverlayPlugin::sendHello(const QString &nodeId)
{
    if (!m_node) return;
    QJsonObject h;
    h[QStringLiteral("t")] = QStringLiteral("hello");
    h[QStringLiteral("v")] = kWireVersion;
    const QString node = m_node->nodeIdFor(nodeId);
    const QString x = QString::fromLatin1(m_id.boxPublicKey().toHex());
    const qint64 ts = wireNow();   // [i2p-2] hidden, coarse until a time is heard
    h[QStringLiteral("user")] = m_userId;
    h[QStringLiteral("node")] = node;
    h[QStringLiteral("x")] = x;
    h[QStringLiteral("name")] = m_displayName;
    h[QStringLiteral("ts")] = static_cast<double>(ts);
    h[QStringLiteral("client")] = m_ctx.clientName.isEmpty() ? QStringLiteral("OctoMX") : m_ctx.clientName;
    h[QStringLiteral("ver")] = m_ctx.clientVersion.isEmpty() ? QStringLiteral(MX_VERSION_STRING) : m_ctx.clientVersion;
    h[QStringLiteral("files")] = m_shared.size();
    h[QStringLiteral("conn")] = connectionLabel();
    h[QStringLiteral("since")] = static_cast<double>(m_onlineSinceMs);
    QJsonArray addrs;
    for (const QString &a : ourAddresses()) addrs << a;
    h[QStringLiteral("addrs")] = addrs;
    h[QStringLiteral("caps")] = ourCaps();   // [ovl-2]
    const QByteArray toSign = QStringLiteral("hello\n%1\n%2\n%3\n%4").arg(node, x, m_displayName).arg(ts).toUtf8();
    h[QStringLiteral("sig")] = QString::fromLatin1(m_id.sign(toSign).toHex());
    sendRaw(nodeId, h);
}

void OverlayPlugin::onHello(const QString &nodeId, const QJsonObject &o)
{
    auto pit = m_peers.find(nodeId);
    if (pit == m_peers.end()) return;
    const QString user = jStr(o, "user", 64).toLower();
    const QString node = jStr(o, "node", 64).toLower();
    const QString x = jStr(o, "x", 64).toLower();
    const QString name = cleanText(jStr(o, "name", 48), 48);
    const qint64 ts = jInt(o, "ts", 0);
    const QByteArray sig = QByteArray::fromHex(jStr(o, "sig", 128).toLatin1());
    if (!isHex(user, 64) || !isHex(x, 64) || node != nodeId || name.isEmpty()) {
        qCInfo(lcOverlay) << "bad hello from" << nodeId.left(8);
        m_node->disconnectPeer(nodeId);
        return;
    }
    const QByteArray toSign = QStringLiteral("hello\n%1\n%2\n%3\n%4").arg(node, x, name).arg(ts).toUtf8();
    if (!verifySignature(QByteArray::fromHex(user.toLatin1()), toSign, sig)) {
        qCInfo(lcOverlay) << "hello signature invalid from" << nodeId.left(8);
        m_node->disconnectPeer(nodeId);
        return;
    }
    if (user == m_userId) {   // a second instance with our identity (or ourselves via a loop)
        m_node->disconnectPeer(nodeId);
        return;
    }
    notePeerClock(user, ts);   // [i2p-1]
    // another connection of the same user replaces the old mapping
    const QString old = m_nodeUser.value(nodeId);
    const bool firstHello = !pit->hello;   // [i2p-3]
    pit->hello = true;
    pit->userId = user;
    m_nodeUser[nodeId] = user;
    UserInfo &u = m_users[user];
    const QString before = u.nodeId;   // [i2p-1] known by another id (its presence names the one of its open links)
    u.name = name;
    u.nodeId = nodeId;
    u.xpub = QByteArray::fromHex(x.toLatin1());
    u.files = static_cast<int>(qBound(qint64(0), jInt(o, "files", 0), qint64(10000000)));
    u.conn = cleanText(jStr(o, "conn", 24), 24);
    u.client = cleanText(jStr(o, "client", 32) + QLatin1Char(' ') + jStr(o, "ver", 16), 48);
    u.sinceMs = jInt(o, "since", 0);
    u.addrs.clear();
    for (const QJsonValue &v : jArr(o, "addrs", 8))
        if (v.isString()) u.addrs << cleanText(v.toString(), 64);
    if (!pit->address.isEmpty() && !u.addrs.contains(pit->address) && !pit->inbound) u.addrs.prepend(pit->address);
    u.caps.clear();
    for (const QJsonValue &v : jArr(o, "caps", 16))
        if (v.isString()) u.caps << cleanText(v.toString(), 16);
    u.lastSeenMs = nowMs();
    u.direct = true;
    u.pingSentMs = 0;
    setUserOnline(user, true);
    pmRetryFor(user);   // [ovl-2] a fresh direct link: undelivered messages go now
    Q_UNUSED(old)
    // messages that arrived before the hello
    const QList<QByteArray> early = pit->early;
    pit->early.clear();
    for (const QByteArray &b : early) {
        QJsonObject m;
        if (decodeControl(b, &m)) handleControl(nodeId, m);
    }
    flushPending(nodeId);
    flushPending(nodeId, QStringLiteral("u:") + user);   // [ovl-2] queued before its node was known
    if (before != nodeId && !m_peers.contains(before)) flushPending(nodeId, before);
    for (const QString &a : std::as_const(u.addrs)) m_node->learnAddress(a);
    if (firstHello) sendPresenceSync(nodeId);   // [i2p-3]
    Q_EMIT serversChanged();
}

bool OverlayPlugin::sendToNode(const QString &nodeId, const QJsonObject &msg, const QStringList &addrs,
                               std::function<void(bool)> done)
{
    if (!m_node || !m_running || !isHex(nodeId, 64) || !speaks(jStr(msg, "t", 32))) {
        if (done) done(false);
        return false;
    }
    if (m_peers.contains(nodeId) && m_peers.value(nodeId).hello) {
        sendRaw(nodeId, msg);
        if (done) done(true);
        return true;
    }
    QList<Pending> &q = m_pending[nodeId];
    if (q.size() >= 64) {
        if (done) done(false);
        return false;
    }
    qCDebug(lcOverlay) << "not connected to" << nodeId.left(8) << ": queueing" << jStr(msg, "t", 16) << "and dialling" << userText(addrs);
    q.append(Pending{encodeControl(msg), nowMs() + m_t.dialWaitMs, std::move(done)});
    if (q.size() == 1) {
        for (const QString &a : addrs) m_node->connectTo(a);
        requestReach(nodeId);   // [ovl-2] connect-back and relay circuit when the dial cannot work
    }
    return true;
}

bool OverlayPlugin::sendToUser(const QString &userId, const QJsonObject &msg, std::function<void(bool)> done)
{
    const UserInfo *u = user(userId);
    if (!u || !m_running || !m_node || !speaks(jStr(msg, "t", 32))) {
        if (done) done(false);
        return false;
    }
    if (u->nodeId.isEmpty()) {
        // [ovl-2] seen (in a room) but its node is not known yet (a 4.2 member before its presence): queue
        // by user and ask it through the mesh to connect to us; its hello delivers the queue
        const QString key = QStringLiteral("u:") + userId.toLower();
        QList<Pending> &q = m_pending[key];
        if (q.size() >= 64) {
            if (done) done(false);
            return false;
        }
        q.append(Pending{encodeControl(msg), nowMs() + m_t.dialWaitMs, std::move(done)});
        if (nowMs() - m_reachAskedMs.value(key, 0) > 5000) {
            m_reachAskedMs.insert(key, nowMs());
            QJsonObject x;
            x[QStringLiteral("node")] = m_node->nodeId();
            QJsonArray addrs;
            for (const QString &a : ourAddresses()) addrs << a;
            x[QStringLiteral("addrs")] = addrs;
            publishRelay("reach", userId.toLower(), x);
        }
        return true;
    }
    return sendToNode(u->nodeId, msg, u->addrs, std::move(done));
}

void OverlayPlugin::flushPending(const QString &nodeId, const QString &key)
{
    auto it = m_pending.find(key.isEmpty() ? nodeId : key);
    if (it == m_pending.end()) return;
    const QList<Pending> list = it.value();
    m_pending.erase(it);
    for (const Pending &p : list) {
        m_node->sendBytes(nodeId, QString::fromLatin1(kCtlChannel), p.bytes);
        if (p.done) p.done(true);
    }
}

void OverlayPlugin::expirePending()
{
    const qint64 now = nowMs();
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        QList<Pending> keep;
        QList<Pending> expired;
        for (Pending &p : it.value()) (p.expiresMs < now ? expired : keep).append(p);
        it.value() = keep;
        if (!expired.isEmpty())
            qCDebug(lcOverlay) << expired.size() << "queued message(s) to" << it.key().left(8) << "expired (not connected)";
        for (Pending &p : expired)
            if (p.done) p.done(false);
        if (it.value().isEmpty()) it = m_pending.erase(it);
        else ++it;
    }
}

bool OverlayPlugin::sendDataFrame(const QString &nodeId, const QByteArray &frame)
{
    return m_node && !hiddenMode() && m_node->sendBytes(nodeId, QString::fromLatin1(kDataChannel), frame);
}

bool OverlayPlugin::isWritable(const QString &nodeId) const
{
    return m_node && m_node->isWritable(nodeId);
}

const OverlayPlugin::UserInfo *OverlayPlugin::user(const QString &userId) const
{
    auto it = m_users.constFind(userId.toLower());
    return it == m_users.constEnd() ? nullptr : &it.value();
}

QString OverlayPlugin::nodeForUser(const QString &userId) const
{
    const UserInfo *u = user(userId);
    return u ? u->nodeId : QString();
}

UserRef OverlayPlugin::userRefFor(const QString &userId) const
{
    UserRef r;
    r.net = Net::Overlay;
    r.id = userId;
    const UserInfo *u = user(userId);
    r.name = u && !u->name.isEmpty() ? u->name : QStringLiteral("User_%1").arg(idSuffix(userId));
    if (u)
        for (const QString &a : u->addrs)   // [i2p-1] an I2P address is nothing the core can connect to
            if (!I2pNode::isI2pAddress(a)) {
                r.address = a;
                break;
            }
    return r;
}

int OverlayPlugin::connectedUsers() const
{
    int n = 0;
    for (const PeerState &p : m_peers) n += p.hello ? 1 : 0;
    return n;
}

// --------------------------------------------------------------------------------- dispatch
void OverlayPlugin::onBytes(const QString &nodeId, const QString &channel, const QByteArray &bytes)
{
    auto pit = m_peers.find(nodeId);
    if (pit == m_peers.end()) {
        // [ovl-2] bytes from a peer we think is gone: librats still holds a link (a missed or out of
        // order connect / disconnect event). Take it up again instead of dropping everything it says.
        if (!m_node || !m_node->isConnected(nodeId)) return;
        reconcilePeers();
        pit = m_peers.find(nodeId);
        if (pit == m_peers.end()) return;
    }
    pit->lastRxMs = nowMs();
    if (channel == QLatin1String(kDataChannel)) {
        if (!hiddenMode()) onDataFrame(nodeId, bytes);
        return;
    }
    if (!m_peerGate.allow(nodeId)) {
        if (++pit->dropped == 2000) {
            qCInfo(lcOverlay) << "peer" << nodeId.left(8) << "floods control messages: disconnecting";
            m_node->disconnectPeer(nodeId);
        }
        return;
    }
    if (bytes.size() > 4 * 1024 * 1024) return;
    if (!pit->hello) {
        QJsonObject o;
        if (!decodeControl(bytes, &o, 64 * 1024)) return;
        if (jStr(o, "t", 16) == QLatin1String("hello")) {
            onHello(nodeId, o);
        } else if (pit->early.size() < 64) {
            pit->early << bytes;
        }
        return;
    }
    QJsonObject o;
    if (!decodeControl(bytes, &o)) return;
    handleControl(nodeId, o);
}

void OverlayPlugin::handleControl(const QString &nodeId, const QJsonObject &o)
{
    const QString t = jStr(o, "t", 32);
    if (jInt(o, "v", kWireVersion) > 255 || !speaks(t)) return;
    if (t == QLatin1String("hello")) return onHello(nodeId, o);
    const QString uid = m_nodeUser.value(nodeId);
    if (uid.isEmpty()) {
        qCDebug(lcOverlay) << "dropping" << t << "from" << nodeId.left(8) << "(no hello)";
        return;
    }
    if (t == QLatin1String("pm")) return onPm(uid, o, false, nodeId);
    if (t == QLatin1String("pm_ack")) return onPmAck(uid, jStr(o, "id", 64));   // [ovl-2]
    if (t == QLatin1String("pm_err")) return onPmRefused(uid, jStr(o, "id", 64), jStr(o, "reason", 16));
    if (t == QLatin1String("browse_req")) return onBrowseRequest(nodeId, o);
    if (t == QLatin1String("browse") || t == QLatin1String("browse_err")) return onBrowse(nodeId, o);
    if (t == QLatin1String("whois_req")) return onWhoisRequest(nodeId, o);
    if (t == QLatin1String("whois")) return onWhois(nodeId, o, false);
    if (t == QLatin1String("whois_err")) return onWhois(nodeId, o, true);
    if (t == QLatin1String("hist_req")) return onHistoryRequest(nodeId, o);
    if (t == QLatin1String("pres_sync")) return onPresenceSync(nodeId, o);   // [i2p-3]
    if (t == QLatin1String("hist")) return onHistory(nodeId, o);
    if (t == QLatin1String("hits")) return onHits(nodeId, o);
    if (t == QLatin1String("src")) return onSources(nodeId, o);
    if (t == QLatin1String("hl")) return onHashLinkAnswer(nodeId, o);
    if (t == QLatin1String("get_open")) return onGetOpen(nodeId, o);
    if (t == QLatin1String("get")) return onGet(nodeId, o);
    if (t == QLatin1String("get_cancel")) return onGetClose(nodeId, o, true);
    if (t == QLatin1String("get_close")) return onGetClose(nodeId, o, false);
    if (t == QLatin1String("slot")) return onSlot(nodeId, o);
    if (t == QLatin1String("have")) return onHave(nodeId, o);   // [up-1]
    if (t == QLatin1String("got")) return onGot(nodeId, o);
    if (t == QLatin1String("hs_req")) return onHashSetRequest(nodeId, o);   // [engine-3]
    if (t == QLatin1String("hs")) return onHashSetAnswer(nodeId, o);
    if (t == QLatin1String("probe")) return onProbeRequest(nodeId, o);   // [diag-1]
    if (t == QLatin1String("probed")) return onProbeAnswer(nodeId, o);
    if (t == QLatin1String("ping")) {
        QJsonObject p;
        p[QStringLiteral("t")] = QStringLiteral("pong");
        p[QStringLiteral("v")] = kWireVersion;
        p[QStringLiteral("ts")] = o.value(QStringLiteral("ts"));
        sendRaw(nodeId, p);
        return;
    }
    // unknown types are ignored (forward compatibility)
}

// --------------------------------------------------------------------------------- envelopes
QJsonObject OverlayPlugin::newBody(const char *type) const
{
    QJsonObject b;
    b[QStringLiteral("t")] = QString::fromLatin1(type);
    b[QStringLiteral("v")] = kWireVersion;
    b[QStringLiteral("id")] = randomId();
    b[QStringLiteral("ts")] = static_cast<double>(wireNow());
    b[QStringLiteral("name")] = m_displayName;
    return b;
}

QByteArray OverlayPlugin::makeEnvelope(const QString &topic, const QJsonObject &body) const
{
    const QByteArray b = QJsonDocument(body).toJson(QJsonDocument::Compact);
    QByteArray env;
    env.reserve(kEnvelopeHeader + b.size());
    env.append('S');
    env.append(char(kWireVersion));
    env.append(m_id.publicKey());
    env.append(m_id.sign(signedPart(topic, b)));
    env.append(b);
    return env;
}

void OverlayPlugin::publishSigned(const QString &topic, const QJsonObject &body)
{
    if (!m_node || !m_running || !speaks(topic)) return;
    const QByteArray env = makeEnvelope(topic, body);
    if (env.size() > maxBytesForTopic(topic)) {
        qCWarning(lcOverlay) << "envelope too large for" << topic << env.size();
        return;
    }
    m_seen.insert(jStr(body, "id", 64));
    m_node->publish(topic, env);
    countMessage(topic, true);   // [maps-1]
}

void OverlayPlugin::subscribeTopic(const QString &topic, int maxBytes)
{
    if (!m_node || !speaks(topic)) return;
    m_node->subscribe(topic, [maxBytes](const QString &tp, const QByteArray &data) {
        // runs on a librats thread: pure + thread-safe. Rejected messages are not relayed.
        return parseEnvelope(tp, data, maxBytes, true, nullptr, nullptr);
    });
}

void OverlayPlugin::onTopic(const QString &topic, const QString &, const QByteArray &data, const QString &carrier)
{
    QString uid;
    QJsonObject body;
    if (!parseEnvelope(topic, data, maxBytesForTopic(topic), true, &uid, &body)) return;
    if (uid == m_userId || !speaks(topic)) return;
    if (!m_seen.insert(jStr(body, "id", 64))) return;
    countMessage(topic, false);   // [maps-1]
    notePeerClock(uid, jInt(body, "ts", 0));   // [i2p-1]
    if (topic == QLatin1String(kTopicPresence)) {
        const QString t = jStr(body, "t", 16);
        if (t != QLatin1String("presence") && t != QLatin1String("bye")) return;
        if (!onPresence(uid, body, t == QLatin1String("bye"))) return;
        if (t == QLatin1String("presence")) {
            holdPresence(uid, data);   // [i2p-3]
            noteCarrier(uid, carrier, nowMs());   // [maps-1]
        } else {
            m_heldPresence.remove(uid);
        }
        return;
    }
    if (topic == QLatin1String(kTopicRooms)) return onDirectory(body);
    if (topic == QLatin1String(kTopicSearch)) return onSearchEnvelope(uid, body);
    if (topic == QLatin1String(kTopicRelay)) return onRelayEnvelope(uid, body);
    if (topic == QLatin1String(kTopicHashLinks)) return onHashLinkPublish(body);
    for (Room &r : m_rooms)
        if (r.joined && r.topicStr == topic) return onRoomEnvelope(r, uid, body, data, false);
}

// --------------------------------------------------------------------------------- presence
void OverlayPlugin::announcePresence()
{
    if (!m_running) return;
    QJsonObject b = newBody("presence");
    b[QStringLiteral("node")] = m_node->nodeId();
    b[QStringLiteral("x")] = QString::fromLatin1(m_id.boxPublicKey().toHex());
    QJsonArray addrs;
    for (const QString &a : ourAddresses()) addrs << a;
    b[QStringLiteral("addrs")] = addrs;
    b[QStringLiteral("files")] = m_shared.size();
    b[QStringLiteral("conn")] = connectionLabel();
    b[QStringLiteral("client")] = m_ctx.clientName.isEmpty() ? QStringLiteral("OctoMX") : m_ctx.clientName;
    b[QStringLiteral("ver")] = m_ctx.clientVersion.isEmpty() ? QStringLiteral(MX_VERSION_STRING) : m_ctx.clientVersion;
    b[QStringLiteral("since")] = static_cast<double>(m_onlineSinceMs);
    b[QStringLiteral("pi")] = qMax(1, m_t.presenceMs / 1000);   // [ovl-2] our announce interval (s)
    b[QStringLiteral("caps")] = ourCaps();
    m_lastPresenceMs = nowMs();
    publishSigned(QString::fromLatin1(kTopicPresence), b);
}

void OverlayPlugin::holdPresence(const QString &userId, const QByteArray &env)
{
    if (!m_heldPresence.contains(userId) && m_heldPresence.size() >= 1024) {   // the oldest goes
        auto oldest = m_heldPresence.begin();
        for (auto it = m_heldPresence.begin(); it != m_heldPresence.end(); ++it)
            if (it->rxMs < oldest->rxMs) oldest = it;
        m_heldPresence.erase(oldest);
    }
    m_heldPresence.insert(userId, {env, nowMs()});
}

// [i2p-3] a new link: the presences of the users online (not the peer's own, not ours: the hello tells those), the
// newest first. Unchanged, signed by their users; the receiver takes them as presence and passes them on to nobody
void OverlayPlugin::sendPresenceSync(const QString &nodeId)
{
    const QString peerUser = m_nodeUser.value(nodeId);
    const qint64 now = nowMs(), maxAge = 2LL * m_t.presenceMs + 30000;   // a relayed user's time-out (PROTOCOL.md 4)
    QList<QPair<qint64, QString>> fresh;
    for (auto it = m_heldPresence.cbegin(); it != m_heldPresence.cend(); ++it) {
        const auto u = m_users.constFind(it.key());
        if (it.key() == peerUser || u == m_users.cend() || !u->online || now - it->rxMs > maxAge) continue;
        fresh << qMakePair(it->rxMs, it.key());
    }
    std::sort(fresh.begin(), fresh.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    QJsonArray items, ages;   // ages: ms since each came here, so the receiver's time-out runs from then
    auto flush = [&] {
        if (items.isEmpty()) return;
        QJsonObject m;
        m[QStringLiteral("t")] = QStringLiteral("pres_sync");
        m[QStringLiteral("v")] = kWireVersion;
        m[QStringLiteral("items")] = items;
        m[QStringLiteral("ages")] = ages;
        sendRaw(nodeId, m);
        items = ages = QJsonArray();
    };
    for (int i = 0; i < fresh.size() && i < kPresenceSyncMax; ++i) {
        items << QString::fromLatin1(m_heldPresence.value(fresh[i].second).env.toBase64());
        const qint64 age = now - fresh[i].first;
        ages << static_cast<double>(hiddenMode() ? age / 5000 * 5000 : age);   // the hidden side: no exact times
        if (items.size() == 16) flush();
    }
    flush();
}

void OverlayPlugin::onPresenceSync(const QString &nodeId, const QJsonObject &o)
{
    auto pit = m_peers.find(nodeId);
    if (pit == m_peers.end()) return;
    const QString topic = QString::fromLatin1(kTopicPresence);
    const QJsonArray items = jArr(o, "items", 16), ages = jArr(o, "ages", 16);
    const qint64 maxAge = 2LL * m_t.presenceMs + 30000;
    for (int i = 0; i < items.size(); ++i) {
        const QJsonValue v = items.at(i);
        if (pit->presenceSyncLeft <= 0) return;   // a link brings this many, once
        --pit->presenceSyncLeft;
        if (!v.isString() || v.toString().size() > 2 * maxBytesForTopic(topic)) continue;
        const QByteArray raw = QByteArray::fromBase64(v.toString().toLatin1());
        QString uid;
        QJsonObject body;
        // signed by its user: a peer cannot make anyone appear. The time it carries is not taken as a peer's clock
        // (it may be minutes old): only what is said live counts for the hidden identity's time
        if (!parseEnvelope(topic, raw, maxBytesForTopic(topic), true, &uid, &body)) continue;
        if (uid == m_userId || !speaks(topic) || jStr(body, "t", 16) != QLatin1String("presence")) continue;
        if (!m_seen.insert(jStr(body, "id", 64))) continue;
        const qint64 age = qBound(qint64(0), static_cast<qint64>(ages.at(i).toDouble()), maxAge);
        if (!onPresence(uid, body, false, true)) continue;   // older than what we know of the user
        holdPresence(uid, raw);
        m_heldPresence[uid].rxMs = nowMs() - age;
        UserInfo &u = m_users[uid];
        if (!u.direct) u.lastSeenMs = nowMs() - age;   // seen then, not now
        noteCarrier(uid, nodeId, nowMs() - age);   // [maps-1]
    }
}

void OverlayPlugin::touchUser(const QString &userId, const QJsonObject &body, const QString &nodeId)
{
    UserInfo &u = m_users[userId];
    const QString name = cleanText(jStr(body, "name", 48), 48);
    if (!name.isEmpty()) u.name = name;
    if (isHex(nodeId, 64) && !u.direct) u.nodeId = nodeId.toLower();
    u.lastSeenMs = nowMs();
}

bool OverlayPlugin::onPresence(const QString &userId, const QJsonObject &b, bool bye, bool replayed)
{
    // [i2p-3] the times a user signs come from one clock, theirs: an older presence (late through the mesh, or
    // replayed by pres_sync) changes nothing of what a newer one said, and none brings back a user who quit after it
    const qint64 ts = jInt(b, "ts", 0);
    const auto known = m_users.find(userId);
    if (bye) {
        // [ovl-2] a bye is signed by the user: honour it also from a direct peer (it used to be ignored,
        // so a user who quit stayed Online until the link timed out)
        if (known != m_users.end()) {
            if (ts < known->presenceTs) return false;   // from before a newer presence (a restart)
            known->byeTs = qMax(known->byeTs, ts);
            known->lastSeenMs = 0;
            known->pingSentMs = 0;
            userWentOffline(userId, MX_TT("quit"));
        }
        return true;
    }
    if (known != m_users.end() && ts <= known->byeTs) return false;   // said before the quit
    if (known != m_users.end() && ts < known->presenceTs) {
        if (replayed) return false;
        // live through the mesh, but older than the newest one (their clock was set back): the user is there, what it
        // says is not taken
        known->lastSeenMs = nowMs();
        if (!known->online) {
            setUserOnline(userId, true);
            pmRetryFor(userId);
        }
        return false;
    }
    const QString node = jStr(b, "node", 64).toLower();
    touchUser(userId, b, node);
    UserInfo &u = m_users[userId];
    const QString x = jStr(b, "x", 64);
    if (isHex(x, 64)) u.xpub = QByteArray::fromHex(x.toLatin1());
    const int files = static_cast<int>(qBound(qint64(0), jInt(b, "files", 0), qint64(10000000)));
    const QString conn = cleanText(jStr(b, "conn", 24), 24);
    const bool changed = files != u.files || conn != u.conn;
    u.files = files;
    u.conn = conn;
    u.client = cleanText(jStr(b, "client", 32) + QLatin1Char(' ') + jStr(b, "ver", 16), 48);
    u.sinceMs = jInt(b, "since", 0);
    u.presenceIntervalSec = static_cast<int>(qBound(qint64(0), jInt(b, "pi", 0), qint64(3600)));
    if (b.contains(QStringLiteral("caps"))) {
        u.caps.clear();
        for (const QJsonValue &v : jArr(b, "caps", 16))
            if (v.isString()) u.caps << cleanText(v.toString(), 16);
    }
    u.pingSentMs = 0;
    u.presenceTs = qMax(u.presenceTs, ts);
    if (!u.direct) {
        u.addrs.clear();
        for (const QJsonValue &v : jArr(b, "addrs", 8))
            if (v.isString()) u.addrs << cleanText(v.toString(), 64);
        for (const QString &a : std::as_const(u.addrs)) m_node->learnAddress(a);   // [i2p-1]
    }
    if (!u.online || changed) {
        const bool cameBack = !u.online;
        u.online = false;   // force the signal
        setUserOnline(userId, true);
        if (cameBack) pmRetryFor(userId);
    }
    return true;
}

void OverlayPlugin::setUserOnline(const QString &userId, bool online)
{
    auto it = m_users.find(userId);
    if (it == m_users.end() || it->online == online) return;
    it->online = online;
    if (online) {
        it->offlineSinceMs = 0;
        it->offlineWhy.clear();
    }
    const int files = it->files;
    const QString conn = it->conn;
    Q_EMIT events(m_events)->userPresence(userRefFor(userId), online, files, conn);
    if (m_pmPartners.contains(userId)) {
        // [ovl-2] an open message window tells it too (System line; the core files it under the user)
        ChatMessage m;
        m.from = userRefFor(userId);
        m.kind = ChatKind::System;
        m.time = QDateTime::currentDateTime();
        const auto u = m_users.constFind(userId);
        const TypedText why = u == m_users.constEnd() ? TypedText() : u->offlineWhy;
        m.line = online ? MX_TT("%1 is online.").user(m.from.name)
                 : why.isEmpty() ? MX_TT("%1 is offline.").user(m.from.name)
                                 : MX_TT("%1 is offline (%2).").user(m.from.name).arg(why);   // [lang-1] review 3: typed
        m.text = m.line.english();
        Q_EMIT events(m_events)->messageReceived(m);
    }
}

// [ovl-2] everything that shows a user as present agrees: presence, room user lists, PM windows
void OverlayPlugin::userWentOffline(const QString &userId, const TypedText &why)
{
    auto it = m_users.find(userId);
    if (it == m_users.end()) return;
    it->pingSentMs = 0;
    if (!it->online) return;
    it->offlineSinceMs = nowMs();
    it->offlineWhy = why;
    for (Room &r : m_rooms) {
        if (!r.joined || !r.members.contains(userId)) continue;
        const Member mem = r.members.take(userId);
        // [lang-1] review 2: every reason is ours (userWentOffline)
        emitRoomLine(r, userId, mem.name, MX_TT("%1 has left the room (%2)").user(mem.name).arg(why), ChatKind::Part);
        Q_EMIT events(m_events)->roomUsersChanged(r.id);
    }
    setUserOnline(userId, false);
}

void OverlayPlugin::startPing(const QString &userId)
{
    auto it = m_users.find(userId);
    if (it == m_users.end()) return;
    it->pingSentMs = nowMs();
    it->pingId = randomId();
    qCDebug(lcOverlay) << "direct link to" << userText(it->name) << "lost: pinging through the mesh";
    QJsonObject x;
    x[QStringLiteral("pid")] = it->pingId;
    publishRelay("ping", userId, x);
}

qint64 OverlayPlugin::presenceTimeoutFor(const UserInfo &u) const
{
    if (u.presenceIntervalSec <= 0) return m_t.presenceTimeoutMs;   // older node: 120 s announcements
    return qMin<qint64>(m_t.presenceTimeoutMs, 2LL * u.presenceIntervalSec * 1000 + m_t.presenceGraceMs);
}

QJsonArray OverlayPlugin::ourCaps() const
{
    // [up-1] "part": serves files it is still downloading (slot "have" maps) and fetches from such
    // sources; get_close carries a reason
    if (hiddenMode()) return QJsonArray{QStringLiteral("pm_ack"), QStringLiteral("ping")};   // [i2p-1] chat only
    return QJsonArray{QStringLiteral("pm_ack"), QStringLiteral("reach"), QStringLiteral("ping"), QStringLiteral("part")};
}

// [ovl-2] liveness of verified links: a quiet link gets a "ping" (every node, 4.2 too, answers "pong");
// a link that stays silent is dropped, so a crashed direct peer is offline in seconds
void OverlayPlugin::checkLinks()
{
    const qint64 now = nowMs();
    QStringList dead;
    for (auto it = m_peers.begin(); it != m_peers.end(); ++it) {
        if (!it->hello) continue;
        const qint64 quiet = (now - it->lastRxMs) / (it->transport == QLatin1String("i2p") ? 8 : 1);   // [i2p-1] slow links
        if (quiet > m_t.linkDeadMs) {
            dead << it.key();
        } else if (quiet > m_t.linkIdlePingMs && now - it->lastPingMs > m_t.linkIdlePingMs) {
            it->lastPingMs = now;
            QJsonObject p;
            p[QStringLiteral("t")] = QStringLiteral("ping");
            p[QStringLiteral("v")] = kWireVersion;
            // [i2p-2] hidden: a number that counts up, not a time (the pong only echoes it)
            p[QStringLiteral("ts")] = static_cast<double>(hiddenMode() ? ++m_pingCount : wireNow());
            sendRaw(it.key(), p);
        }
    }
    for (const QString &id : dead) {
        qCDebug(lcOverlay) << "peer" << id.left(8) << "silent for" << m_t.linkDeadMs / 1000 << "s: dropping the link";
        if (m_node) m_node->disconnectPeer(id);
        dropPeer(id, MX_TR("no answer"));
    }
}

// [ovl-2] librats events are queued; a link can come back (or never be announced) between a disconnect
// and its handling. Bring m_peers in line with what librats really holds.
void OverlayPlugin::reconcilePeers()
{
    if (!m_node || !m_running) return;
    m_lastReconcileMs = nowMs();
    QSet<QString> live;
    for (const RatsPeer &p : m_node->peers()) {
        live.insert(p.id);
        if (!m_peers.contains(p.id)) {
            qCDebug(lcOverlay) << "peer" << p.id.left(8) << "is connected but was not known: taking it up";
            onPeerConnected(p);
        }
    }
    const QStringList known = m_peers.keys();
    for (const QString &id : known)
        if (!live.contains(id) && nowMs() - m_peers.value(id).connectedMs > 5000) dropPeer(id, QStringLiteral("gone"));
}

// [ovl-2] the target is not connected: dialling its addresses may not work (firewalled, NAT). Ask it
// through the mesh to connect back to us, and ask librats for a hole punch / relayed circuit.
void OverlayPlugin::requestReach(const QString &nodeId)
{
    if (!m_node || !m_running) return;
    const qint64 now = nowMs();
    if (now - m_reachAskedMs.value(nodeId, 0) < 5000) return;
    m_reachAskedMs.insert(nodeId, now);
    QString uid;
    for (auto it = m_users.cbegin(); it != m_users.cend(); ++it)
        if (it->nodeId == nodeId) { uid = it.key(); break; }
    if (!uid.isEmpty()) {
        QJsonObject x;
        x[QStringLiteral("node")] = m_node->nodeId();
        QJsonArray addrs;
        for (const QString &a : ourAddresses()) addrs << a;
        x[QStringLiteral("addrs")] = addrs;
        publishRelay("reach", uid, x);
    }
    m_node->reachPeer(nodeId);
}

void OverlayPlugin::onReachRequest(const QString &fromUser, const QJsonObject &b)
{
    const QString node = jStr(b, "node", 64).toLower();
    if (!isHex(node, 64) || !m_node) return;
    if (m_peers.contains(node) && m_peers.value(node).hello) return;   // a verified link exists already
    const qint64 now = nowMs();
    if (now - m_reachServedMs.value(fromUser, 0) < 5000) return;   // one connect-back per 5 s per user
    m_reachServedMs.insert(fromUser, now);
    if (m_reachServedMs.size() > 512) m_reachServedMs.clear();
    UserInfo &u = m_users[fromUser];
    if (u.name.isEmpty()) u.name = cleanText(jStr(b, "name", 48), 48);
    if (!u.direct) u.nodeId = node;
    int dialled = 0;
    for (const QJsonValue &v : jArr(b, "addrs", 8)) {
        if (!v.isString() || dialled >= 6) continue;
        m_node->connectTo(cleanText(v.toString(), 64));
        ++dialled;
    }
    // no relayed circuit from this side: the requester opens one itself, two would race and swap routes
    qCDebug(lcOverlay) << "connect-back for" << userText(u.name) << ":" << dialled << "address(es)";
}

UserRef OverlayPlugin::localUser() const
{
    if (m_userId.isEmpty()) return UserRef();   // no identity (no profile directory)
    UserRef r;
    r.net = Net::Overlay;
    r.id = m_userId;
    r.name = m_displayName;
    return r;
}

bool OverlayPlugin::isUserOnline(const UserRef &u) const
{
    const UserInfo *i = user(u.id);
    return i && i->online;
}

void OverlayPlugin::setHotlist(const QList<UserRef> &users)
{
    m_hotlist.clear();
    for (const UserRef &u : users)
        if (u.net == Net::Overlay && isHex(u.id, 64)) m_hotlist.insert(u.id.toLower());
}

// [net-3] an ignored user gets nothing from us: no browse list, no whois details, no upload. Ignoring
// someone also ends what they are downloading from us and takes them out of the queue.
void OverlayPlugin::setIgnored(const QList<UserRef> &users)
{
    m_ignoredIds.clear();
    m_ignoredNames.clear();
    for (const UserRef &u : users) {
        if (u.net != Net::Overlay && u.net != Net::Unknown) continue;
        if (isHex(u.id, 64)) m_ignoredIds.insert(u.id.toLower());
        else if (!u.name.isEmpty() && (u.id.isEmpty() || u.id == u.name)) m_ignoredNames << u.name;
    }
    QList<UploadSession *> drop;
    for (UploadSession *s : std::as_const(m_uploads))
        if (isIgnoredUser(s->userId)) drop << s;
    for (UploadSession *s : std::as_const(drop))
        closeUpload(s, QStringLiteral("unavailable"), true, TransferState::Cancelled, MX_TT("Stopped: the user is on your ignore list"));
}

bool OverlayPlugin::isIgnoredUser(const QString &userId) const
{
    if (userId.isEmpty()) return false;
    if (m_ignoredIds.contains(userId.toLower())) return true;
    if (m_ignoredNames.isEmpty()) return false;
    const UserRef u = userRefFor(userId.toLower());
    for (const QString &n : m_ignoredNames)
        if (!u.name.isEmpty() && n.compare(u.name, Qt::CaseInsensitive) == 0) return true;
    return false;
}

void OverlayPlugin::connectPeer(const QString &hostPort)
{
    if (m_node) m_node->connectTo(hostPort);
}

// --------------------------------------------------------------------------------- servers
QList<ServerEntry> OverlayPlugin::servers() const
{
    QList<ServerEntry> out;
    QSet<QString> addrs;
    if (m_node && m_running) {
        for (const RatsPeer &p : m_node->peers()) {
            ServerEntry e;
            e.net = Net::Overlay;
            e.id = p.id;
            const QString uid = m_nodeUser.value(p.id);
            const UserInfo *u = uid.isEmpty() ? nullptr : user(uid);
            e.name = u ? u->name : MX_TR("OctoMX peer %1").arg(outsideText(p.id.left(8)));
            e.ownName = !u;   // [lang-1]
            e.address = p.address;
            addrs.insert(p.address);
            e.state = u ? ConnState::Connected : ConnState::Connecting;
            if (u) {
                e.files = u->files;
                // [lang-1] the other side's program and line, and the direction in words of ours
                // [lang-1] review 3: the line type the peer sent is one of ours when it is a classic one ("T3 or Higher")
                e.description = (p.inbound ? MX_TT("%1, %2, in") : MX_TT("%1, %2, out")).user(u->client).maybe(u->conn);   // review 3: classic
                e.ownDescription = true;
            }
            out << e;
        }
    }
    for (const QString &b : setting(QString(keys::overlay::BootstrapPeers), QStringList()).toStringList()) {
        if (addrs.contains(b)) continue;
        ServerEntry e;
        e.net = Net::Overlay;
        e.id = b;
        e.name = MX_TR("Bootstrap peer");
        e.address = b;
        e.state = ConnState::Disconnected;
        e.isStatic = true;
        out << e;
    }
    return out;
}

void OverlayPlugin::addServer(const QString &address, const QString &)
{
    const QString a = address.trimmed();
    if (a.isEmpty()) return;
    if (m_ctx.settings) {
        QStringList l = m_ctx.settings->sl(QString(keys::overlay::BootstrapPeers));
        if (!l.contains(a)) {
            l << a;
            m_ctx.settings->setValue(QString(keys::overlay::BootstrapPeers), l);
        }
    }
    if (m_node && m_running) m_node->connectTo(a);
    Q_EMIT serversChanged();
}

void OverlayPlugin::removeServer(const QString &id)
{
    if (m_ctx.settings) {
        QStringList l = m_ctx.settings->sl(QString(keys::overlay::BootstrapPeers));
        if (l.removeAll(id) > 0) m_ctx.settings->setValue(QString(keys::overlay::BootstrapPeers), l);
    }
    if (m_node && isHex(id, 64)) m_node->disconnectPeer(id);
    Q_EMIT serversChanged();
}

void OverlayPlugin::connectServer(const QString &id)
{
    if (m_node && m_running && !isHex(id, 64)) m_node->connectTo(id);
}

void OverlayPlugin::disconnectServer(const QString &id)
{
    if (m_node && isHex(id, 64)) m_node->disconnectPeer(id);
}

void OverlayPlugin::dialBootstrap()
{
    if (!m_node || !m_running) return;
    m_lastBootstrapMs = nowMs();
    for (const QString &b : setting(QString(keys::overlay::BootstrapPeers), QStringList()).toStringList())
        m_node->connectTo(b);
}

// --------------------------------------------------------------------------------- periodic
void OverlayPlugin::tick()
{
    if (!m_running) return;
    ++m_tickCount;
    const qint64 now = nowMs();
    if (now - m_usedNotedMs > 60000) noteIdentityUsed();   // [i2p-1] a crash must not lose it
    const bool havePeers = !m_peers.isEmpty();
    // presence: soon after the first peer, then every presenceMs. [i2p-3] The first one once a peer's hello came: by
    // then the peer told the topics it takes (an I2P link sends them first), so the first presence is not lost
    const bool helloPeer = std::any_of(m_peers.cbegin(), m_peers.cend(), [](const PeerState &p) { return p.hello; });
    if (havePeers && (m_lastPresenceMs == 0 ? helloPeer && m_startedAt.elapsed() > 1000 : now - m_lastPresenceMs >= m_t.presenceMs))
        announcePresence();
    // [iss-47] B11 hash links nobody could hear when they were published: once users are here for 2 s (their topics known)
    if (!helloPeer) m_hlUsersSinceMs = 0;
    else if (m_hlUsersSinceMs == 0) m_hlUsersSinceMs = now;
    if (!m_hlHeld.isEmpty() && m_hlUsersSinceMs != 0 && now - m_hlUsersSinceMs >= 2000) sendHeldHashLinks();
    // [set-1] the connection type others see changed by itself (Settings > Queuing: another type while
    // this many uploads run): told at once, not at the next announcement a minute later
    if (const QString conn = connectionLabel(); conn != m_announcedConn) {
        const bool first = m_announcedConn.isEmpty();
        m_announcedConn = conn;
        if (!first && havePeers) {
            announcePresence();
            for (Room &r : m_rooms)
                if (r.joined) roomHeartbeat(r);
        }
    }
    if (now - m_lastHeartbeatMs >= m_t.heartbeatMs) {
        m_lastHeartbeatMs = now;
        for (Room &r : m_rooms)
            if (r.joined) roomHeartbeat(r);
    }
    if (now - m_lastDirectoryMs >= m_t.directoryMs) {
        m_lastDirectoryMs = now;
        announceRooms();
    }
    // users whose presence expired, and unanswered pings after a lost direct link
    QStringList gone, pingLost;
    for (auto it = m_users.begin(); it != m_users.end(); ++it) {
        if (!it->online || it->direct) continue;
        if (it->pingSentMs > 0 && now - it->pingSentMs > m_t.pingWaitMs) pingLost << it.key();
        else if (it->pingSentMs == 0 && now - it->lastSeenMs > presenceTimeoutFor(*it)) gone << it.key();
    }
    for (const QString &u : pingLost) userWentOffline(u, MX_TT("connection lost"));
    for (const QString &u : gone) userWentOffline(u, MX_TT("timed out"));
    if (now - m_lastReconcileMs > 5000) reconcilePeers();
    if (m_tickCount % 4 == 0) checkLinks();
    if (m_tickCount % 8 == 0) relayRoomTopics();
    pmTick();
    expireMembers();
    expirePending();
    expireRequests();
    finishSearches();
    askSources();
    uploadsTick();
    for (auto it = m_hlReqs.begin(); it != m_hlReqs.end();) {
        if (now - it->sentMs > 60000) it = m_hlReqs.erase(it);
        else ++it;
    }
    // alone: dial the bootstrap peers again (5 s after losing the last peer, then every minute)
    if (m_peers.isEmpty() && now - m_lastBootstrapMs > (now - m_lastPeerLostMs < 15000 ? 5000 : 60000)) dialBootstrap();
    if (m_tickCount % 4 == 0) updateStatus();
    // [iss-7] alone: one line a minute in the log (ports, DHT, what was dialled)
    if (m_tickCount % 240 == 0 && m_running && m_node && m_node->peerCount() == 0 && !hiddenMode())
        qCInfo(lcOverlay).noquote() << QStringLiteral("no other OctoMX user after %1 s: listen port %2, DHT port %3, %4 DHT nodes, "
                                                      "%5 peer address(es) known from before")
                                           .arg(QString::number(m_startedAt.elapsed() / 1000), QString::number(m_node->listenPort()), QString::number(m_node->dhtPort()),
                                                QString::number(m_node->dhtNodes()), QString::number(m_node->knownPeerAddresses(1000).size()));
    if (m_tickCount % 1200 == 0) {   // ~5 min
        saveHashLinks();
        m_peerGate.prune();
        m_floodGate.prune();
    }
}

void OverlayPlugin::updateStatus(bool force)
{
    NetworkStatus st;
    st.net = Net::Overlay;
    if (!m_running) {
        st.state = m_status.state == ConnState::Error ? ConnState::Error : ConnState::Disconnected;
        st.statusText = st.state == ConnState::Error ? m_status.statusText.toTyped() : MX_TT("Not connected");
    } else {
        const int peers = m_node ? m_node->peerCount() : 0;
        int online = 0;
        qint64 files = m_shared.size();
        for (const UserInfo &u : m_users)
            if (u.online) { ++online; files += u.files; }
        st.peers = peers;
        // [core-5] primary connections: OctoMX peers that completed the signed hello, each user once
        // (not librats links still in their handshake, not a second link to the same user)
        {
            QSet<QString> verified;
            for (auto it = m_peers.cbegin(); it != m_peers.cend(); ++it)
                if (it->hello) verified.insert(m_nodeUser.value(it.key(), it.key()));
            st.primaryLinks = int(verified.size());
        }
        st.usersOnline = online + 1;
        st.filesOnline = files;
        st.listenPort = m_node ? m_node->listenPort() : 0;
        const QStringList obs = m_node ? m_node->observedAddresses() : QStringList();
        st.externalAddress = m_node && !m_node->externalAddress().isEmpty() ? m_node->externalAddress()
                             : obs.isEmpty() ? QString() : obs.front();
        const QString fw = setting(QString(keys::connection::Firewalled), QStringLiteral("auto")).toString();
        // [ui-h] "Unable to accept incoming TCP connections" (Settings > Incoming TCP) = firewalled
        const bool noIncoming = !setting(QString(keys::connection::AcceptIncoming), true).toBool();
        st.firewalled = fw == QLatin1String("firewalled") || noIncoming ? true
                        : fw == QLatin1String("open")     ? false
                                                          : (!m_sawInbound && m_startedAt.elapsed() > 120000);
        if (peers == 0 && hiddenMode() && (!m_ctx.i2p || !m_ctx.i2p->ready())) {   // [i2p-1] no fallback
            st.state = ConnState::Connecting;
            st.statusText = m_ctx.i2p ? TypedText::either(m_ctx.i2p->waitingText()) : MX_TT("Waiting for I2P");   // a whole text of ours
        } else if (peers == 0) {
            // [iss-7] with the DHT running: what the search for other users stands at
            TypedText dht;
            if (m_node && m_node->dhtPort() > 0) {
                const int nodes = m_node->dhtNodes();
                const qint64 sec = m_startedAt.elapsed() / 1000;
                dht = nodes == 0 && sec >= 60 ? MX_TT("DHT: 0 nodes after %1 s: is UDP blocked?").num(sec) : MX_TT("DHT: %1").arg(typedNoun(nodes, MX_TR("node")));
            }
            if (m_startedAt.elapsed() < m_t.aloneAfterMs) {
                st.state = ConnState::Connecting;
                st.statusText = dht.isNull() ? MX_TT("Connecting...") : MX_TT("Connecting... (%1)").arg(dht);
            } else {
                st.state = ConnState::Connected;
                st.statusText = dht.isNull() ? MX_TT("Connected (no other OctoMX users found yet)")
                                             : MX_TT("Connected (no other OctoMX users found yet; %1)").arg(dht);
            }
        } else {
            st.state = ConnState::Connected;
            st.statusText = online > 0 ? MX_TT("Connected: %1, %2 online").arg(typedNoun(peers, MX_TR("peer"))).arg(typedNoun(online + 1, MX_TR("user")))
                                       : MX_TT("Connected: %1").arg(typedNoun(peers, MX_TR("peer")));
        }
    }
    const bool changed = st.state != m_status.state || st.statusText != m_status.statusText ||
                         st.peers != m_status.peers || st.firewalled != m_status.firewalled ||
                         st.usersOnline != m_status.usersOnline || st.primaryLinks != m_status.primaryLinks;
    m_status = st;
    if (changed || force) Q_EMIT statusChanged(st);
}

} // namespace mx::ovl

mx::NetworkPlugin *mx::createOverlayPlugin(QObject *parent)
{
    return new mx::ovl::OverlayPlugin(parent);
}
