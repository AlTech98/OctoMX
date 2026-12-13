// SPDX-License-Identifier: GPL-3.0-or-later
// [diag-1] Connection Test rules (see diag_rules.h). Every sentence is plain English with commas,
// no em dashes, and names one cause plus what to do.
#include "mx/value_formats.h"
#include "core/diag/diag_rules.h"
#include "mx/ui_text.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QSet>

namespace mx::diag {

namespace {
QString kbs(int bps) { return QString::number(qMax(0, bps) / 1024.0, 'f', bps < 10240 ? 1 : 0); }
}
QString valueFormatKbs(qint64 bps) { return kbs(int(qBound(qint64(0), bps, qint64(2147483647)))); }   // mx/value_formats.h

QString failureBucket(const QString &errorText)
{
    const QString e = errorText.toLower();
    if (e.isEmpty()) return QStringLiteral("other");
    if (e.contains(QLatin1String("timed out")) || e.contains(QLatin1String("timeout")) || e.contains(QLatin1String("no answer"))
        || e.contains(QLatin1String("no route")) || e.contains(QLatin1String("unreachable")))
        return QStringLiteral("timed out");
    if (e.contains(QLatin1String("refused")) || e.contains(QLatin1String("reset by peer")))
        return QStringLiteral("refused");
    if (e.contains(QLatin1String("encrypt")) || e.contains(QLatin1String("handshake")) || e.contains(QLatin1String("info-hash"))
        || e.contains(QLatin1String("info hash")) || e.contains(QLatin1String("end of file")) || e.contains(QLatin1String("obfusc")))
        return QStringLiteral("handshake");
    if (e.contains(QLatin1String("banned")) || e.contains(QLatin1String("blocked")) || e.contains(QLatin1String("self connection"))
        || e.contains(QLatin1String("filtered")))
        return QStringLiteral("banned");
    return QStringLiteral("other");
}

// the group titles (the networks' names), ", " between them
static TypedText outsideList(const QStringList &names)
{
    QList<TypedText> l;
    for (const QString &n : names) l << TypedText::outside(n);
    return typedList(l);
}

static bool slotLimited(const DownloadFacts &f, const DownloadContext &c, Verdict *v)
{
    if (f.active || f.finished || f.paused || f.error) return false;
    v->level = DiagLevel::Limited;
    v->sentence = MX_TN("Waiting for a free download slot: %n download is active and the limit is %1 "
                        "(Settings, File Transfers, Max total downloads).",
                        "Waiting for a free download slot: %n downloads are active and the limit is %1 "
                        "(Settings, File Transfers, Max total downloads).", c.activeDownloads).num(c.maxDownloads);
    return true;
}

Verdict torrentVerdict(const DownloadFacts &f, const TorrentDiag &t, const DownloadContext &c)
{
    Verdict v;
    if (f.finished || f.paused || t.paused) return v;
    if (slotLimited(f, c, &v)) return v;
    if (t.queued) {
        v.level = DiagLevel::Limited;
        v.sentence = MX_TN("Queued by BitTorrent: %n torrent download may run at once "
                           "(Settings, BitTorrent, Active torrent downloads). It starts when another one finishes or is paused.",
                           "Queued by BitTorrent: %n torrent downloads may run at once "
                           "(Settings, BitTorrent, Active torrent downloads). It starts when another one finishes or is paused.",
                           c.btActiveLimit > 0 ? c.btActiveLimit : 5);
        return v;
    }
    const int trackers = int(t.trackers.size());
    int dnsFailed = 0, trackersWorking = 0, trackerPeers = 0, trackersContacted = 0;
    for (const TrackerDiag &tr : t.trackers) {
        if (tr.dnsFailed) ++dnsFailed;
        if (tr.working) ++trackersWorking;
        if (tr.contacted || tr.fails > 0) ++trackersContacted;
        trackerPeers += qMax(0, tr.peersReturned);
    }
    const int failed = t.failedTimeout + t.failedRefused + t.failedHandshake + t.failedBanned + t.failedOther;
    const bool young = t.activeSec < 45;
    const bool dhtDead = t.dhtEnabled && t.dhtNodes == 0 && t.activeSec >= 30;
    const bool rateOk = t.downBps >= 50 * 1024;

    // healthy enough: nothing to say unless a throttle is visible
    if (rateOk) {
        if (c.downLimitKBs > 0 && t.downBps >= c.downLimitKBs * 1024 * 85 / 100) {
            v.level = DiagLevel::Limited;
            v.sentence = MX_TT("Your download limit of %1 KB/s is in force (Settings, Bandwidth); without it this download could be faster.")
                             .num(c.downLimitKBs);
            return v;
        }
        v.level = DiagLevel::Ok;
        return v;
    }
    if (t.connectedNow == 0) {
        if (dhtDead && trackersWorking == 0) {
            v.level = DiagLevel::Broken;
            v.sentence = MX_TT("DHT is not answering (0 nodes) and no tracker works: UDP seems blocked on this connection, so no peers can be found.");
            return v;
        }
        if (trackers > 0 && dnsFailed == trackers && t.dhtPeers == 0 && !young) {
            v.level = DiagLevel::Broken;
            v.sentence = MX_TN("The tracker host name does not resolve and %1: your provider's DNS may block trackers, try another DNS server (Settings, Internet Connection).",
                               "None of the %n tracker host names resolve and %1: your provider's DNS may block trackers, try another DNS server (Settings, Internet Connection).",
                               trackers).ours(t.dhtEnabled ? MX_TR("the DHT found no peers") : MX_TR("the DHT is switched off"));
            return v;
        }
        if (t.connectAttempts >= 10 && failed > 0) {
            const int to = t.failedTimeout, rf = t.failedRefused, hs = t.failedHandshake;
            if (to * 10 >= failed * 8) {
                v.level = DiagLevel::Broken;
                v.sentence = /*: %1: the peer addresses tried ("12 addresses"); %2: how many of them timed out ("all timed out", "10 timed out"). A download's diagnosis */
                    MX_TT("No peer answered: %1 tried, %2. Outgoing connections may be blocked (firewall, VPN or security program).")
                                 .arg(mx::typedNoun(t.connectAttempts, MX_TR("address"), MX_TR("addresses")))
                                 .arg(to == failed ? MX_TT("all timed out") : MX_TN("%n timed out", "%n timed out", to));
                return v;
            }
            if (hs * 2 >= failed) {
                v.level = DiagLevel::Broken;
                v.sentence = /*: %n: connection attempts to peers; %1: those the peer closed during the handshake. A download's diagnosis (Transfers, the tool tip of the download; Connection Test, the download's Diagnosis). The settings named as the Settings window names them: the BitTorrent page, its Encryption box and its choices Prefer encryption and Require encryption */ MX_TN("Peers close the connection during the handshake (%1 of %n tried): check Settings, BitTorrent, Encryption (Prefer encryption works with everybody, Require encryption does not).",
                                   "Peers close the connection during the handshake (%1 of %n tried): check Settings, BitTorrent, Encryption (Prefer encryption works with everybody, Require encryption does not).",
                                   t.connectAttempts).num(hs);
                return v;
            }
            if (rf * 2 >= failed) {
                v.level = DiagLevel::Limited;
                v.sentence = /*: %n: peer addresses that refused the connection; %1: the peer addresses tried ("12 addresses"). A download's diagnosis (Transfers, the tool tip of the download; Connection Test, the download's Diagnosis) */ MX_TN("%1 tried, %n refused the connection: most peers in the lists are gone, still looking for live ones.",
                                   "%1 tried, %n refused the connection: most peers in the lists are gone, still looking for live ones.", rf)
                                 .arg(mx::typedNoun(t.connectAttempts, MX_TR("address"), MX_TR("addresses")));
                return v;
            }
        }
        const int known = qMax(0, t.knownPeers);
        if (known == 0 && !young) {
            const bool dhtAsked = !t.dhtEnabled || t.dhtLookups > 0;
            const bool trackersAsked = trackers == 0 || trackersContacted > 0;
            if (f.indexSeeds > 0 && dhtAsked && trackersAsked && trackerPeers == 0 && t.dhtPeers == 0) {
                v.level = DiagLevel::Limited;
                v.sentence = MX_TT("%1 reports %2 but neither the trackers nor the DHT know this torrent: the index numbers are probably out of date.").ours(f.indexName.isEmpty() ? MX_TR("The index") : MX_TR("The index (%1)").arg(outsideText(f.indexName))).arg(mx::typedNoun(f.indexSeeds, MX_TR("seed")));
                return v;
            }
            if (dhtAsked && trackersAsked && trackersWorking + (t.dhtLookups > 0 ? 1 : 0) > 0) {
                v.level = DiagLevel::Limited;
                v.sentence = MX_TT("The trackers and the DHT answer, but nobody shares this torrent right now: still looking.");
                return v;
            }
            if (dhtDead) {
                v.level = DiagLevel::Broken;
                v.sentence = MX_TT("DHT is not answering (0 nodes): UDP seems blocked on this connection, and no tracker gave peers yet.");
                return v;
            }
            v.level = DiagLevel::Unknown;
            v.sentence = t.hasMetadata ? MX_TT("Looking for peers: no tracker or DHT answer yet.")
                                       : MX_TT("Looking for peers to get the torrent details from: no tracker or DHT answer yet.");
            return v;
        }
        if (known > 0 && t.connectAttempts == 0 && !young) {
            v.level = DiagLevel::Limited;
            v.sentence = MX_TN("%n peer known but no connection attempt yet: the connection limits may be too low (Settings, BitTorrent, Max connections).",
                                 "%n peers known but no connection attempt yet: the connection limits may be too low (Settings, BitTorrent, Max connections).", known);
            return v;
        }
        if (young) return v;
        v.level = DiagLevel::Unknown;
        v.sentence = MX_TT("%1, %2, none connected yet.")   // [plural-1] each count its own form
                         .arg(MX_TN("%n peer known", "%n peers known", known)).arg(/*: connection attempts to peers so far ("40 peers known, 12 tried, none connected yet."). A download's diagnosis (Transfers, the tool tip of the download; Connection Test, the download's Diagnosis) */ MX_TN("%n tried", "%n tried", t.connectAttempts));
        return v;
    }
    // connected, but slow
    if (t.interesting > 0 && t.chokingUs >= t.interesting && t.downBps < 10 * 1024) {
        v.level = DiagLevel::Limited;
        v.sentence = MX_TT("Connected to %1, but all of them keep us waiting (choked): they are busy uploading to others, it usually starts within a few minutes.").arg(mx::typedNoun(t.connectedNow, MX_TR("peer")));
        return v;
    }
    if (!t.hasMetadata && t.activeSec >= 60) {
        v.level = DiagLevel::Limited;
        v.sentence = MX_TT("Connected to %1, still waiting for one of them to send the torrent details (metadata).").arg(mx::typedNoun(t.connectedNow, MX_TR("peer")));
        return v;
    }
    if (c.downLimitKBs > 0 && t.downBps >= c.downLimitKBs * 1024 * 85 / 100) {
        v.level = DiagLevel::Limited;
        v.sentence = MX_TT("Your download limit of %1 KB/s is in force (Settings, Bandwidth).").num(c.downLimitKBs);
        return v;
    }
    const int known = qMax(t.knownPeers, t.connectedNow);
    if (t.connectedNow <= 3 && known >= 20 && t.connectAttempts >= 20 && !young) {
        v.level = DiagLevel::Limited;
        TypedText tail;
        if (t.slowPeers >= t.connectedNow) tail = t.connectedNow == 1 ? MX_TT(", and it is slow") : t.connectedNow == 2 ? MX_TT(", both slow") : MX_TT(", all slow");
        v.sentence = MX_TN("Only %1 of %n peer accepts connections%2. Being reachable from the internet (port forwarding) helps.",
                           "Only %1 of %n peers accept connections%2. Being reachable from the internet (port forwarding) helps.", known)
                         .num(t.connectedNow).ours(tail);
        return v;
    }
    if (t.seedsConnected == 0 && t.connectedNow > 0 && t.downBps < 10 * 1024 && !young && t.interesting == 0) {
        v.level = DiagLevel::Limited;
        v.sentence = MX_TT("Connected to %1, but none of them has the pieces we still need: waiting for a seed.").arg(mx::typedNoun(t.connectedNow, MX_TR("peer")));
        return v;
    }
    if (t.downBps > 0) {
        v.level = DiagLevel::Ok;
        if (t.downBps < 20 * 1024 && !young)
            v.sentence = MX_TT("Downloading slowly (%1 KB/s) from %2: the peers have little upload bandwidth.").num(kbs(t.downBps)).arg(mx::typedNoun(t.connectedNow, MX_TR("peer")));
    }
    return v;
}

Verdict rangeVerdict(const DownloadFacts &f, const DownloadContext &c)
{
    Verdict v;
    if (f.finished || f.paused) return v;
    if (slotLimited(f, c, &v)) return v;
    if (f.rateBps >= 20 * 1024) {
        v.level = DiagLevel::Ok;
        return v;
    }
    if (f.sourcesTransferring > 0) {
        v.level = DiagLevel::Ok;
        return v;
    }
    if (f.sourcesKnown == 0) {
        if (f.activeSec < 60) return v;
        v.level = DiagLevel::Unknown;
        v.sentence = MX_TT("No sources found yet, the networks are asked again every few minutes.");
        return v;
    }
    if (f.sourcesQueued > 0 && f.sourcesQueued * 2 >= f.sourcesKnown - f.sourcesBanned) {
        v.level = DiagLevel::Limited;
        v.sentence = /*: %n: eD2k sources that have us in their upload queue; %1: all sources known ("12 sources"); %2: " (best place 3)" or nothing. A download's diagnosis (Transfers, the tool tip of the download; Connection Test, the download's Diagnosis) */ MX_TN("%n of %1 have us in their upload queue%2: normal for eD2k, the transfer starts when a slot frees.", "%n of %1 have us in their upload queue%2: normal for eD2k, the transfer starts when a slot frees.", f.sourcesQueued).arg(mx::typedNoun(f.sourcesKnown, MX_TR("source"))).user(f.bestQueueRank > 0 ? MX_TR(" (best place %1)").arg(QString::number(f.bestQueueRank)) : QString());
        return v;
    }
    int timedOut = 0, refused = 0;
    for (auto it = f.failReasons.constBegin(); it != f.failReasons.constEnd(); ++it) {
        const QString b = failureBucket(it.key());
        if (b == QLatin1String("timed out")) timedOut += it.value();
        else if (b == QLatin1String("refused")) refused += it.value();
    }
    const int failed = qMax(f.sourcesFailed, timedOut + refused);
    if (failed > 0 && failed * 2 >= f.sourcesKnown) {
        v.level = DiagLevel::Limited;
        // [lang-1] review 2: whole texts
        const TypedText why = c.weFirewalledEd2k
                                ? (timedOut >= refused ? MX_TT("they did not answer, and many may be firewalled like you (two LowID users cannot connect to each other)")
                                                       : MX_TT("they refused the connection, and many may be firewalled like you (two LowID users cannot connect to each other)"))
                                : (timedOut >= refused ? MX_TT("they did not answer") : MX_TT("they refused the connection"));
        v.sentence = /*: %n: download sources that could not be reached; %1: all sources known ("12 sources"); %2: why ("they did not answer"). A download's diagnosis (Transfers, the tool tip of the download; Connection Test, the download's Diagnosis) */ MX_TN("%n of %1 could not be reached: %2.", "%n of %1 could not be reached: %2.", failed).arg(mx::typedNoun(f.sourcesKnown, MX_TR("source"))).ours(why);
        return v;
    }
    if (f.activeSec >= 60) {
        v.level = DiagLevel::Unknown;
        v.sentence = MX_TN("%n source known, connecting to it.", "%n sources known, connecting to them.", f.sourcesKnown);
    }
    return v;
}

Verdict downloadVerdict(const DownloadFacts &f, const TorrentDiag &t, const DownloadContext &c)
{
    if (t.valid && (f.isTorrent || !f.torrentId.isEmpty())) {
        TorrentDiag td = t;
        td.activeSec = qMax(t.activeSec, f.activeSec);   // libtorrent updates active_duration only now and then
        Verdict v = torrentVerdict(f, td, c);
        // other networks still deliver: a torrent without peers is no problem then
        if (v.level == DiagLevel::Broken && f.sourcesTransferring > 0) v.level = DiagLevel::Limited;
        return v;
    }
    if (f.fetchingTorrentFile && !f.finished && !f.paused) {
        Verdict v;
        if (f.activeSec >= 60) {
            v.level = DiagLevel::Limited;
            v.sentence = MX_TT("Still fetching the torrent file from %1: the site may be slow or blocked.").user(f.indexName.isEmpty() ? MX_TR("the index") : f.indexName);
        }
        return v;
    }
    return rangeVerdict(f, c);
}

Verdict reportSummary(const QList<DiagGroup> &groups)
{
    Verdict v;
    const DiagGroup *general = nullptr;
    QStringList broken, limitedReach, limitedOther;
    QStringList netsOk;
    bool anyNet = false, anyReachKnown = false, cgnat = false, dhtDead = false, dnsBad = false;
    for (const DiagGroup &g : groups) {
        if (g.id == QLatin1String("general")) general = &g;
        if (!g.downloadId.isEmpty()) continue;
        for (const DiagItem &it : g.items) {
            if (it.id == QLatin1String("general.nat") && it.result.contains(QLatin1String("carrier-grade"), Qt::CaseInsensitive)) cgnat = true;
            if ((it.id.endsWith(QLatin1String(".dht")) || it.id.endsWith(QLatin1String(".udp"))) && it.level == DiagLevel::Broken && g.net == Net::BitTorrent) dhtDead = true;
            if (it.id.endsWith(QLatin1String(".dns")) && it.level == DiagLevel::Broken) dnsBad = true;
        }
        if (g.net == Net::Unknown) continue;
        if (g.level == DiagLevel::Off) continue;
        anyNet = true;
        if (g.level == DiagLevel::Broken) broken << g.title;
        if (g.level == DiagLevel::Ok) netsOk << g.title;
        bool notReachable = false;
        for (const DiagItem &it : g.items) {
            if (it.id.endsWith(QLatin1String(".reach.tcp")) && it.level != DiagLevel::Unknown) anyReachKnown = true;
            if ((it.id.endsWith(QLatin1String(".reach.tcp")) || it.id.endsWith(QLatin1String(".reach.udp"))) && it.result == QLatin1String("No"))
                notReachable = true;
        }
        if (notReachable) limitedReach << g.title;
        else if (g.level == DiagLevel::Limited) limitedOther << g.title;
    }
    if (!anyNet) {
        v.level = DiagLevel::Off;
        v.sentence = MX_TT("No network is enabled: press Connect on the Networks page.");
        return v;
    }
    if (dhtDead) {
        v.level = DiagLevel::Broken;
        v.sentence = MX_TT("BitTorrent cannot reach the DHT: UDP seems blocked, torrents from magnet links will not find peers.");
        return v;
    }
    if (dnsBad) {
        v.level = DiagLevel::Broken;
        v.sentence = MX_TT("Some server and tracker names do not resolve: your DNS may be blocking them.");
        return v;
    }
    if (!broken.isEmpty()) {
        v.level = DiagLevel::Broken;
        v.sentence = MX_TT("Problem with %1: see the red rows below.").arg(outsideList(broken));
        return v;
    }
    if (cgnat) {
        v.level = DiagLevel::Limited;
        v.sentence = MX_TT("Works, but your provider uses carrier-grade NAT: you cannot be reached from the internet (slower, fewer sources), port forwarding cannot fix it.");
        return v;
    }
    if (general && general->level == DiagLevel::Broken) {
        v.level = DiagLevel::Broken;
        v.sentence = general->result;
        return v;
    }
    // the reason for "not reachable" comes from the actual state, in this order
    bool noRouter = false, wrongRouter = false, blocked = false, mappingOff = false;
    if (general)
        for (const DiagItem &it : general->items) {
            if (it.id != QLatin1String("general.router")) continue;
            if (it.result == QLatin1String("Not found")) noRouter = true;
            else if (it.level == DiagLevel::Off) mappingOff = true;
            else if (it.level == DiagLevel::Limited) wrongRouter = true;
        }
    for (const DiagGroup &g : groups)
        for (const DiagItem &it : g.items)
            if (it.id.endsWith(QLatin1String(".blocked"))) blocked = true;
    if (!limitedReach.isEmpty()) {
        TypedText why;
        if (noRouter) why = MX_TT(": no router answered the port mapping requests, see General");
        else if (wrongRouter) why = MX_TT(": the UPnP router that answered is not your internet router, see General");
        else if (blocked) why = MX_TT(": the router forwards the ports, but something before it blocks them, see the yellow rows");
        else if (mappingOff) why = MX_TT(": automatic port mapping is off");
        v.level = DiagLevel::Limited;
        v.sentence = MX_TT("Works, but you cannot be reached from the internet on %1 (slower, fewer sources)%2.").arg(outsideList(limitedReach)).ours(why);
        return v;
    }
    if (!limitedOther.isEmpty() || (general && general->level == DiagLevel::Limited)) {
        QList<TypedText> where;
        if (general && general->level == DiagLevel::Limited) where << MX_TT("General");
        for (const QString &t : limitedOther) where << TypedText::outside(t);
        v.level = DiagLevel::Limited;
        v.sentence = MX_TT("Works, some checks need attention: %1 (yellow rows).").arg(typedList(where));
        return v;
    }
    if (!anyReachKnown) {
        v.level = DiagLevel::Unknown;
        v.sentence = MX_TT("Connected, reachability not known yet: press Test Now.");
        return v;
    }
    v.level = DiagLevel::Ok;
    v.sentence = MX_TT("Everything works.");
    return v;
}

NatVerdict natVerdict(const QString &routerWan, const QStringList &seenExternal)
{
    NatVerdict v;
    QSet<QString> seen;
    for (const QString &s : seenExternal)
        if (classifyAddress(s) == AddressKind::Public) seen.insert(s);
    if (routerWan == QLatin1String("0.0.0.0")) {
        v.level = DiagLevel::Limited;
        v.kind = MX_TT("router without internet address");
        v.text = MX_TT("The router that answered reports no internet address (0.0.0.0): it is not the device connected to the internet, so its port mappings do not help. Forward the ports on the router that is.");
        return v;
    }
    const AddressKind wk = classifyAddress(routerWan);
    if (wk == AddressKind::CarrierNat) {
        v.level = DiagLevel::Limited;
        v.kind = MX_TT("carrier-grade NAT");
        v.text = MX_TT("Your router's internet address %1 is a carrier-grade NAT address (100.64.0.0/10): your provider shares one public address among many customers. Port forwarding cannot work there; downloads still work. Ask your provider for a public IPv4 address if you want to be reachable.")
                     .user(routerWan);
        return v;
    }
    if (wk == AddressKind::Private) {
        v.level = DiagLevel::Limited;
        v.kind = MX_TT("double NAT");
        v.text = MX_TT("Your router's internet address %1 is a private address: there is a second router (or your provider's NAT) in front of it. Forward the ports on both, or put the first one in bridge mode; otherwise you cannot be reached from the internet.")
                     .user(routerWan);
        return v;
    }
    if (wk == AddressKind::Public) {
        if (!seen.isEmpty() && !seen.contains(routerWan)) {
            v.level = DiagLevel::Limited;
            v.kind = MX_TT("address mismatch");
            v.text = MX_TT("Other networks see you as %1, but your router says its address is %2: the traffic leaves through another router, a VPN or carrier-grade NAT. Port mappings on this router then do not help.")
                         .user(QStringList(seen.values()).join(QStringLiteral(", "))).user(routerWan);
            return v;
        }
        v.level = DiagLevel::Ok;
        v.text = MX_TT("Your router has the public address %1, port forwarding can work.").user(routerWan);
        return v;
    }
    if (seen.size() > 1) {
        v.level = DiagLevel::Limited;
        v.kind = MX_TT("address mismatch");
        v.text = MX_TT("The networks see you under different addresses (%1): several connections or a VPN are in use.")
                     .user(QStringList(seen.values()).join(QStringLiteral(", ")));
        return v;
    }
    v.text = MX_TT("No router answered, so its internet address is unknown.");
    return v;
}

ShownText discoveryFailureText(const DiscoveryFacts &f)
{
    QList<TypedText> tried;   // [lang-1] review 3: typed
    if (f.upnpOn) {
        const QStringList ad = f.adapters;
        tried << (f.searchSkipped ? MX_TT("did not search itself (test switch MX_UPNP_FORCE_WINDOWS)")
                  : ad.isEmpty() ? MX_TT("searched for a UPnP router, but no adapter had an IPv4 address")
                               : /*: Connection Test, why no router was found: what was tried. %n: the network adapters searched on; %1: their names ("eth0, wlan0") */ MX_TN("searched for a UPnP router on %n adapter (%1)", "searched for a UPnP router on %n adapters (%1)", ad.size()).user(ad.join(QStringLiteral(", "))));
        if (f.unicastTried && !f.gateway.isEmpty()) tried << MX_TT("asked the gateway %1 directly").user(f.gateway);
        if (f.cacheTried) tried << MX_TT("tried the router address remembered from before");
        if (f.notifyListening) tried << MX_TT("listened for router announcements");
        if (f.winTried) tried << MX_TT("asked Windows (%1)").arg(f.winResult);
    }
    if (f.natPmpOn) tried << (f.natPmpResult.isEmpty() ? MX_TT("asked NAT-PMP (%1)").arg(MX_TT("no answer")) : MX_TT("asked NAT-PMP (%1)").maybe(f.natPmpResult));
    int otherAnswers = 0;
    for (int a : f.answers) otherAnswers += a;
    const TypedText gw = f.gateway.isEmpty() ? MX_TT("your router") : MX_TT("your router (%1)").user(f.gateway);
    TypedText reason;
    if (f.firewallChecked && f.firewallOn && f.firewallAllowRules == 0 && f.firewallProfiles.contains(QLatin1String("Public")))
        reason = MX_TT("Windows treats this network as Public and OctoMX has no firewall rule, so the routers' answers are blocked: set the network to Private in Windows Settings, Network & internet, or allow OctoMX through the firewall.");
    else if (f.firewallChecked && f.firewallOn && f.firewallAllowRules == 0)
        reason = MX_TT("Windows Firewall has no rule for OctoMX, so the routers' answers may be blocked: allow OctoMX in Windows Security, Firewall & network protection, Allow an app through firewall.");
    else if (otherAnswers > 0)
        reason = MX_TT("Other devices answered, so the search itself works on this network, but no router offers port mapping: UPnP is probably switched off in %1.").arg(gw);
    else if (f.winTried && f.winFoundNone)
        reason = MX_TT("Windows itself found no UPnP router either, so this is not an OctoMX problem: UPnP is probably switched off in %1, or the Wi-Fi access point does not pass these messages to the router.").arg(gw);
    else if (f.defaultIsVirtual)
        reason = MX_TT("Your internet route goes through the virtual or VPN adapter %1: the router behind it cannot be asked.").user(f.defaultAdapter);
    else
        reason = MX_TT("No device answered on any adapter: UPnP may be switched off in %1, the network (for example a Wi-Fi access point) does not pass these messages, or a firewall on this computer hides the router's answer.").arg(gw);
    return MX_TT("OctoMX %1. No router answered. Likely reason: %2 What to do: enable UPnP in %3, or forward the ports by hand (see each network below).")
        .arg(typedList(tried)).arg(reason).arg(gw);
}

bool looksVirtualAdapter(const QString &name, const QString &humanName, QString *why)
{
    const QString n = (name + QLatin1Char(' ') + humanName).toLower();
    static const char *const vpn[] = {"wg", "wireguard", "tun", "tap", "vpn", "openvpn", "nordlynx", "tailscale", "zerotier",
                                      "ppp", "proton", "mullvad", "expressvpn", "surfshark", "fortinet", "anyconnect",
                                      "cisco", "globalprotect", "pangp", "utun", "ipsec", "hamachi", "radmin", "wintun",
                                      "nordvpn", "windscribe", "softether", "sstp", "l2tp", "pptp"};
    static const char *const virt[] = {"docker", "veth", "virbr", "vmnet", "vmware", "virtualbox", "vbox", "hyper-v",
                                       "vethernet", "br-", "lxc", "lxd", "podman", "cni", "flannel", "wsl", "loopback",
                                       "virtual adapter", "virtual ethernet", "npcap", "kvm", "parallels", "wi-fi direct"};
    const QStringList words = n.split(QRegularExpression(QStringLiteral("[^a-z0-9-]+")), Qt::SkipEmptyParts);
    for (const char *k : vpn) {
        const QString key = QLatin1String(k);
        for (const QString &w : words) {
            bool digitsAfter = w.startsWith(key) && w.size() > key.size();
            for (qsizetype k = key.size(); digitsAfter && k < w.size(); ++k) digitsAfter = w.at(k).isDigit();
            if (w == key || digitsAfter || w.startsWith(key + QLatin1Char('-')) || (key.size() >= 5 && w.contains(key))) {
                if (why) *why = QStringLiteral("VPN");
                return true;
            }
        }
    }
    for (const char *k : virt) {
        if (n.contains(QLatin1String(k))) {
            if (why) *why = MX_TR("virtual");
            return true;
        }
    }
    return false;
}

} // namespace mx::diag
