// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What the network map needs and the plugin did not keep: messages by kind, and who answered the user's last
// searches (docs/designs/network-maps/gnutella.md). In memory only. GnutellaPlugin::networkMap() is in gnut_map.cpp.
#pragma once

#include "mx/maps/gnutella_map.h"
#include "mx/network_map.h"

#include <QtCore/QHash>
#include <QtCore/QList>
#include <QtCore/QString>

namespace mx::gnut {

// Messages of all links by kind since the start: plain numbers, counted where a link counts its totals. Shared by the
// links, so the sums stay when one closes.
struct MessageCounts {
    qint64 in[mx::gnutmap::Messages] = {}, out[mx::gnutmap::Messages] = {};
    static mx::gnutmap::Message kindOf(quint8 type);   // of a MsgType
};

// The user's last searches (mx::kMapUserRuns of them) with one step per user who answered
class MapSearches {
public:
    static constexpr int kMaxUsers = 5000;   // of one search told apart: a flood of made-up IDs cannot grow it
    struct Answer {
        QString user;            // SourceDesc::userId()
        QString from;            // the ultrapeer that brought it
        int hops = 0;            // as the message says
        bool firewalled = false, busy = false;
        QString program, address;
    };
    void started(quint32 id, const QString &words, qint64 now);
    void asked(quint32 id, int ultrapeers);
    void ended(quint32 id, qint64 now);
    // the same user again (another file, another ultrapeer) is the same step, with the shorter way
    void answered(quint32 id, const Answer &a, qint64 now);
    void addResults(quint32 id, const QString &user, int files);
    void clear() { m_list.clear(); }
    QList<mx::MapRun> runs() const;          // the newest first

private:
    struct One {
        quint32 id = 0;
        mx::MapRun run;
        QHash<QString, int> at;              // user -> step; -1 = left out
    };
    One *find(quint32 id);
    QList<One> m_list;
};

} // namespace mx::gnut
