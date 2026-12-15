// SPDX-License-Identifier: GPL-3.0-or-later
// [parent-files] OctoMX core: the file list of a torrent that a Search or Transfers row comes from
// (SearchService::fetchTorrentFiles, "Files Of This Torrent..."). One ticket per window. From the cheapest to the
// dearest source, the first good answer wins:
//  1. what is known now (the lists fetched before, the rows of the searches, the torrents of the BitTorrent
//     network): answered at once;
//  2. every running network is asked (NetworkPlugin::requestTorrentFiles, ask.swarm false): Rats users, and the
//     BitTorrent plugin for its metadata kept from an earlier fetch and the .torrent file of a web index;
//  3. the BitTorrent swarm (ask.swarm true: a metadata-only fetch, see bt_probe.cpp), kSwarmDelayMs later when a
//     cheap source was asked (Rats, a .torrent address), at once when there is none or the cheap BitTorrent way
//     failed.
// An answer is taken only for the torrent asked for (the info hash; the plugins check what they fetched). A ticket
// ends after kCheapMs without the swarm (BitTorrent not running), else after kSwarmDelayMs + kSwarmMs: the plugin's
// own limit for the swarm is shorter (BtPlugin::kProbeMs), so its own reason comes first.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QStringList>

#include <functional>

#include "mx/types.h"

class QTimer;

namespace mx {

class NetworkManager;
class NetworkPlugin;

class TorrentFilesFetcher : public QObject {
    Q_OBJECT
public:
    explicit TorrentFilesFetcher(NetworkManager *network, QObject *parent = nullptr);
    ~TorrentFilesFetcher() override;
    using KnownLookup = std::function<QList<BundleFile>(const QByteArray &id)>;
    void setKnownLookup(KnownLookup f) { m_known = std::move(f); }

    quint32 fetch(TorrentFilesAsk ask);
    void cancel(quint32 ticket);
    // answers: a plugin's bundleFiles (by the torrent's id) and torrentFilesAnswer (by the ticket)
    void onBundleFiles(const FileHashes &h, const QList<BundleFile> &files);
    void onAnswer(NetworkPlugin *from, quint32 token, const FileHashes &h, const QString &name, const QList<BundleFile> &files,
                  const QString &failure);
    int running() const { return int(m_tickets.size()); }

    static constexpr int kSwarmDelayMs = 3000;    // the cheap sources first: Rats answers within a second or two
    static constexpr int kCheapMs = 20000;        // as SearchManager's own limit for Rats
    static constexpr int kSwarmMs = 150000;       // the plugin gives up after 120 s (BtPlugin::kProbeMs); a margin
    void setTimes(int swarmDelayMs, int cheapMs, int swarmMs)   // tests
    {
        m_swarmDelayMs = swarmDelayMs;
        m_cheapMs = cheapMs;
        m_swarmMs = swarmMs;
    }

signals:
    void progress(quint32 ticket, const QStringList &asked);
    void ready(quint32 ticket, const QString &name, const QList<mx::BundleFile> &files);
    void failed(quint32 ticket, const QString &reason);
    // a list that arrived for a ticket (the caches and the searches learn it: SearchManager::onBundleFiles)
    void learned(const mx::FileHashes &h, const QList<mx::BundleFile> &files);

private:
    struct Ticket {
        TorrentFilesAsk ask;
        QStringList asked;        // the lines the window shows
        QString btOff;            // why BitTorrent is not asked (empty: it is)
        QString btFailure;        // what the BitTorrent plugin said last
        NetworkPlugin *bt = nullptr;
        bool cheapSource = false; // Rats or a .torrent address was asked
        bool swarmAsked = false;
        bool btDone = false;      // the plugin said it can do no more
        bool cheapOver = false;
        QTimer *swarmTimer = nullptr, *cheapTimer = nullptr, *deadline = nullptr;
    };
    void askSwarm(quint32 ticket);
    void finish(quint32 ticket, const QString &name, const QList<BundleFile> &files);
    void fail(quint32 ticket);
    void maybeFail(quint32 ticket);
    void drop(quint32 ticket);
    NetworkManager *m_network;
    KnownLookup m_known;
    QHash<quint32, Ticket> m_tickets;
    quint32 m_next = 1;
    int m_swarmDelayMs = kSwarmDelayMs, m_cheapMs = kCheapMs, m_swarmMs = kSwarmMs;
};

} // namespace mx
