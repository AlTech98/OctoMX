// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Gnutella" of the Networks page (docs/designs/network-maps/gnutella.md).
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

NetworkView *createGnutellaView(NetworkTab *tab)
{
    return new NetworkView(tab);
}

} // namespace mx::ui
