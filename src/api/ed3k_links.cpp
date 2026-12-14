// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-12] see mx/ed3k_links.h
#include "mx/ed3k_links.h"

#include <QtCore/QUrl>
#include <QtNetwork/QHostAddress>

namespace mx {

namespace {
QList<QPair<QString, QString>> items(const QString &query)
{
    QList<QPair<QString, QString>> out;
    for (const QString &pair : query.split(QLatin1Char('&'), Qt::SkipEmptyParts)) {
        const int eq = int(pair.indexOf(QLatin1Char('=')));
        const QString name = eq < 0 ? pair : pair.left(eq);
        out << qMakePair(name, QString::fromUtf8(QByteArray::fromPercentEncoding((eq < 0 ? QString() : pair.mid(eq + 1)).toUtf8())));
    }
    return out;
}

// RFC 4648 base32, either case, no padding; the bits beyond the length must be 0
QByteArray base32Decode(const QString &t, int bytes)
{
    const int chars = (bytes * 8 + 4) / 5;
    if (t.size() != chars) return {};
    QByteArray out;
    quint64 acc = 0;
    int bits = 0;
    for (QChar ch : t) {
        const char16_t c = QChar(ch).toLower().unicode();
        int v;
        if (c >= 'a' && c <= 'z') v = c - 'a';
        else if (c >= '2' && c <= '7') v = c - '2' + 26;
        else return {};
        acc = (acc << 5) | quint64(v);
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            out.append(char((acc >> bits) & 0xff));
        }
    }
    if (out.size() != bytes || (acc & ((quint64(1) << bits) - 1))) return {};
    return out;
}

QString base32Encode(const QByteArray &in)
{
    static const char a[] = "abcdefghijklmnopqrstuvwxyz234567";
    QString out;
    quint64 acc = 0;
    int bits = 0;
    for (char c : in) {
        acc = (acc << 8) | uchar(c);
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out += QLatin1Char(a[(acc >> bits) & 31]);
        }
    }
    if (bits > 0) out += QLatin1Char(a[(acc << (5 - bits)) & 31]);
    return out;
}
} // namespace

bool parseEd3kNodesLink(const QString &link, QString *url, QByteArray *key)
{
    const QString s = link.trimmed();
    if (!s.startsWith(QLatin1String("ed3k:nodes?"), Qt::CaseInsensitive) || s.contains(QLatin1Char('#'))) return false;
    QString u, k;
    int nu = 0, nk = 0;
    for (const auto &it : items(s.mid(11))) {
        if (it.first == QLatin1String("url")) { u = it.second; ++nu; }
        else if (it.first == QLatin1String("key")) { k = it.second; ++nk; }
    }
    if (nu != 1 || nk != 1) return false;
    const QByteArray kb = base32Decode(k, 32);
    const QUrl q(u, QUrl::StrictMode);
    if (kb.size() != 32 || !q.isValid() || q.scheme() != QLatin1String("https") || q.host().isEmpty() || q.isRelative()) return false;
    if (url) *url = u;
    if (key) *key = kb;
    return true;
}

QString formatEd3kNodesLink(const QString &url, const QByteArray &key)
{
    return QStringLiteral("ed3k:nodes?url=") + QString::fromLatin1(QUrl::toPercentEncoding(url)) + QStringLiteral("&key=")
           + base32Encode(key);
}

namespace ed3kjoin {
namespace {
const void *s_owner = nullptr;
Receiver &receiver()
{
    static Receiver r;
    return r;
}
} // namespace

void setReceiver(const void *owner, const Receiver &r)
{
    s_owner = owner;
    receiver() = r;
}

void clearReceiver(const void *owner)
{
    if (s_owner != owner) return;
    s_owner = nullptr;
    receiver() = nullptr;
}

UserHashProvider &provider()
{
    static UserHashProvider p;
    return p;
}

void setUserHashProvider(const UserHashProvider &p) { provider() = p; }

QByteArray derivedUserHash(const QString &profileDir)
{
    const QByteArray h = provider() ? provider()(profileDir) : QByteArray();
    return h.size() == 16 ? h : QByteArray();
}

void offer(const QByteArray &userHash, const QHostAddress &ip, quint16 tcpPort)
{
    // eMule's own mark (bytes 5 and 14) is in every derived hash: anything else is no ed3k node
    if (userHash.size() != 16 || userHash[5] != char(14) || userHash[14] != char(111) || !tcpPort || ip.isNull()) return;
    if (receiver()) receiver()(userHash, ip, tcpPort);
}
} // namespace ed3kjoin

bool isEd3kNodeLink(const QString &link)
{
    const QString s = link.trimmed();
    if (!s.startsWith(QLatin1String("ed3k:node?"), Qt::CaseInsensitive)) return false;
    QString id;
    int nid = 0, v4 = 0, eps = 0;
    for (const auto &it : items(s.mid(10))) {
        if (it.first == QLatin1String("id")) {
            id = it.second;
            ++nid;
        } else if (it.first == QLatin1String("ep")) {
            ++eps;
            const int colon = int(it.second.lastIndexOf(QLatin1Char(':')));
            bool ok = false;
            const int port = colon > 0 ? it.second.mid(colon + 1).toInt(&ok) : 0;
            const QHostAddress a(it.second.left(colon));
            if (ok && port > 0 && port < 65536 && a.protocol() == QAbstractSocket::IPv4Protocol) ++v4;
        }
    }
    const QByteArray raw = QByteArray::fromHex(id.toLatin1());
    return nid == 1 && id.size() == 32 && raw.size() == 16 && raw.toHex() == id.toLower().toLatin1() && v4 == 1 && eps <= 2;
}

} // namespace mx
