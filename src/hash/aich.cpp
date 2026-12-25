// SPDX-License-Identifier: GPL-3.0-or-later
#include "mxhash/aich.h"

#include <QtCore/QHash>
#include <QtCore/QSet>

namespace mx::hash {

void AichHasher::reset()
{
    m_sha.reset();
    m_total = 0;
    m_inPart = 0;
    m_inBlock = 0;
    m_blocks.clear();
    m_partHashes.clear();
}

void AichHasher::closeBlock()
{
    m_blocks.last().append(m_sha.result());
    m_sha.reset();
    m_inBlock = 0;
}

void AichHasher::update(const char *data, qint64 len)
{
    while (len > 0) {
        if (m_inPart == 0 && m_inBlock == 0)
            m_blocks.append(QList<QByteArray>());
        const qint64 blockStart = m_inPart - m_inBlock;
        const qint64 limit = qMin(BlockSize, PartSize - blockStart);
        const qint64 take = qMin(len, limit - m_inBlock);
        m_sha.addData(QByteArrayView(data, take));
        m_inBlock += take;
        m_inPart += take;
        m_total += take;
        data += take;
        len -= take;
        if (m_inBlock == limit) {
            closeBlock();
            if (m_inPart == PartSize)
                m_inPart = 0;
        }
    }
}

QByteArray AichHasher::finish()
{
    if (m_inBlock > 0)
        closeBlock();
    if (m_total == 0) {
        m_blocks = {{QCryptographicHash::hash(QByteArray(), QCryptographicHash::Sha1)}};
    }
    m_partHashes.clear();
    const QByteArray root = rootFromBlocks(m_blocks, m_total, &m_partHashes);
    m_inPart = 0;
    return root;
}

QList<QByteArray> AichHasher::blockHashes() const
{
    QList<QByteArray> out;
    for (const auto &p : m_blocks)
        out += p;
    return out;
}

namespace {
struct TreeBuilder {
    const QList<QList<QByteArray>> &blocks;
    QList<QByteArray> *parts;
    bool ok = true;

    QByteArray leaf(qint64 offset)
    {
        const qint64 part = offset / AichHasher::PartSize;
        const qint64 blk = (offset % AichHasher::PartSize) / AichHasher::BlockSize;
        if (part >= blocks.size() || blk >= blocks.at(int(part)).size()) {
            ok = false;
            return QByteArray(20, '\0');
        }
        return blocks.at(int(part)).at(int(blk));
    }

    QByteArray node(qint64 offset, qint64 size, bool isLeft, bool partLevel)
    {
        const qint64 base = size > AichHasher::PartSize ? AichHasher::PartSize : AichHasher::BlockSize;
        QByteArray h;
        if (size <= base) {
            h = leaf(offset);
        } else {
            const qint64 n = (size + base - 1) / base;
            const qint64 left = ((isLeft ? n + 1 : n) / 2) * base;
            const bool childPartLevel = (base == AichHasher::PartSize);
            const QByteArray l = node(offset, left, true, childPartLevel);
            const QByteArray r = node(offset + left, size - left, false, childPartLevel);
            QCryptographicHash sha(QCryptographicHash::Sha1);
            sha.addData(l);
            sha.addData(r);
            h = sha.result();
        }
        if (partLevel && parts && size <= AichHasher::PartSize)
            parts->append(h);
        return h;
    }
};
} // namespace

QByteArray AichHasher::rootFromBlocks(const QList<QList<QByteArray>> &blocksPerPart, qint64 fileSize,
                                      QList<QByteArray> *partHashesOut)
{
    if (fileSize <= 0)
        fileSize = 0;
    TreeBuilder b{blocksPerPart, partHashesOut};
    // The root is a part-level node exactly when the whole file fits in one part.
    const QByteArray root = b.node(0, qMax<qint64>(fileSize, 1), true, true);
    if (fileSize == 0 && partHashesOut) {
        partHashesOut->clear();
        partHashesOut->append(root);
    }
    return b.ok ? root : QByteArray();
}

namespace {
// [aich-615] the tree as CreatePartRecoveryData walks it: a part other than the asked one is its stored hash, the asked
// part is built from its block hashes. isPart: the node is one whole part (a child of a node over parts, or the root of
// a file of one part)
struct RecoveryBuilder {
    qint64 partStart;
    qint64 partSize;
    const QList<QByteArray> &parts;
    const QList<QByteArray> &blocks;
    bool ok = true;

    static qint64 baseOf(qint64 size) { return size > AichHasher::PartSize ? AichHasher::PartSize : AichHasher::BlockSize; }
    static qint64 leftOf(qint64 size, bool isLeft)
    {
        const qint64 base = baseOf(size);
        const qint64 n = (size + base - 1) / base;
        return ((isLeft ? n + 1 : n) / 2) * base;
    }

    QByteArray hash(qint64 offset, qint64 size, bool isLeft, bool isPart)
    {
        if (isPart && offset != partStart) {
            const qint64 i = offset / AichHasher::PartSize;
            if (i >= parts.size()) { ok = false; return QByteArray(20, '\0'); }
            return parts.at(qsizetype(i));
        }
        const qint64 base = baseOf(size);
        if (size <= base) {   // a block of the asked part
            const qint64 i = (offset - partStart) / AichHasher::BlockSize;
            if (offset < partStart || i >= blocks.size()) { ok = false; return QByteArray(20, '\0'); }
            return blocks.at(qsizetype(i));
        }
        const qint64 left = leftOf(size, isLeft);
        const bool overParts = base == AichHasher::PartSize;
        QCryptographicHash sha(QCryptographicHash::Sha1);
        sha.addData(hash(offset, left, true, overParts && left <= AichHasher::PartSize));
        sha.addData(hash(offset + left, size - left, false, overParts && size - left <= AichHasher::PartSize));
        return sha.result();
    }

    // the asked part's blocks, left to right (WriteLowestLevelHashs)
    void leaves(qint64 offset, qint64 size, bool isLeft, quint32 ident, QList<AichHasher::RecoveryHash> *out)
    {
        if (size <= AichHasher::BlockSize) { out->append({ident, hash(offset, size, isLeft, false)}); return; }
        if (ident > 0x7FFFFFFFu) { ok = false; return; }
        const qint64 left = leftOf(size, isLeft);
        leaves(offset, left, true, (ident << 1) | 1, out);
        leaves(offset + left, size - left, false, ident << 1, out);
    }

    // from the root down to the asked part: the sibling of every node on the way (CAICHHashTree::CreatePartRecoveryData)
    void walk(qint64 offset, qint64 size, bool isLeft, quint32 ident, QList<AichHasher::RecoveryHash> *out)
    {
        if (offset == partStart && size == partSize) { leaves(offset, size, isLeft, ident, out); return; }
        const qint64 base = baseOf(size);
        if (size <= base || ident > 0x7FFFFFFFu) { ok = false; return; }
        const qint64 left = leftOf(size, isLeft);
        const bool overParts = base == AichHasher::PartSize;
        const bool leftPart = overParts && left <= AichHasher::PartSize;
        const bool rightPart = overParts && size - left <= AichHasher::PartSize;
        if (partStart < offset + left) {
            out->append({ident << 1, hash(offset + left, size - left, false, rightPart)});
            walk(offset, left, true, (ident << 1) | 1, out);
        } else {
            out->append({(ident << 1) | 1, hash(offset, left, true, leftPart)});
            walk(offset + left, size - left, false, ident << 1, out);
        }
    }
};
} // namespace

QList<AichHasher::RecoveryHash> AichHasher::partRecoveryData(qint64 fileSize, qint64 part, const QList<QByteArray> &partHashes,
                                                            const QList<QByteArray> &blocks, QByteArray *rootOut)
{
    if (rootOut) rootOut->clear();
    // eMule's conditions (DownloadClient.cpp ProcessAICHRequest, PartFile.cpp RequestAICHRecovery)
    const qint64 partCount = (fileSize + PartSize - 1) / PartSize;
    if (fileSize <= BlockSize || part < 0 || part >= partCount || fileSize - part * PartSize <= BlockSize) return {};
    const qint64 partSize = qMin(PartSize, fileSize - part * PartSize);
    if (partHashes.size() != partCount || blocks.size() != (partSize + BlockSize - 1) / BlockSize) return {};
    for (const QList<QByteArray> *l : {&partHashes, &blocks})
        for (const QByteArray &h : *l)
            if (h.size() != 20) return {};
    RecoveryBuilder b{part * PartSize, partSize, partHashes, blocks};
    QList<RecoveryHash> out;
    b.walk(0, fileSize, true, 1, &out);
    const QByteArray root = b.hash(0, fileSize, true, fileSize <= PartSize);
    if (!b.ok) return {};
    if (rootOut) *rootOut = root;
    return out;
}

namespace {
// [aich-616] the tree of a recovery answer: the asked part from its block hashes, every other subtree on the way to the
// root from the one hash the answer gives for it. Each identifier is looked up once; an absent one fails the check
struct RecoveryChecker {
    qint64 partStart;
    qint64 partSize;
    const QHash<quint32, QByteArray> &byIdent;
    QSet<quint32> used;
    QList<QByteArray> blocks;
    bool ok = true;

    QByteArray take(quint32 ident)
    {
        const auto it = byIdent.constFind(ident);
        if (it == byIdent.cend() || used.contains(ident)) { ok = false; return QByteArray(20, '\0'); }
        used.insert(ident);
        return *it;
    }
    static QByteArray pair(const QByteArray &l, const QByteArray &r)
    {
        QCryptographicHash sha(QCryptographicHash::Sha1);
        sha.addData(l);
        sha.addData(r);
        return sha.result();
    }
    QByteArray part(qint64 size, bool isLeft, quint32 ident)
    {
        if (size <= AichHasher::BlockSize) {
            const QByteArray h = take(ident);
            blocks.append(h);
            return h;
        }
        if (ident > 0x7FFFFFFFu) { ok = false; return QByteArray(20, '\0'); }
        const qint64 left = RecoveryBuilder::leftOf(size, isLeft);
        const QByteArray l = part(left, true, (ident << 1) | 1);
        return pair(l, part(size - left, false, ident << 1));
    }
    QByteArray walk(qint64 offset, qint64 size, bool isLeft, quint32 ident)
    {
        if (offset == partStart && size == partSize) return part(size, isLeft, ident);
        if (size <= RecoveryBuilder::baseOf(size) || ident > 0x7FFFFFFFu) { ok = false; return QByteArray(20, '\0'); }
        const qint64 left = RecoveryBuilder::leftOf(size, isLeft);
        if (partStart < offset + left) {
            const QByteArray l = walk(offset, left, true, (ident << 1) | 1);
            return pair(l, take(ident << 1));
        }
        const QByteArray l = take((ident << 1) | 1);
        return pair(l, walk(offset + left, size - left, false, ident << 1));
    }
};
} // namespace

bool AichHasher::blocksFromRecoveryData(qint64 fileSize, qint64 part, const QList<RecoveryHash> &data, const QByteArray &root,
                                        QList<QByteArray> *blocksOut)
{
    if (blocksOut) blocksOut->clear();
    const qint64 partCount = (fileSize + PartSize - 1) / PartSize;
    if (fileSize <= BlockSize || part < 0 || part >= partCount || fileSize - part * PartSize <= BlockSize) return false;
    if (root.size() != 20 || data.isEmpty() || data.size() > kMaxRecoveryHashes) return false;
    QHash<quint32, QByteArray> byIdent;
    for (const RecoveryHash &h : data) {
        // the root itself is never taken from a remote (eMule: "never allow masterhash to be overwritten")
        if (h.ident <= 1 || h.hash.size() != 20 || byIdent.contains(h.ident)) return false;
        byIdent.insert(h.ident, h.hash);
    }
    RecoveryChecker c{part * PartSize, qMin(PartSize, fileSize - part * PartSize), byIdent, {}, {}};
    const QByteArray got = c.walk(0, fileSize, true, 1);
    if (!c.ok || c.used.size() != byIdent.size() || got != root) return false;
    if (c.blocks.size() != (c.partSize + BlockSize - 1) / BlockSize) return false;
    if (blocksOut) *blocksOut = c.blocks;
    return true;
}

} // namespace mx::hash
