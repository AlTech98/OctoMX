// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The demo core's networks for the tabs of the Networks page: one file per network (demo_<network>.cpp).
#pragma once

#include <functional>
#include <optional>

#include "mx/network_map.h"
#include "mx/types.h"

namespace mx::mock {

struct DemoNetwork {
    // only for a network mock_data.cpp has no line for (Soulseek, ed3k, Rats): its line; it is on in the demo
    std::optional<NetworkStatus> status;
    QList<ServerEntry> servers;                       // more rows for the list, after those of mock_data.cpp
    std::function<NetworkMap(qint64 now)> map;        // empty: no map. The same answer for the same `now`
    std::function<MapHistory(qint64 now)> history;
};
DemoNetwork demoOctomx();
DemoNetwork demoBittorrent();
DemoNetwork demoEd2k();
DemoNetwork demoKad();
DemoNetwork demoGnutella();
DemoNetwork demoSoulseek();
DemoNetwork demoEd3k();
DemoNetwork demoRats();
DemoNetwork demoWeb();
DemoNetwork demoHttp();
DemoNetwork demoI2p();
DemoNetwork demoNetwork(Net n);                       // Unknown: I2P
QList<NetworkStatus> demoNetworks();                  // mock::networks() and the lines above, in the order of the core

} // namespace mx::mock
