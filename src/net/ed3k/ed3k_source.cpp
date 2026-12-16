// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_source.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QLoggingCategory>
#include <QtCore/QSaveFile>

#include "ed3k_tree.h"
#include "ed3k_zstd.h"
#include "mxhash/blake3.h"

namespace mx::ed3k {

Q_STATIC_LOGGING_CATEGORY(lcEd3k, "mx.ed3k", QtInfoMsg)   // [small-611]

// [small-611] the blocks [first, first + count) have the values of `node` now: ranges they cover are cut
void FileValues::noteValues(qint64 first, qint64 count, const QByteArray &node)
{
    const qint64 end = first + count;
    auto it = cvFrom.upperBound(first);
    if (it != cvFrom.begin()) {                          // a range from before `first` that reaches into it
        --it;
        const auto [oldEnd, oldNode] = it.value();
        if (oldEnd > first) {
            it.value().first = first;
            if (oldEnd > end) cvFrom.insert(end, {oldEnd, oldNode});
        }
    }
    for (it = cvFrom.lowerBound(first); it != cvFrom.end() && it.key() < end;) {
        const auto [oldEnd, oldNode] = it.value();
        it = cvFrom.erase(it);
        if (oldEnd > end) {
            cvFrom.insert(end, {oldEnd, oldNode});
            break;
        }
    }
    cvFrom.insert(first, {end, node});
}

QByteArray FileValues::valuesOf(qint64 block) const
{
    auto it = cvFrom.upperBound(block);
    if (it == cvFrom.cbegin()) return {};
    --it;
    return block < it.value().first ? it.value().second : QByteArray();
}

namespace {
constexpr qint64 kAvoid = 4 * 3600;                  // seconds a source is not used after wrong data (12.3, 12.4)

// [ed3k-1] the key under which a source with another size is avoided: the root and the size, so the download that
// starts again with the size it has (Download::noteSize) may use it
QByteArray sizeKey(const FileValues &f)
{
    return mx::hash::Blake3::hash(f.root + "/size/" + QByteArray::number(f.size));
}
constexpr qint64 kProofWait = 20;                    // seconds sources wait for the size proof, at most (12.3; askMore)
constexpr qint64 kHoldEnd = 45;                      // seconds from the first wait blocks are then held unchecked, at most
constexpr int kHeldMax = 16;                         // blocks held unchecked per download (4 MiB), asked ones included; at
                                                     // least one per source with a slot, so its slot is kept
constexpr int kMaxAvoid = 20000;
}

// ---------------------------------------------------------------- what the sources share
SourceHub::SourceHub(const QString &dataDir, QObject *parent) : QObject(parent)
{
    if (dataDir.isEmpty()) return;
    m_path = QDir(dataDir).filePath(QStringLiteral("avoid.txt"));
    QFile f(m_path);
    if (!f.open(QIODevice::ReadOnly)) return;
    const qint64 now = unixNow();
    while (!f.atEnd() && m_avoid.size() < kMaxAvoid) {
        const QList<QByteArray> w = f.readLine(200).trimmed().split(' ');
        const QByteArray root = QByteArray::fromHex(w.value(0)), node = QByteArray::fromHex(w.value(1));
        const qint64 until = w.value(2).toLongLong();
        if (w.size() == 3 && root.size() == 32 && node.size() == 16 && until > now && until <= now + kAvoid)
            m_avoid.insert(root + node, until);
    }
}

qint64 SourceHub::unixNow() { return QDateTime::currentSecsSinceEpoch() + s_clockShift; }

bool SourceHub::avoided(const QByteArray &root, const QByteArray &node) const
{
    return m_avoid.value(root + node, 0) > unixNow();
}

void SourceHub::avoid(const QByteArray &root, const QByteArray &node, qint64 seconds)
{
    const qint64 now = unixNow();
    m_avoid.removeIf([now](const auto &it) { return it.value() <= now; });
    if (m_avoid.size() >= kMaxAvoid) m_avoid.erase(m_avoid.begin());
    qint64 &until = m_avoid[root + node];
    until = qMax(until, now + seconds);
    save();
}

void SourceHub::save() const
{
    if (m_path.isEmpty()) return;
    QDir().mkpath(QFileInfo(m_path).path());
    QSaveFile f(m_path);
    if (!f.open(QIODevice::WriteOnly)) return;
    for (auto it = m_avoid.cbegin(); it != m_avoid.cend(); ++it)
        f.write(it.key().left(32).toHex() + ' ' + it.key().mid(32).toHex() + ' ' + QByteArray::number(it.value()) + '\n');
    f.commit();
}

bool SourceHub::takeTurn(const QByteArray &node, Ed3kSource *s)
{
    auto &l = m_turns[node];
    l.removeIf([](const QPointer<Ed3kSource> &p) { return p.isNull(); });
    if (!l.contains(s)) l << s;
    return l.first() == s;
}

void SourceHub::leaveTurn(const QByteArray &node, Ed3kSource *s)
{
    const auto it = m_turns.find(node);
    if (it == m_turns.end()) return;
    const bool had = !it->isEmpty() && it->first() == s;
    it->removeIf([s](const QPointer<Ed3kSource> &p) { return p.isNull() || p == s; });
    if (it->isEmpty()) {
        m_turns.erase(it);
        return;
    }
    if (had) {
        QTimer::singleShot(0, this, [next = it->first()] { if (next) next->turnCame(); });
        slotChanged(node);
    }
}

// The downloads waiting for an uploader may be asked for ranges only while the one holding it has a slot there
// (they can get the turn soon); else they wait quietly, not Ready, so the engine gives them nothing that would
// time out (its requests end after 60 s without data, and a source closes after 3 of them).
void SourceHub::slotChanged(const QByteArray &node)
{
    if (m_slotNews.contains(node)) return;
    m_slotNews.insert(node);
    QTimer::singleShot(0, this, [this, node] {
        m_slotNews.remove(node);
        const QList<QPointer<Ed3kSource>> l = m_turns.value(node);
        const Ed3kSource *holder = turnOf(node);
        const bool has = holder && holder->hasSlot();
        for (const QPointer<Ed3kSource> &p : l)
            if (p && p != holder) p->holderSlot(has);
    });
}

Ed3kSource *SourceHub::turnOf(const QByteArray &node) const
{
    for (const QPointer<Ed3kSource> &p : m_turns.value(node))
        if (p) return p;
    return nullptr;
}

bool SourceHub::othersWant(const QByteArray &node, const Ed3kSource *self) const
{
    for (const QPointer<Ed3kSource> &p : m_turns.value(node))
        if (p && p != self && p->wantsTurn()) return true;
    return false;
}

qint64 SourceHub::othersAskedSince(const QByteArray &node, const Ed3kSource *self) const
{
    qint64 since = 0;
    for (const QPointer<Ed3kSource> &p : m_turns.value(node))
        if (p && p != self && p->askedWhileWaiting() && (!since || p->askedWhileWaiting() < since)) since = p->askedWhileWaiting();
    return since;
}

bool SourceHub::takeParked(const QByteArray &node, const QByteArray &root, Exchange **x, QuicConn **c)
{
    const auto it = m_parked.find(node);
    if (it == m_parked.end() || it->root != root) return false;
    const Parked p = m_parked.take(node);
    if (!p.x || !p.x->stream() || !p.c || !p.c->isReady()) return false;
    *x = p.x;
    *c = p.c;
    return true;
}

void SourceHub::queuedAt(const QByteArray &node)
{
    const qint64 now = Node::now();
    m_queued.removeIf([now](const auto &it) { return it.value() < now; });
    // the longest come-back time and the half hour the uploader keeps the entry after it (12.5)
    m_queued.insert(node, now + (14400 + 1800) * Node::second());
}

// An uploader has a free slot for us (12.5): the download talking to it takes it on this exchange. One that
// has its own stream open there keeps that one (the slot comes on it) and leaves the offer unanswered.
void SourceHub::slotOffer(Exchange *x, QuicConn *c, const QByteArray &body)
{
    PbReader r(body);
    QByteArray root;
    while (r.next())
        if (r.field() == 1 && r.isBytes()) root = r.bytes();
    if (!r.ok() || root.size() != 32) return x->error(Err::Malformed);
    const QByteArray node = c->peerId();
    if (Ed3kSource *s = turnOf(node)) {
        if (s->takeOffer(x, c)) return;
        if (s->hasStream()) {                                  // the slot comes on the stream it has open
            if (x->stream()) x->stream()->leave();
            return;
        }
    }
    // a source the engine let go and will not open soon (banned, removed, a long queue left, paused)
    if (m_refused.contains(root + node)) {
        m_queued.remove(node);
        return x->error(Err::NotFound);
    }
    // no source can take it now, the engine may have let it go: a download that wants the file is answered at
    // once with a FileRequest (12.5: an offer unanswered after 30 s fails, two failures end the offers; the slot
    // then has 30 s to the first range), and the exchange waits up to 10 s for the source the engine opens
    // (second audit, answer 4)
    const QString download = wantedBy ? wantedBy(root) : QString();
    if (!download.isEmpty()) {
        if (const auto old = m_parked.take(node); old.x && old.x->stream()) old.x->stream()->leave();
        FileRequestMsg m;
        m.root = root;                               // no `have`: not told (third audit, L4: empty is "holds nothing")
        if (const PeerAddr own = ownAddr ? ownAddr() : PeerAddr(); !own.relays.isEmpty()) m.relays4 = packContacts(own.relays, false);
        x->send(Msg::FileRequest, m.encode());
        m_parked.insert(node, Parked{x, c, root});
        const QPointer<Exchange> px(x);
        QTimer::singleShot(10 * Node::second(), this, [this, node, px] {
            const auto it = m_parked.find(node);
            if (it == m_parked.end() || it->x != px) return;
            m_parked.erase(it);
            if (px && px->stream()) px->stream()->leave();
        });
        PeerAddr p;
        p.id = node;
        p.ep = c->remote();
        // the engine opens a new source at once, a known one after a failure within seconds (its backoff
        // shortened to 5 s for a source found again): the answered offer waits 10 s for it
        emit offerWaits(download, p);
        return;
    }
    const bool queued = m_queued.value(node, 0) >= Node::now();
    m_queued.remove(node);
    x->error(queued ? Err::NotFound : Err::Denied);           // nothing more wanted there / not queued there
}

void SourceHub::refuse(const QByteArray &node, const QByteArray &root, Refusal until)
{
    if (m_refused.size() > 10000) m_refused.removeIf([](const auto &it) { return it.value() == UntilResumed; });
    if (m_refused.size() > 10000) m_refused.clear();          // at worst an offer waits 20 s for nothing
    m_refused.insert(root + node, qMax(until, m_refused.value(root + node, UntilResumed)));
    if (const auto it = m_parked.find(node); it != m_parked.end() && it->root == root) {   // waiting for it: no more
        const Parked p = m_parked.take(node);
        if (p.x) p.x->error(Err::NotFound);
    }
}

void SourceHub::allowRoot(const QByteArray &root)
{
    m_refused.removeIf([&](const auto &it) { return it.value() == UntilResumed && it.key().startsWith(root); });
}

qint64 SourceHub::ratioLimit(int up)
{
    if (up <= 0 || up >= 20 * 1024) return 0;
    return qint64(up) * (up < 4 * 1024 ? 3 : up < 10 * 1024 ? 4 : 5);
}

qint64 SourceHub::ratioRoom(qint64 want, RateLimiter *l)
{
    const qint64 rate = ratioLimit(l ? l->limitBps(RateLimiter::Up) : 0);
    if (!rate) return want;
    const qint64 now = Node::now();
    if (!m_tokensAt) m_tokens = rate / 4;
    m_tokens = qMin(rate / 2, m_tokens + (now - m_tokensAt) * rate / 1000);   // half a second of burst
    m_tokensAt = now;
    return qBound<qint64>(0, m_tokens, want);
}

void SourceHub::ratioUse(qint64 n, RateLimiter *l)
{
    if (ratioLimit(l ? l->limitBps(RateLimiter::Up) : 0)) m_tokens -= n;
}

// ---------------------------------------------------------------- one source
Ed3kSource::Ed3kSource(Node *n, SourceHub *hub, RateLimiter *limiter, std::shared_ptr<FileValues> f, const PeerAddr &peer,
                       const SearchSource &desc)
    : m_node(n), m_hub(hub), m_limiter(limiter), m_f(std::move(f)), m_peer(peer), m_desc(desc)
{
    m_desc.extra.remove(QStringLiteral("fileSize"));   // said by this connection's FileStatus only
    m_desc.extra.remove(QStringLiteral("sizeProven"));   // said by this plugin's own check only (descriptor()); experiment G
    m_f->sources.insert(this);
    m_again.setSingleShot(true);
    m_comeBack.setSingleShot(true);
    m_waitReqs.setSingleShot(true);
    connect(&m_waitReqs, &QTimer::timeout, this, [this] {
        if (!m_x && m_waitTurn && m_state == Busy && !m_reqs.isEmpty())
            giveBack(Ready, MX_TT("Ready (another download of this user has the turn)"));
    });
    connect(&m_again, &QTimer::timeout, this, &Ed3kSource::readMore);
    connect(&m_comeBack, &QTimer::timeout, this, [this] { if (!m_x && m_state == Queued && !m_waitTurn) connectNow(); });
    connect(&m_watch, &QTimer::timeout, this, [this] {
        const qint64 t = Node::now();
        if (m_rateAt) m_rate = int((m_rate + (m_rateBytes * 1000 / qMax<qint64>(1, t - m_rateAt))) / 2);
        m_rateAt = t;
        m_rateBytes = 0;
        // no byte of a block for 60 s, time held back by our own limit not counted (12.5)
        const qint64 quiet = t - m_lastBytes - (m_heldSince ? t - m_heldSince : 0);
        if (!m_asked.isEmpty() && quiet > 60 * Node::second()) return fail(MX_TT("Timed Out"));
        if (m_waitsForProof) {                                 // the size proven, the fetcher gone, or the wait over
            const QPointer<Ed3kSource> self(this);
            askMore();
            if (!self) return;
        }
        if (m_hashFirst >= 0 && t - m_hashAt > 30 * Node::second()) {   // 12.4: failed; no further HashRequest on this stream
            m_lateFirst = m_hashFirst;
            m_lateCount = m_hashCount;
            m_hashFirst = -1;
            m_noHashes = true;
            m_hashRetryAt = 0;
        }
        if (m_noHashes && m_hashRetryAt && t >= m_hashRetryAt) {   // BUSY's retry_after is over (H1)
            m_noHashes = false;
            m_hashRetryAt = 0;
            const QPointer<Ed3kSource> self(this);
            emit availabilityChanged();                        // [ed3k2-604] offers again what it holds
            if (!self) return;
            askValuesAgain(t);
            if (!m_x) return;
        }
        // one file stream per uploader (12.5), so the downloads at one uploader take turns on its slot (the
        // uploader holds it 30 s for a new stream), while queued nothing is given away (the place is this one's):
        // - with nothing asked for 5 s, to another download that waits for it and wants ranges (one that never
        //   had its turn, or one the engine asked for ranges while it waited);
        // - asking, after another one was asked for ranges 20 s ago: no new blocks asked, and the turn goes once
        //   the asked ones are in; the ranges not done yet go back to the engine (not as a fault)
        if (!m_x || !m_slot || !m_reqs.isEmpty() || !m_asked.isEmpty()) m_idleSince = 0;
        else if (!m_idleSince) m_idleSince = t;
        if (m_x && m_slot && m_hub) {
            const qint64 since = m_hub->othersAskedSince(m_peer.id, this);
            const bool was = m_handing;
            m_handing = !m_reqs.isEmpty() && since && t - since >= 20 * Node::second();
            if (was && !m_handing) askMore();                // the other one no longer asks: go on
            if (!m_x) return;
        }
        const bool idle = m_idleSince && t - m_idleSince >= 5 * Node::second() && m_hub && m_hub->othersWant(m_peer.id, this);
        if (idle || (m_handing && m_asked.isEmpty())) {
            m_idleSince = 0;
            const bool known = m_known;                      // what the uploader has stays known: the engine
            endStream();                                     // may ask for ranges of it while this one waits
            m_known = known;
            m_hub->leaveTurn(m_peer.id, this);
            m_waitTurn = m_yielded = true;                   // wants the uploader again once asked for ranges
            m_askedSince = 0;
            m_rank = 0;
            m_hub->takeTurn(m_peer.id, this);
            // Ready again once the next one has its slot (SourceHub::slotChanged)
            giveBack(Connecting, MX_TT("Waiting: another download of this user has the turn"));
            return;
        }
        // [ed3k-avail] source exchange: asked again on the open stream once 10 min have passed (12.1)
        if (m_x && m_known && t - m_sourcesAskedAt >= 600 * Node::second()) {
            FileRequestMsg more;
            more.wantSources = kWantSources;
            m_x->send(Msg::FileRequest, more.encode());
            m_sourcesAskedAt = t;
        }
        const QPointer<Ed3kSource> self(this);
        verifyHeld();                                        // values another source brought
        if (!self) return;
        if (m_noValuesSince && !m_hashRetryAt && t - m_noValuesSince > 60 * Node::second()) return fail(MX_TT("No hash values"));
        askMore();
    });
}

void Ed3kSource::askValuesAgain(qint64 t)
{
    const qint64 n = blockCount(m_f->size), last = n - 1;
    if (!m_x || !m_slot || m_hashFirst >= 0 || n <= 1) return;
    if (m_text.english().startsWith(QLatin1String("This user is busy sending hash values"))) setState(m_state, m_reqs.isEmpty() ? MX_TT("Ready") : MX_TT("Transferring"));
    const auto has = [&](qint64 b) {
        const qint64 i = b * kBlock / kPiece;
        return i / 8 >= m_have.size() || (quint8(m_have[i / 8]) >> (i % 8) & 1);
    };
    if (!m_f->sizeProven && !m_f->cv.contains(last) && has(last)) return askValues(last, t);   // the final part first
    for (qint64 b = 0; b < n; ++b)
        if (!m_f->cv.contains(b) && has(b) && !m_partsRefused.contains(b / s_partBlocks * s_partBlocks)) return askValues(b, t);
}

Ed3kSource::~Ed3kSource()
{
    leaveFinal();
    m_f->sources.remove(this);
    endStream();
    if (m_hub) m_hub->leaveTurn(m_peer.id, this);
}

SearchSource Ed3kSource::descriptor() const
{
    SearchSource d = m_desc;
    // [ed3k-1] the size is proven: a final block passed the check under the root with this size (12.3). Only this
    // plugin says it, and the engine reads it of its sources only (Download::onSourceState)
    if (m_f->sizeProven) d.extra.insert(QStringLiteral("sizeProven"), m_f->size);
    if (m_state == Queued && m_rank > 0) d.extra.insert(QStringLiteral("queueRank"), int(qMin<quint32>(m_rank, 1000000)));
    return d;
}

void Ed3kSource::setState(State s, const TypedText &text)
{
    if (s == m_state && text.english() == m_text.english()) return;
    m_state = s;
    m_text = text;
    emit stateChanged();
}

QString Ed3kSource::clientName() const { return m_agent; }

// slow uploaders get one block at a time: every request must show progress within a minute
int Ed3kSource::maxPendingRequests() const { return m_rate > 1024 * 1024 ? 8 : m_rate > 64 * 1024 ? 4 : m_rate > 24 * 1024 ? 2 : 1; }

qint64 Ed3kSource::comeBackIn() const { return m_comeBack.isActive() ? m_comeBack.remainingTime() : -1; }

bool Ed3kSource::hasFinal() const
{
    const qint64 at = (blockCount(m_f->size) - 1) * kBlock;
    for (const auto &x : available())
        if (at >= x.first && at < x.second) return true;
    return false;
}

bool Ed3kSource::servesFinal() const { return m_slot && m_x && !m_reqs.isEmpty() && !m_finalFailed && hasFinal(); }

// Sixth fix round (12.3): after the 20 s wait, while a source can still serve block n-1 and for 45 s from the first
// wait at most, blocks are fetched but checked only once the size is proven: a bad one then counts against its sender
// alone. With nobody left to serve block n-1, or after the 45 s, they are checked under the tentative size (12.3)
// Seventh fix round: also while a source, failed at it or not, still has block n-1 in flight (an honest fetcher slower
// than 30 s), up to the same 45 s
bool Ed3kSource::holdsForProof(qint64 t) const
{
    if (m_f->sizeProven || !m_f->heldSince || t - m_f->heldSince >= kHoldEnd * Node::second()) return false;
    for (const Ed3kSource *o : std::as_const(m_f->sources))
        if (o->servesFinal() || o->finalInFlight()) return true;
    return false;
}

void Ed3kSource::askValues(qint64 block, qint64 t)
{
    const qint64 n = blockCount(m_f->size), part = block / s_partBlocks * s_partBlocks, end = qMin(n, part + s_partBlocks);
    if (m_partsRefused.contains(part)) return;       // not held there (L1)
    qint64 first = part;
    while (first < end - 1 && m_f->cv.contains(first)) ++first;   // after a lower count: the rest of the part
    m_hashFirst = first;
    m_hashCount = int(qMin(m_hashMax, end - first));
    m_hashAt = t;
    HashRequestMsg h;
    h.first = quint64(m_hashFirst);
    h.count = quint32(m_hashCount);
    m_x->send(Msg::HashRequest, h.encode());
}

bool Ed3kSource::finalInFlight() const
{
    const qint64 last = blockCount(m_f->size) - 1;
    return m_x && (m_asked.contains(last) || (m_in.size && qint64(m_in.offset) / kBlock == last));
}

// Seventh fix round: the fetcher of block n-1 keeps the role past 30 s while its bytes come on course to finish
// within 60 s of the request (a share of the block at least the share of the 60 s gone: 4,369 B/s on average for a
// full block). Progress is the block's bytes received; nothing else counts. So at 60 s only a block already in keeps
// it: the role lasts 60 s at most
bool Ed3kSource::finalOnCourse(qint64 t) const
{
    const qint64 last = blockCount(m_f->size) - 1, span = 60 * Node::second(), gone = t - m_finalAskedAt;
    if (!m_finalAskedAt || !m_in.size || qint64(m_in.offset) / kBlock != last) return false;
    return qint64(m_inData.size()) * span >= gone * qint64(m_in.size);
}

bool Ed3kSource::finalOnDisk()
{
    if (m_f->finalOnDisk < 0) {
        const qint64 last = blockCount(m_f->size) - 1;
        m_f->finalOnDisk = m_f->fromDisk && !m_f->fromDisk(last * kBlock, blockLength(m_f->size, last)).isEmpty();
    }
    return m_f->finalOnDisk > 0;
}

void Ed3kSource::diskProof()
{
    const qint64 last = blockCount(m_f->size) - 1;
    if (m_f->sizeProven || last < 1 || !m_f->cv.contains(last) || !finalOnDisk()) return;
    const QByteArray d = m_f->fromDisk(last * kBlock, blockLength(m_f->size, last));
    if (!d.isEmpty() && verifyBlock(m_f->root, m_f->size, last, d, m_f->cv.value(last))) {
        m_f->sizeProven = true;
        m_f->finalBy = nullptr;
        judgeOthers();
    } else {
        m_f->finalOnDisk = 0;                        // not what these values say: fetched as if not there
    }
}

// Our reviewer, after e2aded2: the size just proven, the blocks every other source holds are checked at once, so a
// source cannot escape its BadBlock by ending its stream before the next watch (endStream drops held blocks). This
// source's own are checked by blockComplete
void Ed3kSource::judgeOthers()
{
    QList<QPointer<Ed3kSource>> others;
    for (Ed3kSource *o : std::as_const(m_f->sources))
        if (o != this && !o->m_unverified.isEmpty()) others << o;
    for (const QPointer<Ed3kSource> &o : std::as_const(others))
        if (o) o->verifyHeld();
}

// [ed3k2-604] values of the file came: every source of it that waits after a hash BUSY offers more now
void Ed3kSource::valuesCame()
{
    QList<QPointer<Ed3kSource>> waiting;
    for (Ed3kSource *o : std::as_const(m_f->sources))
        if (o->m_hashRetryAt) waiting << o;
    for (const QPointer<Ed3kSource> &o : std::as_const(waiting))
        if (o) emit o->availabilityChanged();
}

void Ed3kSource::leaveFinal()
{
    if (m_f->finalBy == this) m_f->finalBy = nullptr;
}

QList<QPair<qint64, qint64>> Ed3kSource::available() const
{
    QList<QPair<qint64, qint64>> l;
    if (!m_known) return l;
    const qint64 pieces = (m_f->size + kPiece - 1) / kPiece;
    const qint64 n = blockCount(m_f->size);
    // review of 0862668, M-1: while it waits after BUSY to a HashRequest, blocks without values are not offered
    const bool waiting = m_hashRetryAt && n > 1;
    const auto add = [&](qint64 a, qint64 b) {
        if (!l.isEmpty() && l.last().second == a) l.last().second = b;
        else l << qMakePair(a, b);
    };
    for (qint64 i = 0; i < pieces; ++i) {
        const bool has = i / 8 >= m_have.size() || (quint8(m_have[i / 8]) >> (i % 8) & 1);
        if (!has) continue;
        const qint64 a = i * kPiece, b = qMin(m_f->size, a + kPiece);
        if (!waiting) {
            add(a, b);
            continue;
        }
        for (qint64 x = a / kBlock; x * kBlock < b; ++x)
            if (m_f->cv.contains(x)) add(x * kBlock, qMin(b, (x + 1) * kBlock));
    }
    // [ed3k2-604] known, and nothing that may be asked now (no piece held, or none with values while it waits after a
    // hash BUSY): said as such. An empty list is "not known yet", which the engine reads as the whole file: it asked
    // ranges that askMore() gave back at once, thousands of times a second
    if (l.isEmpty()) return nothingAvailable(m_f->size);
    return l;
}

void Ed3kSource::open()
{
    if (m_state != Idle && m_state != Failed && m_state != Closed) return;
    if (!m_node || !m_hub) {
        QTimer::singleShot(0, this, [this] { setState(Failed, MX_TT("Network is off")); });
        return;
    }
    m_hub->allow(m_peer.id, m_f->root);                       // the engine wants this source again
    const bool avoid = m_hub->avoided(m_f->root, m_peer.id) || m_node->banned(m_peer.id);
    const bool sized = m_hub->avoided(sizeKey(*m_f), m_peer.id);
    if (avoid || sized || (m_peer.ep.isValid() && !m_node->mayDial(m_peer.ep, m_f->root) && !m_node->connectionTo(m_peer.id))) {
        setState(Connecting, MX_TT("Connecting..."));
        QTimer::singleShot(0, this, [this, avoid, sized] {
            setState(Failed, avoid ? MX_TT("Not used: it sent wrong data")
                             : sized ? MX_TT("Not used: it has the file at another size")
                                     : MX_TT("Not reachable now"));
        });
        return;
    }
    // 12.5: one file stream per uploader. Waiting for the turn is no place in a remote queue: Connecting
    if (!m_hub->takeTurn(m_peer.id, this)) {
        m_waitTurn = true;
        setState(Connecting, MX_TT("Waiting: another download asks this user first"));
        return;
    }
    setState(Connecting, MX_TT("Connecting..."));
    Exchange *offer = nullptr;
    QuicConn *conn = nullptr;
    if (m_hub->takeParked(m_peer.id, m_f->root, &offer, &conn)) return startStream(conn, offer);   // it was opened for it
    connectNow();
}

void Ed3kSource::turnCame()
{
    if (!m_waitTurn) return;
    m_waitTurn = m_yielded = false;
    m_askedSince = 0;
    if ((m_state != Queued && m_state != Connecting && m_state != Ready && m_state != Busy) || m_x) return;
    // what the engine asked while it waited goes back: the uploader may queue it now; Ready with the slot
    const QPointer<Ed3kSource> self(this);
    giveBack(Connecting, MX_TT("Connecting..."));
    if (!self || m_state != Connecting || m_x || m_waitTurn) return;
    Exchange *offer = nullptr;
    QuicConn *conn = nullptr;
    if (m_hub && m_hub->takeParked(m_peer.id, m_f->root, &offer, &conn)) return startStream(conn, offer);   // waited for it
    connectNow();
}

void Ed3kSource::connectNow()
{
    if (!m_node) return fail(MX_TT("Network is off"));
    const QPointer<Ed3kSource> self(this);
    m_node->reach(m_peer, [self](QuicConn *c) {
        if (!self || !self->m_node || self->m_x) return;     // a slot offer came meanwhile
        if (self->m_state != Connecting && self->m_state != Queued && self->m_state != Busy) return;   // Busy: asked
        if (!c) {                                                                                     // while it waited
            if (self->m_peer.ep.isValid()) self->m_node->dialFailed(self->m_peer.ep, self->m_f->root);
            return self->fail(MX_TT("Unable to connect"));
        }
        self->startStream(c);
    });
}

bool Ed3kSource::takeOffer(Exchange *x, QuicConn *c)
{
    // the turn was handed to this one and turnCame() has not run yet: the offer is its own
    if (m_waitTurn && m_hub && m_hub->turnOf(m_peer.id) == this) m_waitTurn = m_yielded = false;
    if (m_x || m_waitTurn || (m_state != Queued && m_state != Connecting && m_state != Ready && m_state != Busy)) return false;
    startStream(c, x);
    return true;
}

void Ed3kSource::startStream(QuicConn *c, Exchange *offer)
{
    Exchange *x = offer;
    if (!x) {
        QuicStream *q = c->openStream();
        if (!q) return fail(MX_TT("Connection closed"));
        x = new Exchange(q, q);
    }
    m_comeBack.stop();
    m_conn = c;
    if (const Node::Session *s = m_node->session(c)) m_agent = s->hello.agent;
    m_x = x;
    m_known = m_slot = m_noHashes = false;
    m_hashRetryAt = 0;
    m_partsRefused.clear();
    QuicStream *q = x->stream();
    connect(q, &QuicStream::readyRead, this, &Ed3kSource::readMore);
    connect(q, &QuicStream::failed, this, &Ed3kSource::streamGone);
    FileRequestMsg m;
    m.root = m_f->root;                              // no `have`: not told (third audit, L4: empty is "holds nothing")
    m.brief = m_named;                               // size and name are known from an earlier stream
    m.wantSources = kWantSources;                    // [ed3k-avail] source exchange (12.1)
    m_sourcesAskedAt = Node::now();
    const PeerAddr own = m_node->ownAddr();
    if (!own.relays.isEmpty()) m.relays4 = packContacts(own.relays, false);
    m_x->send(Msg::FileRequest, m.encode());           // on an offer answered before: a later one, root ignored
    m_lastBytes = Node::now();
    m_heldSince = 0;
    if (q->available() || q->atEnd()) QTimer::singleShot(0, this, &Ed3kSource::readMore);   // came while it waited
    m_watch.start(int(qBound(qint64(20), 2 * Node::second(), qint64(2000))));
}

// the stream was reset or the connection is gone
void Ed3kSource::streamGone()
{
    if (m_comeBack.isActive()) return endStream();   // sent away until a later time: closing is normal
    // queued: the uploader keeps the place 30 min after a lost connection (12.5); back in a minute
    if (!m_slot && m_state == Queued && m_rank > 0)
        return comeBackAfter(60, MX_TT("Remotely Queued (%1)").num(m_rank));
    fail(MX_TT("Connection closed"));
}

void Ed3kSource::readMore()
{
    const QPointer<Ed3kSource> self(this);
    while (m_x && m_x->stream()) {
        QuicStream *q = m_x->stream();
        // the download limit: what may not be taken now stays in the stream, flow control does the rest
        if (q->available() > 0) {
            const qint64 want = qMin<qint64>(q->available(), 64 * 1024);
            const bool free = m_limiter && m_conn && m_limiter->exempt(m_conn->remote().address());
            // the ratio rule first, so the limiter gives no tokens that are not used
            qint64 n = m_hub ? m_hub->ratioRoom(want, m_limiter) : want;
            if (n > 0 && m_limiter && !free) n = m_limiter->acquireFor(RateLimiter::Down, Net::Ed3k, n);
            if (n > 0 && m_hub) m_hub->ratioUse(n, m_limiter);
            if (n <= 0) {
                if (!m_heldSince) m_heldSince = Node::now();
                q->pauseReading(true);
                m_again.start(50);
                return;
            }
            if (m_heldSince) {                               // time held back by our own limits is no stall
                m_lastBytes += Node::now() - m_heldSince;
                m_heldSince = 0;
            }
            q->pauseReading(false);
            const QByteArray d = q->read(n);
            if (m_limiter && free) m_limiter->accountExempt(RateLimiter::Down, Net::Ed3k, d.size(), d.size());
            else if (m_limiter) m_limiter->accountTraffic(RateLimiter::Down, Net::Ed3k, d.size(), d.size());
            emit fileBytes(d.size());
            m_rateBytes += d.size();
            m_x->reader.feed(d);
        }
        for (;;) {
            if (m_in.size) {
                const QByteArray raw = m_x->reader.takeRaw(m_in.size - m_inData.size());
                if (!raw.isEmpty()) m_lastBytes = Node::now();       // only block bytes are progress
                m_inData += raw;
                if (m_inData.size() < qsizetype(m_in.size)) break;
                blockComplete();
                if (!self || !m_x) return;
                continue;
            }
            int type = 0;
            QByteArray body;
            const auto r = m_x->reader.next(&type, &body);
            if (r == FrameReader::NeedMore) break;
            if (r != FrameReader::Frame) return fail(MX_TT("Protocol error"), true);
            if (!onFrame(type, body) || !self || !m_x) return;
        }
        if (!m_x->stream() || m_x->stream()->available() == 0) {
            if (m_x->stream() && m_x->stream()->atEnd()) {
                if (m_comeBack.isActive()) return endStream();
                fail(m_slot ? MX_TT("Connection closed") : MX_TT("Queue is full"));
            }
            return;
        }
    }
}

bool Ed3kSource::onFrame(int type, const QByteArray &body)
{
    switch (Msg(type)) {
    case Msg::FileStatus: {
        FileStatusMsg s;
        if (!s.parse(body)) { fail(MX_TT("Protocol error"), true); return false; }
        const QPointer<Ed3kSource> self(this);
        onStatus(s);
        return self && m_x;
    }
    case Msg::Block: {
        BlockMsg b;
        const bool head = b.parse(body) && b.size > 0 && b.size <= kBlock && b.offset % quint64(kBlock) == 0
                          && m_asked.contains(qint64(b.offset) / kBlock);
        const quint64 len = head ? quint64(blockLength(m_f->size, qint64(b.offset) / kBlock)) : 0;
        // 12.3: raw, or one zstd frame whose plain length is the range's
        const bool ok = head && (b.plain ? b.plain == len : b.size == len);
        if (!ok) { fail(MX_TT("Protocol error"), true); return false; }
        m_in = b;
        m_inData.clear();
        return true;
    }
    case Msg::HashAnswer: {
        HashAnswerMsg a;
        if (m_hashFirst < 0) {
            // the answer to a request given up after 30 s (a slow slot, a low upload limit at the uploader): used
            // when it proves out, else dropped; never a fault of the source (second audit, 2)
            const qint64 first = m_lateFirst;
            const int count = m_lateCount;
            m_lateFirst = -1;
            if (first < 0 || !a.parse(body) || a.cvs.size() != qsizetype(count) * 32
                || !verifyValues(m_f->root, m_f->size, first, a.cvs, a.proof))
                return true;
            for (int i = 0; i < count; ++i) m_f->cv.insert(first + i, a.cvs.mid(i * 32, 32));
            m_f->noteValues(first, count, m_peer.id);
            m_f->valuesFrom.insert(m_peer.id);
            const QPointer<Ed3kSource> self(this);
            valuesCame();
            if (!self) return false;
            verifyHeld();
            if (!self) return false;
            askMore();
            return bool(self) && bool(m_x);
        }
        const bool ok = a.parse(body) && a.cvs.size() == qsizetype(m_hashCount) * 32
                        && verifyValues(m_f->root, m_f->size, m_hashFirst, a.cvs, a.proof);
        if (!ok) { fail(MX_TT("Wrong hash values"), true); return false; }
        for (int i = 0; i < m_hashCount; ++i) m_f->cv.insert(m_hashFirst + i, a.cvs.mid(i * 32, 32));
        m_f->noteValues(m_hashFirst, m_hashCount, m_peer.id);
        m_f->valuesFrom.insert(m_peer.id);
        if (m_hashCount >= m_hashMax) m_hashMax = qMin<qint64>(32000, 2 * m_hashMax);   // M-1: back up after BUSY
        m_hashFirst = -1;
        const QPointer<Ed3kSource> self(this);
        valuesCame();
        if (!self) return false;
        verifyHeld();
        if (!self) return false;
        askMore();
        return bool(self) && bool(m_x);
    }
    case Msg::Error: {
        ErrorMsg e;
        e.parse(body);
        if (m_hashFirst >= 0 && (e.code == Err::NotFound || e.code == Err::Busy)) {
            // 12.4: another source is asked for the values. Third audit, H1 (spec d674522): not the same request
            // again; after BUSY this one is asked again after its retry_after, for half as many
            if (e.code == Err::Busy) {
                // review of 0862668, M-1: retry_after as told (5.6: 60 s without one, a value above 24 h read as
                // 24 h); the ranges whose values are missing go back to the engine (available() no longer offers
                // them: no fault), so a source that says "in hours" holds nothing up that other sources can do;
                // alone, it waits and says so
                const qint64 wait = e.retryAfter ? qMin<quint32>(e.retryAfter, 24 * 3600) : 60;
                m_hashMax = qMax(1, m_hashCount / 2);
                m_hashRetryAt = Node::now() + wait * Node::second();
                m_noHashes = true;
                m_noValuesSince = 0;
                m_hashFirst = -1;
                // [ed3k2-604] said in the log (the resident's log could not show it), once a BUSY
                qInfo().noquote() << "ed3k: a source is busy sending hash values; asks again in" << wait
                                  << "s, offers no block without values until then";
                const QPointer<Ed3kSource> self(this);
                emit availabilityChanged();          // [ed3k2-604] it offers less now
                if (!self) return false;
                askMore();                           // gives back the ranges lacking values: available() leaves them out
                if (!self || !m_x) return false;
                // [ed3k-avail] the authors' finding 2 on 6.02: queued (the slot taken back while the request was under
                // way) it stays Queued; Ready made the engine ask it, fail with "not ready" and drop it after three times
                if (m_slot)
                    setState(m_reqs.isEmpty() ? Ready : m_state,
                             MX_TT("This user is busy sending hash values, asks again in %1").arg(wait >= 120 ? MX_TT("%1 min").num((wait + 59) / 60) : MX_TT("%1 s").num(wait)));
                return true;
            } else {                                 // L1: not held there; other parts may be (a partial source)
                m_partsRefused.insert(m_hashFirst / s_partBlocks * s_partBlocks);
            }
            m_hashFirst = -1;
            askMore();
            return bool(m_x);
        }
        // third audit, L2: the late answer to a request given up after 30 s; the stream and the slot stay. [ed3k-avail]
        // the authors' finding 3: also while queued (it was read as a full queue, or NOT_FOUND as the file gone)
        if (m_lateFirst >= 0 && (e.code == Err::NotFound || e.code == Err::Busy)) {
            m_lateFirst = -1;
            return true;
        }
        if (e.code == Err::Busy && !m_slot) {
            // a full queue, or back too early (12.5): not sooner than it says, 60 s when it says nothing (5.6)
            comeBackAfter(e.retryAfter ? qMin<quint32>(e.retryAfter, 24 * 3600) : 60, MX_TT("Queue is full, asks again later"));
            return false;
        }
        fail(e.code == Err::NotFound ? MX_TT("File not shared any more")
             : e.code == Err::Busy   ? MX_TT("Queue is full")
                                     : MX_TT("Refused"));
        return false;
    }
    default:
        return true;                                 // additions of a later version
    }
}

// [ed3k-avail] 12.1: "downloader validates FileStatus.sources with 10.3's sources checks": a Peer with an endpoint
// or relay that is not acceptable is dropped whole (PeerAddr::from), one with neither is no source; never ourselves
// nor the uploader that names them
void Ed3kSource::takeNamed(const QList<PeerRec> &l)
{
    if (!m_node) return;
    QList<PeerAddr> out;
    QSet<QByteArray> ids;
    for (const PeerRec &r : l) {
        const PeerAddr p = PeerAddr::from(r, m_node->named());
        if (!p.usable() || p.id == m_node->id() || p.id == m_peer.id || ids.contains(p.id) || out.size() >= 50) continue;
        ids.insert(p.id);
        out << p;
    }
    if (!out.isEmpty()) emit sourcesNamed(out);
}

void Ed3kSource::onStatus(const FileStatusMsg &s)
{
    const QPointer<Ed3kSource> self(this);
    if (!s.sources.isEmpty()) {
        takeNamed(s.sources);
        if (!self || !m_x) return;
    }
    if (!m_known) {
        // [ed3k-1] every answer is a vote on the size for the engine (Download::noteSize, 12.3): this size or another
        if (s.size > 0 && s.size <= quint64(std::numeric_limits<qint64>::max()))
            m_desc.extra.insert(QStringLiteral("fileSize"), qint64(s.size));
        if (s.size != quint64(m_f->size)) {
            // not used for this size for 4 h; for another size it may be
            if (m_hub) m_hub->avoid(sizeKey(*m_f), m_peer.id, kAvoid);
            return fail(MX_TT("Different size: this download is %1 bytes, this user has %2 bytes").num(m_f->size).num(s.size), false);
        }
        emit stateChanged();                         // the engine reads the size it confirmed
        if (!self) return;
        if (s.ed2k.size() == 16) emit ed2kHashSeen(s.ed2k);
        if (!self) return;
        m_named = true;
    }
    const bool news = !m_known || s.have;
    m_known = true;
    if (s.have) m_have = *s.have;
    if (news) emit availabilityChanged();
    if (!self || !m_x) return;
    if (s.recheck) m_recheck = *s.recheck;
    if (s.rank) {
        const bool had = m_slot;
        m_slot = *s.rank == 0;
        if (m_slot != had && m_hub) m_hub->slotChanged(m_peer.id);   // the downloads waiting behind may be asked, or not
        if (m_slot) {
            m_rank = 0;
            setState(m_reqs.isEmpty() ? Ready : Busy, m_reqs.isEmpty() ? MX_TT("Ready") : MX_TT("Transferring"));
        } else {
            m_rank = *s.rank;
            if (m_hub) m_hub->queuedAt(m_peer.id);
            m_asked.clear();                         // void on both sides
            if (had && m_recheck == 0) m_x->send(Msg::FileRequest, FileRequestMsg().encode());   // 12.2
            const auto reqs = m_reqs;
            m_reqs.clear();
            for (const Req &r : reqs) {
                emit requestFinished(r.off, r.len, false, QStringLiteral("Upload slot taken back"));
                if (!self) return;
            }
            setState(Queued, MX_TT("Remotely Queued (%1)").num(m_rank));
        }
    }
    if (!self || !m_x) return;
    if (!m_slot && m_rank > 0 && m_recheck > 0) {
        // 12.5: the uploader closes the stream; a new one at the time it said, 1,800 to 14,400 s from now
        return comeBackAfter(qBound<quint32>(1800, m_recheck, 14400), MX_TT("Remotely Queued (%1)").num(m_rank));
    }
    if (s.ping) m_x->send(Msg::FileRequest, FileRequestMsg().encode());
    if (s.have) {                                    // a piece that went away: those blocks are no longer outstanding
        const auto ranges = available();
        m_asked.removeIf([&](qint64 b) {
            for (const auto &r : ranges)
                if (b * kBlock >= r.first && b * kBlock < r.second) return false;
            return true;
        });
    }
    askMore();
}

void Ed3kSource::giveBack(State st, const TypedText &text)
{
    m_waitReqs.stop();
    const auto reqs = m_reqs;
    m_reqs.clear();
    setState(st, text);                              // first, so the engine asks nothing more of it unless Ready
    const QPointer<Ed3kSource> self(this);
    for (const Req &r : reqs) {
        emit requestFinished(r.off, r.len, false, rangeNotAvailableError());   // asked again where it can be
        if (!self) return;
    }
}

void Ed3kSource::holderSlot(bool has)
{
    if (!m_waitTurn || m_x) return;
    if (has) {                                       // knows what the uploader has from its own turn: may be asked
        if (m_known && m_state == Connecting) setState(Ready, MX_TT("Ready (another download of this user has the turn)"));
        return;
    }
    if (m_state != Ready && m_state != Busy) return;
    m_yielded = true;                                // the holder lost its slot (queued, sent away): no claim, quiet
    m_askedSince = 0;
    giveBack(Connecting, MX_TT("Waiting: another download of this user has the turn"));
}

// The stream ends now (the uploader closes it too); the source waits in the queue and comes back then.
void Ed3kSource::comeBackAfter(qint64 seconds, const TypedText &text)
{
    const auto reqs = m_reqs;
    m_reqs.clear();
    endStream();
    m_comeBack.start(int(qMin<qint64>(seconds * Node::second(), INT_MAX)));
    const QPointer<Ed3kSource> self(this);
    for (const Req &r : reqs) {
        emit requestFinished(r.off, r.len, false, text.english());
        if (!self) return;
    }
    setState(Queued, text);
}

void Ed3kSource::request(qint64 off, qint64 len)
{
    // waiting for its turn at this uploader after it gave the stream away: asked for ranges, it wants the
    // uploader again, and the download holding it hands it over once it has nothing to ask (12.5)
    // Ready only while the holder has a slot. They go back before the engine would time them out (40 s), the
    // claim on the turn stays
    if (!m_x && m_waitTurn && (m_state == Ready || m_state == Busy) && len > 0 && off >= 0 && off <= m_f->size - len) {
        if (!m_askedSince) m_askedSince = Node::now();
        if (m_reqs.isEmpty()) m_waitReqs.start(int(qMin<qint64>(40 * Node::second(), INT_MAX)));
        m_reqs << Req{off, len, 0};
        m_yielded = false;
        setState(Busy, MX_TT("Waiting for its turn at this user"));
        return;
    }
    if (!m_slot || !m_x || len <= 0 || off < 0 || off > m_f->size - len) {
        QTimer::singleShot(0, this, [this, off, len] { emit requestFinished(off, len, false, QStringLiteral("Not ready")); });
        return;
    }
    m_reqs << Req{off, len, 0};
    setState(Busy, MX_TT("Transferring"));
    QTimer::singleShot(0, this, [this] {
        const QPointer<Ed3kSource> self(this);
        deliver();                                   // a block that was fetched for the request before
        if (self) askMore();
    });
}

void Ed3kSource::askMore()
{
    if (!m_slot || !m_x || m_reqs.isEmpty() || m_handing) return;
    if (m_hub && m_hub->avoided(m_f->root, m_peer.id)) return fail(MX_TT("Not used: its hash values were for another size"));
    const qint64 n = blockCount(m_f->size);
    const auto ranges = available();
    // 16 blocks outstanding; 2 while another download of this uploader waits with ranges, so its turn is not
    // held up by many blocks in flight (they cannot be taken back, 12.1)
    const int window = m_hub && m_hub->othersAskedSince(m_peer.id, this) ? 2 : 16;
    // fourth fix round, 2 (12.3): until the size is proven, a bad block counts against nobody and drops the values
    // with their sources for 4 h. So the final block comes first, before what the engine asked; it is kept for the
    // engine's own request of it later. Fifth fix round:
    // - its values (they are checked against the root) come from any source with a slot, one asking at a time
    //   (another after 10 s), and with them a final block already verified on disk proves the size at once;
    // - one source that can serve block n-1 (a slot, a stream, not failed at it) fetches it at a time, another after
    //   30 s, which marks the first as failed at it;
    // - while some other source can serve it, a source asks nothing else (a partial source cannot send the bad
    //   block that would cost the honest source of the values 4 h). This wait ends kProofWait after the first time
    //   a source with a slot was held back, for good: then blocks come under the tentative size as 12.3 allows. It
    //   is under the 30 s after which an uploader takes away a slot with no range outstanding (12.5)
    const qint64 last = n - 1;
    m_waitsForProof = false;
    if (n > 1 && !m_f->sizeProven && m_f->lastBlock.isEmpty()) {
        const qint64 t = Node::now();
        const qint64 part = last / s_partBlocks * s_partBlocks;
        if (!m_f->cv.contains(last) && m_hashFirst < 0 && !m_noHashes) {
            bool asking = false;
            for (const Ed3kSource *o : std::as_const(m_f->sources))
                asking = asking || (o != this && o->m_hashFirst >= 0 && o->m_hashFirst / s_partBlocks == part / s_partBlocks
                                    && t - o->m_hashAt < 10 * Node::second());
            if (!asking) askValues(last, t);
        }
        // already on disk and verified (a resumed download): with its values it proves the size, before any block
        // is checked (takeBlock); nothing is fetched for it and nobody waits for another source
    }
    int room = INT_MAX;
    if (n > 1 && !m_f->sizeProven && m_f->lastBlock.isEmpty() && !finalOnDisk()) {
        const qint64 t = Node::now();
        if (m_f->finalBy && m_f->finalBy != this && !m_f->finalBy->servesFinal())
            m_f->finalBy = nullptr;                             // lost its slot or its stream: another one fetches it
        if (m_f->finalBy && m_f->finalBy != this && t - m_f->finalSince > 30 * Node::second() && !m_f->finalBy->finalOnCourse(t)) {
            m_f->finalBy->m_finalFailed = true;                 // 30 s and no final block on course: not counted on any more
            m_f->finalBy = nullptr;
        }
        const bool serves = servesFinal();
        if (serves && (!m_f->finalBy || m_f->finalBy == this)) {
            if (m_f->finalBy != this) {
                m_f->finalBy = this;
                m_f->finalSince = t;
            }
            if (!m_asked.contains(last) && !m_unverified.contains(last)) {
                BlockRequestMsg f;
                f.offset << quint64(last * kBlock);
                f.length << quint64(blockLength(m_f->size, last));
                if (m_asked.isEmpty()) m_lastBytes = t;
                m_asked << last;
                m_finalAskedAt = t;
                m_x->send(Msg::BlockRequest, f.encode());
            }
            if (!m_unverified.contains(last)) return;          // in, its values not yet: on as the others
        } else if (m_f->finalBy == this) {
            m_f->finalBy = nullptr;                             // lost its slot: another one fetches it
        }
        bool others = false;
        for (const Ed3kSource *o : std::as_const(m_f->sources)) others = others || (o != this && o->servesFinal());
        if (others) {
            if (!m_f->heldSince) m_f->heldSince = t;
            if (t - m_f->heldSince < kProofWait * Node::second()) {
                m_waitsForProof = true;
                return;
            }
        }
        // sixth fix round: then blocks come, but are held unchecked until the proof (blockComplete). Seventh: one
        // budget of kHeldMax for the download, asked ones included, over all sources; a source with a slot that
        // holds and asks none may take one beyond it, so its slot is kept. Third audit, M1: blocks in flight when
        // the wait began are held too and may fill the budget, so a source with a slot and nothing outstanding for
        // 10 s may always ask one block (12.5: the uploader takes a slot with nothing outstanding for 30 s). Bound:
        // the budget, or the blocks outstanding when the wait began if more (at most 16 a source, 12.2), plus one
        // block a source each 10 s from the end of the 20 s wait to the 45 s: 3 a source
        if (holdsForProof(t)) {
            int all = 0, mine = int(m_unverified.size()), asking = 0;
            for (const qint64 b : std::as_const(m_asked)) asking += b != last;
            mine += asking;
            for (const Ed3kSource *o : std::as_const(m_f->sources)) {
                all += int(o->m_unverified.size());
                for (const qint64 b : o->m_asked) all += b != last;
            }
            const bool idle = asking == 0 && t - m_lastBytes >= 10 * Node::second();
            room = qMax(kHeldMax - all, mine == 0 || idle ? 1 : 0);
            if (room <= 0) {
                m_waitsForProof = true;
                return;
            }
        }
    }
    // sixth fix round: with block n-1 on disk and the size not proven yet, no block of another part than the final one
    // is asked, nor its values, before the final part's values are in (asked above): over 1 GiB, another part's
    // values could come first and a block be checked before the disk proof
    // Third audit, L1: only while a source with a slot has not said NOT_FOUND to that part, and for 30 s at most
    // (under the 60 s after which a source with no values is given up); then on under the tentative size (12.3)
    bool finalPartFirst = n > 1 && !m_f->sizeProven && !m_f->cv.contains(last) && finalOnDisk();
    if (finalPartFirst) {
        const qint64 t = Node::now(), lastPart = last / s_partBlocks * s_partBlocks;
        bool someone = false;
        for (const Ed3kSource *o : std::as_const(m_f->sources))
            someone = someone || (o->m_x && o->m_slot && !o->m_partsRefused.contains(lastPart));
        if (!m_f->finalPartSince) m_f->finalPartSince = t;
        finalPartFirst = someone && t - m_f->finalPartSince < 30 * Node::second();
    }
    BlockRequestMsg m;                               // compressed blocks are welcome (12.3)
    bool lacking = false;
    for (int k = 0; k < m_reqs.size(); ++k) {
        const Req r = m_reqs[k];
        for (qint64 b = (r.off + r.done) / kBlock; b * kBlock < r.off + r.len; ++b) {
            if (m_asked.contains(b) || m_blocks.contains(b) || (b == last && !m_f->lastBlock.isEmpty())) continue;
            bool has = false;
            for (const auto &x : ranges) has = has || (b * kBlock >= x.first && b * kBlock < x.second);
            if (!has && !m_unverified.contains(b)) {
                m_reqs.removeAt(k);
                emit requestFinished(r.off, r.len, false, rangeNotAvailableError());
                return;                              // the engine asks again as it sees fit
            }
            if (finalPartFirst && b / s_partBlocks != last / s_partBlocks) {
                lacking = true;
                continue;
            }
            if (n > 1 && !m_f->cv.contains(b)) {
                lacking = true;
                if (m_hashFirst < 0 && !m_noHashes) askValues(b, Node::now());   // the part around it, 1 GiB of file
                continue;
            }
            if (m_unverified.contains(b) || m_asked.size() >= window || m.offset.size() >= room) continue;
            m_asked << b;
            m.offset << quint64(b * kBlock);
            m.length << quint64(blockLength(m_f->size, b));
        }
    }
    // values neither here nor from another source: given up after a minute (watch)
    if (!lacking || m_hashFirst >= 0 || m_hashRetryAt) m_noValuesSince = 0;
    else if (!m_noValuesSince) m_noValuesSince = Node::now();
    if (!m.offset.isEmpty()) {
        if (m_asked.size() == m.offset.size()) m_lastBytes = Node::now();     // nothing was outstanding
        m_x->send(Msg::BlockRequest, m.encode());
    }
}

void Ed3kSource::blockComplete()
{
    const qint64 b = qint64(m_in.offset) / kBlock;
    QByteArray d = m_inData;
    const quint32 plain = m_in.plain;
    m_in = {};
    m_inData.clear();
    m_asked.removeOne(b);
    if (plain) {                                     // undecodable or of another length: a protocol fault (12.3)
        QByteArray out;
        if (!zstdDecode(d, plain, &out) || out.size() != qsizetype(plain)) return fail(MX_TT("Protocol error"), true);
        d = out;
    }
    if (m_hub && m_hub->avoided(m_f->root, m_peer.id)) return fail(MX_TT("Not used: its hash values were for another size"));
    const qint64 n = blockCount(m_f->size);
    if (n > 1 && (!m_f->cv.contains(b) || (b != n - 1 && holdsForProof(Node::now())))) {
        // its values were dropped while it came (a false size, 12.3): checked once there are values again; or held
        // for the size proof (sixth fix round)
        m_unverified.insert(b, d);
        if (plain) m_unverifiedZ.insert(b);
        else m_unverifiedZ.remove(b);
        return askMore();
    }
    const bool proven = m_f->sizeProven;
    if (!takeBlock(b, d, plain != 0)) return;
    const QPointer<Ed3kSource> self(this);
    deliver();
    if (self && !proven && m_f->sizeProven) emit stateChanged();   // the engine reads the proof (descriptor())
    if (self && m_f->sizeProven) verifyHeld();       // its own held blocks, the size proven by this one
    if (self) askMore();
}

bool Ed3kSource::takeBlock(qint64 b, const QByteArray &d, bool compressed)
{
    diskProof();                                     // a final block on disk proves the size first (fifth fix round)
    if (verifyBlock(m_f->root, m_f->size, b, d, m_f->cv.value(b))) {
        // 12.3 (spec 334c62b): only the final block, at its exact counter and trailing length, proves the size;
        // an interior block can verify under a false size
        const bool proof = b == blockCount(m_f->size) - 1 && !m_f->sizeProven;
        if (b == blockCount(m_f->size) - 1) {
            m_f->sizeProven = true;
            m_f->finalBy = nullptr;
            m_f->lastBlock = d;                      // fetched first (askMore): kept for the engine's request of it
        }
        m_blocks.insert(b, d);
        if (proof) judgeOthers();
        return true;
    }
    // [small-611] said in the log (no node ID): how it came, whose values it was checked against, the size
    const QByteArray by = m_f->valuesOf(b);
    qCInfo(lcEd3k).noquote() << "a block failed its check: offset" << b * kBlock << "length" << d.size()
                             << (compressed ? "(came compressed)," : "(came raw),")
                             << (blockCount(m_f->size) == 1 ? "checked against the root,"
                                 : by.isEmpty()            ? "values of no known source,"
                                 : by == m_peer.id         ? "values of this source,"
                                                           : "values of another source,")
                             << (m_f->sizeProven ? "size proven" : "size not proven yet");
    if (m_f->sizeProven) {
        BlockMsg bad;
        bad.offset = quint64(b * kBlock);
        if (m_x) m_x->send(Msg::BadBlock, bad.encode());
        const QPointer<Ed3kSource> self(this);
        emit badBlock(m_peer.id);
        if (self) fail(MX_TT("Sent wrong data"), true);
        return false;
    }
    // 12.3: before the final block passed, the values may belong to a false size (a file of one block too: its
    // root then is another). Nothing counts, nobody is told; neither this sender nor the sources of those values are
    // used for this file for 4 h
    if (m_hub)
        for (const QByteArray &v : std::as_const(m_f->valuesFrom)) m_hub->avoid(m_f->root, v, kAvoid);
    m_f->cv.clear();
    m_f->cvFrom.clear();
    m_f->valuesFrom.clear();
    fail(MX_TT("Sent wrong data"), true);
    return false;
}

void Ed3kSource::verifyHeld()
{
    if (m_unverified.isEmpty()) return;
    const QPointer<Ed3kSource> self(this);
    bool any = false;
    const auto held = m_unverified;
    const qint64 last = blockCount(m_f->size) - 1;
    const bool hold = holdsForProof(Node::now());
    for (auto it = held.cbegin(); it != held.cend(); ++it) {
        if (!m_f->cv.contains(it.key()) || (hold && it.key() != last)) continue;
        m_unverified.remove(it.key());
        const bool z = m_unverifiedZ.contains(it.key());
        m_unverifiedZ.remove(it.key());
        if (!takeBlock(it.key(), it.value(), z) || !self) return;
        any = true;
    }
    if (any) deliver();
}

void Ed3kSource::deliver()
{
    const QPointer<Ed3kSource> self(this);
    for (int i = 0; i < m_reqs.size();) {
        Req &r = m_reqs[i];
        const qint64 at = r.off + r.done, b = at / kBlock;
        // the final block kept since it was fetched first: taken now, the cache no longer holds it (fifth fix round)
        if (b == blockCount(m_f->size) - 1 && !m_f->lastBlock.isEmpty()) {
            if (!m_blocks.contains(b)) m_blocks.insert(b, m_f->lastBlock);
            m_f->lastBlock.clear();
        }
        const auto it = m_blocks.constFind(b);
        if (it == m_blocks.constEnd()) { ++i; continue; }
        const QByteArray part = it->mid(at - b * kBlock, r.len - r.done);
        r.done += part.size();
        const Req now = r;
        if (now.done >= now.len) m_reqs.removeAt(i);
        emit data(at, part);
        if (!self) return;
        if (now.done >= now.len) {
            emit requestFinished(now.off, now.len, true, QString());
            if (!self) return;
            i = 0;                                   // the list may have changed meanwhile
        }
    }
    // blocks no request needs any more; two stay, requests may begin inside a block
    for (auto it = m_blocks.begin(); it != m_blocks.end() && m_blocks.size() > 2;) {
        bool needed = false;
        for (const Req &r : std::as_const(m_reqs))
            needed = needed || (it.key() * kBlock < r.off + r.len && (it.key() + 1) * kBlock > r.off + r.done);
        it = needed ? std::next(it) : m_blocks.erase(it);
    }
    if (m_reqs.isEmpty() && m_slot && m_state == Busy) setState(Ready, MX_TT("Ready"));
}

void Ed3kSource::cancelRequests()
{
    // no message takes a range back (12.1): what is outstanding still arrives and is kept if it is useful
    m_reqs.clear();
    m_waitReqs.stop();
    if (!m_x && m_waitTurn && m_state == Busy) {               // nothing to ask any more: no claim on the turn
        m_yielded = true;
        m_askedSince = 0;
        setState(Ready, MX_TT("Ready (another download of this user has the turn)"));
    }
    if (m_slot && m_state == Busy) setState(Ready, MX_TT("Ready"));
}

void Ed3kSource::endStream()
{
    // seventh fix round: blocks held unchecked go with the stream. Its ranges went back to the engine, so a good one
    // would not be delivered; a bad one never checked costs nobody anything; and the budget is free at once
    m_unverified.clear();
    m_unverifiedZ.clear();
    if (m_slot && m_x && m_hub) m_hub->slotChanged(m_peer.id);
    m_watch.stop();
    m_again.stop();
    if (m_x && m_x->stream()) {
        QuicStream *q = m_x->stream();
        QObject::disconnect(q, nullptr, this, nullptr);
        q->leave();
    }
    m_x = nullptr;
    m_asked.clear();
    m_in = {};
    m_inData.clear();
    m_hashFirst = m_lateFirst = -1;
    m_noValuesSince = m_heldSince = 0;
    m_slot = m_known = m_handing = false;
}

void Ed3kSource::fail(const TypedText &text, bool avoid)
{
    leaveFinal();
    if (avoid && m_hub) m_hub->avoid(m_f->root, m_peer.id, kAvoid);
    endStream();
    m_comeBack.stop();
    m_waitReqs.stop();
    m_waitTurn = false;
    if (m_hub) m_hub->leaveTurn(m_peer.id, this);
    const auto reqs = m_reqs;
    m_reqs.clear();
    const QPointer<Ed3kSource> self(this);
    for (const Req &r : reqs) {
        emit requestFinished(r.off, r.len, false, text.english());
        if (!self) return;
    }
    setState(Failed, text);
}

void Ed3kSource::close()
{
    // 12.5 (spec 334c62b): a download that no longer wants the file from this uploader says so before closing, so
    // the slot is released without hold and the queue entry dropped. Not when paused or merely dropped: it may
    // come back
    if (m_x && m_x->stream()
        && (m_closeCode == QLatin1String("done") || m_closeCode == closeCancelled() || m_closeCode == closeBanned()
            || m_closeCode == closeLeftQueue())) {
        FileRequestMsg m;
        m.done = true;
        m_x->send(Msg::FileRequest, m.encode());
    }
    endStream();
    m_comeBack.stop();
    m_waitReqs.stop();
    m_waitTurn = false;
    if (m_hub) {
        m_hub->leaveTurn(m_peer.id, this);
        // what the engine said (RangeSource::setCloseReason): it will not open this source again soon
        if (m_closeCode == closeBanned() || m_closeCode == closeLeftQueue())
            m_hub->refuse(m_peer.id, m_f->root, SourceHub::UntilOpened);
        else if (m_closeCode == closePaused() || m_closeCode == closeCancelled())
            m_hub->refuse(m_peer.id, m_f->root, SourceHub::UntilResumed);
    }
    m_reqs.clear();
    m_blocks.clear();
    m_unverified.clear();
    m_unverifiedZ.clear();
    m_state = Closed;
}

} // namespace mx::ed3k
