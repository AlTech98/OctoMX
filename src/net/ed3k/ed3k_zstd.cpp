// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_zstd.h"

#include <QtCore/QList>
#include <QtCore/QtAlgorithms>
#include <QtCore/QtEndian>
#include <cstring>

namespace mx::ed3k {

namespace {

// XXH64 with seed 0, of which a zstd frame's checksum is the low 4 bytes (RFC 8878 3.1.1)
quint64 xxh64(QByteArrayView d)
{
    constexpr quint64 p1 = 11400714785074694791ULL, p2 = 14029467366897019727ULL, p3 = 1609587929392839161ULL,
                      p4 = 9650029242287828579ULL, p5 = 2870177450012600261ULL;
    const auto rotl = [](quint64 x, int r) { return (x << r) | (x >> (64 - r)); };
    const auto round = [&](quint64 acc, quint64 in) { return rotl(acc + in * p2, 31) * p1; };
    const auto rd64 = [&](qsizetype i) { return qFromLittleEndian<quint64>(d.data() + i); };
    const auto rd32 = [&](qsizetype i) { return quint64(qFromLittleEndian<quint32>(d.data() + i)); };
    const qsizetype n = d.size();
    qsizetype i = 0;
    quint64 h;
    if (n >= 32) {
        quint64 v[4] = {p1 + p2, p2, 0, 0 - p1};
        for (; i + 32 <= n; i += 32)
            for (int k = 0; k < 4; ++k) v[k] = round(v[k], rd64(i + 8 * k));
        h = rotl(v[0], 1) + rotl(v[1], 7) + rotl(v[2], 12) + rotl(v[3], 18);
        for (quint64 x : v) h = (h ^ round(0, x)) * p1 + p4;
    } else {
        h = p5;
    }
    h += quint64(n);
    for (; i + 8 <= n; i += 8) h = rotl(h ^ round(0, rd64(i)), 27) * p1 + p4;
    if (i + 4 <= n) {
        h = rotl(h ^ (rd32(i) * p1), 23) * p2 + p3;
        i += 4;
    }
    for (; i < n; ++i) h = rotl(h ^ (quint64(quint8(d[i])) * p5), 11) * p1;
    h ^= h >> 33;
    h *= p2;
    h ^= h >> 29;
    h *= p3;
    h ^= h >> 32;
    return h;
}


int highBit(quint32 v) { return 31 - int(qCountLeadingZeroBits(v)); }   // v > 0

// Bits read from the end of a stream to its start. Reading past the start gives zeros and is seen in pos.
struct BackBits {
    QByteArrayView b;
    qint64 pos = 0;
    bool init(QByteArrayView v)
    {
        b = v;
        if (v.isEmpty() || v.back() == 0) return false;
        pos = (v.size() - 1) * 8 + highBit(quint8(v.back()));
        return true;
    }
    quint32 peek(int n) const                                // n <= 32
    {
        quint64 r = 0;
        const qint64 from = pos - n;
        const qint64 first = from >> 3;                      // rounds down, also for negative values
        for (int i = 0; i < 5; ++i) {
            const qint64 k = first + i;
            if (k >= 0 && k < b.size()) r |= quint64(quint8(b[k])) << (8 * i);
        }
        r >>= from - first * 8;
        return quint32(r & ((quint64(1) << n) - 1));
    }
    quint32 read(int n)
    {
        const quint32 v = n ? peek(n) : 0;
        pos -= n;
        return v;
    }
};

struct FseEntry { quint8 sym = 0, bits = 0; quint16 base = 0; };
struct FseTable { int log = -1; QList<FseEntry> t; };       // log < 0: none yet

void fseBuild(const QList<int> &norm, int log, FseTable *out)
{
    const int size = 1 << log;
    out->log = log;
    out->t = QList<FseEntry>(size);
    QList<int> next(norm.size());
    int high = size;
    for (int s = 0; s < norm.size(); ++s) {
        if (norm[s] == -1) {
            out->t[--high].sym = quint8(s);
            next[s] = 1;
        } else {
            next[s] = norm[s];
        }
    }
    const int step = (size >> 1) + (size >> 3) + 3;
    int p = 0;
    for (int s = 0; s < norm.size(); ++s) {
        for (int i = 0; i < norm[s]; ++i) {
            out->t[p].sym = quint8(s);
            do p = (p + step) & (size - 1);
            while (p >= high && high > 0);
        }
    }
    for (FseEntry &e : out->t) {
        const int x = next[e.sym]++;
        e.bits = quint8(log - highBit(quint32(x)));
        e.base = quint16((x << e.bits) - size);
    }
}

// a table description at the start of b; returns the bytes used, 0 = invalid
int fseRead(QByteArrayView b, int maxLog, int maxSym, FseTable *out)
{
    qint64 bit = 0;
    const auto bits = [&](int n) {
        quint32 v = 0;
        for (int i = 0; i < n; ++i, ++bit)
            if ((bit >> 3) < b.size() && (quint8(b[bit >> 3]) >> (bit & 7) & 1)) v |= 1u << i;
        return v;
    };
    const int log = int(bits(4)) + 5;
    if (log > maxLog) return 0;
    int left = 1 << log;
    QList<int> norm;
    while (left > 0) {
        if (norm.size() > maxSym || (bit >> 3) >= b.size()) return 0;
        // a value 0 .. left + 1: the small ones take one bit less
        const int width = highBit(quint32(left + 1)) + 1;
        const quint32 shortOnes = (1u << width) - 1 - quint32(left + 1);
        quint32 v = bits(width - 1);
        if (v >= shortOnes) {
            if (bits(1)) v += (1u << (width - 1)) - shortOnes;
        }
        const int p = int(v) - 1;
        left -= p < 0 ? 1 : p;
        norm.append(p);
        if (p == 0) {
            for (quint32 again = 3; again == 3;) {
                again = bits(2);
                for (quint32 i = 0; i < again; ++i) norm.append(0);
                if (norm.size() > maxSym + 1 || (bit >> 3) > b.size()) return 0;
            }
        }
    }
    const qint64 used = (bit + 7) >> 3;
    if (left != 0 || norm.size() > maxSym + 1 || used > b.size()) return 0;
    fseBuild(norm, log, out);
    return int(used);
}

struct HufEntry { quint8 sym = 0, bits = 0; };
struct HufTable { int log = 0; QList<HufEntry> t; };        // log 0: none yet

int hufRead(QByteArrayView b, HufTable *out)                 // bytes used, 0 = invalid
{
    if (b.isEmpty()) return 0;
    const int head = quint8(b[0]);
    QList<int> w;
    int used = 0;
    if (head >= 128) {
        const int n = head - 127;
        used = 1 + (n + 1) / 2;
        if (b.size() < used) return 0;
        for (int i = 0; i < n; ++i) w.append(i & 1 ? quint8(b[1 + i / 2]) & 15 : quint8(b[1 + i / 2]) >> 4);
    } else {
        used = 1 + head;
        if (b.size() < used) return 0;
        const QByteArrayView d = b.sliced(1, head);
        FseTable f;
        const int n = fseRead(d, 6, 255, &f);
        BackBits r;
        if (n == 0 || !r.init(d.sliced(n))) return 0;
        quint32 s[2];
        s[0] = r.read(f.log);
        s[1] = r.read(f.log);
        if (r.pos < 0) return 0;
        for (int i = 0;; i ^= 1) {
            const FseEntry e = f.t[s[i]];
            w.append(e.sym);
            s[i] = e.base + r.read(e.bits);
            if (r.pos < 0) {                                 // this update was not there: the other state ends it
                w.append(f.t[s[i ^ 1]].sym);
                break;
            }
            if (w.size() > 254) return 0;
        }
    }
    quint32 sum = 0;
    for (int x : std::as_const(w)) {
        if (x > 11) return 0;
        if (x) sum += 1u << (x - 1);
    }
    if (sum == 0 || w.size() > 255) return 0;
    const int log = highBit(sum) + 1;
    const quint32 rest = (1u << log) - sum;
    if (log > 11 || (rest & (rest - 1))) return 0;
    w.append(highBit(rest) + 1);                             // the last weight is not written
    out->log = log;
    out->t = QList<HufEntry>(1 << log);
    int p = 0;
    for (int weight = 1; weight <= log; ++weight)
        for (int s = 0; s < w.size(); ++s)
            if (w[s] == weight)
                for (int i = 0; i < 1 << (weight - 1); ++i) out->t[p++] = {quint8(s), quint8(log + 1 - weight)};
    return used;
}

bool hufStream(const HufTable &h, QByteArrayView b, qint64 n, QByteArray *out)
{
    BackBits r;
    if (!r.init(b)) return false;
    for (qint64 i = 0; i < n; ++i) {
        const HufEntry e = h.t[r.peek(h.log)];
        out->append(char(e.sym));
        r.pos -= e.bits;
        if (r.pos < 0) return false;
    }
    return r.pos == 0;
}

struct Decoder {
    qint64 maxOut = 0, window = 0;
    qint64 blockMax = 128 * 1024;                            // min(window, 128 KiB), RFC 8878 3.1.1.2.4 (third audit)
    QByteArray out;
    HufTable huf;
    FseTable tables[3];                                      // literal length, offset, match length
    quint32 rep[3] = {1, 4, 8};

    int literals(QByteArrayView b, QByteArray *lit);
    bool sequences(QByteArrayView b, const QByteArray &lit);
    bool block(QByteArrayView b)
    {
        QByteArray lit;
        const int n = literals(b, &lit);
        return n > 0 && sequences(b.sliced(n), lit);
    }
};

int Decoder::literals(QByteArrayView b, QByteArray *lit)
{
    if (b.isEmpty()) return 0;
    const int type = quint8(b[0]) & 3, sf = quint8(b[0]) >> 2 & 3;
    const auto le = [&](int n) {
        quint64 v = 0;
        for (int i = 0; i < n; ++i) v |= quint64(quint8(b[i])) << (8 * i);
        return v;
    };
    if (type < 2) {                                          // raw, one repeated byte
        const int head = sf == 1 ? 2 : sf == 3 ? 3 : 1;
        if (b.size() < head) return 0;
        const qint64 size = qint64(le(head) >> (head == 1 ? 3 : 4));
        if (size > blockMax) return 0;
        const qint64 in = type == 0 ? size : 1;
        if (b.size() - head < in) return 0;
        *lit = type == 0 ? b.sliced(head, in).toByteArray() : QByteArray(size, b[head]);
        return head + int(in);
    }
    const int head = sf < 2 ? 3 : sf + 2, width = sf < 2 ? 10 : sf == 2 ? 14 : 18;
    if (b.size() < head) return 0;
    const quint64 v = le(head) >> 4;
    const qint64 size = qint64(v & ((1u << width) - 1)), in = qint64(v >> width & ((1u << width) - 1));
    if (size > blockMax || in > b.size() - head) return 0;
    QByteArrayView d = b.sliced(head, in);
    if (type == 2) {
        const int n = hufRead(d, &huf);
        if (n == 0) return 0;
        d = d.sliced(n);
    } else if (huf.log == 0) {
        return 0;
    }
    lit->reserve(size);
    if (sf == 0) return hufStream(huf, d, size, lit) ? head + int(in) : 0;
    if (d.size() < 6 || size < 6) return 0;
    const auto u16 = [&](int i) { return qint64(quint8(d[i]) | quint8(d[i + 1]) << 8); };
    const qint64 part = (size + 3) / 4;
    qint64 at = 6, done = 0;
    for (int i = 0; i < 4; ++i) {
        const qint64 len = i < 3 ? u16(2 * i) : d.size() - at;
        const qint64 n = i < 3 ? part : size - done;
        if (len <= 0 || at + len > d.size() || n < 0 || !hufStream(huf, d.sliced(at, len), n, lit)) return 0;
        at += len;
        done += n;
    }
    return head + int(in);
}

const quint32 kLlBase[36] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 28, 32, 40, 48, 64,
                             128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
const quint8 kLlBits[36] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 6,
                            7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
const quint32 kMlBase[21] = {35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771,
                             65539};                         // codes 32 to 52; below: code + 3
const quint8 kMlBits[21] = {1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

const QList<int> &predefined(int kind)
{
    static const QList<int> ll = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1,
                                  1, 1, -1, -1, -1, -1};
    static const QList<int> of = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};
    static const QList<int> ml = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
    return kind == 0 ? ll : kind == 1 ? of : ml;
}

bool Decoder::sequences(QByteArrayView b, const QByteArray &lit)
{
    const qint64 start = out.size();
    const auto put = [&](const char *p, qint64 n) {
        if (out.size() + n > maxOut || out.size() - start + n > blockMax) return false;
        out.append(p, n);
        return true;
    };
    if (b.isEmpty()) return false;
    int at = 1, count = quint8(b[0]);
    if (count >= 128) {
        const int more = count == 255 ? 2 : 1;
        if (b.size() < 1 + more) return false;
        count = more == 2 ? quint8(b[1]) + (quint8(b[2]) << 8) + 0x7f00 : ((count - 128) << 8) + quint8(b[1]);
        at += more;
    }
    if (count == 0) return b.size() == at && put(lit.constData(), lit.size());
    if (b.size() <= at) return false;
    const int modes = quint8(b[at++]);
    if (modes & 3) return false;
    static const int maxLog[3] = {9, 8, 9}, maxSym[3] = {35, 31, 52}, preLog[3] = {6, 5, 6};
    for (int k = 0; k < 3; ++k) {
        switch (modes >> (6 - 2 * k) & 3) {
        case 0:
            fseBuild(predefined(k), preLog[k], &tables[k]);
            break;
        case 1:
            if (at >= b.size() || quint8(b[at]) > maxSym[k]) return false;
            tables[k].log = 0;
            tables[k].t = {FseEntry{quint8(b[at++]), 0, 0}};
            break;
        case 2: {
            const int n = fseRead(b.sliced(at), maxLog[k], maxSym[k], &tables[k]);
            if (n == 0) return false;
            at += n;
            break;
        }
        case 3:
            if (tables[k].log < 0) return false;
            break;
        }
    }
    BackBits r;
    if (!r.init(b.sliced(at))) return false;
    quint32 s[3];
    for (int k = 0; k < 3; ++k) s[k] = r.read(tables[k].log);
    qint64 litPos = 0;
    for (int i = 0; i < count; ++i) {
        const FseEntry e[3] = {tables[0].t[s[0]], tables[1].t[s[1]], tables[2].t[s[2]]};
        if (e[1].sym > 31) return false;
        const quint64 ofValue = (quint64(1) << e[1].sym) + r.read(e[1].sym);
        const int mc = e[2].sym;
        const qint64 ml = mc < 32 ? mc + 3 : kMlBase[mc - 32] + r.read(kMlBits[mc - 32]);
        const qint64 ll = kLlBase[e[0].sym] + r.read(kLlBits[e[0].sym]);
        if (r.pos < 0) return false;
        if (i + 1 < count) {
            s[0] = e[0].base + r.read(e[0].bits);
            s[2] = e[2].base + r.read(e[2].bits);
            s[1] = e[1].base + r.read(e[1].bits);
            if (r.pos < 0) return false;
        }
        quint64 offset = 0;
        if (ofValue > 3) {
            offset = ofValue - 3;
            rep[2] = rep[1]; rep[1] = rep[0]; rep[0] = quint32(offset);
        } else {
            const int idx = int(ofValue) - 1 + (ll == 0 ? 1 : 0);
            offset = idx < 3 ? rep[idx] : quint64(rep[0]) - 1;
            if (idx >= 2) rep[2] = rep[1];
            if (idx >= 1) { rep[1] = rep[0]; rep[0] = quint32(offset); }
        }
        if (litPos + ll > lit.size() || !put(lit.constData() + litPos, ll)) return false;
        litPos += ll;
        if (offset == 0 || offset > quint64(out.size()) || qint64(offset) > window || out.size() + ml > maxOut
            || out.size() - start + ml > blockMax)
            return false;
        const qint64 to = out.size();
        out.resize(to + ml);
        char *d = out.data() + to;
        const char *f = d - offset;
        for (qint64 j = 0; j < ml; ++j) d[j] = f[j];         // may overlap: byte by byte
    }
    return r.pos == 0 && put(lit.constData() + litPos, lit.size() - litPos);
}

} // namespace

qint64 zstdDictionaryId(QByteArrayView in)
{
    if (in.isEmpty()) return -1;
    const int d = quint8(in[0]);
    const int dictLen = (d & 3) == 3 ? 4 : d & 3;
    const qint64 at = (d & 0x20) ? 1 : 2;
    if (in.size() < at + dictLen) return -1;
    qint64 id = 0;
    for (int i = 0; i < dictLen; ++i) id |= qint64(quint8(in[at + i])) << (8 * i);
    return id;
}

QByteArray zstdEncodeRuns(QByteArrayView in)
{
    constexpr qint64 kMaxBlock = 128 * 1024, kRun = 32;
    struct Part { int type; qint64 at, n; };
    QList<Part> parts;
    const auto add = [&](int type, qint64 at, qint64 n) {
        for (qint64 done = 0; done < n;) {
            const qint64 take = qMin(kMaxBlock, n - done);
            parts << Part{type, at + done, take};
            done += take;
        }
    };
    qint64 raw = 0;
    for (qint64 i = 0; i < in.size();) {
        qint64 r = 1;
        while (i + r < in.size() && in[i + r] == in[i]) ++r;
        if (r >= kRun) {
            add(0, raw, i - raw);
            add(1, i, r);
            raw = i + r;
        }
        i += r;
    }
    add(0, raw, in.size() - raw);
    QByteArray out;
    out.append(char(0x00));                            // no single segment, no content size, no checksum, no dictionary
    out.append(char(10 << 3));                         // window 1 MiB
    if (parts.isEmpty()) parts << Part{0, 0, 0};
    for (qsizetype p = 0; p < parts.size(); ++p) {
        const Part &x = parts[p];
        const quint32 h = quint32(x.n) << 3 | quint32(x.type) << 1 | quint32(p == parts.size() - 1);
        out.append(char(h & 0xff));
        out.append(char(h >> 8 & 0xff));
        out.append(char(h >> 16 & 0xff));
        if (x.type == 1) out.append(in[x.at]);
        else out.append(in.sliced(x.at, x.n));
    }
    return out;
}

bool zstdDecode(QByteArrayView in, qint64 maxOut, QByteArray *result)
{
    if (in.isEmpty()) return false;
    const int d = quint8(in[0]);
    const bool single = d & 0x20, checksum = d & 4;
    if (d & 8) return false;
    const int dictLen = (d & 3) == 3 ? 4 : d & 3;
    const int sizeLen = d >> 6 ? 1 << (d >> 6) : single ? 1 : 0;
    qint64 at = 1;
    if (in.size() < at + (single ? 0 : 1) + dictLen + sizeLen) return false;
    Decoder z;
    z.maxOut = maxOut;
    if (!single) {
        const int w = quint8(in[at++]);
        const quint64 base = quint64(1) << (10 + (w >> 3));
        const quint64 window = base + base / 8 * quint64(w & 7);
        if (window > 1024 * 1024) return false;
        z.window = qint64(window);
    }
    for (int i = 0; i < dictLen; ++i)
        if (in[at++] != 0) return false;                     // a dictionary: we announce none
    quint64 size = 0;
    for (int i = 0; i < sizeLen; ++i) size |= quint64(quint8(in[at++])) << (8 * i);
    if (sizeLen == 2) size += 256;
    if (sizeLen && size > quint64(maxOut)) return false;
    if (single) {
        if (size > 1024 * 1024) return false;
        z.window = qint64(size);
    }
    z.blockMax = qMin<qint64>(128 * 1024, z.window);
    for (bool last = false; !last;) {
        if (in.size() - at < 3) return false;
        const quint32 h = quint8(in[at]) | quint32(quint8(in[at + 1])) << 8 | quint32(quint8(in[at + 2])) << 16;
        at += 3;
        last = h & 1;
        const int type = h >> 1 & 3;
        const qint64 n = h >> 3;
        const qint64 take = type == 1 ? 1 : n;
        if (n > z.blockMax || type == 3 || in.size() - at < take) return false;
        if (type < 2 && z.out.size() + n > maxOut) return false;
        if (type == 0) z.out.append(in.sliced(at, n));
        else if (type == 1) z.out.append(QByteArray(n, in[at]));
        else if (!z.block(in.sliced(at, n))) return false;
        at += take;
    }
    if (in.size() - at != (checksum ? 4 : 0) || (sizeLen && quint64(z.out.size()) != size)) return false;
    // the checksum: the low 4 bytes of XXH64 (seed 0) of the output, little-endian (5.3, RFC 8878 3.1.1)
    if (checksum && qFromLittleEndian<quint32>(in.data() + at) != quint32(xxh64(z.out))) return false;
    *result = z.out;
    return true;
}

} // namespace mx::ed3k
