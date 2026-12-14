// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-12] the two ed3k links that are no downloads: a node (Protocol.md 13.2) and a source of node lists
// (ed3k bootstrap.md 3). Checked here so that the interface can tell the user before anything is kept.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <functional>

class QHostAddress;

namespace mx {

// ed3k:nodes?url=<percent-encoded HTTPS URL>&key=<signer key, base32>: false when url or key is missing or
// repeated, the key does not decode to 32 bytes, or the url is no absolute HTTPS URL with a host
bool parseEd3kNodesLink(const QString &link, QString *url = nullptr, QByteArray *key = nullptr);
QString formatEd3kNodesLink(const QString &url, const QByteArray &key);   // the key in base32, lower case, no padding
// ed3k:node?id=<32 hex>&ep=<IPv4:port>[&ep=<IPv6 endpoint>]: one id, one IPv4 endpoint (the family OctoMX uses)
bool isEd3kNodeLink(const QString &link);

// [ed3k-12] ed3k bootstrap.md 1 source 4, Protocol.md 14: an eD2k peer whose user hash may be derived from an ed3k
// node ID (14.2) is offered to ed3k, which dials it over ed3k while it knows few nodes. eD2k calls offer() for each
// HighID peer whose handshake completed; the ed3k plugin, while it runs, receives them. One receiver at a time.
namespace ed3kjoin {
using Receiver = std::function<void(const QByteArray &userHash, const QHostAddress &ip, quint16 tcpPort)>;
void setReceiver(const void *owner, const Receiver &r);       // replaces any other
void clearReceiver(const void *owner);                         // only when owner is the one set
void offer(const QByteArray &userHash, const QHostAddress &ip, quint16 tcpPort);
// [ed3k-12] Protocol.md 14.1 / 14.2, inbound half, for a NEW profile only: eD2k, when it has no user hash yet (no
// ed2k/userHash, no userhash.dat) and ed3k is on, takes the hash derived from the ed3k node ID of the profile (the
// identity is made then, in <profileDir>/ed3k). An existing hash is never changed (the credits other users keep
// for it). The ed3k module sets the provider; empty result: none (eD2k makes a random hash as before)
using UserHashProvider = std::function<QByteArray(const QString &profileDir)>;
void setUserHashProvider(const UserHashProvider &p);
QByteArray derivedUserHash(const QString &profileDir);
}

} // namespace mx
