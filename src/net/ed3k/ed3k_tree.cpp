// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_tree.h"

#include "ed3k_base.h"
#include "mxhash/blake3.h"

namespace mx::ed3k {

using hash::Blake3;

qint64 blockCount(qint64 size) { return size <= 0 ? 0 : (size - 1) / kBlock + 1; }

qint64 blockLength(qint64 size, qint64 i)
{
    if (i < 0 || i >= blockCount(size)) return 0;
    return qMin(kBlock, size - i * kBlock);
}

HashTree::HashTree(const QByteArray &values)
{
    if (values.isEmpty() || values.size() % 32) return;
    m_levels << values;
    while (m_levels.last().size() > 64) {
        const QByteArray &l = m_levels.last();
        QByteArray up;
        up.reserve(l.size() / 2 + 32);
        for (qsizetype i = 0; i < l.size(); i += 64) {
            const QByteArrayView a = QByteArrayView(l).sliced(i, 32);
            up += i + 64 <= l.size() ? Blake3::parentCv(a, QByteArrayView(l).sliced(i + 32, 32)) : a.toByteArray();
        }
        m_levels << up;
    }
}

QByteArray HashTree::root() const
{
    if (blocks() < 2) return {};
    const QByteArray &l = m_levels.last();
    return Blake3::parentRoot(QByteArrayView(l).first(32), QByteArrayView(l).last(32));
}

QByteArray HashTree::values(qint64 first, qint64 count) const
{
    if (first < 0 || count < 1 || first > blocks() - count) return {};
    return m_levels.first().mid(first * 32, count * 32);
}

QByteArray HashTree::proof(qint64 first, qint64 count) const
{
    if (first < 0 || count < 1 || first > blocks() - count) return {};
    QByteArray p;
    qint64 a = first, b = first + count - 1;
    for (const QByteArray &l : m_levels) {
        if (a & 1) p += l.mid((a - 1) * 32, 32);
        if (!(b & 1) && (b + 1) * 32 < l.size()) p += l.mid((b + 1) * 32, 32);
        a >>= 1;
        b >>= 1;
    }
    return p;
}

bool verifyValues(const QByteArray &root, qint64 size, qint64 first, const QByteArray &values, const QByteArray &proof)
{
    const qint64 n = blockCount(size), count = values.size() / 32;
    if (root.size() != 32 || n < 2 || values.size() % 32 || count < 1 || first < 0 || first > n - count) return false;
    QByteArray l = values;
    qint64 a = first, b = first + count - 1, have = n, at = 0;     // l holds nodes a .. b of a level of `have`
    while (have > 1) {
        if (a & 1) {
            if (at + 32 > proof.size()) return false;
            l.prepend(proof.mid(at, 32));
            at += 32;
            --a;
        }
        if (!(b & 1) && b + 1 < have) {
            if (at + 32 > proof.size()) return false;
            l.append(proof.mid(at, 32));
            at += 32;
            ++b;
        }
        if (have == 2) break;                                      // the two nodes below the root
        QByteArray up;
        for (qsizetype i = 0; i < l.size(); i += 64) {
            const QByteArrayView x = QByteArrayView(l).sliced(i, 32);
            up += i + 64 <= l.size() ? Blake3::parentCv(x, QByteArrayView(l).sliced(i + 32, 32)) : x.toByteArray();
        }
        l = up;
        a >>= 1;
        b >>= 1;
        have = (have + 1) / 2;
    }
    return at == proof.size() && l.size() == 64
           && Blake3::parentRoot(QByteArrayView(l).first(32), QByteArrayView(l).last(32)) == root;
}

bool verifyBlock(const QByteArray &root, qint64 size, qint64 i, QByteArrayView data, QByteArrayView value)
{
    if (data.isEmpty() || data.size() != blockLength(size, i)) return false;
    if (blockCount(size) == 1) return Blake3::hash(data) == root;
    return value.size() == 32 && Blake3::subtreeCv(data, quint64(i) * (kBlock / 1024)) == value;
}

} // namespace mx::ed3k
