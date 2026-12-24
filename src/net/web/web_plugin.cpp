// SPDX-License-Identifier: GPL-3.0-or-later
#include "web_plugin.h"

#include <QtCore/QDir>
#include <QtCore/QRegularExpression>

#include <algorithm>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QLoggingCategory>
#include <QtCore/QSaveFile>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QNetworkReply>

#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"
#include "transforms.h"
#include "web_search_plugin.h"

Q_LOGGING_CATEGORY(lcWeb, "mx.web")

static void initWebResources()
{
    Q_INIT_RESOURCE(web);
}

namespace mx {

NetworkPlugin *createWebSearchPlugin(QObject *parent)
{
    return new web::WebSearchPlugin(parent);
}

namespace web {

static constexpr int kRecentOkSecs = 30 * 60;

QString defaultUserAgent()
{
    // Several index sites refuse unknown agents; identify as a current desktop browser.
    return QStringLiteral("Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:128.0) Gecko/20100101 Firefox/128.0");
}

WebSearchPlugin::WebSearchPlugin(QObject *parent) : NetworkPlugin(parent)
{
    initWebResources();
    qRegisterMetaType<mx::web::TorrentRecord>();
    m_nam = new QNetworkAccessManager(this);
    m_nam->setAutoDeleteReplies(false);
    m_env.nam = m_nam;
    m_env.userAgent = defaultUserAgent();
    m_probeTimer.setInterval(10 * 60 * 1000);
    connect(&m_probeTimer, &QTimer::timeout, this, &WebSearchPlugin::probeStale);
    m_retryTimer.setSingleShot(true);
    connect(&m_retryTimer, &QTimer::timeout, this, &WebSearchPlugin::probeRecovered);
    m_statusTimer.setSingleShot(true);
    m_statusTimer.setInterval(200);
    connect(&m_statusTimer, &QTimer::timeout, this, [this] {
        const NetworkStatus st = status();
        emit statusChanged(st);
        emit serversChanged();
    });
}

WebSearchPlugin::~WebSearchPlugin()
{
    for (ActiveSearch *s : std::as_const(m_searches)) delete s;
    m_searches.clear();
    for (SearchBackend *b : std::as_const(m_backends)) b->cancelAll();
}

void WebSearchPlugin::init(const PluginContext &ctx)
{
    m_ctx = ctx;
    m_env.limiter = ctx.limiter;   // [glue-3]
    if (!m_ctx.dataDir.isEmpty()) QDir().mkpath(m_ctx.dataDir);
    if (m_ctx.settings) {
        connect(m_ctx.settings, &Settings::changed, this, [this](const QString &key, const QVariant &) {
            if (key.startsWith(QLatin1String("connection/proxy")) || key == wkeys::UserAgent
                || key == QLatin1String("connection/bindInterface") || key == QLatin1String("connection/ipv6")
                || key == QLatin1String(keys::http::VerifyTls))
                applyNetworkSettings();
        });
    }
    applyNetworkSettings();
    reloadProviders();
}

void WebSearchPlugin::applyNetworkSettings()
{
    Settings *s = m_ctx.settings;
    if (!s) return;
    const QString ua = s->s(wkeys::UserAgent).trimmed();
    m_env.userAgent = ua.isEmpty() ? defaultUserAgent() : ua;
    const QVariant vt = s->value(keys::http::VerifyTls);
    m_env.verifyTls = vt.isValid() ? vt.toBool() : true;

    // [net-2] the proxy, or the chosen adapter (mx/net_policy.h); never direct when either is set
    mx::netpolicy::applyTo(m_nam, s);
}

QString WebSearchPlugin::providersDir() const
{
    return m_ctx.dataDir.isEmpty() ? QString() : m_ctx.dataDir + QStringLiteral("/providers.d");
}

void WebSearchPlugin::reloadProviders()
{
    QStringList files;
    if (!m_ctx.dataDir.isEmpty()) {
        files << m_ctx.dataDir + QStringLiteral("/providers.json");
        const QDir d(providersDir());
        for (const QString &f : d.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) files << d.filePath(f);
    }
    const ProviderSet set = loadProviders(files, m_builtinOverride);
    for (const QString &m : set.messages)
        qCWarning(lcWeb).noquote() << userPathsIn(m);   // [iss-10] the program's sentence, the folders marked; [iss-6] once: logMessage would put it in the log a second time (NetworkManager)
    QList<SearchBackend *> keep;
    QSet<QString> ids;
    for (const ProviderDef &def : set.providers) {
        ids.insert(def.id);
        HttpIndexProvider *p = nullptr;
        for (SearchBackend *b : std::as_const(m_backends))
            if (b->id() == def.id) p = qobject_cast<HttpIndexProvider *>(b);
        if (p) {
            p->setDef(def);
        } else {
            p = new HttpIndexProvider(def, &m_env, this);
            wireBackend(p);
        }
        p->setEnabled(persistedEnabled(def.id, def.enabled));
        keep << p;
    }
    for (SearchBackend *b : std::as_const(m_backends)) {
        if (keep.contains(b)) continue;
        if (!qobject_cast<HttpIndexProvider *>(b)) { keep << b; continue; }   // non-HTTP backends stay
        b->cancelAll();
        for (ActiveSearch *s : std::as_const(m_searches)) s->pending.remove(b);
        noteGone(b);   // [maps-1]
        b->deleteLater();
    }
    m_backends = keep;
    // [maps-1] a file of providers.d with one definition: removeServer() deletes it. Any other index is only switched off
    m_removable.clear();
    for (qsizetype i = 1; i < files.size(); ++i) {   // the first is <dataDir>/providers.json, which nobody deletes
        QFile f(files.at(i));
        if (f.size() > 1024 * 1024 || !f.open(QIODevice::ReadOnly)) continue;
        const QList<QJsonObject> objs = providerObjects(f.readAll(), nullptr);
        if (objs.size() == 1) m_removable.insert(objs.first().value(QLatin1String("id")).toString());
    }
    // [audit-611] the on/off of a provider that no definition names any more goes (only when every file was read
    // without a fault: a file that could not be read may name it again)
    if (m_ctx.settings && set.messages.isEmpty()) {
        QVariantMap m = m_ctx.settings->value(wkeys::ProviderEnabled).toMap();
        bool changed = false;
        for (auto it = m.begin(); it != m.end();) {
            if (!ids.contains(it.key()) && !backend(it.key())) {
                it = m.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        if (changed) m_ctx.settings->setValue(wkeys::ProviderEnabled, m);
    }
    qCInfo(lcWeb) << "providers:" << m_backends.size();
    m_statusTimer.start();
}

void WebSearchPlugin::wireBackend(SearchBackend *b)
{
    connect(b, &SearchBackend::results, this, [this, b](quint32 id, const QList<TorrentRecord> &recs) { onResults(b, id, recs); });
    connect(b, &SearchBackend::finished, this, [this, b](quint32 id, bool ok, const QString &err) { onFinished(b, id, ok, err); });
    connect(b, &SearchBackend::healthChanged, this, [this, b] {
        m_statusTimer.start();
        updateOffline(b);   // [small-604] review: before the retry is planned (it may shorten the back-offs)
        scheduleRetry();    // [small-604]
    });
    // [iss-2] "this index had more": the search page names it in the tool tip of its status line
    connect(b, &SearchBackend::cut, this, [this, b](quint32 id, const SearchCut &cut) {
        SearchCut c = cut;
        c.net = Net::Web;
        if (c.source.isEmpty()) c.source = b->displayName();
        noteMore(b, id);   // [maps-1]
        emit searchCut(id, c);
    });
    connect(b, &SearchBackend::asked, this, [this, b](quint32 id) { noteAsked(b, id); });   // [maps-1]
}

void WebSearchPlugin::addBackend(SearchBackend *b)
{
    b->setParent(this);
    b->setEnabled(persistedEnabled(b->id(), b->isEnabled()));
    wireBackend(b);
    m_backends << b;
    m_statusTimer.start();
}

SearchBackend *WebSearchPlugin::backend(const QString &id) const
{
    for (SearchBackend *b : m_backends)
        if (b->id() == id) return b;
    return nullptr;
}

bool WebSearchPlugin::persistedEnabled(const QString &id, bool def) const
{
    if (!m_ctx.settings) return def;
    const QVariantMap m = m_ctx.settings->value(wkeys::ProviderEnabled).toMap();
    auto it = m.constFind(id);
    return it == m.constEnd() ? def : it.value().toBool();
}

void WebSearchPlugin::persistEnabled(const QString &id, bool on)
{
    if (!m_ctx.settings) return;
    QVariantMap m = m_ctx.settings->value(wkeys::ProviderEnabled).toMap();
    m.insert(id, on);
    m_ctx.settings->setValue(wkeys::ProviderEnabled, m);
}

QStringList WebSearchPlugin::trackers() const
{
    if (!m_ctx.settings) return {};
    const QStringList own = m_ctx.settings->sl(wkeys::Trackers);
    if (!own.isEmpty()) return own;
    return m_ctx.settings->sl(keys::bt::ExtraTrackers);
}

FilterOptions WebSearchPlugin::filterFor(SearchBackend *b) const
{
    FilterOptions o;
    if (auto *h = qobject_cast<HttpIndexProvider *>(b)) o.matchName = h->def().matchName;
    o.adultFilter = m_ctx.settings && m_ctx.settings->b(keys::search::AdultFilter);
    if (o.adultFilter) {
        o.adultKeywords = m_ctx.settings->sl(wkeys::AdultKeywords);
        if (o.adultKeywords.isEmpty()) o.adultKeywords = defaultAdultKeywords();
    }
    return o;
}

void WebSearchPlugin::start()
{
    m_running = true;
    m_probeTimer.start();
    const bool probe = !m_ctx.settings || !m_ctx.settings->value(wkeys::ProbeOnStart).isValid()
                       || m_ctx.settings->b(wkeys::ProbeOnStart);
    if (probe) {
        m_probing = true;
        // a little later, so an immediate search is not slowed down by the health checks
        QTimer::singleShot(3000, this, [this] {
            if (m_running) probeStale();
        });
    }
    // [small-604] review: the indexes failing now (a restart for a new adapter or connection setting) are asked once,
    // a second later; nothing to do on a first start
    QStringList failing;
    for (SearchBackend *b : std::as_const(m_backends))
        if (b->isEnabled() && b->isFailing() && b->canProbe()) failing << b->id();
    if (!failing.isEmpty()) QTimer::singleShot(1000, this, [this, failing] { probeFailingNow(failing); });
    m_statusTimer.start();
}

void WebSearchPlugin::probeStale()
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    for (SearchBackend *b : std::as_const(m_backends)) {
        if (!b->isEnabled() || b->isBackingOff()) continue;
        const BackendHealth &h = b->health();
        if (h.lastAttempt.isValid() && h.lastAttempt.secsTo(now) < kRecentOkSecs / 2) continue;
        b->probe();
    }
    m_statusTimer.start();
}

// [small-604] #52 An index whose last request failed is left out of searches: a search never waits for one that
// does not answer (12 s before) and a blocked index is not asked at every search. When its back-off ends (30 s,
// doubling, at most 6 h), one probe asks it again; a probe that gets an answer brings it back into searches.
// A backend that cannot be probed (no probe query) is asked by searches again when its back-off ends, as before.
bool WebSearchPlugin::searchable(const SearchBackend *b) const
{
    if (!b->isEnabled()) return false;
    if (m_offline) return true;   // [small-604] review: no index answers: a search asks them all the same
    if (b->isBackingOff()) return false;
    return !(b->isFailing() && b->canProbe());
}

// [small-604] review: when every enabled index fails as not reachable, it is our connection (offline, asleep, a VPN
// or router down), not the indexes. Then no back-off grows past kOfflineBackoffSecs and a search asks them all; the
// first answer of any kind (an HTTP error is an answer too) brings every other index's probe forward, once. An index
// that fails while another answers keeps its long back-off.
static constexpr int kOfflineBackoffSecs = 120;

bool WebSearchPlugin::noIndexAnswers() const
{
    int enabled = 0;
    for (const SearchBackend *b : std::as_const(m_backends)) {
        if (!b->isEnabled()) continue;
        ++enabled;
        if (!b->isFailing() || b->health().lastKind != FailKind::Unreachable) return false;
    }
    return enabled > 0;
}

void WebSearchPlugin::updateOffline(SearchBackend *changed)
{
    if (noIndexAnswers()) {
        if (!m_offline) qCInfo(lcWeb) << "no index answers: the connection, not the indexes; asked again within" << kOfflineBackoffSecs << "s";
        m_offline = true;
        for (SearchBackend *b : std::as_const(m_backends)) b->capBackoff(kOfflineBackoffSecs);
        return;
    }
    if (!m_offline) return;
    // only an answer ends it: not an index switched off or on (its health reset), not one more "not reachable"
    const BackendHealth &h = changed->health();
    if (!changed->isEnabled() || !h.lastAttempt.isValid()) return;
    if (changed->isFailing() && h.lastKind == FailKind::Unreachable) return;
    m_offline = false;
    if (!m_running) return;
    qCInfo(lcWeb) << changed->id() << "answers again: the other indexes are asked now";
    for (SearchBackend *b : std::as_const(m_backends))
        if (b != changed && b->isEnabled() && b->isFailing() && b->canProbe()) b->probe();
}

// [small-604] review: the plugin starts again (also when the core restarts it for a new adapter or connection setting):
// every failing index is asked once, whatever its back-off
void WebSearchPlugin::probeFailingNow(const QStringList &ids)
{
    if (!m_running) return;
    for (SearchBackend *b : std::as_const(m_backends))
        if (ids.contains(b->id()) && b->isEnabled() && b->isFailing() && b->canProbe()) b->probe();
}

void WebSearchPlugin::scheduleRetry()
{
    if (!m_running) return;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    qint64 next = -1;
    for (SearchBackend *b : std::as_const(m_backends)) {
        if (!b->isEnabled() || !b->isFailing() || !b->canProbe()) continue;
        const QDateTime until = b->health().backoffUntil;
        const qint64 ms = until.isValid() ? qMax<qint64>(0, now.msecsTo(until)) : 0;
        if (next < 0 || ms < next) next = ms;
    }
    if (next < 0) { m_retryTimer.stop(); return; }
    const int ms = int(qMin<qint64>(next + 100, 24LL * 3600 * 1000));
    if (m_retryTimer.isActive() && m_retryTimer.remainingTime() <= ms) return;
    m_retryTimer.start(ms);
}

void WebSearchPlugin::probeRecovered()
{
    if (!m_running) return;
    for (SearchBackend *b : std::as_const(m_backends)) {
        if (!b->isEnabled() || !b->isFailing() || !b->canProbe() || b->isBackingOff()) continue;
        qCInfo(lcWeb) << b->id() << "asked again after" << b->health().consecutiveFailures << "failures";
        b->probe();
    }
}

void WebSearchPlugin::stop()
{
    m_running = false;
    m_probing = false;
    m_probeTimer.stop();
    m_retryTimer.stop();
    const QList<quint32> ids = m_searches.keys();
    for (quint32 id : ids) finishSearch(id);
    for (SearchBackend *b : std::as_const(m_backends)) b->cancelAll();
    m_statusTimer.start();
}

// [small-604] #52 the short result of a failing index in the Connection Test
static TypedText failureResult(FailKind k)
{
    switch (k) {
    case FailKind::Unreachable:
        return MX_TT("Not reachable");
    case FailKind::Protected:
    case FailKind::Refused:
        return MX_TT("Refused");
    default:
        return MX_TT("Fails");
    }
}

// [small-604] #52 what a failing index means for the user, by the kind of its last failure
static TypedText failureAdvice(const BackendHealth &h)
{
    if (h.lastKind == FailKind::SlowDown || h.lastError.contains(QLatin1String("429")))
        return MX_TT("This torrent index asks for fewer requests: OctoMX waits a few minutes before asking it again. The other indexes still work.");
    switch (h.lastKind) {
    case FailKind::Unreachable:
        /*: Connection Test, a web torrent index that gives no answer to this computer */
        return MX_TT("This torrent index cannot be reached from your connection. Most often the internet provider blocks it; "
                     "it may also be down. OctoMX leaves it out of searches and tries it again by itself, less often each time "
                     "(at most every 6 hours). The other indexes still work.");
    case FailKind::Protected:
        /*: Connection Test, a web torrent index whose anti-bot service (e.g. Cloudflare) refuses OctoMX */
        return MX_TT("The site's bot protection refuses OctoMX from your connection. OctoMX does not try to get around it: "
                     "it leaves the index out of searches and tries it again by itself, less often each time. The other indexes still work.");
    case FailKind::Refused:
        return MX_TT("This torrent index refuses requests from your connection. OctoMX leaves it out of searches and tries it "
                     "again by itself, less often each time. The other indexes still work.");
    case FailKind::Broken:
    default:
        /*: Connection Test, a web torrent index that answers, but with an error or a page OctoMX cannot read */
        return MX_TT("This torrent index answers with an error or with a page OctoMX cannot read: the site has a problem or has "
                     "changed. OctoMX leaves it out of searches and tries it again by itself. The other indexes still work.");
    }
}

// [diag-1] Connection Test: which index hosts we depend on and how the last requests went
PluginDiagnostics WebSearchPlugin::diagnostics() const
{
    PluginDiagnostics d;
    d.valid = true;
    for (SearchBackend *b : m_backends) {
        if (!b->isEnabled()) continue;
        const QString host = QUrl(b->address().section(QLatin1Char(' '), 0, 0)).host();
        if (!host.isEmpty() && !host.contains(QLatin1Char('{')) && !d.hosts.contains(host)) d.hosts << host;
        const BackendHealth &h = b->health();
        if (!h.lastAttempt.isValid()) continue;
        const bool ok = h.lastOk.isValid() && h.consecutiveFailures == 0;
        // [lang-1] review 3: typed; the index's own error (h.lastWhy) keeps its pieces
        const TypedText why = h.lastError.size() <= 80 ? h.lastWhy : TypedText::outside(h.lastError.left(80));
        d.items << DiagItem{QStringLiteral("web.index.") + b->id(), MX_TT("Index %1").user(b->displayName()),
                            ok ? DiagLevel::Ok : h.consecutiveFailures >= 3 ? DiagLevel::Limited : DiagLevel::Unknown,
                            ok ? MX_TT("Answers (%1 ms)").num(h.lastLatencyMs) : failureResult(h.lastKind),
                            ok ? (h.lastResultCount >= 0 ? MX_TT("%1 last time").arg(typedNoun(h.lastResultCount, MX_TR("result"))) : TypedText())
                            : h.lastError.contains(QLatin1String("429"))
                                ? MX_TT("%1 in a row: %2").arg(typedNoun(h.consecutiveFailures, MX_TR("failure"))).arg(MX_TT("asks us to slow down (HTTP 429)"))
                                : MX_TT("%1 in a row: %2").arg(typedNoun(h.consecutiveFailures, MX_TR("failure"))).arg(why),
                            ok ? TypedText() : failureAdvice(h)};
    }
    {   // [enc-1] which indexes are asked over HTTPS
        int https = 0, all = 0;
        for (SearchBackend *b : m_backends) {
            if (!b->isEnabled()) continue;
            ++all;
            if (b->address().startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) ++https;
        }
        if (all > 0)
            d.items << DiagItem{QStringLiteral("web.encryption"), MX_TT("Encryption"), https == all ? DiagLevel::Ok : DiagLevel::Unknown,
                                MX_TT("HTTPS for %1 of %2").num(https).arg(typedNoun(all, MX_TR("index"), MX_TR("indexes"))),
                                m_env.verifyTls ? MX_TT("certificates are checked") : MX_TT("certificate checks are off (http/verifyTls)"), ShownText()};
    }
    return d;
}

NetworkStatus WebSearchPlugin::status() const
{
    NetworkStatus st;
    st.net = Net::Web;
    int enabled = 0, ok = 0, tried = 0;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    for (SearchBackend *b : m_backends) {
        if (!b->isEnabled()) continue;
        ++enabled;
        const BackendHealth &h = b->health();
        if (h.lastAttempt.isValid()) ++tried;
        if (h.state == BackendState::Ok && h.lastOk.isValid() && h.lastOk.secsTo(now) < kRecentOkSecs) ++ok;
    }
    st.peers = ok;
    if (!m_running) {
        st.state = ConnState::Disconnected;
        st.statusText = MX_TT("Offline (%1)").arg(typedNoun(enabled, MX_TR("index"), MX_TR("indexes")));
    } else if (enabled == 0) {
        st.state = ConnState::Error;
        st.statusText = MX_TT("No search indexes enabled");
    } else if (ok > 0) {
        st.state = ConnState::Connected;
        st.statusText = MX_TN("%1 of %n index responding", "%1 of %n indexes responding", enabled).num(ok);
    } else if (tried < enabled) {
        st.state = ConnState::Connecting;
        st.statusText = MX_TT("Checking %1...").arg(typedNoun(enabled, MX_TR("index"), MX_TR("indexes")));
    } else {
        st.state = ConnState::Error;
        st.statusText = MX_TN("0 of %n index responding", "0 of %n indexes responding", enabled);
    }
    return st;
}

QList<ServerEntry> WebSearchPlugin::servers() const
{
    QList<ServerEntry> out;
    for (SearchBackend *b : m_backends) {
        ServerEntry e;
        e.net = Net::Web;
        e.id = b->id();
        e.name = b->displayName();
        e.address = b->address();
        TypedText desc = TypedText::outside(b->description());   // the index's host name
        e.isStatic = b->isUserDefined() && m_removable.contains(b->id());   // [maps-1] Remove is offered where it removes
        const BackendHealth &h = b->health();
        e.pingMs = h.lastLatencyMs;
        // [core-5] the last answer's result count is no "files" figure of the index: description only
        if (h.lastResultCount >= 0) desc = MX_TT("%1, %2 last search").arg(desc).arg(typedNoun(h.lastResultCount, MX_TR("result")));   // [lang-1] review 3: one text
        if (!b->isEnabled()) e.state = ConnState::Disconnected;
        else if (!m_running) e.state = ConnState::Disconnected;
        else if (h.state == BackendState::Ok) e.state = ConnState::Connected;
        else if (h.state == BackendState::BackingOff || h.state == BackendState::Failing) e.state = ConnState::Error;
        else e.state = ConnState::Connecting;
        if (e.state == ConnState::Error && !h.lastError.isEmpty()) desc = MX_TT("%1 (%2)").arg(desc).arg(h.lastWhy);
        e.description = desc;
        out << e;
    }
    return out;
}

void WebSearchPlugin::connectServer(const QString &id)
{
    SearchBackend *b = backend(id);
    if (!b) return;
    // [maps-1] on already ("Try Now", a double click): it is asked once, and what is known of it stays until it answers
    const bool askOnly = b->isEnabled() && b->canProbe();
    b->setEnabled(true);
    if (!askOnly) b->resetHealth();
    persistEnabled(id, true);
    if (m_running) b->probe();
    m_statusTimer.start();
}

void WebSearchPlugin::disconnectServer(const QString &id)
{
    SearchBackend *b = backend(id);
    if (!b) return;
    b->setEnabled(false);
    b->cancelAll();
    noteGone(b);   // [maps-1]
    for (auto it = m_searches.begin(); it != m_searches.end(); ++it) {
        if (it.value()->pending.remove(b) && it.value()->pending.isEmpty()) {
            const quint32 sid = it.key();
            QTimer::singleShot(0, this, [this, sid] { if (m_searches.contains(sid) && m_searches.value(sid)->pending.isEmpty()) finishSearch(sid); });
        }
    }
    persistEnabled(id, false);
    m_statusTimer.start();
}

bool WebSearchPlugin::installProviderFile(const QByteArray &json, const QString &suggestedName, QString *error)
{
    QString err;
    const QList<QJsonObject> objs = providerObjects(json, &err);
    if (objs.isEmpty()) { if (error) *error = err; return false; }
    // validate: each object must parse on its own or as an override of a known provider
    QStringList ids;
    for (const QJsonObject &o : objs) {
        const QString id = o.value(QLatin1String("id")).toString().trimmed();
        if (id.isEmpty()) { if (error) *error = MX_TR("provider without id"); return false; }
        ProviderDef d;
        QString perr;
        if (!backend(id) && !parseProviderDef(o, &d, &perr)) { if (error) *error = perr; return false; }
        ids << id;
    }
    if (providersDir().isEmpty()) { if (error) *error = MX_TR("no data directory"); return false; }
    QDir().mkpath(providersDir());
    QString base = ids.size() == 1 ? ids.first() : QFileInfo(suggestedName).completeBaseName();
    base.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    if (base.isEmpty()) base = QStringLiteral("providers");
    QSaveFile f(providersDir() + QLatin1Char('/') + base + QStringLiteral(".json"));
    QJsonArray arr;
    for (const QJsonObject &o : objs) arr.append(o);
    if (!f.open(QIODevice::WriteOnly)) { if (error) *error = f.errorString(); return false; }
    f.write(QJsonDocument(QJsonObject{{QStringLiteral("providers"), arr}}).toJson(QJsonDocument::Indented));
    if (!f.commit()) { if (error) *error = f.errorString(); return false; }
    // a newly added provider starts enabled unless its definition says otherwise
    if (m_ctx.settings) {
        QVariantMap m = m_ctx.settings->value(wkeys::ProviderEnabled).toMap();
        bool changed = false;
        for (const QString &id : ids) changed |= m.remove(id) > 0;
        if (changed) m_ctx.settings->setValue(wkeys::ProviderEnabled, m);
    }
    reloadProviders();
    if (m_running)
        for (const QString &id : ids)
            if (SearchBackend *b = backend(id); b && b->isEnabled()) b->probe();
    return true;
}

void WebSearchPlugin::addServer(const QString &addressIn, const QString &name)
{
    const QString address = addressIn.trimmed();
    auto report = [this](bool ok, const QString &what) {
        emit logMessage(ok ? QStringLiteral("Web search: installed provider definition %1").arg(userText(what))
                           : QStringLiteral("Web search: cannot add provider: %1").arg(userText(what)));
    };
    if (address.startsWith(QLatin1String("http://")) || address.startsWith(QLatin1String("https://"))) {
        QNetworkRequest req{QUrl(address)};
        req.setTransferTimeout(15000);
        req.setHeader(QNetworkRequest::UserAgentHeader, m_env.userAgent);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        QNetworkReply *r = m_nam->get(req);
        meterReply(r, m_env.limiter, address.size() + 300);   // [glue-3]
        connect(r, &QNetworkReply::downloadProgress, r, [r](qint64 got, qint64) { if (got > 1024 * 1024) r->abort(); });
        connect(r, &QNetworkReply::finished, this, [this, r, address, name, report] {
            r->deleteLater();
            if (r->error() != QNetworkReply::NoError) { report(false, address + QStringLiteral(": ") + r->errorString()); return; }
            QString err;
            const QString fileName = name.isEmpty() ? QUrl(address).fileName() : name;
            if (installProviderFile(r->readAll(), fileName, &err)) report(true, address);
            else report(false, err);
        });
        return;
    }
    QString path = address;
    if (path.startsWith(QLatin1String("file:"))) path = QUrl(path).toLocalFile();
    QFile f(path);
    if (!f.exists() || f.size() > 1024 * 1024 || !f.open(QIODevice::ReadOnly)) {
        report(false, MX_TR("%1: not a readable JSON file").arg(outsideText(path)));
        return;
    }
    QString err;
    if (installProviderFile(f.readAll(), name.isEmpty() ? QFileInfo(path).fileName() : name, &err)) report(true, path);
    else report(false, err);
}

void WebSearchPlugin::removeServer(const QString &id)
{
    SearchBackend *b = backend(id);
    if (!b) return;
    // user-installed definition files that define only this provider are deleted; anything else is
    // disabled (built-in providers cannot be removed, only switched off)
    bool removed = false;
    const QDir d(providersDir());
    if (b->isUserDefined() && !providersDir().isEmpty()) {
        for (const QString &fn : d.entryList({QStringLiteral("*.json")}, QDir::Files)) {
            QFile f(d.filePath(fn));
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QList<QJsonObject> objs = providerObjects(f.readAll(), nullptr);
            f.close();
            if (objs.size() == 1 && objs.first().value(QLatin1String("id")).toString() == id) removed |= f.remove();
        }
    }
    if (removed) reloadProviders();
    if (backend(id)) disconnectServer(id);
    m_statusTimer.start();
}

// ---------------------------------------------------------------- search
void WebSearchPlugin::search(const SearchQuery &q)
{
    const quint32 id = q.id;
    auto doneLater = [this, id] { QTimer::singleShot(0, this, [this, id] { emit searchDone(id); }); };
    if (!q.networks.isEmpty() && !q.networks.contains(Net::Web) && !q.networks.contains(Net::BitTorrent)) { doneLater(); return; }
    BackendQuery bq;
    bq.searchId = id;
    bq.text = (q.text + QLatin1Char(' ') + q.text2).simplified();
    bq.type = q.type;
    int maxResults = q.maxResults > 0 ? q.maxResults : 2000;
    if (m_ctx.settings) {
        const int webMax = m_ctx.settings->i(keys::web::MaxResults);
        if (webMax > 0) maxResults = qMin(maxResults, webMax);
    }
    bq.maxResults = maxResults;
    bq.adultFilter = m_ctx.settings && m_ctx.settings->b(keys::search::AdultFilter);
    if (!m_running || bq.text.isEmpty() || m_searches.contains(id)) { doneLater(); return; }

    auto *s = new ActiveSearch;
    s->q = q;
    s->bq = bq;
    s->merger = std::make_unique<HitMerger>(maxResults);
    s->started.start();
    for (SearchBackend *b : std::as_const(m_backends)) {
        if (!searchable(b) || !b->accepts(bq)) continue;   // [small-604] #52 not one that is failing
        s->pending.insert(b);
    }
    noteSearch(s);   // [maps-1] also when no index is asked: the map says why
    if (s->pending.isEmpty()) {
        delete s;
        emit logMessage(QStringLiteral("Web search: no index available (all disabled or not answering)"));
        doneLater();
        return;
    }
    m_searches.insert(id, s);
    int timeout = 25;
    if (m_ctx.settings) {
        const QVariant t = m_ctx.settings->value(wkeys::TimeoutSec);
        if (t.isValid() && t.toInt() > 0) timeout = t.toInt();
        const int global = m_ctx.settings->i(keys::search::TimeoutSec);
        if (global > 0) timeout = qMin(timeout, global);
    }
    s->deadline.setSingleShot(true);
    s->deadline.setInterval(qBound(3, timeout, 300) * 1000);
    connect(&s->deadline, &QTimer::timeout, this, [this, id] {
        if (ActiveSearch *as = m_searches.value(id)) {
            for (SearchBackend *b : std::as_const(as->pending)) {
                qCInfo(lcWeb) << "search" << id << b->id() << "did not finish in time";
                b->cancel(id);
            }
        }
        finishSearch(id);
    });
    s->deadline.start();
    qCInfo(lcWeb) << "search" << id << userText(bq.text) << "on" << s->pending.size() << "indexes";
    const QSet<SearchBackend *> targets = s->pending;
    s->backendCount = targets.size();
    for (SearchBackend *b : targets) b->search(bq);
}

void WebSearchPlugin::onResults(SearchBackend *b, quint32 searchId, const QList<TorrentRecord> &records)
{
    ActiveSearch *s = m_searches.value(searchId);
    if (!s) return;
    noteRows(b, searchId);   // [maps-1]
    const FilterOptions opt = filterFor(b);
    const QStringList tr = trackers();
    QList<int> changed;
    int accepted = 0;
    // best rows first, and a fair share of the result limit for every index: a backend may exceed its
    // quota only as far as the quotas still reserved for the indexes that have not answered allow
    QList<TorrentRecord> sorted = records;
    std::stable_sort(sorted.begin(), sorted.end(), [](const TorrentRecord &x, const TorrentRecord &y) { return x.seeders > y.seeders; });
    const int quota = qMax(10, s->merger->maxHits() / qMax(1, s->backendCount));
    int dropped = 0;   // [iss-2] matching rows our limit did not take
    for (const TorrentRecord &r : std::as_const(sorted)) {
        if (!recordMatches(r, s->q, opt)) continue;
        const bool isNew = !s->merger->contains(HitMerger::keyFor(r));
        int &mine = s->newHits[b];
        if (isNew && mine >= quota) {
            int reserved = 0;
            for (SearchBackend *o : std::as_const(s->pending))
                if (o != b) reserved += qMax(0, quota - s->newHits.value(o));
            if (s->merger->size() + reserved >= s->merger->maxHits()) { ++dropped; continue; }
        }
        const int idx = s->merger->add(r, searchId, b->displayName(), tr);
        if (idx < 0) {
            if (isNew && s->merger->isFull()) ++dropped;
            continue;
        }
        if (isNew) ++mine;
        ++accepted;
        if (!changed.contains(idx)) changed << idx;
    }
    s->perBackend[b->id()] += accepted;
    if (dropped > 0) {
        // [iss-2] web/maxResults (or this index's share of it while others still answer) dropped rows
        s->dropped[b] += dropped;
        noteMore(b, searchId);   // [maps-1]
        SearchCut c;
        c.net = Net::Web;
        c.source = b->displayName();
        c.reason = SearchCut::OurLimit;
        c.limit = s->merger->maxHits();
        c.delivered = s->newHits.value(b);
        qCInfo(lcWeb) << "search" << searchId << b->id() << "rows over the limit:" << s->dropped.value(b);
        emit searchCut(searchId, c);
        // the list is full: no further page of any index can add a row
        if (s->merger->isFull())
            for (SearchBackend *o : std::as_const(s->pending)) o->stopPaging(searchId, s->merger->maxHits());
    }
    if (changed.isEmpty()) return;
    QList<SearchHit> hits;
    hits.reserve(changed.size());
    for (int idx : std::as_const(changed)) hits << s->merger->hit(idx);
    emit searchHits(searchId, hits);
}

void WebSearchPlugin::onFinished(SearchBackend *b, quint32 searchId, bool ok, const QString &error)
{
    ActiveSearch *s = m_searches.value(searchId);
    if (!s) return;
    s->pending.remove(b);
    noteFinished(b, searchId, ok, error);   // [maps-1]
    qCInfo(lcWeb) << "search" << searchId << b->id() << (ok ? "ok" : "failed") << error
                  << s->perBackend.value(b->id()) << "hits" << s->started.elapsed() << "ms";
    if (s->pending.isEmpty()) finishSearch(searchId);
}

void WebSearchPlugin::finishSearch(quint32 searchId)
{
    ActiveSearch *s = m_searches.take(searchId);
    if (!s) return;
    for (SearchBackend *b : std::as_const(s->pending)) b->cancel(searchId);
    noteEnd(searchId, s, m_running);   // [maps-1] what is pending now ran out of time, unless the network stops
    delete s;
    emit searchDone(searchId);
}

void WebSearchPlugin::cancelSearch(quint32 queryId)
{
    ActiveSearch *s = m_searches.take(queryId);
    if (!s) return;
    for (SearchBackend *b : std::as_const(m_backends)) b->cancel(queryId);
    noteEnd(queryId, s, false);   // [maps-1]
    delete s;
}

// [search-1] the search's list is full (search/maxResults across all networks): no index fetches a further page;
// the pages being fetched still arrive
void WebSearchPlugin::searchFull(quint32 queryId)
{
    ActiveSearch *s = m_searches.value(queryId);
    if (!s) return;
    const QList<SearchBackend *> pending(s->pending.cbegin(), s->pending.cend());
    for (SearchBackend *b : pending) b->stopPaging(queryId, s->q.maxResults);
}

void WebSearchPlugin::updateStatus()
{
    m_statusTimer.start();
}

} // namespace web
} // namespace mx
