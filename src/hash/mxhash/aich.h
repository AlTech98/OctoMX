// SPDX-License-Identifier: GPL-3.0-or-later
// eMule AICH (Advanced Intelligent Corruption Handling) root hash: a SHA-1 hash tree.
//
// Own implementation (a stateless recursive builder) of the AICH tree layout that eMule defines
// (CAICHHashTree, SHAHashSet.cpp, 0.50a); only the interop-mandated layout below is shared:
//  * leaves are SHA-1s of 184 320-byte blocks (EMBLOCKSIZE); blocks never cross a 9 728 000-byte
//    part boundary, so the last block of every part is 143 360 bytes (or the file remainder);
//  * a tree node covering `size` bytes has a "base size": PARTSIZE if size > PARTSIZE, else
//    EMBLOCKSIZE. A node with size <= base is a leaf; otherwise with n = ceil(size/base) units the
//    left child gets ((isLeftBranch ? n + 1 : n) / 2) * base bytes, the right child the rest; the
//    left child is a left branch, the right child a right branch; the root is a left branch;
//  * inner node hash = SHA-1(left hash || right hash).
// Consequences: a file of one block has root = SHA-1(data); files <= one part are a tree over
// blocks; larger files are a tree over parts whose leaves are per-part block trees.
// eMule does not hash 0-byte files; here an empty input yields SHA-1("") (a single empty leaf).
#pragma once

#include "mxhash/hasher.h"

#include <QtCore/QList>

namespace mx::hash {

class AichHasher : public Hasher {
public:
    static constexpr qint64 BlockSize = 184320;
    static constexpr qint64 PartSize = 9728000;
    AichHasher() : m_sha(QCryptographicHash::Sha1) { reset(); }
    void update(const char *data, qint64 len) override;
    using Hasher::update;
    QByteArray finish() override;                 // 20-byte AICH root
    void reset() override;
    // After finish(): the AICH hash of each 9 728 000-byte part (tree nodes at part level; for a
    // file of at most one part this is the root). Note the eMule quirk: the left/right branch flag
    // is inherited by a part's block subtree, so a part that is a right branch is NOT equal to the
    // AICH root of the same bytes hashed standalone (its 53 blocks split 26|27 instead of 27|26).
    QList<QByteArray> partHashes() const { return m_partHashes; }
    // After finish(): the block (leaf) hashes, all parts concatenated in order.
    QList<QByteArray> blockHashes() const;
    // Builds the root from per-part block hashes (exposed for tests and for verifying hash sets).
    static QByteArray rootFromBlocks(const QList<QList<QByteArray>> &blocksPerPart, qint64 fileSize,
                                     QList<QByteArray> *partHashesOut = nullptr);
    // [aich-615] eMule's recovery data of one part (CAICHRecoveryHashSet::CreatePartRecoveryData, 0.50a): the hashes
    // of the siblings on the way from the root down to the part, top first, then the part's block hashes left to
    // right. Each has its identifier: 1 is the root, every level below adds one bit (1 = left child, 0 = right).
    // partHashes: every part's AICH hash (partHashes() above); blocks: the block hashes of part `part` read from the
    // file now. *rootOut: the root these give (the asked part from `blocks`, the other parts from `partHashes`): the
    // caller compares it with the root it trusts. Empty (and *rootOut empty) when eMule has no recovery data for the
    // part (a file of at most one block, a part of at most one block, a part past the end) or the inputs do not fit
    // the file size.
    struct RecoveryHash { quint32 ident = 0; QByteArray hash; };
    static QList<RecoveryHash> partRecoveryData(qint64 fileSize, qint64 part, const QList<QByteArray> &partHashes,
                                                const QList<QByteArray> &blocks, QByteArray *rootOut);
    // [aich-616] the other way: recovery data a remote client sent for part `part` (untrusted), checked against the
    // root we trust. True only when the identifiers are exactly the ones eMule writes for that part (each once, no
    // other: the siblings on the way down and every block of the part), every hash is 20 bytes, and together they give
    // `root`; then *blocksOut holds the part's block hashes left to right (the last block of a part may be shorter).
    // False for a part eMule has no recovery data for (see partRecoveryData) and for more than kMaxRecoveryHashes.
    static constexpr int kMaxRecoveryHashes = 512;
    static bool blocksFromRecoveryData(qint64 fileSize, qint64 part, const QList<RecoveryHash> &data, const QByteArray &root,
                                       QList<QByteArray> *blocksOut);
private:
    void closeBlock();
    QCryptographicHash m_sha;
    qint64 m_total = 0;
    qint64 m_inPart = 0;     // bytes into the current part
    qint64 m_inBlock = 0;    // bytes into the current block
    QList<QList<QByteArray>> m_blocks;   // per part
    QList<QByteArray> m_partHashes;
};

} // namespace mx::hash
