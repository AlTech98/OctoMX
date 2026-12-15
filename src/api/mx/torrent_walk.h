// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [load-604]: every torrent's last snapshot, read in place. TorrentBackend::snapshot() gives a copy, and the
// engine's two-second look at all torrents (the library seeds that run, the bytes sent) made 10,000 copies twice with
// a large library (about 45 ms on the window's thread). A backend that keeps its snapshots implements this beside
// TorrentBackend; the engine finds it with dynamic_cast and else asks snapshot() for each of torrents().
#pragma once

#include <functional>

namespace mx {

struct TorrentSnapshot;

class TorrentWalker {
public:
    virtual ~TorrentWalker() = default;
    // each torrent of torrents() once, on the caller's thread (the window's); the reference is valid in the call only
    virtual void forEachTorrent(const std::function<void(const TorrentSnapshot &)> &fn) const = 0;
};

} // namespace mx
