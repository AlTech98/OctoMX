// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [iss-47] round 3, R2.6 step 1: what the BitTorrent DHT of this session did since it started, for the
// Connection Test and the local API. A plugin that runs a DHT implements DhtCountsSource beside NetworkPlugin; the core
// finds it with dynamic_cast. Every count is -1 while the session has not told it yet.
#pragma once

#include <QtCore/QtGlobal>

namespace mx {

struct DhtCounts {
    qint64 messagesIn = -1;         // every DHT message that arrived: answers to our queries and queries of others
    qint64 queriesDropped = -1;     // queries of other nodes left without an answer (libtorrent's send budget was spent)
    qint64 bytesIn = -1, bytesOut = -1;
    int    sendBudgetBps = -1;      // the DHT's send budget now (libtorrent's dht_upload_rate_limit)
    int    librarySeeds = -1;       // shared files seeded as torrents that take turns on the DHT
    int    libraryGapMs = -1;       // the time between two of their announces
};

class DhtCountsSource {
public:
    virtual ~DhtCountsSource() = default;
    virtual DhtCounts dhtCounts() const = 0;   // the main thread
};

} // namespace mx
