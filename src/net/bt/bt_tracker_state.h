// SPDX-License-Identifier: GPL-3.0-or-later
// [small-611] the state of one tracker as the user sees it, from libtorrent's ways to it (bt_trackers.cpp)
#pragma once

#include <libtorrent/announce_entry.hpp>
#include <libtorrent/info_hash.hpp>

#include "mx/trackers.h"

namespace mx {
namespace bt {

// One way to the tracker that works is enough. A way that libtorrent skipped (announce_skipped: the listen socket
// cannot reach the tracker, an IPv6 socket and a tracker without IPv6) says nothing about the tracker: it does not
// win over a way that was not asked yet or is being asked. The row says "failed" only when every way failed or was
// skipped, and then with the message of a real failure if there is one. Only the halves of the torrent's own info
// hashes count (a v1 torrent's v2 half is never asked); no hash at all: every half counts.
Tracker trackerOf(const lt::announce_entry &ae, const lt::info_hash_t &hashes);

} // namespace bt
} // namespace mx
