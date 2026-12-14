// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_obfs.h"

#include <QtCore/QRandomGenerator>
#include <cstring>

#include "ed3k_version.h"
#include "mxhash/blake3.h"

namespace mx::ed3k {

namespace {

constexpr int kHeader = 13;                       // salt, magic, kind and padding byte
int rnd(int bound) { return int(QRandomGenerator::global()->bounded(bound)); }

QByteArray keyOf(const QByteArray &netId, const QByteArray &obfId, Direction dir, QByteArrayView salt)
{
    QByteArray in = netId + obfId;
    in.append(char(dir));
    in.append(salt);
    return H("ed3k v1 obfs", in);
}

void mask(char *d, QByteArrayView stream)
{
    for (qsizetype i = 0; i < stream.size(); ++i) d[i] ^= stream[i];
}

} // namespace

QByteArray maskDatagram(const QByteArray &netId, const QByteArray &obfId, Direction dir, DgramKind kind, QByteArrayView body,
                        int pad, QByteArray salt, const QByteArray &padBytes)
{
    if (pad < 0) pad = kind == DgramKind::Data && body.size() > 256 ? 0 : rnd(64);
    if (salt.size() != 8) {
        static const QByteArray ed2kFirstBytes = QByteArray::fromHex("e3e4e5c5d4a3b2");
        do salt = randomBytes(8);
        while (ed2kFirstBytes.contains(salt[0]));
    }
    QByteArray d;
    d.reserve(kHeader + pad + body.size());
    d += salt;
    d.append(reinterpret_cast<const char *>(version::magic), 4);
    d.append(char(int(kind) << 6 | pad));
    if (pad) d += padBytes.size() == pad ? padBytes : randomBytes(pad);
    d.append(body);
    qsizetype n = d.size() - 8;
    if (kind == DgramKind::Data) n = qMin<qsizetype>(n, 5 + pad + 64);
    mask(d.data() + 8, hash::Blake3::keyedStream(keyOf(netId, obfId, dir, salt), int(n)));
    return d;
}

bool unmaskDatagram(const QByteArray &netId, const QByteArray &obfId, Direction dir, QByteArrayView g, Dgram *out)
{
    if (g.size() < kHeader || g.size() > 65535) return false;
    const QByteArray key = keyOf(netId, obfId, dir, g.first(8));
    char head[5];
    std::memcpy(head, g.data() + 8, 5);
    QByteArray stream = hash::Blake3::keyedStream(key, 64);
    mask(head, QByteArrayView(stream).first(5));
    if (std::memcmp(head, version::magic, 4) != 0) return false;
    const DgramKind kind = DgramKind(quint8(head[4]) >> 6);
    const int pad = head[4] & 63;
    if (g.size() < kHeader + pad) return false;
    QByteArray d = g.sliced(8).toByteArray();
    qsizetype n = d.size();
    if (kind == DgramKind::Data) n = qMin<qsizetype>(n, 5 + pad + 64);
    if (n > stream.size()) stream = hash::Blake3::keyedStream(key, int(n));
    mask(d.data(), QByteArrayView(stream).first(n));
    out->kind = kind;
    out->body = d.mid(5 + pad);
    return true;
}

int MsgIds::pick(const QByteArray &to, qint64 now)
{
    if (m_used.size() > 4096)
        m_used.removeIf([now](const auto &it) { return it.value().isEmpty() || now - it.value().last().first >= 3000; });
    auto &l = m_used[to];
    l.removeIf([now](const QPair<qint64, int> &x) { return now - x.first >= 3000; });
    QList<int> free;
    for (int i = 0; i < 256; ++i) free << i;
    for (const auto &x : std::as_const(l)) free.removeOne(x.second);
    // review of 0862668, Low 1 (4.4): 256 messages in 3 s, none is free: -1, and the message goes whole (MAY)
    if (free.isEmpty()) return -1;
    const int id = free.at(rnd(int(free.size())));
    l << qMakePair(now, id);
    return id;
}

QList<QByteArray> maskHandshake(const QByteArray &netId, const QByteArray &obfId, Direction dir, QByteArrayView q, bool split,
                                int msgId)
{
    if (!split || q.size() < 64)                  // whole: the padding keeps it within 1,232 bytes
        return {maskDatagram(netId, obfId, dir, DgramKind::Handshake, q, rnd(qBound<int>(1, int(1232 - kHeader - q.size()) + 1, 64)))};
    const int total = 2 + rnd(3), id = msgId >= 0 ? msgId & 255 : rnd(256);
    QList<int> cuts{0, int(q.size())};
    while (cuts.size() < total + 1) {
        const int c = 1 + rnd(int(q.size()) - 1);
        if (!cuts.contains(c)) cuts << c;
    }
    std::sort(cuts.begin(), cuts.end());
    QList<QByteArray> out;
    for (int i = 0; i < total; ++i) {
        QByteArray b;
        b.append(char(id)).append(char(i << 4 | total));
        b.append(q.sliced(cuts[i], cuts[i + 1] - cuts[i]));
        out << maskDatagram(netId, obfId, dir, DgramKind::Fragment, b,
                            rnd(qBound<int>(1, int(1232 - kHeader - b.size()) + 1, 64)));
    }
    return out;
}

QByteArray Reassembler::add(const Endpoint &from, const QByteArray &flow, const QByteArray &b, qint64 now)
{
    if (b.size() < 2) return {};
    const int id = quint8(b[0]), idx = quint8(b[1]) >> 4, total = quint8(b[1]) & 15;
    if (total < 2 || idx >= total) return {};
    while (!m_all.isEmpty() && now - m_all.first().born > 3000) drop(0);
    int at = -1, first = -1, mine = 0;
    for (int i = 0; i < m_all.size(); ++i) {
        if (m_all[i].from != from) continue;
        if (first < 0) first = i;
        ++mine;
        if (m_all[i].id == id && m_all[i].flow == flow) at = i;
    }
    if (at < 0) {
        if (mine >= 4) drop(first);
        while (m_all.size() >= 4096) drop(0);     // far below the 65,536 the draft allows
        Message m;
        m.from = from;
        m.flow = flow;
        m.id = id;
        m.total = total;
        m.born = now;
        m_all << m;
        at = int(m_all.size()) - 1;
    }
    Message &m = m_all[at];
    if (m.total != total || m.pieces.contains(idx)) return {};
    const QByteArray piece = b.mid(2);
    m.pieces.insert(idx, piece);
    m.bytes += piece.size();
    m_bytes += piece.size();
    if (m.bytes > 1500) {
        drop(at);
        return {};
    }
    if (m.pieces.size() == m.total) {
        QByteArray all;
        for (int i = 0; i < total; ++i) all += m.pieces.value(i);
        drop(at);
        return all;
    }
    while (m_bytes > 4 * 1024 * 1024) drop(0);
    return {};
}

} // namespace mx::ed3k
