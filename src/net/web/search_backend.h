// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX web module: the backend abstraction (private to src/net/web).
// A SearchBackend answers keyword searches asynchronously with TorrentRecords. HttpIndexProvider (a
// data-driven HTTP index API / RSS / HTML scraper) is one implementation; non-HTTP backends (rats-search
// P2P network, a local DHT-crawl index) can implement the same interface and plug into WebSearchPlugin.
#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QVariantMap>

#include "mx/types.h"
#include "web_map.h"   // [maps-1]

namespace mx::web {

struct RecordFile {
    QString path;           // relative path inside the torrent / item
    qint64  size = -1;
    QString url;            // direct http(s) URL of this file, if the index offers one
};

// One result row as reported by a backend, already normalised.
struct TorrentRecord {
    QString    providerId;
    QString    name;
    QByteArray btih;        // 20 raw bytes (empty if unknown)
    qint64     size = -1;
    int        seeders = -1;
    int        leechers = -1;
    int        numFiles = -1;  // -1 unknown
    QDateTime  published;
    QString    category;     // provider's own category text / id
    MediaType  type = MediaType::Any;  // from the provider's category mapping (Any = unknown)
    bool       adult = false;          // provider category is an adult category
    QString    magnet;       // magnet given by the provider (may carry extra trackers)
    QString    torrentUrl;   // .torrent download URL
    QString    httpUrl;      // direct HTTP URL of the whole payload (single-file items)
    QString    detailsUrl;   // human-readable page
    QList<RecordFile> files;
    QVariantMap extra;       // free-form, copied into SearchSource::extra
};

struct BackendQuery {
    quint32   searchId = 0;
    QString   text;          // all keywords (text + text2), simplified
    MediaType type = MediaType::Any;
    int       maxResults = 200;
    bool      adultFilter = false;
};

enum class BackendState { Unknown = 0, Ok, Failing, BackingOff, Disabled };

// [small-604] #52 what kind of failure the last one was: the words and the Connection Test's advice follow it.
// Unreachable: no answer, name not found, connection refused or closed, a secure connection that failed (all
// "from this connection": a provider's block looks the same as a site that is down); Protected: the site's bot
// protection refused us (Cloudflare "cf-mitigated: challenge", DDoS-Guard); Refused: HTTP 403 / 451 without one;
// SlowDown: HTTP 429; Broken: the site answers, but with an error or a page we cannot read.
enum class FailKind { None = 0, Unreachable, Protected, Refused, SlowDown, Broken };

struct BackendHealth {
    BackendState state = BackendState::Unknown;
    QDateTime    lastOk;            // last successful answer (any number of results)
    QDateTime    lastAttempt;
    int          lastLatencyMs = -1;
    int          consecutiveFailures = 0;
    QDateTime    backoffUntil;      // do not query before this time
    QString      lastError;         // English (lastWhy.english())
    TypedText    lastWhy;           // [lang-1] review 3: the same, typed
    FailKind     lastKind = FailKind::None;   // [small-604]
    int          lastResultCount = -1;
};

class SearchBackend : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~SearchBackend() override = default;

    virtual QString id() const = 0;
    virtual QString displayName() const = 0;
    virtual QString description() const = 0;   // e.g. host name
    virtual QString address() const = 0;       // e.g. URL template / home page
    virtual bool isUserDefined() const { return false; }

    bool isEnabled() const { return m_enabled; }
    void setEnabled(bool on) { if (m_enabled != on) { m_enabled = on; emit healthChanged(); } }

    // Whether the backend wants to take part in this query (category support etc.).
    virtual bool accepts(const BackendQuery &q) const { Q_UNUSED(q) return true; }
    // Start an asynchronous search; → results* then exactly one finished(). Never blocks.
    virtual void search(const BackendQuery &q) = 0;
    virtual void cancel(quint32 searchId) = 0;
    virtual void cancelAll() = 0;
    // [iss-2] the search takes no more results from this backend (its share of web/maxResults is
    // used up): fetch no further page for it; the backend then reports a cut (OurLimit)
    virtual void stopPaging(quint32 searchId, int limit) { Q_UNUSED(searchId) Q_UNUSED(limit) }
    // Cheap liveness check (a small query); updates health(). Optional.
    virtual void probe() {}
    // [small-604] #52 whether probe() does something: a failing backend that can be probed is left out of
    // searches until a probe finds it answering again (no search waits for an index that does not answer)
    virtual bool canProbe() const { return false; }

    const BackendHealth &health() const { return m_health; }
    const DayFields &day() const { return m_day; }   // [maps-1] resetHealth() leaves it alone
    // True while the backend is in back-off after failures.
    bool isBackingOff() const { return m_health.backoffUntil.isValid() && QDateTime::currentDateTimeUtc() < m_health.backoffUntil; }
    // [small-604] its last request failed (in back-off or waiting for the probe that tries it again)
    bool isFailing() const { return m_health.consecutiveFailures > 0; }
    void resetHealth() { m_health = BackendHealth(); emit healthChanged(); }
    // [small-604] review: the back-off ends at the latest in `secs` (no index answers: our connection is down)
    void capBackoff(int secs) {
        const QDateTime latest = QDateTime::currentDateTimeUtc().addSecs(secs);
        if (m_health.backoffUntil.isValid() && m_health.backoffUntil > latest) m_health.backoffUntil = latest;
    }
    // [small-604] tests: the back-off ends now (the next probe may ask the index again)
    void endBackoffForTest() { m_health.backoffUntil = QDateTime::currentDateTimeUtc(); emit healthChanged(); }
    // [small-604] #52 the wait after `failures` failures in a row: 30 s doubling, at most 6 hours (an index
    // blocked by the user's provider is asked a few times a day, by a probe, never by a search)
    static qint64 backoffSecs(int failures);

signals:
    void results(quint32 searchId, const QList<mx::web::TorrentRecord> &records);
    void finished(quint32 searchId, bool ok, const QString &error);
    void asked(quint32 searchId);   // [maps-1] its first request of this search leaves now (optional)
    // [iss-2] this backend had more matches than it delivered (also emitted from cancel()); the
    // plugin fills in net and source
    void cut(quint32 searchId, const mx::SearchCut &cut);
    void healthChanged();

protected:
    // Book-keeping helpers for implementations.
    void markOk(int latencyMs, int results);
    // minBackoffSec: wait at least this long (HTTP 429 "slow down", Retry-After) [diag-1]
    void markFailed(const TypedText &error, int latencyMs = -1, int minBackoffSec = 0, FailKind kind = FailKind::Broken);

    BackendHealth m_health;
    DayFields m_day;
    bool m_enabled = true;
};

} // namespace mx::web

Q_DECLARE_METATYPE(mx::web::TorrentRecord)
