// SPDX-License-Identifier: GPL-3.0-or-later
#include "http_index_provider.h"
#include "mx/log_text.h"
#include "mx/ui_text.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QFutureWatcher>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QLoggingCategory>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <memory>

Q_DECLARE_LOGGING_CATEGORY(lcWeb)

namespace mx::web {

// ---------------------------------------------------------------- SearchBackend helpers
void SearchBackend::markOk(int latencyMs, int results)
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    m_health.state = BackendState::Ok;
    m_health.lastOk = now;
    m_health.lastAttempt = now;
    m_health.lastLatencyMs = latencyMs;
    m_health.consecutiveFailures = 0;
    m_health.backoffUntil = QDateTime();
    m_health.lastError.clear();
    m_health.lastWhy.clear();
    m_health.lastKind = FailKind::None;
    m_health.lastResultCount = results;
    m_day.note(true, now.toMSecsSinceEpoch());   // [maps-1]
    emit healthChanged();
}

qint64 SearchBackend::backoffSecs(int failures)
{
    const int f = qBound(1, failures, 11);
    return qMin<qint64>(30LL << (f - 1), 6 * 3600);   // 30 s, 1 min, 2, 4 ... 4 h 16 min, then 6 h
}

void SearchBackend::markFailed(const TypedText &error, int latencyMs, int minBackoffSec, FailKind kind)
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    m_health.lastAttempt = now;
    if (latencyMs >= 0) m_health.lastLatencyMs = latencyMs;
    m_health.lastError = error.english();
    m_health.lastWhy = error;
    m_health.lastKind = kind;
    m_health.consecutiveFailures++;
    // [small-604] #52 back-off: 30 s, 1 min, 2 min, ... at most 6 h (it was 30 min: an index the provider blocks
    // was asked 48 times a day); the plugin asks a failing index again only by a probe, never in a search
    const qint64 secs = qMax<qint64>(minBackoffSec, backoffSecs(m_health.consecutiveFailures));
    m_health.backoffUntil = now.addSecs(secs);
    m_health.state = BackendState::BackingOff;
    m_day.note(false, now.toMSecsSinceEpoch());   // [maps-1]
    emit healthChanged();
}

// ---------------------------------------------------------------- [small-604] #52 failure words
FailKind HttpIndexProvider::classifyFailure(int error, int status, const QByteArray &mitigated, const QByteArray &server,
                                            TypedText *why)
{
    TypedText w;
    FailKind k = FailKind::Broken;
    const QByteArray srv = server.trimmed().toLower();
    if (status > 0) {
        // the site answered: a bot protection's refusal (Cloudflare marks its challenge, DDoS-Guard names itself)
        const bool protection = mitigated.trimmed().toLower() == "challenge"
                                || ((status == 403 || status == 503) && srv.startsWith("ddos-guard"));
        if (status == 429) {
            k = FailKind::SlowDown;
            w = MX_TT("HTTP %1").num(status);
        } else if (protection) {
            k = FailKind::Protected;
            /*: Networks page and Connection Test, a web torrent index: the site's anti-bot service (e.g. Cloudflare)
                refused OctoMX's request. %1: the HTTP status number */
            w = MX_TT("HTTP %1, refused by the site's bot protection").num(status);
        } else if (status == 403) {
            k = FailKind::Refused;
            /*: Networks page and Connection Test, a web torrent index refused the request. %1: the HTTP status number */
            w = MX_TT("HTTP %1, refused by the site").num(status);
        } else if (status == 451) {
            k = FailKind::Refused;
            /*: Networks page and Connection Test, a web torrent index: HTTP 451 means "unavailable for legal reasons"
                (a block ordered for this country or provider). %1: the HTTP status number */
            w = MX_TT("HTTP %1, blocked for legal reasons").num(status);
        } else if (status >= 500) {
            k = FailKind::Broken;
            /*: Networks page and Connection Test, a web torrent index answered with a server error. %1: the HTTP status number */
            w = MX_TT("HTTP %1, error of the site").num(status);
        } else {
            k = FailKind::Broken;
            w = MX_TT("HTTP %1").num(status);
        }
    } else {
        k = FailKind::Unreachable;
        switch (QNetworkReply::NetworkError(error)) {
        case QNetworkReply::OperationCanceledError:
        case QNetworkReply::TimeoutError:
            /*: Networks page and Connection Test, a web torrent index: no answer came in time. "From this connection":
                the user's provider may block it, or the site is down; OctoMX cannot tell which */
            w = MX_TT("timed out, not reachable from this connection");
            break;
        case QNetworkReply::HostNotFoundError:
            /*: Networks page and Connection Test, a web torrent index: the site's name could not be looked up (DNS) */
            w = MX_TT("name not found, not reachable from this connection");
            break;
        case QNetworkReply::ConnectionRefusedError:
            w = MX_TT("connection refused, not reachable from this connection");
            break;
        case QNetworkReply::RemoteHostClosedError:
            /*: Networks page and Connection Test, a web torrent index closed the connection before answering */
            w = MX_TT("connection closed, not reachable from this connection");
            break;
        case QNetworkReply::SslHandshakeFailedError:
            /*: Networks page and Connection Test, a web torrent index: the HTTPS check failed (often another server,
                such as a provider's block page, answered in the site's place) */
            w = MX_TT("secure connection failed, not reachable from this connection");
            break;
        default:
            if (error == QNetworkReply::NoError) {
                k = FailKind::Broken;
                w = MX_TT("no answer");
            } else {
                w = MX_TT("network error, not reachable from this connection");
            }
            break;
        }
    }
    if (why) *why = w;
    return k;
}

// ---------------------------------------------------------------- HttpIndexProvider
HttpIndexProvider::HttpIndexProvider(const ProviderDef &def, HttpEnvironment *env, QObject *parent)
    : SearchBackend(parent), m_def(def), m_env(env)
{
    m_enabled = def.enabled;
    m_gate.setSingleShot(true);
    connect(&m_gate, &QTimer::timeout, this, &HttpIndexProvider::pumpQueue);
}

HttpIndexProvider::~HttpIndexProvider()
{
    cancelAll();
}

void HttpIndexProvider::setDef(const ProviderDef &def)
{
    m_def = def;
}

QString HttpIndexProvider::description() const
{
    return QUrl(m_def.url).host();
}

QString HttpIndexProvider::address() const
{
    return m_def.homepage.isEmpty() ? QStringLiteral("https://") + QUrl(m_def.url).host() + QLatin1Char('/') : m_def.homepage;
}

QString HttpIndexProvider::encodeQuery(const QString &text, const QString &spaceAs)
{
    QString enc = QString::fromLatin1(QUrl::toPercentEncoding(text));
    if (spaceAs != QLatin1String("%20")) enc.replace(QLatin1String("%20"), spaceAs);
    return enc;
}

QString HttpIndexProvider::categoryValue(const ProviderDef &def, MediaType t)
{
    auto it = def.categories.constFind(int(t));
    if (it != def.categories.constEnd()) return it.value();
    return def.categories.value(int(MediaType::Any));
}

void HttpIndexProvider::tagQueryCategory(const ProviderDef &def, const BackendQuery &q, QList<TorrentRecord> *records)
{
    if (!records || q.type == MediaType::Any || q.type == MediaType::Other) return;
    const auto it = def.categories.constFind(int(q.type));
    if (it == def.categories.constEnd() || it.value().isEmpty()) return;
    if (def.hasAnyCategory && it.value() == def.categories.value(int(MediaType::Any))) return;   // no real narrowing
    for (TorrentRecord &r : *records)
        if (r.type == MediaType::Any || r.type == MediaType::Other) r.type = q.type;
}

bool HttpIndexProvider::accepts(const BackendQuery &q) const
{
    if (q.type == MediaType::Any) return !m_def.strictCategories || m_def.hasAnyCategory || m_def.categories.isEmpty();
    if (m_def.strictCategories) return m_def.categories.contains(int(q.type));
    return true;
}

QString HttpIndexProvider::expandRequest(const QString &tmpl, const ProviderDef &def, const BackendQuery &q, int page, bool urlContext)
{
    QString s = tmpl;
    const QString jsonQ = [&] {
        const QString a = QString::fromUtf8(QJsonDocument(QJsonArray{q.text}).toJson(QJsonDocument::Compact));
        return a.mid(1, a.size() - 2);
    }();
    s.replace(QLatin1String("{query_json}"), jsonQ);
    s.replace(QLatin1String("{query_raw}"), q.text);
    s.replace(QLatin1String("{query}"), urlContext ? encodeQuery(q.text, def.spaceAs) : q.text);
    s.replace(QLatin1String("{page}"), QString::number(page));
    s.replace(QLatin1String("{offset}"), QString::number(qMax(0, page - def.firstPage) * qMax(1, def.pageSize)));
    s.replace(QLatin1String("{pageSize}"), QString::number(def.pageSize));
    s.replace(QLatin1String("{maxResults}"), QString::number(q.maxResults));
    s.replace(QLatin1String("{category}"), categoryValue(def, q.type));
    s.replace(QLatin1String("{adult_hide}"), q.adultFilter ? QStringLiteral("true") : QStringLiteral("false"));
    return s;
}

void HttpIndexProvider::search(const BackendQuery &q)
{
    auto *j = new Job;
    j->serial = m_nextSerial++;
    j->searchId = q.searchId;
    j->q = q;
    j->def = m_def;
    j->page = m_def.firstPage;
    j->started.start();
    m_jobs.insert(j->serial, j);
    const quint64 serial = j->serial;
    enqueue(serial, [this, serial] { if (Job *jb = job(serial)) startPage(jb); });
}

void HttpIndexProvider::probe()
{
    if (m_def.probeQuery.isEmpty()) return;
    for (Job *j : std::as_const(m_jobs))
        if (j->probe) return;   // one at a time
    BackendQuery q;
    q.text = m_def.probeQuery;
    q.maxResults = 5;
    auto *j = new Job;
    j->serial = m_nextSerial++;
    j->probe = true;
    j->q = q;
    j->def = m_def;
    j->def.maxPages = 1;
    j->def.details = DetailsSpec();
    j->page = m_def.firstPage;
    j->started.start();
    m_jobs.insert(j->serial, j);
    const quint64 serial = j->serial;
    enqueue(serial, [this, serial] { if (Job *jb = job(serial)) startPage(jb); });
}

void HttpIndexProvider::cancel(quint32 searchId)
{
    const auto jobs = m_jobs.values();
    for (Job *j : jobs) {
        if (j->probe || j->searchId != searchId) continue;
        m_jobs.remove(j->serial);
        // [iss-2] stopped, closed or out of time while the index had more: say so
        if (j->nextWanted) reportCut(j, j->total >= 0 || j->lastHasNext == 1 ? SearchCut::SourceTotal : SearchCut::FullPage);
        if (j->reply) j->reply->abort();
        for (const auto &r : std::as_const(j->detailReplies)) if (r) r->abort();
        delete j;
    }
}

void HttpIndexProvider::cancelAll()
{
    const auto jobs = m_jobs.values();
    m_jobs.clear();
    m_queue.clear();
    for (Job *j : jobs) {
        if (j->reply) j->reply->abort();
        for (const auto &r : std::as_const(j->detailReplies)) if (r) r->abort();
        delete j;
    }
}

void HttpIndexProvider::stopPaging(quint32 searchId, int limit)
{
    for (Job *j : std::as_const(m_jobs))
        if (!j->probe && j->searchId == searchId) j->stoppedByLimit = limit;
}

void HttpIndexProvider::reportCut(Job *j, SearchCut::Reason reason, int limit)
{
    if (j->probe || j->cutSent) return;
    j->cutSent = true;
    SearchCut c;
    c.reason = reason;
    c.total = j->total;
    c.delivered = j->delivered;
    c.limit = limit;
    qCInfo(lcWeb) << m_def.id << "search" << j->searchId << "more exist: reason" << int(reason) << "total" << j->total
                  << "delivered" << j->delivered << "pages" << j->pagesDone;
    emit cut(j->searchId, c);
}

void HttpIndexProvider::enqueue(quint64 serial, std::function<void()> fn)
{
    m_queue.emplace_back(serial, std::move(fn));
    if (!m_gate.isActive()) m_gate.start(0);
}

void HttpIndexProvider::pumpQueue()
{
    // drop entries of cancelled jobs
    while (!m_queue.empty() && !m_jobs.contains(m_queue.front().first)) m_queue.pop_front();
    if (m_queue.empty()) return;
    const qint64 since = m_lastRequest.isValid() ? m_lastRequest.elapsed() : LLONG_MAX;
    if (since < m_def.minIntervalMs) {
        m_gate.start(int(m_def.minIntervalMs - since));
        return;
    }
    auto fn = std::move(m_queue.front().second);
    m_queue.pop_front();
    m_lastRequest.start();
    fn();
    if (!m_queue.empty() && !m_gate.isActive()) m_gate.start(qMax(0, m_def.minIntervalMs));
}

void meterReply(QNetworkReply *reply, mx::RateLimiter *limiter, qint64 requestBytes)
{
    if (!reply || !limiter) return;
    // [bw-2] index queries are search: counted for the graph, never charged to the transfer limits
    limiter->accountExempt(mx::RateLimiter::Up, mx::Net::Web, requestBytes, 0);   // request line + headers (estimate)
    auto last = std::make_shared<qint64>(0);
    QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [limiter, last](qint64 got, qint64) {
        if (got > *last) { limiter->accountExempt(mx::RateLimiter::Down, mx::Net::Web, got - *last, 0); *last = got; }
    });
}

QNetworkReply *HttpIndexProvider::send(const QNetworkRequest &reqIn, const QString &method, const QByteArray &body,
                                       int maxBytes, std::function<void(QNetworkReply *, bool)> done)
{
    QNetworkRequest req = reqIn;
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setMaximumRedirectsAllowed(5);
    if (!m_env->userAgent.isEmpty()) req.setHeader(QNetworkRequest::UserAgentHeader, m_env->userAgent);
    QNetworkReply *reply = method == QLatin1String("POST") ? m_env->nam->post(req, body) : m_env->nam->get(req);
    meterReply(reply, m_env->limiter, req.url().toEncoded().size() + 300 + body.size());
    auto tooLarge = std::make_shared<bool>(false);
    connect(reply, &QNetworkReply::metaDataChanged, reply, [reply, maxBytes, tooLarge] {
        const qint64 len = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
        if (len > maxBytes) { *tooLarge = true; reply->abort(); }
    });
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply, maxBytes, tooLarge](qint64 got, qint64) {
        if (got > maxBytes && !*tooLarge) { *tooLarge = true; reply->abort(); }
    });
    if (!m_env->verifyTls)
        connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) { reply->ignoreSslErrors(); });
    connect(reply, &QNetworkReply::finished, this, [reply, tooLarge, done] {
        done(reply, *tooLarge);
        reply->deleteLater();
    });
    return reply;
}

void HttpIndexProvider::startPage(Job *j)
{
    if (j->stoppedByLimit >= 0 && j->pagesDone > 0) {   // [iss-2] the search takes no more from us
        j->nextWanted = false;
        reportCut(j, SearchCut::OurLimit, j->stoppedByLimit);
        finishJob(j, true, QString());
        return;
    }
    const QString url = expandRequest(j->def.url, j->def, j->q, j->page, true);
    QNetworkRequest req{QUrl(url, QUrl::TolerantMode)};
    if (!req.url().isValid()) { finishJob(j, false, MX_TR("invalid URL")); return; }
    req.setTransferTimeout(j->def.timeoutMs);
    for (auto it = j->def.headers.constBegin(); it != j->def.headers.constEnd(); ++it)
        req.setRawHeader(it.key().toUtf8(), it.value().toUtf8());
    QByteArray body;
    if (j->def.method == QLatin1String("POST")) {
        body = expandRequest(j->def.body, j->def, j->q, j->page, false).toUtf8();
        req.setHeader(QNetworkRequest::ContentTypeHeader,
                      j->def.contentType.isEmpty() ? QStringLiteral("application/json") : j->def.contentType);
    }
    const quint64 serial = j->serial;
    auto timer = std::make_shared<QElapsedTimer>();
    timer->start();
    qCDebug(lcWeb) << m_def.id << "GET" << userText(req.url().toString(QUrl::RemoveUserInfo));
    if (!j->probe && j->pagesDone == 0) emit asked(j->searchId);   // [maps-1]
    j->reply = send(req, j->def.method, body, j->def.maxBytes, [this, serial, timer](QNetworkReply *r, bool tooLarge) {
        pageFinished(serial, r, tooLarge, timer->elapsed());
    });
}

void HttpIndexProvider::pageFinished(quint64 serial, QNetworkReply *reply, bool tooLarge, qint64 latency)
{
    Job *j = job(serial);
    if (!j) return;
    j->reply = nullptr;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (tooLarge) {
        const TypedText err = MX_TT("response larger than %1").arg(mx::typedNoun(j->def.maxBytes, MX_TR("byte")));
        markFailed(err, int(latency), 0, FailKind::Broken);
        finishJob(j, j->anyOk, err.english());
        return;
    }
    if (reply->error() != QNetworkReply::NoError) {
        // [small-604] #52 words that say what can be known: not reachable from this connection (a provider's block
        // or a site that is down), refused by the site or its bot protection, or an error of the site
        TypedText err;
        const FailKind kind = classifyFailure(int(reply->error()), status, reply->rawHeader("cf-mitigated"),
                                              reply->rawHeader("Server"), &err);
        int minBackoff = 0;
        if (status == 429) {   // [diag-1] "too many requests": at least Retry-After, at least 5 minutes
            const int ra = reply->rawHeader("Retry-After").trimmed().toInt();
            minBackoff = qBound(300, ra, 3600);
        }
        markFailed(err, int(latency), minBackoff, kind);
        qCInfo(lcWeb) << m_def.id << "failed:" << err.logged();
        finishJob(j, j->anyOk, err.english());
        return;
    }
    const QByteArray body = reply->readAll();
    // [small-604] #52 a challenge page answered with 200 (DDoS-Guard does so) cannot be parsed: say whose it is
    j->behindProtection = reply->rawHeader("cf-mitigated").trimmed().toLower() == "challenge"
                          || reply->rawHeader("Server").trimmed().toLower().startsWith("ddos-guard");
    ProviderDef def = j->def;
    auto *watcher = new QFutureWatcher<ParseResult>(this);
    connect(watcher, &QFutureWatcher<ParseResult>::finished, this, [this, watcher, serial, latency] {
        const ParseResult res = watcher->result();
        watcher->deleteLater();
        parsed(serial, res, latency);
    });
    watcher->setFuture(QtConcurrent::run([def, body] { return parseResponse(def, body); }));
}

void HttpIndexProvider::parsed(quint64 serial, const ParseResult &res, qint64 latency)
{
    Job *j = job(serial);
    if (!j) return;
    if (!res.ok) {
        if (j->behindProtection)   // [small-604] #52
            markFailed(MX_TT("refused by the site's bot protection"), int(latency), 0, FailKind::Protected);
        else
            markFailed(res.why, int(latency), 0, FailKind::Broken);
        qCInfo(lcWeb) << m_def.id << "unparsable response:" << res.error;
        finishJob(j, j->anyOk, res.error);
        return;
    }
    j->anyOk = true;
    if (res.total >= 0) j->total = res.total;   // [iss-2]
    markOk(int(latency), res.records.size());
    if (res.skipped > 0) qCDebug(lcWeb) << m_def.id << "skipped" << res.skipped << "of" << res.rawItems << "rows";
    if (j->probe) { finishJob(j, true, QString()); return; }
    // [iss-2] the details requests (one per item) only for the first page: later pages cost the index
    // one request each, not one per row
    if (j->def.details.valid() && !res.records.isEmpty() && j->def.details.maxItems > 0 && j->pagesDone == 0) {
        runDetails(serial, res.records, res.contexts, res.rawItems, res.hasNext);
        return;
    }
    deliver(j, res.records, res.rawItems, res.hasNext);
}

void HttpIndexProvider::runDetails(quint64 serial, QList<TorrentRecord> records, QList<ItemContext> contexts, int rawItems, int hasNext)
{
    Job *j = job(serial);
    if (!j) return;
    struct State {
        QList<TorrentRecord> records;
        int pending = 0;
        int rawItems = 0;
        int hasNext = -1;
    };
    auto st = std::make_shared<State>();
    st->records = records;
    st->rawItems = rawItems;
    st->hasNext = hasNext;
    const int n = qMin(j->def.details.maxItems, records.size());
    for (int i = 0; i < n; ++i) {
        const QString url = expandTemplate(j->def.details.url, contexts.at(i));
        QNetworkRequest req{QUrl(url, QUrl::TolerantMode)};
        if (!req.url().isValid()) continue;
        req.setTransferTimeout(j->def.details.timeoutMs);
        st->pending++;
        const ItemContext ctx = contexts.at(i);
        const ProviderDef def = j->def;
        j->detailReplies << send(req, QStringLiteral("GET"), QByteArray(), j->def.maxBytes,
                                 [this, serial, st, i, ctx, def](QNetworkReply *r, bool tooLarge) {
            if (!tooLarge && r->error() == QNetworkReply::NoError) {
                const QByteArray body = r->readAll();
                TorrentRecord rec = st->records.at(i);
                if (applyDetails(def, ctx, body, &rec)) st->records[i] = rec;
            }
            if (--st->pending == 0)
                if (Job *jb = job(serial)) deliver(jb, st->records, st->rawItems, st->hasNext);
        });
    }
    if (st->pending == 0) deliver(j, st->records, st->rawItems, st->hasNext);
}

bool HttpIndexProvider::hasMoreRows(const Job *j, int rawItems, int hasNext)
{
    // [iss-2] the index's own word first (bitsearch "hasNext", Knaben / Internet Archive totals), else
    // a full last page; a page of unknown size says nothing
    if (hasNext >= 0) return hasNext == 1;
    if (j->total >= 0) return j->total > j->rawFetched;
    return j->def.pageSize > 0 && rawItems >= j->def.pageSize;
}

void HttpIndexProvider::deliver(Job *j, const QList<TorrentRecord> &records, int rawItems, int hasNext)
{
    j->detailReplies.clear();
    j->pagesDone++;
    j->delivered += records.size();
    j->rawFetched += rawItems;
    j->lastHasNext = hasNext;
    j->nextWanted = false;
    // emitting may make the plugin call stopPaging() for this search
    const quint64 serial = j->serial;
    if (!records.isEmpty()) {
        QList<TorrentRecord> tagged = records;
        tagQueryCategory(j->def, j->q, &tagged);   // [ui-f]
        emit results(j->searchId, tagged);
        j = job(serial);
        if (!j) return;
    }
    // a page of unknown size: the next one is asked for while pages have rows (as before)
    const bool more = hasMoreRows(j, rawItems, hasNext);
    const bool tryNext = more || (hasNext < 0 && j->total < 0 && j->def.pageSize <= 0 && rawItems > 0);
    const bool limitReached = j->delivered >= j->q.maxResults;
    if (tryNext && j->pagesDone < j->def.maxPages && !limitReached && j->stoppedByLimit < 0) {
        j->page++;
        j->nextWanted = true;
        enqueue(serial, [this, serial] { if (Job *jb = job(serial)) startPage(jb); });
        return;
    }
    if (more) {   // [iss-2] the index has more than we take
        if (j->stoppedByLimit >= 0) reportCut(j, SearchCut::OurLimit, j->stoppedByLimit);
        else if (limitReached) reportCut(j, SearchCut::OurLimit, j->q.maxResults);
        else reportCut(j, j->total >= 0 || hasNext == 1 ? SearchCut::SourceTotal : SearchCut::FullPage);
    }
    finishJob(j, true, QString());
}

void HttpIndexProvider::finishJob(Job *j, bool ok, const QString &error)
{
    // [iss-2] a later page failed (HTTP error, 429, time-out of the page): the rows it would have had are missing
    if (j->nextWanted) reportCut(j, j->total >= 0 || j->lastHasNext == 1 ? SearchCut::SourceTotal : SearchCut::FullPage);
    m_jobs.remove(j->serial);
    const bool probe = j->probe;
    const quint32 id = j->searchId;
    delete j;
    if (!probe) emit finished(id, ok, error);
}

} // namespace mx::web
