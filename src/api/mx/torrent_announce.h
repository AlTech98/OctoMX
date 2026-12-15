// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [iss-51] Force Reannounce of a torrent (Transfers): its trackers and the DHT are asked for peers now. A tracker
// whose minimum interval (what it asked for between two requests) is not over is asked when it is, as libtorrent does.
// The BitTorrent plugin implements this beside TorrentBackend; the engine finds it with dynamic_cast.
#pragma once

#include <QtCore/QString>

#include <functional>

namespace mx {

struct AnnounceResult {
    bool   found = false;        // the torrent is in the session
    bool   paused = false;       // paused (or queued): libtorrent asks nobody then
    bool   isPrivate = false;    // a private torrent: never the DHT
    int    trackersNow = 0;      // trackers asked now
    int    trackersLater = 0;    // trackers asked when their minimum interval is over
    qint64 laterMs = 0;          // the soonest of those, from now
    bool   dht = false;          // the DHT asked now
};

class TorrentAnnouncer {
public:
    virtual ~TorrentAnnouncer() = default;
    // false: not a torrent of this backend. `done` is called once, on the caller's thread
    virtual bool announceNow(const QString &id, std::function<void(const AnnounceResult &)> done) = 0;
};

} // namespace mx
