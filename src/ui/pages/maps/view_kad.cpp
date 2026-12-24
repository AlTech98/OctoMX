// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Kad" of the Networks page (docs/designs/network-maps/kad.md).
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

NetworkView *createKadView(NetworkTab *tab)
{
    return new NetworkView(tab);
}

} // namespace mx::ui
