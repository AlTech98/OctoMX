// SPDX-License-Identifier: GPL-3.0-or-later
// [aich-615] AICH recovery data (OP_AICHANSWER) checked the way an eMule downloader takes it (SHAHashSet.cpp
// ReadRecoveryData, CAICHHashTree::SetHash, VerifyHashTree), written apart from mxhash's AichHasher::partRecoveryData
// so that the code does not check itself: every hash goes to the tree node its identifier names (1 = the root, then
// one bit per level, 1 = left), the count must be the asked part's (the siblings on its way plus its blocks), every
// block of the part must be there, and the root is computed again from them alone.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QCryptographicHash>
#include <QtCore/QHash>
#include <QtCore/QList>

#include <functional>

namespace aichcheck {

constexpr qint64 kBlock = 184320, kPart = 9728000;
struct Hash { quint32 ident = 0; QByteArray hash; };

inline qint64 baseOf(qint64 size) { return size > kPart ? kPart : kBlock; }
inline qint64 leftOf(qint64 size, bool isLeft)
{
    const qint64 n = (size + baseOf(size) - 1) / baseOf(size);
    return ((isLeft ? n + 1 : n) / 2) * baseOf(size);
}

// the node an identifier names: its offset and size; false if the tree has no such node
inline bool nodeOf(quint32 ident, qint64 fileSize, qint64 *offset, qint64 *size)
{
    if (ident == 0) return false;
    int levels = 0;
    for (quint32 v = ident; v > 1; v >>= 1) ++levels;
    qint64 o = 0, s = fileSize;
    bool left = true;
    for (int i = levels - 1; i >= 0; --i) {
        if (s <= baseOf(s)) return false;
        const qint64 l = leftOf(s, left);
        if ((ident >> i) & 1) { s = l; left = true; } else { o += l; s -= l; left = false; }
    }
    *offset = o;
    *size = s;
    return true;
}

// The root the hashes give for part `part`, or empty when they are not what a downloader takes. *blocks: the part's
// block hashes from the list, left to right.
inline QByteArray rootFrom(qint64 fileSize, qint64 part, const QList<Hash> &list, QList<QByteArray> *blocks = nullptr)
{
    const qint64 start = part * kPart, size = qMin(kPart, fileSize - start);
    if (size <= kBlock) return {};
    QHash<quint32, QByteArray> at;
    QHash<qint64, QByteArray> leaves;   // block offset -> hash
    for (const Hash &h : list) {
        qint64 o = 0, s = 0;
        if (h.ident <= 1 || h.hash.size() != 20 || at.contains(h.ident) || !nodeOf(h.ident, fileSize, &o, &s)) return {};
        at.insert(h.ident, h.hash);
        if (o >= start && o + s <= start + size && s <= kBlock) leaves.insert(o, h.hash);
    }
    QList<QByteArray> got;
    for (qint64 o = start; o < start + size; o += kBlock) {
        if (!leaves.contains(o)) return {};
        got << leaves.value(o);
    }
    // how deep the part lies: eMule wants one sibling per level on the way and the part's blocks (FindHash)
    int depth = 0;
    {
        qint64 o = 0, s = fileSize;
        bool left = true;
        while (!(o == start && s == size)) {
            if (s <= baseOf(s)) return {};
            const qint64 l = leftOf(s, left);
            if (start < o + l) { s = l; left = true; } else { o += l; s -= l; left = false; }
            ++depth;
        }
    }
    if (list.size() != depth + got.size()) return {};
    bool ok = true;
    std::function<QByteArray(quint32, qint64, bool)> node = [&](quint32 ident, qint64 s, bool isLeft) -> QByteArray {
        if (at.contains(ident)) return at.value(ident);
        if (s <= baseOf(s) || ident > 0x7FFFFFFFu) { ok = false; return QByteArray(20, '\0'); }
        const qint64 l = leftOf(s, isLeft);
        return QCryptographicHash::hash(node((ident << 1) | 1, l, true) + node(ident << 1, s - l, false), QCryptographicHash::Sha1);
    };
    const QByteArray root = node(1, fileSize, true);
    if (!ok) return {};
    if (blocks) *blocks = got;
    return root;
}

} // namespace aichcheck
