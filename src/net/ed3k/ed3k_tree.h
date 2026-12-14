// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: the BLAKE3 tree of a file over its 256 KiB blocks (Protocol.md 7.2 and 12.4).
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QList>

namespace mx::ed3k {

qint64 blockCount(qint64 size);
qint64 blockLength(qint64 size, qint64 index);

// Every level of the tree above the block values (level 0); kept by whoever serves hashes.
class HashTree {
public:
    HashTree() = default;
    explicit HashTree(const QByteArray &blockValues);     // n x 32 bytes
    qint64 blocks() const { return m_levels.isEmpty() ? 0 : m_levels.first().size() / 32; }
    QByteArray root() const;                              // only for two blocks and more
    QByteArray values(qint64 first, qint64 count) const;
    QByteArray proof(qint64 first, qint64 count) const;
    QByteArray blockValues() const { return m_levels.value(0); }
private:
    QList<QByteArray> m_levels;
};

// Do these values of blocks first .. first + n - 1 belong to the file with this root and size?
// The proof must have exactly the length the request calls for.
bool verifyValues(const QByteArray &root, qint64 size, qint64 first, const QByteArray &values, const QByteArray &proof);
// One block against its value (of the file's only block: against the root).
bool verifyBlock(const QByteArray &root, qint64 size, qint64 index, QByteArrayView data, QByteArrayView value);

} // namespace mx::ed3k
