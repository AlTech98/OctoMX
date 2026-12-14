// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-1] BLAKE3 over the official C code (src/hash/blake3), plus the chaining values of parts of
// the hash tree, which the C interface does not offer: a 256 KiB block can be checked on its own.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QByteArrayView>
#include <QtCore/QList>
#include <memory>

namespace mx::hash {

class Blake3 {
public:
    static constexpr int kSize = 32;
    Blake3();
    ~Blake3();
    Blake3(const Blake3 &) = delete;
    Blake3 &operator=(const Blake3 &) = delete;
    void reset();
    void add(QByteArrayView data);
    QByteArray finish() const;                                  // 32 bytes

    static QByteArray hash(QByteArrayView data);
    // derive_key mode; outLen > 32 = extended output
    static QByteArray deriveKey(QByteArrayView context, QByteArrayView data, int outLen = kSize);
    // output of any length (XOF) of the keyed mode over an empty message (key: 32 bytes)
    static QByteArray keyedStream(QByteArrayView key, int outLen);

    // Chaining value of one aligned part of a file that is not the whole file. chunk = its first
    // 1 KiB chunk in the file; length 1 byte .. a power of two of chunks.
    static QByteArray subtreeCv(QByteArrayView data, quint64 chunk);
    static QByteArray parentCv(QByteArrayView left, QByteArrayView right);
    static QByteArray parentRoot(QByteArrayView left, QByteArrayView right);
private:
    struct Priv;
    std::unique_ptr<Priv> d;
};

} // namespace mx::hash
