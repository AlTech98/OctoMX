// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QHash>
#include <QtCore/QTimer>
#include <memory>

#include "ed3k_avail.h"
#include "ed3k_fetch.h"
#include "ed3k_plugin.h"
#include "ed3k_share.h"
#include "ed3k_source.h"

namespace mx::ed3k {

// "ed3k:node?id=<32 hex>&ep=<ip:port>" (Protocol.md 13.2); an invalid contact for anything else
Contact parseNodeLink(const QString &text);
QString nodeLink(const Contact &c);
// how a source is written in SearchSource::uri
QString peerUri(const PeerAddr &p);
PeerAddr parsePeerUri(const QString &uri, bool namedNetwork);

class Ed3kPlugin : public NetworkPlugin {
    Q_OBJECT
public:
    Ed3kPlugin(QObject *parent, const QString &network);
    ~Ed3kPlugin() override;
    Net net() const override { return Net::Ed3k; }
    int capabilities() const override { return CanSearch | CanFindSources | CanFetchRanges | CanServe; }
    void init(const PluginContext &ctx) override;
    void start() override;
    void stop() override;
    NetworkStatus status() const override;
    QList<ServerEntry> servers() const override;
    void addServer(const QString &address, const QString &name) override;
    void removeServer(const QString &id) override;
    int importServers(const QByteArray &data) override;
    void search(const SearchQuery &q) override;
    void cancelSearch(quint32 queryId) override;
    void searchFull(quint32 queryId) override;   // [search-1]
    void findSources(const QString &downloadId, const FileHashes &h, qint64 size, const QString &name) override;
    void stopFindSources(const QString &downloadId) override;
    RangeSource *openSource(const QString &downloadId, const FileHashes &h, qint64 size, const SearchSource &src) override;
    void setSharedFiles(const QList<SharedFile> &files) override;
    PublishInfo publishInfo(const SharedFile &f) const override;   // [pubview]
    void cancelUpload(const QString &uploadId) override;
    PluginDiagnostics diagnostics() const override;
    void recheckConnectivity() override;
    void portMappingChanged(const PortMapping &m) override;
    bool hasMap() const override { return true; }              // [maps-1] ed3k_map.cpp
    NetworkMap networkMap() const override;
    Node *node() const { return m_node.get(); }                // tests
    SourceHub *hub() const { return m_hub.get(); }             // tests
    Uploads *uploads() const { return m_uploads.get(); }       // tests
    Publisher *publisher() const { return m_publish.get(); }   // tests
    ShareIndex *share() const { return m_share.get(); }         // tests
    // [ed3k-12] the node list that comes with OctoMX (bootstrap.md 1 source 5): the resource, or the tests' own
    static QByteArray shippedList();
    static std::shared_ptr<Identity> identityIn(const QString &dataDir);   // identity.key there, made when missing
    static inline QByteArray s_shippedForTests;                // non-empty: replaces the resource
    // [ed3k-12] bootstrap.md 1 source 4: an eD2k peer offered by eD2k (mx/ed3k_links.h ed3kjoin)
    void offerEd2kPeer(const QByteArray &userHash, const QHostAddress &ip, quint16 tcpPort);
    int ed2kDials() const { return m_ed2kDials; }              // tests
    int portWanted() const;                                    // ed3k/port, 0 = the number of the eD2k TCP port
    // [ed3k-12] review 2, Low 2: the UDP numbers the other enabled networks of this profile are set to bind
    QSet<int> udpOfOthers() const;
    NodeListFetch *fetcher() const { return m_fetch; }         // tests
    // [ed3k-avail] the counting of the search `id` (running, or the last one that ended); the bound of publishers
    void setPublisherBoundForTests(int n) { m_publisherBound = n; }
    Availability availabilityForTests(quint32 id) const
    {
        const auto s = m_searches.constFind(id);
        return s != m_searches.constEnd() ? s->avail : (m_lastAvailId == id ? m_lastAvail : Availability());
    }
    std::shared_ptr<FileValues> valuesForTests(const QByteArray &root, qint64 size) const
    {
        return m_values.value(root + QByteArray::number(size)).lock();
    }
private:
    // [ed3k-avail] a row per root, raised while records of further publishers come (answers, pages, levels)
    struct Shown { SearchHit hit; Availability::Count count; };
    struct Search {
        SearchQuery q;
        QSet<QByteArray> seen;
        QHash<QByteArray, Shown> shown;
        Availability avail;
        int hits = 0, pages = 0, records = 0;
        bool full = false;   // [search-1]
    };
    // [ed3k-avail] a download's source lookups: `gap` doubles from a minute to 15 (lookups at 0, 1, 3, 7 and 15 min,
    // then every 15), never two within a minute (`last`)
    struct Wanted { QByteArray root; QString name; qint64 next = 0, gap = 0, last = 0; bool running = false; };
    static SearchSource sourceOf(const PeerAddr &p);
    void answerPage(quint32 id, const KadRequestMsg &op, const KadAnswerMsg &a, QuicConn *from, int page);
    void addHits(quint32 id, const KadRequestMsg &op, const KadAnswerMsg &a, const QByteArray &node);
    void finishSearch(quint32 id, qint64 latest);
    void lookForSources(const QString &downloadId);
    void badBlock(const QByteArray &node);
    void loadBad();
    void saveBad() const;
    void tick();
    void useNodesSetting();
    QList<Contact> addedNodes() const;                         // [maps-1] the user's own, also while the network is off
    std::shared_ptr<Identity> loadIdentity();
    PluginContext m_ctx;
    QString m_network;
    std::shared_ptr<Identity> m_identity;
    std::unique_ptr<ShareIndex> m_share;                       // outlives the node
    std::unique_ptr<SourceHub> m_hub;                          // what the sources share; outlives the node
    std::unique_ptr<Node> m_node;
    std::unique_ptr<Publisher> m_publish;
    std::unique_ptr<Uploads> m_uploads;
    QHash<quint32, Search> m_searches;
    int m_publisherBound = Availability::kMaxPublishers;      // [ed3k-avail]
    Availability m_lastAvail;                                  // [ed3k-avail] of the search that ended last (tests)
    quint32 m_lastAvailId = 0;
    QHash<QString, Wanted> m_wanted;                           // download -> root
    QHash<QByteArray, std::weak_ptr<FileValues>> m_values;
    // second audit, 8: the values and size proof of the files used last outlive their sources (a pause, every
    // source gone), so a bad block is still blamed right and the values are not asked for again; newest first
    QList<std::shared_ptr<FileValues>> m_keptValues;
    void keepValues(const std::shared_ptr<FileValues> &f);
    QSet<int> declinedKinds() const;                           // the ed3k/declineKinds setting
    struct Offence { qint64 block = 0, bannedUntil = 0; };     // Unix time of the last bad block, of the ban's end
    QHash<QByteArray, Offence> m_bad;                          // by node ID; kept over a restart
    QList<SharedFile> m_files;
    QTimer m_timer;
    ShownText m_error;
    QString m_lastText;
    int m_port = 0, m_wantedPort = 0;
    void fetchNodeLists();
    NodeListFetch *m_fetch = nullptr;
    QHash<QByteArray, qint64> m_ed2kTried;                     // address -> when (each once in 10 min)
    qint64 m_lastEd2kDial = -1;
    int m_ed2kDials = 0;
    qint64 m_wireDown = 0, m_wireUp = 0, m_fileDown = 0, m_fileUp = 0;
    bool m_started = false;
    mutable qint64 m_wallOffset = 0;                           // [maps-1] ms since 1970 at Node::now() == 0
};

} // namespace mx::ed3k
