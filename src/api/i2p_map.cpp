// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of I2P (docs/designs/network-maps/i2p.md).
#include "mx/i2p.h"

namespace mx {

bool I2p::hasMap() const
{
    return false;
}

NetworkMap I2p::networkMap() const
{
    return {};
}

QList<MapCounter> I2p::mapCounters() const
{
    return {};
}

} // namespace mx
