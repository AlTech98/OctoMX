// SPDX-License-Identifier: GPL-3.0-or-later
// [share-gnut] Never a download from ourselves: one rule for every network. A source whose address and port are
// one of our own listening endpoints is ourselves: an address of this computer (its adapters, loopback) or the
// public address a network or the port mapper reported, with a port one of our networks listens on or has mapped.
// Download::addSources drops such a source with one debug line, so a network that forgets to leave itself out of
// its sources is still covered (a hairpin through the router showed our own public address as a Gnutella
// uploader). The networks leave themselves out first, by what only they know (a servent GUID, a user name).
#pragma once

#include "mx/plugin.h"

#include <QtCore/QList>
#include <QtCore/QSet>
#include <QtCore/QString>

namespace mx::engine {

class OwnEndpoints {
public:
    // What is ours: the plugins' ports and public addresses (asked again after 5 s), this computer's addresses
    // (asked again after 60 s).
    static bool isOwn(const SearchSource &src, const QList<NetworkPlugin *> &plugins);

    // The pieces, for the tests: "ip" (IPv4 or IPv6 text, normalised) and ports. A network's main port
    // (NetworkStatus::listenPort) is in both sets; a binding is in the set of its protocol. Sources are TCP
    // endpoints except on ed3k (QUIC over UDP).
    struct Snapshot {
        QSet<QString> addresses;
        QSet<int> tcpPorts, udpPorts;
        bool has(const QString &ip, int port, bool udp = false) const;
    };
    static Snapshot current(const QList<NetworkPlugin *> &plugins);
    static Snapshot snapshotOf(const QList<NetworkPlugin *> &plugins, const QStringList &localAddresses);
    // "ip:port", "[v6]:port"; false when it is none
    static bool parseEndpoint(const QString &text, QString *ip, int *port);
};

} // namespace mx::engine
