// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The web servers downloads use now or used in this session, for the tab "Http" of the Networks page
// (docs/designs/network-maps/http.md). Read from memory; kept in memory only. Of an address only host and port.
#include "http_plugin_impl.h"
#include "http_source.h"

#include "mx/maps/http_map.h"
#include "mx/network_map.h"
#include "mx/ui_text.h"

namespace mx {

namespace {
// Why a request failed, without what an address can hold: a redirect names its whole target, and Qt's or the server's
// own words may repeat the link. A host is left out as well: the row names it, and Hide Addresses has to work.
TypedText plainReason(const TypedText &why)
{
    const TypedNode *n = why.node();
    if (!n) return MX_TT("Request failed");
    if (n->type == TypedNode::Type::Template) {
        if (n->text.startsWith(QLatin1String("Host not found"))) return MX_TT("Host not found");
        if (n->text.startsWith(QLatin1String("File changed on the server"))) return MX_TT("File changed on the server");
        if (n->text.contains(QLatin1String("redirect"), Qt::CaseInsensitive)) return MX_TT("Redirect not followed");
    }
    const QString all = why.english();
    for (const char c : {'/', '?', '@', '\n'})
        if (all.contains(QLatin1Char(c))) return MX_TT("Request failed");
    return why;
}
} // namespace

void HttpRangeSource::addTo(HttpServerNow *n) const
{
    if (m_phase != PProbing && m_phase != PReady) return;
    ++n->sources;
    if (m_busyUntilMs > now()) {
        const int s = int((m_busyUntilMs - now() + 999) / 1000);
        n->busySec = n->busySec < 0 ? s : qMin(n->busySec, s);
        return;
    }
    if (m_phase == PProbing) { ++n->asking; return; }
    if (!m_supportsRanges) n->noRanges = true;
    if (m_adaptiveLimit < qMin(m_cfg.connectionsPerSource, m_cfg.maxPerHost)) n->refusesMore = true;
    for (const auto &q : m_reqs) {
        if (q->reply) continue;
        if (q->notBeforeMs > now()) ++n->later;
        else if (!q->hasSlot) ++n->waiting;
    }
}

HttpPlugin::ServerSeen &HttpPlugin::seen(const QUrl &url)
{
    const QString key = httpHostKey(url);
    for (ServerSeen &s : m_seen)
        if (s.key == key) { s.lastUsed = ++m_useCount; return s; }
    if (m_seen.size() >= kMaxServersSeen) {     // the one not used for the longest time
        int oldest = 0;
        for (int i = 1; i < m_seen.size(); ++i)
            if (m_seen.at(i).lastUsed < m_seen.at(oldest).lastUsed) oldest = i;
        m_seen.removeAt(oldest);
    }
    ServerSeen s;
    s.key = key;
    s.name = mapText(url.host());
    if (url.port() > 0 && url.port() != (url.scheme().toLower() == QLatin1String("https") ? 443 : 80))
        s.name = mapText(url.host().contains(QLatin1Char(':')) ? QLatin1Char('[') + url.host() + QLatin1Char(']') : url.host())
               + QLatin1Char(':') + QString::number(url.port());
    s.lastUsed = ++m_useCount;
    m_seen << s;
    return m_seen.last();
}

void HttpPlugin::serverUsed(const QUrl &url, const QUrl &from)
{
    if (from.isValid() && httpHostKey(from) != httpHostKey(url)) seen(from).passedOn = true;
    seen(url);
    serversTouched();
}

void HttpPlugin::serverFailed(const QUrl &url, const TypedText &why)
{
    ServerSeen &s = seen(url);
    ++s.errors;
    s.lastError = plainReason(why);
    serversTouched();
}

void HttpPlugin::serverGave(const QUrl &url)
{
    ServerSeen &s = seen(url);
    s.gave = true;
    s.lastError.clear();
    serversTouched();
}

// at most once a second, whatever happens: the seconds of a busy server and every connection come through here
void HttpPlugin::serversTouched()
{
    if (m_touch.isActive()) return;
    const qint64 since = m_sinceTold.isValid() ? m_sinceTold.elapsed() : 1000;
    m_touch.start(int(qBound(qint64(0), 1000 - since, qint64(1000))));
}

void HttpPlugin::tellServers()
{
    m_sinceTold.start();
    emit serversChanged();
}

QList<ServerEntry> HttpPlugin::servers() const
{
    QHash<QString, HttpServerNow> now;
    for (const QPointer<HttpRangeSource> &s : m_sources)
        if (s) s->addTo(&now[httpHostKey(s->finalUrl())]);
    const int allowed = config().maxPerHost;
    QList<ServerEntry> out;
    out.reserve(m_seen.size());
    for (const ServerSeen &s : m_seen) {
        const HttpServerNow n = now.value(s.key);
        const int used = m_hostActive.value(s.key);
        ServerEntry e;
        e.net = Net::Http;
        e.id = s.key;
        e.name = s.name;
        e.address = s.key;
        e.ownDescription = true;
        QList<TypedText> words;
        if (used > 0) {
            e.state = ConnState::Connected;
            words << (n.noRanges ? MX_TT("Transferring (no range support)") : MX_TT("Transferring"));
        } else if (n.busySec >= 0) {
            e.state = ConnState::Connecting;
            words << MX_TT("Server busy, retry in %1 s").num(n.busySec);
        } else if (n.sources > 0 && !s.lastError.isNull() && (n.asking > 0 || n.later > 0)) {
            e.state = ConnState::Connecting;
            words << s.lastError << MX_TT("trying again");
        } else if (n.asking > 0) {
            e.state = ConnState::Connecting;
            words << MX_TT("Connecting...");
        } else if (n.sources > 0) {
            e.state = ConnState::Connected;
            words << (n.noRanges ? MX_TT("Ready (no range support)") : MX_TT("Ready"));
        } else if (!s.lastError.isNull()) {
            e.state = ConnState::Error;
            words << s.lastError;
        } else {
            e.state = ConnState::Disconnected;
            words << (s.passedOn && !s.gave ? MX_TT("Passed on to another server") : MX_TT("Not used now"));
        }
        // who holds a download back: the user's own limit, or the server
        if (n.waiting > 0 && used >= allowed)
            words << MX_TN("%n request waits for your own limit", "%n requests wait for your own limit", n.waiting);
        if (n.refusesMore) words << MX_TT("the server allows no more connections");
        e.description = httpmap::describe({used, allowed, s.errors}, typedList(words));
        out << e;
    }
    return out;
}

} // namespace mx
