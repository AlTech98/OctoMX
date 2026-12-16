// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [net-611]: what a withheld incomplete file holds, told by a few samples of it (see withheld_samples.h).
#include "core/engine/withheld_samples.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>

#include <algorithm>
#include <cstring>

namespace mx::engine {

QVariantMap FileGaps::toVariant() const
{
    if (!known) return {};
    const auto list = [](const ByteRanges &r) {
        QVariantList l;
        for (const auto &x : r) l << QVariant(QVariantList{x.first, x.second});
        return l;
    };
    return QVariantMap{{QStringLiteral("missing"), list(missing)}, {QStringLiteral("have"), list(have)}};
}

FileGaps FileGaps::fromVariant(const QVariantMap &m)
{
    FileGaps g;
    if (m.isEmpty()) return g;
    const auto read = [](const QVariant &v) {
        ByteRanges r;
        for (const QVariant &x : v.toList()) {
            const QVariantList p = x.toList();
            if (p.size() == 2 && p.at(0).toLongLong() >= 0 && p.at(1).toLongLong() > 0) r << qMakePair(p.at(0).toLongLong(), p.at(1).toLongLong());
        }
        return r;
    };
    g.missing = read(m.value(QStringLiteral("missing")));
    g.have = read(m.value(QStringLiteral("have")));
    g.known = true;
    return g;
}

QVariantList samplesToVariant(const ContentSamples &s)
{
    QVariantList l;
    for (const ContentSample &x : s)
        l << QVariant(QVariantList{int(x.kind), x.offset, x.length, QString::fromLatin1(x.digest.toHex())});
    return l;
}

ContentSamples samplesFromVariant(const QVariantList &l)
{
    ContentSamples out;
    for (const QVariant &v : l) {
        const QVariantList p = v.toList();
        if (p.size() != 4) continue;
        ContentSample s;
        const int k = p.at(0).toInt();
        if (k < ContentSample::Missing || k > ContentSample::Spread) continue;
        s.kind = ContentSample::Kind(k);
        s.offset = p.at(1).toLongLong();
        s.length = p.at(2).toInt();
        s.digest = QByteArray::fromHex(p.at(3).toString().toLatin1());
        if (s.offset < 0 || s.length <= 0 || s.length > kSampleBlock || (!s.digest.isEmpty() && s.digest.size() != 8)) continue;
        out << s;
    }
    return out;
}

namespace {
// up to n blocks spread evenly over the bytes of `ranges` (each inside its range, 4 KiB aligned in the file where the
// range allows), in the order of the file, none twice
void spreadOver(const ByteRanges &ranges, int n, ContentSample::Kind kind, ContentSamples *out)
{
    qint64 total = 0;
    for (const auto &r : ranges) total += qMax<qint64>(0, r.second);
    if (total <= 0 || n <= 0) return;
    ContentSamples mine;
    for (int k = 0; k < n; ++k) {
        qint64 target = (2 * qint64(k) + 1) * total / (2 * qint64(n));   // the middle of the k-th of n equal parts
        for (const auto &r : ranges) {
            if (r.second <= 0) continue;
            if (target >= r.second) {
                target -= r.second;
                continue;
            }
            const qint64 end = r.first + r.second;
            qint64 start = (r.first + target) / kSampleBlock * kSampleBlock;
            start = qBound(r.first, start, end - 1);
            ContentSample s;
            s.kind = kind;
            s.offset = start;
            s.length = int(qMin<qint64>(kSampleBlock, end - start));
            bool twice = false;
            for (const ContentSample &o : std::as_const(mine)) twice = twice || o.offset == s.offset;
            if (!twice) mine << s;
            break;
        }
    }
    *out << mine;
}

QByteArray digestOf(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).left(8);
}

bool sameStamp(const SampleStamp &a, const SampleStamp &b)
{
    return a.size == b.size && a.mtimeMs == b.mtimeMs && a.id.known && b.id.known && a.id.volume == b.id.volume && a.id.id == b.id.id
           && a.id.birth == b.id.birth && a.id.changed == b.id.changed;
}

// reads the blocks of `places` (digest of each; empty past the end). False: the file is not a plain file, cannot be
// read, or changed while it was read
bool readPlaces(const QString &path, ContentSamples *places, QList<bool> *zeros, SampleStamp *stamp)
{
    const SampleStamp before = sampleStampOf(path);
    if (!before.id.known) return false;   // not there, a link, not a plain file
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return false;
    if (zeros) zeros->clear();
    for (ContentSample &s : *places) {
        QByteArray buf;
        if (s.offset + s.length <= before.size && f.seek(s.offset)) buf = f.read(s.length);
        if (buf.size() == s.length) {
            s.digest = digestOf(buf);
            if (zeros) zeros->append(buf.count('\0') == buf.size());
        } else {
            if (s.offset + s.length <= before.size) return false;   // a read error
            s.digest.clear();
            if (zeros) zeros->append(true);   // past the end: nothing written there
        }
    }
    f.close();
    const SampleStamp after = sampleStampOf(path);
    if (!sameStamp(before, after)) return false;
    if (stamp) *stamp = after;
    return true;
}
} // namespace

ContentSamples samplePlaces(qint64 size, const FileGaps &gaps)
{
    ContentSamples out;
    if (gaps.known && !gaps.missing.isEmpty()) {
        spreadOver(gaps.missing, kMissingSamples, ContentSample::Missing, &out);
        spreadOver(gaps.have, kHaveSamples, ContentSample::Have, &out);
    } else if (size > 0) {
        spreadOver(ByteRanges{qMakePair(qint64(0), size)}, kSpreadSamples, ContentSample::Spread, &out);
    }
    return out;
}

SampleStamp sampleStampOf(const QString &path)
{
    SampleStamp s;
    s.id = mx::fileIdentityOf(path);
    if (!s.id.known) return s;
    const QFileInfo fi(path);
    s.size = s.id.size;
    s.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    return s;
}

bool takeSamples(const QString &path, const FileGaps &gaps, ContentSamples *out, SampleStamp *stamp)
{
    const SampleStamp first = sampleStampOf(path);
    if (!first.id.known) return false;
    ContentSamples places = samplePlaces(first.size, gaps);
    QList<bool> zeros;
    if (!readPlaces(path, &places, &zeros, stamp)) return false;
    ContentSamples kept;
    int missing = 0;
    for (int i = 0; i < places.size(); ++i) {
        if (places.at(i).kind == ContentSample::Missing) {
            if (!zeros.value(i)) continue;   // data at a place the torrent did not have: a piece received in part
            ++missing;
        }
        kept << places.at(i);
    }
    if (missing == 0 && gaps.known && !gaps.missing.isEmpty()) {   // every missing place holds data: spread blocks instead
        places = samplePlaces(first.size, FileGaps{});
        if (!readPlaces(path, &places, nullptr, stamp)) return false;
        kept = places;
    }
    *out = kept;
    return true;
}

SampleVerdict compareSamples(const QString &path, const ContentSamples &noted, SampleStamp *now)
{
    ContentSamples current = noted;
    if (!readPlaces(path, &current, nullptr, now)) return SampleVerdict::NotRead;
    bool anyMissing = false, allFilled = true, other = false;
    for (int i = 0; i < noted.size(); ++i) {
        const ContentSample &was = noted.at(i), &is = current.at(i);
        if (was.kind == ContentSample::Missing) {
            anyMissing = true;
            if (is.digest.isEmpty() || is.digest == was.digest) allFilled = false;
        } else if (is.digest != was.digest) {
            other = true;
        }
    }
    if (other) return SampleVerdict::Other;
    if (anyMissing && allFilled) return SampleVerdict::Filled;
    return SampleVerdict::Same;
}

bool missingPlacesFilled(const QString &path, const FileGaps &gaps, const SampleStamp &expected, const std::atomic<bool> *stop)
{
    if (!gaps.known || gaps.missing.isEmpty()) return false;
    const SampleStamp before = sampleStampOf(path);
    if (!sameStamp(before, expected)) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return false;
    for (const auto &r : gaps.missing) {
        const qint64 end = r.first + r.second;
        if (end > before.size) return false;   // a missing place past its end: not filled
        qint64 at = r.first;
        while (at < end) {
            if (stop && stop->load()) return false;
            const qint64 next = qMin(end, (at / kSampleBlock + 1) * kSampleBlock);
            if (!f.seek(at)) return false;
            const QByteArray buf = f.read(next - at);
            if (buf.size() != next - at) return false;
            // a block of zeros: not written there (a short piece at either end of a range only when it is the whole range:
            // a few bytes of zeros are common in real data)
            if (buf.count('\0') == buf.size() && (buf.size() >= 512 || next - at == r.second)) return false;
            at = next;
        }
    }
    f.close();
    return sameStamp(before, sampleStampOf(path));
}

bool contentIsCutCopy(const QString &copy, const QString &source, const SampleStamp &expected, const std::atomic<bool> *stop)
{
    const SampleStamp before = sampleStampOf(copy);
    if (!sameStamp(before, expected)) return false;
    QFile c(copy), s(source);
    if (QFileInfo(source).isSymLink() || !c.open(QIODevice::ReadOnly) || !s.open(QIODevice::ReadOnly)) return false;
    if (s.size() != before.size) return false;
    constexpr qint64 kChunk = 1024 * 1024;
    const QByteArray zeros(kSampleBlock, '\0');
    for (qint64 at = 0; at < before.size; at += kChunk) {
        if (stop && stop->load()) return false;
        const qint64 n = qMin(kChunk, before.size - at);
        const QByteArray a = c.read(n), b = s.read(n);
        if (a.size() != n || b.size() != n) return false;
        for (qint64 o = 0; o < n; o += kSampleBlock) {
            const qint64 len = qMin<qint64>(kSampleBlock, n - o);
            const char *pa = a.constData() + o;
            if (std::memcmp(pa, b.constData() + o, size_t(len)) != 0 && std::memcmp(pa, zeros.constData(), size_t(len)) != 0)
                return false;   // neither the source's bytes nor zeros: not a copy of it
        }
    }
    c.close();
    return sameStamp(before, sampleStampOf(copy));
}

const char *verdictName(SampleVerdict v)
{
    switch (v) {
    case SampleVerdict::Same: return "the same";
    case SampleVerdict::Filled: return "its missing places filled";
    case SampleVerdict::Other: return "another content";
    case SampleVerdict::NotRead: return "not read";
    }
    return "?";
}

} // namespace mx::engine
