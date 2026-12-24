// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The rows of the tab "Http" on the Networks page (docs/designs/network-maps/http.md), shared by the plugin, the
// demo core and the view. HTTP has no map: its rows are the ServerEntry of NetworkPlugin::servers(), one per web server
// downloads use now or used in this session. ServerEntry has no field for connections, so its description has three lines.
//
//   id       "host:port", never more of an address: a link can hold a password or a key
//   name     the host, with the port when it is not the usual one
//   state    Connected: open; Connecting: being asked, busy, or tried again; Error: the last request failed and nothing
//            is open; Disconnected: not used now
#pragma once

#include "mx/types.h"
#include "mx/typed_text.h"
#include "mx/ui_text.h"

namespace mx::httpmap {

struct Use {
    int used = 0;        // connections open now, of all downloads
    int allowed = 0;     // http/maxConnectionsPerServer
    int errors = 0;      // requests that failed in this session, of all downloads
};

inline ShownText describe(const Use &u, const TypedText &state)
{
    return typedLines({MX_TT("%1 of %2").num(u.used).num(u.allowed), typedNoun(u.errors, MX_TR("error")), state});
}

// the numbers again, from the English every description holds
inline Use useOf(const ServerEntry &e)
{
    const QStringList l = QString(e.description).split(QLatin1Char('\n'));
    Use u;
    u.used = l.value(0).section(QLatin1Char(' '), 0, 0).toInt();
    u.allowed = l.value(0).section(QLatin1Char(' '), -1).toInt();
    u.errors = l.value(1).section(QLatin1Char(' '), 0, 0).toInt();
    return u;
}

// the state's words, out of the description as it is shown (translated or not)
inline QString stateLine(const QString &shown) { return shown.section(QLatin1Char('\n'), 2); }

} // namespace mx::httpmap
