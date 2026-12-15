// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/engine/own_endpoints.h"

#include "core/log.h"
#include "mx/log_text.h"

#include <QtCore/QElapsedTimer>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkInterface>

namespace mx::engine {

namespace {
QString norm(const QString &ip)
{
    QHostAddress a(ip);
    if (a.isNull()) return QString();
    bool ok = false;
    const quint32 v4 = a.toIPv4Address(&ok);   // "::ffff:1.2.3.4" is 1.2.3.4
    return ok ? QHostAddress(v4).toString() : a.toString();
}

QStringList localAddresses()
{
    static QStringList cached;
    static QElapsedTimer age;
    if (!age.isValid() || age.elapsed() > 60000) {   // an adapter can come and go
        cached.clear();
        for (const QHostAddress &h : QNetworkInterface::allAddresses()) cached << h.toString();
        age.start();
    }
    return cached;
}
} // namespace

bool OwnEndpoints::Snapshot::has(const QString &ipIn, int port, bool udp) const
{
    if (port <= 0 || !(udp ? udpPorts : tcpPorts).contains(port)) return false;
    const QString ip = norm(ipIn);
    if (ip.isEmpty()) return false;
    if (addresses.contains(ip)) return true;
    const QHostAddress a(ip);
    return a.isLoopback();   // all of 127/8 and ::1
}

bool OwnEndpoints::parseEndpoint(const QString &textIn, QString *ip, int *port)
{
    const QString text = textIn.trimmed();
    const int colon = int(text.lastIndexOf(QLatin1Char(':')));
    if (colon <= 0) return false;
    QString host = text.left(colon);
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']'))) host = host.mid(1, host.size() - 2);
    bool ok = false;
    const int p = text.mid(colon + 1).toInt(&ok);
    if (!ok || p <= 0 || p > 65535 || QHostAddress(host).isNull()) return false;
    *ip = host;
    *port = p;
    return true;
}

OwnEndpoints::Snapshot OwnEndpoints::snapshotOf(const QList<NetworkPlugin *> &plugins, const QStringList &local)
{
    Snapshot s;
    for (const QString &a : local) if (!norm(a).isEmpty()) s.addresses.insert(norm(a));
    for (NetworkPlugin *p : plugins) {
        if (!p) continue;
        const NetworkStatus st = p->status();
        if (st.listenPort > 0) { s.tcpPorts.insert(st.listenPort); s.udpPorts.insert(st.listenPort); }
        // the external address may come as "ip" or "ip:port"
        QString ip;
        int port = 0;
        if (parseEndpoint(st.externalAddress, &ip, &port)) {
            s.addresses.insert(norm(ip));
            s.tcpPorts.insert(port);
            s.udpPorts.insert(port);
        } else if (!norm(st.externalAddress).isEmpty()) {
            s.addresses.insert(norm(st.externalAddress));
        }
        const PluginDiagnostics d = p->diagnostics();
        if (!norm(d.externalAddress).isEmpty()) s.addresses.insert(norm(d.externalAddress));
        const auto add = [&s](const QString &proto, int port) {
            (proto.compare(QLatin1String("UDP"), Qt::CaseInsensitive) == 0 ? s.udpPorts : s.tcpPorts).insert(port);
        };
        for (const PortBinding &b : d.bindings) if (b.ok && b.port > 0) add(b.proto, b.port);
        for (const PortMapping &m : d.ownMappings)
            if (m.result == PortMapping::Mapped && m.externalPort > 0) add(m.proto, m.externalPort);
    }
    return s;
}

OwnEndpoints::Snapshot OwnEndpoints::current(const QList<NetworkPlugin *> &plugins)
{
    // one engine in the program, several in a test: kept per set of plugins, for 5 s
    struct Cached {
        QList<NetworkPlugin *> plugins;
        Snapshot snap;
        QElapsedTimer age;
    };
    static QList<Cached> cache;
    for (Cached &c : cache) {
        if (c.plugins != plugins) continue;
        if (c.age.elapsed() > 5000) {
            c.snap = snapshotOf(plugins, localAddresses());
            c.age.start();
        }
        return c.snap;
    }
    if (cache.size() >= 8) cache.removeFirst();
    Cached c;
    c.plugins = plugins;
    c.snap = snapshotOf(plugins, localAddresses());
    c.age.start();
    cache << c;
    return c.snap;
}

bool OwnEndpoints::isOwn(const SearchSource &src, const QList<NetworkPlugin *> &plugins)
{
    QString ip;
    int port = 0;
    if (!parseEndpoint(src.user.address, &ip, &port) && !parseEndpoint(src.user.id, &ip, &port)) return false;
    if (!current(plugins).has(ip, port, src.net == Net::Ed3k)) return false;
    qCDebug(lcEngine).noquote() << "a source at one of our own endpoints dropped:" << netName(src.net) << userText(src.user.address.isEmpty() ? src.user.id : src.user.address);
    return true;
}

} // namespace mx::engine
