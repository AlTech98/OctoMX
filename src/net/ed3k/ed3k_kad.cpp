// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_kad.h"

#include <QtNetwork/QNetworkInterface>
#include <limits>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSaveFile>

#include "ed3k_kinds.h"
#include "ed3k_words.h"

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(Q_OS_LINUX) || defined(Q_OS_DARWIN)
#include <time.h>
#endif

namespace mx::ed3k {

namespace {
constexpr int kBucket = 10, kAlpha = 3, kPerAnswer = 16, kStoreRecords = 256;   // records in one Store at most (10.3)
// the site of a host's key (groupKey): 3 of its 4 bytes, or 6 of the 8 of IPv6 and the mark
QByteArray siteOf(const QByteArray &host) { return host.size() == 9 ? host.left(6) + '6' : host.left(3); }
constexpr qint64 kMin = 60 * 1000;
qint64 nowSec() { return QDateTime::currentSecsSinceEpoch(); }
qint64 minute() { return 60 * Node::second(); }             // the waits of 10.2 (shorter in tests)

int commonBits(QByteArrayView a, QByteArrayView b)
{
    for (int i = 0; i < int(qMin(a.size(), b.size())); ++i)
        if (const quint8 x = quint8(a[i] ^ b[i])) return i * 8 + int(qCountLeadingZeroBits(x));
    return 128;
}
} // namespace

// ---------------------------------------------------------------- diversity
bool Diversity::fits(const Endpoint &e) const
{
    if (m_named && isPrivate(e)) return true;
    for (int g = 0; g < 3; ++g)
        if (m_n.value(char('0' + g) + groupKey(e, Group(g)), 0) >= m_max[g]) return false;
    return true;
}

void Diversity::add(const Endpoint &e)
{
    for (int g = 0; g < 3; ++g) ++m_n[char('0' + g) + groupKey(e, Group(g))];
}

// ---------------------------------------------------------------- records of a storing node
namespace {
constexpr qint64 kSourceLife = 5 * 3600;
// What a record takes in the heap: the allocator's chunks (glibc: the size and 8 bytes, in steps of 16, at
// least 32) of every byte array and string, the record in its list, its slot in the hashes. Measured against
// the allocator in tst_ed3k_router storeMemory.
qint64 chunk(qint64 n) { return n <= 0 ? 0 : qMax<qint64>(32, (n + 8 + 15) & ~qint64(15)); }
qint64 heap(const QByteArray &b) { return b.isEmpty() ? 0 : chunk(16 + b.size() + 1); }
qint64 heap(const QString &s) { return s.isEmpty() ? 0 : chunk(16 + 2 * (s.size() + 1)); }
constexpr qint64 kEntrySlot = 224, kSourceSlot = 140;   // map nodes and list room per record, and its counts
} // namespace

int RecordStore::sourceBytes(const Source &s)
{
    return int(sizeof(Source) + kSourceSlot + heap(s.p.id) + heap(s.p.ep4) + heap(s.p.ep6) + heap(s.p.relays4) + heap(s.p.relays6)
               + heap(s.name) + heap(s.host) + heap(s.site) + heap(s.page) + heap(s.p.id) /* its key in the hash */);
}

int RecordStore::entryBytes(const Entry &e)
{
    qint64 n = sizeof(Entry) + kEntrySlot + heap(e.s.body) + chunk(16 + e.s.sigs.size() * qint64(sizeof(SignatureMsg)));
    for (const SignatureMsg &g : e.s.sigs) n += heap(g.sig);
    const FileInfo &f = *e.rec.file;
    n += heap(f.root) + heap(f.ed2k) + heap(f.name) + heap(f.artist) + heap(f.album) + heap(f.title) + heap(f.codec);
    n += heap(e.ext) + heap(e.codec) + chunk(16 + e.words.size() * qint64(sizeof(QString)));
    for (const QString &w : e.words) n += heap(w);
    return int(n + heap(e.key) + heap(e.host) + heap(e.site) + heap(e.page));
}

RecordStore::RecordStore(bool named) : m_named(named)
{
    m_kinds = std::make_unique<KindStore>(*this);
    newPageSalt(randomBytes(32));
}

RecordStore::~RecordStore() = default;

// every record moves to the new order at once
void RecordStore::newPageSalt(const QByteArray &salt)
{
    m_pageSalt = salt;
    m_pageSaltAt = nowSec();
    for (Sources &t : m_sources)
        for (auto it = t.byNode.begin(); it != t.byNode.end(); ++it) it->page = page(it.key());
    for (Keyword &k : m_files)
        for (QList<Entry> &l : k.byRoot)
            for (Entry &e : l) e.page = page(e.rec.file->root, e.key);
    if (m_kinds) m_kinds->rePage();
}

// 10.3 "Paging": records by H("ed3k v1 page", salt || root || publisher key), sources by H(.., salt || node ID); the
// salt is the random value of the node the spec asks for there
QByteArray RecordStore::keepRank(QByteArrayView target, QByteArrayView group, QByteArrayView site) const
{
    QByteArray in = m_pageSalt;
    in.append(target.data(), target.size());
    in.append(group.data(), group.size());
    in.append(site.data(), site.size());
    return H("ed3k v1 keep", in, 32);
}

QByteArray RecordStore::page(QByteArrayView a, QByteArrayView b) const
{
    QByteArray in = m_pageSalt;
    in.append(a.data(), a.size());
    in.append(b.data(), b.size());
    return H("ed3k v1 page", in, 16);
}

void RecordStore::count(const QByteArray &host, const QByteArray &site, int bytes, int d)
{
    int &n = m_perHost[host];
    n += d;
    if (n <= 0) m_perHost.remove(host);
    int &m = m_perSite[site];
    m += d;
    if (m <= 0) m_perSite.remove(site);
    qint64 &b = m_siteBytes[site];
    b += qint64(d) * bytes;
    if (m <= 0 || b <= 0) m_siteBytes.remove(site);
    m_records += d;
    m_bytes += qint64(d) * bytes;
}

bool RecordStore::overShare(const QByteArray &site, int bytes) const
{
    const int n = m_perSite.value(site, 0);
    if (n <= 0 || siteShare <= 0) return false;                // a site holding nothing: only the node's room (BUSY)
    return n >= (maxRecords - m_records) / siteShare || m_siteBytes.value(site, 0) + bytes > (maxBytes - m_bytes) / siteShare;
}

// third audit, N2: a record kept only so that its file counts for its key and site (10.8) keeps what that needs, its
// key, site and store time (and its root, the entry's place). Review of 0862668, H-1: it still counts as a record of
// its host and site and of the node (maxPerHost, maxPerSite, maxRecords) until it goes, half the kind's lifetime
// after its store, and in the bytes at its reduced size; so short `expires` or new keys never get a host or site
// past its bounds, and a renewal of it replaces a record that counted
void RecordStore::toQuota(Entry &e)
{
    count(e.host, e.site, e.bytes, -1);
    RecordMsg r;
    r.expires = e.rec.expires;
    r.file.emplace();
    r.file->root = e.rec.file->root;
    e.rec = r;
    e.s = SignedMsg();
    e.words.clear();
    e.ext.clear();
    e.codec.clear();
    e.page.clear();
    e.bytes = entryBytes(e);
    e.quotaOnly = true;
    count(e.host, e.site, e.bytes, 1);
}

int RecordStore::quotaHeld() const
{
    int n = 0;
    for (const Keyword &k : m_files)
        for (const QList<Entry> &l : k.byRoot)
            for (const Entry &e : l) n += e.quotaOnly;
    return n + m_kinds->quotaHeldForTests();
}

void RecordStore::account(Keyword &k, const QList<Entry> &held, int d)
{
    QSet<QByteArray> keys, sites;
    for (const Entry &e : held) {
        count(e.host, e.site, e.bytes, d);
        keys.insert(e.key);
        sites.insert(e.site);
    }
    for (const QByteArray &x : std::as_const(keys))
        if ((k.keyFiles[x] += d) <= 0) k.keyFiles.remove(x);
    for (const QByteArray &x : std::as_const(sites))
        if ((k.siteFiles[x] += d) <= 0) k.siteFiles.remove(x);
}

StoreResult RecordStore::putSource(const QByteArray &target, const QByteArray &id, const PeerRec &p, const QString &name,
                                   const Endpoint &from, qint64 t)
{
    Source s;
    s.p = p;
    s.p.id = id;
    s.name = name;
    s.host = groupKey(from, Group::Host);
    s.site = groupKey(from, Group::Site);
    s.expires = t + kSourceLife;
    s.page = page(id);
    s.bytes = sourceBytes(s);
    const auto at = m_sources.constFind(target);
    const Source *old = nullptr;
    if (at != m_sources.constEnd())
        if (const auto o = at->byNode.constFind(id); o != at->byNode.constEnd()) old = &*o;
    // a renewal without a name keeps the name held (10.3, spec 334c62b); a non-empty one replaces it
    if (old && name.isEmpty() && !old->name.isEmpty()) {
        s.name = old->name;
        s.bytes = sourceBytes(s);
    }
    // address limits first (ip-diversity 2.4): a renewal counts as new at a host or site holding no record of
    // that node there; over a limit the held record stays as it is
    const bool newHost = !old || old->host != s.host, newSite = !old || old->site != s.site;
    if (!exempt(from)) {
        const int host = at == m_sources.constEnd() ? 0 : at->hosts.value(s.host, 0);
        const int site = at == m_sources.constEnd() ? 0 : at->sites.value(s.site, 0);
        if ((newHost && (host >= 8 || m_perHost.value(s.host, 0) >= maxPerHost))
            || (newSite && (site >= 32 || m_perSite.value(s.site, 0) >= maxPerSite || overShare(s.site, s.bytes))))
            return Rejected;
    }
    if (!old && at != m_sources.constEnd() && at->byNode.size() >= sourcesPerFile) {
        m_fullUntil.insert(target, qMax(m_fullUntil.value(target, 0), t + kSourceLife));   // within the record lifetime
        return Full;
    }
    const int fresh = at == m_sources.constEnd() ? kTargetBytes : 0;
    if ((!old && m_records >= maxRecords) || m_bytes - (old ? old->bytes : 0) + s.bytes + fresh > maxBytes) return BusyResult;
    m_bytes += fresh;
    Sources &x = m_sources[target];
    if (old) {
        const Source o = *old;
        count(o.host, o.site, o.bytes, -1);
        if (--x.hosts[o.host] <= 0) x.hosts.remove(o.host);
        if (--x.sites[o.site] <= 0) x.sites.remove(o.site);
    }
    count(s.host, s.site, s.bytes, 1);
    ++x.hosts[s.host];
    ++x.sites[s.site];
    x.byNode.insert(id, s);
    return Stored;
}

// 10.8 "Storing node": per file at most 3 records, one place per site; rules 1 to 3 in this order
StoreResult RecordStore::putKeyword(const QByteArray &target, int level, const SignedMsg &s, const QByteArray &key,
                                    const Endpoint &from, qint64 t, bool signer)
{
    Entry e;
    // the signature is checked last: what is OLDER, over a bound or BUSY costs no check (11)
    if (level > 15 || !keywordRecordValid(s, target, level, key, t, true, &e.rec, false)) return Rejected;
    e.s = s;
    e.s.key = 0;
    e.key = key;
    e.host = groupKey(from, Group::Host);
    e.site = groupKey(from, Group::Site);
    e.stored = t;
    e.page = page(e.rec.file->root, key);
    {
        const NameWords w = nameWords(e.rec.file->name);           // second audit, 3: once, here
        e.words = w.words;
        e.ext = w.ext;
        e.codec = normaliseName(e.rec.file->codec);
    }
    e.bytes = entryBytes(e);
    const bool free = exempt(from);
    const QByteArray root = e.rec.file->root;
    const auto kt = m_files.constFind(target);
    const QList<Entry> held = kt == m_files.constEnd() ? QList<Entry>() : kt->byRoot.value(root);
    // 10.8 (spec 334c62b): which 3 are kept goes by a rank of their sites no publisher can choose,
    // H("ed3k v1 keep", salt || target || root || site), lowest kept; a record whose time left is shorter than
    // min(the victim's, half the kind's lifetime) never takes the place of one that has not expired. A record kept
    // after its expiry (for the quota, below) gives its place first
    const qint64 life = kKeywordMaxLife;                       // the kind's lifetime, 7 days (16; fourth fix round, 4)
    const auto expired = [t](const Entry &x) { return qint64(x.rec.expires) <= t; };
    const auto rankOf = [&](const QByteArray &site) { return keepRank(target, root, site); };
    const auto mayEvict = [&](const Entry &v) {
        return expired(v) || qint64(e.rec.expires) - t >= qMin(qint64(v.rec.expires) - t, life / 2);
    };
    const auto before = [&](int a, int b) {                    // a goes before b
        if (expired(held[a]) != expired(held[b])) return expired(held[a]);
        const QByteArray ra = rankOf(held[a].site), rb = rankOf(held[b].site);
        return ra != rb ? ra > rb : held[a].stored < held[b].stored;
    };
    int at = -1;
    for (int i = 0; i < held.size() && at < 0; ++i)
        if (held[i].key == key) at = i;
    // an older record of that key, or the same one again (byte for byte, so not newer): OLDER, nothing checked (11).
    // Except (10.7, spec 334c62b): the record held from a Store with signer, now in a direct Store, is STORED and
    // takes this Store's site, so one racing ahead with signer cannot keep a publisher's site out
    // fourth fix round, 3: matching is the same publisher and an equal `expires` or equal bytes; the held record
    // stays as it is and takes this Store's host and site
    if (at >= 0 && held[at].rec.expires >= e.rec.expires) {
        if (signer || !held[at].viaSigner || (held[at].rec.expires != e.rec.expires && held[at].s.body != e.s.body))
            return Older;
        Entry c = held[at];
        c.host = e.host;
        c.site = e.site;
        c.stored = t;
        e = c;
    }
    bool keep = true;
    if (at < 0 && !free) {                                     // 2: a site holding a place gives its worst-ranked one
        for (int i = 0; i < held.size(); ++i)
            if (held[i].site == e.site && (at < 0 || before(i, at))) at = i;
        if (at >= 0 && !mayEvict(held[at])) keep = false;
    }
    if (at < 0 && held.size() >= 3) {                          // 3: the worst-ranked goes, for a site ranked lower
        int v = 0;
        for (int i = 1; i < held.size(); ++i)
            if (before(i, v)) v = i;
        if (expired(held[v]) || (rankOf(e.site) < rankOf(held[v].site) && mayEvict(held[v]))) {
            // a Store with signer never takes the place of another publisher of another site
            if (signer && held[v].key != key && held[v].site != e.site) return Rejected;
            at = v;
        } else {
            keep = false;                                      // not kept, yet STORED
        }
    }
    // address and publisher limits before the target's (ip-diversity 2.4). The file counts for a site while
    // a record of that site is kept: one that goes for a record of its own site (rule 2) leaves the count as
    // it is. Over all targets the same: a record replaced by one of its host or site costs that host or site
    // nothing new.
    // A record not kept (spec 334c62b) is checked as well: it takes no place, so nothing goes
    const int goesAt = keep ? at : -1;
    bool keyHeld = false, siteHeld = false;
    for (int i = 0; i < held.size(); ++i) {
        siteHeld = siteHeld || held[i].site == e.site;
        if (i == goesAt && held[i].key != key) continue;       // the key of the record that goes counts no more
        keyHeld = keyHeld || held[i].key == key;
    }
    const bool hostHeld = goesAt >= 0 && held[goesAt].host == e.host;
    const bool siteNew = !(goesAt >= 0 && held[goesAt].site == e.site);
    if (!keyHeld && kt != m_files.constEnd() && kt->keyFiles.value(key, 0) >= filesPerKey) return Rejected;
    if (!free) {
        if (!siteHeld && kt != m_files.constEnd() && kt->siteFiles.value(e.site, 0) >= filesPerSite) return Rejected;
        if ((!hostHeld && m_perHost.value(e.host, 0) >= maxPerHost)
            || (siteNew && (m_perSite.value(e.site, 0) >= maxPerSite || overShare(e.site, e.bytes))))
            return Rejected;
    }
    if (!keep) {
        if (mayVerify && !mayVerify(e.host)) return BusyResult;
        ++m_verified;
        if (!signatureValid(s, Kind::Keyword, target, key)) {
            if (badSignature) badSignature(e.host);
            return Rejected;
        }
        return Stored;
    }
    e.viaSigner = signer;                                      // false for a corroborating direct Store
    const bool full = held.isEmpty() && kt != m_files.constEnd() && kt->byRoot.size() - kt->heldOnly >= levelSize;
    const int goes = at >= 0 ? held[at].bytes : 0;
    if (!full && ((at < 0 && m_records >= maxRecords) || m_bytes - goes + e.bytes + (kt == m_files.constEnd() ? kTargetBytes : 0) > maxBytes))
        return BusyResult;
    // now the signature: within the checks this node makes a minute, else BUSY (the publisher tries again)
    if (mayVerify && !mayVerify(e.host)) return BusyResult;
    ++m_verified;
    if (!signatureValid(s, Kind::Keyword, target, key)) {
        if (badSignature) badSignature(e.host);
        return Rejected;
    }
    if (full) {                                                // FULL only for a record that is valid
        // spill while a FULL was answered within the kind's last record lifetime (10.8): 7 days for KEYWORD
        m_fullUntil.insert(target, qMax(m_fullUntil.value(target, 0), t + kKeywordMaxLife));
        return Full;
    }
    if (kt == m_files.constEnd()) m_bytes += kTargetBytes;
    Keyword &k = m_files[target];
    QList<Entry> now = held;
    bool heldOnly = !held.isEmpty();
    for (const Entry &x : held) heldOnly = heldOnly && expired(x);
    if (heldOnly && k.heldOnly > 0) --k.heldOnly;              // a file of records kept for the quota lives again
    if (at >= 0) now[at] = e;
    else now << e;
    account(k, held, -1);
    account(k, now, 1);
    k.byRoot.insert(root, now);
    return Stored;
}

quint32 RecordStore::load(const QByteArray &target) const
{
    const auto kt = m_files.constFind(target);
    if (kt == m_files.constEnd() || levelSize <= 0) return 0;
    return quint32(qMin<qint64>(100, qint64(kt->byRoot.size() - kt->heldOnly) * 100 / levelSize));
}

bool RecordStore::spill(const QByteArray &target, int kind, qint64 t) const
{
    if (KindStore::stores(kind)) return m_kinds->spill(target, kind, t);   // per kind (10.8)
    return m_fullUntil.value(target, 0) > t;                   // one table of targets for both kinds: they differ
}

void RecordStore::findSources(const QByteArray &target, quint32 offset, KadAnswerMsg *a, qint64 t) const
{
    const auto at = m_sources.constFind(target);
    if (at == m_sources.constEnd()) return;
    QList<const Source *> l;
    for (const Source &s : at->byNode)
        if (s.expires > t) l << &s;
    std::sort(l.begin(), l.end(), [](const Source *x, const Source *y) { return x->page < y->page; });
    for (qsizetype i = offset; i < l.size(); ++i) {
        if (a->sources.size() >= 100) { a->more = true; break; }
        a->sources << l[i]->p;
        a->fileNames << l[i]->name;
    }
}

void RecordStore::findFiles(const QByteArray &target, const QueryMsg &q, KadAnswerMsg *a, qint64 t, qint64 *examined) const
{
    const auto at = m_files.constFind(target);
    if (at == m_files.constEnd()) return;
    QList<const Entry *> l;
    for (const QList<Entry> &held : at->byRoot) {
        if (examined) *examined += held.size();
        for (const Entry &e : held) {
            const FileInfo &f = *e.rec.file;
            if (qint64(e.rec.expires) <= t || f.size < q.minSize || (q.maxSize && f.size > q.maxSize) || f.sources < q.minSources
                || f.duration < q.minDuration || f.bitrate < q.minBitrate)
                continue;
            // ext and exts empty: any; else the name has an extension and it is one of them (words of the store)
            bool ok = (q.ext.isEmpty() && q.exts.isEmpty()) || (!e.ext.isEmpty() && (e.ext == q.ext || q.exts.contains(e.ext)));
            for (const QString &x : q.all) ok = ok && e.words.contains(x);
            for (const QString &x : q.none) ok = ok && !e.words.contains(x);
            ok = ok && (q.codec.isEmpty() || e.codec == q.codec);
            if (ok) l << &e;
        }
    }
    const qsizetype first = qMin<qsizetype>(q.offset, l.size()), end = qMin<qsizetype>(first + 100, l.size());
    const auto byPage = [](const Entry *x, const Entry *y) { return x->page < y->page; };
    std::nth_element(l.begin(), l.begin() + first, l.end(), byPage);           // only the page asked is sorted
    std::partial_sort(l.begin() + first, l.begin() + end, l.end(), byPage);
    for (qsizetype i = first; i < end; ++i) {
        SignedMsg s = l[i]->s;
        int k = int(a->keys.indexOf(l[i]->key));
        if (k < 0) { k = int(a->keys.size()); a->keys << l[i]->key; }
        s.key = quint32(k);
        a->files << s;
    }
    a->more = end < l.size();
}

void RecordStore::expire(qint64 t)
{
    if (t - m_pageSaltAt >= 24 * 3600) newPageSalt(randomBytes(32));
    for (auto it = m_sources.begin(); it != m_sources.end();) {
        Sources &x = *it;
        for (auto s = x.byNode.begin(); s != x.byNode.end();) {
            if (s->expires > t) { ++s; continue; }
            count(s->host, s->site, s->bytes, -1);
            if (--x.hosts[s->host] <= 0) x.hosts.remove(s->host);
            if (--x.sites[s->site] <= 0) x.sites.remove(s->site);
            s = x.byNode.erase(s);
        }
        if (x.byNode.isEmpty()) m_bytes -= kTargetBytes;
        it = x.byNode.isEmpty() ? m_sources.erase(it) : std::next(it);
    }
    for (auto it = m_files.begin(); it != m_files.end();) {
        Keyword &k = *it;
        k.heldOnly = 0;
        for (auto f = k.byRoot.begin(); f != k.byRoot.end();) {
            QList<Entry> now = *f;
            // a file counts for its key and site at least half the kind's lifetime from its store, also when it
            // expired earlier (10.8, spec 334c62b): short-lived records cannot use the quota again and again
            now.removeIf([&](const Entry &e) { return qint64(e.rec.expires) <= t && e.stored + kKeywordMaxLife / 2 <= t; });
            if (now.size() != f->size()) {
                account(k, *f, -1);
                account(k, now, 1);
                *f = now;
            }
            for (Entry &e : *f)
                if (!e.quotaOnly && qint64(e.rec.expires) <= t) toQuota(e);
            bool only = !f->isEmpty();
            for (const Entry &e : std::as_const(*f)) only = only && qint64(e.rec.expires) <= t;
            k.heldOnly += only;
            f = f->isEmpty() ? k.byRoot.erase(f) : std::next(f);
        }
        if (k.byRoot.isEmpty()) m_bytes -= kTargetBytes;
        it = k.byRoot.isEmpty() ? m_files.erase(it) : std::next(it);
    }
    for (auto it = m_fullUntil.begin(); it != m_fullUntil.end();) it = it.value() <= t ? m_fullUntil.erase(it) : std::next(it);
    m_kinds->expire(t);
}

int RecordStore::files() const
{
    QSet<QByteArray> roots;
    for (const Keyword &k : m_files)
        for (auto it = k.byRoot.keyBegin(); it != k.byRoot.keyEnd(); ++it) roots.insert(*it);
    return int(roots.size());
}

int RecordStore::sources() const
{
    int n = 0;
    for (const Sources &t : m_sources) n += int(t.byNode.size());
    return n;
}

// ---------------------------------------------------------------- the table
Kad::Kad(Node *n) : QObject(n), m_node(n)
{
    // an index node keeps records for every target, a router for those in its zone, with tighter bounds
    if (n->options().indexNode || n->options().router) {
        m_store = std::make_unique<RecordStore>(!n->options().network.isEmpty());
        if (!n->options().indexNode) {
            // a desktop router: the network has some hundreds of nodes, each target is kept by K=10 of them, so
            // a router holds a few percent of all records; 32 MiB is room for about 30,000 (a record takes about
            // 1.1 KiB in the heap, measured; see the status file)
            m_store->maxRecords = 40000;
            m_store->maxBytes = 32 * 1024 * 1024;
            m_store->maxPerHost = 1000;
            m_store->maxPerSite = 2500;
        } else {
            maxAnswers = 120000;
            maxRecordsPerHost = 6000;
            maxRecordsInAll = 300000;
            maxVerifies = 30000;
        }
        // signature checks: each host its share, and all hosts together a bound, so no host or group of hosts
        // keeps this thread busy; a host whose records fail it 3 times in a minute stores nothing for 10 min
        // third audit, N1: the last quarter of the checks is kept for light hosts (under a 64th up to now this
        // minute), a quarter of that for one site, as the answers (Kad::answer)
        m_store->mayVerify = [this](const QByteArray &host) {
            const qint64 t = Node::now();
            const QByteArray mine = "v" + host, site = "V" + siteOf(host), light = "W" + siteOf(host);
            const qint64 all = m_rate.count(QByteArrayLiteral("v"), t);
            const qint64 share = m_badHosts.value(host, 0) > t ? qMax(3, verifiesPerHost() / 16) : verifiesPerHost();
            if (m_rate.count(mine, t) >= share || m_rate.count(site, t) >= verifiesPerSite() || all >= maxVerifies)
                return false;
            const bool reserve = all >= maxVerifies - maxVerifies / kReserve;
            if (reserve && (m_rate.count(mine, t) >= qMax(1, maxVerifies / kLight)
                            || m_rate.count(light, t) >= qMax(1, maxVerifies / kReserve / kSiteShare)))
                return false;
            if (reserve) m_rate.add(light, t);
            m_rate.add(mine, t);
            m_rate.add(site, t);
            m_rate.add(QByteArrayLiteral("v"), t);
            return true;
        };
        // third audit, N6: the block is for the host and the node that sent the bad signatures, not for the whole
        // address (a carrier NAT holds many users). Review of 0862668, Low 3: and the host, whatever node IDs it
        // uses, keeps a 16th of its share of the checks for 10 min after 3 bad signatures in a minute (the spec
        // says nothing about bad signatures: local policy, 10.3)
        m_store->badSignature = [this](const QByteArray &host) {
            const qint64 t = Node::now();
            if (m_rate.add("X" + host, t) >= 3) {
                if (m_badHosts.size() > 10000) m_badHosts.removeIf([t](const auto &it) { return it.value() <= t; });
                m_badHosts.insert(host, t + 10 * kMin);
            }
            const QByteArray who = host + m_asker;
            if (m_rate.add("x" + who, t) < 3) return;
            if (m_blocked.size() > 10000) m_blocked.removeIf([t](const auto &it) { return it.value() <= t; });
            m_blocked.insert(who, t + 10 * kMin);
        };
    }
    connect(&m_timer, &QTimer::timeout, this, &Kad::maintain);
}

Kad::~Kad() = default;

void Kad::start()
{
    m_running = true;
    m_ended = false;
    if (!m_file.isEmpty()) {
        QFile f(m_file);
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray head = f.read(8);
            QList<Contact> l;
            if (head == "ed3kctc\1") parseContacts(f.read(200 * 22), false, &l, 200);
            for (const Contact &c : std::as_const(l)) addSeed(c, false);
        }
    }
    m_nextSave = Node::now() + 60 * kMin;
    m_startedAt = Node::now();
    m_quietFrom = Node::now();
    m_lastTick = awakeNow();
    m_timer.start(2000);
}

void Kad::stop()
{
    // [hot-603] issue 54: a lookup still asking called back from the node's shutdown, when its connections closed,
    // into callers the plugin had released (the publisher): it ends here, before them, and calls nobody
    m_ended = true;
    const auto running = findChildren<Lookup *>(Qt::FindDirectChildrenOnly);
    for (Lookup *l : running) l->abandon();
    if (!m_running) return;
    m_running = false;
    m_timer.stop();
    save();
}

void Kad::save() const
{
    if (m_file.isEmpty() || m_table.isEmpty()) return;         // an empty table tells nothing new
    QList<Contact> l;
    for (const Entry &e : m_table)
        if (l.size() < 200) l << e.c;
    QSaveFile f(m_file);
    if (f.open(QIODevice::WriteOnly)) {
        f.write("ed3kctc\1" + packContacts(l, false));
        f.commit();
    }
}

void Kad::addSeed(const Contact &c, bool keep)
{
    if (c.id.size() != 16 || !acceptable(c.ep, m_node->named()) || c.id == m_node->id()) return;
    if (keep && !m_kept.contains(c)) m_kept << c;
    if (!m_seeds.contains(c) && m_seeds.size() < 1000) m_seeds << c;
    m_nextSeeds = 0;
}

void Kad::removeSeed(const QByteArray &id)
{
    m_kept.removeIf([&](const Contact &c) { return c.id == id; });
    m_seeds.removeIf([&](const Contact &c) { return c.id == id; });
}

bool Kad::readNodeList(const QByteArray &data, const QString &network, QList<Contact> *nodes, const QByteArray &wantKey,
                       qint64 *createdOut)
{
    if (!data.startsWith("ed3knod\1") || data.size() > 32 * 1024) return false;
    QByteArray body, key, n4, tag;
    quint64 created = 0;
    SignedMsg s;                                               // field 3 is the same list of signatures
    PbReader r(QByteArrayView(data).sliced(8));
    while (r.next()) {
        if (r.isBytes() && r.field() == 1) body = r.bytes();
        else if (r.isBytes() && r.field() == 2) key = r.bytes();
    }
    if (!r.ok() || !s.parse(QByteArrayView(data).sliced(8))) return false;
    QByteArray sig;
    int ed = 0;
    for (const SignatureMsg &x : std::as_const(s.sigs)) {
        if (x.alg == 0) return false;                          // alg 0 makes it invalid (10.7)
        if (x.alg == 1) { sig = x.sig; ++ed; }
    }
    if (ed != 1 || (!wantKey.isEmpty() && key != wantKey) || !verifyStrict(key, "ed3k v1 nodes" + body, sig)) return false;
    PbReader b(body);
    while (b.next()) {
        if (b.field() == 1 && b.isNum()) created = b.num();
        else if (b.field() == 2 && b.isBytes()) n4 = b.bytes();
        else if (b.field() == 3 && b.isBytes() && b.bytes().size() % 34) return false;   // nodes6: n x 34 B
        else if (b.field() == 5 && b.isBytes()) tag = b.bytes();
    }
    const QByteArray net = netIdOf(network);
    if (createdOut) *createdOut = qint64(qMin<quint64>(created, quint64(std::numeric_limits<qint64>::max())));
    return b.ok() && created <= quint64(nowSec() + 3600) && tag == (net.isEmpty() ? QByteArray() : H("ed3k v1 nodes net", net, 16))
           && parseContacts(n4, false, nodes, 200);
}

int Kad::importNodeList(const QByteArray &data)
{
    QList<Contact> l;
    if (!readNodeList(data, m_node->options().network, &l)) return -1;
    return takeList(l);
}

int Kad::importFetched(const QByteArray &data, const QByteArray &key, int maxAgeDays)
{
    QList<Contact> l;
    qint64 created = 0;
    if (key.size() != 32 || !readNodeList(data, m_node->options().network, &l, key, &created)) return -1;
    if (maxAgeDays > 0 && created < nowSec() - qint64(maxAgeDays) * 86400) return -1;   // bootstrap.md 2: too old
    if (m_fetched.size() >= 4) m_fetched.removeFirst();
    m_fetched << l;
    return takeList(l);
}

int Kad::useShipped()
{
    QList<Contact> l;
    // [ed3k-12] review 2 leftover: on the public network only a list signed by the pinned key (kShippedListKeyHex, the
    // key the release check pins) is used; a test network keeps the key its own list carries. No age check
    const QByteArray key = m_node->named() ? QByteArray() : QByteArray::fromHex(kShippedListKeyHex);
    if (m_shipped.isEmpty() || !readNodeList(m_shipped, m_node->options().network, &l, key)) return 0;
    return takeList(l);
}

bool Kad::allDialled() const
{
    if (m_seedPending > 0) return false;
    for (const Contact &c : m_seeds)
        if (!m_dialled.contains(c.id)) return false;
    return true;
}

bool Kad::firstSourcesTried(qint64 t) const
{
    return t - m_startedAt >= kMin || allDialled();           // 60 s after start, whichever first
}

int Kad::takeList(QList<Contact> l)
{
    std::shuffle(l.begin(), l.end(), *QRandomGenerator::global());
    Diversity d(1, 2, 8, m_node->named());
    int n = 0;
    for (const Contact &c : std::as_const(l)) {
        if (n >= 50 || !acceptable(c.ep, m_node->named()) || c.ep == m_node->adopted() || !d.take(c.ep)) continue;
        addSeed(c, false);
        ++n;
    }
    return n;
}

int Kad::contacts() const { return int(m_table.size()); }

QList<Contact> Kad::indexNodes() const
{
    QList<Contact> l;
    const auto conns = m_node->findChildren<QuicConn *>();
    for (QuicConn *c : conns) {
        const Node::Session *s = m_node->session(c);
        if (s && s->helloDone && (s->hello.caps & CapIndex) && c->isReady()) {
            const Contact x{c->peerId(), c->remote()};
            bool have = false;
            for (const Contact &o : std::as_const(l)) have = have || o.id == x.id;
            if (!have) l << x;
        }
    }
    return l;
}

bool Kad::canStore() const { return m_table.size() >= m_node->options().storeNeedsContacts || !indexNodes().isEmpty(); }

QByteArray Kad::ownRouting() const
{
    // the adopted endpoint, the last one while none is (the table keeps its order); before the first: the one the
    // first router we dialled saw (9.2 "First lookups")
    Endpoint e = m_node->lastAdopted();
    if (!e.isValid()) e = m_firstObserved;
    return e.isValid() ? routingId(m_node->id(), e, m_node->named()) : m_node->id();
}

void Kad::insert(const Contact &c, bool dialledIn)
{
    for (const Entry &e : std::as_const(m_table))
        if (e.c.id == c.id && e.c.ep == c.ep) return;          // a Hello verifies nothing: only a KadAnswer (10.2)
    m_table.removeIf([&](const Entry &e) { return e.c.id == c.id; });           // it moved
    const QByteArray host = groupKey(c.ep, Group::Host);
    if (m_removedHosts.value(host, 0) > Node::now() && m_removedIds.value(host) != c.id) return;
    if (m_routing.isEmpty()) m_routing = ownRouting();
    if (!fits(c, dialledIn, m_routing)) return;
    Entry e;
    e.c = c;
    e.dialledIn = dialledIn;
    e.verified = e.checked = Node::now();
    e.spread = randomSpread();
    m_table << e;
    emit changed();
}

bool Kad::fits(const Contact &c, bool dialledIn, const QByteArray &own) const
{
    const int bucket = commonBits(own, routing(c));
    Diversity table(1, 10, 20, m_node->named()), inBucket(1, 2, 4, m_node->named());
    int n = 0, passive = 0;
    for (const Entry &e : std::as_const(m_table)) {
        table.add(e.c.ep);
        if (commonBits(own, routing(e.c)) != bucket) continue;
        inBucket.add(e.c.ep);
        ++n;
        passive += e.dialledIn;
    }
    return n < kBucket && !(dialledIn && passive >= kBucket / 2) && table.fits(c.ep) && inBucket.fits(c.ep);
}

// 10.2 "Routing table": when the own routing ID changes with an address change, every entry is placed again
// oldest first (the table is in order of insertion) under the bucket, dialled-in and diversity limits; one that no
// longer fits is removed, its host under the identity churn rule; then the maintenance of every contact within
// 5 min. The first routing ID from an address (the table was ordered by none) is no change: placed again, no more.
void Kad::routingMaybeChanged()
{
    const QByteArray own = ownRouting();
    if (own == m_routing) return;
    const bool first = m_routing.isEmpty() || m_routing == m_node->id();
    m_routing = own;
    const QList<Entry> old = m_table;
    m_table.clear();
    for (const Entry &e : old) {
        if (fits(e.c, e.dialledIn, own)) {
            m_table << e;
            continue;
        }
        // removed without placing its host under the identity churn rule: only the own address moved
        // (ip-diversity.md 2.1, spec 334c62b)
        if (m_seeds.size() < 1000) m_seeds << e.c;
    }
    if (!first) refreshSoon();
    emit changed();
}

void Kad::remove(int i, bool reseed)
{
    const Entry e = m_table.takeAt(i);
    const QByteArray host = groupKey(e.c.ep, Group::Host);
    m_removedHosts.insert(host, Node::now() + 60 * kMin);
    m_removedIds.insert(host, e.c.id);
    if (reseed && m_seeds.size() < 1000) m_seeds << e.c;                                  // asked again when the table is empty
    emit changed();
}

// 10.2: dropped after two failed attempts in a row, the second 5 min after the first; failures before then
// count as the first. While offline nothing counts; a second failure with no sign of a working network since
// the first is held, and drops the contact only once there is one.
void Kad::failed(const Contact &c)
{
    if (m_offline) return;
    m_failedSites.insert(groupKey(c.ep, Group::Site));
    const qint64 t = Node::now();
    for (int i = 0; i < m_table.size(); ++i) {
        Entry &e = m_table[i];
        if (e.c.id != c.id) continue;
        if (e.fails && t - e.failedAt < 5 * minute()) return;                   // several lookups failed at once: one failure
        if (!e.fails) {
            e.fails = 1;
            e.failedAt = t;
            return;
        }
        if (m_heard <= e.failedAt) {
            e.held = true;
            return;
        }
        return remove(i);
    }
}

// only a KadAnswer counting no failed attempt resets the count; a connection alone does not (10.2)
void Kad::worked(const QByteArray &id)
{
    for (Entry &e : m_table)
        if (e.c.id == id) { e.fails = 0; e.held = false; e.verified = e.checked = Node::now(); e.spread = randomSpread(); }
}

qint64 Kad::randomSpread() { return qint64(QRandomGenerator::global()->bounded(60 * 60)) * Node::second(); }

qint64 Kad::dueInForTests(const QByteArray &id) const
{
    for (const Entry &e : m_table)
        if (e.c.id == id) return e.verified + 60 * minute() + e.spread - Node::now();
    return -1;
}

bool Kad::dialledInForTests(const QByteArray &id) const
{
    for (const Entry &e : m_table)
        if (e.c.id == id) return e.dialledIn;
    return false;
}

int Kad::failures(const QByteArray &id) const
{
    for (const Entry &e : m_table)
        if (e.c.id == id) return e.fails;
    return -1;
}

QList<Contact> Kad::tableForTests() const
{
    QList<Contact> l;
    for (const Entry &e : m_table) l << e.c;
    return l;
}

qint64 Kad::verifiedForTests(const QByteArray &id) const
{
    for (const Entry &e : m_table)
        if (e.c.id == id) return e.verified;
    return -1;
}

void Kad::ageForTests(qint64 ms)
{
    for (Entry &e : m_table) {
        e.verified -= ms;
        e.checked -= ms;
    }
}

void Kad::heard()
{
    m_heard = Node::now();
    m_failedSites.clear();
    if (!m_offline) return;
    m_offline = false;                                         // back: every bucket and contact is looked at soon
    refreshSoon();
    m_node->localSignal();
}

// third audit, round 2 item (9.2 "Address moved", 10.2): the host reporting a new local address in a family is a
// local network signal and starts the maintenance of every bucket and contact; the first address after none is no
// change (offline's end covers it). The interfaces are listed at most every 30 s
// [ed3k-avail] the ed3k authors' finding 5 on 6.02 (9.2, 10.2): a virtual interface (Qt's type Virtual: a VPN's tunnel,
// a bridge) counts too, so a VPN going up or down is a local signal; 10.2 makes no exception for it
bool Kad::countsAsLocal(QNetworkInterface::InterfaceFlags f, QNetworkInterface::InterfaceType type)
{
    return (f & QNetworkInterface::IsUp) && (f & QNetworkInterface::IsRunning) && !(f & QNetworkInterface::IsLoopBack)
           && type != QNetworkInterface::Loopback;
}

void Kad::checkLocalAddresses(qint64 t)
{
    if (m_addrCheckedAt && t - m_addrCheckedAt < 30 * Node::second()) return;
    const bool first = !m_addrCheckedAt;
    m_addrCheckedAt = t;
    // review of 0862668, Low 2: not counted are loopback, unspecified and link-local addresses (127.0.0.0/8, ::1,
    // 169.254.0.0/16, fe80::/10), IPv6 temporary (privacy) addresses, which the host replaces daily with no network
    // change, and every address of an interface that is down, not running or loopback (countsAsLocal)
    QList<QHostAddress> all;
    if (localAddresses) {
        all = localAddresses();
    } else {
        for (const QNetworkInterface &i : QNetworkInterface::allInterfaces()) {
            if (!countsAsLocal(i.flags(), i.type())) continue;
            for (const QNetworkAddressEntry &e : i.addressEntries())
                if (!e.isTemporary()) all << e.ip();
        }
    }
    QSet<QHostAddress> v4, v6;
    for (const QHostAddress &a : all) {
        if (a.isLoopback() || a.isNull() || a.isLinkLocal()) continue;
        (a.protocol() == QAbstractSocket::IPv4Protocol ? v4 : v6).insert(a);
    }
    const auto added = [](const QSet<QHostAddress> &before, const QSet<QHostAddress> &now) {
        if (before.isEmpty()) return false;
        for (const QHostAddress &a : now)
            if (!before.contains(a)) return true;
        return false;
    };
    // per family (9.2, 10.2): the table and Address moved are IPv4 only here, so a new IPv6 address ends the 9.5
    // marks and nothing else
    const bool moved4 = !first && added(m_local4, v4), moved6 = !first && added(m_local6, v6);
    m_local4 = v4;
    m_local6 = v6;
    if (moved4) refreshSoon();
    if (moved4 || moved6) m_node->localSignal(moved4);
}

void Kad::refreshSoon()
{
    ++m_refreshSoon;
    const qint64 t = Node::now();
    const qint64 n = qMax<qint64>(1, m_table.size());
    for (int i = 0; i < m_table.size(); ++i) {
        m_table[i].verified = qMin(m_table[i].verified, t - 60 * minute() + i * 5 * minute() / n);
        m_table[i].spread = 0;                                  // within the 5 min, no spread on top
    }
    m_nextSelf = 0;
    m_selfLookups = 0;
    qint64 i = 0;                                              // every bucket refreshed within the 5 min (10.2)
    const qint64 b = qMax<qint64>(1, m_bucketTouched.size());
    for (auto &x : m_bucketTouched) x = qMakePair(t - 60 * minute() + i++ * 5 * minute() / b, qint64(0));
}

QList<Contact> Kad::closest(const QByteArray &target, int n) const
{
    QList<QPair<QByteArray, Contact>> l;
    for (const Entry &e : m_table) l << qMakePair(distance(routing(e.c), target), e.c);
    std::sort(l.begin(), l.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    QList<Contact> out;
    for (const auto &x : std::as_const(l))
        if (out.size() < n) out << x.second;
    return out;
}

void Kad::onSession(QuicConn *c, const HelloMsg &h)
{
    const bool router = (h.caps & CapRouter) && h.nat == 1;
    // its endpoint: the address observed, the port of Hello's ep4 (5.5); no ep4: nothing advertised in IPv4, so
    // no table contact there (second audit, 10)
    Endpoint ep = c->remote();
    ep.port = Endpoint::fromWire(h.ep4).port;
    if (router && ep.isValid() && acceptable(ep, m_node->named()) && ep.v4()) {
        // on a connection we dialled: in the table. One that dialled us goes in only once our own connection to
        // its observed endpoint (address and port, not Hello's port) saw ROUTER and nat = 1 (10.2, spec 334c62b;
        // before, a Hello port equal to the observed one was enough); it keeps the dialled-in mark
        if (c->weDialled()) {
            if (m_verifyIn.remove(c->peerId())) insert({c->peerId(), c->remote()}, true);
            else insert({c->peerId(), ep}, false);
        } else if (acceptable(c->remote(), m_node->named())) {
            verifyDialIn(c);
        }
    } else
        for (int i = int(m_table.size()) - 1; i >= 0; --i)
            if (m_table[i].c.id == c->peerId()) remove(i, false);  // remembered like any removal (ip-diversity 2)
    // [ed3k-12] an eD2k peer dialled by its derived user hash (bootstrap.md 1 source 4)
    bool fromEd2k = false;
    m_ed2kConns.removeIf([&](const QPointer<QuicConn> &x) {
        if (x == c) fromEd2k = true;
        return !x || x == c;
    });
    if (fromEd2k && !router) askLikeLanPeer(c, h);
    if (router && c->weDialled() && !m_firstObserved.isValid()) {
        const Endpoint seen = Endpoint::fromWire(h.observed);
        if (acceptable(seen, m_node->named()) && seen.v4()) m_firstObserved = seen;
        routingMaybeChanged();
    }
    emit changed();
}

void Kad::dialEd2kPeer(const QByteArray &obfId, const Endpoint &ep)
{
    if (obfId.size() != 12 || !ep.isValid()) return;
    m_ed2kConns.removeIf([](const QPointer<QuicConn> &x) { return !x; });
    if (m_ed2kConns.size() >= 16) return;                      // a few at a time
    if (QuicConn *c = m_node->dialByObfId(obfId, ep)) m_ed2kConns << c;
}

void Kad::askLikeLanPeer(QuicConn *c, const HelloMsg &h)
{
    // bootstrap.md 1 source 4: its routing ID is of the address its Hello advertises, taken as sent; none, none asked
    const Endpoint adv = Endpoint::fromWire(h.ep4);
    if (!adv.isValid() || !acceptable(adv, m_node->named())) return;
    QByteArray target = routing({c->peerId(), adv});
    for (char &b : target) b = char(~quint8(b));               // every bit flipped: each contact it knows is closer
    KadRequestMsg op;
    op.target = target;
    op.want = 1;
    ++m_ed2kAsked;
    const QPointer<Kad> self(this);
    m_node->request(c, Msg::KadRequest, op.encode(), 5000, [self](int type, const QByteArray &b) {
        KadAnswerMsg a;
        QList<Contact> nodes;
        if (!self || type != int(Msg::KadAnswer) || !a.parse(b) || !parseContacts(a.nodes4, false, &nodes, 20)) return;
        for (const Contact &n : std::as_const(nodes)) self->addSeed(n, false);
    });
}

void Kad::verifyDialIn(QuicConn *c)
{
    const QByteArray id = c->peerId();
    for (const Entry &e : std::as_const(m_table))
        if (e.c.id == id) return;                              // in the table already: maintenance verifies it
    const qint64 t = Node::now();
    m_verifyIn.removeIf([t](const auto &it) { return t - it.value() > kMin; });
    if (m_verifyIn.contains(id) || m_verifyIn.size() >= 64) return;   // a few at a time
    m_verifyIn.insert(id, t);
    PeerAddr p;
    p.id = id;
    p.ep = c->remote();
    const QPointer<Kad> self(this);
    const QPointer<QuicConn> in(c);
    m_node->reach(p, [self, id, in](QuicConn *out) {
        if (!self) return;
        self->m_verifyIn.remove(id);
        // our own connection was the check: closed once done while the peer's one lives (one connection, 4.6)
        if (out && in && !in->isClosed() && out != in.data()) out->close(CloseNormal);
    }, 10000, true);
}

void Kad::ownAddressChanged()
{
    m_nextSelf = 0;
    routingMaybeChanged();
}

QList<PeerAddr> Kad::probersFor(const QByteArray &asker, int n) const
{
    // 9.3 step 2: a ROUTER of the table, not the asker, that we believe has no connection with it (we know of
    // none but a node at the asker's own host). A B we are connected to ourselves is fine (second audit, 9)
    QuicConn *a = m_node->connectionTo(asker);
    const QByteArray askerHost = a ? groupKey(a->remote(), Group::Host) : QByteArray();
    const bool exempt = a && m_node->named() && isPrivate(a->remote());
    QList<Contact> l;
    for (const Entry &e : m_table)
        if (e.c.id != asker && (exempt || groupKey(e.c.ep, Group::Host) != askerHost)) l << e.c;
    std::shuffle(l.begin(), l.end(), *QRandomGenerator::global());
    QList<PeerAddr> out;
    for (int i = 0; i < l.size() && i < n; ++i) {
        PeerAddr p;
        p.id = l[i].id;
        p.ep = l[i].ep;
        out << p;
    }
    return out;
}

void Kad::firstContact()
{
    // a few at a time, at random; who answers with a Hello enters the table by itself
    QList<Contact> l = m_seeds;
    std::shuffle(l.begin(), l.end(), *QRandomGenerator::global());
    // [ed3k-12] the candidates not dialled yet first, so that "every candidate dialled" comes (bootstrap.md 1)
    std::stable_partition(l.begin(), l.end(), [this](const Contact &c) { return !m_dialled.contains(c.id); });
    for (int i = 0; i < l.size() && i < 10; ++i) {
        PeerAddr p;
        p.id = l[i].id;
        p.ep = l[i].ep;
        ++m_seedDials;
        ++m_seedPending;
        m_dialled.insert(l[i].id);
        if (dialHookForTests) dialHookForTests(l[i].id);
        const QPointer<Kad> self(this);
        m_node->reach(p, [this, self, c = l[i]](QuicConn *conn) {
            if (!self) return;
            --m_seedPending;
            if (!conn && !m_offline) m_failedSites.insert(groupKey(c.ep, Group::Site));   // an attempt that failed (10.2)
            if (conn || m_kept.contains(c) || m_offline) return;   // offline: it says nothing of the node
            m_seeds.removeAll(c);                              // a listed node that does not answer is dropped
        });
    }
}

qint64 Kad::awakeNow()
{
    qint64 ms = 0;
#if defined(Q_OS_WIN)
    ms = qint64(GetTickCount64());                             // counts sleep and hibernation
#elif defined(Q_OS_LINUX)
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);                        // CLOCK_MONOTONIC stops while suspended
    ms = qint64(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
#elif defined(Q_OS_DARWIN)
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);                       // on macOS it runs on while asleep
    ms = qint64(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
#else
    ms = QDateTime::currentMSecsSinceEpoch();
#endif
    return ms + s_sleepForTests;
}

void Kad::maintain()
{
    const qint64 t = Node::now();
    // resume from sleep: the timer fired more than 2 min late, on a clock that ran on while the computer slept
    // (Node::now() stops then). The silence starts again, the failures before say nothing of the network now,
    // and every bucket and contact is looked at soon (10.2)
    const qint64 awake = awakeNow();
    if (m_lastTick && awake - m_lastTick - m_timer.interval() > 2 * minute()) {
        m_quietFrom = t;
        m_failedSites.clear();
        refreshSoon();
        m_node->localSignal();
    }
    m_lastTick = awake;
    checkLocalAddresses(t);
    // own network down: 2 min without a connection or datagram while attempts at 4 sites failed
    const qint64 quiet = qMax(m_heard, m_quietFrom);
    if (!m_offline && quiet && t - quiet >= 2 * minute() && m_failedSites.size() >= 4) {
        m_offline = true;
        for (Entry &e : m_table)
            if (e.fails && e.failedAt >= m_heard) { e.fails = 0; e.held = false; }   // void
    }
    for (int i = int(m_table.size()) - 1; i >= 0; --i)
        if (m_table[i].held && m_heard > m_table[i].failedAt) remove(i);
    if (m_passive) return;
    if (m_store && t / 60000 != (t - 2000) / 60000) m_store->expire(nowSec());
    if (t > m_nextSave) { save(); m_nextSave = t + 60 * kMin; }
    const bool linked = !m_table.isEmpty() || !indexNodes().isEmpty();
    // bootstrap.md 4.1 (spec 334c62b): a table that held a contact and is empty again gets a rejoin 5 min after it
    // was first seen empty, then again after 15 min doubling up to 6 h while it stays empty; the wait starts over
    // once it holds 10 again. Before it ever held one, the seeds are tried every minute ([ed3k-12] with the shipped
    // list and the fetched ones among them, below)
    if (linked) m_everLinked = true;
    if (m_table.size() >= 10) m_rejoinWait = 0;
    if (linked) m_rejoining = false;
    else if (!m_everLinked) m_nextSeeds = qMin(m_nextSeeds, t + kMin);
    else if (!m_rejoining) {
        m_rejoining = true;
        // 4.1: the candidates of a rejoin: the shipped list (also when it was not used), the lists of the last fetch
        // and the contacts dropped for failed attempts (put back among the seeds by remove())
        if (useShipped() > 0) m_shippedUsed = true;
        for (const QList<Contact> &f : std::as_const(m_fetched)) takeList(f);
        m_nextSeeds = t + (m_rejoinWait ? m_rejoinWait : 5 * kMin);
    }
    if (t >= m_nextSeeds && (m_table.size() < kBucket && !m_seeds.isEmpty())) {
        if (m_rejoining) m_rejoinWait = qMin<qint64>(m_rejoinWait ? 2 * m_rejoinWait : 15 * kMin, 360 * kMin);
        m_nextSeeds = t + (m_rejoining ? m_rejoinWait : linked ? 30 * kMin : kMin);
        firstContact();
    }
    // [ed3k-12] bootstrap.md 1 sources 5 and 6: once sources 1 to 4 were tried with < 10 contacts, the shipped list;
    // its nodes count as those of sources 1 to 5, so a fetch follows only if the table still holds < 10 when they
    // were tried too (all dialled, or 60 s after the shipped list), at most once per 6 h
    if (m_table.size() < 10 && firstSourcesTried(t)) {
        if (!m_shippedUsed) {
            m_shippedUsed = true;
            m_shippedAt = t;
            if (useShipped() > 0) m_nextSeeds = t;
        } else if (m_fetchOn && (allDialled() || t - m_shippedAt >= kMin)
                   && (m_lastFetch < 0 || t - m_lastFetch >= 360 * kMin)) {
            m_lastFetch = t;
            ++m_fetches;
            emit fetchNodeLists();
        }
    }
    // the user's own nodes stay connected when they keep an index. [ed3k-614d] spec 11 "Redial": one whose link ended
    // (the index node closes it after 300 s unused) is dialled again 30 s later; the wait doubles after a failed try (no
    // link, or one that ended within 60 s) up to 10 min, and is 30 s again once a link held 60 s. Before, the address was
    // built and never dialled: the link came back only with the seeds, 5 min to 6 h later. While no store can go
    // (canStore()), the kept nodes not connected, or without any the seeds, are dialled on the same wait, each once
    bool keptDown = false;
    for (const Contact &c : std::as_const(m_kept)) {
        QuicConn *conn = m_node->connectionTo(c.id);
        const Node::Session *s = conn ? m_node->session(conn) : nullptr;
        if (s && (s->hello.caps & CapIndex)) {
            m_node->touch(conn);
            m_keptIndex.insert(c.id);
            if (t - s->since >= kMin) m_redialWait = 0;
        } else if (!conn && m_keptIndex.contains(c.id)) {
            keptDown = true;
        }
    }
    const bool stuck = m_everLinked && !canStore() && !m_seeds.isEmpty();   // (before the first link: the seeds' rule)
    if (m_offline || (!keptDown && !stuck)) m_redialAt = 0;
    else if (!m_redialAt) m_redialAt = t + (m_redialWait ? m_redialWait : 30000);
    else if (t >= m_redialAt) {
        m_redialAt = 0;
        m_redialWait = qMin<qint64>(m_redialWait ? 2 * m_redialWait : kMin, 10 * kMin);   // a failed try, unless it holds
        if (stuck && m_kept.isEmpty()) firstContact();
        for (const Contact &c : std::as_const(m_kept)) {
            if (m_node->connectionTo(c.id) || (!stuck && !m_keptIndex.contains(c.id))) continue;
            PeerAddr p;
            p.id = c.id;
            p.ep = c.ep;
            if (dialHookForTests) dialHookForTests(c.id);
            m_node->reach(p, [](QuicConn *) {});
        }
    }
    if (!m_table.isEmpty() && t >= m_nextSelf) {
        // ourselves, and places further and further away, so every part of the table is filled
        QByteArray target = ownRouting();
        const int bit = m_selfLookups % 8;
        if (bit) target[0] = char(quint8(target[0]) ^ (0x80 >> (bit - 1)));
        // the first lookups only (9.2); then each bucket is refreshed on its own (below; third audit, round 2 item:
        // no longer every 15 min)
        m_nextSelf = ++m_selfLookups < 4 ? t + 5000 : std::numeric_limits<qint64>::max();
        KadRequestMsg op;
        op.target = target;
        lookup(op, {}, {});
    }
    // 10.2 "Maintenance": a bucket no lookup touched for 60 min, and a random 0 to 60 min more, gets a lookup for a
    // random ID in its range; one a tick, so a quiet node does not burst. A bucket seen first counts as touched then
    if (!m_table.isEmpty() && !m_passive) {
        const QByteArray own = ownRouting();
        QSet<int> buckets;
        for (const Entry &e : std::as_const(m_table)) buckets.insert(commonBits(own, routing(e.c)));
        // [ed3k-avail] the authors' finding 6: a bucket whose contacts all went stays a bucket to refresh (at most 129)
        m_bucketsHeld.unite(buckets);
        buckets = m_bucketsHeld;
        m_bucketTouched.removeIf([&buckets](const auto &it) { return !buckets.contains(it.key()); });
        for (const int b : std::as_const(buckets)) {
            auto it = m_bucketTouched.find(b);
            if (it == m_bucketTouched.end()) {
                m_bucketTouched.insert(b, qMakePair(t, randomSpread()));
                continue;
            }
            if (t - it->first < 60 * minute() + it->second) continue;
            QByteArray target = randomBytes(16);               // the first b bits as ours, bit b not, the rest random
            for (int i = 0; i < 128; ++i) {
                const int byte = i / 8, mask = 0x80 >> (i % 8);
                const bool bit = i < b ? (quint8(own[byte]) & mask) : i == b ? !(quint8(own[byte]) & mask) : (quint8(target[byte]) & mask);
                target[byte] = char(bit ? quint8(target[byte]) | mask : quint8(target[byte]) & ~mask);
            }
            ++m_bucketRefreshes;
            KadRequestMsg op;
            op.target = target;
            lookup(op, {}, {});                                // sets its time and spread again
            break;
        }
    }
    for (Entry &e : m_table) {                                 // one old contact at a time is asked again, with a request
        if (t - e.verified < 60 * minute() + e.spread || (e.fails && t - e.failedAt < 5 * minute())) continue;
        e.verified = t - 55 * minute();
        e.spread = 0;
        PeerAddr p;
        p.id = e.c.id;
        p.ep = e.c.ep;
        const QPointer<Kad> self(this);
        m_node->reach(p, [self, c = e.c](QuicConn *conn) {
            if (!self) return;
            if (!conn) return self->failed(c);
            KadRequestMsg op;
            op.target = self->ownRouting();
            op.want = 1;
            ++self->m_refreshes;
            self->m_node->request(conn, Msg::KadRequest, op.encode(), 5000, [self, c](int type, const QByteArray &b) {
                KadAnswerMsg a;
                if (!self) return;
                if (type == int(Msg::KadAnswer) && a.parse(b)) self->worked(c.id);
                else if (type != int(Msg::Error)) self->failed(c);           // an Error neither counts nor resets
            });
        }, 25000, true);                                       // reconnected outbound (10.2, spec 334c62b)
        break;
    }
}

void Kad::lookup(const KadRequestMsg &op, const Each &each, const Done &done, bool withIndex)
{
    if (m_ended) return;                                       // [hot-603] stopped: its callbacks never run
    if (op.target.size() == 16) {                              // 10.2: this lookup touches the target's bucket
        auto &b = m_bucketTouched[commonBits(ownRouting(), op.target)];
        b = qMakePair(Node::now(), randomSpread());
    }
    new Lookup(this, op, each, done, withIndex);
}

// ---------------------------------------------------------------- answering
// a fifth of the upload limit (an index node half of it), at least 256 KiB a minute; without a limit 4 MiB a
// minute (about 0.5 Mbit/s) for a router, 256 MiB for an index node, which its operator chose to run
qint64 Kad::answerBytesPerMinute() const
{
    if (maxAnswerBytes >= 0) return maxAnswerBytes;
    const bool index = m_node->options().indexNode;
    const qint64 limit = upLimit ? upLimit() : 0;
    if (limit > 0) return qMax<qint64>(256 * 1024, limit * 60 / (index ? 2 : 5));
    return index ? qint64(256) * 1024 * 1024 : 4 * 1024 * 1024;
}

// one host gets an eighth of it, so a few hosts cannot take all
qint64 Kad::answerBytesPerHost() const
{
    if (maxAnswerBytesPerHost >= 0) return maxAnswerBytesPerHost;
    return qMax<qint64>(64 * 1024, answerBytesPerMinute() / 8);
}

// 4 hosts' worth; an index node, whose other bounds are 10 times a router's, 10 times that (fourth fix round, 6): about
// 200 leaves behind one carrier NAT stay under it
int Kad::requestsPerSite() const
{
    if (maxRequestsPerSite >= 0) return maxRequestsPerSite;
    return 4 * maxPerHost * (m_node->options().indexNode ? 10 : 1);
}

qint64 Kad::answeredBytesTo(const Endpoint &e) const
{
    const QByteArray host = groupKey(e, Group::Host);
    return m_rate.count("B" + host, Node::now()) + m_rate.count("b" + host, Node::now());
}

qint64 Kad::storesBlockedFor(const QByteArray &host, const QByteArray &node) const
{
    return qMax<qint64>(0, m_blocked.value(host + node, 0) - Node::now());
}

bool Kad::responsibleFor(const QByteArray &target) const
{
    if (m_node->options().indexNode) return true;
    const Endpoint own = m_node->adopted();
    if (!m_node->actsAsRouter() || !own.isValid()) return false;   // no routing ID: responsible for nothing (9.2)
    const QByteArray mine = distance(routingId(m_node->id(), own, m_node->named()), target);
    int closer = 0;
    for (const Entry &e : m_table) closer += distance(routing(e.c), target) < mine;
    return closer < kBucket;
}

void Kad::answer(Exchange *x, QuicConn *c, const KadRequestMsg &m)
{
    if (m.search && m.store) return x->error(Err::Malformed);
    const qint64 now = Node::now();
    const QByteArray host = groupKey(c->remote(), Group::Host), site = groupKey(c->remote(), Group::Site);
    // every node answers a host a limited number of requests a minute; a storing node also a limited number
    // of all its answers and their bytes, so others' queries never take more than it can give
    while (!m_load.isEmpty() && now - m_load.first().first >= kMin) m_loadBytes -= m_load.takeFirst().second;
    // the BUSY answer of a Store from a sender over one of its limits (10.3: BUSY for every record; 10.8 "sender
    // over its request rate") counts against this host's own allowance for such answers only, never what this
    // node answers all hosts, so a sender past its limits takes nothing from the others (second fix round, N1;
    // third, L1); one that does not fit what is left of that allowance is Error{BUSY}
    const auto busyPerRecord = [&](KadAnswerMsg a, quint32 retryAfter) {
        a.results.clear();
        for (int i = 0; i < m.store->records; ++i) a.results << quint64(BusyResult);
        const QByteArray f = packedFrame(Msg::KadAnswer, a.encode());
        const qint64 n = frameBodyBytes(f);
        if (m_rate.count("b" + host, now) + n > answerBytesPerHost()) return x->error(Err::Busy, retryAfter);
        m_rate.add("b" + host, now, n);
        x->sendFrame(f, true);
    };
    // the host first, then its site with what its hosts may still send: a host past its own limit takes nothing
    // more of its site's, so one flooding host cannot shut out the other hosts of its /24
    // fourth fix round, 7: the site counts only the requests it lets in, so its refused ones do not keep it shut
    const bool hostOver = m_rate.add("h" + host, now) > maxPerHost;
    const bool siteOver = !hostOver && m_rate.count("H" + site, now) >= requestsPerSite();
    if (!hostOver && !siteOver) m_rate.add("H" + site, now);
    if (hostOver || siteOver) {
        // second audit, 10: nothing more is done for a host past its requests (no contacts looked up). Third audit,
        // N4: Error{BUSY} for a Store too, not an answer of BUSY results with `responsible` false (10.3 makes the
        // requester ignore such results and drop this node as not responsible)
        return x->error(Err::Busy, 60);
    }
    m_asker = c->peerId();
    // records cost bytes, and stores a signature check each: bounded in all and per host (below); a request for
    // contacts only (routing), or one this node is not responsible for, is answered whatever the records took
    const bool records = m.search || m.store;
    ++m_answered;
    // second audit, 5: only answers about records count against the budget; routing (contacts only: no search
    // and no store, kind NONE, an unknown kind, or not responsible, 10.3 step 3) never does, so it cannot use up
    // what searches and stores have. An answer counts only once admit() let it in: admit() checks what this
    // node, the host and its site may still have, and takes the answer's place in the minute; send() adds its
    // bytes on the wire. Nothing else counts, so no path counts an answer the checks did not see (third fix
    // round, M1). Whether it fits is asked before the work, so a Store that was applied is always answered
    // (second fix round, N2); its bytes may then pass the bounds by that one answer
    qsizetype slot = -1;
    const auto send = [&](const KadAnswerMsg &a0) {
        KadAnswerMsg a = a0;
        if (answerHookForTests) answerHookForTests(m, &a);      // [ed3k-avail] a storing node that lies (tests)
        const QByteArray f = packedFrame(Msg::KadAnswer, a.encode());
        if (slot >= 0) {
            const qint64 n = frameBodyBytes(f);                   // the body as sent, compressed or not
            m_load[slot].second += n;
            m_loadBytes += n;
            m_rate.add("B" + host, now, n);
            m_rate.add("S" + site, now, n);
        }
        x->sendFrame(f, true);
    };
    enum class Admit { Yes, NodeBusy, SenderBusy };
    bool fromReserve = false;
    const auto admit = [&] {
        const qint64 bytesAll = answerBytesPerMinute();
        if (m_load.size() >= maxAnswers || m_loadBytes >= bytesAll) return Admit::NodeBusy;
        if (m_rate.count("B" + host, now) >= answerBytesPerHost() || m_rate.count("S" + site, now) >= answerBytesPerSite()
            || m_rate.count("N" + host, now) >= answersPerHost() || m_rate.count("n" + site, now) >= answersPerSite())
            return Admit::SenderBusy;
        // third audit, N1: the last quarter of the answers and of their bytes is kept for light hosts (under a
        // 64th of either up to now this minute), a quarter of that for one site; see reserveOpen()
        fromReserve = m_load.size() >= maxAnswers - maxAnswers / kReserve || m_loadBytes >= bytesAll - bytesAll / kReserve;
        if (fromReserve
            && (m_rate.count("N" + host, now) >= qMax(1, maxAnswers / kLight) || m_rate.count("B" + host, now) >= bytesAll / kLight
                || m_rate.count("L" + site, now) >= qMax(1, maxAnswers / kReserve / kSiteShare)))
            return Admit::NodeBusy;
        if (fromReserve) m_rate.add("L" + site, now);
        m_load << qMakePair(now, qint64(0));
        slot = m_load.size() - 1;
        m_rate.add("N" + host, now);
        m_rate.add("n" + site, now);
        return Admit::Yes;
    };
    // third audit, N5: a request refused after admit() (its records MALFORMED) gives its place back
    const auto unadmit = [&] {
        if (slot < 0 || slot != m_load.size() - 1) return;
        m_loadBytes -= m_load.takeLast().second;
        m_rate.add("N" + host, now, -1);
        m_rate.add("n" + site, now, -1);
        if (fromReserve) m_rate.add("L" + site, now, -1);
        slot = -1;
    };
    const auto malformed = [&] {
        unadmit();
        x->error(Err::Malformed);
    };

    KadAnswerMsg a;
    // contacts closer to the target than we are, as the asker judges it
    Endpoint own = m_node->adopted();
    if (!own.isValid())
        if (const Node::Session *s = m_node->session(c)) own = Endpoint::fromWire(s->hello.observed);
    if ((m.want & 1) && acceptable(own, m_node->named())) {
        const QByteArray mine = distance(routingId(m_node->id(), own, m_node->named()), m.target);
        QList<Contact> l;
        const auto nearest = closest(m.target, 64);
        for (const Contact &n : nearest)
            if (l.size() < kPerAnswer && n.id != c->peerId() && distance(routing(n), m.target) < mine) l << n;
        a.nodes4 = packContacts(l, false);
    }
    // 10.3 "Order of checks", step 3: the kinds this node knows and whether the target is in its zone. A ROUTER
    // keeps every kind of version 1 (NOTE and the kinds of the extensions in ed3k_kinds.cpp), declining a whole
    // kind only by the operator's choice; an index node without ROUTER keeps SOURCE and KEYWORD and answers the
    // other kinds as a non-responsible node (11)
    const int kind = m.kind;
    const bool kept = kind == int(Kind::Source) || kind == int(Kind::Keyword) || (KindStore::stores(kind) && m_node->actsAsRouter());
    const bool known = kind == int(Kind::None) || kept;
    const bool keywordTooDeep = kind == int(Kind::Keyword) && m.search && m.level > 15;
    if (!m_store || !known || keywordTooDeep || !responsibleFor(m.target)) return send(a);
    a.responsible = true;
    const qint64 t = nowSec();
    if (kind == int(Kind::Keyword)) a.load = m_store->load(m.target);                // 10.8, every answer
    if (kept) a.spill = m_store->spill(m.target, kind, t);
    if (kind == int(Kind::None) || !records) return send(a);
    // third audit, N5: what is refused without any work is refused before admit() takes a place: stores of a
    // host and node whose records failed the signature check lately, and a search over the requests per kind
    if (m.store && (kind == int(Kind::Keyword) || KindStore::isSigned(kind)))
        if (const qint64 ms = storesBlockedFor(host, c->peerId()); ms > 0) return x->error(Err::Busy, quint32(ms / 1000 + 1));
    // requests per source host and kind: beyond, a store gets BUSY for every record, a search Error{BUSY}. Counted
    // once admit() let the request in (review of 0862668, Low 5)
    const QByteArray perKind = "k" + QByteArray::number(kind) + host;
    bool over = m_rate.count(perKind, now) >= maxPerKind;
    if (over && m.search) return x->error(Err::Busy, 60);
    // third audit, N3: a keyword search looks at every record of its target; what a host, a site and all hosts may
    // have looked at in a minute is bounded, a search that matches nothing paying as much as one that matches all.
    // Review of 0862668, M-2: with a site share and the light-host reserve of N1
    bool scanReserve = false;
    if (m.search && kind == int(Kind::Keyword)) {
        const qint64 all = scanAll(), used = m_rate.count(QByteArrayLiteral("c"), now), mine = m_rate.count("c" + host, now);
        if (mine >= scanPerHost() || m_rate.count("C" + site, now) >= scanPerSite() || used >= all) return x->error(Err::Busy, 60);
        scanReserve = used >= all - all / kReserve;
        if (scanReserve && (mine >= all / kLight || m_rate.count("Q" + site, now) >= all / kReserve / kSiteShare))
            return x->error(Err::Busy, 60);
    }
    // the node as a whole out of room: Error{BUSY}; a sender over its share (host or site): a Store BUSY for every
    // record, with the contacts, `load` and `spill` of a responsible answer (10.3, 10.8), a search Error{BUSY}
    // (third fix round, L1)
    if (const Admit in = admit(); in != Admit::Yes) {
        if (in == Admit::SenderBusy && m.store && m.store->records) return busyPerRecord(a, 30);
        return x->error(Err::Busy, 30);
    }
    m_rate.add(perKind, now);
    // records, not requests: 256 in one Store count 256; the ones after the 256th are REJECTED unread (10.3)
    if (m.store) {
        const qint64 offered = qBound(1, m.store->records, kStoreRecords);
        const qint64 before = m_rate.count("r" + host, now);
        if (m_rate.add("r" + host, now, offered) > maxRecordsPerHost) over = true;
        // and per site and all hosts together: each record is parsed and its name words hashed before any
        // signature budget. Only what the host was still allowed counts for its site, and only what the site was
        // still allowed in all, so no host and no site fills it for the others (fix round, 1; second, N4)
        const qint64 allowed = qBound<qint64>(0, maxRecordsPerHost - before, offered);
        const qint64 siteBefore = m_rate.count("R" + site, now);
        if (allowed > 0 && m_rate.add("R" + site, now, allowed) > recordsPerSite()) over = true;
        const qint64 siteAllowed = qBound<qint64>(0, recordsPerSite() - siteBefore, allowed);
        if (siteAllowed > 0 && m_rate.add("r*", now, siteAllowed) > maxRecordsInAll) over = true;
    }
    if (!kept || m_node->options().declineKinds.contains(kind)) {   // 10.3 "Declining": a whole kind, by own policy
        if (m.search) return send(a);
        if (!m.store->records) return malformed();
        for (int i = 0; i < m.store->records; ++i) a.results << quint64(Declined);
        return send(a);
    }
    if (kind != int(Kind::Source) && kind != int(Kind::Keyword)) {   // the other kinds of version 1 (ed3k_kinds.cpp)
        if (!m_store->kinds()->answer(m, {c->peerId(), c->peerKey(), c->remote()}, over, &a, t)) return malformed();
        return send(a);
    }
    if (m.search) {
        if (kind == int(Kind::Source)) {
            m_store->findSources(m.target, m.search->offset, &a, t);
            m_store->kinds()->findAnon(m.target, m.search->offset, &a, t);   // hops.md 4.3: after `sources`
        } else {
            qint64 examined = 0;
            m_store->findFiles(m.target, *m.search, &a, t, &examined);
            m_rate.add("c" + host, now, examined);
            m_rate.add("C" + site, now, examined);
            m_rate.add(QByteArrayLiteral("c"), now, examined);
            if (scanReserve) m_rate.add("Q" + site, now, examined);
        }
    } else if (kind == int(Kind::Source)) {
        const StoreMsg &s = *m.store;
        if (!s.source || s.also.size() % 16 || s.fileNames.size() > 1 + s.also.size() / 16) return malformed();
        for (const QString &n : s.fileNames)
            if (n.toUtf8().size() > 255) return malformed();
        PeerRec p = *s.source;
        // 10.3 (spec 334c62b): REJECTED per record for a non-empty id, fields of a wrong length, or an observed
        // address that is not acceptable (a LAN peer on the public network)
        bool bad = !p.id.isEmpty() || !p.lengthsOk() || p.relays4.size() > 44 || p.relays6.size() > 68
                   || !acceptable(c->remote(), m_node->named());
        QList<Contact> relays;
        parseContacts(p.relays4, false, &relays);
        parseContacts(p.relays6, true, &relays);
        for (const Contact &r : std::as_const(relays)) bad = bad || !acceptable(r.ep, m_node->named());
        bad = bad || (!p.ep6.isEmpty() && !acceptable(Endpoint::fromWire(p.ep6), m_node->named()));
        p.ep4 = c->remote().v4() ? c->remote().wire() : p.ep4;         // bound to the connection
        for (qsizetype i = -1; i < s.also.size() / 16; ++i) {
            const QByteArray target = i < 0 ? m.target : s.also.mid(i * 16, 16);
            StoreResult r = Rejected;
            if (over) r = BusyResult;
            else if (i >= 256 || bad) r = Rejected;
            else if (i >= 0 && !responsibleFor(target)) r = Far;
            else r = m_store->putSource(target, c->peerId(), p, s.fileNames.value(i + 1), c->remote(), t);
            a.results << quint64(r);
        }
        a.spill = m_store->spill(m.target, kind, t);
    } else {
        if (m.store->files.isEmpty()) return malformed();
        if (!m.store->signer.isEmpty() && m.store->signer.size() != 32) return malformed();
        const bool signer = !m.store->signer.isEmpty();
        const QByteArray key = signer ? m.store->signer : c->peerKey();
        // second audit, 10: one result per record in the order of the Store's fields, records of another kind
        // REJECTED, and the 256 counted over all of them (10.3)
        const StoreMsg &s = *m.store;
        int i = 0;
        const auto put = [&](bool mine, const std::function<StoreResult()> &f) {
            a.results << quint64(over ? BusyResult : i >= 256 || !mine ? Rejected : f());
            ++i;
        };
        const std::function<StoreResult()> no;
        if (s.source) put(false, no);
        for (const SignedMsg &f : s.files)
            put(true, [&] { return m_store->putKeyword(m.target, int(m.level), f, key, c->remote(), t, signer); });
        if (s.note) put(false, no);
        if (s.head) put(false, no);
        for (qsizetype n = 0; n < s.members.size(); ++n) put(false, no);
        if (s.sealed) put(false, no);
        if (s.anon) put(false, no);
        for (qsizetype n = 0; n < s.aliases.size() + s.names.size() + s.mail.size(); ++n) put(false, no);
        while (i < s.records) put(false, no);          // past the items read of a field: all after the 256th
        a.load = m_store->load(m.target);
        a.spill = m_store->spill(m.target, kind, t);
    }
    send(a);
}

// ---------------------------------------------------------------- the lookup
Lookup::Lookup(Kad *k, const KadRequestMsg &op, const Kad::Each &each, const Kad::Done &done, bool withIndex)
    : QObject(k), m_kad(k), m_node(k->m_node), m_op(op), m_each(each), m_done(done), m_r(op.store ? 8 : 4), m_m(op.store ? 9 : 5)
{
    m_op.want = 1;
    const auto index = m_op.kind && withIndex ? k->indexNodes() : QList<Contact>();
    if (!index.isEmpty()) add(index[0], true);                 // the one logged in to, asked beside the walk (11)
    // bootstrap.md 4.1: a store walks no table of fewer than 10 contacts (a named network may lower it); it asks
    // the index node alone then, which holds nothing (canStore: one is connected)
    const bool held = op.store && k->m_table.size() < k->m_node->options().storeNeedsContacts;
    const auto nearest = held ? QList<Contact>() : k->closest(op.target, 20);
    for (const Contact &c : nearest) add(c);
    QTimer::singleShot(60000, this, &Lookup::finish);
    QTimer::singleShot(0, this, &Lookup::step);
}

void Lookup::add(const Contact &c, bool index)
{
    if (c.id.size() != 16 || c.id == m_node->id() || !acceptable(c.ep, m_node->named()) || m_c.size() > 1000) return;
    for (const Cand &o : std::as_const(m_c))
        if (o.c.id == c.id) return;
    Cand n;
    n.c = c;
    n.index = index;
    n.dist = distance(m_kad->routing(c), m_op.target);
    m_c << n;
}

// the R closest that answered, within the limits per host, site and block
QList<int> Lookup::closestSet() const
{
    QList<int> order, out;
    // of the ROUTERs (Hello: ROUTER and nat = 1); for a kind, not one that answered not responsible: a leaf or such a
    // node takes no place in the set, its contacts still seed the walk (10.4, spec 334c62b)
    for (int i = 0; i < m_c.size(); ++i)
        if (m_c[i].state == Answered && !m_c[i].index && m_c[i].router && (m_op.kind == 0 || m_c[i].responsible)) order << i;
    std::sort(order.begin(), order.end(), [this](int a, int b) { return m_c[a].dist < m_c[b].dist; });
    Diversity d(1, 2, m_r / 2, m_node->named());
    for (int i : std::as_const(order))
        if (out.size() < m_r && d.take(m_c[i].c.ep)) out << i;
    return out;
}

int Lookup::nextAllowed(const QList<int> &set, bool onlyCloser) const
{
    int best = -1;
    for (int i = 0; i < m_c.size(); ++i) {
        const Cand &c = m_c[i];
        if (c.state != New || c.index || (best >= 0 && m_c[best].dist < c.dist)) continue;
        if (onlyCloser && set.size() >= m_r && !(c.dist < m_c[set.last()].dist)) continue;
        Diversity d(1, 2, m_r / 2, m_node->named());
        for (int s : set)
            if (m_c[s].dist < c.dist) d.add(m_c[s].c.ep);
        for (const Cand &o : m_c)
            if (o.state == Asked && !o.index && o.dist < c.dist) d.add(o.c.ep);
        if (d.fits(c.c.ep)) best = i;
    }
    return best;
}

void Lookup::step()
{
    if (m_over) return;
    for (int i = 0; i < m_c.size(); ++i)
        if (m_c[i].index && m_c[i].state == New) ask(i);
    int walking = 0, answers = 0;
    for (const Cand &c : std::as_const(m_c)) {
        walking += c.state == Asked && !c.index;
        answers += c.state == Answered && !c.index;
    }
    while (walking < kAlpha) {
        const QList<int> set = closestSet();
        int n = nextAllowed(set, true);
        // the set is complete: one more node at a time until enough have answered
        if (n < 0 && set.size() >= m_r && answers < m_m && walking == 0) n = nextAllowed(set, false);
        if (n < 0) break;
        ask(n);
        ++walking;
    }
    if (m_pending == 0) finish();
}

void Lookup::ask(int i)
{
    m_c[i].state = Asked;
    ++m_pending;
    PeerAddr p;
    p.id = m_c[i].c.id;
    p.ep = m_c[i].c.ep;
    const QPointer<Lookup> self(this);
    const auto over = std::make_shared<bool>(false);
    const auto end = [self, over, i](int type, const QByteArray &body, QuicConn *c) {
        if (!self || *over) return;
        *over = true;
        self->answered(i, type, body, c);
    };
    QTimer::singleShot(5000, this, [end] { end(-1, {}, nullptr); });
    m_node->reach(p, [self, end, over](QuicConn *c) {
        if (!self || *over) return;
        if (!c) return end(-1, {}, nullptr);
        self->m_node->request(c, Msg::KadRequest, self->m_op.encode(), 5000,
                              [end, conn = QPointer<QuicConn>(c)](int type, const QByteArray &body) { end(type, body, conn); });
    }, 5000);
}

void Lookup::answered(int i, int type, const QByteArray &body, QuicConn *conn)
{
    --m_pending;
    if (m_over) return;
    Cand &c = m_c[i];
    KadAnswerMsg a;
    QList<Contact> nodes;
    const bool good = type == int(Msg::KadAnswer) && conn && a.parse(body) && parseContacts(a.nodes4, false, &nodes)
                      && nodes.size() <= kPerAnswer;
    if (!good) {
        c.state = Failed;
        if (type != int(Msg::Error)) m_kad->failed(c.c);
        return step();
    }
    if (conn->weDialled()) m_kad->worked(c.c.id);             // not on a connection the contact opened (10.2)
    c.state = Answered;
    c.responsible = a.responsible;
    if (const Node::Session *ss = m_node->session(conn)) c.router = (ss->hello.caps & CapRouter) && ss->hello.nat == 1;
    const QByteArray from = c.dist, host = groupKey(c.c.ep, Group::Host);
    const Endpoint ep = c.c.ep;
    const bool index = c.index;
    if (a.responsible && m_op.store) {
        c.results = a.results;
        c.stored = a.results.isEmpty() || a.results.contains(quint64(Stored)) || a.results.contains(quint64(Older));
        // a SOURCE is settled by REJECTED (any node would answer so); for a KEYWORD REJECTED is a per-address or
        // per-publisher limit and counts with DECLINED toward the 4 declining nodes (keyword-load.md 3, 10.8)
        const bool keyword = m_op.kind == int(Kind::Keyword);
        const auto declining = [keyword](quint64 v) { return v == quint64(Declined) || (keyword && v == quint64(Rejected)); };
        c.judged = a.results.isEmpty();
        for (quint64 v : std::as_const(a.results)) c.judged = c.judged || (v != quint64(BusyResult) && !declining(v));
        c.declined = false;
        for (quint64 v : std::as_const(a.results)) c.declined = c.declined || (!c.judged && declining(v));
    }
    const QPointer<Lookup> self(this);
    if (a.responsible && m_each) {
        m_each(a, conn);
        if (!self || m_over) return;
    }
    Diversity d(1, 2, 4, m_node->named());                     // of one answer; none of the answerer's own host
    for (const Contact &n : std::as_const(nodes)) {            // an index node's contacts no different
        if (!n.ep.isValid() || !(distance(m_kad->routing(n), m_op.target) < from)) continue;
        if (!(m_node->named() && isPrivate(n.ep)) && groupKey(n.ep, Group::Host) == host) continue;
        if (d.take(n.ep)) add(n);
    }
    Q_UNUSED(ep)
    Q_UNUSED(index)
    step();
}

void Lookup::abandon()
{
    m_over = true;                                             // answered() and finish() call nothing from here on
    deleteLater();
}

void Lookup::finish()
{
    if (m_over) return;
    m_over = true;
    Kad::Result r;
    const auto set = closestSet();
    for (int i : set) r.closest << m_c[i].c;
    for (int i = 0; i < m_c.size(); ++i) {
        const Cand &c = m_c[i];
        if (c.state != Answered || !c.responsible || !(c.index || set.contains(i))) continue;
        r.anyResponsible = true;
        ++(c.stored ? r.stored : r.refused);
        r.full += !c.stored && c.results.contains(quint64(Full));
        r.judged += c.judged;
        r.declined += c.declined;
    }
    deleteLater();
    if (m_done) m_done(r);
}

} // namespace mx::ed3k
