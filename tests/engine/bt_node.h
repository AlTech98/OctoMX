// SPDX-License-Identifier: GPL-3.0-or-later
// [safe-1] One real BitTorrent plugin (libtorrent) on 127.0.0.1 only, no DHT / LSD / port mapping:
// a local swarm for the crash tests (the same node as tst_engine_bt's).
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtTest/QTest>

#include <memory>

#include "bt_plugin.h"
#include "plugin_users.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

namespace mx::etest {

struct BtNode {
    SimpleSettings settings;
    std::unique_ptr<NetworkPlugin> plugin;
    TorrentBackend *be = nullptr;
    BitTorrentControl *ctl = nullptr;
    BitTorrentEvents *ev = nullptr;
    QString profile;

    // library: [mine-614b] the library the plugin reads (which of its files a download holds), as in the program
    explicit BtNode(const QString &prof, bool limitLan = false, LibraryAccess *library = nullptr) : profile(prof)
    {
        namespace k = keys;
        settings.setValue(QString(k::bt::Dht), false);
        settings.setValue(QString(k::bt::Lsd), false);
        settings.setValue(QString(k::connection::Upnp), false);
        settings.setValue(QString(k::connection::NatPmp), false);
        settings.setValue(QString(k::connection::Ipv6), false);
        settings.setValue(QString(k::connection::BindInterface), QStringLiteral("127.0.0.1"));
        settings.setValue(QString(k::bt::ListenPort), 0);
        settings.setValue(QString(k::bt::ExtraTrackers), QStringList());
        settings.setValue(QString(k::bt::SeedRatioLimit), 0.0);
        settings.setValue(QString(k::bandwidth::LimitLan), limitLan);
        settings.setValue(QStringLiteral("bt/allowMultipleConnectionsPerIp"), true);
        plugin.reset(createBitTorrentPlugin());
        be = dynamic_cast<TorrentBackend *>(plugin.get());
        ctl = dynamic_cast<BitTorrentControl *>(plugin.get());
        ev = qobject_cast<BitTorrentEvents *>(be->torrentEvents());
        PluginContext ctx;
        ctx.settings = &settings;
        ctx.profileDir = profile;
        ctx.dataDir = profile + QStringLiteral("/bt");
        ctx.clientName = QStringLiteral("OctoMX");
        ctx.clientVersion = QStringLiteral(MX_VERSION_STRING);
        ctx.library = library;
        plugin->init(ctx);
    }
    // [eng-1] an engine that runs on this plugin is shut down first (plugin_users.h)
    ~BtNode() { pluginGoes(plugin.get()); }
    BtNode(const BtNode &) = delete;
    BtNode &operator=(const BtNode &) = delete;
    // the bound only catches a hang: a start waits for synced writes of its records ([safe-1]), seconds on a busy disk
    bool start() { return startWithin(60000); }
    // [eng-1] the session's listening port reached the plugin's status within `ms`; if not, what the status says
    // tells where it stopped: "Starting..." = no status of the session's thread reached this thread at all, a text
    // of the session without a port = its thread had not seen its listening sockets yet
    bool startWithin(int ms)
    {
        plugin->start();
        QElapsedTimer t;
        t.start();
        if (QTest::qWaitFor([this] { return plugin->status().listenPort > 0; }, ms))
            return true;
        const NetworkStatus st = plugin->status();
        qWarning("BtNode %s: no listening port after %lld ms; status %d '%s' port %d", qPrintable(profile), t.elapsed(),
                 int(st.state), qPrintable(QString(st.statusText)), st.listenPort);
        return false;
    }
    QString endpoint() const { return QStringLiteral("127.0.0.1:%1").arg(plugin->status().listenPort); }
};

} // namespace mx::etest
