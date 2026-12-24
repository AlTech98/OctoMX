// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the web search indexes (docs/designs/network-maps/web.md): what the plugin notes of a search, and
// the snapshot the Networks page draws. Reading it sends nothing and asks no index.
#include "web_map.h"

#include <QtCore/QDateTime>
#include <QtCore/QSet>

#include "hit_builder.h"
#include "web_search_plugin.h"

namespace mx::web {

static_assert(int(FailKind::Unreachable) == webmap::Unreachable && int(FailKind::Protected) == webmap::Protected
              && int(FailKind::Refused) == webmap::Refused && int(FailKind::SlowDown) == webmap::SlowDown
              && int(FailKind::Broken) == webmap::Broken);

static qint64 msOf(const QDateTime &t) { return t.isValid() ? t.toMSecsSinceEpoch() : 0; }

// ---------------------------------------------------------------- the last day
QByteArray DayFields::window(const QByteArray &from, qint64 now) const
{
    const qint64 gone = m_last < 0 ? webmap::kFields : webmap::fieldOf(now) - m_last;
    if (gone >= webmap::kFields) return QByteArray(webmap::kFields, '\0');
    if (gone <= 0) return from;                // the clock was set back: what was counted stays in the newest field
    return from.mid(gone) + QByteArray(gone, '\0');
}

void DayFields::note(bool ok, qint64 now)
{
    m_ok = window(m_ok, now);
    m_bad = window(m_bad, now);
    m_last = qMax(m_last, webmap::fieldOf(now));
    char &c = (ok ? m_ok : m_bad)[webmap::kFields - 1];
    if (quint8(c) < 255) c = char(quint8(c) + 1);
}

// ---------------------------------------------------------------- the last searches
void SearchLog::begin(const MapRun &run)
{
    m_runs.removeIf([&run](const MapRun &r) { return r.id == run.id; });
    m_runs.prepend(run);
    while (m_runs.size() > kMapUserRuns) m_runs.removeLast();
}

MapRun *SearchLog::run(quint32 searchId)
{
    const QString id = QString::number(searchId);
    for (MapRun &r : m_runs)
        if (r.id == id) return &r;
    return nullptr;
}

MapStep *SearchLog::step(quint32 searchId, const QString &index)
{
    if (MapRun *r = run(searchId))
        for (MapStep &s : r->steps)
            if (s.node == index) return &s;
    return nullptr;
}

void countResults(const HitMerger &merger, MapRun *run)
{
    struct Sum { int all = 0, only = 0, noHash = 0; };
    QHash<QString, Sum> sums;
    for (int i = 0; i < merger.size(); ++i) {
        const SearchHit &h = merger.hit(i);
        QSet<QString> had;
        for (const SearchSource &s : h.sources) had.insert(s.extra.value(QStringLiteral("provider")).toString());
        for (const QString &id : std::as_const(had)) {
            Sum &s = sums[id];
            ++s.all;
            if (had.size() == 1) ++s.only;
            if (h.hashes.btih.isEmpty()) ++s.noHash;
        }
    }
    run->results = merger.size();
    for (MapStep &s : run->steps) {
        const Sum sum = sums.value(s.node);
        s.results = sum.all;
        if (sum.all == 0) continue;
        s.extra.insert(webmap::OnlyHere, sum.only);
        if (sum.noHash > 0) s.extra.insert(webmap::NoHash, sum.noHash);
    }
}

// ---------------------------------------------------------------- hooks of the plugin
void WebSearchPlugin::noteSearch(const ActiveSearch *s)
{
    if (s->q.background) return;               // a download looking for sources: not the user's, nobody looks at it
    MapRun r;
    r.id = QString::number(s->bq.searchId);
    r.subject = mapText(s->bq.text);
    r.started = QDateTime::currentMSecsSinceEpoch();
    for (SearchBackend *b : std::as_const(m_backends)) {
        if (r.steps.size() >= kMapMaxSteps) { ++r.stepsLeftOut; continue; }
        MapStep st;
        st.node = b->id();
        st.extra.insert(webmap::Name, mapText(b->displayName()));
        if (s->pending.contains(b)) {
            st.heardOf = r.started;
            ++r.asked;
        } else {
            st.state = webmap::NotAsked;
            // the same order as in search(): searchable(), then accepts()
            const int why = !b->isEnabled() ? webmap::SwitchedOff : !searchable(b) ? webmap::WaitsAfterFailure : webmap::WrongKind;
            st.extra.insert(webmap::NotAskedFor, why);
            if (why == webmap::WaitsAfterFailure) st.extra.insert(webmap::NextTry, msOf(b->health().backoffUntil));
        }
        r.steps << st;
    }
    if (s->pending.isEmpty()) r.ended = r.started;
    m_log.begin(r);
}

void WebSearchPlugin::noteAsked(SearchBackend *b, quint32 searchId)
{
    if (MapStep *st = m_log.step(searchId, b->id()); st && st->asked == 0) st->asked = QDateTime::currentMSecsSinceEpoch();
}

void WebSearchPlugin::noteRows(SearchBackend *b, quint32 searchId)
{
    if (MapStep *st = m_log.step(searchId, b->id()); st && st->answered == 0) st->answered = QDateTime::currentMSecsSinceEpoch();
}

void WebSearchPlugin::noteMore(SearchBackend *b, quint32 searchId)
{
    if (MapStep *st = m_log.step(searchId, b->id())) st->extra.insert(webmap::More, true);
}

void WebSearchPlugin::noteFinished(SearchBackend *b, quint32 searchId, bool ok, const QString &error)
{
    MapStep *st = m_log.step(searchId, b->id());
    if (!st || st->state != webmap::Waiting) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    st->extra.insert(webmap::Ended, now);
    if (!ok) {
        const BackendHealth &h = b->health();
        const bool known = h.lastError == error;   // else it failed before a request could be made
        st->state = webmap::Failed;
        st->extra.insert(webmap::Why, webmap::reason(known ? h.lastWhy : TypedText::either(error)));
        st->extra.insert(webmap::FailureKind, known ? int(h.lastKind) : int(webmap::Broken));
        return;
    }
    if (st->answered == 0) st->answered = now;
    const ActiveSearch *s = m_searches.value(searchId);
    st->state = s && s->perBackend.value(b->id()) > 0 ? webmap::Found : webmap::Nothing;
}

// an index that is switched off or removed while searches wait for it
void WebSearchPlugin::noteGone(SearchBackend *b)
{
    for (MapRun &r : m_log.all())
        for (MapStep &st : r.steps)
            if (st.node == b->id() && st.state == webmap::Waiting) {
                st.state = webmap::Stopped;
                st.extra.insert(webmap::Ended, QDateTime::currentMSecsSinceEpoch());
            }
}

void WebSearchPlugin::noteEnd(quint32 searchId, const ActiveSearch *s, bool outOfTime)
{
    MapRun *r = m_log.run(searchId);
    if (!r) return;
    r->ended = QDateTime::currentMSecsSinceEpoch();
    for (MapStep &st : r->steps)
        if (st.state == webmap::Waiting) {
            st.state = outOfTime ? webmap::OutOfTime : webmap::Stopped;
            st.extra.insert(webmap::Ended, r->ended);
        }
    countResults(*s->merger, r);
}

// ---------------------------------------------------------------- the snapshot
NetworkMap WebSearchPlugin::networkMap() const { return mapAt(QDateTime::currentMSecsSinceEpoch()); }

NetworkMap WebSearchPlugin::mapAt(qint64 now) const
{
    NetworkMap m;
    m.net = Net::Web;
    m.taken = now;
    for (const SearchBackend *b : std::as_const(m_backends)) {
        if (m.nodes.size() >= kMapMaxNodes) { ++m.nodesLeftOut; continue; }
        const BackendHealth &h = b->health();
        MapNode n;
        n.id = b->id();
        n.kind = webmap::Index;
        n.state = !b->isEnabled() ? webmap::Off : b->isFailing() ? webmap::Fails
                : h.state == BackendState::Ok ? webmap::Answers : webmap::NotChecked;
        n.name = mapText(b->displayName());
        n.address = mapText(b->address());
        n.heard = msOf(h.lastOk);
        if (n.state == webmap::Answers) n.answerMs = h.lastLatencyMs;
        n.extra.insert(webmap::Answered, b->day().answered(now));
        n.extra.insert(webmap::FailedCount, b->day().failed(now));
        n.extra.insert(webmap::LastCount, h.lastResultCount);
        if (n.state == webmap::Fails) {
            n.extra.insert(webmap::Failures, h.consecutiveFailures);
            n.extra.insert(webmap::Why, webmap::reason(h.lastWhy));
            n.extra.insert(webmap::FailureKind, int(h.lastKind));
            n.extra.insert(webmap::NextTry, msOf(h.backoffUntil));
        }
        m.nodes << n;
    }
    m.runs = m_log.runs();
    for (MapRun &r : m.runs) {
        if (r.ended == 0)                      // still running: what is there so far
            if (const ActiveSearch *s = m_searches.value(r.id.toUInt())) countResults(*s->merger, &r);
        r.answered = 0;
        for (const MapStep &st : std::as_const(r.steps)) r.answered += st.answered > 0 ? 1 : 0;
    }
    m.figures.insert(webmap::DayFrom, (webmap::fieldOf(now) - webmap::kFields + 1) * webmap::kFieldMs);
    m.figures.insert(webmap::CountsSince, m_countsSince);
    return m;
}

} // namespace mx::web
