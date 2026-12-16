// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/folder_nets.h"

#include <QtCore/QJsonArray>

#include <algorithm>

#include "mx/settings_keys.h"

namespace mx {

namespace {

// The folder above, in the library's spelling ("/a/b" -> "/a" -> "/"; "C:/a" -> "C:/"); empty above the top.
QString parentOf(const QString &p)
{
    if (p.isEmpty() || p == QLatin1String("/") || (p.size() == 3 && p.endsWith(QLatin1String(":/")))) return QString();
    const qsizetype slash = p.lastIndexOf(QLatin1Char('/'));
    if (slash < 0) return QString();
    if (slash == 0) return QStringLiteral("/");
    if (p.at(slash - 1) == QLatin1Char(':')) return p.left(slash + 1);   // "C:/"
    return p.left(slash);
}

bool isUnder(const QString &path, const QString &dir)
{
    if (path == dir) return true;
    return path.startsWith(dir.endsWith(QLatin1Char('/')) ? dir : dir + QLatin1Char('/'));
}

} // namespace

quint32 FolderNets::bit(Net n)
{
    switch (n) {
    case Net::ED2K:
    case Net::Kad: return (1u << int(Net::ED2K)) | (1u << int(Net::Kad));
    case Net::BitTorrent:
    case Net::Gnutella:
    case Net::Overlay:
    case Net::Soulseek:
    case Net::Ed3k: return 1u << int(n);
    case Net::Http:
    case Net::Web:
    case Net::Rats:
    case Net::Unknown: break;
    }
    return 0;
}

QList<Net> FolderNets::switches()
{
    return {Net::ED2K, Net::BitTorrent, Net::Gnutella, Net::Soulseek, Net::Overlay, Net::Ed3k};
}

quint32 FolderNets::allBits()
{
    quint32 b = 0;
    for (Net n : switches()) b |= bit(n);
    return b;
}

QList<Net> FolderNets::netsOf(quint32 bits)
{
    QList<Net> out;
    for (Net n : switches())
        if (bits & bit(n)) out << n;
    return out;
}

quint32 FolderNets::offAt(const QString &path) const
{
    if (m_choices.isEmpty()) return 0;
    const quint32 all = allBits();
    quint32 decided = 0, off = 0;
    for (QString p = path; !p.isEmpty() && decided != all; p = parentOf(p)) {
        const auto it = m_choices.constFind(p);
        if (it == m_choices.constEnd()) continue;
        const quint32 now = (it->off | it->on) & ~decided;
        off |= it->off & now;
        decided |= now;
    }
    return off;
}

QString FolderNets::setAt(const QString &path, Net n) const
{
    const quint32 b = bit(n);
    if (!b) return QString();
    for (QString p = path; !p.isEmpty(); p = parentOf(p)) {
        const auto it = m_choices.constFind(p);
        if (it != m_choices.constEnd() && ((it->off | it->on) & b)) return p;
    }
    return QString();
}

QStringList FolderNets::folders() const
{
    QStringList out = m_choices.keys();
    std::sort(out.begin(), out.end());
    return out;
}

bool FolderNets::set(const QString &folder, Net n, bool on)
{
    const quint32 b = bit(n);
    if (!b || folder.isEmpty()) return false;
    const bool aboveOff = (offAt(parentOf(folder)) & b) != 0;
    const Choice before = m_choices.value(folder);
    Choice c = before;
    if (on) {
        c.off &= ~b;
        if (aboveOff) c.on |= b; else c.on &= ~b;
    } else {
        c.on &= ~b;
        if (aboveOff) c.off &= ~b; else c.off |= b;
    }
    if (c == before) return false;
    if (c.isEmpty()) m_choices.remove(folder);
    else m_choices.insert(folder, c);
    return true;
}

QStringList FolderNets::removeAt(const QString &folder)
{
    QStringList gone;
    for (auto it = m_choices.begin(); it != m_choices.end();) {
        if (isUnder(it.key(), folder)) {
            gone << it.key();
            it = m_choices.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(gone.begin(), gone.end());
    return gone;
}

QList<QPair<QString, QString>> FolderNets::move(const QString &from, const QString &to)
{
    QList<QPair<QString, QString>> moved;
    if (from.isEmpty() || to.isEmpty() || from == to) return moved;
    QList<QPair<QString, Choice>> taken;
    for (auto it = m_choices.begin(); it != m_choices.end();) {
        if (isUnder(it.key(), from)) {
            taken << qMakePair(it.key(), it.value());
            it = m_choices.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto &t : std::as_const(taken)) {
        const QString np = to + t.first.mid(from.size());
        m_choices.insert(np, t.second);
        moved << qMakePair(t.first, np);
    }
    return moved;
}

void FolderNets::put(const QString &folder, Choice c)
{
    if (folder.isEmpty()) return;
    if (c.isEmpty()) m_choices.remove(folder);
    else m_choices.insert(folder, c);
}

QJsonObject FolderNets::toJson(Choice c, const QJsonObject &unknown)
{
    QJsonObject o;
    for (const char *k : {"off", "on"}) {
        const quint32 bits = qstrcmp(k, "off") == 0 ? c.off : c.on;
        QJsonArray a;
        for (Net n : netsOf(bits)) a << settingsPrefixForNet(n);
        for (const QJsonValue &v : unknown.value(QLatin1String(k)).toArray()) a << v;   // a newer version's networks
        o.insert(QLatin1String(k), a);
    }
    return o;
}

FolderNets::Choice FolderNets::fromJson(const QJsonObject &o, QJsonObject *unknown)
{
    Choice c;
    for (const char *k : {"off", "on"}) {
        QJsonArray rest;
        quint32 bits = 0;
        for (const QJsonValue &v : o.value(QLatin1String(k)).toArray()) {
            const QString name = v.toString();
            quint32 b = 0;
            for (Net n : switches())
                if (name == settingsPrefixForNet(n) || (n == Net::ED2K && name == settingsPrefixForNet(Net::Kad))) b = bit(n);
            if (b) bits |= b;
            else rest << v;
        }
        if (qstrcmp(k, "off") == 0) c.off = bits; else c.on = bits;
        if (unknown && !rest.isEmpty()) unknown->insert(QLatin1String(k), rest);
    }
    c.on &= ~c.off;
    return c;
}

} // namespace mx
