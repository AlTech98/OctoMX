// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: our searches (paced, see SearchPace), the answers to the searches of others, browse, whois.
#include "slsk_plugin_impl.h"
#include "slsk_source.h"
#include "slsk_upload.h"

#include "mx/settings_keys.h"
#include "mx/ui_text.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QRandomGenerator>

namespace mx::slsk {

namespace {
constexpr int kMaxAnswering = 40;        // answers on their way to other users at once
constexpr int kMaxAnswerFiles = 150;
constexpr int kMaxWaitingSearches = 30;
constexpr int kHitsPerUser = 150, kHitsPerHost = 300;   // of one search: nobody fills the list alone
}

// ---------------------------------------------------------------- our searches
void SoulseekPlugin::search(const mx::SearchQuery &q)
{
    auto done = [this, id = q.id] { QTimer::singleShot(0, this, [this, id] { emit searchDone(id); }); };
    if (m_login != LoggedIn) return done();
    QString text = searchText(q.text + QLatin1Char(' ') + q.text2);
    if (wordsOf(text).join(QString()).size() < 3) return done();
    const QStringList ext = mx::queryExtensions(q);
    if (ext.size() == 1 && !wordsOf(text).contains(ext.first())) text += QLatin1Char(' ') + ext.first();
    const qint64 now = m_clock.elapsed();
    if (q.background) {
        // the searches a running download makes by itself are wishes: the server names how often one
        // may be sent (a few minutes); what comes earlier is left out
        if (m_lastWishlist >= 0 && now - m_lastWishlist < m_wishlistMs) return done();
        m_lastWishlist = now;
    }
    int waiting = 0;
    for (const auto &o : std::as_const(m_searches)) if (o->sentAt < 0 && !o->done) ++waiting;
    if (waiting >= kMaxWaitingSearches) return done();
    auto s = std::make_shared<Search>();
    s->q = q;
    s->text = text;
    for (const QString &w : text.split(QLatin1Char(' '))) if (!w.startsWith(QLatin1Char('-'))) s->words << w;
    do { s->token = QRandomGenerator::system()->generate(); } while (s->token == 0 || m_searches.contains(s->token));
    s->number = ++m_searchNumber;
    m_searches.insert(s->token, s);
    sendDueSearches();
}

void SoulseekPlugin::sendDueSearches()
{
    const qint64 now = m_clock.elapsed();
    QList<quint32> tokens = m_searches.keys();   // the token is known to everybody who is asked, so it says nothing
    std::sort(tokens.begin(), tokens.end(), [this](quint32 a, quint32 b) { return m_searches[a]->number < m_searches[b]->number; });
    for (quint32 t : std::as_const(tokens)) {
        const auto s = m_searches.value(t);
        if (!s) continue;
        if (s->sentAt < 0 && !s->done) {
            if (!s->q.background && !pace.take(now)) continue;   // its turn comes
            s->sentAt = now;
            sendServer(s->q.background ? srv::WishlistSearch : srv::FileSearch, Writer().u32(t).str(s->text).d);
            mapSearchSent(s.get());   // [maps-1]
        } else if (s->sentAt >= 0 && now - s->sentAt > timing.searchMs) {
            if (!s->done) {
                flushHits();
                s->done = true;
                mapSearchEnded(s.get());   // [maps-1]
                emit searchDone(s->q.id);
            }
            if (now - s->sentAt > timing.searchMs * 4) m_searches.remove(t);   // late answers count a while longer
        }
    }
}

void SoulseekPlugin::cancelSearch(quint32 queryId)
{
    for (auto it = m_searches.begin(); it != m_searches.end();) {
        if ((*it)->q.id != queryId) { ++it; continue; }
        mapSearchEnded(it->get());   // [maps-1]
        it = m_searches.erase(it);
    }
}

void SoulseekPlugin::onSearchResponse(PeerLink *l, const QByteArray &d)
{
    if (m_searches.isEmpty()) return;
    // the question first: an answer to none of ours is not even unpacked. Nor is a second one from the
    // same user and address (a false bob does not keep the real one's answer out)
    QString who;
    quint32 token = 0;
    if (!peekSearchResponse(d, &who, &token)) return l->drop();
    const auto s = m_searches.value(token);
    const QString key = l->user() + QLatin1Char('|') + QString::number(l->peerIp());
    if (!s || s->sentAt < 0 || s->seen.contains(key) || s->seen.size() > 20000) return;
    const int perHost = lanIp(l->peerIp()) ? kHitsPerHost * 50 : kHitsPerHost;   // a router can stand for everybody
    if (s->hits >= qMax(1, s->q.maxResults) * 2 || s->perHost.value(l->peerIp()) >= perHost) {
        if (s->hits >= qMax(1, s->q.maxResults) * 2 && !s->cutSent) {   // [iss-2] our limit: answers not taken
            s->cutSent = true;
            mx::SearchCut c;
            c.net = mx::Net::Soulseek;
            c.source = QStringLiteral("Soulseek");
            c.reason = mx::SearchCut::OurLimit;
            c.limit = qMax(1, s->q.maxResults) * 2;
            c.delivered = s->hits;
            emit searchCut(s->q.id, c);
        }
        if (s->map) ++s->map->run.stepsLeftOut;   // [maps-1]
        return;
    }
    s->seen.insert(key);
    s->perHost[l->peerIp()] += 5;   // an answer without a fitting file was work, too
    const Address known = m_addr.value(l->user());
    if (!l->trusted && known.ip && !(m_hidden && lanIp(l->peerIp())) && m_clock.elapsed() - known.at < 60000 && !sameAddress(l->peerIp(), known.ip))
        return l->drop();   // not that user
    SearchResponse a;
    if (!parseSearchResponse(d, &a)) return l->drop();
    int mine = 0;
    int left = int(a.files.size());
    for (const File &f : std::as_const(a.files)) {
        --left;
        const QString name = baseName(f.path);
        if (name.isEmpty() || f.size <= 0) continue;
        if (s->q.minSize > 0 && f.size < s->q.minSize) continue;
        if (s->q.maxSize > 0 && f.size > s->q.maxSize) continue;
        // some programs answer everything: the words have to be in the path
        bool all = true;
        for (const QString &w : std::as_const(s->words)) if (!f.path.contains(w, Qt::CaseInsensitive)) { all = false; break; }
        if (!all || !mx::fileNameMatchesFileType(s->q, name, mx::MediaType::Any, f.bitrate)) continue;
        mx::SearchHit h;
        h.queryId = s->q.id;
        h.fileName = name;
        h.path = f.path;
        h.size = f.size;
        h.durationSec = f.duration;
        h.bitrateKbps = f.bitrate;
        h.sampleRateHz = f.sampleRate;
        mx::SearchSource src;
        src.net = src.user.net = net();
        src.user.id = src.user.name = l->user();
        src.connection = speedText(a.speed);
        src.freeSlots = a.slotFree ? 1 : 0;
        src.extra.insert(QStringLiteral("path"), f.path);
        if (f.latin1) src.extra.insert(QStringLiteral("latin1"), true);
        if (a.queue) src.extra.insert(QStringLiteral("queue"), int(qMin(a.queue, 1000000u)));
        h.sources << src;
        s->pending << h;
        ++s->hits;
        if (++mine >= kHitsPerUser || ++s->perHost[l->peerIp()] >= perHost) {
            if (left > 0 && !s->cutSent) {   // [iss-2] files of this answer our per-user limit did not take
                s->cutSent = true;
                mx::SearchCut c;
                c.net = mx::Net::Soulseek;
                c.source = QStringLiteral("Soulseek");
                c.reason = mx::SearchCut::OurLimit;
                c.limit = mine >= kHitsPerUser ? kHitsPerUser : perHost;
                c.delivered = s->hits;
                emit searchCut(s->q.id, c);
            }
            break;
        }
    }
    mapAnswer(s.get(), l->user(), a, mine);   // [maps-1]
    if (!s->pending.isEmpty() && !m_flush.isActive()) m_flush.start();
}

void SoulseekPlugin::flushHits()
{
    const auto all = m_searches;
    for (const auto &s : all) {
        if (s->pending.isEmpty()) continue;
        const QList<mx::SearchHit> hits = s->pending;
        s->pending.clear();
        emit searchHits(s->q.id, hits);
    }
}

// ---------------------------------------------------------------- the searches of others
void SoulseekPlugin::answerSearch(const QString &user, quint32 token, const QString &terms)
{
    mapSearchOfOther(user);   // [maps-1] all of them, whatever comes of it
    if (user == m_user || user.isEmpty() || !m_sharesReady || m_shares->files() == 0) return;
    if (isIgnored(user) || !m_shares->mayMatch(terms)) return;
    if (m_answering >= kMaxAnswering) { ++m_answerStats.busy; return; }   // [share-gnut] counted: not looked at
    // every answer makes us ask the server for that user: so many per second, not as many as a parent sends
    if (!m_answerPace.take(m_clock.elapsed())) { ++m_answerStats.busy; return; }
    int brief = 0;
    for (const PeerLink *l : std::as_const(m_links)) if (l->brief) ++brief;
    if (brief >= kMaxAnswering) { ++m_answerStats.busy; return; }
    ++m_answering;
    work([this, user, token, terms, me = m_user, idx = m_shares, excluded = m_excluded, free = m_uploads->slotFree(),
          queued = m_uploads->queued()]() -> std::function<void()> {
        const auto found = idx->search(terms, kMaxAnswerFiles, excluded);
        QByteArray z;
        QStringList files;   // [share-gnut] for the counts of each file
        for (const ShareIndex::Entry *e : found) files << e->file.path;
        if (!found.isEmpty()) {
            Writer w;
            w.str(me).u32(token).u32(quint32(found.size()));
            for (const ShareIndex::Entry *e : found) writeFile(w, e->path.toUtf8(), e->file);
            w.u8(free ? 1 : 0).u32(0).u32(quint32(queued)).u32(0).u32(0);
            z = deflateZ(w.d);
        }
        return [this, user, z, files] {
            if (!z.isEmpty()) noteAnswer(files, 0);
            if (z.isEmpty() || m_login != LoggedIn) {
                if (!z.isEmpty()) noteAnswer(files, -1);
                m_answering = qMax(0, m_answering - 1);
                return;
            }
            const bool had = existingPeer(user) != nullptr;
            withPeer(user, 'P', this, [this, z, had, files](PeerLink *l, const QString &why) {
                m_answering = qMax(0, m_answering - 1);
                if (!l) {
                    noteAnswer(files, -1);
                    qCDebug(lcSlsk).noquote() << "an answer with" << files.size() << "files did not go out:" << why;
                    return;
                }
                l->brief = !had && !isPartner(l->user());
                l->send(peer::SearchResponse, z);
                ++m_answeredSearches;   // [res-1] an answer sent, not a search seen
                noteAnswer(files, 1);
            });
        };
    });
}

// ---------------------------------------------------------------- the worker
void SoulseekPlugin::work(const std::function<std::function<void()>()> &job)
{
    const std::shared_ptr<bool> alive = m_alive;
    m_work.start([job, alive] {
        const std::function<void()> then = job();
        if (QCoreApplication *app = QCoreApplication::instance())
            QMetaObject::invokeMethod(app, [then, alive] { if (*alive && then) then(); }, Qt::QueuedConnection);
    });
}

void SoulseekPlugin::dropOnWorker(const std::shared_ptr<const ShareIndex> &old)
{
    // freeing a hundred thousand entries takes a while too: the last reference goes there
    auto last = std::make_shared<std::shared_ptr<const ShareIndex>>(old);
    m_work.start([last] { last->reset(); });
}

void SoulseekPlugin::buildShares()
{
    if (m_sharesBuilding || !m_sharesDirty) return;
    m_sharesBuilding = true;
    m_sharesDirty = false;
    QByteArray salt = setting(keys::internal::InstallId).toUtf8();
    work([this, files = m_shared, salt, roots = m_sharedRoots]() -> std::function<void()> {
        auto idx = std::make_shared<ShareIndex>();
        idx->set(files, salt, roots);
        return [this, idx] {
            m_sharesBuilding = false;
            // [net-611] built from a list that still had files which have left since: not used for answers
            m_sharesReady = !(m_sharesDirty && !m_goneNow.isEmpty());
            auto old = std::exchange(m_shares, std::shared_ptr<const ShareIndex>(idx));
            dropOnWorker(old);
            old.reset();
            m_sharesMessage.clear();
            if (!m_sharesDirty) m_goneNow.clear();   // [net-611] the list in use has them no more
            // [share-gnut] the counts of files no longer shared go
            for (auto it = m_fileTraces.begin(); it != m_fileTraces.end();)
                it = m_shares->findFile(it.key()) ? std::next(it) : m_fileTraces.erase(it);
            sendShareCounts();
            m_uploads->dropRefused();
            const auto held = m_held.keys();
            for (PeerLink *l : held) if (m_held.contains(l)) releaseHeld(l);
            if (m_sharesDirty && m_login == LoggedIn) QTimer::singleShot(1000, this, [this] { if (m_login == LoggedIn) buildShares(); });
        };
    });
}

// ---------------------------------------------------------------- browse
bool SoulseekPlugin::browseAllowed(const QString &user) const
{
    if (isIgnored(user)) return false;
    const QString who = setting(keys::messages::AllowBrowse);
    if (who == QLatin1String("nobody")) return false;
    return who != QLatin1String("hotlist") || m_hotlist.contains(user);
}

void SoulseekPlugin::browse(quint32 requestId, const mx::UserRef &u)
{
    for (const Browse &b : std::as_const(m_browses)) if (b.id == requestId) return;
    m_browses << Browse{requestId, u, m_clock.elapsed()};
    withPeer(u.id, 'P', this, [this, requestId, u](PeerLink *l, const QString &why) {
        int at = -1;
        for (int i = 0; i < m_browses.size(); ++i) if (m_browses.at(i).id == requestId) at = i;
        if (at < 0) return;
        if (l) return l->send(peer::SharesRequest, QByteArray());
        m_browses.removeAt(at);
        emit browseFailed(requestId, u, MX_TR("%1 cannot be browsed: %2").arg(outsideText(u.id), programText(why)));
    });
}

void SoulseekPlugin::onSharesResponse(const QString &user, const QByteArray &d)
{
    QList<Browse> who;
    for (int i = int(m_browses.size()) - 1; i >= 0; --i) if (m_browses.at(i).user.id == user) who << m_browses.takeAt(i);
    if (who.isEmpty()) return;
    // a long list takes a moment to read: not on this thread
    work([this, who, d]() -> std::function<void()> {
        auto list = std::make_shared<QList<mx::BrowseEntry>>();
        QList<File> files;
        const bool ok = parseShares(d, &files);
        for (const File &f : std::as_const(files)) {
            mx::BrowseEntry e;
            e.path = f.path;
            e.size = f.size;
            e.durationSec = f.duration;
            e.bitrateKbps = f.bitrate;
            e.sampleRateHz = f.sampleRate;
            if (f.latin1) e.extra.insert(QStringLiteral("latin1"), true);
            *list << e;
        }
        return [this, who, list, ok] {
            for (const Browse &b : who) {
                // in one piece: the window builds its list again for every part
                if (ok) emit browseResults(b.id, b.user, *list, true);
                else emit browseFailed(b.id, b.user, MX_TR("The list of %1 cannot be read").arg(outsideText(b.user.id)));
            }
        };
    });
}

// ---------------------------------------------------------------- whois
void SoulseekPlugin::whois(const mx::UserRef &u)
{
    if (m_login != LoggedIn) {
        emit whoisResult(u, {{QStringLiteral("name"), u.name.isEmpty() ? u.id : u.name},
                             {QStringLiteral("network"), mx::netName(net())},
                             {QStringLiteral("error"), MX_TR("Not logged in to Soulseek")}});
        return;
    }
    Whois w;
    w.user = u;
    w.at = m_clock.elapsed();
    w.info.insert(QStringLiteral("name"), u.id);
    w.info.insert(QStringLiteral("network"), mx::netName(net()));
    m_whois.insert(u.id, w);
    sendServer(srv::GetUserStats, Writer().str(u.id).d);
    withPeer(u.id, 'P', this, [this, id = u.id](PeerLink *l, const QString &why) {
        if (!m_whois.contains(id)) return;
        if (l) return l->send(peer::UserInfoRequest, QByteArray());
        finishWhois(id, m_whois.value(id).stats && !why.contains(QLatin1String("offline")) ? QString() : MX_TR("The user cannot be reached: %1").arg(programText(why)));
    });
}

void SoulseekPlugin::onUserInfo(const QString &user, const QByteArray &d)
{
    UserInfo i;
    if (!m_whois.contains(user) || !parseUserInfo(d, &i)) return;
    Whois &w = m_whois[user];
    w.details = true;
    w.info.insert(QStringLiteral("slots"), int(qMin(i.uploadSlots, 100000u)));
    w.info.insert(QStringLiteral("queued"), int(qMin(i.queue, 10000000u)));
    w.info.insert(QStringLiteral("online"), true);
    if (!i.description.trimmed().isEmpty()) w.info.insert(QStringLiteral("description"), i.description.trimmed().left(2000));
    if (w.stats) finishWhois(user, QString());
}

void SoulseekPlugin::finishWhois(const QString &user, const QString &error)
{
    Whois w = m_whois.take(user);
    if (error.isEmpty()) {
        w.info.insert(QStringLiteral("online"), true);
    } else {
        w.info.insert(QStringLiteral("error"), error);
    }
    emit whoisResult(w.user, w.info);
}

// ---------------------------------------------------------------- downloads
mx::RangeSource *SoulseekPlugin::openSource(const QString &, const mx::FileHashes &, qint64 size, const mx::SearchSource &src)
{
    if (m_login != LoggedIn || src.user.id.isEmpty() || src.user.id == m_user) return nullptr;
    auto *s = new SlskSource(this, src, size);
    if (s->path().isEmpty()) {
        delete s;
        return nullptr;
    }
    m_sources << s;
    return s;
}

// ---------------------------------------------------------------- [share-gnut] counts of sharing
namespace {
qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
QString fileTag(const mx::SharedFile &f)   // the first 8 hex digits of the SHA-1: no name in the log
{
    const QByteArray h = !f.hashes.sha1.isEmpty() ? f.hashes.sha1 : f.hashes.md5;
    return h.isEmpty() ? QStringLiteral("(no hash)") : QString::fromLatin1(h.toHex().left(8));
}
}

// how = 0: files in an answer, 1: the answer went out, -1: it did not
void SoulseekPlugin::noteAnswer(const QStringList &files, int how)
{
    const qint64 now = nowMs();
    if (how == 0) ++m_answerStats.matched;
    else if (how > 0) ++m_answerStats.delivered;
    else ++m_answerStats.lost;
    for (const QString &p : files) {
        if (!m_shares->findFile(p)) continue;   // unshared meanwhile
        FileTrace &t = m_fileTraces[p];
        if (how == 0) { ++t.searchesMatched; t.lastMatch = now; }
        else if (how > 0) ++t.answersDelivered;
        else ++t.answersLost;
    }
}

void SoulseekPlugin::noteUploadStarted(const mx::SharedFile &f, qint64 from)
{
    if (m_shares->findFile(f.path)) {
        FileTrace &t = m_fileTraces[f.path];
        ++t.uploadsStarted;
        t.lastUpload = nowMs();
    }
    log(QStringLiteral("upload of file %1 started at byte %2").arg(fileTag(f), QString::number(from)));
}

void SoulseekPlugin::noteUploadBytes(const mx::SharedFile &f, qint64 n)
{
    auto it = m_fileTraces.find(f.path);
    if (it == m_fileTraces.end()) {
        if (!m_shares->findFile(f.path)) return;
        it = m_fileTraces.insert(f.path, FileTrace());
    }
    it->bytesUp += n;
    it->lastUpload = nowMs();
}

void SoulseekPlugin::noteUploadEnded(const mx::SharedFile &f, bool completed, const QString &how, qint64 sent, qint64 ms)
{
    if (completed && m_shares->findFile(f.path)) ++m_fileTraces[f.path].uploadsCompleted;
    log(QStringLiteral("upload of file %1 ended: %2, %3 bytes in %4 s")
            .arg(fileTag(f), how, QString::number(sent), QString::number((ms + 500) / 1000)));
}

// [share-gnut] [pubview] where a shared file stands on Soulseek. In our list = in the share index searches and
// browses are answered from (`where` = its virtual path, `since` = when the share counts went to the server last);
// a file another file's virtual path keeps out cannot be had. While the index is being built after a change a
// file not in the old one is not known yet. O(1), no I/O.
mx::PublishInfo SoulseekPlugin::publishInfo(const mx::SharedFile &f) const
{
    using mx::PublishInfo;
    using mx::PublishReason;
    using mx::PublishState;
    if (m_login != LoggedIn) return PublishInfo::make(mx::Net::Soulseek, PublishState::Off, PublishReason::SlskNotLoggedIn);
    const ShareIndex::Entry *e = m_shares->findFile(f.path);
    if (!e) {
        const QString taken = m_shares->takenPath(f.path);
        if (taken.isEmpty() || m_sharesBuilding || m_sharesDirty) return PublishInfo::make(mx::Net::Soulseek, PublishState::NotKnown);
        PublishInfo i = PublishInfo::make(mx::Net::Soulseek, PublishState::NotPossible, PublishReason::SlskSameVirtualPath);
        i.args << taken;
        return i;
    }
    PublishInfo i = PublishInfo::make(mx::Net::Soulseek, PublishState::InOurList);
    i.where = e->path;
    if (m_countsTrace.sentAt > 0) i.since = QDateTime::fromMSecsSinceEpoch(m_countsTrace.sentAt);
    const FileTrace t = m_fileTraces.value(f.path);
    i.evidence.requests = t.searchesMatched;   // searches of others it was in the answer to (upload requests are not counted per file)
    if (t.lastMatch > 0) i.evidence.lastRequest = QDateTime::fromMSecsSinceEpoch(t.lastMatch);
    i.evidence.uploadsStarted = t.uploadsStarted;
    i.evidence.bytesUploaded = t.bytesUp;
    if (t.lastUpload > 0) i.evidence.lastUpload = QDateTime::fromMSecsSinceEpoch(t.lastUpload);
    return i;
}

void SoulseekPlugin::logAnswerSummary()
{
    const qint64 now = m_clock.elapsed();
    const AnswerStats &n = m_answerStats, &o = m_answerStatsLogged;
    const qint64 secs = m_answerLoggedAt > 0 ? (now - m_answerLoggedAt + 500) / 1000 : (now + 500) / 1000;
    m_answerLoggedAt = qMax<qint64>(1, now);
    if (n.matched == o.matched && n.delivered == o.delivered && n.lost == o.lost && n.busy == o.busy) return;
    log(QStringLiteral("searches of others in the last %1 s: %2 matched our files, %3 answers delivered, "
                       "%4 not delivered (the user could not be reached), %5 not looked at (too many at once)")
            .arg(QString::number(secs), QString::number(n.matched - o.matched), QString::number(n.delivered - o.delivered),
                 QString::number(n.lost - o.lost), QString::number(n.busy - o.busy)));
    m_answerStatsLogged = m_answerStats;
}

} // namespace mx::slsk
