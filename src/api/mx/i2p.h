// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] I2P, off by default: the router OctoMX starts (octomx-i2p, a program of its own beside
// octomx) or the SAM bridge of a router the user runs. Everything that speaks I2P (the BitTorrent
// plugin, the OctoMX network) connects to samHost():samPort() while ready().
// While i2p/enabled is off nothing is started, listened on or connected to.
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QTimer>

#include <functional>

#include "mx/maps/i2p_map.h"  // [maps-1]
#include "mx/network_map.h"   // [maps-1]
#include "mx/typed_text.h"
#include "mx/ui_text.h"

class QNetworkAccessManager;
class QProcess;
class QTcpSocket;

namespace mx {

class Settings;

// How one torrent / the OctoMX network uses I2P.
enum class I2pMode : int { Off = 0, Also = 1, Only = 2 };
I2pMode i2pModeFrom(const QString &text);   // "off" / "normal", "also", "only"

// [iss-10] issue #38: the tunnels of OctoMX's own I2P destinations (the torrents, the OctoMX network): how many routers
// each tunnel passes (hops) and how many tunnels there are, each way. The defaults are what OctoMX always asked for:
// 3 hops and 3 tunnels each way. Lengths 0 to 7 (libtorrent and the I2P routers take no more), quantities 1 to 16
// (the most i2pd and libtorrent take). 0 hops: that direction hides nothing.
struct I2pTunnels {
    static constexpr int DefaultLength = 3, DefaultQuantity = 3;
    static constexpr int MaxLength = 7, MinQuantity = 1, MaxQuantity = 16;
    int inLength = DefaultLength, outLength = DefaultLength;
    int inQuantity = DefaultQuantity, outQuantity = DefaultQuantity;
    static I2pTunnels fromSettings(const Settings *s);
    // the options of a SAM SESSION CREATE: "inbound.length=3 outbound.length=3 inbound.quantity=3 outbound.quantity=3"
    QByteArray samOptions() const;
    bool operator==(const I2pTunnels &o) const
    {
        return inLength == o.inLength && outLength == o.outLength && inQuantity == o.inQuantity && outQuantity == o.outQuantity;
    }
    bool operator!=(const I2pTunnels &o) const { return !(*this == o); }
};

struct I2pStatus {
    enum State { Off = 0, Starting, Ready, Error };
    State state = Off;
    ShownText text = MX_TT("Off");   // [lang-1] review 3: typed (mx/typed_text.h)
};

class I2p : public QObject {
    Q_OBJECT
public:
    I2p(Settings *settings, const QString &profileDir, QObject *parent = nullptr);
    ~I2p() override;

    void setActive(bool on);           // the networks are connected: I2P runs when it is switched on
    // [i2p-3] closing: the router of OctoMX gets graceMs to end, then it is killed. Before the networks are destroyed,
    // so that a router that hangs cannot keep their sessions (and OctoMX) from ending: its bridge is gone at once
    void endRouter(int graceMs = 3000);
    I2pStatus status() const { return m_status; }
    bool ready() const { return m_status.state == I2pStatus::Ready; }
    QString samHost() const { return m_host; }
    quint16 samPort() const { return m_port; }
    // What a torrent or network that uses nothing else shows while it waits
    QString waitingText() const;

    static QString programPath();      // octomx-i2p beside this program (it need not be there)
    void setProgram(const QString &path, const QStringList &args = {}) { m_program = path; m_args = args; }   // tests
    qint64 routerPid() const;          // 0: none runs
    QStringList routerOptions() const; // what the router is started with (i2pd's options)
    // [iss-10] the tunnels our destinations ask for (Settings, I2P), 1.5 s after the last change; then changed() is
    // emitted and the sessions open again
    I2pTunnels tunnels() const { return m_tunnels; }
    // [maps-1] the I2P tab of the Networks page (src/api/i2p_map.cpp): the same rules as NetworkPlugin::networkMap()
    bool hasMap() const;
    NetworkMap networkMap() const;
    QList<MapCounter> mapCounters() const;
    // who tells the contacts linked over I2P (the OctoMX network's I2pNode): read from memory, until owner is gone.
    // A contact: id, address ("....b32.i2p"), inbound, since
    void setMapContacts(QObject *owner, std::function<QList<MapNode>()> read);
    void setTunnelDelay(int ms) { m_tunnelsSoon.setInterval(ms); }   // tests

signals:
    void changed();                    // the state or the address of the bridge, or the tunnels (tunnels())

private:
    void update();                     // start / stop / restart what the settings and the policy ask for
    void startRouter();
    void launch();
    void stopRouter();
    void readRouter();
    void fetchRouterList(QStringList servers);
    void probeOwnRouter();
    void setStatus(I2pStatus::State s, const TypedText &text);
    void sendPassLimits();
    QString dataDir() const { return m_profile + QStringLiteral("/i2p"); }

    Settings *m_settings;
    QString m_profile, m_program;
    QStringList m_args;
    bool m_active = false;
    I2pStatus m_status;
    QString m_host;
    quint16 m_port = 0;
    QString m_running;                 // the configuration the router runs with / that is probed
    QProcess *m_process = nullptr;
    QTcpSocket *m_probe = nullptr;
    QNetworkAccessManager *m_nam = nullptr;
    QTimer m_soon, m_retry;
    QTimer m_tunnelsSoon;              // [iss-10]
    I2pTunnels m_tunnels;              // what the sessions were last told
    QElapsedTimer m_noTunnels;
    int m_failures = 0;
    i2pmap::Figures m_figures;         // [maps-1] the router's last line; none while it does not run
    QPointer<QObject> m_contacts;
    std::function<QList<MapNode>()> m_readContacts;
};

} // namespace mx
