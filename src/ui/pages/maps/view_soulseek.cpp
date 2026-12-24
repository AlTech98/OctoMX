// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Soulseek" of the Networks page (docs/designs/network-maps/soulseek.md).
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

NetworkView *createSoulseekView(NetworkTab *tab)
{
    return new NetworkView(tab);
}

} // namespace mx::ui
