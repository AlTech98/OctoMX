// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine tests: [eng-1] who uses a node's plugin. An Env whose engine runs on a BtNode's plugin registers here;
// the BtNode tells it before its plugin goes, and the engine is shut down first. A test function or helper that
// returns early (a failed QVERIFY, a timed-out wait) destroys its locals in reverse order: the nodes declared after
// the Env went first and the Env's engine called into a plugin that was gone (SIGSEGV in Download::stopFindSources).
// The real program shuts the engine down before it deletes the plugins (RealCore::shutdown, ~RealCore).
#pragma once

#include <functional>
#include <iterator>
#include <map>

namespace mx {
class NetworkPlugin;
}

namespace mx::etest {

using PluginUsers = std::multimap<const NetworkPlugin *, std::pair<const void *, std::function<void()>>>;

inline PluginUsers &pluginUsers()
{
    static PluginUsers users;
    return users;
}

// `owner` uses `plugin`: `before` runs before the plugin goes
inline void usePlugin(const NetworkPlugin *plugin, const void *owner, std::function<void()> before)
{
    if (plugin)
        pluginUsers().emplace(plugin, std::make_pair(owner, std::move(before)));
}

// `owner` does not use any plugin any more
inline void releasePlugins(const void *owner)
{
    PluginUsers &u = pluginUsers();
    for (auto it = u.begin(); it != u.end();)
        it = it->second.first == owner ? u.erase(it) : std::next(it);
}

// the plugin goes: its users let it go first (each callback runs once)
inline void pluginGoes(const NetworkPlugin *plugin)
{
    PluginUsers &u = pluginUsers();
    for (;;) {
        auto it = u.find(plugin);
        if (it == u.end())
            return;
        std::function<void()> before = std::move(it->second.second);
        u.erase(it);
        if (before)
            before();
    }
}

} // namespace mx::etest
