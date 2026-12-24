// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Ed2k" of the Networks page (docs/designs/network-maps/ed2k.md).
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

NetworkView *createEd2kView(NetworkTab *tab)
{
    return new NetworkView(tab);
}

} // namespace mx::ui
