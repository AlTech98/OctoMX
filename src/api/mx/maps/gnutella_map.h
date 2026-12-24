// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of Gnutella (docs/designs/network-maps/gnutella.md): what kind, state and extra mean, shared by the
// plugin (src/net/gnutella/gnut_map.cpp), the demo core and the view.
//
// Nodes: the links to ultrapeers there are now, those being set up too. A link that closes is gone at once, so there is
// no state for it. Ultrapeers we only remember are a number (figKnown) and rows of NetworkPlugin::servers().
// Runs: the user's own last searches, one step per user who answered. MapStep::node is the user's servent ID (or the
// address, when an answer has none), MapStep::from the ultrapeer that brought the answer. What others search for is only
// counted (the counter "in.query").
#pragma once

#include <QtCore/QLatin1String>

namespace mx::gnutmap {

enum class Kind { Ultrapeer = 1 };                      // MapNode::kind
enum class Link { Connecting = 1, Greeting, Linked };   // MapNode::state; Greeting: the socket is open, the handshake runs
enum class Table { NotSent, Current, Old };             // extra xTable: our search table (QRP) at this ultrapeer
enum class Answer { Direct = 1, Firewalled, Busy };     // MapStep::state; busy comes first (extra xFirewalled says the rest)

// the hops of an answer are written by others: more than this counts as this
inline constexpr int kFarthest = 7;

// MapNode::extra. name = the program, transport = "tcp" or "tls", answerMs = our ping, since = linked since
inline constexpr QLatin1String xBytesIn{"bytesIn"}, xBytesOut{"bytesOut"};          // qint64, as sent on the wire
inline constexpr QLatin1String xMessagesIn{"messagesIn"}, xMessagesOut{"messagesOut"};
inline constexpr QLatin1String xDeflate{"deflate"};          // bool: compressed in at least one direction
inline constexpr QLatin1String xTable{"table"};              // int, Table
inline constexpr QLatin1String xNoQueries{"noQueries"};      // bool: it asked us to send it no searches (hops flow 0)
inline constexpr QLatin1String xPushProxy{"pushProxy"};      // bool: it passes requests on to us while we are firewalled
inline constexpr QLatin1String xFound{"found"};              // int: users of the newest search it brought

// MapStep::extra. results = files that match the search, answered = when the first answer came
inline constexpr QLatin1String xHops{"hops"};                // int, 0..kFarthest: how many passed the answer on; 0 = the ultrapeer's own
inline constexpr QLatin1String xProgram{"program"};          // QString
inline constexpr QLatin1String xAddress{"address"};          // QString: what the answer says; empty = none that can be reached
inline constexpr QLatin1String xFirewalled{"firewalled"};    // bool

// NetworkMap::figures
inline constexpr QLatin1String figSlots{"slots"}, figSlotsUsed{"slotsUsed"};        // int: the search table
inline constexpr QLatin1String figCells{"cells"};            // QByteArray of kCells: used slots of each part of the table
inline constexpr QLatin1String figFiles{"files"};            // int: files shared on Gnutella
inline constexpr QLatin1String figKnown{"known"};            // int: ultrapeers remembered, the linked ones too
inline constexpr QLatin1String figWanted{"wanted"};          // int: how many links the settings ask for
inline constexpr QLatin1String figFirewalled{"firewalled"};  // bool: we ourselves
inline constexpr int kCells = 1024;

// counters: "in." or "out." and one of these. Two directions of six kinds: the limit of 12 (NetworkPlugin::mapCounters)
enum Message { Query, QueryHit, Push, PingPong, SearchTable, Other, Messages };
inline constexpr QLatin1String kMessageNames[Messages] = {
    QLatin1String("query"), QLatin1String("hit"), QLatin1String("push"), QLatin1String("ping"), QLatin1String("table"), QLatin1String("other")};

} // namespace mx::gnutmap
