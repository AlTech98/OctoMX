// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of ed3k (docs/designs/network-maps/ed3k.md): what kind, state, extra and figures mean. Shared by the
// plugin (src/net/ed3k/ed3k_map.cpp), the demo core and the view.
//
// A node is a peer with an open connection, a contact of the routing table, or both. Its id is the node ID in hex, as in
// NetworkPlugin::servers(). MapNode::via is the relay that introduced both sides (they talk directly all the same).
#pragma once

#include <QtCore/QLatin1StringView>

namespace mx::ed3kmap {

// MapNode::kind: the first of its roles in this order. Other: connected, and none of them
enum Kind { Relay = 0, IndexNode, User, Leaf, Router, Other };
// extra Roles: all of them
enum Role {
    RoleRelay = 0x01,            // holds a place for this computer, so that others can reach it
    RoleIndex = 0x02,            // keeps the records of every file
    RoleUser = 0x04,             // a file transfer, running or waiting
    RoleLeaf = 0x08,             // this computer holds a place for it
    RoleRouter = 0x10,           // takes part in the lookups of others
};
// MapNode::state: how it is in the routing table. MapNode::place is set for these only (the distance from the own routing
// ID), MapNode::heard is the time of the last check
enum State { NotInTable = 0, Checked, CheckDue, CheckFailed };

// MapNode::extra
inline constexpr QLatin1StringView Open{"open"};              // bool: a connection is open; since, answerMs, inbound go with it
inline constexpr QLatin1StringView Roles{"roles"};            // int
// file names (own downloads and shares), at most kMaxFiles of a kind; an empty one: not known
inline constexpr QLatin1StringView Downloads{"downloads"};    // QStringList: this computer takes them from it now
inline constexpr QLatin1StringView WaitsFor{"waitsFor"};      // QStringList: this computer waits for them there
inline constexpr QLatin1StringView Upload{"upload"};          // QString: it takes this file from here now
inline constexpr QLatin1StringView UploadWaits{"uploadWaits"};   // QString: it waits here for this file
inline constexpr int kMaxFiles = 5;

// NetworkMap::figures
enum Reach {
    ReachUnknown = 0,            // too few nodes have said what they see of this computer
    ReachOpen,
    ReachNotConfirmed,           // no test has shown it either way yet
    ReachClosed,
};
inline constexpr QLatin1StringView ReachNow{"reach"};         // int
inline constexpr QLatin1StringView Reachable{"reachable"};    // bool: open or through relays; false: no source record goes out
inline constexpr QLatin1StringView OwnId{"id"};               // QString, hex
inline constexpr QLatin1StringView OwnAddress{"address"};     // QString, as others see it; empty: not known
inline constexpr QLatin1StringView CanStore{"canStore"};      // bool: enough nodes are known to publish
inline constexpr QLatin1StringView FilesRead{"filesRead"};
inline constexpr QLatin1StringView FilesWaiting{"filesWaiting"};
inline constexpr QLatin1StringView PlacesDone{"placesDone"};  // where a file can be had: this computer's source records
inline constexpr QLatin1StringView PlacesWaiting{"placesWaiting"};
inline constexpr QLatin1StringView PlacesFailed{"placesFailed"};
inline constexpr QLatin1StringView WordsDone{"wordsDone"};    // the words of the names, one for every 256 files with it
inline constexpr QLatin1StringView WordsWaiting{"wordsWaiting"};
inline constexpr QLatin1StringView WordsFailed{"wordsFailed"};
inline constexpr QLatin1StringView WordsFull{"wordsFull"};    // no node had room
// only while this computer works for others (a router that is reachable, or an index node)
inline constexpr QLatin1StringView Serves{"serves"};          // bool
inline constexpr QLatin1StringView Records{"records"};
inline constexpr QLatin1StringView Relayed{"relayed"};
inline constexpr QLatin1StringView RelaySlots{"relaySlots"};
inline constexpr QLatin1StringView Answers{"answers"};        // in the last minute

} // namespace mx::ed3kmap
