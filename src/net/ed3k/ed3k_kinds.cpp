// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_kinds.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSet>
#include <QtCore/QUrl>
#include <QtCore/QtEndian>
#include <algorithm>
#include <limits>

#include "ed3k_kad.h"

namespace mx::ed3k {

namespace {
constexpr qint64 kHour = 3600, kDay = 24 * kHour;
constexpr int kMaxSites = 255;                  // a site count saturates (10.8, keyword-load.md 2.1)
constexpr int kSiteBytes = 64, kGroupBytes = 96;   // heap of one remembered site (map node, key) and of its group
constexpr int kMaxSigned = 1024;                // 10.7
constexpr int kStoreMax = 256;                  // records of one Store (10.3)
constexpr qint64 kSlot = 224;                   // a record's map node and its counts

qint64 chunk(qint64 n) { return n <= 0 ? 0 : qMax<qint64>(32, (n + 8 + 15) & ~qint64(15)); }
qint64 heap(const QByteArray &b) { return b.isEmpty() ? 0 : chunk(16 + b.size() + 1); }
int u8(const QString &s) { return int(s.toUtf8().size()); }

QByteArray be64(quint64 v)
{
    QByteArray b(8, 0);
    qToBigEndian(v, b.data());
    return b;
}

template <typename M> void dec(M &m, const QByteArray &k)
{
    const auto it = m.find(k);
    if (it != m.end() && --*it <= 0) m.erase(it);
}

bool readSig(QByteArrayView b, QList<SignatureMsg> *l)
{
    PbReader q(b);
    SignatureMsg s;
    while (q.next()) {
        if (q.field() == 1 && q.isNum()) s.alg = quint32(q.num());
        else if (q.field() == 2 && q.isBytes()) s.sig = q.bytes();
    }
    if (!q.ok() || l->size() >= 64) return false;
    l->append(s);
    return true;
}

void writeSigs(PbWriter &w, int field, const QList<SignatureMsg> &l)
{
    for (const SignatureMsg &s : l) {
        PbWriter x;
        x.num(1, s.alg);
        x.bytes(2, s.sig);
        w.alwaysBytes(field, x.out);
    }
}

// a Record as a storing node reads it (10.7): expires, and which content fields it holds
struct Body {
    quint64 expires = 0;
    QByteArray field[16];                       // fields 2 to 15; a repeated one merged as protobuf merges
    quint32 present = 0;                        // bit n: field n (2 to 15)
    bool other = false;                         // a field beyond 15, or one of 2 to 15 that is no message
    bool parse(QByteArrayView b)
    {
        PbReader r(b);
        while (r.next()) {
            const int f = r.field();
            if (f == 1) {
                if (r.isNum()) expires = r.num();
            } else if (f >= 2 && f <= 15) {
                present |= 1u << f;
                if (r.isBytes()) field[f].append(r.view());
                else other = true;
            } else {
                other = true;
            }
        }
        return r.ok();
    }
    bool only(int f) const { return !other && present == (1u << f); }
};

bool labelOk(QByteArrayView l)
{
    if (l.isEmpty() || l.size() > 63 || l.front() == '-' || l.back() == '-' || l.startsWith("xn--")) return false;
    for (char c : l)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    return true;
}

// subscription.md 3, as service.md 5.1 asks of pay_url: https, a host, no user name or password
bool httpsUrl(const QString &u)
{
    const QUrl url(u, QUrl::StrictMode);
    return url.isValid() && url.scheme() == QLatin1String("https") && !url.host().isEmpty() && url.userInfo().isEmpty();
}

QByteArray setHeadTarget(const QByteArray &key, const QByteArray &id) { return H("ed3k v1 set head", key + id, 16); }

quint32 keyIndex(KadAnswerMsg *a, const QByteArray &key)
{
    qsizetype k = a->keys.indexOf(key);
    if (k < 0) {
        k = a->keys.size();
        a->keys << key;
    }
    return quint32(k);
}
} // namespace

// ---------------------------------------------------------------- record contents
QByteArray HeadRec::encode() const
{
    PbWriter w;
    w.bytes(1, id); w.num(2, seq); w.bytes(3, root); w.num(4, size); w.str(5, name);
    return w.out;
}
bool HeadRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            if (r.field() == 2) seq = r.num();
            else if (r.field() == 4) size = r.num();
        } else if (r.isBytes()) {
            if (r.field() == 1) id = r.bytes();
            else if (r.field() == 3) root = r.bytes();
            else if (r.field() == 5 && !r.str(&name)) return false;
        }
    }
    return r.ok();
}

QByteArray SetRefRec::encode() const
{
    PbWriter w;
    w.bytes(1, set); w.num(2, size); w.str(3, name); w.num(4, setFiles); w.num(5, setSize);
    return w.out;
}
bool SetRefRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            if (r.field() == 2) size = r.num();
            else if (r.field() == 4) setFiles = r.num();
            else if (r.field() == 5) setSize = r.num();
        } else if (r.isBytes()) {
            if (r.field() == 1) set = r.bytes();
            else if (r.field() == 3 && !r.str(&name)) return false;
        }
    }
    return r.ok();
}

QByteArray SealedRec::encode() const
{
    PbWriter w;
    w.num(1, seq); w.bytes(2, data);
    if (epoch) w.always(3, *epoch);
    return w.out;
}
bool SealedRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isNum()) seq = r.num();
        else if (r.field() == 2 && r.isBytes()) data = r.bytes();
        else if (r.field() == 3 && r.isNum()) epoch = r.num();
    }
    return r.ok();
}

QByteArray GrantRec::encode() const
{
    PbWriter w;
    w.bytes(1, id); w.num(2, number);
    for (const QByteArray &k : keys) w.alwaysBytes(3, k);
    w.num(4, required);
    return w.out;
}
bool GrantRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isBytes()) id = r.bytes();
        else if (r.field() == 2 && r.isNum()) number = r.num();
        else if (r.field() == 3 && r.isBytes()) {
            if (keys.size() >= 64) return false;
            keys << r.bytes();
        } else if (r.field() == 4 && r.isNum()) required = r.num();
    }
    return r.ok();
}

QByteArray SignedGrantRec::encode() const
{
    PbWriter w;
    w.bytes(1, body); w.bytes(2, key);
    writeSigs(w, 3, sigs);
    return w.out;
}
bool SignedGrantRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isBytes()) body = r.bytes();
        else if (r.field() == 2 && r.isBytes()) key = r.bytes();
        else if (r.field() == 3 && r.isBytes() && !readSig(r.view(), &sigs)) return false;
    }
    return r.ok();
}

QByteArray CoSigRec::encode() const
{
    PbWriter w;
    w.num(1, signer);
    writeSigs(w, 2, sigs);
    return w.out;
}
bool CoSigRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isNum()) signer = r.num();
        else if (r.field() == 2 && r.isBytes() && !readSig(r.view(), &sigs)) return false;
    }
    return r.ok();
}

QByteArray JointRec::encode() const
{
    PbWriter w;
    w.bytes(1, head);
    if (grant) w.alwaysBytes(2, grant->encode());
    for (const CoSigRec &c : cosigs) w.alwaysBytes(3, c.encode());
    return w.out;
}
bool JointRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (!r.isBytes()) continue;
        if (r.field() == 1) {
            head = r.bytes();
        } else if (r.field() == 2) {
            if (!grant) grant.emplace();
            if (!grant->parse(r.view())) return false;
        } else if (r.field() == 3) {
            CoSigRec c;
            if (!c.parse(r.view()) || cosigs.size() >= 64) return false;
            cosigs << c;
        }
    }
    return r.ok();
}

QByteArray CertRec::encode() const
{
    PbWriter w;
    w.bytes(1, issuer); w.str(2, name); w.num(3, expires);
    writeSigs(w, 4, sigs);
    return w.out;
}
bool CertRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isBytes()) issuer = r.bytes();
        else if (r.field() == 2 && r.isBytes()) { if (!r.str(&name)) return false; }
        else if (r.field() == 3 && r.isNum()) expires = r.num();
        else if (r.field() == 4 && r.isBytes() && !readSig(r.view(), &sigs)) return false;
    }
    return r.ok();
}

QByteArray PartRec::encode() const
{
    PbWriter w;
    w.bytes(1, setKey); w.bytes(2, id);
    if (cert) w.alwaysBytes(3, cert->encode());
    w.num(4, seq); w.bytes(5, root); w.num(6, size);
    return w.out;
}
bool PartRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            if (r.field() == 4) seq = r.num();
            else if (r.field() == 6) size = r.num();
        } else if (r.isBytes()) {
            if (r.field() == 1) setKey = r.bytes();
            else if (r.field() == 2) id = r.bytes();
            else if (r.field() == 5) root = r.bytes();
            else if (r.field() == 3) {
                if (!cert) cert.emplace();
                if (!cert->parse(r.view())) return false;
            }
        }
    }
    return r.ok();
}

QByteArray GatesRec::encode() const
{
    PbWriter w;
    w.num(1, issued);
    for (const GateRec &g : gates) {
        PbWriter x;
        x.bytes(1, g.node); x.bytes(2, g.gate);
        w.alwaysBytes(2, x.out);
    }
    return w.out;
}
bool GatesRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isNum()) {
            issued = r.num();
        } else if (r.field() == 2 && r.isBytes()) {
            PbReader q(r.view());
            GateRec g;
            while (q.next()) {
                if (q.field() == 1 && q.isBytes()) g.node = q.bytes();
                else if (q.field() == 2 && q.isBytes()) g.gate = q.bytes();
            }
            if (!q.ok() || gates.size() >= 64) return false;
            gates << g;
        }
    }
    return r.ok();
}

QByteArray AliasRec::encode() const
{
    PbWriter w;
    w.str(1, scheme); w.bytes(2, id); w.num(3, rel); w.bytes(4, root); w.num(5, size); w.str(6, name); w.num(7, setFiles);
    w.num(8, setSize); w.str(9, entry); w.str(10, password); w.num(11, checked); w.num(12, missing);
    return w.out;
}
bool AliasRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            switch (r.field()) {
            case 3: rel = r.num(); break;
            case 5: size = r.num(); break;
            case 7: setFiles = r.num(); break;
            case 8: setSize = r.num(); break;
            case 11: checked = r.num(); break;
            case 12: missing = r.num(); break;
            }
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 1: if (!r.str(&scheme)) return false; break;
            case 2: id = r.bytes(); break;
            case 4: root = r.bytes(); break;
            case 6: if (!r.str(&name)) return false; break;
            case 9: if (!r.str(&entry)) return false; break;
            case 10: if (!r.str(&password)) return false; break;
            }
        }
    }
    return r.ok();
}

QByteArray DelegationRec::encode() const
{
    PbWriter w;
    w.bytes(1, key); w.num(2, issued); w.num(3, expires); w.num(4, scope);
    writeSigs(w, 5, sigs);
    return w.out;
}
bool DelegationRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isBytes()) key = r.bytes();
        else if (r.field() == 2 && r.isNum()) issued = r.num();
        else if (r.field() == 3 && r.isNum()) expires = r.num();
        else if (r.field() == 4 && r.isNum()) scope = r.num();
        else if (r.field() == 5 && r.isBytes() && !readSig(r.view(), &sigs)) return false;
    }
    return r.ok();
}

QByteArray NameRec::encode() const
{
    PbWriter w;
    w.bytes(1, zone); w.str(2, label); w.num(3, seq);
    for (const QString &l : links) w.alwaysBytes(4, l.toUtf8());
    w.bytes(5, sub);
    if (delegation) w.alwaysBytes(6, delegation->encode());
    return w.out;
}
bool NameRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 3 && r.isNum()) {
            seq = r.num();
        } else if (r.isBytes()) {
            QString s;
            switch (r.field()) {
            case 1: zone = r.bytes(); break;
            case 2: if (!r.str(&label)) return false; break;
            case 4:
                if (!r.str(&s) || links.size() >= 64) return false;
                links << s;
                break;
            case 5: sub = r.bytes(); break;
            case 6:
                if (!delegation) delegation.emplace();
                if (!delegation->parse(r.view())) return false;
                delegationBytes.append(r.view());
                break;
            }
        }
    }
    return r.ok();
}

QByteArray ClaimRec::encode() const
{
    PbWriter w;
    w.str(1, name); w.bytes(2, zone);
    return w.out;
}
bool ClaimRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.field() == 1 && r.isBytes()) { if (!r.str(&name)) return false; }
        else if (r.field() == 2 && r.isBytes()) zone = r.bytes();
    }
    return r.ok();
}

QByteArray ProxyAdRec::encode() const
{
    PbWriter w;
    w.str(1, host); w.num(2, floor); w.num(3, maxSize); w.num(4, quota); w.num(5, resumable);
    return w.out;
}
bool ProxyAdRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isBytes()) {
            if (r.field() == 1 && !r.str(&host)) return false;
        } else if (r.isNum()) {
            if (r.field() == 2) floor = r.num();
            else if (r.field() == 3) maxSize = r.num();
            else if (r.field() == 4) quota = r.num();
            else if (r.field() == 5) resumable = r.num() != 0;
        }
    }
    return r.ok();
}

QByteArray ServiceAdRec::encode() const
{
    PbWriter w;
    w.str(1, svc); w.num(2, unit);
    if (price) w.always(3, *price);
    w.num(4, ahead); w.num(5, maxUnits); w.num(6, callsMax); w.num(7, freeUnits); w.num(8, maxBody); w.num(9, load);
    w.str(10, info); w.num(11, pay); w.str(12, offer); w.str(13, payUrl); w.num(14, holdUnits);
    return w.out;
}
bool ServiceAdRec::parse(QByteArrayView b)
{
    PbReader r(b);
    while (r.next()) {
        if (r.isNum()) {
            switch (r.field()) {
            case 2: unit = r.num(); break;
            case 3: price = r.num(); break;
            case 4: ahead = r.num(); break;
            case 5: maxUnits = r.num(); break;
            case 6: callsMax = r.num(); break;
            case 7: freeUnits = r.num(); break;
            case 8: maxBody = r.num(); break;
            case 9: load = r.num(); break;
            case 11: pay = r.num(); break;
            case 14: holdUnits = r.num(); break;
            }
        } else if (r.isBytes()) {
            switch (r.field()) {
            case 1: if (!r.str(&svc)) return false; break;
            case 10: if (!r.str(&info)) return false; break;
            case 12: if (!r.str(&offer)) return false; break;
            case 13: if (!r.str(&payUrl)) return false; break;
            }
        }
    }
    return r.ok();
}

QByteArray recordBody(quint64 expires, int field, const QByteArray &content)
{
    PbWriter w;
    w.num(1, expires);
    w.alwaysBytes(field, content);
    return w.out;
}

// ---------------------------------------------------------------- grammars and signatures
bool validLabelName(QByteArrayView n)
{
    if (n.isEmpty()) return true;                           // the apex
    if (n.size() > 253) return false;
    int labels = 0;
    qsizetype from = 0;
    for (qsizetype i = 0; i <= n.size(); ++i) {
        if (i < n.size() && n[i] != '.') continue;
        if (!labelOk(n.sliced(from, i - from)) || ++labels > 8) return false;
        from = i + 1;
    }
    return true;
}

bool validGlobalLabel(QByteArrayView l) { return l.size() >= 3 && labelOk(l); }

bool validScheme(QByteArrayView s)
{
    if (s.isEmpty() || s.size() > 16) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    return true;
}

bool validServiceName(QByteArrayView svc)
{
    if (svc.size() < 3 || svc.size() > 64) return false;
    const auto part = [](QByteArrayView p) {
        if (p.isEmpty()) return false;
        for (char c : p)
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
        return true;
    };
    const qsizetype slash = svc.indexOf('/');
    if (slash < 0) return false;
    const QByteArrayView rest = svc.sliced(slash + 1);
    const qsizetype at = rest.indexOf('@');
    return part(svc.first(slash)) && part(at < 0 ? rest : rest.first(at)) && (at < 0 || part(rest.sliced(at + 1)));
}

bool signaturesValid(const QList<SignatureMsg> &sigs, QByteArrayView key, QByteArrayView data)
{
    QList<quint32> seen;
    const SignatureMsg *ed = nullptr;
    for (const SignatureMsg &x : sigs) {
        if (x.alg == 0 || seen.contains(x.alg)) return false;
        seen.append(x.alg);
        if (x.alg == 1) ed = &x;                            // others unknown in version 1: ignored
    }
    return ed && verifyStrict(key, data, ed->sig);
}

// ---------------------------------------------------------------- the store
bool KindStore::isSigned(int k)
{
    return stores(k) && k != int(Kind::Live) && k != int(Kind::Sub) && k != int(Kind::Friend) && k != int(Kind::Mail);
}

bool KindStore::usesSigner(int k) { return isSigned(k) && k != int(Kind::Proxy) && k != int(Kind::Svc); }

qint64 KindStore::lifetime(int k)
{
    switch (Kind(k)) {
    case Kind::Live: return 10 * 60;
    case Kind::Sub: return kHour;
    case Kind::Friend: case Kind::Anon: case Kind::Svc: return 5 * kHour;
    case Kind::Gate: return kHour;
    case Kind::Proxy: return kDay;
    case Kind::Mail: return 8 * kDay;
    default: return kKeywordMaxLife;                        // NOTE, MEMBER, ALIAS, CLAIM; HEAD, HIDDEN, PART, NAME at most
    }
}

int KindStore::itemBytes(const Item &e)
{
    qint64 n = qint64(sizeof(Item)) + kSlot + heap(e.s.body) + chunk(16 + e.s.sigs.size() * qint64(sizeof(SignatureMsg)));
    for (const SignatureMsg &g : e.s.sigs) n += heap(g.sig);
    n += heap(e.p.id) + heap(e.p.ep4) + heap(e.p.ep6) + heap(e.p.relays4) + heap(e.p.relays6) + heap(e.data);
    n += heap(e.key) + heap(e.group) + heap(e.host) + heap(e.site) + heap(e.page) + heap(e.tie) + heap(e.same);
    return int(n + heap(e.key) + heap(e.group));            // and its key in the map
}

// the kind's order (10.7 "Newer"): HEAD (file-set.md 5.2, multi-author-set.md 1.3: grant number, seq, lower root),
// HIDDEN (seq, lower data), PART (seq, lower root), then a later expires; GATE by issued, then the lower body (hops.md
// 4.3); NAME (name.md 3.2: rank, seq, the lower canonical Name, a later expires, the lower body); the others by a
// later expires
bool KindStore::newer(int kind, const Item &n, const Item &h)
{
    if (n.rank != h.rank) return n.rank > h.rank;
    if (n.seq != h.seq) return n.seq > h.seq;
    if (kind == int(Kind::Name)) {                             // name.md 3.2 (spec 334c62b): the lower Name, then
        if (n.same != h.same) return n.same < h.same;          // a later expires, then the lower body
        if (n.expires != h.expires) return n.expires > h.expires;
        return n.tie < h.tie;
    }
    if (n.tie != h.tie) return n.tie < h.tie;
    return n.expires > h.expires;
}

// 10.7 (spec d674522): equal `expires` or bytes; equal bytes for the kinds with their own order (third audit, N7)
bool KindStore::corroborates(int kind, const Item &held, const Item &n, bool signer)
{
    const bool ownOrder = kind == int(Kind::Head) || kind == int(Kind::Hidden) || kind == int(Kind::Part)
                          || kind == int(Kind::Gate) || kind == int(Kind::Name);
    return !signer && held.viaSigner && !held.key.isEmpty() && held.key == n.key
           && (held.s.body == n.s.body || (!ownOrder && held.expires == n.expires));
}

KindStore::Item KindStore::corroborated(const Item &held, const Item &n)
{
    Item c = held;                                             // the held record stays as it is, with this Store's site
    c.host = n.host;
    c.site = n.site;
    c.exempt = n.exempt;
    c.stored = n.stored;
    c.viaSigner = false;
    return c;
}

int KindStore::overall(int kind) const
{
    switch (Kind(kind)) {
    case Kind::Head: case Kind::Hidden: return 0;
    case Kind::Gate: return 1;
    case Kind::Name: return 2;
    case Kind::Mail: return 3;
    case Kind::Proxy: return 4;                             // spec 334c62b
    default: return -1;
    }
}

// address limits over all targets: the kind's own (ip-diversity 2.4) and those of every kind together (11)
bool KindStore::overAll(int kind, const Item &e, bool hostHeld, bool siteHeld) const
{
    if (e.exempt) return false;
    const int c = overall(kind);
    const int host[5] = {headsPerHost, gatesPerHost, namesPerHost, mailPerHost, proxiesPerHost};
    const int site[5] = {headsPerSite, gatesPerSite, namesPerSite, mailPerSite, proxiesPerSite};
    if (c >= 0 && ((!hostHeld && m_allHost[c].value(e.host, 0) >= host[c]) || (!siteHeld && m_allSite[c].value(e.site, 0) >= site[c])))
        return true;
    return (!hostHeld && m_rs.m_perHost.value(e.host, 0) >= m_rs.maxPerHost)
           || (!siteHeld && (m_rs.m_perSite.value(e.site, 0) >= m_rs.maxPerSite || m_rs.overShare(e.site, e.bytes)));
}

// the node as a whole out of room (BUSY, 10.8)
bool KindStore::busy(bool fresh, qint64 goes, qint64 bytes, bool newBucket) const
{
    return (fresh && m_rs.m_records >= m_rs.maxRecords)
           || m_rs.m_bytes - goes + bytes + (newBucket ? RecordStore::kTargetBytes : 0) > m_rs.maxBytes;
}

// one signature check: within the node's means (else BUSY, the publisher tries again), counted, a failing one told
StoreResult KindStore::verify(const QByteArray &host, const std::function<bool()> &valid)
{
    if (m_rs.mayVerify && !m_rs.mayVerify(host)) return BusyResult;
    ++m_rs.m_verified;
    if (valid()) return Stored;
    if (m_rs.badSignature) m_rs.badSignature(host);
    return Rejected;
}

// fix round, 4: the sites remembered per group (up to 255 a group, 64 groups a target) take heap too; they count in
// the store's bytes from the moment they are kept until they end
qint64 KindStore::siteBytesOf(const Bucket &b)
{
    qint64 n = 0;
    for (const auto &g : b.groupSites) n += kGroupBytes + qint64(g.size()) * kSiteBytes;
    for (const Refused &r : b.refused) n += kGroupBytes + qint64(r.sites.size() + r.keys.size()) * kSiteBytes;
    return n;
}

void KindStore::charge(Bucket &b)
{
    const qint64 n = siteBytesOf(b);
    m_rs.m_bytes += n - b.siteBytes;
    b.siteBytes = n;
}

bool KindStore::roomForSite() const { return m_rs.m_bytes + kSiteBytes + kGroupBytes <= m_rs.maxBytes; }

qint64 KindStore::heldBytesForTests() const
{
    qint64 n = 0;
    for (const Bucket &b : m_buckets) {
        n += RecordStore::kTargetBytes + siteBytesOf(b);
        for (const Item &x : b.items) n += x.bytes;
    }
    return n;
}

int KindStore::quotaHeldForTests() const
{
    int n = 0;
    for (const Bucket &b : m_buckets)
        for (const Item &x : b.items) n += x.quotaOnly;
    return n;
}

void KindStore::add(const QByteArray &bk, Bucket &b, const QByteArray &id, const Item &e)
{
    m_rs.count(e.host, e.site, e.bytes, 1);
    ++b.hosts[e.host];
    ++b.sites[e.site];
    if (const int c = overall(int(quint8(bk[0]))); c >= 0) {
        ++m_allHost[c][e.host];
        ++m_allSite[c][e.site];
    }
    b.items.insert(id, e);
}

void KindStore::drop(Bucket &b, int kind, const QByteArray &id)
{
    const auto it = b.items.find(id);
    if (it == b.items.end()) return;
    m_rs.count(it->host, it->site, it->bytes, -1);
    dec(b.hosts, it->host);
    dec(b.sites, it->site);
    if (const int c = overall(kind); c >= 0) {
        dec(m_allHost[c], it->host);
        dec(m_allSite[c], it->site);
    }
    b.items.erase(it);
}

// spill while a FULL was answered within the kind's record lifetime (10.8), as for KEYWORD: the lifetime of the kind,
// not of the refused record
void KindStore::full(int kind, const QByteArray &target, qint64 t)
{
    const QByteArray bk = bucketKey(kind, target);
    m_full.insert(bk, qMax(m_full.value(bk, 0), t + lifetime(kind)));
}

int KindStore::siteCount(const Bucket &b, const QByteArray &group, qint64 t) const
{
    int n = 0;
    const auto g = b.groupSites.constFind(group);
    if (g != b.groupSites.constEnd())
        for (qint64 until : *g) n += until > t;
    return qMin(n, kMaxSites);
}

// 10.3 "Source records are bound to the connection": the endpoint of its family as observed, the other family's
// claimed one at an acceptable address, at most 2 relays a family at acceptable addresses; none without an
// observed address
bool KindStore::bind(PeerRec *p, const Endpoint &remote) const
{
    if (!remote.isValid() || !p->id.isEmpty() || p->relays4.size() > 44 || p->relays6.size() > 68) return false;
    QList<Contact> relays;
    parseContacts(p->relays4, false, &relays);
    parseContacts(p->relays6, true, &relays);
    for (const Contact &r : std::as_const(relays))
        if (!acceptable(r.ep, m_rs.m_named)) return false;
    QByteArray &own = remote.v4() ? p->ep4 : p->ep6;
    const QByteArray &other = remote.v4() ? p->ep6 : p->ep4;
    if (!other.isEmpty() && !acceptable(Endpoint::fromWire(other), m_rs.m_named)) return false;
    own = remote.wire();
    return true;
}

KindStore::Item KindStore::fromStore(const Endpoint &from, qint64 t) const
{
    Item e;
    e.host = groupKey(from, Group::Host);
    e.site = groupKey(from, Group::Site);
    e.exempt = m_rs.exempt(from);
    e.stored = e.first = t;
    return e;
}

// HEAD, HIDDEN, GATE, NAME: one record per target whichever key signed it (10.7); counted over all targets at the
// host and site of the Store that last stored it, one replacing the target's record from its host adds none
// (ip-diversity 2.4)
StoreResult KindStore::placeOne(int kind, const QByteArray &target, Item e, bool signer, const QList<std::function<bool()>> &sigs)
{
    e.bytes = itemBytes(e);
    const QByteArray bk = bucketKey(kind, target);
    const auto bt = m_buckets.constFind(bk);
    const bool have = bt != m_buckets.constEnd();
    Item held;
    bool old = false;
    if (have)
        if (const auto it = bt->items.constFind(QByteArray()); it != bt->items.constEnd()) { held = *it; old = true; }
    if (old && !newer(kind, e, held)) {                        // 10.7, before the address limits (ip-diversity 2.4)
        if (!corroborates(kind, held, e, signer)) return Older;
        e = corroborated(held, e);
    } else {
        e.viaSigner = signer;
    }
    if (overAll(kind, e, old && held.host == e.host, old && held.site == e.site)) return Rejected;
    if (busy(!old, old ? held.bytes : 0, e.bytes, !have)) return BusyResult;
    for (const auto &valid : sigs)                             // the signatures last
        if (const StoreResult r = verify(e.host, valid); r != Stored) return r;
    if (!have) m_rs.m_bytes += RecordStore::kTargetBytes;
    Bucket &b = m_buckets[bk];
    drop(b, kind, QByteArray());
    add(bk, b, QByteArray(), e);
    return Stored;
}

// one record per publisher under a target (NOTE, ANON, PART, and the kinds bound to the connection): address
// limits per target first, then the target's room (10.8, ip-diversity 2.4)
StoreResult KindStore::placeOwn(int kind, const QByteArray &target, const QByteArray &id, Item e, bool ordered,
                                const QList<std::function<bool()>> &sigs, bool signer)
{
    struct Lim { int host, site, count; };
    Lim lim{4, 8, adsPerTarget};                               // PROXY, SVC (proxy.md 9, service.md 5.1)
    switch (Kind(kind)) {
    case Kind::Note: lim = {4, 8, notesPerTarget}; break;      // 10.8
    case Kind::Anon: lim = {4, 8, anonPerTarget}; break;       // hops.md 4.2, 4.3
    case Kind::Part: lim = {8, 32, partsPerTarget}; break;     // multi-author-set.md 3.4
    case Kind::Live: case Kind::Sub: lim = {8, 32, peersPerTarget}; break;   // live.md 5.1, pubsub.md 5
    case Kind::Friend: lim = {4, 8, friendsPerTarget}; break;  // friend.md 4 (spec 334c62b: 8 and 16 before)
    default: break;
    }
    e.bytes = itemBytes(e);
    const QByteArray bk = bucketKey(kind, target);
    const auto bt = m_buckets.constFind(bk);
    const bool have = bt != m_buckets.constEnd();
    const Item *old = nullptr;
    if (have)
        if (const auto it = bt->items.constFind(id); it != bt->items.constEnd()) old = &*it;
    if (ordered && old && !newer(kind, e, *old)) {             // 10.7: not newer, nothing changes
        if (!corroborates(kind, *old, e, signer)) return Older;
        e = corroborated(*old, e);
    } else {
        e.viaSigner = signer;
    }
    // a renewal counts as new at a host or site holding no record of that publisher there (ip-diversity 2.4)
    const bool newHost = !old || old->host != e.host, newSite = !old || old->site != e.site;
    if (!e.exempt && have
        && ((newHost && bt->hosts.value(e.host, 0) >= lim.host) || (newSite && bt->sites.value(e.site, 0) >= lim.site)))
        return Rejected;
    if (overAll(kind, e, !newHost, !newSite)) return Rejected;
    QByteArray goes = old ? id : QByteArray();
    bool isFull = false;
    if (!old && have && bt->items.size() >= lim.count) {
        if (kind == int(Kind::Proxy) || kind == int(Kind::Svc)) {
            // proxy.md 9 "Full target" (spec 334c62b): a further publisher from a site holding fewer records than the
            // site holding most takes a record of that site (of sites holding as many, the lowest H("ed3k v1 page",
            // salt || site)): its oldest stored, then the lower node ID. An exempt address is a site of its own
            const auto fair = [](const Item &x) { return x.exempt ? QByteArray("h") + x.host : x.site; };
            QHash<QByteArray, int> per;
            int most = 0;
            for (const Item &x : bt->items) most = qMax(most, ++per[fair(x)]);
            if (per.value(fair(e), 0) < most) {
                QByteArray top, topPage;
                for (auto it = per.constBegin(); it != per.constEnd(); ++it) {
                    if (it.value() != most) continue;
                    const QByteArray pg = m_rs.page(it.key());
                    if (top.isNull() || pg < topPage) { top = it.key(); topPage = pg; }
                }
                const Item *v = nullptr;
                for (auto it = bt->items.constBegin(); it != bt->items.constEnd(); ++it)
                    if (fair(*it) == top && (!v || it->stored < v->stored || (it->stored == v->stored && it->key < v->key))) {
                        v = &*it;
                        goes = it.key();
                    }
            }
        }
        isFull = goes.isEmpty();
    }
    const qint64 out = goes.isEmpty() ? 0 : bt->items.value(goes).bytes;
    if (!isFull && busy(goes.isEmpty(), out, e.bytes, !have)) return BusyResult;
    for (const auto &valid : sigs)
        if (const StoreResult r = verify(e.host, valid); r != Stored) return r;
    if (isFull) {                                              // FULL only for a record that is valid
        full(kind, target, e.stored);
        return Full;
    }
    if (old) e.first = old->first;
    if (!have) m_rs.m_bytes += RecordStore::kTargetBytes;
    Bucket &b = m_buckets[bk];
    if (!goes.isEmpty()) drop(b, kind, goes);
    add(bk, b, id, e);
    return Stored;
}

// MEMBER sets, ALIAS roots, CLAIM zones: 3 records per group kept by the rules of 10.8, groups per publisher key and
// site counted as files are there, groups per target bounded (file-set.md 6, alias.md 3, name.md 4.2)
StoreResult KindStore::placeShared(int kind, const QByteArray &target, Item e, bool signer,
                                   const QList<std::function<bool()>> &sigs)
{
    const int perKey = kind == int(Kind::Member) ? 4 : 2, perSite = kind == int(Kind::Member) ? 16 : 8;
    e.bytes = itemBytes(e);
    const qint64 t = e.stored;
    const QByteArray bk = bucketKey(kind, target);
    const auto bt = m_buckets.constFind(bk);
    const bool have = bt != m_buckets.constEnd();
    QList<QByteArray> ids;
    QList<const Item *> held;
    QSet<QByteArray> groups, keyGroups, siteGroups;
    if (have) {
        for (auto it = bt->items.constBegin(); it != bt->items.constEnd(); ++it) {
            // a group whose records all expired is kept for the quota only: it counts for a key and a site, not
            // toward the target's groups (fourth fix round, 5)
            if (it->end > t) groups.insert(it->group);
            if (it->group == e.group) {
                ids << it.key();
                held << &*it;
            }
        }
    }
    // 10.8 (spec 334c62b), as for KEYWORD: the 3 kept by the rank of their sites, H("ed3k v1 keep", salt || target ||
    // group || site), lowest kept; a shorter time left than min(the victim's, half the lifetime) never takes the place
    // of one that has not expired; one kept past its expiry for the quota gives its place first
    // fourth fix round, 4: "kind lifetime" is the kind's own from the list of 16 (7 days), not the 24 h publishers
    // sign until 2026-12-20
    const qint64 life = lifetime(kind);
    const auto expired = [t](const Item *x) { return x->end <= t; };
    const auto rankOf = [&](const QByteArray &site) { return m_rs.keepRank(target, e.group, site); };
    const auto mayEvict = [&](const Item *v) { return expired(v) || e.end - t >= qMin(v->end - t, life / 2); };
    const auto before = [&](int a, int b) {
        if (expired(held[a]) != expired(held[b])) return expired(held[a]);
        const QByteArray ra = rankOf(held[a]->site), rb = rankOf(held[b]->site);
        return ra != rb ? ra > rb : held[a]->stored < held[b]->stored;
    };
    int at = -1;
    for (int i = 0; i < held.size() && at < 0; ++i)
        if (held[i]->key == e.key) at = i;
    // 10.7, before every limit; a direct Store of the record held from a Store with signer is STORED with this
    // Store's site, which then counts (spec 334c62b)
    if (at >= 0 && !newer(kind, e, *held[at])) {
        if (!corroborates(kind, *held[at], e, signer)) return Older;
        e = corroborated(*held[at], e);
    }
    bool keep = true;
    if (at < 0 && !e.exempt) {                                 // 10.8 rule 2: a site holding a place gives its worst
        for (int i = 0; i < held.size(); ++i)
            if (held[i]->site == e.site && (at < 0 || before(i, at))) at = i;
        if (at >= 0 && !mayEvict(held[at])) keep = false;
    }
    if (at < 0 && held.size() >= 3) {                          // rule 3: the worst-ranked, for a site ranked lower
        int v = 0;
        for (int i = 1; i < held.size(); ++i)
            if (before(i, v)) v = i;
        if (expired(held[v]) || (rankOf(e.site) < rankOf(held[v]->site) && mayEvict(held[v]))) {
            // a Store with signer never takes the place of another publisher of another site
            if (signer && held[v]->key != e.key && held[v]->site != e.site) return Rejected;
            at = v;
        } else {
            keep = false;
        }
    }
    // per key and site under the target, before the target's room: a group counts for a key and a site while a
    // kept record of it has them; the record that goes counts no more for its key
    // a record not kept (spec 334c62b) is checked as well: it takes no place, so nothing goes
    const int goesAt = keep ? at : -1;
    bool keyHeld = false, siteHeld = false;
    for (int i = 0; i < held.size(); ++i) {
        siteHeld = siteHeld || held[i]->site == e.site;
        if (i == goesAt && held[i]->key != e.key) continue;
        keyHeld = keyHeld || held[i]->key == e.key;
    }
    if (have)
        for (const Item &x : bt->items) {
            if (x.key == e.key) keyGroups.insert(x.group);
            if (x.site == e.site) siteGroups.insert(x.group);
        }
    // CLAIM: refused zones count for the 2 per key and 8 per site together with the held ones (name.md 4.2, spec
    // 334c62b)
    if (have && kind == int(Kind::Claim))
        for (auto r = bt->refused.constBegin(); r != bt->refused.constEnd(); ++r) {
            if (r.key() == e.group) continue;
            if (r->keys.contains(e.key)) keyGroups.insert(r.key());
            if (r->sites.value(e.site, 0) > t) siteGroups.insert(r.key());
        }
    const bool hostHeld = goesAt >= 0 && held[goesAt]->host == e.host, siteNew = !(goesAt >= 0 && held[goesAt]->site == e.site);
    if (!keyHeld && keyGroups.size() >= perKey) return Rejected;
    if (!e.exempt && !siteHeld && siteGroups.size() >= perSite) return Rejected;
    if (overAll(kind, e, hostHeld, !siteNew)) return Rejected;
    if (!keep) {                                               // not kept: its site counted (not with signer), STORED
        for (const auto &valid : sigs)
            if (const StoreResult r = verify(e.host, valid); r != Stored) return r;
        if (!signer && have) {
            Bucket &bk2 = m_buckets[bk];
            QMap<QByteArray, qint64> &m = bk2.groupSites[e.group];
            if (m.contains(e.site) || (siteCount(bk2, e.group, t) < kMaxSites && roomForSite())) m[e.site] = qMax(m.value(e.site, 0), e.end);
            charge(bk2);
        }
        return Stored;
    }
    e.viaSigner = e.viaSigner || signer;
    QList<QByteArray> goes;
    if (at >= 0) goes << ids[at];
    bool isFull = have && held.isEmpty() && groups.size() >= groupsPerTarget;
    QByteArray displaced;
    if (isFull && kind == int(Kind::Claim)) {
        // name.md 4.2 "Full target": a new zone takes the place of the zone with fewest sites (the earliest first
        // stored, then the lower zone) if it has at most 1 site; "Refused zones": or if this store lifts the new
        // zone's remembered count above it. A Store with signer never replaces a zone, and lifts no count
        QByteArray weak;
        int weakSites = 0;
        qint64 weakFirst = 0;
        for (const QByteArray &g : std::as_const(groups)) {
            qint64 first = std::numeric_limits<qint64>::max();
            for (const Item &x : bt->items)
                if (x.group == g) first = qMin(first, x.first);
            const int n = siteCount(*bt, g, t);
            if (weak.isNull() || n < weakSites || (n == weakSites && (first < weakFirst || (first == weakFirst && g < weak)))) {
                weak = g;
                weakSites = n;
                weakFirst = first;
            }
        }
        int lifted = 0;
        if (!signer) {
            QSet<QByteArray> s{e.site};
            if (const auto r = bt->refused.constFind(e.group); r != bt->refused.constEnd())
                for (auto it = r->sites.constBegin(); it != r->sites.constEnd(); ++it)
                    if (it.value() > t) s.insert(it.key());
            lifted = qMin(int(s.size()), kMaxSites);
        }
        if (weakSites <= 1 || lifted > weakSites) {
            if (signer) return Rejected;
            displaced = weak;
            for (auto it = bt->items.constBegin(); it != bt->items.constEnd(); ++it)
                if (it->group == weak) goes << it.key();
            isFull = false;
        }
    }
    qint64 out = 0;
    for (const QByteArray &g : std::as_const(goes)) out += bt->items.value(g).bytes;
    if (!isFull && busy(goes.isEmpty(), out, e.bytes, !have)) return BusyResult;
    for (const auto &valid : sigs)
        if (const StoreResult r = verify(e.host, valid); r != Stored) return r;
    if (isFull) {
        full(kind, target, t);
        if (kind == int(Kind::Claim) && !signer) {             // remembered with the site whose store was refused
            Bucket &b = m_buckets[bk];
            const bool fresh = !b.refused.contains(e.group);
            Refused &r = b.refused[e.group];
            if (fresh) r.since = t;
            // only kMaxSites count (lifted is cut there): more sites are not kept, so many sites cost no memory
            if (r.sites.contains(e.site) || (r.sites.size() < kMaxSites && roomForSite()))
                r.sites[e.site] = qMax(r.sites.value(e.site, 0), e.end);
            if (r.keys.size() < kMaxSites) r.keys.insert(e.key);
            trimRefused(b, e.group);
            charge(b);
        }
        return Full;
    }
    if (at >= 0 && held[at]->key == e.key) e.first = held[at]->first;
    if (!have) m_rs.m_bytes += RecordStore::kTargetBytes;
    Bucket &b = m_buckets[bk];
    if (!displaced.isEmpty()) {
        // the new zone keeps its remembered count; the displaced one is remembered as refused with its own
        const QMap<QByteArray, qint64> was = b.groupSites.take(displaced);
        QMap<QByteArray, qint64> &mine = b.groupSites[e.group];
        const Refused r = b.refused.take(e.group);
        for (auto it = r.sites.constBegin(); it != r.sites.constEnd(); ++it)
            mine[it.key()] = qMax(mine.value(it.key(), 0), it.value());
        Refused &d = b.refused[displaced];
        d.sites = was;
        for (const Item &x : std::as_const(b.items))
            if (x.group == displaced && d.keys.size() < kMaxSites) d.keys.insert(x.key);
        d.since = t;
        trimRefused(b, displaced);                             // as many as on a refusal (second fix round, N3)
    }
    for (const QByteArray &g : std::as_const(goes)) drop(b, kind, g);
    add(bk, b, e.key + e.group, e);
    if (!signer) {                                             // the sites of STORED stores, a Store with signer adds none
        QMap<QByteArray, qint64> &m = b.groupSites[e.group];
        if (m.contains(e.site) || (siteCount(b, e.group, t) < kMaxSites && roomForSite())) m[e.site] = qMax(m.value(e.site, 0), e.end);
    }
    charge(b);
    return Stored;
}

StoreResult KindStore::putSigned(Kind kind, const QByteArray &target, const SignedMsg &s, const QByteArray &key,
                                 const Endpoint &from, qint64 t, bool signer)
{
    const int k = int(kind);
    if (!usesSigner(k) || target.size() != 16 || key.size() != 32) return Rejected;
    // hops.md 4.3, hidden-set.md 3: ANON, GATE and HIDDEN only from a Store with signer
    if (!signer && (kind == Kind::Anon || kind == Kind::Gate || kind == Kind::Hidden)) return Rejected;
    Body b;
    if (signedSize(s) > kMaxSigned || !b.parse(s.body)) return Rejected;
    const quint64 now = quint64(qMax<qint64>(0, t));
    // 10.7: later than now, at most the kind's lifetime and an hour ahead
    if (b.expires <= now || b.expires > now + quint64(lifetime(k) + kHour)) return Rejected;
    Item e = fromStore(from, t);
    e.s = s;
    e.s.key = 0;
    e.key = key;
    e.expires = e.end = qint64(b.expires);
    QByteArray signFor = target;
    QList<std::function<bool()>> sigs;
    switch (kind) {
    case Kind::Note: {
        // 10.7: `note` and no other of fields 1 to 3; the target, root[0..16), cannot be checked: a note holds no root
        if (!(b.present & (1u << 3)) || (b.present & (1u << 2))) return Rejected;
        PbReader r(b.field[3]);
        quint64 rating = 0;
        QString text, nick;
        while (r.next()) {
            if (r.field() == 1 && r.isNum()) rating = r.num();
            else if (r.field() == 2 && r.isBytes()) { if (!r.str(&text)) return Rejected; }
            else if (r.field() == 3 && r.isBytes()) { if (!r.str(&nick)) return Rejected; }
        }
        if (!r.ok() || rating > 5 || u8(text) > 512 || u8(nick) > 64) return Rejected;
        break;
    }
    case Kind::Head: {
        // file-set.md 5.2: `head`, or `joint` (multi-author-set.md 1.3), nothing else
        const bool joint = b.present == (1u << 8);
        if (b.other || !(b.present == (1u << 4) || joint)) return Rejected;
        HeadRec h;
        const auto sizes = [&h] { return !h.id.isEmpty() && h.id.size() <= 32 && h.root.size() == 32 && u8(h.name) <= 255; };
        if (!joint) {
            if (!h.parse(b.field[4]) || !sizes() || setHeadTarget(key, h.id) != target) return Rejected;
        } else {
            JointRec j;
            GrantRec g;
            if (!j.parse(b.field[8]) || !j.grant || !h.parse(j.head) || !g.parse(j.grant->body) || !sizes()) return Rejected;
            const SignedGrantRec sg = *j.grant;
            // 1.1 a valid grant: number 1 or more, id 1 to 32 B, 1 to 8 distinct keys of 32 B, required 1 to min(4, keys)
            const quint64 n = quint64(g.keys.size());
            if (sg.key.size() != 32 || g.number < 1 || g.id.isEmpty() || g.id.size() > 32 || n < 1 || n > 8 || g.required < 1
                || g.required > qMin<quint64>(4, n))
                return Rejected;
            for (int i = 0; i < g.keys.size(); ++i)
                if (g.keys[i].size() != 32 || g.keys.indexOf(g.keys[i]) != i) return Rejected;
            // 1.3: the owner's target, the grant's id at most 16 B, no name; signed by a grant key; exactly `required`
            // cosigs, each signer once and in range
            if (setHeadTarget(sg.key, g.id) != target || h.id != g.id || h.id.size() > 16 || !h.name.isEmpty()
                || !g.keys.contains(key) || quint64(j.cosigs.size()) != g.required)
                return Rejected;
            QList<quint64> seen;
            for (const CoSigRec &c : std::as_const(j.cosigs)) {
                if (c.signer >= n || seen.contains(c.signer)) return Rejected;
                seen << c.signer;
            }
            const QByteArray grantIn = QByteArray("ed3k v1 set grant") + sg.body;
            sigs << [sg, grantIn] { return signaturesValid(sg.sigs, sg.key, grantIn); };
            const QByteArray in = QByteArray("ed3k v1 joint head") + target + be64(g.number) + j.head;
            for (const CoSigRec &c : std::as_const(j.cosigs)) {
                const QByteArray signerKey = g.keys[int(c.signer)];
                const QList<SignatureMsg> cs = c.sigs;
                sigs << [cs, signerKey, in] { return signaturesValid(cs, signerKey, in); };
            }
            e.rank = g.number;
        }
        e.seq = h.seq;
        e.tie = h.root;
        break;
    }
    case Kind::Member: {
        // file-set.md 6: `member` only, set 32 B, name at most 255 B; the target cannot be checked
        SetRefRec r;
        if (!b.only(5) || !r.parse(b.field[5]) || r.set.size() != 32 || u8(r.name) > 255) return Rejected;
        e.group = r.set;
        break;
    }
    case Kind::Hidden: {
        // hidden-set.md 3: `sealed` only, data 12 to 256 B, signed over base; the target of signer's day, the day
        // before or after; deleted 48 h after its day began at the latest
        SealedRec x;
        if (!b.only(7) || !x.parse(b.field[7]) || x.data.size() < 12 || x.data.size() > 256) return Rejected;
        const QByteArray base = H("ed3k v1 hidden head", key, 16);
        const qint64 day = t / kDay;
        qint64 at = -1;
        for (qint64 d = day - 1; d <= day + 1 && at < 0; ++d)
            if (H("ed3k v1 hidden head target", base + be64(quint64(d)), 16) == target) at = d;
        if (at < 0) return Rejected;
        e.end = qMin(e.expires, at * kDay + 2 * kDay);
        e.seq = x.seq;
        e.tie = x.data;
        signFor = base;
        break;
    }
    case Kind::Part: {
        // multi-author-set.md 3.4: `part` only, sizes, the target from its fields; a certificate valid for the
        // signing key, not expired, and the record not outliving it
        PartRec p;
        if (!b.only(9) || !p.parse(b.field[9]) || p.setKey.size() != 32 || p.id.isEmpty() || p.id.size() > 32
            || p.root.size() != 32)
            return Rejected;
        QByteArray issuer;
        if (p.cert) {
            const CertRec c = *p.cert;
            if (c.issuer.size() != 32 || u8(c.name) > 64 || (c.expires && (c.expires <= now || b.expires > c.expires)))
                return Rejected;
            issuer = c.issuer;
            const QByteArray in = QByteArray("ed3k v1 part cert") + key + be64(c.expires) + c.name.toUtf8();
            sigs << [c, in] { return signaturesValid(c.sigs, c.issuer, in); };
        }
        if (H("ed3k v1 parts", p.setKey + p.id + issuer, 16) != target) return Rejected;
        e.seq = p.seq;
        e.tie = p.root;
        break;
    }
    case Kind::Anon:                                           // hops.md 4.3: expires and nothing else
        if (b.present || b.other) return Rejected;
        e.data = nodeIdOf(key);
        break;
    case Kind::Gate: {
        // hops.md 4.3: `gates` only, 1 to 4, each a node at an acceptable address and an 8 B gate; the target of
        // signer's node ID
        GatesRec g;
        if (!b.only(10) || !g.parse(b.field[10]) || g.gates.isEmpty() || g.gates.size() > 4) return Rejected;
        for (const GateRec &x : std::as_const(g.gates))
            if ((x.node.size() != 22 && x.node.size() != 34) || x.gate.size() != 8
                || !acceptable(Endpoint::fromWire(QByteArrayView(x.node).sliced(16)), m_rs.m_named))
                return Rejected;
        if (H("ed3k v1 gate", nodeIdOf(key), 16) != target || g.issued > now + quint64(kHour)) return Rejected;
        e.rank = g.issued;
        e.tie = s.body;                                        // equal issued: the lower body (spec 334c62b)
        break;
    }
    case Kind::Alias: {
        // alias.md 1, 3: `alias` only, sizes, the target from scheme and id; usenet-post.md 6.1: checked at most
        // an hour ahead
        AliasRec a;
        if (!b.only(11) || !a.parse(b.field[11])) return Rejected;
        const QByteArray scheme = a.scheme.toUtf8();
        if (!validScheme(scheme) || a.id.isEmpty() || a.id.size() > 64 || a.root.size() != 32 || u8(a.name) > 255
            || u8(a.entry) > 255 || u8(a.password) > 128 || a.checked > now + kHour)
            return Rejected;
        if (H("ed3k v1 alias", char(scheme.size()) + scheme + a.id, 16) != target) return Rejected;
        // alias.md 3 (spec 334c62b): records, sites and limits per claim tuple (root, rel, entry, password), not per
        // root, so a forged password, entry or rel does not inherit honest sites' count
        {
            const QByteArray entry = a.entry.toUtf8(), password = a.password.toUtf8();
            e.group = a.root + be64(a.rel) + be64(quint64(entry.size())) + entry + password;
            e.same = a.root + be64(a.rel) + entry + password;  // the order's tie: H(page, salt || these), alias.md 3
        }
        e.data = a.root;                                       // the record shown: lowest H(page, salt || root || key)
        break;
    }
    case Kind::Name: {
        // name.md 3.2: `name` only, sizes and grammar; signed by the zone, or by a key it delegated to
        NameRec n;
        if (!b.only(12) || !n.parse(b.field[12])) return Rejected;
        const QByteArray label = n.label.toUtf8();
        int linkBytes = 0;
        for (const QString &l : std::as_const(n.links)) {
            const QByteArray x = l.toUtf8();
            if (x.size() < 6 || !x.startsWith("ed3k:")) return Rejected;
            linkBytes += int(x.size());
        }
        if (n.zone.size() != 32 || !validLabelName(label) || n.links.size() > 4 || linkBytes > 512
            || (!n.sub.isEmpty() && n.sub.size() != 32))
            return Rejected;
        if (n.delegation) {
            // 2: a valid delegation (key not the root, issued at most an hour ahead, 90 days at most, not passed,
            // scope bit 0), the record signed by its key and not outliving it
            const DelegationRec d = *n.delegation;
            if (d.key.size() != 32 || d.key == n.zone || d.issued > now + kHour || d.expires <= d.issued
                || d.expires - d.issued > quint64(90 * kDay) || d.expires <= now || !(d.scope & 1) || key != d.key
                || b.expires > d.expires)
                return Rejected;
            const QByteArray in = QByteArray("ed3k v1 delegation") + n.zone + d.key + be64(d.issued) + be64(d.expires)
                                  + be64(d.scope);
            const QByteArray zone = n.zone;
            sigs << [d, zone, in] { return signaturesValid(d.sigs, zone, in); };
            e.rank = d.issued;
        } else if (key != n.zone) {
            return Rejected;
        }
        if (H("ed3k v1 name", n.zone + label, 16) != target) return Rejected;
        e.seq = n.seq;
        e.same = n.encode();                                   // the canonical Name (name.md 3.2, spec 334c62b)
        e.tie = s.body;                                        // lower body as received, not re-encoded
        break;
    }
    case Kind::Claim: {
        // name.md 4.2: `claim` only, a global label and a 32 B zone; the target from the name
        ClaimRec c;
        if (!b.only(13) || !c.parse(b.field[13])) return Rejected;
        const QByteArray name = c.name.toUtf8();
        if (!validGlobalLabel(name) || c.zone.size() != 32 || H("ed3k v1 name claim", name, 16) != target) return Rejected;
        e.group = c.zone;
        break;
    }
    default:
        return Rejected;
    }
    e.page = pageOf(k, e);
    sigs << [s, kind, signFor, key] { return signatureValid(s, kind, signFor, key); };   // the record's own, last
    switch (kind) {
    case Kind::Head: case Kind::Hidden: case Kind::Gate: case Kind::Name: return placeOne(k, target, e, signer, sigs);
    case Kind::Member: case Kind::Alias: case Kind::Claim: return placeShared(k, target, e, signer, sigs);
    default: return placeOwn(k, target, key, e, true, sigs, signer);   // NOTE, PART, ANON: one per publisher key
    }
}

StoreResult KindStore::putPeer(Kind kind, const QByteArray &target, const From &from, const PeerRec &p, qint64 t)
{
    // live.md 5.1, pubsub.md 5: a source record with a shorter lifetime, bound to the connection
    PeerRec q = p;
    if ((kind != Kind::Live && kind != Kind::Sub) || target.size() != 16 || from.id.size() != 16 || !bind(&q, from.ep))
        return Rejected;
    Item e = fromStore(from.ep, t);
    q.id = from.id;
    e.p = q;
    e.key = from.id;
    e.expires = e.end = t + lifetime(int(kind));
    e.page = pageOf(int(kind), e);
    return placeOwn(int(kind), target, from.id, e, false, {});
}

StoreResult KindStore::putFriend(const QByteArray &target, const From &from, const QByteArray &sealed, qint64 t)
{
    // friend.md 4: size only, exactly 384 B; bound to the connection, a new record replaces the publisher's old one
    if (sealed.size() != 384 || target.size() != 16 || from.id.size() != 16) return Rejected;
    Item e = fromStore(from.ep, t);
    e.data = sealed;
    e.key = from.id;
    e.expires = e.end = t + lifetime(int(Kind::Friend));
    e.page = pageOf(int(Kind::Friend), e);
    return placeOwn(int(Kind::Friend), target, from.id, e, false, {});
}

StoreResult KindStore::putMail(const QByteArray &target, const QByteArray &sealed, const Endpoint &from, qint64 t)
{
    // mail.md 4: size only, exactly 1,024 B
    if (sealed.size() != 1024 || target.size() != 16) return Rejected;
    const QByteArray bk = bucketKey(int(Kind::Mail), target);
    auto bt = m_buckets.find(bk);
    const bool have = bt != m_buckets.end();
    const QByteArray id = QCryptographicHash::hash(sealed, QCryptographicHash::Sha256).left(16);
    // the same bytes again: STORED before any limit, nothing changes, counted nowhere again
    if (have && bt->items.contains(id)) return Stored;
    Item e = fromStore(from, t);
    e.data = sealed;
    e.key = id;
    // each record lives 8 days from its own arrival here (mail.md 4, spec 334c62b: they all ended with the first)
    e.expires = e.end = t + lifetime(int(Kind::Mail));
    e.bytes = itemBytes(e);
    // address limits per target, then over all targets (REJECTED), then the target's room (FULL)
    if (!e.exempt && have && (bt->hosts.value(e.host, 0) >= 256 || bt->sites.value(e.site, 0) >= 512)) return Rejected;
    if (overAll(int(Kind::Mail), e, false, false)) return Rejected;
    if (have && bt->items.size() >= mailPerTarget) {
        full(int(Kind::Mail), target, t);
        return Full;
    }
    if (busy(true, 0, e.bytes, !have)) return BusyResult;
    if (!have) m_rs.m_bytes += RecordStore::kTargetBytes;
    Bucket &b = m_buckets[bk];
    if (!b.epoch)                                              // held anew: a new order
        do b.epoch = QRandomGenerator::system()->generate64(); while (!b.epoch);
    add(bk, b, id, e);
    b.arrival << id;
    return Stored;
}

StoreResult KindStore::putAd(Kind kind, const QByteArray &target, const From &from, const PeerRec &p, const SignedMsg &ad,
                             qint64 t)
{
    // proxy.md 9, service.md 5.1: a source record and its ad, signed under the connection's key
    PeerRec q = p;
    if ((kind != Kind::Proxy && kind != Kind::Svc) || target.size() != 16 || from.id.size() != 16 || from.key.size() != 32
        || !bind(&q, from.ep))
        return Rejected;
    const int k = int(kind);
    Body b;
    if (signedSize(ad) > kMaxSigned || !b.parse(ad.body) || !b.only(kind == Kind::Proxy ? 14 : 15)) return Rejected;
    const quint64 now = quint64(qMax<qint64>(0, t));
    if (b.expires <= now || b.expires > now + quint64(lifetime(k) + kHour)) return Rejected;
    if (kind == Kind::Proxy) {
        ProxyAdRec x;
        if (!x.parse(b.field[14])) return Rejected;
        const QByteArray host = x.host.toUtf8();
        if (host.isEmpty() || host.size() > 253 || H("ed3k v1 proxy", host, 16) != target) return Rejected;
    } else {
        // the name's grammar and shard; unit 1 to 4; CREDIT only with a price, BALANCE only with a pay_url; info and
        // offer at most 384 B together
        ServiceAdRec x;
        if (!x.parse(b.field[15])) return Rejected;
        const QByteArray svc = x.svc.toUtf8();
        const char shard = char(quint8(from.id[0]) % 8);
        if (!validServiceName(svc) || H("ed3k v1 service", svc + shard, 16) != target || x.unit < 1 || x.unit > 4
            || ((x.pay & 1) && !x.price) || ((x.pay & 2) && x.payUrl.isEmpty()) || u8(x.info) + u8(x.offer) > 384
            || (!x.payUrl.isEmpty() && (u8(x.payUrl) > 256 || !httpsUrl(x.payUrl))))
            return Rejected;
    }
    Item e = fromStore(from.ep, t);
    q.id = from.id;
    e.p = q;
    e.s = ad;
    e.s.key = 0;
    e.key = from.key;
    e.expires = e.end = qint64(b.expires);
    e.page = pageOf(k, e);
    const QByteArray key = from.key;
    const QList<std::function<bool()>> sigs{[ad, kind, target, key] { return signatureValid(ad, kind, target, key); }};
    return placeOwn(k, target, from.id, e, true, sigs);       // one per publisher node ID, a later expires newer
}

// 10.3 "Paging": H("ed3k v1 page", salt || ...): a note and a part by the publisher key, the kinds paged as sources by
// node ID, a MEMBER, ALIAS or CLAIM record by its group and key (file-set.md 6, alias.md 3, name.md 4.2)
QByteArray KindStore::pageOf(int kind, const Item &e) const
{
    switch (Kind(kind)) {
    case Kind::Note: case Kind::Part: return m_rs.page(e.key);
    case Kind::Anon: return m_rs.page(e.data);
    case Kind::Live: case Kind::Sub: case Kind::Friend: case Kind::Proxy: case Kind::Svc: return m_rs.page(e.p.id.isEmpty() ? e.key : e.p.id);
    case Kind::Member: case Kind::Claim: return m_rs.page(e.group, e.key);
    case Kind::Alias: return m_rs.page(e.data, e.key);
    default: return {};
    }
}

void KindStore::findGroups(int kind, const Bucket &b, quint32 offset, KadAnswerMsg *a, qint64 t) const
{
    // one record per group, the one with the lowest page; groups by most sites, then H(page, salt || group)
    QMap<QByteArray, const Item *> best;
    for (const Item &x : b.items)
        if (x.end > t && (!best.contains(x.group) || x.page < best.value(x.group)->page)) best.insert(x.group, &x);
    struct G { int sites; QByteArray page; const Item *e; };
    QList<G> l;
    for (auto it = best.constBegin(); it != best.constEnd(); ++it)
        l << G{siteCount(b, it.key(), t), m_rs.page(kind == int(Kind::Alias) ? it.value()->same : it.key()), it.value()};
    std::sort(l.begin(), l.end(), [](const G &x, const G &y) { return x.sites != y.sites ? x.sites > y.sites : x.page < y.page; });
    QList<SignedMsg> &out = kind == int(Kind::Member) ? a->sets : kind == int(Kind::Alias) ? a->aliases : a->names;
    for (qsizetype i = offset; i < l.size(); ++i) {
        if (out.size() >= 16) { a->more = true; break; }
        SignedMsg s = l[i].e->s;
        s.key = keyIndex(a, l[i].e->key);
        out << s;
        a->sites << quint64(l[i].sites);
    }
}

void KindStore::find(Kind kind, const QByteArray &target, quint32 offset, KadAnswerMsg *a, qint64 t) const
{
    const int k = int(kind);
    if (kind == Kind::Anon) {                                  // hops.md 4.3 (spec 334c62b): `anon` records only
        findAnon(target, offset, a, t, true);
        return;
    }
    const auto bt = m_buckets.constFind(bucketKey(k, target));
    if (kind == Kind::Mail) {
        // mail.md 4: up to 256 from `offset` in order of arrival; mail_epoch always, 0 when none is held
        if (bt == m_buckets.constEnd() || bt->items.isEmpty()) return;
        a->mailEpoch = bt->epoch;
        for (qsizetype i = offset; i < bt->arrival.size(); ++i) {
            if (a->mail.size() >= 256) { a->more = true; break; }
            a->mail << bt->items.value(bt->arrival[i]).data;
        }
        return;
    }
    if (bt == m_buckets.constEnd()) return;
    if (kind == Kind::Member || kind == Kind::Alias || kind == Kind::Claim) return findGroups(k, *bt, offset, a, t);
    if (kind == Kind::Head || kind == Kind::Hidden || kind == Kind::Gate || kind == Kind::Name) {
        const auto it = bt->items.constFind(QByteArray());     // the target's one record
        if (offset || it == bt->items.constEnd() || it->end <= t) return;
        SignedMsg s = it->s;
        s.key = keyIndex(a, it->key);
        if (kind == Kind::Gate) a->gate = s;
        else if (kind == Kind::Name) a->names << s;
        else a->sets << s;
        return;
    }
    QList<const Item *> l;
    for (const Item &x : bt->items)
        if (x.end > t) l << &x;
    std::sort(l.begin(), l.end(), [](const Item *x, const Item *y) { return x->page < y->page; });
    // per answer: 100 notes, LIVE and SUB sources (10.3), 16 parts (multi-author-set.md 3.4), 32 friend records
    // (friend.md 4, `more` never set), 64 ads (proxy.md 9)
    const int max = kind == Kind::Part ? 16 : kind == Kind::Friend ? 32 : kind == Kind::Proxy || kind == Kind::Svc ? 64 : 100;
    int n = 0;
    for (qsizetype i = offset; i < l.size(); ++i) {
        if (n >= max) {
            if (kind != Kind::Friend) a->more = true;
            break;
        }
        ++n;
        const Item &x = *l[i];
        SignedMsg s = x.s;
        if (isSigned(k)) s.key = keyIndex(a, x.key);
        switch (kind) {
        case Kind::Note: a->notes << s; break;
        case Kind::Part: a->sets << s; break;
        case Kind::Friend: a->friends << x.data; break;
        case Kind::Proxy: a->sources << x.p; a->proxies << s; break;
        case Kind::Svc: a->sources << x.p; a->services << s; break;
        default: a->sources << x.p; break;                     // LIVE, SUB
        }
    }
}

void KindStore::findAnon(const QByteArray &target, quint32 offset, KadAnswerMsg *a, qint64 t, bool alone) const
{
    // 10.3 "Paging": after `sources`, by H(page, salt || node ID); `offset` counts the sources first; 100 together.
    // A search of kind ANON (alone): the anon records only, `offset` counting them
    const auto bt = m_buckets.constFind(bucketKey(int(Kind::Anon), target));
    if (bt == m_buckets.constEnd() || a->more) return;
    qint64 sources = 0;
    if (const auto st = m_rs.m_sources.constFind(target); !alone && st != m_rs.m_sources.constEnd())
        for (const auto &s : st->byNode) sources += s.expires > t;
    QList<const Item *> l;
    for (const Item &x : bt->items)
        if (x.end > t) l << &x;
    std::sort(l.begin(), l.end(), [](const Item *x, const Item *y) { return x->page < y->page; });
    for (qsizetype i = qMax<qint64>(0, qint64(offset) - sources); i < l.size(); ++i) {
        if (a->sources.size() + a->anon.size() / 16 >= 100) { a->more = true; break; }
        a->anon += l[i]->data;
    }
}

bool KindStore::spill(const QByteArray &target, int kind, qint64 t) const { return m_full.value(bucketKey(kind, target), 0) > t; }

void KindStore::expire(qint64 t)
{
    for (auto it = m_buckets.begin(); it != m_buckets.end();) {
        Bucket &b = *it;
        const int kind = int(quint8(it.key()[0]));
        QList<QByteArray> gone;
        // MEMBER, ALIAS, CLAIM: a group counts for its key and site at least half the lifetime from its store, also
        // when the record expired earlier (10.8, spec 334c62b); kept so, but no longer answered
        const bool quota = kind == int(Kind::Member) || kind == int(Kind::Alias) || kind == int(Kind::Claim);
        for (auto x = b.items.constBegin(); x != b.items.constEnd(); ++x)
            if (x->end <= t && (!quota || x->stored + lifetime(kind) / 2 <= t)) gone << x.key();
        for (const QByteArray &id : std::as_const(gone)) drop(b, kind, id);
        // third audit, N2: one kept for the quota only keeps its key, group, site and times, not its body. Review of
        // 0862668, H-1: it still counts as a record of its host and site and of the node, at its reduced size, as
        // RecordStore::toQuota (these kinds have no limit of their own over all targets: overall() is -1)
        for (Item &x : b.items)
            if (x.end <= t && !x.quotaOnly) {
                m_rs.count(x.host, x.site, x.bytes, -1);
                x.s = SignedMsg();
                x.p = PeerRec();
                x.data.clear();
                x.bytes = itemBytes(x);
                x.quotaOnly = true;
                m_rs.count(x.host, x.site, x.bytes, 1);
            }
        if (kind == int(Kind::Mail) && !gone.isEmpty()) {
            // a record left the order: a new random mail_epoch, so readers fetch again from 0 (mail.md 4, spec
            // 334c62b); expire() runs every few minutes, which batches it
            b.arrival.removeIf([&b](const QByteArray &id) { return !b.items.contains(id); });
            do b.epoch = QRandomGenerator::system()->generate64(); while (!b.epoch);
        }
        if (b.items.isEmpty()) {
            b.arrival.clear();
            b.epoch = 0;
        }
        for (auto g = b.groupSites.begin(); g != b.groupSites.end();) {
            g->removeIf([t](const auto &s) { return s.value() <= t; });
            g = g->isEmpty() ? b.groupSites.erase(g) : std::next(g);
        }
        for (auto r = b.refused.begin(); r != b.refused.end();) {
            r->sites.removeIf([t](const auto &s) { return s.value() <= t; });
            r = r->sites.isEmpty() ? b.refused.erase(r) : std::next(r);
        }
        charge(b);
        if (b.items.isEmpty() && b.groupSites.isEmpty() && b.refused.isEmpty()) {
            m_rs.m_bytes -= RecordStore::kTargetBytes;
            it = m_buckets.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_full.begin(); it != m_full.end();) it = it.value() <= t ? m_full.erase(it) : std::next(it);
}

void KindStore::rePage()
{
    for (auto it = m_buckets.begin(); it != m_buckets.end(); ++it) {
        const int kind = int(quint8(it.key()[0]));
        for (Item &x : it->items) x.page = pageOf(kind, x);
    }
}

int KindStore::held(Kind kind, const QByteArray &target) const
{
    const auto bt = m_buckets.constFind(bucketKey(int(kind), target));
    return bt == m_buckets.constEnd() ? 0 : int(bt->items.size());
}

QSet<QByteArray> KindStore::heldKeysForTests(Kind kind, const QByteArray &target) const
{
    QSet<QByteArray> keys;
    const auto bt = m_buckets.constFind(bucketKey(int(kind), target));
    if (bt != m_buckets.constEnd())
        for (const Item &x : bt->items) keys.insert(x.key);
    return keys;
}

QByteArray KindStore::siteForTests(Kind kind, const QByteArray &target, const QByteArray &id) const
{
    const auto bt = m_buckets.constFind(bucketKey(int(kind), target));
    return bt == m_buckets.constEnd() ? QByteArray() : bt->items.value(id).site;
}

int KindStore::sites(Kind kind, const QByteArray &target, const QByteArray &group, qint64 t) const
{
    const auto bt = m_buckets.constFind(bucketKey(int(kind), target));
    return bt == m_buckets.constEnd() ? 0 : siteCount(*bt, group, t);
}

void KindStore::trimRefused(Bucket &b, const QByteArray &keep) const
{
    while (b.refused.size() > refusedPerTarget) {              // the one with fewest sites goes, the earliest remembered
        auto worst = b.refused.begin();
        for (auto it = b.refused.begin(); it != b.refused.end(); ++it)
            if (it.key() != keep
                && (worst.key() == keep || it->sites.size() < worst->sites.size()
                    || (it->sites.size() == worst->sites.size() && it->since < worst->since)))
                worst = it;
        b.refused.erase(worst);
    }
}

int KindStore::refusedZones(Kind kind, const QByteArray &target) const
{
    const auto bt = m_buckets.constFind(bucketKey(int(kind), target));
    return bt == m_buckets.constEnd() ? 0 : int(bt->refused.size());
}

int KindStore::refusedSites(Kind kind, const QByteArray &target, const QByteArray &group) const
{
    const auto bt = m_buckets.constFind(bucketKey(int(kind), target));
    return bt == m_buckets.constEnd() ? 0 : int(bt->refused.value(group).sites.size());
}

bool KindStore::answer(const KadRequestMsg &m, const From &from, bool over, KadAnswerMsg *a, qint64 t)
{
    const int k = m.kind;
    if (m.search) {                                            // of a Query only `offset` (10.3 "Paging")
        find(Kind(k), m.target, m.search->offset, a, t);
        return true;
    }
    if (!m.store) return true;
    const StoreMsg &s = *m.store;
    // 10.7: signer not 32 B makes a request of a kind using it MALFORMED; the others ignore it
    if (usesSigner(k) && !s.signer.isEmpty() && s.signer.size() != 32) return false;
    const bool signer = usesSigner(k) && !s.signer.isEmpty();
    const QByteArray key = signer ? s.signer : from.key;
    const auto is = [k](std::initializer_list<Kind> l) {
        for (Kind x : l)
            if (int(x) == k) return true;
        return false;
    };
    const bool source = is({Kind::Live, Kind::Sub, Kind::Proxy, Kind::Svc}), head = is({Kind::Head, Kind::Hidden, Kind::Part});
    const bool anon = is({Kind::Anon, Kind::Gate}), names = is({Kind::Name, Kind::Claim});
    // 10.3 "Order of checks", step 3: a Store holding no record of `kind` is MALFORMED
    if (!((s.source && source) || (s.note && k == int(Kind::Note)) || (s.head && head) || (!s.members.isEmpty() && k == int(Kind::Member))
          || (s.sealed && k == int(Kind::Friend)) || (s.anon && anon) || (!s.aliases.isEmpty() && k == int(Kind::Alias))
          || (!s.names.isEmpty() && names) || (!s.mail.isEmpty() && k == int(Kind::Mail))))
        return false;
    // one result per record in the order of the Store's fields (10.3): BUSY for all over the rate, REJECTED for one
    // after the 256th or not of `kind`
    int i = 0;
    const auto put = [&](bool mine, const std::function<StoreResult()> &f) {
        const StoreResult r = over ? BusyResult : i >= kStoreMax || !mine ? Rejected : f();
        a->results << quint64(r);
        ++i;
    };
    const auto one = [&](const SignedMsg &x) { return putSigned(Kind(k), m.target, x, key, from.ep, t, signer); };
    const auto no = [] { return Rejected; };
    if (s.source)
        put(source, [&] {
            if (k == int(Kind::Live) || k == int(Kind::Sub)) return putPeer(Kind(k), m.target, from, *s.source, t);
            const std::optional<SignedMsg> &ad = k == int(Kind::Proxy) ? s.proxy : s.service;
            return ad ? putAd(Kind(k), m.target, from, *s.source, *ad, t) : Rejected;   // both required
        });
    for (qsizetype n = 0; n < s.files.size(); ++n) put(false, no);
    if (s.note) put(k == int(Kind::Note), [&] { return one(*s.note); });
    if (s.head) put(head, [&] { return one(*s.head); });
    for (const SignedMsg &x : s.members) put(k == int(Kind::Member), [&] { return one(x); });
    if (s.sealed) put(k == int(Kind::Friend), [&] { return putFriend(m.target, from, *s.sealed, t); });
    if (s.anon) put(anon, [&] { return one(*s.anon); });
    for (const SignedMsg &x : s.aliases) put(k == int(Kind::Alias), [&] { return one(x); });
    for (const SignedMsg &x : s.names) put(names, [&] { return one(x); });
    for (const QByteArray &x : s.mail) put(k == int(Kind::Mail), [&] { return putMail(m.target, x, from.ep, t); });
    while (i < s.records) put(false, no);              // past the items read of a field: all after the 256th
    a->spill = spill(m.target, k, t);
    return true;
}

} // namespace mx::ed3k
