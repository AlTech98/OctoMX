// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Bittorrent" of the Networks page (docs/designs/network-maps/bittorrent.md).
#include "ui/pages/maps/network_view.h"

namespace mx::ui {

NetworkView *createBittorrentView(NetworkTab *tab)
{
    return new NetworkView(tab);
}

} // namespace mx::ui
