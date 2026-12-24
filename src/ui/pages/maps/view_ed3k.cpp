// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Ed3k" of the Networks page (docs/designs/network-maps/ed3k.md).
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

NetworkView *createEd3kView(NetworkTab *tab)
{
    return new NetworkView(tab);
}

} // namespace mx::ui
