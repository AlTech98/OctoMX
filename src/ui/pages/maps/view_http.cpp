// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Http" of the Networks page (docs/designs/network-maps/http.md): no picture, a list of the web servers
// downloads use now or used in this session. It answers whether a server limits a download or the user's own setting.
#include "mx/maps/http_map.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/format.h"
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

bool httpTabReady()
{
    return true;
}

namespace {
class HttpView : public NetworkView {
public:
    using NetworkView::NetworkView;

    QList<RowColumn> columns() const override
    {
        auto idle = [](const NetRow &r) {   // a server nobody uses now is no fault: gray, not the red of "not connected"
            return r.server.state == ConnState::Disconnected ? color(ckeys::ListInactive) : QColor();
        };
        RowColumn server;
        server.title = QObject::tr("Server");
        server.width = 220;
        server.text = [](const NetRow &r) { return shownAddress(ServerModel::rowName(r)); };   // the host is the address
        server.color = idle;

        RowColumn used;
        used.title = QObject::tr("Connections");
        used.width = 90;
        used.right = true;
        used.text = [](const NetRow &r) {
            const httpmap::Use u = httpmap::useOf(r.server);
            //: Networks page, HTTP: connections open to a web server, of the most the settings allow: "3 of 4"
            return QObject::tr("%1 of %2").arg(fmt::number(u.used), fmt::number(u.allowed));
        };
        used.sort = [](const NetRow &r) { return httpmap::useOf(r.server).used; };
        used.color = idle;

        RowColumn errors;
        errors.title = QObject::tr("Errors");
        errors.width = 60;
        errors.right = true;
        errors.text = [](const NetRow &r) {
            const int n = httpmap::useOf(r.server).errors;
            return n > 0 ? fmt::number(n) : QString();
        };
        errors.sort = [](const NetRow &r) { return httpmap::useOf(r.server).errors; };
        errors.color = idle;

        RowColumn state;
        state.title = QObject::tr("State");
        state.width = 380;
        state.fill = true;
        state.text = [](const NetRow &r) { return httpmap::stateLine(coreText(r.server.description)); };
        state.color = idle;
        return {server, used, errors, state};
    }
};
} // namespace

NetworkView *createHttpView(NetworkTab *tab)
{
    return new HttpView(tab);
}

} // namespace mx::ui
