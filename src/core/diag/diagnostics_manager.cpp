// SPDX-License-Identifier: GPL-3.0-or-later
// [diag-1] the Connection Test service (see diagnostics_manager.h)
#include "core/diag/diagnostics_manager.h"
#include "core/diag/diag_log.h"
#include "core/diag/mac_firewall.h"
#include "core/engine/engine.h"
#include "core/log.h"
#include "core/network_manager.h"

#include "mx/bandwidth_limits.h"
#include "mx/i2p.h"
#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QFutureWatcher>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QSysInfo>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

Q_LOGGING_CATEGORY(lcDiag, "mx.diag")

namespace mx {

using diag::CheckResult;

namespace {
TypedText ago(const QDateTime &t)
{
    if (!t.isValid()) return TypedText();
    const qint64 s = qMax<qint64>(0, t.secsTo(QDateTime::currentDateTime()));
    if (s < 60) return MX_TT("%1 s ago").num(s);
    if (s < 3600) return MX_TT("%1 min ago").num(s / 60);
    return MX_TT("%1 h ago").num(s / 3600);
}

// [lang-1] review 3: a whole text of ours with no values in it (a purpose, a word): the interface reads it whole
TypedText whole(const QString &oursWhole) { return TypedText::untyped(oursWhole); }

QString hostOf(const QString &urlOrHostPort)
{
    const QString t = urlOrHostPort.trimmed();
    if (t.contains(QLatin1String("://"))) return QUrl(t).host();
    QString h;
    quint16 p = 0;
    if (diag::parseHostPortText(t, &h, &p, 1)) return h;
    return QString();
}

bool isIpLiteral(const QString &h)
{
    QHostAddress a;
    return a.setAddress(h);
}

// [lang-1] review 3: the texts typed (mx/typed_text.h)
DiagItem item(const QString &id, const TypedText &check, DiagLevel level, const TypedText &result,
              const TypedText &details = TypedText(), const TypedText &explain = TypedText())
{
    DiagItem i;
    i.id = id;
    i.check = check;
    i.level = level;
    i.result = result;
    i.details = details;
    i.explain = explain;
    return i;
}

TypedText reachText(Reach r)
{
    switch (r) {
    case Reach::Yes: return MX_TT("Yes");
    case Reach::No: return MX_TT("No");
    case Reach::Unknown: break;
    }
    return MX_TT("Unknown");
}

QString idPart(Net n) { return netName(n).toLower().remove(QLatin1Char(' ')); }

// how an OctoMX helper can test one of our UDP ports: BitTorrent answers DHT pings, the eD2k / Kad
// and Gnutella sockets report probe datagrams (mx::consumeProbeDatagram); librats' sockets cannot
QString probeKind(Net n, const QString &proto)
{
    if (proto != QLatin1String("UDP")) return QString();
    if (n == Net::BitTorrent) return QStringLiteral("dht");
    if (n == Net::ED2K || n == Net::Kad || n == Net::Gnutella || n == Net::Ed3k) return QStringLiteral("datagram");
    return QStringLiteral("none");
}
} // namespace

DiagnosticsManager::DiagnosticsManager(Settings *settings, NetworkManager *network, DownloadEngine *engine,
                                       RateLimiter *limiter, const QString &profileDir, QObject *parent)
    : DiagnosticsService(parent)
    , m_settings(settings)
    , m_network(network)
    , m_engine(engine)
    , m_limiter(limiter)
    , m_profile(profileDir)
{
    m_mapper = new diag::PortMapper(this);
    if (m_settings) {   // [audit-611] pruned at the start too (old routers of 6.10 and before, past the cap)
        const QVariantMap had = m_settings->value(keys::diag::IgdCache).toMap();
        const QVariantMap now = diag::PortMapper::prunedCache(had, QDateTime::currentMSecsSinceEpoch());
        m_mapper->setCache(now);
        if (now != had) m_settings->setValue(QString(keys::diag::IgdCache), now);
    }
    connect(m_mapper, &diag::PortMapper::cacheUpdated, this, [this] {
        if (m_settings) m_settings->setValue(QString(keys::diag::IgdCache), m_mapper->cache());
    });
    connect(m_mapper, &diag::PortMapper::mappingChanged, this, &DiagnosticsManager::onMappingChanged);
    connect(m_mapper, &diag::PortMapper::routerChanged, this, &DiagnosticsManager::scheduleReportChanged);
    m_nam = new QNetworkAccessManager(this);
    netpolicy::applyTo(m_nam, m_settings);   // [net-2] port checker, web reachability: the proxy / the adapter
    diag::setPolicySettings(m_settings);
    m_bindTimer.setInterval(2000);
    connect(&m_bindTimer, &QTimer::timeout, this, &DiagnosticsManager::syncBindings);
    m_bindSoon.setSingleShot(true);
    m_bindSoon.setInterval(100);
    connect(&m_bindSoon, &QTimer::timeout, this, &DiagnosticsManager::syncBindings);
    m_verdictTimer.setInterval(5000);
    connect(&m_verdictTimer, &QTimer::timeout, this, &DiagnosticsManager::updateVerdicts);
    m_reportTimer.setSingleShot(true);
    m_reportTimer.setInterval(1000);
    connect(&m_reportTimer, &QTimer::timeout, this, &DiagnosticsService::reportChanged);
    m_envTimer.setInterval(60000);
    connect(&m_envTimer, &QTimer::timeout, this, [this] { m_env = diag::probeNetEnv(); });
    m_summaryTimer.setInterval(30000);
    connect(&m_summaryTimer, &QTimer::timeout, this, &DiagnosticsManager::logTorrentSummaries);
    m_stepTimer.setInterval(200);
    connect(&m_stepTimer, &QTimer::timeout, this, &DiagnosticsManager::testStep);
    if (m_settings) {
        connect(m_settings, &Settings::changed, this, [this](const QString &key, const QVariant &) {
            if (key == keys::connection::Upnp || key == keys::connection::NatPmp || key.startsWith(QLatin1String("connection/proxy"))
                || key == keys::connection::BindInterface)
                applyMapperConfig();
        });
    }
}

DiagnosticsManager::~DiagnosticsManager() = default;

void DiagnosticsManager::applyMapperConfig()
{
    // MX_PORT_MAPPING=0: never ask the router (unit tests that start a real core set it)
    if (qgetenv("MX_PORT_MAPPING") == "0") {
        m_mapper->setEnabled(false, false);
        scheduleReportChanged();
        return;
    }
    // [net-2] no mapping while a proxy is set (nobody reaches us through it; the user asked for the
    // proxy to hide the address); with a chosen adapter only on that adapter, none while it is missing
    const netpolicy::Policy pol = netpolicy::fromSettings(m_settings);
    m_mapper->setAdapter(pol.bind);
    if (pol.proxy.active()) {
        m_mapper->setEnabled(false, false, MX_TR("off while a proxy is set: nobody can connect to you through it"));
    } else if (pol.bindWanted() && !netpolicy::resolveAdapter(pol.bind).present) {
        m_mapper->setEnabled(false, false, MX_TR("off: the chosen network adapter is not there"));
    } else {
        m_mapper->setEnabled(m_settings->b(keys::connection::Upnp), m_settings->b(keys::connection::NatPmp));
    }
    scheduleReportChanged();
}

void DiagnosticsManager::onProbeResult(quint32 token, const QList<PortProbe> &res)
{
    if (!m_probeTokens.remove(token)) return;
    m_probes = res;
    m_probeWhen = QDateTime::currentDateTime();
    // [iss-10] the helper's user name marked, and what the helper sent; the program's own words stay readable
    const QString user = QStringLiteral("OctoMX user ");
    auto helperLog = [&user](const QString &h) { return h.startsWith(user) ? user + userText(h.mid(user.size())) : userText(h); };
    static const QRegularExpression ownError(QStringLiteral("^(?:no answer from the other OctoMX users|the test datagrams did not arrive|port \\d+ busy, using \\d+)$"));
    for (const PortProbe &x : res) {
        QString error;
        if (x.error.startsWith(x.helper + QStringLiteral(": ")))
            error = helperLog(x.helper) + x.error.mid(x.helper.size());
        else if (!x.error.isEmpty())
            error = ownError.match(x.error).hasMatch() ? x.error : userText(x.error);
        qCInfo(lcDiag).noquote() << QStringLiteral("overlay port probe: %1 %2 %3 (%4%5)").arg(x.proto).arg(x.port)
                                        .arg(reachText(x.reach).english(), helperLog(x.helper), error.isEmpty() ? QString() : QStringLiteral(", ") + error);
    }
    if (m_testRunning && m_testStep == 5) m_pending = 0;
    scheduleReportChanged();
}

void DiagnosticsManager::start()
{
    m_started = QDateTime::currentDateTime();
    for (NetworkPlugin *p : m_network->plugins()) {
        connect(p, &NetworkPlugin::portProbeResult, this, &DiagnosticsManager::onProbeResult);
        // [i2p-2] switched to "only over I2P": the port of the normal network is let go at once (else the router could
        // be asked for it until the next look, 2 s later and more on a busy computer)
        connect(p, &NetworkPlugin::statusChanged, this, [this] {
            if (m_bindTimer.isActive() && !m_bindSoon.isActive()) m_bindSoon.start();   // not after shutdown()
        });
    }
    m_env = diag::probeNetEnv();
    applyMapperConfig();
    syncBindings();
    m_bindTimer.start();
    m_verdictTimer.start();
    m_envTimer.start();
    m_summaryTimer.start();
    runFirewallCheck();
    QTimer::singleShot(25000, this, [this] {
        if (m_startupLogged) return;
        m_startupLogged = true;
        const QStringList lines = startupBlock().split(QLatin1Char('\n'));
        for (const QString &l : lines) qCInfo(lcDiag).noquote() << l;
    });
}

void DiagnosticsManager::shutdown(int timeoutMs)
{
    m_bindTimer.stop();
    m_bindSoon.stop();
    m_verdictTimer.stop();
    m_summaryTimer.stop();
    m_stepTimer.stop();
    m_mapper->shutdown(timeoutMs);
}

// ------------------------------------------------------------------------------------ bindings
void DiagnosticsManager::syncBindings()
{
    QList<diag::PortMapper::Want> wants;
    QHash<QString, QList<NetworkPlugin *>> owners;
    QHash<QString, QStringList> labels;
    for (NetworkPlugin *p : m_network->plugins()) {
        if (!m_network->isRunning(p->net())) continue;
        const PluginDiagnostics d = p->diagnostics();
        for (const PortBinding &b : d.bindings) {
            if (!b.ok || !b.mapByCore || b.port <= 0) continue;
            const QString k = b.proto + QLatin1Char('/') + QString::number(b.port);
            if (!owners.contains(k)) {
                diag::PortMapper::Want w;
                w.net = p->net();
                w.proto = b.proto;
                w.port = b.port;
                wants << w;
            }
            if (!owners[k].contains(p)) {
                owners[k] << p;
                labels[k] << netName(p->net());
            }
        }
    }
    for (diag::PortMapper::Want &w : wants) {
        const QStringList l = labels.value(w.proto + QLatin1Char('/') + QString::number(w.port));
        if (l.size() > 1) w.label = l.join(QStringLiteral(" + "));
    }
    m_portOwners = owners;
    m_mapper->setWanted(wants);
}

void DiagnosticsManager::onMappingChanged(const PortMapping &m)
{
    for (NetworkPlugin *p : m_portOwners.value(m.proto + QLatin1Char('/') + QString::number(m.internalPort))) {
        PortMapping x = m;
        x.net = p->net();
        p->portMappingChanged(x);
    }
    scheduleReportChanged();
}

void DiagnosticsManager::scheduleReportChanged()
{
    if (!m_reportTimer.isActive()) m_reportTimer.start();
}

// ------------------------------------------------------------------------------------ verdicts
diag::DownloadContext DiagnosticsManager::downloadContext() const
{
    diag::DownloadContext c;
    c.activeDownloads = m_engine ? m_engine->activeDownloadCount() : 0;
    c.maxDownloads = m_settings->i(keys::transfers::MaxDownloads);
    c.btActiveLimit = m_settings->i(keys::bt::MaxActiveDownloads);
    const int lim = m_limiter ? m_limiter->limitBps(RateLimiter::Down) : m_settings->i(keys::bandwidth::DownLimitKBs) * 1024;
    c.downLimitKBs = lim > 0 ? lim / 1024 : 0;
    const NetworkStatus e = m_network->status(Net::ED2K);
    c.weFirewalledEd2k = e.state == ConnState::Connected && e.firewalled;
    c.ed2kOrKadUp = e.state == ConnState::Connected || m_network->status(Net::Kad).state == ConnState::Connected;
    return c;
}

void DiagnosticsManager::updateVerdicts()
{
    if (!m_engine) return;
    const diag::DownloadContext c = downloadContext();
    QSet<QString> seen;
    for (const diag::DownloadFacts &f : m_engine->diagFacts()) {
        seen.insert(f.id);
        TorrentDiag t;
        if (m_torrents && !f.torrentId.isEmpty()) t = m_torrents->torrentDiagnostics(f.torrentId);
        const diag::Verdict v = diag::downloadVerdict(f, t, c);
        if (qEnvironmentVariableIsSet("MX_DIAG_DEBUG"))
            qCInfo(lcDiag).noquote() << QStringLiteral("verdict %1: active=%2 paused=%3 activeSec=%4 tvalid=%5 tpaused=%6 tqueued=%7 tactive=%8 trackers=%9 dht=%10 -> %11 %12")
                                           .arg(f.id).arg(f.active).arg(f.paused).arg(f.activeSec).arg(t.valid).arg(t.paused).arg(t.queued).arg(t.activeSec)
                                           .arg(t.trackers.size()).arg(t.dhtEnabled).arg(int(v.level)).arg(userValuesIn(v.sentence, {f.indexName}));   // [iss-10]
        m_verdicts.insert(f.id, v);
        m_engine->setDiagnosis(f.id, v.sentence, int(v.level));
    }
    for (auto it = m_verdicts.begin(); it != m_verdicts.end();) {
        if (!seen.contains(it.key())) it = m_verdicts.erase(it);
        else ++it;
    }
}

QString DiagnosticsManager::downloadDiagnosis(const QString &transferId) const
{
    return m_verdicts.value(transferId).sentence;
}

void DiagnosticsManager::logTorrentSummaries()
{
    if (!m_engine || !m_torrents) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const diag::DownloadFacts &f : m_engine->diagFacts()) {
        if (f.torrentId.isEmpty() || !f.active || f.paused) continue;
        const TorrentDiag t = m_torrents->torrentDiagnostics(f.torrentId);
        if (!t.valid || t.connectedNow >= 3 || t.activeSec < 60) continue;
        if (now - m_lastSummaryLog.value(f.id) < 180000) continue;
        m_lastSummaryLog.insert(f.id, now);
        QStringList tr;
        for (const TrackerDiag &x : t.trackers.mid(0, 8)) {
            QString s = userText(x.host) + QLatin1Char(' ');
            if (x.dnsFailed) s += QStringLiteral("DNS failed");
            else if (x.working) s += QStringLiteral("working, %1 peers").arg(qMax(0, x.peersReturned));
            else if (x.updating) s += QStringLiteral("announcing");
            else if (!x.error.isEmpty()) s += QStringLiteral("error \"%1\"").arg(userText(x.error.left(50)));
            else s += x.contacted ? QStringLiteral("no answer") : QStringLiteral("not contacted");
            tr << s;
        }
        qCInfo(lcDiag).noquote() << QStringLiteral("torrent %1 (%2): connected %3 (%4 seeds), known %5, tried %6 (timed out %7, refused %8, handshake %9, banned %10, other %11), choking us %12, DHT %13 nodes / %14 lookups / %15 peers, metadata %16, trackers: %17; %18")
                                        .arg(userText(f.name.left(60)), f.torrentId.left(8)).arg(t.connectedNow).arg(t.seedsConnected)
                                        .arg(t.knownPeers).arg(t.connectAttempts).arg(t.failedTimeout).arg(t.failedRefused)
                                        .arg(t.failedHandshake).arg(t.failedBanned).arg(t.failedOther).arg(t.chokingUs)
                                        .arg(t.dhtNodes).arg(t.dhtLookups).arg(t.dhtPeers)
                                        .arg(t.hasMetadata ? QStringLiteral("yes") : QStringLiteral("no"))
                                        .arg(tr.isEmpty() ? QStringLiteral("none") : tr.join(QStringLiteral(", ")),
                                             m_verdicts.value(f.id).sentence.isEmpty() ? QStringLiteral("no diagnosis yet") : userValuesIn(m_verdicts.value(f.id).sentence, {f.indexName}));   // [iss-10] the program's sentence, the index's name marked
    }
}

// ------------------------------------------------------------------------------------ facts
QList<DiagnosticsManager::NetFacts> DiagnosticsManager::gatherNets() const
{
    QList<NetFacts> out;
    for (NetworkPlugin *p : m_network->plugins()) {
        NetFacts n;
        n.plugin = p;
        n.enabled = m_network->isEnabled(p->net());
        n.running = m_network->isRunning(p->net());
        n.st = p->status();
        n.kept = m_network->status(p->net());
        if (n.running) n.d = p->diagnostics();
        out << n;
    }
    return out;
}

QStringList DiagnosticsManager::hostsFor(const NetFacts &n) const
{
    QStringList hosts = n.d.hosts;
    auto addUrl = [&hosts](const QString &u) {
        const QString h = hostOf(u);
        if (!h.isEmpty() && !isIpLiteral(h) && !hosts.contains(h)) hosts << h;
    };
    switch (n.plugin->net()) {
    case Net::BitTorrent:
        for (const QString &s : m_settings->sl(keys::bt::DhtBootstrapNodes)) addUrl(s);
        for (const QString &s : m_settings->sl(keys::bt::ExtraTrackers)) addUrl(s);
        if (m_torrents)
            for (const QString &id : m_torrents->torrents()) {
                if (m_torrents->torrentI2pMode(id) == I2pMode::Only) continue;   // [i2p-1] nothing of a hidden torrent is looked up
                for (const TrackerDiag &t : m_torrents->torrentDiagnostics(id).trackers) addUrl(t.url);
            }
        break;
    case Net::ED2K: addUrl(m_settings->s(keys::ed2k::ServerListUrl)); break;
    case Net::Kad: addUrl(m_settings->s(keys::kad::NodesDatUrl)); break;
    case Net::Gnutella:
        for (const QString &s : m_settings->sl(keys::gnutella::GWebCaches)) addUrl(s);
        break;
    default: break;
    }
    QStringList clean;
    for (const QString &h : hosts)   // [i2p-1] names inside I2P are never asked of the system's DNS
        if (!h.isEmpty() && !isIpLiteral(h) && !clean.contains(h) && !h.endsWith(QLatin1String(".i2p"), Qt::CaseInsensitive)) clean << h;
    return clean.mid(0, 24);
}

DiagItem DiagnosticsManager::mappingItem(const PortBinding &b, Net net) const
{
    const QString id = QStringLiteral("%1.map.%2.%3").arg(idPart(net), b.proto.toLower()).arg(b.port);
    const TypedText check = MX_TT("Port mapping %1 %2").user(b.proto).num(b.port);
    if (!b.mapByCore) return item(id, check, DiagLevel::Off, MX_TT("Not needed"), whole(b.purpose));
    PortMapping m;
    bool found = false;
    for (const PortMapping &x : m_mapper->mappings())
        if (x.proto == b.proto && x.internalPort == b.port) { m = x; found = true; break; }
    const QString local = m_mapper->router().localAddress.isEmpty() ? m_env.defaultSource : m_mapper->router().localAddress;
    // [lang-1] review 3: the classic wording, typed ("this computer" a text of ours, the address as it is)
    const TypedText manual = MX_TT("In your router, forward %1 port %2 to %3.").user(b.proto).num(b.port)
                                 .arg(local.isEmpty() ? MX_TT("this computer") : TypedText::outside(local));
    if (!found || m.result == PortMapping::Off) {
        if (!m_mapper->upnpEnabled() && !m_mapper->natPmpEnabled())
            return item(id, check, DiagLevel::Off, MX_TT("Off"), MX_TT("UPnP and NAT-PMP are switched off"),
                        MX_TT("Automatic port mapping is off (Settings, Internet Connection). %1").ours(manual));
        return item(id, check, DiagLevel::Unknown, MX_TT("Not requested yet"));
    }
    switch (m.result) {
    case PortMapping::Mapped: {
        const TypedText r = m.externalPort == m.internalPort ? MX_TT("Mapped by %1").user(m.method)
                                                     : MX_TT("Mapped by %1, internal %2, external %3").user(m.method).num(m.internalPort).num(m.externalPort);
        const TypedText det = m.expires.isValid()   // one text, so the interface can translate it
                                ? MX_TT("%1, lease until %2").arg(ago(m.when)).user(m.expires.toString(QStringLiteral("HH:mm")))
                                : ago(m.when);
        const diag::RouterInfo ri = m_mapper->router();
        if (m.method == QLatin1String("UPnP") && ((!ri.gateway.isEmpty() && !ri.isGateway()) || ri.upnpWan == QLatin1String("0.0.0.0")))
            return item(id, check, DiagLevel::Limited,   // [lang-1] review 2: whole texts
                        m.externalPort == m.internalPort ? MX_TT("Mapped by %1 on %2").user(m.method).user(ri.address)   // review 3: classic
                                                         : MX_TT("Mapped by %1, internal %2, external %3 on %4").user(m.method).num(m.internalPort).num(m.externalPort).user(ri.address),
                        det,
                        MX_TT("The port is mapped on %1, which is not the router connected to the internet (see General). %2").user(ri.address).ours(manual));
        return item(id, check, DiagLevel::Ok, r, det,
                    m.externalPort == m.internalPort ? TypedText()
                        : MX_TT("The router gave external port %1 for internal port %2 (another computer, or an old mapping, holds %2). OctoMX announces %1 where the network supports it.").num(m.externalPort).num(m.internalPort));
    }
    case PortMapping::Failed: {
        const diag::RouterInfo ri = m_mapper->router();
        if (!ri.upnpFound && !ri.natPmpAnswered && !ri.winNat)   // no router at all: the reason is in General
            return item(id, check, DiagLevel::Limited, MX_TT("Not mapped"), MX_TT("no router answered, see General"),
                        MX_TT("%1 Or enable UPnP in the router.").ours(manual));
        return item(id, check, DiagLevel::Limited, MX_TT("Failed"), MX_TT("the router answered: %1").arg(m.error),
                    MX_TT("The router refused to forward this port. %1").ours(manual));
    }
    case PortMapping::Pending:
        return item(id, check, DiagLevel::Unknown, MX_TT("Asking the router..."), TypedText::outside(m.method));
    default:
        return item(id, check, DiagLevel::Unknown, MX_TT("Removed"), ago(m.when));
    }
}

TypedText DiagnosticsManager::forwardAdvice(const QList<PortBinding> &bindings) const
{
    QStringList tcp, udp;
    for (const PortBinding &b : bindings) {
        if (!b.ok || !b.mapByCore) continue;
        (b.proto == QLatin1String("UDP") ? udp : tcp) << QString::number(b.port);
    }
    tcp.removeDuplicates();
    udp.removeDuplicates();
    const QString local = m_mapper->router().localAddress.isEmpty() ? m_env.defaultSource : m_mapper->router().localAddress;
    // [lang-1] review 3: the classic wording, typed (the port numbers and the addresses are values)
    const QString tcpList = tcp.join(QStringLiteral(", ")), udpList = udp.join(QStringLiteral(", "));
    TypedText ports;
    if (!tcp.isEmpty() && !udp.isEmpty()) ports = MX_TT("TCP port %1 and UDP port %2").num(tcpList).num(udpList);
    else if (!tcp.isEmpty()) ports = MX_TT("TCP port %1").num(tcpList);
    else if (!udp.isEmpty()) ports = MX_TT("UDP port %1").num(udpList);
    if (ports.isNull()) return TypedText();
    const diag::RouterInfo ri = m_mapper->router();
    const diag::NatVerdict nat = diag::natVerdict(ri.wan(), {});
    const bool inner = ri.upnpFound && !ri.gateway.isEmpty() && !ri.isGateway();
    const TypedText to = local.isEmpty() ? MX_TT("this computer") : TypedText::outside(local);
    TypedText a = inner ? MX_TT("In your internet router (%1), forward %2 to %3.").user(ri.gateway).arg(ports).arg(to)
                        : MX_TT("In your router, forward %1 to %2.").arg(ports).arg(to);
    if (nat.kind == QLatin1String("carrier-grade NAT"))
        a = MX_TT("Your provider uses carrier-grade NAT: port forwarding is not possible, downloads still work (fewer sources).");
    else if (nat.kind == QLatin1String("double NAT"))
        a = MX_TT("%1 There is a second router in front of yours: forward the ports there too.").arg(a);
#ifdef Q_OS_WIN
    if (m_firewall.checked && m_firewall.enabled && m_firewall.allowRules == 0)
        a = MX_TT("%1 Windows Firewall has no rule for OctoMX: allow it in Windows Security ▸ Firewall & network protection ▸ Allow an app through firewall.")
                .arg(a);
#elif defined(Q_OS_MACOS)
    if (m_firewall.checked && m_firewall.enabled && (m_firewall.blockRules > 0 || m_firewall.blockAllInbound))
        a = MX_TT("%1 The macOS firewall blocks incoming connections to OctoMX: allow it in System Settings > Network > Firewall > Options.")
                .arg(a);
#endif
    return a;
}

// ------------------------------------------------------------------------------------ report
DiagGroup DiagnosticsManager::generalGroup(const QList<NetFacts> &nets) const
{
    DiagGroup g;
    g.id = QStringLiteral("general");
    g.title = MX_TR("General");
    // adapters
    const diag::RouterInfo rinfo = m_mapper->router();
    for (const diag::AdapterInfo &a : m_env.adapters) {
        QStringList addr = a.ipv4 + a.ipv6.mid(0, 2);
        QList<TypedText> dets;   // [lang-1] review 3: typed
        if (!a.description.isEmpty()) dets << TypedText::outside(a.description);
        if (a.isDefault) dets << MX_TT("default route");
        if (!a.kindNote.isEmpty()) dets << whole(a.kindNote);
        // [diag-1 follow-up] what the router search heard on this adapter
        for (int i = 0; i < rinfo.adapters.size(); ++i) {
            bool mine = false;
            for (const QString &ip : a.ipv4) mine = mine || rinfo.adapters.at(i).endsWith(QLatin1Char(' ') + ip);
            if (!mine) continue;
            if (rinfo.adapterRouter.value(i)) dets << MX_TT("the router answered here");
            else if (rinfo.adapterAnswers.value(i) > 0) dets << MX_TT("UPnP: %1, no router").arg(typedNoun(rinfo.adapterAnswers.value(i), MX_TR("answer")));
            else dets << MX_TT("UPnP: no answer");
        }
        const TypedText det = typedList(dets);
        DiagLevel lv = DiagLevel::Ok;
        TypedText explain;
        if (a.isDefault && a.kindNote == QLatin1String("VPN")) {
            lv = DiagLevel::Limited;
            explain = MX_TT("Your internet traffic goes through the VPN adapter %1: port forwarding in your own router does not apply. Downloads work; to be reachable, the VPN provider must offer port forwarding.").user(a.humanName);
        } else if (a.kindNote == QLatin1String("VPN")) {
            explain = MX_TT("A VPN adapter (%1) is present but the internet route does not use it.").user(a.humanName);
        }
        g.items << item(QStringLiteral("general.adapter.") + a.name, MX_TT("Adapter %1").user(a.humanName), lv,
                        TypedText::outside(addr.join(QStringLiteral(", "))), det, explain);
    }
    if (m_env.defaultSource.isEmpty())
        g.items << item(QStringLiteral("general.route"), MX_TT("Internet route"), DiagLevel::Broken, MX_TT("None"),
                        TypedText(), MX_TT("This computer has no route to the internet: check the network cable or Wi-Fi."));
    else
        g.items << item(QStringLiteral("general.route"), MX_TT("Internet route"), DiagLevel::Ok,
                        m_env.defaultAdapter.isEmpty() ? MX_TT("Through %1").user(m_env.defaultSource)
                                                       : MX_TT("Through %1 (%2)").user(m_env.defaultAdapter).user(m_env.defaultSource),
                        m_env.gateway.isNull() ? TypedText() : MX_TT("gateway %1").user(m_env.gateway.toString()));
    // proxy / bind interface [net-2]: what they cover on every network, what is off, and why
    const netpolicy::Policy pol = netpolicy::fromSettings(m_settings);
    const netpolicy::Monitor *mon = netpolicy::Monitor::instance();
    const netpolicy::Verdict general = netpolicy::verdict(Net::Unknown, m_settings);
    // [iss-11] G-2 a test setting in the environment: eD2k and Kad reach only this computer
    if (mx::netpolicy::loopbackOnly())
        g.items << item(QStringLiteral("general.loopbackOnly"), MX_TT("Test setting"), DiagLevel::Broken,
                        MX_TT("eD2k and Kad restricted to this computer"), TypedText::outside(QStringLiteral("MX_LOOPBACK_ONLY=1")),
                        MX_TT("eD2k and Kad are restricted to this computer by MX_LOOPBACK_ONLY=1 (a test setting in the environment). Start OctoMX without it to use these networks."));
    if (!pol.proxy.active())
        g.items << item(QStringLiteral("general.proxy"), MX_TT("Proxy"), DiagLevel::Ok, MX_TT("None"));
    else
        g.items << item(QStringLiteral("general.proxy"), MX_TT("Proxy"), general.allowed ? DiagLevel::Limited : DiagLevel::Broken,
                        pol.proxy.shown(),
                        MX_TT("every network's TCP connections; Kad, OctoMX network, Rats and UDP off"),
                        MX_TT("%1 Incoming connections cannot arrive through a proxy, so you count as firewalled; a slow proxy slows every download.").arg(whole(netpolicy::proxyCoverageText())));   // [lang-1] review 2
    if (!pol.bindWanted()) {
        g.items << item(QStringLiteral("general.bind"), MX_TT("Bind interface"), DiagLevel::Ok, MX_TT("All adapters"));
    } else {
        const netpolicy::Adapter a = mon ? mon->adapter() : netpolicy::resolveAdapter(pol.bind);
        QStringList addrs;
        for (const QHostAddress &h : a.addresses) addrs << h.toString();
        g.items << item(QStringLiteral("general.bind"), MX_TT("Bind interface"), a.present && general.allowed ? DiagLevel::Ok : DiagLevel::Broken,
                        TypedText::outside(pol.bind), a.present ? TypedText::outside(addrs.join(QStringLiteral(", "))) : MX_TT("not there now"),
                        a.present ? (general.allowed ? whole(netpolicy::adapterCoverageText()) : general.reason.toTyped())
                                  : MX_TT("The adapter %1 is not there or has no address (a VPN that is down?): every network "
                                                   "is stopped and nothing uses another adapter. They start again when it is back; "
                                                   "or clear it in Settings, Internet Connection, Connection Options.").user(pol.bind));
    }
    // router
    const diag::RouterInfo r = m_mapper->router();
    if (!m_mapper->upnpEnabled() && !m_mapper->natPmpEnabled()) {
        g.items << item(QStringLiteral("general.router"), MX_TT("Router (UPnP / NAT-PMP)"), DiagLevel::Off, MX_TT("Not asked"),
                        MX_TT("automatic port mapping is off"));
    } else if (r.searching && !r.searched) {
        g.items << item(QStringLiteral("general.router"), MX_TT("Router (UPnP / NAT-PMP)"), DiagLevel::Unknown, MX_TT("Searching..."));
    } else if (r.upnpFound) {
        QString name = r.friendlyName;
        const QString mm = QStringList({r.manufacturer, r.model}).join(QLatin1Char(' ')).trimmed();
        if (!mm.isEmpty() && !name.contains(mm)) name += QStringLiteral(" (%1)").arg(mm);
        const bool noWan = r.upnpWan.isEmpty() || r.upnpWan == QLatin1String("0.0.0.0");
        const bool notGw = !r.gateway.isEmpty() && !r.isGateway();
        TypedText explain;
        if (notGw && noWan)
            explain = MX_TT("The UPnP router that answered (%1) is not your default gateway (%2) and has no internet address: it is probably a second router used as an access point. Port mappings there do not reach the internet. Enable UPnP on the gateway %2, or forward the ports there by hand.")
                          .user(r.address).user(r.gateway);
        else if (notGw)
            explain = MX_TT("The UPnP router that answered (%1) is not your default gateway (%2): mappings there only help if all traffic passes through it.").user(r.address).user(r.gateway);
        else if (noWan)
            explain = MX_TT("The router reports no internet address: it may not be connected to the internet itself (a second router in front of it?).");
        g.items << item(QStringLiteral("general.router"), MX_TT("Router (UPnP)"), notGw || noWan ? DiagLevel::Limited : DiagLevel::Ok,
                        name.isEmpty() ? MX_TT("Found") : TypedText::outside(name),   // [lang-1] the device's name, as it is
                        // [lang-1] review 2: one whole text per case (no notes put side by side)
                        // (the address last: a value at the end never takes the words after it)
                        // review 3: the classic wording, typed
                        r.isGateway() ? (r.natPmpAnswered ? MX_TT("at %1, the default gateway, NAT-PMP too").user(r.address)
                                                          : MX_TT("at %1, the default gateway").user(r.address))
                        : notGw       ? (r.natPmpAnswered ? MX_TT("at %1, not the default gateway, NAT-PMP too").user(r.address)
                                                          : MX_TT("at %1, not the default gateway").user(r.address))
                                      : (r.natPmpAnswered ? MX_TT("at %1, NAT-PMP too").user(r.address) : MX_TT("at %1").user(r.address)),
                        explain);
        for (int i = 0; i < r.others.size(); ++i)
            g.items << item(QStringLiteral("general.router.other%1").arg(i), MX_TT("Other UPnP router"), DiagLevel::Ok, MX_TT("Not used"),
                            r.others.at(i), MX_TT("Another device on your network also offers UPnP port mapping. OctoMX uses the default gateway, or the one with an internet address."));
    } else if (r.natPmpAnswered) {
        g.items << item(QStringLiteral("general.router"), MX_TT("Router (NAT-PMP)"), DiagLevel::Ok, MX_TT("Found"),
                        MX_TT("at %1, no UPnP: %2").user(r.gateway).maybe(r.upnpError));
    } else if (r.winNat) {
        g.items << item(QStringLiteral("general.router"), MX_TT("Router (UPnP through Windows)"), DiagLevel::Ok, MX_TT("Found by Windows"),
                        MX_TT("own search: no answer; %1").arg(r.winResult),
                        MX_TT("OctoMX's own search got no answer, but the Windows UPnP service knows the router, so the ports are mapped through Windows."));
    } else {
        diag::DiscoveryFacts f;
        f.adapters = r.adapters;
        f.answers = r.adapterAnswers;
        f.gateway = r.gateway;
        f.unicastTried = r.unicastTried;
        f.searchSkipped = r.searchSkipped;
        f.cacheTried = r.cacheTried;
        f.notifyListening = r.notifyListening;
        f.upnpOn = m_mapper->upnpEnabled();
        f.natPmpOn = m_mapper->natPmpEnabled();
        f.natPmpResult = r.natPmpError;
        f.winTried = r.winTried;
        f.winResult = r.winResult;
        f.winFoundNone = r.winResult.contains(QLatin1String("found no UPnP router"));
        f.defaultAdapter = m_env.defaultAdapter;
        f.defaultIsVirtual = false;
        for (const diag::AdapterInfo &a : m_env.adapters)
            if (a.isDefault && a.virtualOrVpn) f.defaultIsVirtual = true;
        f.firewallChecked = m_firewall.checked;
        f.firewallOn = m_firewall.enabled;
        f.firewallProfiles = m_firewall.profiles;
        f.firewallAllowRules = m_firewall.allowRules;
        int answers = 0;
        for (int n : r.adapterAnswers) answers += n;
        g.items << item(QStringLiteral("general.router"), MX_TT("Router (UPnP / NAT-PMP)"), DiagLevel::Limited, MX_TT("Not found"),
                        /*: Connection Test, Router (UPnP / NAT-PMP), Not found. %n: the network adapters searched on; %1: the answers ("2 answers from other devices", "nothing answered") */ MX_TN("searched on %n adapter, %1", "searched on %n adapters, %1", r.adapters.size()).ours(answers ? MX_TR("%1 from other devices").arg(countNoun(answers, MX_TR("answer"))) : MX_TR("nothing answered")),
                        diag::discoveryFailureText(f));
    }
    // external addresses and NAT
    QStringList seen;
    QList<TypedText> seenText;
    for (const NetFacts &n : nets) {
        const QString ext = !n.d.externalAddress.isEmpty() ? n.d.externalAddress : n.st.externalAddress;
        if (ext.isEmpty() || !n.running) continue;
        const QString ip = ext.section(QLatin1Char(':'), 0, 0);
        seen << ip;
        // [lang-1] review 3: the classic wording, typed; the address a typed value kept as it is (collect.py: no o
        // in a punctuation-only template)
        seenText << MX_TT("%1 (%2)").arg(TypedText::outside(ip)).arg(n.d.externalSeenBy.isEmpty() ? TypedText::outside(netName(n.plugin->net())) 
                                                                                                  : !n.d.externalSeenBy.typed().isNull() ? n.d.externalSeenBy.typed()   // [lang-1] its pieces
                                                                                                  : TypedText::either(static_cast<const QString &>(n.d.externalSeenBy)));
    }
    const diag::NatVerdict nat = diag::natVerdict(r.wan(), seen);
    const bool wanZero = r.wan() == QLatin1String("0.0.0.0");
    g.items << item(QStringLiteral("general.wan"), MX_TT("Router internet address"),
                    r.wan().isEmpty() ? DiagLevel::Unknown : wanZero ? DiagLevel::Limited : DiagLevel::Ok,
                    r.wan().isEmpty() ? MX_TT("Unknown") : wanZero ? MX_TT("None (0.0.0.0)") : TypedText::outside(r.wan()), TypedText::outside(r.method()));
    g.items << item(QStringLiteral("general.seen"), MX_TT("Seen from the internet as"), seen.isEmpty() ? DiagLevel::Unknown : DiagLevel::Ok,
                    seen.isEmpty() ? MX_TT("Not reported yet") : TypedText::outside(QStringList(QSet<QString>(seen.begin(), seen.end()).values()).join(QStringLiteral(", "))),
                    typedList(seenText));
    g.items << item(QStringLiteral("general.nat"), MX_TT("NAT"), nat.level,
                    nat.kind.isEmpty() ? (nat.level == DiagLevel::Ok ? MX_TT("One router, public address") : MX_TT("Unknown")) : nat.kind.toTyped(),
                    TypedText(), nat.text);
    if (m_env.hasIpv6)
        g.items << item(QStringLiteral("general.ipv6"), TypedText::outside(QStringLiteral("IPv6")), DiagLevel::Ok, MX_TT("Available"),
                        m_settings->b(keys::connection::Ipv6) ? MX_TT("used by BitTorrent, the OctoMX network, Rats and HTTP") : MX_TT("switched off in the settings: no network uses it"));
    // limits
    // [bw-1] the limits in force and why (schedule, or the user's limits during a schedule window)
    const bwlimit::InForce lim = bwlimit::inForce(m_settings);
    const int down = lim.source == bwlimit::InForce::Schedule ? -1 : lim.downKBs, up = lim.source == bwlimit::InForce::Schedule ? -1 : lim.upKBs;
    const int nowDown = m_limiter ? m_limiter->limitBps(RateLimiter::Down) / 1024 : lim.downKBs;
    const int nowUp = m_limiter ? m_limiter->limitBps(RateLimiter::Up) / 1024 : lim.upKBs;
    g.items << item(QStringLiteral("general.limit.down"), MX_TT("Download limit"), nowDown > 0 ? DiagLevel::Limited : DiagLevel::Ok,
                    nowDown > 0 ? MX_TT("%1 KB/s").num(nowDown) : MX_TT("Unlimited"),
                    nowDown != down ? MX_TT("schedule in force") : TypedText(),
                    nowDown > 0 ? MX_TT("Downloads are limited to %1 KB/s in total (Settings, Bandwidth).").num(nowDown) : TypedText());
    g.items << item(QStringLiteral("general.limit.up"), MX_TT("Upload limit"), nowUp > 0 && nowUp < 8 ? DiagLevel::Limited : DiagLevel::Ok,
                    nowUp > 0 ? MX_TT("%1 KB/s").num(nowUp) : MX_TT("Unlimited"),
                    nowUp != up ? MX_TT("schedule in force") : TypedText(),
                    nowUp > 0 && nowUp < 8 ? MX_TT("An upload limit this low also slows BitTorrent downloads (peers give back to those who give).") : TypedText());
    if (m_settings->b(keys::bandwidth::ScheduleEnabled))
        g.items << item(QStringLiteral("general.limit.schedule"), MX_TT("Bandwidth schedule"), DiagLevel::Ok,
                        MX_TT("%1 to %2: %3 / %4 KB/s").user(m_settings->s(keys::bandwidth::ScheduleStart)).user(m_settings->s(keys::bandwidth::ScheduleEnd)).num(m_settings->i(keys::bandwidth::ScheduleDownKBs)).num(m_settings->i(keys::bandwidth::ScheduleUpKBs)),
                        MX_TT("down / up, 0 = unlimited"));
    g.items << item(QStringLiteral("general.slots"), MX_TT("Download slots"), DiagLevel::Ok,
                    /*: Connection Test, General, Download slots. %n: downloads running now; %1: how many may run at once (Settings, File Transfers, Max total downloads); %2: how many torrent downloads may run at once (Settings, BitTorrent, Active torrent downloads) */ MX_TN("%n active of %1, torrents %2 at once", "%n active of %1, torrents %2 at once", m_engine ? m_engine->activeDownloadCount() : 0).num(m_settings->i(keys::transfers::MaxDownloads)).num(m_settings->i(keys::bt::MaxActiveDownloads)),
                    MX_TT("sources per download %1").num(m_settings->i(keys::transfers::MaxSourcesPerDownload)),
                    MX_TT("More torrents than \"Active torrent downloads\" wait as \"Queued by BitTorrent\" until one finishes or is paused."));
    g.items << item(QStringLiteral("general.connections"), MX_TT("Connection limits"), DiagLevel::Ok,
                    MX_TT("BitTorrent %1 (%2 per torrent), eD2k %3").num(m_settings->i(keys::bt::MaxConnections)).num(m_settings->i(keys::bt::MaxConnectionsPerTorrent)).num(m_settings->i(keys::ed2k::MaxConnections)));
    // firewall
#ifdef Q_OS_WIN
    if (m_firewallRunning && !m_firewall.checked)
        g.items << item(QStringLiteral("general.firewall"), MX_TT("Windows Firewall"), DiagLevel::Unknown, MX_TT("Checking..."));
    else if (!m_firewall.checked)
        g.items << item(QStringLiteral("general.firewall"), MX_TT("Windows Firewall"), DiagLevel::Unknown, MX_TT("Could not be checked"), TypedText::untyped(m_firewall.error));
    else if (!m_firewall.enabled)
        g.items << item(QStringLiteral("general.firewall"), MX_TT("Windows Firewall"), DiagLevel::Ok, MX_TT("Off"), TypedText::untyped(m_firewall.profiles));
    else if (m_firewall.blockAllInbound)
        g.items << item(QStringLiteral("general.firewall"), MX_TT("Windows Firewall"), DiagLevel::Limited, MX_TT("Blocks all incoming connections"),
                        TypedText::untyped(m_firewall.profiles), MX_TT("\"Block all incoming connections\" is on for the %1 profile: nobody can connect to OctoMX. Turn it off in Windows Security ▸ Firewall & network protection.").ours(m_firewall.profiles));
    else if (m_firewall.blockRules > 0)
        g.items << item(QStringLiteral("general.firewall"), MX_TT("Windows Firewall"), DiagLevel::Limited, MX_TT("A rule blocks OctoMX"),
                        TypedText::outside(m_firewall.ruleNames.join(QStringLiteral(", "))), MX_TT("A firewall rule blocks incoming connections to OctoMX: remove it or allow OctoMX in Windows Security ▸ Firewall & network protection ▸ Allow an app through firewall."));
    else if (m_firewall.allowRules > 0)
        g.items << item(QStringLiteral("general.firewall"), MX_TT("Windows Firewall"), DiagLevel::Ok, MX_TT("On, OctoMX allowed"),
                        MX_TT("%1 profile, rule %2").ours(m_firewall.profiles).user(m_firewall.ruleNames.value(0)));
    else
        g.items << item(QStringLiteral("general.firewall"), MX_TT("Windows Firewall"), DiagLevel::Limited, MX_TT("On, no rule for OctoMX"),
                        TypedText::untyped(m_firewall.profiles), MX_TT("Windows Firewall has no rule for OctoMX, so incoming connections are blocked: allow it in Windows Security ▸ Firewall & network protection ▸ Allow an app through firewall.%1").user(m_firewall.oldProgramRules.isEmpty() ? QString()
                                                      : MX_TR(" The rule \"%1\" is for winmx.exe, an older program file in this folder: Windows does not apply it to octomx.exe.")
                                                            .arg(outsideText(m_firewall.oldProgramRules.first()))));
#elif defined(Q_OS_MACOS)
    // [mac-1] the application firewall (System Settings > Network > Firewall), read with socketfilterfw
    {
        const TypedText t = MX_TT("macOS Firewall");
        const QString where = MX_TR("System Settings > Network > Firewall > Options");
        if (m_firewallRunning && !m_firewall.checked)
            g.items << item(QStringLiteral("general.firewall"), t, DiagLevel::Unknown, MX_TT("Checking..."));
        else if (!m_firewall.checked)
            g.items << item(QStringLiteral("general.firewall"), t, DiagLevel::Unknown, MX_TT("Not checked on this Mac"), TypedText::untyped(m_firewall.error));
        else if (!m_firewall.enabled)
            g.items << item(QStringLiteral("general.firewall"), t, DiagLevel::Ok, MX_TT("Off"), TypedText::untyped(m_firewall.profiles));
        else if (m_firewall.blockAllInbound)
            g.items << item(QStringLiteral("general.firewall"), t, DiagLevel::Limited, MX_TT("Blocks all incoming connections"), TypedText::untyped(m_firewall.profiles),
                            MX_TT("\"Block all incoming connections\" is on: nobody can connect to OctoMX. Turn it off in %1.").ours(where));
        else if (m_firewall.blockRules > 0)
            g.items << item(QStringLiteral("general.firewall"), t, DiagLevel::Limited, MX_TT("Blocks OctoMX"), TypedText::untyped(m_firewall.profiles),
                            MX_TT("The firewall blocks incoming connections to OctoMX: set OctoMX to \"Allow incoming connections\" in %1.").ours(where));
        else if (m_firewall.allowRules > 0)
            g.items << item(QStringLiteral("general.firewall"), t, DiagLevel::Ok, MX_TT("On, OctoMX allowed"), TypedText::untyped(m_firewall.profiles));
        else
            g.items << item(QStringLiteral("general.firewall"), t, DiagLevel::Ok, MX_TT("On, asks at the first connection"), TypedText::untyped(m_firewall.profiles),
                            MX_TT("macOS asks once whether OctoMX may accept incoming connections: answer Allow (or set it in %1).").ours(where));
    }
    // macOS 15 asks once before a program may reach devices on the local network (the router for port
    // mapping, OctoMX users on the same network); the answer cannot be read by the program
    g.items << item(QStringLiteral("general.localnetwork"), MX_TT("Local network access"), DiagLevel::Ok, MX_TT("Asked by macOS"),
                    MX_TT("the first local connection shows \"OctoMX would like to find and connect to devices on your local network\""),
                    MX_TT("If you chose Don't Allow, port mapping (UPnP / NAT-PMP) and peers on your own network fail: allow OctoMX in "
                                   "System Settings > Privacy & Security > Local Network."));
#else
    g.items << item(QStringLiteral("general.firewall"), MX_TT("Firewall"), DiagLevel::Off, MX_TT("Not checked"),
                    MX_TT("only checked on Windows and macOS"));
#endif
    DiagLevel lv = DiagLevel::Unknown;
    for (const DiagItem &i : g.items) lv = diagWorse(lv, i.level);
    g.level = lv;
    const DiagItem *worst = nullptr;
    for (const DiagItem &i : g.items)
        if (i.level == lv && (lv == DiagLevel::Broken || lv == DiagLevel::Limited)) { worst = &i; break; }
    g.result = worst ? MX_TT("%1: %2").arg(worst->check).arg(worst->result) : MX_TT("Fine");
    return g;
}

// [fw-ui] a network's reachability: its own evidence, with the public checker and the overlay probe (networkGroup(),
// reachNotes())
DiagnosticsManager::Merged DiagnosticsManager::mergedReach(const NetFacts &n) const
{
    Merged m;
    m.tcp = n.d.tcpIn;
    m.udp = n.d.udpIn;
    m.tcpEv = n.d.tcpEvidence;
    m.udpEv = n.d.udpEvidence;
    for (const PortBinding &b : n.d.bindings) {
        if (!b.ok) continue;
        if (b.proto == QLatin1String("TCP") && m_portChecks.contains(b.port)) {
            const Timed &t = m_portChecks.value(b.port);
            if (t.r.answered) {
                const Reach r = t.r.ok ? Reach::Yes : Reach::No;
                if (m.tcp == Reach::Unknown || r == Reach::Yes || (r == Reach::No && m.tcp == Reach::No)) {
                    m.tcp = r;
                    m.tcpEv = MX_TT("%1 says port %2 is %3 (%4)").user(t.what).num(b.port).arg(t.r.ok ? MX_TT("open") : MX_TT("closed")).arg(ago(t.when));
                    if (r == Reach::No) {
                        const diag::RouterInfo ri = m_mapper->router();
                        for (const PortMapping &pm : m_mapper->mappings())
                            if (pm.proto == QLatin1String("TCP") && pm.internalPort == b.port && pm.result == PortMapping::Mapped && ri.isGateway())
                                m.blockedPort = pm.externalPort;
                    }
                }
            }
        }
        for (const PortProbe &pr : m_probes) {
            if (pr.proto != b.proto || pr.port != b.port || pr.reach == Reach::Unknown) continue;
            Reach &dst = b.proto == QLatin1String("TCP") ? m.tcp : m.udp;
            TypedText &ev = b.proto == QLatin1String("TCP") ? m.tcpEv : m.udpEv;
            if (dst == Reach::Unknown || pr.reach == Reach::Yes) {
                dst = pr.reach;
                ev = (pr.reach == Reach::Yes ? MX_TT("%1 reached port %2 (%3)") : MX_TT("%1 could not reach port %2 (%3)"))
                         .user(pr.helper).num(pr.port).arg(ago(m_probeWhen));   // [lang-1] review 2: whole texts
            }
        }
    }
    for (const PortBinding &b : n.d.bindings) {
        if (b.proto == QLatin1String("TCP") && b.ok) m.hasTcp = true;
        if (b.proto == QLatin1String("UDP") && b.ok) m.hasUdp = true;
    }
    return m;
}

diag::ReachFacts DiagnosticsManager::reachFactsOf(const NetFacts &n, const Merged &m) const
{
    diag::ReachFacts f;
    f.net = n.plugin->net();
    f.tcp = m.tcp;
    f.udp = m.udp;
    f.hasTcp = m.hasTcp;
    for (const DiagItem &it : n.d.items)
        if (it.id == QLatin1String("kad.buddy")) f.kadBuddy = it.result == QLatin1String("Yes");
    return f;
}

QList<ReachNote> DiagnosticsManager::reachNotes() const
{
    QList<ReachNote> out;
    for (const NetFacts &n : gatherNets()) {
        if (!n.enabled || !n.running || n.st.state != ConnState::Connected) continue;
        const diag::ReachFacts f = reachFactsOf(n, mergedReach(n));
        if (!diag::closedToOthers(f)) continue;
        ReachNote r;
        r.net = f.net;
        r.rowWords = diag::reachRowWords(f);
        r.tip = diag::reachTip(f);
        r.clause = diag::reachClause(f);
        out << r;
    }
    return out;
}

DiagGroup DiagnosticsManager::networkGroup(const NetFacts &n) const
{
    const Net net = n.plugin->net();
    const QString p = idPart(net);
    DiagGroup g;
    g.id = QStringLiteral("net.") + netName(net);
    g.title = netName(net);
    g.net = net;
    if (!n.enabled) {
        g.level = DiagLevel::Off;
        g.result = MX_TT("Switched off");
        g.items << item(p + QStringLiteral(".state"), MX_TT("State"), DiagLevel::Off, MX_TT("Switched off"),
                        TypedText(), MX_TT("This network is disabled on the Networks page."));
        return g;
    }
    // [ed3k-12] kept off by a rule of the connection settings (a proxy, the adapter, "Only over I2P" for ed3k): why
    if (!n.running && n.kept.state == ConnState::Error && !n.kept.statusText.isEmpty()) {
        g.level = DiagLevel::Off;
        g.result = MX_TT("Off");
        g.items << item(p + QStringLiteral(".state"), MX_TT("State"), DiagLevel::Off, MX_TT("Off"), n.kept.statusText);
        return g;
    }
    if (!n.running) {
        g.level = DiagLevel::Off;
        g.result = MX_TT("Not connected");
        g.items << item(p + QStringLiteral(".state"), MX_TT("State"), DiagLevel::Off, MX_TT("Not connected"),
                        n.st.statusText, MX_TT("Press Connect on the Networks page."));
        return g;
    }
    if (n.st.state == ConnState::Disabled) {   // [slsk-1] on, but it waits for something only the user can do (an account)
        g.level = DiagLevel::Off;
        g.result = MX_TT("Not set up");
        g.items << item(p + QStringLiteral(".state"), MX_TT("State"), DiagLevel::Off, MX_TT("Not set up"), n.st.statusText);
        return g;
    }
    const DiagLevel stLevel = n.st.state == ConnState::Connected ? DiagLevel::Ok
                              : n.st.state == ConnState::Error ? DiagLevel::Broken
                                                                : DiagLevel::Unknown;
    g.items << item(p + QStringLiteral(".state"), MX_TT("State"), stLevel,
                    n.st.state == ConnState::Connected ? MX_TT("Connected") : n.st.state == ConnState::Error ? MX_TT("Error") : MX_TT("Connecting..."),
                    n.st.statusText);
    // bindings
    for (const PortBinding &b : n.d.bindings) {
        if (b.ok && !b.error.isEmpty())   // listening, but not on the port that was set ("busy, using ...")
            g.items << item(QStringLiteral("%1.port.%2.%3").arg(p, b.proto.toLower()).arg(b.port),
                            MX_TT("Listen %1 %2").user(b.proto).num(b.port), DiagLevel::Limited, MX_TT("Listening, other port"), b.error.toTyped(),
                            MX_TT("The %1 port set in the settings is used by another program (%2), so OctoMX took another one. It works, but a port you forwarded by hand now points to the wrong port: close the other program or change the port in the settings.").user(b.proto).arg(b.error));
        else if (b.ok)
            g.items << item(QStringLiteral("%1.port.%2.%3").arg(p, b.proto.toLower()).arg(b.port),
                            MX_TT("Listen %1 %2").user(b.proto).num(b.port), DiagLevel::Ok, MX_TT("Listening"), whole(b.purpose));
        else
            g.items << item(QStringLiteral("%1.port.%2.%3").arg(p, b.proto.toLower()).arg(b.port),
                            MX_TT("Listen %1 %2").user(b.proto).num(b.port), DiagLevel::Broken, MX_TT("Failed"), b.error.toTyped(),
                            b.purpose.isEmpty()
                                ? MX_TT("OctoMX could not open %1 port %2: %3. Another program probably uses it: close it or pick another port in the settings.").user(b.proto).num(b.port).arg(b.error)
                                : MX_TT("OctoMX could not open %1 port %2 (%3): %4. Another program probably uses it: close it or pick another port in the settings.").user(b.proto).num(b.port).ours(b.purpose).arg(b.error));
    }
    for (const PortBinding &b : n.d.bindings)
        if (b.ok) g.items << mappingItem(b, net);
    for (const PortMapping &m : n.d.ownMappings) {
        g.items << item(QStringLiteral("%1.map.%2.%3").arg(p, m.proto.toLower()).arg(m.internalPort),
                        MX_TT("Port mapping %1 %2").user(m.proto).num(m.internalPort),
                        m.result == PortMapping::Mapped ? DiagLevel::Ok : m.result == PortMapping::Failed ? DiagLevel::Limited : DiagLevel::Unknown,
                        m.result == PortMapping::Mapped ? MX_TT("Mapped by %1, external %2").user(m.method).num(m.externalPort) : m.error.toTyped(),
                        MX_TT("by the network itself"));
    }
    // reachability, with the public checker and the overlay probe as extra evidence
    const Merged m = mergedReach(n);   // [fw-ui] shared with reachNotes()
    const Reach tcp = m.tcp, udp = m.udp;
    const TypedText tcpEv = m.tcpEv, udpEv = m.udpEv;
    const int blockedPort = m.blockedPort;
    const bool hasTcp = m.hasTcp, hasUdp = m.hasUdp;
    const TypedText advice = forwardAdvice(n.d.bindings);
    auto reachItem = [&](const QString &proto, Reach r, const TypedText &ev) {
        const DiagLevel lv = r == Reach::Yes ? DiagLevel::Ok : r == Reach::No ? DiagLevel::Limited : DiagLevel::Unknown;
        TypedText explain;
        if (r == Reach::No && proto == QLatin1String("TCP") && blockedPort > 0)
            explain = MX_TT("Your router forwards port %1, but it is still closed from the internet: your provider (or a firewall in the router) blocks it. "
                                     "Ports 6881 to 6889 and 4444 are often blocked. Choose another port in the settings (for example one between 20000 and 60000).")
                          .num(blockedPort);
        else if (r == Reach::No && proto == QLatin1String("TCP") && net == Net::BitTorrent && udp == Reach::Yes)   // [fw-ui]
            explain = /*: Connection Test, BitTorrent, Reachable from the internet (TCP): No while UDP is reachable. %1: the forwarding advice ("In your router, forward TCP port 6881 and UDP port 6881 to pc-1.") */
                MX_TT("Peers cannot connect to you over TCP, but peers that use uTP still can: it runs over UDP, which comes in. Downloads work. %1").arg(advice);
        else if (r == Reach::No)
            explain = MX_TT("Others cannot connect to you over %1 on %2: downloads work, but with fewer sources (two firewalled users cannot connect to each other). %3")
                          .user(proto).user(netName(net)).arg(advice);
        else if (r == Reach::Unknown)
            explain = MX_TT("No evidence yet whether %1 can reach you over %2. Press Test Now, or Check Ports Online.").user(netName(net)).user(proto);
        return item(QStringLiteral("%1.reach.%2").arg(p, proto.toLower()), MX_TT("Reachable from the internet (%1)").user(proto), lv,
                    reachText(r), ev, explain);
    };
    if (hasTcp) g.items << reachItem(QStringLiteral("TCP"), tcp, tcpEv);
    if (hasTcp && tcp == Reach::No && blockedPort > 0)
        g.items << item(p + QStringLiteral(".blocked"), MX_TT("Forwarded port"), DiagLevel::Limited, MX_TT("Blocked before the router"),
                        MX_TT("TCP %1 is forwarded, the public checker still finds it closed").num(blockedPort));
    if (hasUdp) g.items << reachItem(QStringLiteral("UDP"), udp, udpEv);
    const QString ext = !n.d.externalAddress.isEmpty() ? n.d.externalAddress : n.st.externalAddress;
    if (!ext.isEmpty())
        g.items << item(p + QStringLiteral(".external"), MX_TT("External address"), DiagLevel::Ok, TypedText::outside(ext),
                        n.d.externalUdpPort <= 0 ? n.d.externalSeenBy.toTyped()
                        : n.d.externalSeenBy.isEmpty() ? MX_TT("UDP port %1 as seen by others").num(n.d.externalUdpPort)
                        : typedList({n.d.externalSeenBy, MX_TT("UDP port %1 as seen by others").num(n.d.externalUdpPort)}));
    // outbound health
    const QStringList hosts = hostsFor(n);
    if (!hosts.isEmpty()) {
        QStringList bad, unknown;
        int good = 0;
        for (const QString &h : hosts) {
            if (!m_dns.contains(h)) unknown << h;
            else if (m_dns.value(h).r.ok) ++good;
            else bad << h;
        }
        if (good + bad.size() == 0)
            g.items << item(p + QStringLiteral(".dns"), MX_TT("Name lookups (DNS)"), DiagLevel::Unknown,
                            MX_TT("Not tested"), typedNoun(hosts.size(), MX_TR("host name")),
                            MX_TT("Press Test Now to check that the server and tracker names of this network resolve."));
        else if (bad.isEmpty())
            g.items << item(p + QStringLiteral(".dns"), MX_TT("Name lookups (DNS)"), DiagLevel::Ok,
                            /*: Connection Test, a network's Name lookups (DNS). %n: host names of servers and trackers that resolve; %1: all host names tested */ MX_TN("%n of %1 resolve", "%n of %1 resolve", good).num(good + bad.size()),   // [plural-1] the verb follows the first count
                            unknown.isEmpty() ? TypedText() : /*: Connection Test, a network's Name lookups (DNS): host names of servers and trackers not tested yet */ MX_TN("%n not tested", "%n not tested", unknown.size()));
        else
            g.items << item(p + QStringLiteral(".dns"), MX_TT("Name lookups (DNS)"), good == 0 ? DiagLevel::Broken : DiagLevel::Limited,
                            /*: Connection Test, a network's Name lookups (DNS). %n: host names of servers and trackers that do not resolve; %1: all host names tested */ MX_TN("%n of %1 do not resolve", "%n of %1 do not resolve", bad.size()).num(good + bad.size()), TypedText::outside(bad.mid(0, 6).join(QStringLiteral(", "))),
                            MX_TT("These names do not resolve: %1. If they work elsewhere, your provider's DNS may block them: use another DNS server (Settings, Internet Connection, or your router).").user(bad.join(QStringLiteral(", "))));
    }
    // [small-612] not for ed3k: its own row (ed3k.nodes) tells about its nodes in its words; this one, with the DHT's
    // advice (magnet links), headed the ed3k group when no node answered
    if (n.d.dhtNodes >= 0 && net != Net::Ed3k) {
        const bool replies = n.d.dhtReplies != 0;
        const DiagLevel lv = n.d.dhtNodes > 0 ? DiagLevel::Ok : (n.st.state == ConnState::Connected || m_started.secsTo(QDateTime::currentDateTime()) > 60 ? DiagLevel::Broken : DiagLevel::Unknown);
        const TypedText det = n.d.dhtReplies >= 0 ? MX_TN("%n answer received", "%n answers received", n.d.dhtReplies) : TypedText();
        g.items << item(p + QStringLiteral(".dht"), net == Net::Kad ? MX_TT("Kad contacts") : TypedText::outside(QStringLiteral("DHT")), lv,
                        typedNoun(n.d.dhtNodes, MX_TR("node")), det,
                        lv == DiagLevel::Broken ? MX_TT("No %1 node answers: UDP seems blocked (firewall, VPN, or a router that drops UDP). Magnet links and serverless search need it.").user(net == Net::Kad ? QStringLiteral("Kad") : QStringLiteral("DHT"))
                                                : replies ? TypedText() : MX_TT("No answers yet."));
    }
    if (n.d.connectAttempts > 0) {
        const int pct = n.d.connectOk * 100 / qMax(1, n.d.connectAttempts);
        g.items << item(p + QStringLiteral(".tcpout"), MX_TT("Outgoing connections"), pct >= 5 || n.d.connectAttempts < 20 ? DiagLevel::Ok : DiagLevel::Limited,
                        /*: Connection Test, a network's Outgoing connections. %n: connection attempts that connected; %1: all connection attempts; %2: the percentage */ MX_TN("%n of %1 connected (%2 %)", "%n of %1 connected (%2 %)", n.d.connectOk).num(n.d.connectAttempts).num(pct), TypedText(),
                        pct < 5 && n.d.connectAttempts >= 20 ? MX_TT("Almost no outgoing connection succeeds: a firewall or security program may block OctoMX.") : TypedText());
    }
    if (n.d.incomingConnections >= 0)
        g.items << item(p + QStringLiteral(".incoming"), MX_TT("Incoming connections"), n.d.incomingConnections > 0 ? DiagLevel::Ok : DiagLevel::Unknown,
                        MX_TT("%1").num(n.d.incomingConnections), net == Net::BitTorrent ? MX_TT("last 15 min") : MX_TT("this session"));
    if (net == Net::BitTorrent) {
        // one silent tracker or router is normal (they go down); all of them silent means UDP is blocked
        int udpOk = 0;
        for (const Timed &t : m_udpTrackers) if (t.r.ok) ++udpOk;
        for (const Timed &t : m_dhtPings) if (t.r.ok) ++udpOk;
        const bool udpTested = !m_udpTrackers.isEmpty() || !m_dhtPings.isEmpty();
        const DiagLevel silent = udpOk > 0 ? DiagLevel::Unknown : DiagLevel::Broken;
        for (const Timed &t : m_udpTrackers)
            g.items << item(QStringLiteral("%1.udptracker.%2").arg(p, t.what), MX_TT("UDP tracker %1").user(t.what), t.r.ok ? DiagLevel::Ok : silent,
                            t.r.ok ? MX_TT("Answers (%1 ms)").num(t.r.ms) : MX_TT("No answer"), t.r.ok ? TypedText::outside(t.r.detail) : TypedText::either(t.r.error),
                            t.r.ok ? TypedText() : udpOk > 0 ? MX_TT("This tracker did not answer, the others did: it is probably down.")
                                                           : MX_TT("No UDP tracker and no DHT router answered: UDP seems blocked (firewall, VPN or router)."));
        for (const Timed &t : m_dhtPings)
            g.items << item(QStringLiteral("%1.dhtping.%2").arg(p, t.what), MX_TT("DHT ping %1").user(t.what), t.r.ok ? DiagLevel::Ok : silent,
                            t.r.ok ? MX_TT("Answers (%1 ms)").num(t.r.ms) : MX_TT("No answer"), t.r.ok ? TypedText::outside(t.r.detail) : TypedText::either(t.r.error),
                            t.r.ok ? TypedText() : udpOk > 0 ? MX_TT("This DHT router did not answer, another one did: no problem.") : TypedText());
        if (udpTested && udpOk == 0)
            g.items << item(p + QStringLiteral(".udp"), MX_TT("Outgoing UDP"), DiagLevel::Broken, MX_TT("Blocked"),
                            MX_TT("no UDP tracker or DHT router answered"),
                            MX_TT("Nothing answers over UDP: magnet links (DHT), UDP trackers and uTP peers cannot work. Check the firewall, security program or VPN."));
    }
    for (const Timed &t : m_https) {
        if (t.what.section(QLatin1Char('|'), 0, 0) != netName(net)) continue;
        const QString host = t.what.section(QLatin1Char('|'), 1);
        g.items << item(QStringLiteral("%1.https.%2").arg(p, host), MX_TT("Web access %1").user(host), t.r.ok ? DiagLevel::Ok : DiagLevel::Limited,
                        t.r.ok ? MX_TT("Reachable (%1)").user(t.r.detail) : MX_TT("Not reachable"), t.r.ok ? TypedText() : TypedText::either(t.r.error));
    }
    g.items << n.d.items;
    // [fw-ui] rows that are good news only while others can reach us
    diag::markReachLimits(g.items, reachFactsOf(n, m), m_started.secsTo(QDateTime::currentDateTime()));
    // group level and line
    DiagLevel lv = DiagLevel::Unknown;
    const DiagItem *firstBad = nullptr;
    for (const DiagItem &i : g.items) {
        lv = diagWorse(lv, i.level);
        if (!firstBad && i.level == DiagLevel::Broken) firstBad = &i;
    }
    g.level = lv;
    if (firstBad) g.result = MX_TT("%1: %2").arg(firstBad->check).arg(firstBad->result);
    else if (tcp == Reach::No || udp == Reach::No) g.result = MX_TT("Works, not reachable from the internet");
    else if (tcp == Reach::Yes) g.result = MX_TT("Works, reachable from the internet");
    else if (lv == DiagLevel::Limited) {
        for (const DiagItem &i : g.items)
            if (i.level == DiagLevel::Limited) { g.result = MX_TT("%1: %2").arg(i.check).arg(i.result); break; }
    } else if (n.st.state == ConnState::Connected) g.result = hasTcp || hasUdp ? MX_TT("Works, reachability unknown") : MX_TT("Works");
    else g.result = MX_TT("Connecting...");
    // the forwarding advice only while some port is not proven reachable
    const bool allReachable = (!hasTcp || tcp == Reach::Yes) && (!hasUdp || udp == Reach::Yes);
    g.explain = allReachable ? TypedText() : advice;
    return g;
}

QList<DiagGroup> DiagnosticsManager::downloadGroups() const
{
    QList<DiagGroup> out;
    if (!m_engine) return out;
    const diag::DownloadContext c = downloadContext();
    for (const diag::DownloadFacts &f : m_engine->diagFacts()) {
        if (f.finished) continue;
        DiagGroup g;
        g.id = diagGroupIdForDownload(f.id);
        g.title = f.name.isEmpty() ? f.id : f.name;
        g.downloadId = f.id;
        TorrentDiag t;
        if (m_torrents && !f.torrentId.isEmpty()) t = m_torrents->torrentDiagnostics(f.torrentId);
        const diag::Verdict v = diag::downloadVerdict(f, t, c);
        g.level = f.paused ? DiagLevel::Off : v.level;
        g.result = f.paused ? MX_TT("Paused") : !v.sentence.isEmpty() ? v.sentence.toTyped()
                                       : f.rateBps > 0 ? MX_TT("Downloading at %1 KB/s").num(f.rateBps / 1024)
                                                       : MX_TT("Nothing unusual");
        const QString dp = QStringLiteral("dl.%1.").arg(f.id);
        if (!v.sentence.isEmpty()) g.items << item(dp + QStringLiteral("diagnosis"), MX_TT("Diagnosis"), v.level, v.sentence);
        if (!f.active && !f.finished && !f.paused)
            g.items << item(dp + QStringLiteral("slot"), MX_TT("Slot"), DiagLevel::Limited, MX_TT("Locally queued"),
                            /*: Connection Test, a download's Slot. %n: downloads running now; %1: how many may run at once */ MX_TN("%n of %1 active", "%n of %1 active", c.activeDownloads).num(c.maxDownloads));
        if (f.indexSeeds >= 0 || f.indexPeers >= 0)
            g.items << item(dp + QStringLiteral("index"), MX_TT("Index numbers"), DiagLevel::Unknown,
                            typedList({typedNoun(qMax(0, f.indexSeeds), MX_TR("seed")), typedNoun(qMax(0, f.indexPeers), MX_TR("peer"))}),
                            f.indexName.isEmpty() ? MX_TT("reported by the index") : MX_TT("reported by %1").user(f.indexName),   // [lang-1] not a prefix of "reported by %1: ..."
                            MX_TT("What the search index said when it listed the torrent. Index numbers can be days or years old."));
        if (t.valid) {
            if (t.queued)
                g.items << item(dp + QStringLiteral("btqueue"), MX_TT("BitTorrent queue"), DiagLevel::Limited, MX_TT("Queued"),
                                MX_TT("Active torrent downloads = %1").num(c.btActiveLimit));
            g.items << item(dp + QStringLiteral("metadata"), MX_TT("Torrent details (metadata)"), t.hasMetadata ? DiagLevel::Ok : DiagLevel::Unknown,
                            t.hasMetadata ? MX_TT("Received") : MX_TT("Waiting for a peer to send them"));
            QList<TypedText> from;
            if (t.fromTrackers) from << MX_TT("trackers %1").num(t.fromTrackers);
            if (t.fromDht) from << MX_TT("DHT %1").num(t.fromDht);
            if (t.fromPex) from << MX_TT("peer exchange %1").num(t.fromPex);
            if (t.fromLsd) from << MX_TT("local network %1").num(t.fromLsd);
            if (t.fromIncoming) from << MX_TT("incoming %1").num(t.fromIncoming);
            if (t.fromOther) from << MX_TT("other %1").num(t.fromOther);
            g.items << item(dp + QStringLiteral("known"), MX_TT("Peers known"), t.knownPeers > 0 ? DiagLevel::Ok : DiagLevel::Unknown,
                            // [lang-1] review 2: texts of ours, one whole text
                            MX_TT("%1 (%2)").arg(mx::typedNoun(qMax(0, t.knownPeers), MX_TR("peer"))).arg(mx::typedNoun(qMax(0, t.knownSeeds), MX_TR("seed"))),
                            from.isEmpty() ? TypedText() : MX_TT("from %1").arg(typedList(from)));
            const int failed = t.failedTimeout + t.failedRefused + t.failedHandshake + t.failedBanned + t.failedOther;
            g.items << item(dp + QStringLiteral("connect"), MX_TT("Connections"), t.connectedNow > 0 ? DiagLevel::Ok : (t.connectAttempts > 10 ? DiagLevel::Limited : DiagLevel::Unknown),
                            /*: Connection Test, a torrent's Connections. %n: peers connected now; %1: the seeds among them ("1 seed"); %2: the connection attempts so far ("61 attempts") */ MX_TN("%n connected (%1), %2", "%n connected (%1), %2", t.connectedNow).arg(mx::typedNoun(t.seedsConnected, MX_TR("seed"))).arg(mx::typedNoun(t.connectAttempts, MX_TR("attempt"))),
                            failed ? MX_TT("failed: %1").arg(typedList({/*: connection attempts to peers of a torrent that timed out (Connection Test, a torrent's Connections, "failed: 44 timed out, 9 refused"; a download's diagnosis, "12 addresses tried, 10 timed out") */ MX_TN("%n timed out", "%n timed out", t.failedTimeout),   // [plural-1] each count its own form
                                                                /*: connection attempts to peers of a torrent that the peer refused (Connection Test, a torrent's Connections: "failed: 44 timed out, 9 refused") */ MX_TN("%n refused", "%n refused", t.failedRefused),
                                                                /*: connection attempts to peers of a torrent that failed in the handshake (Connection Test, a torrent's Connections: "failed: 44 timed out, 4 handshake") */ MX_TN("%n handshake", "%n handshake", t.failedHandshake),
                                                                /*: connection attempts to peers of a torrent that failed because the peer is banned (IP filter) (Connection Test, a torrent's Connections: "failed: 44 timed out, 1 banned") */ MX_TN("%n banned", "%n banned", t.failedBanned, "connections"),
                                                                /*: connection attempts to peers of a torrent that failed for another reason (Connection Test, a torrent's Connections: "failed: 44 timed out, 2 other") */ MX_TN("%n other", "%n other", t.failedOther)}))
                                   : TypedText());
            if (t.connectedNow > 0)
                g.items << item(dp + QStringLiteral("choke"), MX_TT("Peers that choke us"), t.interesting > 0 && t.chokingUs >= t.interesting ? DiagLevel::Limited : DiagLevel::Ok,
                                /*: Connection Test, a torrent's Peers that choke us. %n: connected peers that have pieces we need; %1: those of them that keep us waiting (choke us) */ MX_TN("%1 of %n that has pieces we need", "%1 of %n that have pieces we need", t.interesting).num(t.chokingUs),
                                t.slowPeers ? /*: Connection Test, a torrent's Peers that choke us: connected peers that send us less than 2 KB/s */ MX_TN("%n slow (under 2 KB/s)", "%n slow (under 2 KB/s)", t.slowPeers) : TypedText());
            if (t.dhtEnabled)
                g.items << item(dp + QStringLiteral("dht"), MX_TT("DHT lookup"), t.dhtPeers > 0 ? DiagLevel::Ok : (t.dhtLookups > 0 ? DiagLevel::Limited : DiagLevel::Unknown),
                                t.dhtLookups == 0 ? MX_TT("No answer yet") : MX_TN("%n lookup returned %1", "%n lookups returned %1", t.dhtLookups).arg(mx::typedNoun(t.dhtPeers, MX_TR("peer"))),
                                MX_TT("%1 in the routing table").arg(mx::typedNoun(qMax(0, t.dhtNodes), MX_TR("node"))));
            else
                g.items << item(dp + QStringLiteral("dht"), MX_TT("DHT lookup"), DiagLevel::Off, MX_TT("DHT switched off"));
            for (const TrackerDiag &tr : t.trackers.mid(0, 10)) {
                DiagLevel lv = DiagLevel::Unknown;
                TypedText res;
                if (tr.dnsFailed) { lv = DiagLevel::Limited; res = MX_TT("Name does not resolve"); }
                else if (tr.working) { lv = DiagLevel::Ok; res = tr.peersReturned >= 0 ? MX_TT("Works, %1").arg(typedNoun(tr.peersReturned, MX_TR("peer"))) : MX_TT("Works"); }
                else if (tr.updating) res = MX_TT("Announcing...");
                else if (!tr.error.isEmpty() || tr.fails > 0) { lv = DiagLevel::Limited; res = MX_TT("Fails"); }
                else res = tr.contacted ? MX_TT("No answer") : MX_TT("Not contacted yet");
                // [lang-1] review 2: the tracker's own message has a place of its own, never next to our words
                const bool scrape = tr.seeds >= 0 || tr.leechers >= 0;
                const TypedText seeds = typedNoun(qMax(0, tr.seeds), MX_TR("seed")), peers = typedNoun(qMax(0, tr.leechers), MX_TR("peer"));
                TypedText det;
                if (!tr.error.isEmpty())
                    det = scrape ? MX_TT("%1, scrape %2, %3").user(tr.error).arg(seeds).arg(peers) : TypedText::outside(tr.error);   // review 3: classic, typed
                else if (scrape)
                    det = MX_TT("scrape %1, %2").arg(seeds).arg(peers);
                g.items << item(dp + QStringLiteral("tracker.") + tr.host, MX_TT("Tracker %1").user(tr.host), lv, res, det);
            }
        }
        if (f.sourcesKnown > 0 || !t.valid) {
            QStringList nets;
            for (auto it = f.knownByNet.constBegin(); it != f.knownByNet.constEnd(); ++it)
                nets << QStringLiteral("%1 %2").arg(netName(Net(it.key()))).arg(it.value());
            nets.sort();   // [lang-1] network names and counts: no words of ours
            g.items << item(dp + QStringLiteral("sources"), MX_TT("Other sources"), f.sourcesTransferring > 0 ? DiagLevel::Ok : (f.sourcesKnown > 0 ? DiagLevel::Unknown : DiagLevel::Unknown),
                            typedList({/*: Connection Test, a download's Other sources: the download sources known */ MX_TN("%n known", "%n known", f.sourcesKnown),   // [plural-1] each count its own form
                                       /*: Connection Test, a download's Other sources: the download sources with a connection open */ MX_TN("%n open", "%n open", f.sourcesOpen), /*: download sources that have us in their upload queue (Connection Test, a download's Other sources; Transfers, the "+ 3 more sources" row of a download) */ MX_TN("%n queued", "%n queued", f.sourcesQueued),
                                       /*: Connection Test, a download's Other sources: the download sources sending us data */ MX_TN("%n sending", "%n sending", f.sourcesTransferring), /*: Connection Test, a download's Other sources: the download sources that failed */ MX_TN("%n failed", "%n failed", f.sourcesFailed, "sources")}),
                            TypedText::outside(nets.join(QStringLiteral(", "))));
            QList<TypedText> reasons;
            QList<QPair<QString, int>> sorted;
            for (auto it = f.failReasons.constBegin(); it != f.failReasons.constEnd(); ++it)
                sorted << qMakePair(QStringLiteral("%1 x %2").arg(it.value()).arg(it.key()), it.value());
            std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
            for (const auto &r : sorted) {
                const QString key = r.first.section(QStringLiteral(" x "), 1);
                reasons << MX_TT("%1 x %2").num(r.second).arg(TypedText::either(key));   // the reason: one of ours, or the other side's
            }
            if (!reasons.isEmpty()) {
                TypedText list = reasons.first();
                for (qsizetype i = 1; i < qMin<qsizetype>(5, reasons.size()); ++i) list = MX_TT("%1; %2").arg(list).arg(reasons.at(i));
                g.items << item(dp + QStringLiteral("failures"), MX_TT("Source failures"), DiagLevel::Unknown, MX_TT("%1").num(f.sourcesFailed), list);
            }
        }
        out << g;
    }
    return out;
}

QStringList DiagnosticsManager::recentProblems(int max) const
{
    QString path = logFilePath();
    if (path.isEmpty()) path = m_profile + QStringLiteral("/logs/octomx.log");
    QFile f(path);
    QStringList out;
    if (!f.open(QIODevice::ReadOnly)) return out;
    const qint64 tail = 1024 * 1024;
    if (f.size() > tail) f.seek(f.size() - tail);
    const QList<QByteArray> lines = f.readAll().split('\n');
    static const QRegularExpression re(QStringLiteral("^\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d\\.\\d+ [WCF] "));
    for (const QByteArray &l : lines) {
        const QString s = QString::fromUtf8(l).trimmed();
        if (re.match(s).hasMatch()) out << withoutUserTextMarks(s).left(400);   // [iss-10] the marks are for the problem report
    }
    if (out.size() > max) out = out.mid(out.size() - max);
    return out;
}

DiagReport DiagnosticsManager::report() const
{
    DiagReport r;
    r.generated = QDateTime::currentDateTime();
    r.version = QStringLiteral(MX_VERSION_STRING);
    r.os = QStringLiteral("%1, %2 %3, %4").arg(QSysInfo::prettyProductName(), QSysInfo::kernelType(), QSysInfo::kernelVersion(), QSysInfo::currentCpuArchitecture());
#ifdef Q_OS_WIN
    {
        // running under wine? (ntdll exports wine_get_version)
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll && GetProcAddress(ntdll, "wine_get_version")) r.os += QStringLiteral(" (under wine)");
    }
#endif
    const QList<NetFacts> nets = gatherNets();
    r.groups << generalGroup(nets);
    for (const NetFacts &n : nets) r.groups << networkGroup(n);
    r.groups << downloadGroups();
    const diag::Verdict s = diag::reportSummary(r.groups, m_network ? m_network->sharedFileCount() : -1);   // [fw-ui]
    r.level = s.level;
    r.summary = s.sentence;
    r.logLines = recentProblems(200);
    r.logFile = logFilePath().isEmpty() ? m_profile + QStringLiteral("/logs/octomx.log") : logFilePath();
    r.testRunning = m_testRunning;
    r.testPercent = m_testPercent;
    r.testStep = m_testText;
    r.lastTest = m_lastTest;
    r.privateValues = privateValuesOf(m_env, m_mapper->router());   // [res-1]
    return r;
}

DiagPrivateValues DiagnosticsManager::privateValuesOf(const diag::NetEnv &env, const diag::RouterInfo &router)
{
    DiagPrivateValues p;
    for (const diag::AdapterInfo &a : env.adapters) {
        p.ownAddresses << a.ipv4 << a.ipv6;
        for (const QString &n : {a.name, a.humanName})
            if (!genericAdapterName(n)) p.adapterNames << n;
    }
    p.ownAddresses << env.defaultSource << router.localAddress;
    if (!genericAdapterName(env.defaultAdapter)) p.adapterNames << env.defaultAdapter;
    p.routerAddresses << (env.gateway.isNull() ? QString() : env.gateway.toString()) << router.gateway << router.address << router.otherAddresses;
    p.routerNames << router.friendlyName << router.manufacturer << router.model << router.otherNames;
    p.routerUrls << router.location << router.controlUrl;
    p.hostNames << QSysInfo::machineHostName();
    for (QStringList *l : {&p.ownAddresses, &p.routerAddresses, &p.routerNames, &p.routerUrls, &p.adapterNames, &p.hostNames}) {
        l->removeAll(QString());
        l->removeDuplicates();
    }
    return p;
}

QString DiagnosticsManager::startupBlock() const
{
    QStringList l;
    QStringList ad;
    for (const diag::AdapterInfo &a : m_env.adapters)
        ad << QStringLiteral("%1 %2%3%4").arg(userText(a.humanName), userText((a.ipv4 + a.ipv6.mid(0, 1)).join(QLatin1Char('/'))),
                                              a.isDefault ? QStringLiteral(" (default route)") : QString(),
                                              a.kindNote.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(a.kindNote));
    l << QStringLiteral("connection at start: adapters %1; gateway %2; proxy %3; bind %4")
             .arg(ad.join(QStringLiteral(", ")), m_env.gateway.isNull() ? QStringLiteral("unknown") : userText(m_env.gateway.toString()),
                  m_settings->s(keys::connection::ProxyType), m_settings->s(keys::connection::BindInterface).isEmpty() ? QStringLiteral("all") : userText(m_settings->s(keys::connection::BindInterface)));
    QStringList ls;
    for (const NetFacts &n : gatherNets()) {
        if (!n.running) continue;
        QStringList b;
        for (const PortBinding &x : n.d.bindings)
            b << QStringLiteral("%1 %2 %3").arg(x.proto).arg(x.port).arg(x.ok ? QStringLiteral("ok") : QStringLiteral("FAILED (%1)").arg(x.error));
        ls << QStringLiteral("%1: %2").arg(netName(n.plugin->net()), b.isEmpty() ? QStringLiteral("no listening ports") : b.join(QStringLiteral(", ")));
    }
    l << QStringLiteral("connection at start: listen %1").arg(ls.join(QStringLiteral("; ")));
    const diag::RouterInfo r = m_mapper->router();
    QStringList mp;
    for (const PortMapping &m : m_mapper->mappings()) {
        QString s = QStringLiteral("%1 %2").arg(m.proto).arg(m.internalPort);
        switch (m.result) {
        case PortMapping::Mapped: s += QStringLiteral(" -> %1 (%2)").arg(m.externalPort).arg(m.method); break;
        case PortMapping::Failed: s += QStringLiteral(" failed (%1)").arg(m.error); break;
        case PortMapping::Off: s += QStringLiteral(" off"); break;
        default: s += QStringLiteral(" pending"); break;
        }
        mp << s;
    }
    l << QStringLiteral("connection at start: router %1%2, internet address %3; mappings %4")
             .arg(r.method().isEmpty() ? QStringLiteral("not found") : r.method(),
                  r.friendlyName.isEmpty() ? QString() : QStringLiteral(" \"%1\"").arg(userText(r.friendlyName)),
                  r.wan().isEmpty() ? QStringLiteral("unknown") : userText(r.wan()), mp.isEmpty() ? QStringLiteral("none") : mp.join(QStringLiteral(", ")));
    return l.join(QLatin1Char('\n'));
}

// ------------------------------------------------------------------------------------ firewall
void DiagnosticsManager::runFirewallCheck()
{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    if (m_firewallRunning) return;
    m_firewallRunning = true;
    const QString exe = QCoreApplication::applicationFilePath();
    auto *w = new QFutureWatcher<diag::FirewallState>(this);
    connect(w, &QFutureWatcher<diag::FirewallState>::finished, this, [this, w] {
        m_firewall = w->result();
        m_firewallRunning = false;
        w->deleteLater();
#ifdef Q_OS_MACOS
        qCInfo(lcDiag).noquote() << QStringLiteral("macOS Firewall: %1").arg(
            !m_firewall.checked ? m_firewall.error
                                : QStringLiteral("%1, %2%3%4").arg(m_firewall.enabled ? QStringLiteral("on") : QStringLiteral("off"), m_firewall.profiles,
                                                                    m_firewall.blockAllInbound ? QStringLiteral(", blocks all incoming") : QString(),
                                                                    m_firewall.blockRules ? QStringLiteral(", blocks OctoMX")
                                                                    : m_firewall.allowRules ? QStringLiteral(", OctoMX allowed") : QString()));
#else
        qCInfo(lcDiag).noquote() << QStringLiteral("Windows Firewall: %1").arg(
            !m_firewall.checked ? m_firewall.error
                                : QStringLiteral("%1 (%2), %3 allow / %4 block rules for this program%5")
                                      .arg(m_firewall.enabled ? QStringLiteral("on") : QStringLiteral("off"), m_firewall.profiles)
                                      .arg(m_firewall.allowRules).arg(m_firewall.blockRules)
                                      .arg(m_firewall.blockAllInbound ? QStringLiteral(", blocks all incoming") : QString()));
#endif
        scheduleReportChanged();
    });
#ifdef Q_OS_MACOS
    w->setFuture(QtConcurrent::run([exe] { return diag::checkMacFirewall(exe); }));
#else
    w->setFuture(QtConcurrent::run([exe] { return diag::checkWindowsFirewall(exe); }));
#endif
#endif
}

// ------------------------------------------------------------------------------------ the test
QString DiagnosticsManager::portCheckService() const
{
    const QString t = m_settings->s(keys::diag::PortCheckUrl).trimmed();
    if (t.isEmpty() || !t.contains(QLatin1String("%1"))) return QString();
    return QUrl(QString(t).replace(QLatin1String("%1"), QStringLiteral("1"))).host();
}

void DiagnosticsManager::checkPortsOnline()
{
    if (m_portCheckRunning) return;
    const QString tmpl = m_settings->s(keys::diag::PortCheckUrl).trimmed();
    QList<int> ports;
    QList<PortProbe> probes;
    for (NetworkPlugin *p : m_network->plugins()) {
        if (!m_network->isRunning(p->net())) continue;
        for (const PortBinding &b : p->diagnostics().bindings) {
            if (!b.ok) continue;
            if (b.proto == QLatin1String("TCP") && !ports.contains(b.port)) ports << b.port;
            bool dup = false;
            for (const PortProbe &x : probes) if (x.proto == b.proto && x.port == b.port) dup = true;
            if (!dup && probes.size() < 8) {
                PortProbe pr;
                pr.proto = b.proto;
                pr.port = b.port;
                pr.kind = probeKind(p->net(), b.proto);
                probes << pr;
            }
        }
    }
    // OctoMX peers first (they test UDP as well), if any is connected
    for (NetworkPlugin *p : m_network->plugins()) {
        if (!m_network->isRunning(p->net())) continue;
        const quint32 token = m_probeToken++;
        if (p->probePorts(token, probes)) {
            m_probeAsked = true;
            m_probeTokens.insert(token);
            break;
        }
    }
    // [net-2] nobody reaches us through a proxy: the checker would test the proxy's address
    if (tmpl.isEmpty() || !tmpl.contains(QLatin1String("%1")) || ports.isEmpty() || netpolicy::fromSettings(m_settings).proxy.active()) {
        scheduleReportChanged();
        return;
    }
    netpolicy::applyTo(m_nam, m_settings);
    m_portCheckRunning = true;
    const QString service = portCheckService();
    auto left = std::make_shared<int>(int(ports.size()));
    int delay = 0;
    for (int port : ports) {
        // one after the other, a second apart: the checker is someone else's service
        QTimer::singleShot(delay, this, [this, tmpl, port, service, left] {
            diag::publicPortCheck(this, m_nam, tmpl, port, 15000, [this, port, service, left](const CheckResult &r) {
                m_portChecks.insert(port, Timed{r, QDateTime::currentDateTime(), service});
                qCInfo(lcDiag).noquote() << QStringLiteral("port check by %1: TCP %2 %3").arg(userText(service), QString::number(port), r.answered ? (r.ok ? QStringLiteral("open") : QStringLiteral("closed")) : QStringLiteral("no verdict (%1)").arg(r.error));
                if (--*left == 0) m_portCheckRunning = false;
                scheduleReportChanged();
            });
        });
        delay += 1000;
    }
}

void DiagnosticsManager::progress(int pct, const QString &step)
{
    m_testPercent = pct;
    m_testText = step;
    emit testProgress(pct, step);
}

void DiagnosticsManager::startTest()
{
    if (m_testRunning) return;
    m_testRunning = true;
    m_testCancel = false;
    m_testStep = 0;
    m_pending = 0;
    qCInfo(lcDiag) << "connection test started";
    progress(1, MX_TR("Checking adapters and ports..."));
    m_stepTimer.start();
    testStep();
}

void DiagnosticsManager::cancelTest()
{
    if (!m_testRunning) return;
    m_testCancel = true;
    finishTest(true);
}

void DiagnosticsManager::finishTest(bool cancelled)
{
    m_stepTimer.stop();
    m_testRunning = false;
    m_lastTest = QDateTime::currentDateTime();
    progress(cancelled ? m_testPercent : 100, cancelled ? MX_TR("Cancelled") : MX_TR("Done"));
    qCInfo(lcDiag).noquote() << QStringLiteral("connection test %1; summary: %2").arg(cancelled ? QStringLiteral("cancelled") : QStringLiteral("finished"), report().summary);   // [iss-10] the program's sentence
    emit testFinished(cancelled);
    emit reportChanged();
}

void DiagnosticsManager::testStep()
{
    if (!m_testRunning || m_testCancel) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    auto enter = [this, now](int step, int pct, const QString &text) {
        m_testStep = step;
        m_stepStartMs = now;
        progress(pct, text);
    };
    auto timedOut = [this, now](int ms) { return now - m_stepStartMs >= ms; };
    switch (m_testStep) {
    case 0: {
        m_env = diag::probeNetEnv();
        for (NetworkPlugin *p : m_network->plugins())
            if (m_network->isRunning(p->net())) p->recheckConnectivity();
        syncBindings();
        runFirewallCheck();
        m_mapper->refresh();
        enter(1, 8, MX_TR("Asking the router to forward the ports..."));
        break;
    }
    case 1:
        if (!m_mapper->busy() || timedOut(m_stepTimeoutMs + 8000)) {
            // DNS of every host every running network depends on
            QStringList hosts;
            for (const NetFacts &n : gatherNets())
                if (n.running) for (const QString &h : hostsFor(n)) if (!hosts.contains(h)) hosts << h;
            m_dns.clear();
            m_pending = int(hosts.size());
            for (const QString &h : hosts)
                diag::dnsLookup(this, h, 6000, [this, h](const CheckResult &r) {
                    m_dns.insert(h, Timed{r, QDateTime::currentDateTime(), h});
                    if (!r.ok) qCInfo(lcDiag).noquote() << QStringLiteral("DNS: %1 does not resolve (%2)").arg(userText(h), r.error);
                    --m_pending;
                });
            enter(2, 30, MX_TR("Looking up %1...").arg(countNoun(hosts.size(), MX_TR("host name"))));
        } else {
            progress(qMin(28, m_testPercent + 1), m_testText);
        }
        break;
    case 2:
        if (m_pending <= 0 || timedOut(m_stepTimeoutMs)) {
            m_udpTrackers.clear();
            m_dhtPings.clear();
            m_pending = 0;
            const bool btRunning = m_network->isRunning(Net::BitTorrent);
            if (btRunning) {
                int n = 0;
                for (const QString &u : m_settings->sl(keys::bt::ExtraTrackers)) {
                    QString h;
                    quint16 port = 0;
                    if (!diag::parseUdpTracker(u, &h, &port) || n >= 3) continue;
                    ++n;
                    ++m_pending;
                    const QString what = QStringLiteral("%1:%2").arg(h, QString::number(port));
                    diag::udpTrackerHandshake(this, h, port, 8000, [this, what](const CheckResult &r) {
                        m_udpTrackers << Timed{r, QDateTime::currentDateTime(), what};
                        --m_pending;
                    });
                }
                n = 0;
                for (const QString &s : m_settings->sl(keys::bt::DhtBootstrapNodes)) {
                    QString h;
                    quint16 port = 0;
                    if (!diag::parseHostPortText(s, &h, &port, 6881) || n >= 2) continue;
                    ++n;
                    ++m_pending;
                    const QString what = QStringLiteral("%1:%2").arg(h, QString::number(port));
                    diag::dhtPing(this, h, port, 8000, [this, what](const CheckResult &r) {
                        m_dhtPings << Timed{r, QDateTime::currentDateTime(), what};
                        --m_pending;
                    });
                }
            }
            enter(3, 45, MX_TR("Testing UDP: tracker handshake and DHT ping..."));
        }
        break;
    case 3:
        if (m_pending <= 0 || timedOut(m_stepTimeoutMs)) {
            m_https.clear();
            m_pending = 0;
            QList<QPair<Net, QString>> urls;
            if (m_network->isRunning(Net::ED2K)) urls << qMakePair(Net::ED2K, m_settings->s(keys::ed2k::ServerListUrl));
            if (m_network->isRunning(Net::Kad)) urls << qMakePair(Net::Kad, m_settings->s(keys::kad::NodesDatUrl));
            if (m_network->isRunning(Net::Gnutella) && !m_settings->sl(keys::gnutella::GWebCaches).isEmpty())
                urls << qMakePair(Net::Gnutella, m_settings->sl(keys::gnutella::GWebCaches).value(0));
            for (NetworkPlugin *p : m_network->plugins())
                if ((p->net() == Net::Web || p->net() == Net::Http) && m_network->isRunning(p->net()))
                    for (const QString &h : p->diagnostics().hosts.mid(0, 4)) urls << qMakePair(p->net(), QStringLiteral("https://%1/").arg(h));
            netpolicy::applyTo(m_nam, m_settings);   // [net-2] as the networks: the proxy / the adapter
            for (const auto &u : urls) {
                if (u.second.isEmpty()) continue;
                ++m_pending;
                const QString what = netName(u.first) + QLatin1Char('|') + QUrl(u.second).host();
                diag::httpReach(this, m_nam, u.second, 8000, [this, what](const CheckResult &r) {
                    m_https << Timed{r, QDateTime::currentDateTime(), what};
                    --m_pending;
                });
            }
            enter(4, 60, MX_TR("Checking web access to servers and indexes..."));
        }
        break;
    case 4:
        if (m_pending <= 0 || timedOut(m_stepTimeoutMs)) {
            // only OctoMX peers here: the public port checker is asked from Check Ports Online
            m_probeAsked = false;
            QList<PortProbe> probes;
            for (NetworkPlugin *p : m_network->plugins())
                if (m_network->isRunning(p->net()))
                    for (const PortBinding &b : p->diagnostics().bindings)
                        if (b.ok && probes.size() < 8) {
                            PortProbe pr;
                            pr.proto = b.proto;
                            pr.port = b.port;
                            pr.kind = probeKind(p->net(), b.proto);
                            bool dup = false;
                            for (const PortProbe &x : probes) if (x.proto == pr.proto && x.port == pr.port) dup = true;
                            if (!dup) probes << pr;
                        }
            for (NetworkPlugin *p : m_network->plugins()) {
                if (!m_network->isRunning(p->net())) continue;
                const quint32 token = m_probeToken++;
                if (p->probePorts(token, probes)) {
                    m_probeAsked = true;
                    m_probeTokens.insert(token);
                    m_pending = 1;
                    break;
                }
            }
            enter(5, 72, m_probeAsked ? MX_TR("Asking other OctoMX users to connect back...") : MX_TR("Waiting for the networks' own checks..."));
        }
        break;
    case 5:
        if (!m_probeAsked || m_pending <= 0 || timedOut(m_stepTimeoutMs)) enter(6, 80, MX_TR("Waiting for the networks' own reachability checks..."));
        break;
    case 6: {
        // passive evidence: done early when every running network with ports has a verdict
        bool allKnown = true;
        for (const NetFacts &n : gatherNets()) {
            if (!n.running) continue;
            bool hasPorts = false;
            for (const PortBinding &b : n.d.bindings) if (b.ok && b.proto == QLatin1String("TCP")) hasPorts = true;
            if (hasPorts && n.d.tcpIn == Reach::Unknown) allKnown = false;
        }
        const qint64 waited = now - m_stepStartMs;
        progress(80 + int(qMin<qint64>(19, waited * 19 / qMax(1, m_passiveWaitMs))), m_testText);
        if (allKnown || waited >= m_passiveWaitMs) finishTest(false);
        break;
    }
    default:
        finishTest(false);
        break;
    }
    if (m_testRunning) scheduleReportChanged();
}

} // namespace mx
