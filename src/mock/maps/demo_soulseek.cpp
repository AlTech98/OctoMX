// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "Soulseek" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"
#include "mx/ui_text.h"

namespace mx::mock {

DemoNetwork demoSoulseek()
{
    DemoNetwork d;
    NetworkStatus st;
    st.state = ConnState::Connected;
    st.statusText = MX_TT("Ready");
    st.peers = 1;
    d.status = st;
    return d;
}

} // namespace mx::mock
