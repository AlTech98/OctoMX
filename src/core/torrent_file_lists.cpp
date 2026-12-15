// SPDX-License-Identifier: GPL-3.0-or-later
// [parent-files] see torrent_file_lists.h
#include "core/torrent_file_lists.h"

#include "core/log.h"
#include "core/network_manager.h"

#include "mx/log_text.h"
#include "mx/plugin.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"

#include <QtCore/QTimer>
#include <QtCore/QUrl>

namespace mx {

TorrentFilesFetcher::TorrentFilesFetcher(NetworkManager *network, QObject *parent)
    : QObject(parent)
    , m_network(network)
{
}

TorrentFilesFetcher::~TorrentFilesFetcher() = default;

quint32 TorrentFilesFetcher::fetch(TorrentFilesAsk ask)
{
    const quint32 ticket = m_next++;
    ask.token = ticket;
    ask.swarm = false;
    const QByteArray id = ask.id();
    if (!id.isEmpty() && m_known) {
        const QList<BundleFile> known = m_known(id);
        if (!known.isEmpty()) {
            const QString name = ask.name;
            QTimer::singleShot(0, this, [this, ticket, name, known] { emit ready(ticket, name, known); });
            return ticket;
        }
    }
    if (id.isEmpty() && ask.torrentUrls.isEmpty()) {
        QTimer::singleShot(0, this, [this, ticket] {
            emit failed(ticket, MX_TR("Nothing names this torrent: no info hash and no address of its .torrent file."));
        });
        return ticket;
    }
    Ticket t;
    t.ask = ask;
    QList<NetworkPlugin *> active = m_network ? m_network->activePlugins() : QList<NetworkPlugin *>();
    NetworkPlugin *bt = m_network ? m_network->plugin(Net::BitTorrent) : nullptr;
    const bool i2pOnly = m_network && m_network->settings()
                         && m_network->settings()->s(keys::i2p::TorrentMode) == QLatin1String("only");
    if (bt && active.contains(bt)) {
        t.bt = bt;
    } else if (!bt || !m_network->isEnabled(Net::BitTorrent)) {
        t.btOff = MX_TR("BitTorrent is switched off, so the swarm is not asked.");
    } else if (const QString why = m_network->blockedReason(Net::BitTorrent); !why.isEmpty()) {
        t.btOff = MX_TR("BitTorrent does not run (%1), so the swarm is not asked.").arg(maybeProgramText(why));
    } else {
        t.btOff = MX_TR("BitTorrent is not connected, so the swarm is not asked.");
    }
    QString host;
    for (const QString &u : std::as_const(ask.torrentUrls))
        if (host.isEmpty()) host = QUrl(u).host();
    if (t.bt && !host.isEmpty() && !i2pOnly) {
        t.asked << MX_TR("The .torrent file at %1").arg(outsideText(host));
        t.cheapSource = true;
    }
    QList<NetworkPlugin *> others;
    for (NetworkPlugin *p : std::as_const(active)) {
        if (p == bt) continue;
        if (p->net() == Net::Rats && ask.hashes.btih.size() == 20) {
            t.asked << MX_TR("Rats users who know this torrent");
            t.cheapSource = true;
        }
        others << p;
    }
    if (!t.btOff.isEmpty()) t.asked << t.btOff;
    auto timer = [this](int ms, std::function<void()> fn) {
        auto *x = new QTimer(this);
        x->setSingleShot(true);
        connect(x, &QTimer::timeout, this, std::move(fn));
        if (ms >= 0) x->start(ms);
        return x;
    };
    t.cheapTimer = timer(m_cheapMs, [this, ticket] {
        auto it = m_tickets.find(ticket);
        if (it == m_tickets.end()) return;
        it->cheapOver = true;
        maybeFail(ticket);
    });
    t.deadline = timer(t.bt ? m_swarmDelayMs + m_swarmMs : m_cheapMs + 100, [this, ticket] { fail(ticket); });
    if (t.bt) t.swarmTimer = timer(t.cheapSource ? m_swarmDelayMs : 0, [this, ticket] { askSwarm(ticket); });
    const QStringList asked = t.asked;
    m_tickets.insert(ticket, t);
    qCInfo(lcSearch).noquote() << "file list of a torrent asked for:" << QString::fromLatin1(id.toHex().left(8))
                               << "ticket" << ticket << "sources" << asked.size() << (bt && active.contains(bt) ? "bt" : "no bt");
    QTimer::singleShot(0, this, [this, ticket, asked] {
        if (m_tickets.contains(ticket) && !m_tickets.value(ticket).swarmAsked) emit progress(ticket, asked);
    });
    // a plugin may answer before it returns: the ticket is looked up again after each
    for (NetworkPlugin *p : std::as_const(others))
        if (m_tickets.contains(ticket)) p->requestTorrentFiles(ask);
    if (bt && active.contains(bt) && m_tickets.contains(ticket))
        bt->requestTorrentFiles(ask);   // its own torrents, metadata kept from before, the .torrent address
    return ticket;
}

void TorrentFilesFetcher::askSwarm(quint32 ticket)
{
    auto it = m_tickets.find(ticket);
    if (it == m_tickets.end() || it->swarmAsked || !it->bt) return;
    it->swarmAsked = true;
    it->btDone = false;
    const bool i2pOnly = m_network && m_network->settings()
                         && m_network->settings()->s(keys::i2p::TorrentMode) == QLatin1String("only");
    it->asked << (i2pOnly ? MX_TR("The BitTorrent swarm over I2P: I2P trackers and peers (this can take a minute or two)")
                          : MX_TR("The BitTorrent swarm: DHT, trackers and peers (this can take a minute or two)"));
    TorrentFilesAsk ask = it->ask;
    ask.swarm = true;
    NetworkPlugin *bt = it->bt;
    emit progress(ticket, it->asked);
    bt->requestTorrentFiles(ask);
}

void TorrentFilesFetcher::cancel(quint32 ticket)
{
    auto it = m_tickets.find(ticket);
    if (it == m_tickets.end()) return;
    NetworkPlugin *bt = it->bt;
    drop(ticket);
    if (bt) bt->cancelTorrentFiles(ticket);
    qCInfo(lcSearch) << "file list of a torrent: ticket" << ticket << "cancelled";
}

void TorrentFilesFetcher::onBundleFiles(const FileHashes &h, const QList<BundleFile> &files)
{
    if (h.btih.isEmpty() || files.isEmpty()) return;
    QList<quint32> hit;
    for (auto it = m_tickets.cbegin(); it != m_tickets.cend(); ++it)
        if (it->ask.id() == h.btih) hit << it.key();
    for (quint32 t : std::as_const(hit)) finish(t, m_tickets.value(t).ask.name, files);
}

void TorrentFilesFetcher::onAnswer(NetworkPlugin *from, quint32 token, const FileHashes &h, const QString &name,
                                   const QList<BundleFile> &files, const QString &failure)
{
    auto it = m_tickets.find(token);
    if (it == m_tickets.end()) return;
    const QByteArray want = it->ask.id();
    if (!files.isEmpty()) {
        if (!want.isEmpty() && h.btih != want) {   // not the torrent asked for: never taken
            qCWarning(lcSearch) << "file list of another torrent dropped, ticket" << token;
            return;
        }
        emit learned(h, files);
        if (m_tickets.contains(token))
            finish(token, name.isEmpty() ? m_tickets.value(token).ask.name : name, files);
        return;
    }
    if (from != it->bt) return;   // only the BitTorrent plugin says why it cannot
    it->btFailure = failure;
    it->btDone = true;
    if (!it->swarmAsked) {   // the cheap way failed: the swarm now, not later
        if (it->swarmTimer) it->swarmTimer->stop();
        askSwarm(token);
        return;
    }
    maybeFail(token);
}

void TorrentFilesFetcher::maybeFail(quint32 ticket)
{
    auto it = m_tickets.find(ticket);
    if (it == m_tickets.end()) return;
    const bool btOver = !it->bt || (it->swarmAsked && it->btDone);
    if (!btOver) return;
    if (!it->cheapOver && it->cheapSource) return;   // Rats may still answer
    fail(ticket);
}

void TorrentFilesFetcher::finish(quint32 ticket, const QString &name, const QList<BundleFile> &files)
{
    if (!m_tickets.contains(ticket)) return;
    NetworkPlugin *bt = m_tickets.value(ticket).bt;
    drop(ticket);
    if (bt) bt->cancelTorrentFiles(ticket);   // a swarm fetch that runs only for it ends
    qCInfo(lcSearch) << "file list of a torrent: ticket" << ticket << "answered," << files.size() << "files";
    emit ready(ticket, name, files);
}

void TorrentFilesFetcher::fail(quint32 ticket)
{
    auto it = m_tickets.find(ticket);
    if (it == m_tickets.end()) return;
    QString why = it->btFailure;
    if (why.isEmpty()) why = it->btOff;
    if (why.isEmpty()) why = MX_TR("Nobody answered in time.");
    NetworkPlugin *bt = it->bt;
    drop(ticket);
    if (bt) bt->cancelTorrentFiles(ticket);
    qCInfo(lcSearch) << "file list of a torrent: ticket" << ticket << "failed";
    emit failed(ticket, why);
}

void TorrentFilesFetcher::drop(quint32 ticket)
{
    Ticket t = m_tickets.take(ticket);
    for (QTimer *x : {t.swarmTimer, t.cheapTimer, t.deadline})
        if (x) {
            x->stop();
            x->deleteLater();
        }
}

} // namespace mx
