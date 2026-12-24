// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What the map of the BitTorrent DHT is made of (docs/designs/network-maps/bittorrent.md): the meaning of `kind`
// and of the keys of `extra`, `figures` and the counters. Shared by the plugin, the demo core and the view.
//
// libtorrent runs one DHT node, with an ID and a routing table of its own, for each address it listens on: usually one for
// IPv4 and one for IPv6, more on a computer with several connections. Each is a "table" here.
#pragma once

#include <QtCore/QString>

namespace mx::btmap {

// MapNode::kind. A node: id = its address as ServerEntry::id writes it ("ip:port"), so a node the user added by its IP
// address is one row with it; place = the first 8 bytes of its ID xor the own ID of its table; since = when the map saw it
// first (libtorrent does not say how long it is known)
enum NodeKind { DhtNode = 0 };
// MapNode::extra
inline const QString kTable = QStringLiteral("table");         // QString: kKey of its table
inline const QString kNodeId = QStringLiteral("nodeId");       // QByteArray, 20 bytes

// MapRun::kind. A run is one lookup that is running now; it has no steps (libtorrent does not tell them). started = when
// the map saw it first; target = the ID or info hash looked for; subject = the torrent's name when it is one of ours
enum RunKind {
    Refresh = 0,      // looks for nodes near the own ID
    FindPeers = 1,    // looks for the peers of a torrent; when it ends, it announces us there (libtorrent does not tell them apart)
    OtherLookup = 2,
};

// NetworkMap::figures
inline const QString kTables = QStringLiteral("tables");       // QVariantList of QVariantMap, the IPv4 ones first:
inline const QString kKey = QStringLiteral("key");             //   QString: its listen address, "ip:port"
inline const QString kIpv6 = QStringLiteral("ipv6");           //   bool
inline const QString kOwnId = QStringLiteral("ownId");         //   QByteArray, 20 bytes
inline const QString kInUse = QStringLiteral("inUse");         //   QVariantList of int: nodes per bucket, bucket = bits shared
inline const QString kSpare = QStringLiteral("spare");         //   QVariantList of int: replacements per bucket
inline const QString kRunning = QStringLiteral("running");     //   int: its lookups, also those left out of `runs`
inline const QString kLookups = QStringLiteral("lookups");     // QVariantMap: MapRun::id -> QVariantMap with
inline const QString kWaiting = QStringLiteral("waiting");     //   int: asked, no answer yet
inline const QString kTimeouts = QStringLiteral("timeouts");   //   int: no answer in time
inline const QString kLeft = QStringLiteral("left");           //   int: nodes it knows and did not ask
                                                               //   (and kTable)
inline const QString kStored = QStringLiteral("stored");       // int: torrents of others this computer keeps peers of

// counters. There is no "find node" sent: libtorrent asks for nodes with "find peers" messages too
inline const QString kNodes = QStringLiteral("nodes");                 // level, all tables
inline const QString kStoredLevel = QStringLiteral("stored");          // level
inline const QString kFindNodeIn = QStringLiteral("findNodeIn");
inline const QString kFindPeersIn = QStringLiteral("findPeersIn");
inline const QString kAnnounceIn = QStringLiteral("announceIn");
inline const QString kPingIn = QStringLiteral("pingIn");
inline const QString kFindPeersOut = QStringLiteral("findPeersOut");
inline const QString kAnnounceOut = QStringLiteral("announceOut");
inline const QString kPingOut = QStringLiteral("pingOut");

// how many nodes a bucket holds: the first four (0 to 3 bits shared with the own ID) are larger
// (libtorrent's dht_extended_routing_table, which OctoMX leaves on)
inline int bucketRoom(int bucket)
{
    return bucket == 0 ? 128 : bucket == 1 ? 64 : bucket == 2 ? 32 : bucket == 3 ? 16 : 8;
}

} // namespace mx::btmap
