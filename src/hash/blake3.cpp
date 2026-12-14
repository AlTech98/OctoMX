// SPDX-License-Identifier: GPL-3.0-or-later
#include "mxhash/blake3.h"

#include "blake3/blake3.h"
extern "C" {
#include "blake3/blake3_impl.h"
}
#include <cstring>

namespace mx::hash {

struct Blake3::Priv { blake3_hasher h; };

Blake3::Blake3() : d(new Priv) { reset(); }
Blake3::~Blake3() = default;
void Blake3::reset() { blake3_hasher_init(&d->h); }
void Blake3::add(QByteArrayView data) { blake3_hasher_update(&d->h, data.data(), size_t(data.size())); }

QByteArray Blake3::finish() const
{
    QByteArray out(kSize, Qt::Uninitialized);
    blake3_hasher_finalize(&d->h, reinterpret_cast<uint8_t *>(out.data()), kSize);
    return out;
}

QByteArray Blake3::hash(QByteArrayView data)
{
    Blake3 b;
    b.add(data);
    return b.finish();
}

QByteArray Blake3::deriveKey(QByteArrayView context, QByteArrayView data, int outLen)
{
    blake3_hasher h;
    blake3_hasher_init_derive_key_raw(&h, context.data(), size_t(context.size()));
    blake3_hasher_update(&h, data.data(), size_t(data.size()));
    QByteArray out(qMax(0, outLen), Qt::Uninitialized);
    blake3_hasher_finalize(&h, reinterpret_cast<uint8_t *>(out.data()), size_t(out.size()));
    return out;
}

QByteArray Blake3::keyedStream(QByteArrayView key, int outLen)
{
    if (key.size() != BLAKE3_KEY_LEN) return {};
    blake3_hasher h;
    blake3_hasher_init_keyed(&h, reinterpret_cast<const uint8_t *>(key.data()));
    QByteArray out(qMax(0, outLen), Qt::Uninitialized);
    blake3_hasher_finalize(&h, reinterpret_cast<uint8_t *>(out.data()), size_t(out.size()));
    return out;
}

namespace {

void chunkCv(const uint8_t *in, size_t len, uint64_t counter, uint8_t out[32])
{
    uint32_t cv[8];
    std::memcpy(cv, IV, sizeof cv);
    size_t pos = 0;
    for (;;) {
        const size_t n = qMin<size_t>(BLAKE3_BLOCK_LEN, len - pos);
        uint8_t block[BLAKE3_BLOCK_LEN] = {};
        if (n) std::memcpy(block, in + pos, n);
        uint8_t flags = pos == 0 ? CHUNK_START : 0;
        const bool last = pos + n >= len;
        if (last) flags |= CHUNK_END;
        blake3_compress_in_place(cv, block, uint8_t(n), counter, flags);
        pos += n;
        if (last) break;
    }
    store_cv_words(out, cv);
}

void parent(const uint8_t block[BLAKE3_BLOCK_LEN], uint8_t flags, uint8_t out[32])
{
    uint32_t cv[8];
    std::memcpy(cv, IV, sizeof cv);
    blake3_compress_in_place(cv, block, BLAKE3_BLOCK_LEN, 0, uint8_t(PARENT | flags));
    store_cv_words(out, cv);
}

void subtree(const uint8_t *in, size_t len, uint64_t counter, uint8_t out[32])
{
    if (len <= BLAKE3_CHUNK_LEN) {
        chunkCv(in, len, counter, out);
        return;
    }
    size_t left = BLAKE3_CHUNK_LEN;                    // the largest power of two below len
    while (left * 2 < len) left *= 2;
    uint8_t both[BLAKE3_BLOCK_LEN];
    subtree(in, left, counter, both);
    subtree(in + left, len - left, counter + left / BLAKE3_CHUNK_LEN, both + BLAKE3_OUT_LEN);
    parent(both, 0, out);
}

QByteArray parentOf(QByteArrayView l, QByteArrayView r, uint8_t flags)
{
    if (l.size() != BLAKE3_OUT_LEN || r.size() != BLAKE3_OUT_LEN) return {};
    uint8_t both[BLAKE3_BLOCK_LEN];
    std::memcpy(both, l.data(), BLAKE3_OUT_LEN);
    std::memcpy(both + BLAKE3_OUT_LEN, r.data(), BLAKE3_OUT_LEN);
    QByteArray out(BLAKE3_OUT_LEN, Qt::Uninitialized);
    parent(both, flags, reinterpret_cast<uint8_t *>(out.data()));
    return out;
}

} // namespace

QByteArray Blake3::subtreeCv(QByteArrayView data, quint64 chunk)
{
    QByteArray out(BLAKE3_OUT_LEN, Qt::Uninitialized);
    subtree(reinterpret_cast<const uint8_t *>(data.data()), size_t(data.size()), chunk,
            reinterpret_cast<uint8_t *>(out.data()));
    return out;
}

QByteArray Blake3::parentCv(QByteArrayView l, QByteArrayView r) { return parentOf(l, r, 0); }
QByteArray Blake3::parentRoot(QByteArrayView l, QByteArrayView r) { return parentOf(l, r, ROOT); }

} // namespace mx::hash
