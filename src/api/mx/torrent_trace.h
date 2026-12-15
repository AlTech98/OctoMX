// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [iss-47] audit point 4: what proves that a torrent is announced and reached by others, kept per torrent and
// saved with it (BitTorrent: in the torrent's record), for a network plugin to hand out. Times are milliseconds since
// the epoch, 0 = never.
#pragma once

#include <QtCore/QString>

namespace mx {

struct TorrentTrace {
    qint64  dhtReplyMs = 0;        // the last answer to its DHT announce that named peers (libtorrent tells no other)
    int     dhtReplyPeers = 0;     // how many peers that answer named
    int     announcedPort = -1;    // the port it was announced with there: 0 = implied (the DHT takes the port the
                                   // packet came from), -1 = not known yet
    qint64  trackerOkMs = 0;       // the last answer of one of its trackers
    qint64  trackerErrorMs = 0;    // the last error of one of its trackers
    QString trackerError;          // its words (libtorrent's or the tracker's), without the tracker's address
    qint64  incoming = 0;          // peer connections from others, counted over every session
    qint64  outgoing = 0;          // peer connections made to others, counted over every session
    qint64  firstIncomingMs = 0;
    qint64  lastIncomingMs = 0;
    qint64  lastUploadMs = 0;      // the last time it sent file data to a peer
    // [iss-47] round 3: a shared file seeded as a torrent takes its turn on the DHT (Worker::libDhtTick): when it was
    // last announced there, and when its next turn comes as counted then (not saved: a new start counts anew)
    qint64  libAnnouncedMs = 0;
    qint64  libDueMs = 0;
};

} // namespace mx
