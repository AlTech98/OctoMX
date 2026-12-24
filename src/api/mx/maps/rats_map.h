// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What the map of the Rats network holds (mx/network_map.h, docs/designs/network-maps/rats.md). Shared by the
// plugin (net/overlay/rats_map.cpp), the demo core and the view.
//
// A node is a linked rats-search peer: id = its peer id (ServerEntry::id), name = its program, size = the torrents it
// says it has, answerMs = the time from a search to its first result, the average of its last searches, place = the
// first 8 bytes of its id. A run is one search of the user, a step one peer it was sent to: results = the torrents this
// peer was the first to bring.
#pragma once

#include <QtCore/QString>

namespace mx::ratsmap {

enum Kind { Peer = 0 };

// of a node: what it did for the newest search; of a step: what it did for that search.
// A rats-search peer without results sends nothing, so slow, empty and broken look the same: there is no "failed"
enum State {
    NotAsked = 0,      // linked after the newest search, or no search yet
    Waiting = 1,       // asked, nothing came yet
    GaveResults = 2,   // at least one torrent nobody had brought before
    NothingNew = 3,    // only torrents another peer had brought already
    GaveNothing = 4,   // the search is over and nothing came
};

// extra of a node and of a step (absent = 0)
inline const QString kNew = QStringLiteral("new");             // node only: a step has it in results
inline const QString kRepeated = QStringLiteral("repeated");   // torrents another peer had brought before
inline const QString kOverLimit = QStringLiteral("overLimit"); // matching torrents left out: the search had its maximum
// extra of a node
inline const QString kFiles = QStringLiteral("files");         // files in its torrents, as it says; absent = not told
inline const QString kGotInfo = QStringLiteral("gotInfo");     // it told its program and numbers

// figures of the map
inline const QString kDhtNodes = QStringLiteral("dhtNodes");   // absent: the DHT does not run
inline const QString kMaxLinks = QStringLiteral("maxLinks");   // absent: no limit
inline const QString kReachable = QStringLiteral("reachable"); // others opened a link to us; absent = not known yet

} // namespace mx::ratsmap
