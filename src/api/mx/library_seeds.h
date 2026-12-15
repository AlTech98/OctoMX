// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [iss-47] round 3, R2.6 step 2: the shared files that are seeded as torrents right now, for a network that
// tells others where else a file it offers can be had (the OctoMX network names the torrent in its answers). A plugin
// implements this beside NetworkPlugin; the core finds it with dynamic_cast and calls it whenever the set changes.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QHash>
#include <QtCore/QString>

namespace mx {

class LibrarySeedsSink {
public:
    virtual ~LibrarySeedsSink() = default;
    // path of the shared file (as the library spells it) -> the 20-byte info-hash of its torrent. Only torrents that
    // run: library seeding on, not paused, the file shared and its folder there. Empty: none
    virtual void setLibrarySeeds(const QHash<QString, QByteArray> &seeds) = 0;
};

} // namespace mx
