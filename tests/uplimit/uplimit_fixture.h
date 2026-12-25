// SPDX-License-Identifier: GPL-3.0-or-later
// [limit-616] Uploads of several networks under the core's one upload limit: an uploader of each network (the real
// plugin, the core's CoreRateLimiter given to it) and downloaders of the test on 127.0.0.1 that speak to it the way
// other programs do. Each network in its own file (fx_*.cpp): their test helpers have names in common.
#pragma once

#include <QtCore/QString>
#include <QtNetwork/QHostAddress>

#include <memory>

#include "mx/plugin.h"
#include "mx/upload_slots.h"

namespace uplimit {

// a downloader that is exempt from the limit (a LAN peer) connects from this address; the test's limiter says so
inline QHostAddress exemptAddress() { return QHostAddress(QStringLiteral("127.0.0.2")); }

struct DownOpts {
    qint64 slowBps = 0;       // reads at most this many bytes a second (0: everything at once)
    bool exempt = false;      // from exemptAddress()
    int torrent = 0;          // BitTorrent: which of the uploader's torrents
    bool external = false;    // eD2k: a client outside the test (a real aMule), measured from its upload row
};

// one download from the uploader = one upload there
class Down {
public:
    virtual ~Down() = default;
    virtual qint64 got() = 0;   // file bytes received so far
};

// the uploader of one network and its downloaders (owned by it)
class Side {
public:
    virtual ~Side() = default;
    virtual const char *name() const = 0;
    virtual bool start(mx::RateLimiter *lim, const QString &dir, int nSlots) = 0;
    virtual Down *add(const DownOpts &o) = 0;   // nullptr: could not start it
    virtual mx::Settings *settings() = 0;       // the uploader's settings
    mx::UploadSlots *pool = nullptr;            // [limit-616] r2 the shared upload slots (set before start; eD2k, Gnutella)
};

std::unique_ptr<Side> makeEd2k();
std::unique_ptr<Side> makeGnutella();
std::unique_ptr<Side> makeSoulseek();
std::unique_ptr<Side> makeEd3k();
std::unique_ptr<Side> makeOverlay();
std::unique_ptr<Side> makeBt(int torrents);
int btUploadFlows(int withRequests, int unchoked);   // [limit-616] r2 mx::bt::Worker::uploadFlows

} // namespace uplimit
