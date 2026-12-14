// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_wire.h"

#include <QtCore/QStringView>
#include <QtCore/QUtf8StringView>

#include "ed3k_base.h"
#include "ed3k_words.h"
#include "ed3k_zstd.h"

namespace mx::ed3k {

// ---------------------------------------------------------------- protobuf
void PbWriter::varint(QByteArray *b, quint64 v)
{
    while (v >= 0x80) {
        b->append(char(0x80 | (v & 0x7f)));
        v >>= 7;
    }
    b->append(char(v));
}

void PbWriter::always(int field, quint64 v)
{
    varint(&out, quint64(field) << 3);
    varint(&out, v);
}

void PbWriter::fixed64(int field, quint64 v)
{
    if (!v) return;
    varint(&out, quint64(field) << 3 | 1);
    for (int i = 0; i < 8; ++i) out.append(char(v >> (8 * i)));
}

void PbWriter::alwaysBytes(int field, QByteArrayView v)
{
    varint(&out, quint64(field) << 3 | 2);
    varint(&out, quint64(v.size()));
    out.append(v);
}

void PbWriter::packed(int field, const QList<quint64> &v)
{
    if (v.isEmpty()) return;
    QByteArray b;
    for (quint64 x : v) varint(&b, x);
    bytes(field, b);
}

int PbReader::varint(QByteArrayView b, quint64 *v)
{
    *v = 0;
    for (int i = 0; i < 10; ++i) {
        if (i >= b.size()) return 0;
        *v |= quint64(quint8(b[i]) & 0x7f) << (7 * i);
        if (!(quint8(b[i]) & 0x80)) return i + 1;
    }
    return -1;
}

bool PbReader::next()
{
again:
    if (!m_ok || m_pos >= m_b.size()) return false;
    quint64 tag = 0;
    const int n = varint(m_b.sliced(m_pos), &tag);
    if (n <= 0 || (tag >> 3) == 0 || (tag >> 3) > 0x1fffffff) return fail();
    m_pos += n;
    m_field = int(tag >> 3);
    m_type = int(tag & 7);
    m_view = {};
    m_num = 0;
    const QByteArrayView rest = m_b.sliced(m_pos);
    switch (m_type) {
    case 0: {
        const int k = varint(rest, &m_num);
        if (k <= 0) return fail();
        m_pos += k;
        return true;
    }
    case 1:
        if (rest.size() < 8) return fail();
        for (int i = 0; i < 8; ++i) m_num |= quint64(quint8(rest[i])) << (8 * i);
        m_pos += 8;
        return true;
    case 2: {
        quint64 len = 0;
        const int k = varint(rest, &len);
        if (k <= 0 || len > quint64(rest.size() - k)) return fail();
        m_view = rest.sliced(k, qsizetype(len));
        m_pos += k + qsizetype(len);
        return true;
    }
    case 3:                                       // a group: unknown to every message here, skipped
        if (!skipGroup(m_field)) return false;
        goto again;                               // no recursion: a message can hold very many
    case 5:
        if (rest.size() < 4) return fail();
        m_pos += 4;
        return true;
    default:
        return fail();
    }
}

bool PbReader::skipGroup(int field)
{
    QList<int> open{field};
    while (!open.isEmpty()) {
        quint64 tag = 0, v = 0;
        const int n = varint(m_b.sliced(m_pos), &tag);
        if (n <= 0 || (tag >> 3) == 0 || open.size() > 16) return fail();
        m_pos += n;
        const QByteArrayView rest = m_b.sliced(m_pos);
        qint64 skip = 0;
        switch (tag & 7) {
        case 0: skip = varint(rest, &v); if (skip <= 0) return fail(); break;
        case 1: skip = 8; break;
        case 2: {
            const int k = varint(rest, &v);
            if (k <= 0 || v > quint64(rest.size() - k)) return fail();
            skip = k + qint64(v);
            break;
        }
        case 3: open.append(int(tag >> 3)); break;
        case 4: if (open.takeLast() != int(tag >> 3)) return fail(); break;
        case 5: skip = 4; break;
        default: return fail();
        }
        if (skip > rest.size()) return fail();
        m_pos += skip;
    }
    return true;
}

bool PbReader::str(QString *s)
{
    if (!QUtf8StringView(m_view.data(), m_view.size()).isValidUtf8()) return fail();
    *s = QString::fromUtf8(m_view);
    return true;
}

bool PbReader::packedInto(QList<quint64> *l, int max)
{
    if (isNum()) {
        if (l->size() >= max) return fail();
        l->append(m_num);
        return true;
    }
    if (!isBytes()) return true;
    qsizetype p = 0;
    while (p < m_view.size()) {
        quint64 v = 0;
        const int n = varint(m_view.sliced(p), &v);
        if (n <= 0 || l->size() >= max) return fail();
        l->append(v);
        p += n;
    }
    return true;
}

// ---------------------------------------------------------------- messages
namespace {
// a nested message that occurs again is merged into the first one, as protobuf says
template <typename T> bool sub(PbReader &r, std::optional<T> *t)
{
    if (!*t) t->emplace();
    return (*t)->parse(r.view());
}
template <typename T> bool subList(PbReader &r, QList<T> *l, int max)
{
    if (l->size() >= max) return true;             // the rest is ignored, not an error
    T t;
    if (!t.parse(r.view())) return false;
    l->append(t);
    return true;
}
bool strList(PbReader &r, QStringList *l, int max)
{
    QString s;
    if (!r.str(&s) || l->size() >= max) return false;
    l->append(s);
    return true;
}
constexpr int kMaxItems = 4096;
quint32 u32(quint64 v) { return quint32(v); }
} // namespace

QByteArray PeerRec::encode() const
{
    PbWriter w;
    w.bytes(1, id); w.bytes(2, ep4); w.bytes(3, ep6); w.bytes(4, relays4); w.bytes(5, relays6);
    return w.out;
}
bool PeerRec::parse(QByteArrayView b, bool strict)
{
    PbReader r(b);
    while (r.next()) {
        if (!r.isBytes()) continue;
        switch (r.field()) {
        case 1: id = r.bytes(); break;
        case 2: ep4 = r.bytes(); break;
        case 3: ep6 = r.bytes(); break;
        case 4: relays4 = r.bytes(); break;
        case 5: relays6 = r.bytes(); break;
        }
    }
    return r.ok() && (!strict || lengthsOk());
}

bool PeerRec::lengthsOk() const
{
    const auto len = [](const QByteArray &x, int n) { return x.isEmpty() || x.size() == n; };
    return len(id, 16) && len(ep4, 6) && len(ep6, 18) && relays4.size() % 22 == 0 && relays6.size() % 34 == 0;
}

QByteArray FileInfo::encode() const
{
    PbWriter w;
    w.bytes(1, root); w.num(2, size); w.str(3, name); w.bytes(4, ed2k); w.num(5, sources); w.num(6, duration);
    w.num(7, bitrate); w.num(10, partial); w.str(11, artist); w.str(12, album); w.str(13, title); w.str(14, codec);
    return w.out;
}
bool FileInfo::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            switch (r.field()) {
            case 2: size = r.num(); break;
            case 5: sources = u32(r.num()); break;
            case 6: duration = u32(r.num()); break;
            case 7: bitrate = u32(r.num()); break;
            case 10: partial = u32(r.num()); break;
            }
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 1: root = r.bytes(); break;
            case 3: if (!r.str(&name)) return false; break;
            case 4: ed2k = r.bytes(); break;
            case 11: if (!r.str(&artist)) return false; break;
            case 12: if (!r.str(&album)) return false; break;
            case 13: if (!r.str(&title)) return false; break;
            case 14: if (!r.str(&codec)) return false; break;
            }
        }
    }
    return r.ok();
}

QByteArray HelloMsg::encode() const
{
    PbWriter w;
    w.num(1, caps); w.str(2, agent); w.bytes(3, observed); w.bytes(4, ep4); w.bytes(5, ep6); w.num(6, nat);
    w.str(7, nick); w.num(10, dict);
    return w.out;
}
bool HelloMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            switch (r.field()) {
            case 1: caps = r.num(); break;
            case 6: nat = u32(r.num()); break;
            case 10: dict = u32(r.num()); break;
            }
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 2: if (!r.str(&agent)) return false; break;
            case 3: observed = r.bytes(); break;
            case 4: ep4 = r.bytes(); break;
            case 5: ep6 = r.bytes(); break;
            case 7: if (!r.str(&nick)) return false; break;
            }
        }
    }
    if (nat > 3) nat = 0;
    const auto len = [](const QByteArray &x, int a, int c = 0) { return x.isEmpty() || x.size() == a || (c && x.size() == c); };
    return r.ok() && agent.toUtf8().size() <= 64 && nick.toUtf8().size() <= 64 && len(observed, 6, 18) && len(ep4, 6)
           && len(ep6, 18);
}

QByteArray ErrorMsg::encode() const
{
    PbWriter w;
    w.num(1, quint64(code)); w.num(2, retryAfter);
    return w.out;
}
bool ErrorMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (!r.isNum()) continue;
        if (r.field() == 1) code = r.num() <= 5 ? Err(r.num()) : Err::Unknown;
        else if (r.field() == 2) retryAfter = qMin<quint32>(u32(r.num()), 24 * 3600);
    }
    return r.ok();
}

QByteArray QueryMsg::encode() const
{
    PbWriter w;
    for (const QString &s : all) w.alwaysBytes(1, s.toUtf8());
    for (const QString &s : none) w.alwaysBytes(2, s.toUtf8());
    w.num(3, minSize); w.num(4, maxSize); w.num(5, minSources); w.str(6, ext); w.num(7, offset);
    for (const QString &s : exts) w.alwaysBytes(8, s.toUtf8());
    w.num(9, minDuration); w.num(10, minBitrate); w.str(11, codec);
    return w.out;
}
bool QueryMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            switch (r.field()) {
            case 3: minSize = r.num(); break;
            case 4: maxSize = r.num(); break;
            case 5: minSources = u32(r.num()); break;
            case 7: offset = u32(r.num()); break;
            case 9: minDuration = u32(r.num()); break;
            case 10: minBitrate = u32(r.num()); break;
            }
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 1: if (!strList(r, &all, 64)) return false; break;
            case 2: if (!strList(r, &none, 64)) return false; break;
            case 6: if (!r.str(&ext)) return false; break;
            case 8: if (!strList(r, &exts, 64)) return false; break;
            case 11: if (!r.str(&codec)) return false; break;
            }
        }
    }
    return r.ok() && all.size() + none.size() + exts.size() <= 64;
}

QByteArray SignedMsg::encode(bool withKey) const
{
    PbWriter w;
    w.bytes(1, body);
    if (withKey) w.num(2, key);
    for (const SignatureMsg &s : sigs) {
        PbWriter x;
        x.num(1, s.alg); x.bytes(2, s.sig);
        w.alwaysBytes(3, x.out);
    }
    return w.out;
}
bool SignedMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    qsizetype keyBytes = 0, at = 0;
    while (r.next()) {
        if (r.field() == 1 && r.isBytes()) body = r.bytes();
        else if (r.field() == 2 && r.isNum()) {
            key = u32(r.num());
            keyBytes += r.pos() - at;                 // the size on the wire is counted without `key` (10.7)
        } else if (r.field() == 3 && r.isBytes()) {
            PbReader q(r.view());
            SignatureMsg s;
            while (q.next()) {
                if (q.field() == 1 && q.isNum()) s.alg = u32(q.num());
                else if (q.field() == 2 && q.isBytes()) s.sig = q.bytes();
            }
            if (!q.ok() || sigs.size() >= 64) return false;
            sigs.append(s);
        }
        at = r.pos();
    }
    wire = b.size() - keyBytes;
    return r.ok();
}

QByteArray NoteMsg::encode() const
{
    PbWriter w;
    w.num(1, rating); w.str(2, text); w.str(3, nick);
    return w.out;
}
bool NoteMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isNum()) rating = u32(r.num());
        else if (r.field() == 2 && r.isBytes()) { if (!r.str(&text)) return false; }
        else if (r.field() == 3 && r.isBytes()) { if (!r.str(&nick)) return false; }
    }
    return r.ok();
}

QByteArray RecordMsg::encode() const
{
    PbWriter w;
    w.num(1, expires);
    if (file) w.alwaysBytes(2, file->encode());
    if (note) w.alwaysBytes(3, note->encode());
    return w.out;
}
bool RecordMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isNum()) expires = r.num();
        else if (r.field() == 2 && r.isBytes()) { if (!sub(r, &file)) return false; }
        else if (r.field() == 3 && r.isBytes()) { if (!sub(r, &note)) return false; }
    }
    return r.ok();
}

QByteArray StoreMsg::encode() const
{
    PbWriter w;
    if (source) w.alwaysBytes(1, source->encode());
    for (const SignedMsg &s : files) w.alwaysBytes(2, s.encode(false));
    if (note) w.alwaysBytes(3, note->encode(false));
    if (head) w.alwaysBytes(5, head->encode(false));
    w.bytes(6, signer);
    for (const SignedMsg &s : members) w.alwaysBytes(7, s.encode(false));
    w.bytes(8, also);
    if (sealed) w.alwaysBytes(9, *sealed);                       // present: a record, also when empty
    if (anon) w.alwaysBytes(10, anon->encode(false));
    for (const SignedMsg &s : aliases) w.alwaysBytes(11, s.encode(false));
    for (const SignedMsg &s : names) w.alwaysBytes(13, s.encode(false));
    for (const QString &s : fileNames) w.alwaysBytes(14, s.toUtf8());
    for (const QByteArray &m : mail) w.alwaysBytes(15, m);
    if (proxy) w.alwaysBytes(16, proxy->encode(false));
    if (service) w.alwaysBytes(17, service->encode(false));
    return w.out;
}
bool StoreMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (!r.isBytes()) continue;
        switch (r.field()) {
        case 1: case 2: case 3: case 5: case 7: case 9: case 10: case 11: case 13: case 15: ++records; break;
        }
        switch (r.field()) {
        case 1:                                   // wrong lengths: the record REJECTED, not the request (10.3)
            if (!source) source.emplace();
            if (!source->parse(r.view(), false)) return false;
            break;
        case 2: if (!subList(r, &files, kMaxItems)) return false; break;
        case 3: if (!sub(r, &note)) return false; break;
        case 5: if (!sub(r, &head)) return false; break;
        case 6: signer = r.bytes(); break;
        case 7: if (!subList(r, &members, kMaxItems)) return false; break;
        case 8: also = r.bytes(); break;
        case 9: sealed = r.bytes(); break;
        case 10: if (!sub(r, &anon)) return false; break;
        case 11: if (!subList(r, &aliases, kMaxItems)) return false; break;
        case 13: if (!subList(r, &names, kMaxItems)) return false; break;
        case 14: if (!strList(r, &fileNames, kMaxItems)) return false; break;
        case 15: if (mail.size() < kMaxItems) mail.append(r.bytes()); break;
        case 16: if (!sub(r, &proxy)) return false; break;
        case 17: if (!sub(r, &service)) return false; break;
        }
    }
    return r.ok();
}

QByteArray KadRequestMsg::encode() const
{
    PbWriter w;
    w.bytes(1, target); w.num(2, want); w.num(3, quint64(kind));
    if (search) w.alwaysBytes(4, search->encode());
    if (store) w.alwaysBytes(5, store->encode());
    w.num(6, level);
    return w.out;
}
bool KadRequestMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            switch (r.field()) {
            case 2: want = u32(r.num()); break;
            case 3: kind = r.num() <= 1000 ? int(r.num()) : 1000; break;
            case 6: level = u32(r.num()); break;
            }
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 1: target = r.bytes(); break;
            case 4: if (!sub(r, &search)) return false; break;
            case 5: if (!sub(r, &store)) return false; break;
            }
        }
    }
    return r.ok() && target.size() == 16;
}

QByteArray KadAnswerMsg::encode() const
{
    PbWriter w;
    w.bytes(1, nodes4); w.bytes(2, nodes6); w.num(3, responsible); w.num(4, load);
    for (const PeerRec &p : sources) w.alwaysBytes(5, p.encode());
    for (const SignedMsg &s : files) w.alwaysBytes(6, s.encode());
    for (const SignedMsg &s : notes) w.alwaysBytes(7, s.encode());
    w.num(8, more);
    for (const QByteArray &k : keys) w.alwaysBytes(9, k);
    w.packed(10, results);
    w.num(11, spill);
    w.packed(12, sites);
    for (const SignedMsg &s : sets) w.alwaysBytes(14, s.encode());
    for (const QByteArray &f : friends) w.alwaysBytes(15, f);
    w.bytes(16, anon);
    if (gate) w.alwaysBytes(17, gate->encode());
    for (const SignedMsg &s : aliases) w.alwaysBytes(18, s.encode());
    for (const SignedMsg &s : names) w.alwaysBytes(20, s.encode());
    for (const QString &s : fileNames) w.alwaysBytes(23, s.toUtf8());
    for (const QByteArray &m : mail) w.alwaysBytes(24, m);
    w.fixed64(25, mailEpoch);
    for (const SignedMsg &s : proxies) w.alwaysBytes(26, s.encode());
    for (const SignedMsg &s : services) w.alwaysBytes(27, s.encode());
    return w.out;
}
bool KadAnswerMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 10) {
            if (!r.packedInto(&results, kMaxItems)) return false;
        } else if (r.field() == 12) {
            if (!r.packedInto(&sites, kMaxItems)) return false;
        } else if (r.field() == 25 && r.isFixed64()) {
            mailEpoch = r.num();
        } else if (r.isNum()) {
            switch (r.field()) {
            case 3: responsible = r.num() != 0; break;
            case 4: load = u32(r.num()); break;
            case 8: more = r.num() != 0; break;
            case 11: spill = r.num() != 0; break;
            }
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 1: nodes4 = r.bytes(); break;
            case 2: nodes6 = r.bytes(); break;
            case 5: if (!subList(r, &sources, kMaxItems)) return false; break;
            case 6: if (!subList(r, &files, kMaxItems)) return false; break;
            case 7: if (!subList(r, &notes, kMaxItems)) return false; break;
            case 9: if (keys.size() >= kMaxItems) return false; keys.append(r.bytes()); break;
            case 14: if (!subList(r, &sets, kMaxItems)) return false; break;
            case 15: if (friends.size() < kMaxItems) friends.append(r.bytes()); break;
            case 16: anon = r.bytes(); break;
            case 17: if (!sub(r, &gate)) return false; break;
            case 18: if (!subList(r, &aliases, kMaxItems)) return false; break;
            case 20: if (!subList(r, &names, kMaxItems)) return false; break;
            case 23: if (!strList(r, &fileNames, kMaxItems)) return false; break;
            case 24: if (mail.size() < kMaxItems) mail.append(r.bytes()); break;
            case 26: if (!subList(r, &proxies, kMaxItems)) return false; break;
            case 27: if (!subList(r, &services, kMaxItems)) return false; break;
            }
        }
    }
    for (const QByteArray &k : std::as_const(keys))
        if (k.size() != 32) return false;
    for (quint64 &v : results)                         // an unknown StoreResult reads as REJECTED (10.3, spec 334c62b)
        if (v > quint64(Declined)) v = quint64(Rejected);
    return r.ok() && nodes4.size() % 22 == 0 && nodes6.size() % 34 == 0 && anon.size() % 16 == 0;
}

QByteArray FileRequestMsg::encode() const
{
    PbWriter w;
    w.bytes(1, root);
    if (have) w.alwaysBytes(2, *have);
    w.num(3, wantSources);
    if (relays4) w.alwaysBytes(4, *relays4);
    if (relays6) w.alwaysBytes(5, *relays6);
    w.num(6, brief);
    w.num(12, done);
    return w.out;
}
bool FileRequestMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            if (r.field() == 3) wantSources = u32(r.num());
            else if (r.field() == 6) brief = r.num() != 0;
            else if (r.field() == 12) done = r.num() != 0;
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 1: root = r.bytes(); break;
            case 2: have = r.bytes(); break;
            case 4: relays4 = r.bytes(); break;
            case 5: relays6 = r.bytes(); break;
            }
        }
    }
    return r.ok() && (root.isEmpty() || root.size() == 32) && relays4.value_or(QByteArray()).size() % 22 == 0
           && relays6.value_or(QByteArray()).size() % 34 == 0;
}

QByteArray FileStatusMsg::encode() const
{
    PbWriter w;
    w.num(1, size); w.str(2, name); w.bytes(3, ed2k);
    if (have) w.alwaysBytes(4, *have);
    if (rank) w.always(5, *rank);
    for (const PeerRec &p : sources) w.alwaysBytes(6, p.encode());
    if (recheck) w.always(8, *recheck);
    w.num(13, ping);
    return w.out;
}
bool FileStatusMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            switch (r.field()) {
            case 1: size = r.num(); break;
            case 5: rank = u32(r.num()); break;
            case 8: recheck = u32(r.num()); break;
            case 13: ping = r.num() != 0; break;
            }
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 2: if (!r.str(&name)) return false; break;
            case 3: ed2k = r.bytes(); break;
            case 4: have = r.bytes(); break;
            case 6: if (!subList(r, &sources, 50)) return false; break;
            }
        }
    }
    return r.ok() && (ed2k.isEmpty() || ed2k.size() == 16);
}

QByteArray BlockRequestMsg::encode() const
{
    PbWriter w;
    w.packed(1, offset); w.packed(2, length); w.num(3, raw);
    return w.out;
}
bool BlockRequestMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        // more ranges than may be outstanding are refused DENIED by the uploader, not MALFORMED here (12.2)
        if (r.field() == 1) { if (!r.packedInto(&offset, 65536)) return false; }
        else if (r.field() == 2) { if (!r.packedInto(&length, 65536)) return false; }
        else if (r.field() == 3 && r.isNum()) raw = r.num() != 0;
    }
    return r.ok() && offset.size() == length.size();
}

QByteArray BlockMsg::encode() const
{
    PbWriter w;
    w.num(1, offset); w.num(2, size); w.num(3, plain);
    return w.out;
}
bool BlockMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (!r.isNum()) continue;
        if (r.field() == 1) offset = r.num();
        else if (r.field() == 2) size = u32(r.num());
        else if (r.field() == 3) plain = u32(r.num());
    }
    return r.ok();
}

QByteArray HashRequestMsg::encode() const
{
    PbWriter w;
    w.num(1, first); w.num(2, count);
    return w.out;
}
bool HashRequestMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (!r.isNum()) continue;
        if (r.field() == 1) first = r.num();
        else if (r.field() == 2) count = u32(r.num());
    }
    return r.ok();
}

QByteArray HashAnswerMsg::encode() const
{
    PbWriter w;
    w.bytes(1, cvs); w.bytes(2, proof);
    return w.out;
}
bool HashAnswerMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (!r.isBytes()) continue;
        if (r.field() == 1) cvs = r.bytes();
        else if (r.field() == 2) proof = r.bytes();
    }
    return r.ok() && cvs.size() % 32 == 0 && proof.size() % 32 == 0;
}

QByteArray PunchMsg::encode() const
{
    PbWriter w;
    w.bytes(1, peerId); w.bytes(2, ep4); w.bytes(3, ep6); w.num(4, nat); w.fixed64(5, nonce); w.num(6, seen);
    return w.out;
}
bool PunchMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isBytes()) {
            if (r.field() == 1) peerId = r.bytes();
            else if (r.field() == 2) ep4 = r.bytes();
            else if (r.field() == 3) ep6 = r.bytes();
        } else if (r.isNum()) {
            if (r.field() == 4) nat = u32(r.num());
            else if (r.field() == 6) seen = u32(r.num());
        } else if (r.isFixed64() && r.field() == 5) {
            nonce = r.num();
        }
    }
    if (nat > 3) nat = 0;
    return r.ok() && peerId.size() == 16 && (ep4.isEmpty() || ep4.size() == 6) && (ep6.isEmpty() || ep6.size() == 18);
}

QByteArray RelayMsg::encode() const
{
    PbWriter w;
    w.num(1, reserve); w.num(2, ttl);
    return w.out;
}
bool RelayMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (!r.isNum()) continue;
        if (r.field() == 1) reserve = r.num() != 0;
        else if (r.field() == 2) ttl = u32(r.num());
    }
    return r.ok();
}

QByteArray ReachTestMsg::encode() const
{
    PbWriter w;
    w.bytes(1, targetId); w.bytes(2, targetEp); w.fixed64(3, nonce); w.num(4, ok); w.num(5, tcpPort);
    return w.out;
}
bool ReachTestMsg::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isBytes()) targetId = r.bytes();
        else if (r.field() == 2 && r.isBytes()) targetEp = r.bytes();
        else if (r.field() == 3 && r.isFixed64()) nonce = r.num();
        else if (r.field() == 4 && r.isNum()) ok = r.num() != 0;
        else if (r.field() == 5 && r.isNum()) tcpPort = u32(r.num());
    }
    return r.ok() && (targetId.isEmpty() || targetId.size() == 16)
           && (targetEp.isEmpty() || targetEp.size() == 6 || targetEp.size() == 18);
}

// ---------------------------------------------------------------- signed records
QByteArray signedInput(Kind kind, QByteArrayView target, QByteArrayView body)
{
    QByteArray b("ed3k v1 record");
    b.append(char(kind));
    b.append(target);
    b.append(body);
    return b;
}

// both as received on the wire (without `key`) and as written canonically (10.7, spec 334c62b)
int signedSize(const SignedMsg &s) { return int(qMax<qsizetype>(s.encode(false).size(), s.wire)); }

bool signatureValid(const SignedMsg &s, Kind kind, QByteArrayView target, QByteArrayView key)
{
    QList<quint32> seen;
    const SignatureMsg *ed = nullptr;
    for (const SignatureMsg &x : s.sigs) {
        if (x.alg == 0 || seen.contains(x.alg)) return false;
        seen.append(x.alg);
        if (x.alg == 1) ed = &x;                  // others are not known, and not needed in version 1
    }
    return ed && verifyStrict(key, signedInput(kind, target, s.body), ed->sig);
}

bool keywordRecordValid(const SignedMsg &s, QByteArrayView target, int level, QByteArrayView key, qint64 now, bool storing,
                        RecordMsg *out, bool signature)
{
    RecordMsg rec;
    if (signedSize(s) > 1024 || !rec.parse(s.body) || !rec.file || rec.note) return false;
    const FileInfo &f = *rec.file;
    const auto len = [](const QString &x) { return x.toUtf8().size(); };
    if (len(f.name) < 1 || len(f.name) > 255 || f.root.size() != 32 || (!f.ed2k.isEmpty() && f.ed2k.size() != 16)
        || len(f.artist) > 128 || len(f.album) > 128 || len(f.title) > 128 || len(f.codec) > 32)
        return false;                                         // any uint64 size (third audit: no bound in 10.7)
    // 7.1 (spec 334c62b): a file of size 0 is valid only with the root of no bytes
    if (f.size == 0 && f.root != QByteArray::fromHex("af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262")) return false;
    const quint64 t = quint64(qMax<qint64>(0, now));
    // up to 7 days (10.3 "7-day switch"), an hour more for clocks that differ
    if (storing ? (rec.expires <= t || rec.expires > t + kKeywordMaxLife + 3600) : rec.expires + 3600 <= t) return false;
    bool found = false;
    for (const QString &w : nameWords(f.name).keywords)
        if (keywordTarget(w, level) == target) { found = true; break; }
    if (!found || (signature && !signatureValid(s, Kind::Keyword, target, key))) return false;
    if (out) *out = rec;
    return true;
}

// ---------------------------------------------------------------- frames
QByteArray frame(Msg type, QByteArrayView body)
{
    QByteArray b;
    PbWriter::varint(&b, quint64(type) << 1);
    PbWriter::varint(&b, quint64(body.size()));
    b.append(body);
    return b;
}

QByteArray packedFrame(Msg type, QByteArrayView body)
{
    if (body.size() >= 64) {
        const QByteArray z = zstdEncodeRuns(body);
        if (z.size() < body.size()) {
            QByteArray b;
            PbWriter::varint(&b, quint64(type) << 1 | 1);
            PbWriter::varint(&b, quint64(z.size()));
            b.append(z);
            return b;
        }
    }
    return frame(type, body);
}

qint64 frameBodyBytes(QByteArrayView f)
{
    quint64 tag = 0, len = 0;
    const int a = PbReader::varint(f, &tag);
    return a > 0 && PbReader::varint(f.sliced(a), &len) > 0 ? qint64(len) : 0;
}

void FrameReader::compact()
{
    if (m_pos == m_buf.size()) m_buf.clear();
    else if (m_pos > 65536) m_buf.remove(0, m_pos);
    else return;
    m_pos = 0;
}

FrameReader::Result FrameReader::next(int *type, QByteArray *body)
{
    const QByteArrayView b = QByteArrayView(m_buf).sliced(m_pos);
    quint64 tag = 0, len = 0;
    const int a = PbReader::varint(b, &tag);
    if (a < 0) return BadHeader;
    if (a == 0) return NeedMore;
    const int c = PbReader::varint(b.sliced(a), &len);
    if (c < 0 || (c > 0 && len > quint64(kMaxBody))) return BadHeader;
    if (c == 0 || b.size() - a - c < qsizetype(len)) return NeedMore;
    const QByteArrayView raw = b.sliced(a + c, qsizetype(len));
    *type = (tag >> 1) > 100000 ? 100000 : int(tag >> 1);
    Result res = Frame;
    if (tag & 1) {
        if (!zstdDecode(raw, kMaxBody, body)) res = zstdDictionaryId(raw) > 0 ? Unsupported : Malformed;
    } else {
        *body = raw.toByteArray();
    }
    m_pos += a + c + qsizetype(len);
    compact();
    return res;
}

FrameReader::Result FrameReader::ended() const
{
    const QByteArrayView b = QByteArrayView(m_buf).sliced(m_pos);
    if (b.isEmpty()) return NeedMore;
    quint64 tag = 0, len = 0;
    const int a = PbReader::varint(b, &tag);
    if (a <= 0) return BadHeader;
    const int c = PbReader::varint(b.sliced(a), &len);
    return c <= 0 ? BadHeader : Malformed;
}

QByteArray FrameReader::takeRaw(qint64 n)
{
    const QByteArray r = m_buf.mid(m_pos, qMin<qint64>(n, buffered()));
    m_pos += r.size();
    compact();
    return r;
}

} // namespace mx::ed3k
