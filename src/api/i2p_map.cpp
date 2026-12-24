// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of I2P (docs/designs/network-maps/i2p.md): what the router of OctoMX tells every second, the
// addresses inside I2P this program uses, and the counters of the last hour. Read from memory: the router is asked
// nothing, it reports by itself.
#include "mx/i2p.h"

#include "mx/services.h"
#include "mx/settings_keys.h"

#include <QtCore/QSet>
#include <QtCore/QUrl>

namespace mx {

namespace i2pmap {
Figures Figures::fromLine(const QString &line)
{
    constexpr qsizetype kLongest = 1000;      // the router's own are below 200
    Figures f;
    if (line.size() > kLongest) return f;
    const QStringList words = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.value(0) != QLatin1String("state")) return f;
    const struct { QLatin1String name; qint64 *to; } numbers[] = {
        {QLatin1String("routers"), &f.routers}, {QLatin1String("in"), &f.in},     {QLatin1String("out"), &f.out},
        {QLatin1String("transit"), &f.transit}, {QLatin1String("down"), &f.down}, {QLatin1String("up"), &f.up},
        {QLatin1String("passed"), &f.passed},
    };
    for (const QString &w : words) {
        const qsizetype at = w.indexOf(QLatin1Char('='));
        if (at < 0) continue;
        const QStringView name = QStringView(w).left(at), value = QStringView(w).mid(at + 1);
        if (name == QLatin1String("net"))
            f.reach = value == QLatin1String("ok") ? Open : value == QLatin1String("firewalled") ? Firewalled
                    : value == QLatin1String("proxy") ? Proxy : NotKnown;
        for (const auto &n : numbers) {
            if (name != n.name) continue;
            bool ok = false;
            const qint64 v = value.toLongLong(&ok);
            *n.to = ok && v >= 0 ? v : -1;
        }
    }
    return f;
}
} // namespace i2pmap

bool I2p::hasMap() const { return true; }

void I2p::setMapContacts(QObject *owner, std::function<QList<MapNode>()> read)
{
    m_contacts = owner;
    m_readContacts = std::move(read);
}

NetworkMap I2p::networkMap() const
{
    namespace f = i2pmap::figure;
    NetworkMap map;
    map.figures.insert(f::OwnRouter, !m_settings->s(keys::i2p::OwnRouter).trimmed().isEmpty());
    const auto number = [&map](QLatin1String name, qint64 v) {
        if (v >= 0) map.figures.insert(name, v);
    };
    number(f::Routers, m_figures.routers);
    number(f::In, m_figures.in);
    number(f::Out, m_figures.out);
    number(f::Transit, m_figures.transit);
    number(f::Down, m_figures.down);
    number(f::Up, m_figures.up);
    number(f::Passed, m_figures.passed);
    if (m_figures.reach != i2pmap::NotKnown) map.figures.insert(f::Reach, int(m_figures.reach));

    // only addresses inside I2P: an open one of anybody never stands in this list, whoever hands it over
    const auto add = [&map](const MapNode &n) {
        if (!n.address.endsWith(QLatin1String(".i2p"), Qt::CaseInsensitive)) return;
        if (map.nodes.size() < kMapMaxNodes) map.nodes << n;
        else ++map.nodesLeftOut;
    };
    if (m_contacts && m_readContacts)
        for (MapNode n : m_readContacts()) {
            n.kind = i2pmap::Contact;
            n.state = i2pmap::Linked;
            n.name = mapText(n.name);
            add(n);
        }
    QSet<QString> seen;
    for (const QString &t : m_settings->sl(keys::i2p::Trackers)) {
        MapNode n;
        n.kind = i2pmap::Tracker;
        n.state = i2pmap::InSettings;
        n.address = mapText(QUrl(t.trimmed()).host());
        n.id = QStringLiteral("tracker ") + n.address;
        if (seen.contains(n.id)) continue;
        seen.insert(n.id);
        add(n);
    }
    return map;
}

QList<MapCounter> I2p::mapCounters() const
{
    namespace c = i2pmap::counter;
    QList<MapCounter> l;
    const auto level = [&l](QLatin1String name, qint64 v) {
        if (v >= 0) l << MapCounter{name, v, true};
    };
    level(c::Routers, m_figures.routers);
    level(c::In, m_figures.in);
    level(c::Out, m_figures.out);
    level(c::Transit, m_figures.transit);
    return l;                                 // nothing told: a gap in the chart
}

} // namespace mx
