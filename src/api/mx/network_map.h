// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What a network's map on the Networks page is made of (docs/designs/network-maps/shared-design.md).
//
// One set of types for all networks. What `kind`, `state` and `extra` mean differs: each network has a header of its
// own with an enum and the key names (src/api/mx/maps/<network>_map.h), shared by its plugin, the demo core and its view.
//
// Rules: read from memory only (no packet, no lookup, no file). Times are points in time (ms since 1970, 0 = not
// known), never ages: an age changes every second and would make every map a changed one. Words of others are plain
// text of at most kMapTextMax characters (mapText()). What others search for is counted, never stored.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QList>
#include <QtCore/QMap>
#include <QtCore/QString>
#include <QtCore/QVariant>

#include "mx/types.h"

namespace mx {

inline constexpr int kMapMaxNodes = 2000;      // of one map; what is left out is counted in nodesLeftOut
inline constexpr int kMapMaxSteps = 500;       // of one run
inline constexpr int kMapUserRuns = 5;         // searches of the user a network keeps
inline constexpr int kMapOwnRuns = 20;         // runs the program made by itself, kept while the map is watched
inline constexpr int kMapTextMax = 200;

// a text from outside as a map may hold it: control characters removed, at most kMapTextMax characters
QString mapText(const QString &outside);

struct MapNode {                 // one dot of the picture and one row of the list
    QString id;                  // unique in this map while the node is there; ServerEntry::id where there is one
    int     kind = 0;            // what it is: per network
    int     state = 0;           // how it is: per network
    QString name;                // from outside: through mapText()
    QString address;             // empty: not known
    QString via;                 // the id of the node it is known or reached through
    QString transport;           // "tcp", "udp", "relay", "tls"
    bool    inbound = false;
    qint64  since = 0, heard = 0;
    int     answerMs = -1;       // measured by traffic there is anyway; -1 = not measured
    qint64  size = -1;           // what the size of the dot says (files, torrents, users): a claim of the other side
    QByteArray place;            // the first 8 bytes of its ID or distance, for pictures ordered by ID
    QVariantMap extra;
};
struct MapStep {                 // one node a run asked or heard of
    QString node, from;          // from: who named it; empty = our own table
    int     state = 0;
    qint64  heardOf = 0, asked = 0, answered = 0;
    int     results = 0;
    QByteArray place;
    QVariantMap extra;
};
struct MapRun {                  // one search or lookup
    QString id;
    int     kind = 0;
    QString subject;             // the user's own search words or file name
    QByteArray target;
    qint64  started = 0, ended = 0;
    int     asked = 0, answered = 0, results = 0;
    QList<MapStep> steps;
    int     stepsLeftOut = 0;
};
struct NetworkMap {
    Net     net = Net::Unknown;  // Unknown: the map of I2P, which is no Net
    qint64  taken = 0;           // not compared
    QList<MapNode> nodes;
    QList<MapRun>  runs;         // the newest first
    QVariantMap    figures;      // single numbers of this network
    int     nodesLeftOut = 0;
};
struct MapCounter {
    QString name;
    qint64  value = 0;           // level: the height now; else the sum since the start (the history has the difference)
    bool    level = false;
};
struct MapHistory {
    qint64 from = 0;             // when the first value was taken
    int    stepMs = 10000;
    QMap<QString, QList<qint64>> values;   // by counter, the oldest first, all of one length; -1 = the network was off
};

bool operator==(const MapNode &a, const MapNode &b);
bool operator==(const MapStep &a, const MapStep &b);
bool operator==(const MapRun &a, const MapRun &b);
bool operator==(const NetworkMap &a, const NetworkMap &b);   // without `taken`
inline bool operator!=(const NetworkMap &a, const NetworkMap &b) { return !(a == b); }

} // namespace mx

Q_DECLARE_METATYPE(mx::NetworkMap)
