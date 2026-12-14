// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: addresses, hashes, node identity and Kad targets (Protocol.md 4.3, 6, 8.2, 10.1).
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QHash>
#include <QtCore/QByteArrayView>
#include <QtCore/QList>
#include <QtCore/QString>
#include <QtNetwork/QHostAddress>
#include <memory>

typedef struct evp_pkey_st EVP_PKEY;

namespace mx::ed3k {

constexpr qint64 kBlock = 256 * 1024;        // unit of verification
constexpr qint64 kPiece = 4 * 1024 * 1024;   // unit of availability
constexpr int kMaxBody = 1024 * 1024;        // a frame body, after decompression

// ---------------------------------------------------------------- addresses
// An IPv4 or IPv6 address with a port. The wire form is ip (4 or 16 bytes) and port (big-endian).
struct Endpoint {
    QByteArray ip;                           // 4 or 16 bytes, empty = none
    quint16 port = 0;

    bool isValid() const { return (ip.size() == 4 || ip.size() == 16) && port != 0; }
    bool v4() const { return ip.size() == 4; }
    bool v6() const { return ip.size() == 16; }
    QByteArray wire() const;
    static Endpoint fromWire(QByteArrayView b);      // invalid for a wrong length, port 0, IPv4-mapped
    static Endpoint from(const QHostAddress &a, quint16 port);
    static Endpoint parse(const QString &text);      // "192.0.2.1:4662", "[2001:db8::1]:4662"
    QHostAddress address() const;
    QString toString() const;
    bool operator==(const Endpoint &o) const { return port == o.port && ip == o.ip; }
    bool operator!=(const Endpoint &o) const { return !(*this == o); }
};
size_t qHash(const Endpoint &e, size_t seed = 0);

bool isPrivate(const Endpoint &e);                   // Protocol.md 8.2 (8)
bool isGlobalUnicast(const Endpoint &e);             // 8.2 (7)
// a contact, a record's address or an address to dial; private ones only in a named network
bool acceptable(const Endpoint &e, bool namedNetwork);
// the groups of extensions/ip-diversity.md (host, site, block), as map keys
enum class Group { Host, Site, Block };
QByteArray groupKey(const Endpoint &e, Group g);

// A node at one address ("compact node"): 22 bytes for IPv4, 34 for IPv6.
struct Contact {
    QByteArray id;                                   // 16 bytes
    Endpoint ep;
    QByteArray wire() const { return id + ep.wire(); }
    bool operator==(const Contact &o) const { return id == o.id && ep == o.ep; }
};
// false when the length is no multiple of the entry size; entries with unusable addresses are left out
bool parseContacts(QByteArrayView b, bool v6, QList<Contact> *out, int max = 4096);
QByteArray packContacts(const QList<Contact> &l, bool v6);

// ---------------------------------------------------------------- hashes and IDs
QByteArray H(const char *context, QByteArrayView data, int len = 32);
quint32 crc32c(QByteArrayView data);
QByteArray nodeIdOf(QByteArrayView publicKey);                       // 16 bytes
QByteArray obfIdOf(QByteArrayView nodeId);                           // its first 12 bytes
QByteArray netIdOf(const QString &networkName);                      // empty for the public network
QByteArray routingId(QByteArrayView nodeId, const Endpoint &ep, bool namedNetwork);
// the eD2k user hash a client of both networks would use (14.2); empty when nodeId is no node ID
QByteArray ed2kUserHash(QByteArrayView nodeId);
// the first 12 bytes of the node ID when a user hash looks derived from one, else empty
QByteArray nodeIdFromUserHash(QByteArrayView userHash);

QByteArray fileTarget(QByteArrayView root);                          // 16 bytes
QByteArray keywordTarget(const QString &word, int level = 0);
QByteArray distance(QByteArrayView a, QByteArrayView b);             // XOR; compare as bytes

// ---------------------------------------------------------------- the identity key
class Identity {
public:
    Identity();
    ~Identity();
    static std::shared_ptr<Identity> generate();
    static std::shared_ptr<Identity> fromSeed(const QByteArray &seed);   // 32 bytes; null when not usable
    QByteArray seed() const;
    QByteArray publicKey() const { return m_pub; }
    QByteArray nodeId() const { return m_id; }
    QByteArray sign(QByteArrayView data) const;                          // 64 bytes
    EVP_PKEY *pkey() const { return m_key; }
private:
    EVP_PKEY *m_key = nullptr;
    QByteArray m_pub, m_id;
};
// Ed25519 with every choice fixed (10.7): canonical encodings, no small-order points, no cofactor
bool verifyStrict(QByteArrayView publicKey, QByteArrayView data, QByteArrayView signature);
// the key checks of 10.7 for a public key alone: 32 bytes, canonical, not of small order (on the curve: what it
// signed verifies); also a peer's raw key in the handshake (4.1)
bool strictPublicKey(QByteArrayView key);
QByteArray randomBytes(int n);

// Counted per key in windows of one minute, in O(1) per call; a key whose window ended is forgotten, so many
// keys never wipe the count of one that is over, and the map holds only keys of the current minute.
class RateCounter {
public:
    qint64 add(const QByteArray &key, qint64 nowMs, qint64 n = 1);   // the count of the current window, n included
    qint64 count(const QByteArray &key, qint64 nowMs) const;         // without adding
    void prune(qint64 nowMs);
    int size() const { return int(m_w.size()); }
private:
    struct W { qint64 start = 0; qint64 n = 0; };
    QHash<QByteArray, W> m_w;
    qint64 m_pruned = 0;
};

} // namespace mx::ed3k
