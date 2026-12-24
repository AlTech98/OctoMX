// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tabs of the Networks page and what each network can do there: the tables of
// docs/designs/network-maps/tabs.md. A plugin's addServer() ... decide it, so this changes only when a plugin does.
#pragma once

#include <QtCore/QList>
#include <QtCore/QString>

#include "mx/types.h"

namespace mx::ui {

struct NetworkTabInfo {
    mx::Net net;                 // Unknown: I2P, which is no Net
    const char *key;             // "octomx": scripts, object names, the setting ui/networksTab
    const char *settingsPage;    // SettingsDialog page id
};
// the network tabs in their fixed order (Overview is not among them)
const QList<NetworkTabInfo> &networkTabs();
QString networkTabTitle(mx::Net n);          // "OctoMX", "BitTorrent" ... "I2P"

struct NetworkActions {
    enum Action {
        Add = 0x001,
        Edit = 0x002,
        Remove = 0x004,
        ConnectRow = 0x008,
        DisconnectRow = 0x010,
        FindList = 0x020,        // eD2k: the address of the server.met
        ImportList = 0x040,
        ExportList = 0x080,
        Messages = 0x100,        // server messages
        SwitchWords = 0x200,     // Connect / Disconnect of a row are called Switch On / Switch Off
        AddByLink = 0x400,       // Add takes one link instead of host and port
    };
    int flags = 0;
    int defaultPort = 0;
    bool can(Action a) const { return flags & a; }
};
NetworkActions networkActions(mx::Net n);
// whether the action works on this row (Kad: only bootstrap nodes can be removed ...)
bool rowCan(mx::Net n, NetworkActions::Action a, const mx::ServerEntry &e);

} // namespace mx::ui
