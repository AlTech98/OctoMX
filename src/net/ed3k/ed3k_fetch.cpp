// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-12] see ed3k_fetch.h
#include "ed3k_fetch.h"

#include "ed3k_base.h"
#include "mx/ed3k_links.h"
#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

#include <QtCore/QRandomGenerator>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtNetwork/QHostInfo>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QSslConfiguration>
#include <algorithm>

namespace mx::ed3k {

namespace {
constexpr qint64 kMaxList = 32 * 1024;                         // bootstrap.md 3: the largest list of 2
constexpr int kConnectMs = 15000, kTotalMs = 30000, kRedirects = 3, kPerRun = 2;

QString hostOf(const QString &url) { return QUrl(url).host(); }
} // namespace

QList<NodeListFetch::Source> NodeListFetch::sources(const QStringList &links)
{
    QList<Source> out;
    for (const QString &l : links) {
        Source s;
        if (parseEd3kNodesLink(l, &s.url, &s.key)) out << s;
    }
    return out;
}

QString NodeListFetch::refusal(const Settings *s)
{
    if (!s) return QStringLiteral("no settings");
    // I2P only (for new torrents, or the OctoMX network inside I2P only): no request of the user's own address to a
    // host a link chose. The same rule keeps all of ed3k off (netpolicy::verdict(Net::Ed3k))
    if (netpolicy::i2pOnly(s)) return QStringLiteral("I2P only is chosen");
    const netpolicy::Verdict v = netpolicy::verdict(Net::Unknown, s);
    if (!v.allowed) return v.logReason;
    return QString();
}

NodeListFetch::NodeListFetch(const Settings *s, const QString &userAgent, QObject *parent)
    : QObject(parent), m_settings(s), m_agent(userAgent)
{
}

NodeListFetch::~NodeListFetch() = default;

bool NodeListFetch::hostAllowed(const QString &host) const
{
    if (host.isEmpty() || !netpolicy::allowedTarget(host)) return false;
    QHostAddress a;
    if (!a.setAddress(host)) return true;                      // a name: its addresses are checked once looked up
    if (s_loopbackForTests && a.isLoopback()) return true;
    return isGlobalUnicast(Endpoint::from(a, 443));
}

void NodeListFetch::run(const QList<Source> &sources, const Accept &accept)
{
    if (m_running) return;
    const QString no = refusal(m_settings);
    if (!no.isEmpty()) {
        emit log(QStringLiteral("ed3k: node lists not fetched: %1").arg(no));
        emit finished(0);
        return;
    }
    m_accept = accept;
    m_used = 0;
    m_spare = sources;
    std::shuffle(m_spare.begin(), m_spare.end(), *QRandomGenerator::global());
    const int n = int(qMin<qsizetype>(kPerRun, m_spare.size()));
    if (!n) {
        emit finished(0);
        return;
    }
    m_running = n;
    for (int i = 0; i < n; ++i) fetchOne(m_spare.takeFirst());
}

void NodeListFetch::fetchOne(const Source &src)
{
    const QUrl u(src.url);
    if (u.scheme() != QLatin1String("https") || !u.userInfo().isEmpty() || !hostAllowed(u.host())) {
        done(src, false, QStringLiteral("not an HTTPS address this client may fetch"));
        return;
    }
    QHostAddress lit;
    if (lit.setAddress(u.host()) || netpolicy::proxyResolvesNames(m_settings) || netpolicy::fromSettings(m_settings).proxy.active()) {
        request(src);                                          // a proxy resolves it (and goes where the user said)
        return;
    }
    const QPointer<NodeListFetch> self(this);
    QHostInfo::lookupHost(u.host(), this, [self, src](const QHostInfo &h) {
        if (!self) return;
        bool ok = !h.addresses().isEmpty();
        for (const QHostAddress &a : h.addresses())
            ok = ok && ((s_loopbackForTests && a.isLoopback()) || isGlobalUnicast(Endpoint::from(a, 443)));
        if (!ok) self->done(src, false, QStringLiteral("its name has an address that is not global"));
        else self->request(src);
    });
}

void NodeListFetch::request(const Source &src)
{
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    netpolicy::applyTo(m_nam, m_settings);                     // the proxy, or the chosen adapter
    m_nam->setCookieJar(nullptr);
    QNetworkRequest req{QUrl(src.url)};
    req.setHeader(QNetworkRequest::UserAgentHeader, m_agent);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    req.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setMaximumRedirectsAllowed(kRedirects);
    if (!s_caForTests.isEmpty()) {
        QSslConfiguration c = req.sslConfiguration();
        c.addCaCertificates(s_caForTests);
        req.setSslConfiguration(c);
    }
    ++s_requestsForTests;
    QNetworkReply *r = m_nam->get(req);
    auto *state = new QObject(r);                              // lives as long as the reply
    auto redirects = std::make_shared<int>(0);
    auto connected = std::make_shared<bool>(false);
    auto why = std::make_shared<QString>();
    const QUrl first(src.url);
    connect(r, &QNetworkReply::redirected, state, [r, first, redirects, why](const QUrl &to) {
        // bootstrap.md 3: each to HTTPS, at most 3; here also only on the same host and port (a source the user
        // accepted, never another host)
        if (++*redirects > kRedirects || to.scheme() != QLatin1String("https") || to.host().compare(first.host(), Qt::CaseInsensitive)
            || to.port(443) != first.port(443) || !to.userInfo().isEmpty()) {
            *why = QStringLiteral("redirected elsewhere");
            r->abort();
            return;
        }
        emit r->redirectAllowed();
    });
    connect(r, &QNetworkReply::metaDataChanged, state, [connected] { *connected = true; });
    connect(r, &QNetworkReply::encrypted, state, [connected] { *connected = true; });
    connect(r, &QNetworkReply::downloadProgress, state, [r, why](qint64 got, qint64 total) {
        if (got > kMaxList || total > kMaxList) {
            *why = QStringLiteral("larger than 32 KiB");
            r->abort();
        }
    });
    QTimer::singleShot(kConnectMs, state, [r, connected, why] {
        if (*connected || r->isFinished()) return;
        *why = QStringLiteral("no connection within 15 s");
        r->abort();
    });
    QTimer::singleShot(kTotalMs, state, [r, why] {
        if (r->isFinished()) return;
        *why = QStringLiteral("no answer within 30 s");
        r->abort();
    });
    connect(r, &QNetworkReply::finished, this, [this, r, src, why] {
        r->deleteLater();
        const QByteArray body = r->isOpen() ? r->read(kMaxList + 1) : QByteArray();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (!why->isEmpty()) return done(src, false, *why);
        // the error's number, not Qt's text (it names the host and the path)
        if (r->error() != QNetworkReply::NoError) return done(src, false, QStringLiteral("network error %1").arg(int(r->error())));
        if (status != 200) return done(src, false, QStringLiteral("HTTP status %1").arg(status));
        if (body.size() > kMaxList || (r->isOpen() && r->bytesAvailable() > 0)) return done(src, false, QStringLiteral("larger than 32 KiB"));
        if (!m_accept || !m_accept(body, src)) return done(src, false, QStringLiteral("not a list signed by the source's key, or too old"));
        done(src, true, QString());
    });
}

void NodeListFetch::done(const Source &src, bool ok, const QString &why)
{
    if (ok) {
        ++m_used;
        emit log(QStringLiteral("ed3k: node list fetched from %1").arg(userText(hostOf(src.url))));
    } else {
        emit log(QStringLiteral("ed3k: node list from %1 not used: %2").arg(userText(hostOf(src.url)), why));
        if (!m_spare.isEmpty()) {                              // another source for each that fails
            QTimer::singleShot(0, this, [this, next = m_spare.takeFirst()] { fetchOne(next); });
            return;
        }
    }
    if (--m_running == 0) emit finished(m_used);
}

} // namespace mx::ed3k
