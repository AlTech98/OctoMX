// SPDX-License-Identifier: GPL-3.0-or-later
// [diag-1] Connection Test rules: pure functions that turn counters into a level and one plain
// sentence (per download, per network, for the report summary). No Qt objects, no I/O: unit tested
// in tests/core/tst_diag.cpp.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include "mx/diagnostics.h"
#include "mx/plugin.h"

namespace mx::diag {

struct Verdict {
    DiagLevel level = DiagLevel::Unknown;
    ShownText sentence;          // empty = nothing to say (healthy, paused, finished); [lang-1] review 3: typed
};

// What the download engine knows about one download (engine/download.cpp fills it).
struct DownloadFacts {
    QString id, name;
    TransferState state = TransferState::Queued;
    bool    active = false;      // has an engine slot (not Locally Queued)
    bool    paused = false, finished = false, error = false;
    bool    isTorrent = false;   // a libtorrent store is attached
    QString torrentId;
    bool    fetchingTorrentFile = false;   // a .torrent URL is being fetched
    int     indexSeeds = -1, indexPeers = -1;
    QString indexName;
    qint64  size = 0, done = 0;
    int     rateBps = 0;
    qint64  activeSec = 0;       // seconds since the download got its engine slot (this session)
    // non-BitTorrent sources (RangeSources)
    int     sourcesKnown = 0, sourcesOpen = 0, sourcesQueued = 0, sourcesTransferring = 0;
    int     sourcesBanned = 0, sourcesFailed = 0, bestQueueRank = 0;
    QHash<QString, int> failReasons;   // lastError text -> count
    QHash<int, int> knownByNet;        // int(Net) -> sources
};

// The environment the rules need.
struct DownloadContext {
    int  activeDownloads = 0;    // downloads holding an engine slot
    int  maxDownloads = 0;       // transfers/maxDownloads
    int  btActiveLimit = 0;      // bt/maxActiveDownloads
    int  downLimitKBs = 0;       // the download limit in force now (0 = unlimited)
    bool weFirewalledEd2k = false;   // eD2k LowID
    bool ed2kOrKadUp = false;
};

Verdict torrentVerdict(const DownloadFacts &f, const TorrentDiag &t, const DownloadContext &c);
Verdict rangeVerdict(const DownloadFacts &f, const DownloadContext &c);
// torrentVerdict when t.valid, else rangeVerdict
Verdict downloadVerdict(const DownloadFacts &f, const TorrentDiag &t, const DownloadContext &c);

// Failure reason buckets for libtorrent / socket errors ("timed out", "refused", "handshake",
// "banned", "other"), case-insensitive on the error message text.
QString failureBucket(const QString &errorText);

// [fw-ui] Whether others can get our shared files on one network, as the Connection Test knows it: the one place
// that decides what is said of a network whose port is closed (the report's summary and levels, the Networks pages).
struct ReachFacts {
    Net   net = Net::Unknown;
    Reach tcp = Reach::Unknown, udp = Reach::Unknown;   // merged: the network, the overlay probe, the port checker
    bool  hasTcp = false;      // it listens on TCP
    bool  kadBuddy = false;    // Kad: a buddy carries the callbacks
};
// The facts of a network's group of the report ("<net>.reach.tcp" / ".reach.udp" results, "kad.buddy").
ReachFacts reachFactsOf(const DiagGroup &g);
// Others cannot connect to us on this network although it shares files there (eD2k, Kad, Gnutella, BitTorrent, the
// OctoMX network, Soulseek; not the index networks, not ed3k, whose records say themselves whether they are offered).
bool closedToOthers(const ReachFacts &f);
// What still works for others on that network, a few words for a list ("Kad not at all (no buddy yet)")
TypedText reachClause(const ReachFacts &f);
// The words added to the network's row on the Networks page ("firewalled"); empty where the row says it already
// (eD2k's LowID, Kad's "firewalled")
TypedText reachRowWords(const ReachFacts &f);
// The row's tool tip: what it means for uploads, and what to do
TypedText reachTip(const ReachFacts &f);
// "Others can hardly get your shared files: <clause>, <clause>." (empty when no network is closed)
TypedText filesHardToGet(const QList<ReachFacts> &nets);

// Report summary from the groups (General first, then networks, then downloads). [fw-ui] sharedFiles: the shared
// files (-1 = not known): with files to share and a network closed to others, a second sentence says what others
// can still get, and the advice.
Verdict reportSummary(const QList<DiagGroup> &groups, int sharedFiles = -1);
// [fw-ui] The rows that are good news only while others can reach us become a limit (yellow) when they cannot: Kad
// "Buddy: No", Kad "Published" once publishing had its time (runningSec), the eD2k server's offer with a LowID; and
// they say why where the network gave no explanation.
void markReachLimits(QList<DiagItem> &items, const ReachFacts &f, qint64 runningSec);
// The router's WAN address (and the addresses other networks see): "", "double NAT" or
// "carrier-grade NAT" with a level and an explanation.
struct NatVerdict {
    DiagLevel level = DiagLevel::Unknown;
    ShownText kind;              // "", "double NAT", "carrier-grade NAT", "address mismatch"
    ShownText text;              // [lang-1] review 3: typed (mx/typed_text.h)
};
NatVerdict natVerdict(const QString &routerWan, const QStringList &seenExternal);

// What the router discovery tried when nothing answered, and the evidence around it.
struct DiscoveryFacts {
    QStringList adapters;            // "WiFi 192.168.1.20" per adapter searched
    QList<int>  answers;             // SSDP answers per adapter (any device)
    QString gateway;
    bool    unicastTried = false;
    bool    searchSkipped = false;
    bool    cacheTried = false;
    bool    notifyListening = false;
    bool    upnpOn = true, natPmpOn = true;
    QString natPmpResult;            // "no answer from 192.168.1.1"
    bool    winTried = false;
    bool    winFoundNone = false;    // the Windows UPnP service says it knows no router
    ShownText winResult;
    QString defaultAdapter;          // the adapter of the internet route
    bool    defaultIsVirtual = false;
    bool    firewallChecked = false, firewallOn = false;
    QString firewallProfiles;        // "Public", "Private, Domain"
    int     firewallAllowRules = 0;
};
// Plain words: what was tried, the likely reason (only from evidence) and what to do.
ShownText discoveryFailureText(const DiscoveryFacts &f);

// Looks like a VPN / virtual adapter (by name and description).
bool looksVirtualAdapter(const QString &name, const QString &humanName, QString *why = nullptr);

} // namespace mx::diag
