// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/pages/networks/network_actions.h"

namespace mx::ui {

const QList<NetworkTabInfo> &networkTabs()
{
    static const QList<NetworkTabInfo> tabs = {
        {Net::Overlay, "octomx", "wpn"},       {Net::BitTorrent, "bittorrent", "bt"}, {Net::ED2K, "ed2k", "ed2k"},
        {Net::Kad, "kad", "kad"},              {Net::Gnutella, "gnutella", "gnutella"}, {Net::Soulseek, "soulseek", "soulseek"},
        {Net::Ed3k, "ed3k", "ed3k"},           {Net::Rats, "rats", "rats"},           {Net::Web, "web", "web"},
        {Net::Http, "http", "http"},           {Net::Unknown, "i2p", "i2p"},
    };
    return tabs;
}

QString networkTabTitle(Net n)
{
    return n == Net::Unknown ? QStringLiteral("I2P") : netName(n);
}

NetworkActions networkActions(Net n)
{
    using A = NetworkActions;
    switch (n) {
    case Net::Overlay: return {A::Add | A::Edit | A::Remove | A::ConnectRow | A::DisconnectRow, 6699};
    case Net::BitTorrent: return {A::Add | A::Edit | A::Remove | A::ConnectRow, 6881};
    case Net::ED2K:
        return {A::Add | A::Edit | A::Remove | A::ConnectRow | A::DisconnectRow | A::FindList | A::ImportList | A::ExportList | A::Messages, 4661};
    case Net::Kad: return {A::Add | A::Edit | A::Remove | A::ConnectRow, 4672};
    case Net::Gnutella: return {A::Add | A::Edit | A::Remove | A::ConnectRow | A::DisconnectRow, 6346};
    case Net::Soulseek: return {A::ConnectRow | A::DisconnectRow | A::Messages, 0};
    case Net::Ed3k: return {A::Add | A::AddByLink | A::Remove | A::ImportList, 0};
    case Net::Rats: return {A::DisconnectRow, 0};
    case Net::Web: return {A::Remove | A::ConnectRow | A::DisconnectRow | A::SwitchWords, 0};
    default: return {};
    }
}

bool rowCan(Net n, NetworkActions::Action a, const ServerEntry &e)
{
    if (!networkActions(n).can(a) || e.id.isEmpty())
        return false;
    const bool up = e.state == ConnState::Connected || e.state == ConnState::Connecting;
    switch (a) {
    case NetworkActions::Edit:
    case NetworkActions::Remove:
        // the rows the user (or the program's own list) put there; the others are nodes met on the network
        return n == Net::Overlay || n == Net::Kad || n == Net::Web || n == Net::Ed3k ? e.isStatic : true;
    case NetworkActions::ConnectRow:
        // a node is only asked (Kad, BitTorrent): that works in every state; a linked OctoMX user is there already
        return n == Net::Kad || n == Net::BitTorrent || n == Net::ED2K || n == Net::Web ? true : e.state != ConnState::Connected;
    case NetworkActions::DisconnectRow:
        return n == Net::Web ? e.state != ConnState::Disconnected : up;
    default:
        return true;
    }
}

} // namespace mx::ui
