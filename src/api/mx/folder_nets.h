// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX API: [net-611] networks switched off for a folder of Shared Files (right click on a folder, Networks).
//
// The one rule every network obeys: a folder's own choice for a network, else the choice of the nearest folder above
// it that has one, else on. A choice is stored only where the user made it, and only while it differs from what the
// folder would follow. eD2k and Kad are one switch: they send files the same way (one transfer protocol, one queue),
// so a Kad finder downloads over eD2k connections like a server finder; both networks share one pair of bits.
//
// Paths are the library's spelling: absolute, '/' separators, no trailing separator (Library's normPath). A value
// type: the library owns the stored one, the networks that judge paths themselves (BitTorrent) get copies.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QJsonObject>
#include <QtCore/QList>
#include <QtCore/QString>

#include "mx/types.h"

namespace mx {

class FolderNets {
public:
    struct Choice {
        quint32 off = 0;   // switched off here
        quint32 on = 0;    // switched on here (a sub folder that differs from an off folder above)
        bool isEmpty() const { return off == 0 && on == 0; }
        bool operator==(const Choice &o) const { return off == o.off && on == o.on; }
    };

    // The bits of a network's switch; 0 for a network that offers no shared files (HTTP, Web, Rats).
    static quint32 bit(Net n);
    // The switches in the order of the menu: Net::ED2K stands for eD2k and Kad.
    static QList<Net> switches();
    // Every bit of every switch.
    static quint32 allBits();
    // The networks whose bits are in `bits` (each switch once, in the menu order).
    static QList<Net> netsOf(quint32 bits);

    bool isEmpty() const { return m_choices.isEmpty(); }
    int size() const { return int(m_choices.size()); }
    // The bits switched off for this path (a file, or a folder: its own choice counts).
    quint32 offAt(const QString &path) const;
    // The folder whose choice decides network n for this path; empty: no choice, it is on.
    QString setAt(const QString &path, Net n) const;
    // The stored choice of exactly this folder.
    Choice choiceOf(const QString &folder) const { return m_choices.value(folder); }
    QStringList folders() const;   // every folder with a choice, sorted
    // Switch n on or off for this folder. Returns true when the stored choices changed. A choice equal to what the
    // folder follows from above is removed; the choices of the folders below stay as they are.
    bool set(const QString &folder, Net n, bool on);
    // The folder and everything below it go / move (rename inside OctoMX, a folder found again at another place).
    QStringList removeAt(const QString &folder);   // the folders whose choices went
    QList<QPair<QString, QString>> move(const QString &from, const QString &to);
    void put(const QString &folder, Choice c);    // as stored (loading); an empty choice removes it
    void remove(const QString &folder) { m_choices.remove(folder); }

    // Stored form: {"off": ["soulseek", "bt"], "on": []} with the settings names of the networks (eD2k and Kad: "ed2k").
    // Names this version does not know are kept in `unknown` so that writing it again does not lose them.
    static QJsonObject toJson(Choice c, const QJsonObject &unknown = {});
    static Choice fromJson(const QJsonObject &o, QJsonObject *unknown = nullptr);

    bool operator==(const FolderNets &o) const { return m_choices == o.m_choices; }

private:
    QHash<QString, Choice> m_choices;
};

} // namespace mx
