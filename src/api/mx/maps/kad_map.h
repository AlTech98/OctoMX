// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What Kad's map means by kind, state, extra and figures (docs/designs/network-maps/kad.md). Shared by the
// plugin (src/net/ed2k/kad/kad_map.cpp), the demo core and the view (src/ui/pages/maps/view_kad.cpp).
//
// MapNode: one contact of the routing table, the closest first. id = address = "ip:port" as in servers(), place = the
// first 8 bytes of its distance from our own ID, since = when it came into the table (of this start of OctoMX), heard =
// when it last said hello itself (0: never). The bootstrap nodes are in servers() only.
// MapRun: one lookup. results = -1: this kind has none, or they are not known. steps is empty for a lookup nobody
// recorded (it started before the map was opened). A node of our own table is a step once it is asked.
// MapStep: node and from as MapNode::id, place = the first 8 bytes of its distance from the lookup's target.
#pragma once

#include "mx/network_map.h"

namespace mx::kadmap {

// MapNode::state: the age class of the routing table (Contact::type). A contact that is being checked is one class
// lower until it answers, so a node that never answered goes from NotChecked to NoAnswer.
enum ContactState { Over2Hours, Over1Hour, Under1Hour, NotChecked, NoAnswer, ContactStates };

// MapRun::kind
enum RunKind {
    LookAround,        // a random ID, to fill a zone of the table
    LookAroundSelf,    // our own ID
    FindSources,
    Search,            // a word of the user's search
    PublishFile,
    PublishWord,
    FindBuddy,
    FindSource,
    FirewallTest,      // looks for nodes that can test our UDP port
    RunKinds
};

// MapStep::state
enum StepState { HeardOf, Asked, Answered, GaveResults, Silent, StepStates };
inline constexpr int kSilentMs = 10000;       // asked this long ago without an answer: Silent (Kad has no message for it)

// MapNode::extra
inline const QString kId = QStringLiteral("id");               // 32 hex digits
inline const QString kTcpPort = QStringLiteral("tcp");
inline const QString kVerified = QStringLiteral("verified");   // its address was proven
// MapNode::extra and MapStep::extra
inline const QString kVersion = QStringLiteral("version");     // of the Kad protocol
// MapStep::extra
inline const QString kReached = QStringLiteral("reached");     // ms: the search or store request itself went to it

// NetworkMap::figures
inline const QString kUsers = QStringLiteral("users");         // an estimate; 0 = none yet
inline const QString kStored = QStringLiteral("stored");       // entries kept here for others
inline const QString kLookups = QStringLiteral("lookups");     // running now, also those over the limit of runs
inline const QString kReachBits = QStringLiteral("reachBits"); // bits a node must share with a target to be asked for results
inline const QString kZones = QStringLiteral("zones");         // see Zone; complete also when nodes were left out

// a leaf of the routing table: all contacts whose distance from us starts with the first `level` bits of `prefix`.
// Together the zones cover every distance once, so place tells the zone of a contact.
struct Zone {
    int level = 0;
    quint32 prefix = 0;
    int contacts[ContactStates] = {};
    qint64 nextLookup = 0;                     // ms: not before; 0 = this zone gets none
    int count() const
    {
        int n = 0;
        for (const int c : contacts) n += c;
        return n;
    }
};

inline QVariant zonesToVariant(const QList<Zone> &zones)       // the closest first
{
    QVariantList l;
    l.reserve(zones.size() * (3 + ContactStates));
    for (const Zone &z : zones) {
        l << z.level << z.prefix << z.nextLookup;
        for (const int c : z.contacts) l << c;
    }
    return l;
}
inline QList<Zone> zonesFromVariant(const QVariant &v)
{
    const QVariantList l = v.toList();
    QList<Zone> out;
    for (qsizetype i = 0; i + 3 + ContactStates <= l.size(); i += 3 + ContactStates) {
        Zone z;
        z.level = l.at(i).toInt();
        z.prefix = l.at(i + 1).toUInt();
        z.nextLookup = l.at(i + 2).toLongLong();
        for (int k = 0; k < ContactStates; ++k) z.contacts[k] = l.at(i + 3 + k).toInt();
        out << z;
    }
    return out;
}

} // namespace mx::kadmap
