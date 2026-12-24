// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "I2P" of the Networks page. All data is invented: the addresses inside I2P are hashes of
// words, times are counted from `now`. The router of the demo started 54 minutes ago.
#include "mock/maps/demo_maps.h"

#include "mx/maps/i2p_map.h"

#include <QtCore/QCryptographicHash>

#include <cmath>

namespace mx::mock {

namespace {
QString inventedAddress(const QByteArray &word)
{
    static const char abc[] = "abcdefghijklmnopqrstuvwxyz234567";
    const QByteArray h = QCryptographicHash::hash("octomx demo " + word, QCryptographicHash::Sha256)
                       + QCryptographicHash::hash("octomx demo again " + word, QCryptographicHash::Sha256);
    QString s;
    for (int i = 0; i < 52; ++i) s += QLatin1Char(abc[quint8(h.at(i)) & 31]);
    return s + QStringLiteral(".b32.i2p");
}

constexpr int kSteps = 360, kStart = 36;     // one hour in steps of 10 seconds; the router started at kStart

// the figures `i` steps after the hour began; -1: the router did not run
qint64 value(QLatin1String name, int i)
{
    if (i < kStart) return -1;
    const double t = i - kStart;
    const double wave = std::sin(t / 17.0) + std::sin(t / 7.3 + 1.0) / 2;
    if (name == i2pmap::counter::Routers) return 78 + qint64(1160 * (1 - std::exp(-t / 85.0)) + 6 * wave);
    if (name == i2pmap::counter::Transit) return t < 60 ? 0 : qint64(23 * (1 - std::exp(-(t - 60) / 90.0)) + 2 * wave + 0.5);
    const double full = name == i2pmap::counter::In ? 9 : 11;
    return qMax<qint64>(0, qint64(full * (1 - std::exp(-t / 14.0)) + (name == i2pmap::counter::In ? wave : -wave) + 0.5));
}

NetworkMap demoMap(qint64 now)
{
    namespace f = i2pmap::figure;
    NetworkMap m;
    m.figures = {{f::OwnRouter, false},
                 {f::Routers, value(i2pmap::counter::Routers, kSteps - 1)},
                 {f::In, value(i2pmap::counter::In, kSteps - 1)},
                 {f::Out, value(i2pmap::counter::Out, kSteps - 1)},
                 {f::Transit, value(i2pmap::counter::Transit, kSteps - 1)},
                 {f::Reach, int(i2pmap::Firewalled)},
                 {f::Down, qint64(21400)},
                 {f::Up, qint64(17900)},
                 {f::Passed, qint64(38200000)}};
    const struct { const char *word; bool inbound; int minutes; } contacts[] = {
        {"one", false, 49}, {"two", false, 47}, {"three", true, 31}, {"four", false, 22}, {"five", true, 4}};
    for (const auto &c : contacts) {
        MapNode n;
        n.kind = i2pmap::Contact;
        n.state = i2pmap::Linked;
        n.address = inventedAddress(c.word);
        n.id = n.address;
        n.inbound = c.inbound;
        n.since = now - c.minutes * qint64(60000);
        m.nodes << n;
    }
    for (const char *word : {"tracker one", "tracker two", "tracker three"}) {
        MapNode n;
        n.kind = i2pmap::Tracker;
        n.state = i2pmap::InSettings;
        n.address = inventedAddress(word);
        n.id = QStringLiteral("tracker ") + n.address;
        m.nodes << n;
    }
    return m;
}

MapHistory demoHistory(qint64 now)
{
    MapHistory h;
    h.from = now - (kSteps - 1) * qint64(h.stepMs);
    for (const QLatin1String name : {i2pmap::counter::Routers, i2pmap::counter::In, i2pmap::counter::Out, i2pmap::counter::Transit})
        for (int i = 0; i < kSteps; ++i) h.values[name] << value(name, i);
    return h;
}
} // namespace

DemoNetwork demoI2p()
{
    DemoNetwork d;
    d.map = demoMap;
    d.history = demoHistory;
    return d;
}

} // namespace mx::mock
