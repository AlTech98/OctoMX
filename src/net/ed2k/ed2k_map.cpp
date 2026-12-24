// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of eD2k for the Networks page (docs/designs/network-maps/ed2k.md), read from memory.
#include "ed2k_map.h"

#include "ed2k_core.h"
#include "ed2k_opcodes.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_server.h"

#include "mx/maps/ed2k_map.h"

#include <QtCore/QDateTime>

namespace mx::ed2k {

using namespace mx::ed2kmap;

// ---------------------------------------------------------------- who was asked
mx::MapRun *SearchRecorder::run(quint32 queryId)
{
    const QString id = QString::number(queryId);
    for (mx::MapRun &r : m_runs)
        if (r.id == id) return r.ended ? nullptr : &r;
    return nullptr;
}

mx::MapStep *SearchRecorder::step(mx::MapRun *r, const QString &server, bool tcp)
{
    for (mx::MapStep &s : r->steps)
        if (s.node == server && s.extra.value(kTcp).toBool() == tcp) return &s;
    if (r->steps.size() >= mx::kMapMaxSteps) { ++r->stepsLeftOut; return nullptr; }
    mx::MapStep s;
    s.node = server;
    s.heardOf = QDateTime::currentMSecsSinceEpoch();
    if (tcp) s.extra.insert(kTcp, true);
    r->steps.append(s);
    return &r->steps.last();
}

void SearchRecorder::begin(quint32 queryId, const QString &words, const QStringList &udp, bool background)
{
    if (background) return;
    mx::MapRun r;
    r.id = QString::number(queryId);
    r.subject = mx::mapText(words);
    r.started = QDateTime::currentMSecsSinceEpoch();
    for (const QString &s : udp) step(&r, s, false);
    m_runs.prepend(r);
    while (m_runs.size() > mx::kMapUserRuns) m_runs.removeLast();
}

void SearchRecorder::asked(quint32 queryId, const QString &server, bool tcp)
{
    mx::MapRun *r = run(queryId);
    mx::MapStep *s = r ? step(r, server, tcp) : nullptr;
    if (!s || s->asked) return;
    s->asked = QDateTime::currentMSecsSinceEpoch();
    s->state = StepAsked;
    ++r->asked;
}

void SearchRecorder::answered(quint32 queryId, const QString &server, bool tcp, int sent, int fresh)
{
    m_results += fresh;
    mx::MapRun *r = run(queryId);
    if (!r) return;
    r->results += fresh;
    mx::MapStep *s = step(r, server, tcp);   // one that was not asked for this search: a late answer to the one before
    if (!s) return;
    if (!s->answered) {
        s->answered = QDateTime::currentMSecsSinceEpoch();
        ++r->answered;
    }
    s->results += fresh;
    const int all = s->extra.value(kSent).toInt() + sent;
    s->extra.insert(kSent, all);
    s->state = all > 0 ? StepAnswered : StepNothing;
}

void SearchRecorder::more(quint32 queryId, const QString &server)
{
    mx::MapRun *r = run(queryId);
    if (mx::MapStep *s = r ? step(r, server, true) : nullptr) s->extra.insert(kMore, true);
}

void SearchRecorder::done(quint32 queryId)
{
    if (mx::MapRun *r = run(queryId)) r->ended = QDateTime::currentMSecsSinceEpoch();
}

// ---------------------------------------------------------------- the map
void ServerManager::fillMap(mx::NetworkMap *m)
{
    const ServerConnection *c = current();
    const auto put = [](QVariantMap *to, QLatin1String key, qint64 v) { if (v > 0) to->insert(key, v); };
    for (const ServerInfo &s : std::as_const(m_servers)) {
        const QString id = s.id();
        const bool here = m_current && m_current->id() == id;
        if (m->nodes.size() >= mx::kMapMaxNodes - (c && !here ? 1 : 0)) {   // room is kept for the one we are logged in to
            ++m->nodesLeftOut;
            continue;
        }
        mx::MapNode n;
        n.id = id;
        n.address = s.address();
        n.name = mx::mapText(s.name);
        n.state = s.pingedThisSession ? (s.ping ? Answers : NoAnswer) : NotAsked;
        // a value of an earlier session, or of the list the server came from, is no answer of this session
        if (s.pingedThisSession && s.ping) {
            n.answerMs = int(qMin<quint32>(s.ping, 3600000));
            n.heard = qint64(s.lastPingTime) * 1000;
        }
        if (here) n.state = c ? LoggedIn : Connecting;
        for (const auto &a : m_attempts) if (a && a->id() == id) n.state = Connecting;
        n.transport = here ? QStringLiteral("tcp") : QStringLiteral("udp");
        if (s.files) n.size = s.files;
        put(&n.extra, kUsers, s.users);
        put(&n.extra, kLowIdUsers, s.lowIdUsers);
        put(&n.extra, kMaxUsers, s.maxUsers);
        put(&n.extra, kSoftFiles, s.softFiles);
        put(&n.extra, kHardFiles, s.hardFiles);
        put(&n.extra, kFails, s.failCount);
        if (!s.version.isEmpty()) n.extra.insert(kVersion, mx::mapText(s.version));
        if (isKnownBadServer(s)) n.extra.insert(kFake, true);
        int can = 0;
        if (s.obfuscationTcpPort || (s.udpFlags & SRV_UDPFLG_TCPOBFUSCATION)) can |= Obfuscation;
        if (s.udpFlags & SRV_UDPFLG_LARGEFILES) can |= LargeFiles;
        if (here && c) {
            n.since = m_loginAtMs;
            if (c->lowId()) n.extra.insert(kLowId, true);
            if (c->tcpFlags() & SRV_TCPFLG_TCPOBFUSCATION) can |= Obfuscation;
            if (c->tcpFlags() & SRV_TCPFLG_LARGEFILES) can |= LargeFiles;
            if (c->tcpFlags() & SRV_TCPFLG_COMPRESSION) can |= Compression;
        }
        put(&n.extra, kCan, can);
        m->nodes.append(n);
    }
    m->runs = m_recorder.runs();
    if (!c) return;
    refreshOfferPlan();   // nothing to do when nothing changed
    m->figures.insert(kOffered, offeredCount());
    m->figures.insert(kWaiting, m_planWaiting);
    m->figures.insert(kOverLimit, m_planOver);
    m->figures.insert(kTooLarge, m_planTooLarge + m_overNetworkLimit);
    m->figures.insert(kLimit, m_planKey.cap);
    m->figures.insert(kPerPacket, m_planKey.cap ? qMin(m_planKey.cap, 200) : 200);
    m->figures.insert(kPacketEveryMs, s_offerEveryMs);
    m->figures.insert(kCallbacks, m_callbackRequests);
    // a point in time that stays the same until the packet is out (pumpOffers: 2 s after the login, then one a minute)
    if (m_planWaiting) m->figures.insert(kNextPacket, m_lastOfferMs ? m_lastOfferAtMs + s_offerEveryMs : m_loginAtMs + 2000);
}

mx::NetworkMap Ed2kPlugin::networkMap() const
{
    mx::NetworkMap m;
    m.net = mx::Net::ED2K;
    if (m_core->servers()) m_core->servers()->fillMap(&m);
    return m;
}

QList<mx::MapCounter> Ed2kPlugin::mapCounters() const
{
    const ServerManager *sm = m_core->servers();
    if (!sm) return {};
    return {{kOffered, sm->offeredCount(), true},
            {kCallbacks, sm->callbackRequests(), false},
            {kResults, sm->recorder().results(), false}};
}

void Ed2kPlugin::forgetMapRuns() { if (m_core->servers()) m_core->servers()->recorder().forget(); }

} // namespace mx::ed2k
