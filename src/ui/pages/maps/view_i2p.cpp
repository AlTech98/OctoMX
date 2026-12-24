// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "I2P" of the Networks page (docs/designs/network-maps/i2p.md).
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

bool i2pTabReady()
{
    return false;
}

NetworkView *createI2pView(NetworkTab *tab)
{
    return new NetworkView(tab);
}

} // namespace mx::ui
