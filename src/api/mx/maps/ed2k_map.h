// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of eD2k (docs/designs/network-maps/ed2k.md): what kind, state and extra mean in its NetworkMap.
// Filled by src/net/ed2k/ed2k_map.cpp, drawn by src/ui/pages/maps/view_ed2k.cpp.
#pragma once

#include <QtCore/QLatin1String>

namespace mx::ed2kmap {

// MapNode::state. Every node is a server; `answerMs` is its answer to our UDP status request, `heard` when that came,
// `size` the files it says it has.
enum NodeState {
    NotAsked = 0,          // no status request was answered or given up in this session
    LoggedIn,              // the server we are logged in to (its answer time may still be unknown: -1)
    Connecting,
    Answers,               // answered a status request in this session
    NoAnswer,              // did not answer it (asked at least twice)
};
// MapNode::extra. Numbers are there only when known; users, files and limits are the server's own words.
inline constexpr QLatin1String kUsers{"users"}, kLowIdUsers{"lowIdUsers"}, kMaxUsers{"maxUsers"};
inline constexpr QLatin1String kSoftFiles{"softFiles"}, kHardFiles{"hardFiles"};   // the most files of one user
inline constexpr QLatin1String kVersion{"version"};
inline constexpr QLatin1String kFails{"fails"};            // logins that failed in a row
inline constexpr QLatin1String kCan{"can"};                // the bits below
inline constexpr QLatin1String kFake{"fake"};              // bool: looks like one of the known fake servers
inline constexpr QLatin1String kLowId{"lowId"};            // bool, only of the server we are logged in to
enum Can { Obfuscation = 1, LargeFiles = 2, Compression = 4 };   // Compression is only known of the server we are logged in to

// MapRun: one search of the user. MapStep::node is the server, `results` the rows it brought that no other had before it
// (their sum is the run's `results`).
enum StepState {
    StepNotAsked = 0,      // its turn has not come; when the run has ended: it was not asked
    StepAsked,             // no answer so far; over UDP a server that has nothing may not answer at all
    StepAnswered,
    StepNothing,           // it answered that it has nothing
};
inline constexpr QLatin1String kTcp{"tcp"};                // bool: the server we were logged in to; else asked over UDP
inline constexpr QLatin1String kSent{"sent"};              // rows it sent, those another server had sent before included
inline constexpr QLatin1String kMore{"more"};              // bool: it has more than we asked for

// NetworkMap::figures: the user's files on the server we are logged in to. All of them are missing while there is none.
inline constexpr QLatin1String kOffered{"offered"}, kWaiting{"waiting"};
inline constexpr QLatin1String kOverLimit{"overLimit"};    // more than the server takes of one user (kLimit)
inline constexpr QLatin1String kTooLarge{"tooLarge"};      // over 4 GB on a server that cannot, or over the limit of eD2k
inline constexpr QLatin1String kLimit{"limit"};
inline constexpr QLatin1String kPerPacket{"perPacket"}, kPacketEveryMs{"packetEveryMs"};
inline constexpr QLatin1String kNextPacket{"nextPacket"};  // ms since 1970, only while files are waiting

// counters: files offered now (a level), and sums: LowID users' callback requests, results of all searches.
// kCallbacks is a figure too: the sum of this session
inline constexpr QLatin1String kCallbacks{"callbacks"}, kResults{"results"};

} // namespace mx::ed2kmap
