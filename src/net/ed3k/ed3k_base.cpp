// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_base.h"

#include <QtCore/QtEndian>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <cstring>

#include "mxhash/blake3.h"

namespace mx::ed3k {

// ---------------------------------------------------------------- addresses
QByteArray Endpoint::wire() const
{
    if (!isValid()) return {};
    QByteArray b = ip;
    b.append(char(port >> 8)).append(char(port & 0xff));
    return b;
}

namespace {
bool mapped(QByteArrayView ip)
{
    static const char prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, char(0xff), char(0xff)};
    return ip.size() == 16 && std::memcmp(ip.data(), prefix, 12) == 0;
}
// the first `bits` bits of ip equal those of net
bool in(QByteArrayView ip, std::initializer_list<int> net, int bits)
{
    int i = 0;
    for (int n : net) {
        const int left = bits - i * 8;
        if (left <= 0) return true;
        const quint8 mask = left >= 8 ? 0xff : quint8(0xff << (8 - left));
        if ((quint8(ip[i]) & mask) != (n & mask)) return false;
        ++i;
    }
    for (; i * 8 < bits; ++i) {               // net written short: the rest is zero
        const int left = bits - i * 8;
        const quint8 mask = left >= 8 ? 0xff : quint8(0xff << (8 - left));
        if (quint8(ip[i]) & mask) return false;
    }
    return true;
}
} // namespace

Endpoint Endpoint::fromWire(QByteArrayView b)
{
    Endpoint e;
    if (b.size() != 6 && b.size() != 18) return e;
    const QByteArrayView ip = b.first(b.size() - 2);
    if (mapped(ip)) return e;
    e.ip = ip.toByteArray();
    e.port = quint16(quint8(b[b.size() - 2]) << 8 | quint8(b[b.size() - 1]));
    if (!e.port) e.ip.clear();
    return e;
}

Endpoint Endpoint::from(const QHostAddress &a, quint16 port)
{
    Endpoint e;
    e.port = port;
    bool isV4 = false;
    const quint32 v4 = a.toIPv4Address(&isV4);      // also for an IPv4-mapped source address
    if (isV4) {
        e.ip.resize(4);
        qToBigEndian(v4, e.ip.data());
    } else if (a.protocol() == QAbstractSocket::IPv6Protocol) {
        const Q_IPV6ADDR v6 = a.toIPv6Address();
        e.ip = QByteArray(reinterpret_cast<const char *>(v6.c), 16);
    }
    return e;
}

Endpoint Endpoint::parse(const QString &text)
{
    const QString t = text.trimmed();
    const int colon = t.lastIndexOf(QLatin1Char(':'));
    if (colon <= 0) return {};
    QString host = t.left(colon);
    bool ok = false;
    const QString portText = t.mid(colon + 1);
    for (const QChar c : portText)
        if (c < QLatin1Char('0') || c > QLatin1Char('9')) return {};
    const uint port = portText.toUInt(&ok);
    if (!ok || port == 0 || port > 65535) return {};
    const bool bracket = host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']'));
    if (bracket) host = host.mid(1, host.size() - 2);
    if (bracket != host.contains(QLatin1Char(':'))) return {};
    QHostAddress a;
    if (!bracket && host.count(QLatin1Char('.')) != 3) return {};
    if (!a.setAddress(host)) return {};
    if (bracket) {
        const Q_IPV6ADDR v6 = a.toIPv6Address();
        if (mapped(QByteArrayView(reinterpret_cast<const char *>(v6.c), 16))) return {};
    }
    return from(a, quint16(port));
}

QHostAddress Endpoint::address() const
{
    if (ip.size() == 4) return QHostAddress(qFromBigEndian<quint32>(ip.constData()));
    if (ip.size() == 16) return QHostAddress(reinterpret_cast<const quint8 *>(ip.constData()));
    return {};
}

QString Endpoint::toString() const
{
    if (ip.isEmpty()) return {};
    const QString a = address().toString();
    return (v6() ? QStringLiteral("[%1]:%2") : QStringLiteral("%1:%2")).arg(a, QString::number(port));
}

size_t qHash(const Endpoint &e, size_t seed) { return qHashMulti(seed, e.ip, e.port); }

bool isPrivate(const Endpoint &e)
{
    const QByteArrayView a = e.ip;
    if (e.v4())
        return in(a, {10}, 8) || in(a, {172, 16}, 12) || in(a, {192, 168}, 16) || in(a, {169, 254}, 16) || in(a, {127}, 8);
    if (e.v6())
        return in(a, {0xfe, 0x80}, 10) || in(a, {0xfc}, 7)
               || in(a, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}, 128);
    return false;
}

bool isGlobalUnicast(const Endpoint &e)
{
    const QByteArrayView a = e.ip;
    if (e.v4()) {
        return !(isPrivate(e) || in(a, {0}, 8) || in(a, {100, 64}, 10) || in(a, {192, 0, 0}, 24) || in(a, {192, 0, 2}, 24)
                 || in(a, {198, 18}, 15) || in(a, {192, 88, 99}, 24) || in(a, {198, 51, 100}, 24) || in(a, {203, 0, 113}, 24)
                 || quint8(a[0]) >= 224);
    }
    if (e.v6()) {
        return in(a, {0x20}, 3)
               && !(in(a, {0x20, 0x01, 0, 0}, 32) || in(a, {0x20, 0x01, 0, 2, 0, 0}, 48) || in(a, {0x20, 0x01, 0, 0x10}, 28)
                    || in(a, {0x20, 0x01, 0, 0x20}, 28) || in(a, {0x20, 0x01, 0, 0x30}, 28)   // ORCHIDv2, DRIP (8.2)
                    || in(a, {0x20, 0x02}, 16) || in(a, {0x20, 0x01, 0x0d, 0xb8}, 32) || in(a, {0x3f, 0xff, 0}, 20));
    }
    return false;
}

bool acceptable(const Endpoint &e, bool namedNetwork)
{
    // a link-local address carries no interface scope in 18 bytes: never in a wire endpoint, also in a named
    // network (8.2 (7))
    if (e.v6() && in(e.ip, {0xfe, 0x80}, 10)) return false;
    return e.isValid() && (isGlobalUnicast(e) || (namedNetwork && isPrivate(e)));
}

QByteArray groupKey(const Endpoint &e, Group g)
{
    if (e.v4()) return e.ip.left(g == Group::Host ? 4 : g == Group::Site ? 3 : 2);
    return e.ip.left(g == Group::Host ? 8 : g == Group::Site ? 6 : 4) + '6';
}

bool parseContacts(QByteArrayView b, bool v6, QList<Contact> *out, int max)
{
    const int step = v6 ? 34 : 22;
    if (b.size() % step) return false;
    for (qsizetype i = 0; i < b.size() && i / step < max; i += step) {
        Contact c;
        c.id = b.sliced(i, 16).toByteArray();
        c.ep = Endpoint::fromWire(b.sliced(i + 16, step - 16));
        out->append(c);                       // an unusable address stays in as an invalid endpoint
    }
    return true;
}

QByteArray packContacts(const QList<Contact> &l, bool v6)
{
    QByteArray b;
    for (const Contact &c : l)
        if (c.ep.isValid() && c.ep.v6() == v6 && c.id.size() == 16) b += c.wire();
    return b;
}

// ---------------------------------------------------------------- hashes and IDs
QByteArray H(const char *context, QByteArrayView data, int len)
{
    return hash::Blake3::deriveKey(QByteArrayView(context, qsizetype(std::strlen(context))), data, len);
}

quint32 crc32c(QByteArrayView data)
{
    quint32 c = 0xffffffffu;
    for (char ch : data) {
        c ^= quint8(ch);
        for (int i = 0; i < 8; ++i) c = (c >> 1) ^ (0x82f63b78u & (0u - (c & 1)));
    }
    return ~c;
}

QByteArray nodeIdOf(QByteArrayView publicKey) { return H("ed3k v1 node id", publicKey, 16); }
QByteArray obfIdOf(QByteArrayView nodeId) { return nodeId.first(qMin<qsizetype>(12, nodeId.size())).toByteArray(); }

QByteArray netIdOf(const QString &name)
{
    return name.isEmpty() ? QByteArray() : H("ed3k v1 net", name.toUtf8(), 16);
}

QByteArray routingId(QByteArrayView nodeId, const Endpoint &ep, bool named)
{
    if (nodeId.size() != 16 || ep.ip.isEmpty()) return {};
    if (named && isPrivate(ep)) return nodeId.toByteArray();
    static const quint8 m4[4] = {0x03, 0x0f, 0x3f, 0xff};
    static const quint8 m6[8] = {0x01, 0x03, 0x07, 0x0f, 0x1f, 0x3f, 0, 0};
    const int n = ep.v4() ? 4 : 8;
    QByteArray m = ep.ip.left(n);
    for (int i = 0; i < n; ++i) m[i] = char(quint8(m[i]) & (ep.v4() ? m4[i] : m6[i]));
    m[0] = char(quint8(m[0]) | quint8((quint8(nodeId[15]) & 7) << 5));
    const quint32 c = crc32c(m);
    QByteArray r = nodeId.toByteArray();
    r[0] = char(c >> 24);
    r[1] = char(c >> 16);
    r[2] = char((c >> 8 & 0xf8) | (quint8(r[2]) & 0x07));
    return r;
}

QByteArray ed2kUserHash(QByteArrayView n)
{
    if (n.size() < 12) return {};
    const QByteArray c = H("ed3k v1 ed2k user hash", n.first(12), 2);
    return n.first(5).toByteArray() + char(14) + n.sliced(5, 7).toByteArray() + c[0] + char(111) + c[1];
}

QByteArray nodeIdFromUserHash(QByteArrayView u)
{
    if (u.size() != 16 || u[5] != 14 || u[14] != 111) return {};
    const QByteArray n = u.first(5).toByteArray() + u.sliced(6, 7).toByteArray();
    return ed2kUserHash(n) == u ? n : QByteArray();
}

QByteArray fileTarget(QByteArrayView root) { return root.first(qMin<qsizetype>(16, root.size())).toByteArray(); }

QByteArray keywordTarget(const QString &word, int level)
{
    return H("ed3k v1 keyword", QByteArray(1, char(level)) + word.toUtf8(), 16);
}

QByteArray distance(QByteArrayView a, QByteArrayView b)
{
    QByteArray r(qMin(a.size(), b.size()), Qt::Uninitialized);
    for (qsizetype i = 0; i < r.size(); ++i) r[i] = char(a[i] ^ b[i]);
    return r;
}

// ---------------------------------------------------------------- the identity key
Identity::Identity() = default;
Identity::~Identity() { EVP_PKEY_free(m_key); }

std::shared_ptr<Identity> Identity::generate() { return fromSeed(randomBytes(32)); }

std::shared_ptr<Identity> Identity::fromSeed(const QByteArray &seed)
{
    if (seed.size() != 32) return {};
    auto id = std::make_shared<Identity>();
    id->m_key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
                                             reinterpret_cast<const uchar *>(seed.constData()), 32);
    size_t n = 32;
    id->m_pub.resize(32);
    if (!id->m_key || EVP_PKEY_get_raw_public_key(id->m_key, reinterpret_cast<uchar *>(id->m_pub.data()), &n) != 1)
        return {};
    id->m_id = nodeIdOf(id->m_pub);
    return id;
}

QByteArray Identity::seed() const
{
    QByteArray s(32, 0);
    size_t n = 32;
    if (!m_key || EVP_PKEY_get_raw_private_key(m_key, reinterpret_cast<uchar *>(s.data()), &n) != 1) return {};
    return s;
}

QByteArray Identity::sign(QByteArrayView data) const
{
    QByteArray sig(64, 0);
    size_t n = 64;
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    const bool ok = m_key && c && EVP_DigestSignInit(c, nullptr, nullptr, nullptr, m_key) == 1
                    && EVP_DigestSign(c, reinterpret_cast<uchar *>(sig.data()), &n,
                                      reinterpret_cast<const uchar *>(data.data()), size_t(data.size())) == 1;
    EVP_MD_CTX_free(c);
    return ok ? sig : QByteArray();
}

namespace {
// an encoded point that is canonical and not of small order
bool goodPoint(QByteArrayView p)
{
    QByteArray y = p.toByteArray();
    y[31] = char(quint8(y[31]) & 0x7f);
    // y >= 2^255 - 19: not canonical
    bool high = quint8(y[31]) == 0x7f && quint8(y[0]) >= 0xed;
    for (int i = 1; high && i < 31; ++i) high = quint8(y[i]) == 0xff;
    if (high) return false;
    // the y coordinates of the eight points of small order: 1, 0, -1 and the two of order 8
    static const QList<QByteArray> small = {
        QByteArray::fromHex("0000000000000000000000000000000000000000000000000000000000000000"),
        QByteArray::fromHex("0100000000000000000000000000000000000000000000000000000000000000"),
        QByteArray::fromHex("ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f"),
        QByteArray::fromHex("c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a"),
        QByteArray::fromHex("26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05"),
    };
    return !small.contains(y);
}
} // namespace

bool strictPublicKey(QByteArrayView key) { return key.size() == 32 && goodPoint(key); }

bool verifyStrict(QByteArrayView key, QByteArrayView data, QByteArrayView sig)
{
    if (key.size() != 32 || sig.size() != 64 || !goodPoint(key) || !goodPoint(sig.first(32))) return false;
    // OpenSSL refuses S not below the group order and compares R as bytes without the cofactor
    EVP_PKEY *k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, reinterpret_cast<const uchar *>(key.data()), 32);
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    const bool ok = k && c && EVP_DigestVerifyInit(c, nullptr, nullptr, nullptr, k) == 1
                    && EVP_DigestVerify(c, reinterpret_cast<const uchar *>(sig.data()), 64,
                                        reinterpret_cast<const uchar *>(data.data()), size_t(data.size())) == 1;
    EVP_MD_CTX_free(c);
    EVP_PKEY_free(k);
    return ok;
}

QByteArray randomBytes(int n)
{
    QByteArray b(n, 0);
    if (RAND_bytes(reinterpret_cast<uchar *>(b.data()), n) != 1) qFatal("ed3k: no random numbers");
    return b;
}

qint64 RateCounter::add(const QByteArray &key, qint64 t, qint64 n)
{
    if (t - m_pruned > 60000 && m_w.size() > 1000) prune(t);  // windows that ended say nothing any more
    W &w = m_w[key];
    if (t - w.start >= 60000) w = W{t, 0};
    w.n += n;
    return w.n;
}

qint64 RateCounter::count(const QByteArray &key, qint64 t) const
{
    const auto it = m_w.constFind(key);
    return it == m_w.constEnd() || t - it->start >= 60000 ? 0 : it->n;
}

void RateCounter::prune(qint64 t)
{
    m_pruned = t;
    m_w.removeIf([t](const auto &it) { return t - it.value().start >= 60000; });
}

} // namespace mx::ed3k
