// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [iss-47] the seeding limit of finished torrents (Settings, Torrent Seeding), as the torrent backend and the
// engine both need to know it.
//
// A finished torrent that the limit (bt/seedRatioLimit, bt/seedTimeLimitMin) stopped says so in
// TorrentSnapshot::notSeeding with exactly this text. The engine offers Resume for this stop and no other one: the
// backend then lets it seed again, the limit counted from that moment (TorrentBackend::setSeedingPaused(id, false)).
// The other reasons ("no longer shared", seeding of finished torrents off) are not lifted by a Resume.
#pragma once

#include "mx/ui_text.h"

namespace mx {
inline QString seedLimitReachedText() { return MX_TR("the seed limit was reached (Settings, Torrent Seeding)"); }
} // namespace mx
