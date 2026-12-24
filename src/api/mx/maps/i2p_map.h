// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of I2P (docs/designs/network-maps/i2p.md): what `kind`, `state`, `figures` and the counters mean.
// Shared by I2p (src/api/i2p_map.cpp), the demo core and the tab's view.
//
// The figures are numbers the router tells about itself. No other router is named anywhere: the router of OctoMX does
// not tell which ones it uses, and nothing here could carry it.
#pragma once

#include <QtCore/QLatin1String>
#include <QtCore/QString>

namespace mx::i2pmap {

// MapNode::kind. The address of a node is always one inside I2P ("....i2p")
enum Kind : int {
    Contact = 0,                 // a user of the OctoMX network linked over I2P
    Tracker = 1,                 // a tracker inside I2P the user's settings name
};
// MapNode::state
enum State : int {
    Linked = 0,                  // a contact
    InSettings = 1,              // a tracker: whether it was asked, and whether it answers, is not known here
};

// NetworkMap::figures. A figure the router did not tell is not in it
namespace figure {
inline constexpr QLatin1String OwnRouter{"ownRouter"};   // bool, always there: the user's own router, which tells none of the others
inline constexpr QLatin1String Routers{"routers"};       // other routers it knows
inline constexpr QLatin1String In{"in"};                 // tunnels to this computer, those the router keeps for itself included
inline constexpr QLatin1String Out{"out"};               // tunnels from this computer
inline constexpr QLatin1String Transit{"transit"};       // tunnels of others that pass through this router
inline constexpr QLatin1String Reach{"reach"};           // int(Reach)
inline constexpr QLatin1String Down{"down"};             // bytes per second
inline constexpr QLatin1String Up{"up"};
inline constexpr QLatin1String Passed{"passed"};         // bytes of others passed on since the router started
}
enum Reach : int { NotKnown = 0, Open = 1, Firewalled = 2, Proxy = 3 };

// MapCounter::name, all of them levels
namespace counter {
inline constexpr QLatin1String Routers{"routers"};
inline constexpr QLatin1String In{"in"};
inline constexpr QLatin1String Out{"out"};
inline constexpr QLatin1String Transit{"transit"};
}

// a line of the router: "state routers=812 in=6 out=6 transit=14 online=1 clock=ok net=firewalled down=9000 up=8000
// passed=123456". -1: the line does not say it (an older router), or says something that is no number
struct Figures {
    qint64 routers = -1, in = -1, out = -1, transit = -1, down = -1, up = -1, passed = -1;
    Reach reach = NotKnown;
    static Figures fromLine(const QString &line);
};

} // namespace mx::i2pmap
