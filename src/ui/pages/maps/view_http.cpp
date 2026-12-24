// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Http" of the Networks page (docs/designs/network-maps/http.md).
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

bool httpTabReady()
{
    return false;
}

NetworkView *createHttpView(NetworkTab *tab)
{
    return new NetworkView(tab);
}

} // namespace mx::ui
