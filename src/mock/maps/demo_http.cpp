// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "Http" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
// One row for each state the plugin reports (src/net/http/http_map.cpp).
#include "mock/maps/demo_maps.h"
#include "mx/maps/http_map.h"

namespace mx::mock {

DemoNetwork demoHttp()
{
    auto row = [](const char *host, int port, ConnState state, int used, int errors, const QList<TypedText> &words) {
        ServerEntry e;
        e.id = e.address = QString::fromLatin1(host) + QLatin1Char(':') + QString::number(port);
        e.name = port == 443 ? QString::fromLatin1(host) : e.id;
        e.state = state;
        e.ownDescription = true;
        e.description = httpmap::describe({used, 4, errors}, typedList(words));
        return e;
    };
    DemoNetwork d;
    d.servers = {
        row("cdimage.debian.org", 443, ConnState::Connected, 2, 0, {MX_TT("Transferring")}),
        row("mirror.example.net", 443, ConnState::Connected, 4, 0,
            {MX_TT("Transferring"), MX_TN("%n request waits for your own limit", "%n requests wait for your own limit", 3)}),
        row("films.example.org", 443, ConnState::Connected, 1, 2,
            {MX_TT("Transferring"), MX_TT("the server allows no more connections")}),
        row("old.example.com", 443, ConnState::Connected, 1, 0, {MX_TT("Transferring (no range support)")}),
        row("files.example.com", 443, ConnState::Connecting, 0, 0, {MX_TT("Server busy, retry in %1 s").num(28)}),
        row("192.0.2.80", 8080, ConnState::Connecting, 0, 3, {MX_TT("Connection timed out"), MX_TT("trying again")}),
        row("archive.example.org", 443, ConnState::Error, 0, 1, {MX_TT("File not found (HTTP 404)")}),
        row("download.example.net", 443, ConnState::Disconnected, 0, 0, {MX_TT("Passed on to another server")}),
        row("music.example.org", 443, ConnState::Disconnected, 0, 1, {MX_TT("Not used now")}),
    };
    return d;
}

} // namespace mx::mock
