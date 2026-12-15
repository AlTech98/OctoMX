// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [iss-47] B6 the shared files whose folder is offline: not there at the library's last look (a disk that is
// not connected). They are left out of setSharedFiles() like unshared files, but they come back as they were: a network
// that keeps something of its own for a shared file (BitTorrent: the torrent of a shared file it seeds) keeps it while
// the file is offline, offers nothing of it, and offers it again when the file is back in the list.
// A plugin implements this beside NetworkPlugin; the core finds it with dynamic_cast and calls it before the
// setSharedFiles() that leaves the files out.
#pragma once

#include <QtCore/QStringList>

namespace mx {

class OfflineFilesSink {
public:
    virtual ~OfflineFilesSink() = default;
    // every offline file now, as the library spells its path (an empty list: none)
    virtual void setOfflineFiles(const QStringList &paths) = 0;
};

} // namespace mx
