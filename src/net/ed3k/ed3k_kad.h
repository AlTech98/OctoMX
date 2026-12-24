// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: node discovery and lookups (Protocol.md 10, extensions/ip-diversity.md), and the records an index
// node keeps for others (11): sources and keyword records.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QMap>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>
#include <QtNetwork/QNetworkInterface>
#include <functional>
#include <memory>

#include "ed3k_node.h"

namespace mx::ed3k {

// [ed3k-12] review 2, Low 3: the key the node list built into OctoMX is signed with (src/net/ed3k/res/nodes.ed3knod,
// field 2): the key of the list eMuleQt publishes with its releases (data/config/nodes.ed3knod of eMuleQt 0.8.17,
// commit 6a60a44; NOTICE). The release check (ed3k_nodelist_check, tools/release/refresh-ed3k-nodes.sh) and the test
// of the built-in list refuse a list signed by another key. A new signer is a decision: change it here
inline constexpr char kShippedListKeyHex[] = "65e15febf972d61a04dad5f9d5934493de5e7686d258ea20d730688ee03029ff";

// Counts of hosts, sites and blocks in a set of contacts.
class Diversity {
public:
    Diversity(int host, int site, int block, bool named) : m_max{host, site, block}, m_named(named) {}
    bool fits(const Endpoint &e) const;
    void add(const Endpoint &e);
    bool take(const Endpoint &e) { const bool ok = fits(e); if (ok) add(e); return ok; }
private:
    int m_max[3];
    bool m_named;
    QHash<QByteArray, int> m_n;
};

class KindStore;                                               // ed3k_kinds.h

// What a storing node holds, a Kad router for the targets in its zone (10.3) or an index node for every target (11).
// Sources and keyword records here, the other kinds of version 1 in kinds(); everything is bounded: per target
// (10.8, ip-diversity 2.4), per publisher host and site over all targets (11), and as a whole in records and
// bytes (BUSY).
class RecordStore {
public:
    explicit RecordStore(bool named);
    ~RecordStore();
    KindStore *kinds() { return m_kinds.get(); }               // NOTE and the kinds of the extensions
    StoreResult putSource(const QByteArray &target, const QByteArray &id, const PeerRec &p, const QString &name,
                          const Endpoint &from, qint64 nowSec);
    // signer: the Store named the key in `signer`, it is not the connection's (10.8)
    StoreResult putKeyword(const QByteArray &target, int level, const SignedMsg &s, const QByteArray &key,
                           const Endpoint &from, qint64 nowSec, bool signer = false);
    void findSources(const QByteArray &target, quint32 offset, KadAnswerMsg *a, qint64 nowSec) const;
    // *examined: the records looked at (third audit, N3: a search's cost, matching or not)
    void findFiles(const QByteArray &target, const QueryMsg &q, KadAnswerMsg *a, qint64 nowSec, qint64 *examined = nullptr) const;
    // 10.8: files under a keyword target in percent of the level size; FULL answered within the record lifetime
    quint32 load(const QByteArray &target) const;
    bool spill(const QByteArray &target, int kind, qint64 nowSec) const;
    void expire(qint64 nowSec);                                 // also replaces the paging salt every 24 h
    int files() const;
    int sources() const;
    int records() const { return m_records; }                   // records kept for the quota only included
    int quotaHeld() const;                                     // of them, kept for the quota only (tests)
    qint64 bytes() const { return m_bytes; }                   // what the records take in the heap
    int verified() const { return m_verified; }                // signature checks made (tests)
    // asked before each signature check (the publisher's host); false: the record is answered BUSY
    std::function<bool(const QByteArray &host)> mayVerify;
    std::function<void(const QByteArray &host)> badSignature;   // a record whose signature did not hold
    void setPageSaltForTests(const QByteArray &s) { newPageSalt(s); }
    QSet<QByteArray> keptKeysForTests(const QByteArray &target, const QByteArray &root) const
    {
        QSet<QByteArray> k;
        for (const Entry &e : m_files.value(target).byRoot.value(root)) k.insert(e.key);
        return k;
    }
    // 11 "Limits over all targets": records held per publisher host and site, over all targets and kinds
    // (beyond: REJECTED, the node has room); and all records together, in number and bytes (beyond: BUSY).
    // Local policy; an index node takes wider ones than a router.
    int maxPerHost = 20000, maxPerSite = 50000, maxRecords = 1000000;
    qint64 maxBytes = qint64(1) << 30;
    int siteShare = 16;                                        // overShare(): a site's part of the room left, 0 none
    // per target (10.8): the level size, files of one publisher key and site under a keyword, sources of a file
    int levelSize = 100000, filesPerKey = 1000, filesPerSite = 2000, sourcesPerFile = 10000;
private:
    friend class KindStore;                                    // shares the limits, totals, hooks and salt
    struct Source { PeerRec p; QString name; QByteArray host, site, page; qint64 expires = 0; int bytes = 0; };
    // words: the name's words, extension and the codec normalised, worked out once when stored (a search compares, never normalises)
    // viaSigner: stored from a Store with signer (10.7: a direct Store of it later credits its site)
    // quotaOnly: expired, kept only for 10.8 (third audit, N2): no body, words or signature, counted in no total
    struct Entry { SignedMsg s; RecordMsg rec; QByteArray key, host, site, page; QStringList words; QString ext, codec; qint64 stored = 0; int bytes = 0; bool viaSigner = false, quotaOnly = false; };
    // per target maps are QMap: a node per entry; a QHash takes room for dozens of entries with the first one,
    // and most targets hold a few records (measured: 16 KiB per source target with QHash)
    struct Sources { QMap<QByteArray, Source> byNode; QMap<QByteArray, int> hosts, sites; };
    // per file at most 3 records; a file counts for a key and a site while a kept record of it has them
    // heldOnly: files whose records all expired, kept for the quota only; they count for a key and a site, not for
    // the level's files (FULL) nor for `load` (fourth fix round, 5); counted again by expire()
    struct Keyword { QMap<QByteArray, QList<Entry>> byRoot; QMap<QByteArray, int> keyFiles, siteFiles; int heldOnly = 0; };
    bool exempt(const Endpoint &from) const { return m_named && isPrivate(from); }
    static int sourceBytes(const Source &s);
    static int entryBytes(const Entry &e);
    static constexpr int kTargetBytes = 420;                   // a target's own maps and its slot
    void count(const QByteArray &host, const QByteArray &site, int bytes, int d);
    // second audit, 6: a site holding records may add one only while it holds less than a 16th (siteShare) of the room left,
    // in records and bytes; so n sites take at most n/(16+n) of the node, and a few never lock others out
    bool overShare(const QByteArray &site, int bytes) const;
    void account(Keyword &k, const QList<Entry> &held, int d);
    void toQuota(Entry &e);                                    // expired, kept for the quota only (third audit, N2)
    QByteArray page(QByteArrayView a, QByteArrayView b = {}) const;
    // 10.8 (spec 334c62b): the rank of a site among the 3 kept records of a file, set, root or zone; lowest kept
    QByteArray keepRank(QByteArrayView target, QByteArrayView group, QByteArrayView site) const;
    void newPageSalt(const QByteArray &salt);
    QHash<QByteArray, Sources> m_sources;                      // target -> node ID
    QHash<QByteArray, Keyword> m_files;                        // target -> root
    QHash<QByteArray, qint64> m_fullUntil;                     // target -> end of the lifetime of a record answered FULL
    QHash<QByteArray, int> m_perHost, m_perSite;
    QHash<QByteArray, qint64> m_siteBytes;                     // bytes held per publisher site
    QByteArray m_pageSalt;                                     // paging order (10.3), replaced every 24 h
    qint64 m_pageSaltAt = 0;
    int m_records = 0, m_verified = 0;
    qint64 m_bytes = 0;
    bool m_named;
    std::unique_ptr<KindStore> m_kinds;
};


class Lookup;

class Kad : public QObject {
    Q_OBJECT
public:
    explicit Kad(Node *n);
    ~Kad() override;
    void start();
    void stop();                                               // [hot-603] its lookups end without calling back
    void load(const QString &file) { m_file = file; }          // saved contacts; read at start()
    void save() const;

    // nodes the user named or a list held: candidates for the first contact
    void addSeed(const Contact &c, bool keep);
    void removeSeed(const QByteArray &id);
    void forgetKept() { m_kept.clear(); }
    QList<Contact> keptSeeds() const { return m_kept; }
    // the nodes of a signed node list file (bootstrap.md 2); false = not one, or of another network. [ed3k-12] key:
    // the signer a source names (empty: the key in the file, a list the user opened or the shipped one); created:
    // when the list was made (seconds since 1970)
    static bool readNodeList(const QByteArray &data, const QString &network, QList<Contact> *nodes,
                             const QByteArray &key = QByteArray(), qint64 *created = nullptr);
    // the same, as candidates for the first contact; -1 = not a list, else the nodes taken from it
    int importNodeList(const QByteArray &data);
    // [ed3k-12] bootstrap.md 1 source 5: the list that comes with OctoMX. Checked as a list the user opened, never
    // refused for its age; used once where lists would be fetched (every candidate of sources 1 to 4 dialled, or
    // 60 s after start) and again at each rejoin (4.1)
    void setShippedList(const QByteArray &data) { m_shipped = data; }
    bool shippedUsed() const { return m_shippedUsed; }
    // [ed3k-12] bootstrap.md 1 source 6: fetching allowed (the user accepted a source); fetchNodeLists() asks for it
    // when the table still holds < 10 contacts at the check after the shipped list, at most once per 6 h
    void setFetchAllowed(bool on) { m_fetchOn = on; }
    // a fetched list, signed by the source's key, at most maxAgeDays old (0: any age); -1 refused, else nodes taken
    int importFetched(const QByteArray &data, const QByteArray &key, int maxAgeDays);
    int fetchesForTests() const { return m_fetches; }
    int seedsForTests() const { return int(m_seeds.size()); }
    int useShippedForTests() { return useShipped(); }
    QList<Contact> seedListForTests() const { return m_seeds; }
    // [ed3k-12] bootstrap.md 1 source 4: an eD2k peer whose derived user hash gave obfId, dialled at the number of
    // its eD2k TCP port. A ROUTER (nat = 1) enters the table as any dialled one; another is asked once, like a LAN
    // peer, for its routing ID with every bit flipped, and the nodes it names become candidates
    void dialEd2kPeer(const QByteArray &obfId, const Endpoint &ep);
    int ed2kAsked() const { return m_ed2kAsked; }
    void startedAgoForTests(qint64 ms) { m_startedAt -= ms; }

    int contacts() const;                                      // routers in the table
    int seedDials() const { return m_seedDials; }              // [ed3k-12] first-contact candidates dialled since the start
    QList<Contact> indexNodes() const;                         // connected ones
    bool canStore() const;

    // stored: answers STORED or OLDER; judged: answers other than all BUSY or DECLINED (10.3 "Publisher", 10.4)
    // judged: responsible nodes that answered other than BUSY or DECLINED; declined: those of the others that
    // answered DECLINED for a record (10.4 "Deadline", 10.8 "Publisher": 4 of them settle a store like an answer)
    struct Result {
        QList<Contact> closest;
        int stored = 0, refused = 0, judged = 0, declined = 0;
        int full = 0;                                          // [maps-1] responsible nodes that took nothing and said FULL
        bool anyResponsible = false;
        bool settled() const { return judged > 0 || declined >= 4; }
    };
    // One lookup carrying a request. each = every answer of a responsible node.
    using Each = std::function<void(const KadAnswerMsg &a, QuicConn *from)>;
    using Done = std::function<void(const Result &r)>;
    // withIndex: the index node logged in to is asked beside the walk (11)
    void lookup(const KadRequestMsg &op, const Each &each, const Done &done, bool withIndex = true);

    void answer(Exchange *x, QuicConn *c, const KadRequestMsg &m);
    void onSession(QuicConn *c, const HelloMsg &h);
    // 10.2 "Own network down": a connection of ours completed, or a datagram unmasked, from an acceptable address
    void heard();
    bool offline() const { return m_offline; }
    // an attempt at a contact failed (a failed dial or an answer counting as one); a KadAnswer that counts no
    // failed attempt; both counted per contact as 10.2 says
    void failed(const Contact &c);
    void worked(const QByteArray &id);
    int failures(const QByteArray &id) const;                  // tests
    QByteArray ownRoutingForTests() const { return ownRouting(); }
    void insertForTests(const Contact &c) { insert(c, false); }
    void removeForTests(const QByteArray &id)
    {
        for (int i = int(m_table.size()) - 1; i >= 0; --i)
            if (m_table[i].c.id == id) remove(i, false);
    }
    QList<Contact> tableForTests() const;                      // in the table's order (of insertion)
    qint64 verifiedForTests(const QByteArray &id) const;
    qint64 dueInForTests(const QByteArray &id) const;          // ms until it is asked again (-1: not in the table)
    bool dialledInForTests(const QByteArray &id) const;       // when its last KadAnswer came, -1 not in the table
    void ageForTests(qint64 ms);                               // every contact verified this much earlier
    void maintainForTests() { maintain(); }
    // 9.2, 10.2: the host's interface addresses, looked at every 30 s (tests set their own)
    std::function<QList<QHostAddress>()> localAddresses;
    // [ed3k-avail] whether the addresses of an interface count for the local signal (9.2, 10.2)
    static bool countsAsLocal(QNetworkInterface::InterfaceFlags f, QNetworkInterface::InterfaceType type);
    // [ed3k-avail] tests: changes an answer before it is sent (a storing node that lies: a bad signature, `sites`)
    std::function<void(const KadRequestMsg &, KadAnswerMsg *)> answerHookForTests;
    qint64 nextFirstContactInForTests() const { return m_nextSeeds - Node::now(); }
    void setPassiveForTests() { m_passive = true; }          // no lookups or dials of its own
    std::function<void(const QByteArray &id)> dialHookForTests;   // [ed3k-614d] every node a first contact or redial dials
    int requestsAnswered() const { return m_answered; }
    // a clock that runs on while the computer sleeps, unlike Node::now() (10.2 "resume from sleep")
    static qint64 awakeNow();
    static inline qint64 s_sleepForTests = 0;                 // ms added to awakeNow(): a sleep that never happened
    int refreshes() const { return m_refreshes; }             // contacts asked again (10.2 maintenance)
    int bucketRefreshes() const { return m_bucketRefreshes; } // lookups for a bucket no lookup touched (10.2)
    int maintenanceRoundsForTests() const { return m_refreshSoon; }   // refreshSoon() calls
    void ownAddressChanged();
    // routers for somebody's reach test (9.3 step 2): in random order, not the asker, none connected to it
    // as far as we know
    QList<PeerAddr> probersFor(const QByteArray &asker, int n) const;
    RecordStore *records() { return m_store.get(); }
    // 10.3 "Responsibility": an index node for every target; a ROUTER open now when it knows fewer than K
    // contacts closer to the target than its own routing ID
    bool responsibleFor(const QByteArray &target) const;
    // what a storing node answers at most, so carrying others' queries stays within a router's means (local
    // policy, 10.3): requests per source host and minute, per host and kind; records offered per host and
    // minute (each may cost a signature check); signature checks per minute in all; answers per minute
    int maxPerHost = 600, maxPerKind = 300, maxAnswers = 12000, maxRecordsPerHost = 600, maxVerifies = 3000;
    int maxRecordsInAll = 30000;                                // records offered a minute by all hosts (each parsed)
    // requests a minute from one site (an IPv4 /24, an IPv6 /48), counted for those its hosts may still send:
    // -1 is 4 hosts' worth. An honest node sends a router a few requests a minute (one per lookup that reaches
    // it, one an hour to keep it in the table), well below the 600 of a host, so a site of many honest nodes
    // (a campus, a carrier NAT) stays under 2,400; a site has to run 4 hosts at their full limit to reach it,
    // and its hosts then cost the node no more than 4 hosts do (review of ce6f946)
    int maxRequestsPerSite = -1;
    int requestsPerSite() const;
    int maxVerifiesPerHost = -1;                                // -1: an eighth of maxVerifies, at least 50
    int verifiesPerHost() const { return maxVerifiesPerHost >= 0 ? maxVerifiesPerHost : qMax(50, maxVerifies / 8); }
    // of each bound over all hosts a host has an eighth of the answers, a site (an IPv4 /24, an IPv6 /48) a
    // quarter of everything, and never less than two hosts: no host and no site fills a bound for the others
    // (second fix round, N1 and N4; third, L4). Local policy, as all these bounds (10.3)
    static constexpr int kSiteShare = 4, kHostShare = 8, kSiteHosts = 2;
    // third audit, N1: of the answers, their bytes and the signature checks over all hosts the last quarter is
    // kept for light hosts, those under a 64th of the bound up to now this minute; one site takes at most a quarter
    // of that reserve. So hosts at their eighth fill three quarters (6 hosts, not 8), and to shut out a light user
    // as well takes 6 heavy hosts in 3 sites and then the reserve in 4 more sites
    static constexpr int kReserve = 4, kLight = 64;
    // third audit, N3: records a keyword search of a host may look at a minute; -1: the default, 1,000,000
    // (10,000,000 for an index node). Review of 0862668, M-2: the same shape as the other budgets: all hosts 8 times
    // a host's, a site a quarter of that (at least 2 hosts' worth), and the last quarter kept for light hosts (under
    // a 64th of all up to now this minute), one site taking at most a quarter of that reserve
    qint64 maxScanPerHost = -1;
    qint64 scanPerHost() const { return maxScanPerHost >= 0 ? maxScanPerHost : (m_node->options().indexNode ? 10000000 : 1000000); }
    qint64 scanAll() const { return scanPerHost() * kHostShare; }
    qint64 scanPerSite() const { return qMax(kSiteHosts * scanPerHost(), scanAll() / kSiteShare); }
    int answersPerHost() const { return qMax(1, maxAnswers / kHostShare); }
    int answersPerSite() const { return qMax(kSiteHosts * answersPerHost(), maxAnswers / kSiteShare); }
    int recordsPerSite() const { return qMax(kSiteHosts * maxRecordsPerHost, maxRecordsInAll / kSiteShare); }
    int verifiesPerSite() const { return qMax(kSiteHosts * verifiesPerHost(), maxVerifies / kSiteShare); }
    qint64 storesBlockedFor(const QByteArray &host, const QByteArray &node) const;   // ms refused yet (bad signatures)
    // bytes of record answers (searches and stores) a minute, in all and per host: by default a part of the
    // user's upload limit (`upLimit`, bytes/s, 0 = none) and a modest amount without one; answers with
    // contacts only (routing) are never refused for it. -1: the default
    qint64 maxAnswerBytes = -1, maxAnswerBytesPerHost = -1;
    std::function<int()> upLimit;
    qint64 answerBytesPerMinute() const;
    qint64 answerBytesPerHost() const;
    qint64 answerBytesPerSite() const { return qMax(kSiteHosts * answerBytesPerHost(), answerBytesPerMinute() / kSiteShare); }
    qint64 answeredBytes() const { return m_loadBytes; }      // in the last minute
    // [maps-1] the table as the map shows it: place is the first 8 bytes of the contact's distance from the own routing
    // ID the table is ordered by; checked: when its Hello or its last KadAnswer came (Node::now); due: 60 min ago or more
    struct TableRow { Contact c; QByteArray place; int fails = 0; qint64 checked = 0; bool due = false; };
    QList<TableRow> tableRows() const;
    int answersLastMinute() const;
    int answersCounted() const { return int(m_load.size()); }   // in the last minute (tests)
    qint64 answeredBytesTo(const Endpoint &e) const;           // to its host in the last minute, BUSY answers too (tests)
signals:
    void changed();
    void fetchNodeLists();                                     // [ed3k-12] bootstrap.md 1 source 6: time to fetch
private:
    friend class Lookup;
    int takeList(QList<Contact> l);                            // bootstrap.md 4: <= 50 of a list, as candidates
    int useShipped();
    bool firstSourcesTried(qint64 t) const;                    // bootstrap.md 1: the point where lists would be fetched
    bool allDialled() const;                                   // every candidate dialled and answered or failed
    QByteArray m_shipped;
    QList<QList<Contact>> m_fetched;                           // the lists of the last fetch (for a rejoin, 4.1)
    QSet<QByteArray> m_dialled;                                // candidates dialled (node IDs)
    QList<QPointer<QuicConn>> m_ed2kConns;                     // dials of eD2k peers whose Hello has not come yet
    void askLikeLanPeer(QuicConn *c, const HelloMsg &h);
    int m_ed2kAsked = 0;
    qint64 m_startedAt = 0, m_shippedAt = 0, m_lastFetch = -1;
    int m_seedPending = 0, m_fetches = 0;
    bool m_shippedUsed = false, m_fetchOn = false;
    // spread: once due (60 min after it was verified) a contact is asked again after a random 0 to 60 min (10.2,
    // spec 334c62b)
    struct Entry { Contact c; int fails = 0; qint64 verified = 0, failedAt = 0, spread = 0; bool dialledIn = false, held = false;
                   qint64 checked = 0; };                     // [maps-1] verified is also moved to plan the next check
    static qint64 randomSpread();
    void verifyDialIn(QuicConn *c);                            // 10.2: our own connection to one that dialled in
    QHash<QByteArray, qint64> m_verifyIn;                      // node ID -> when its verification dial began
    QByteArray ownRouting() const;
    QByteArray routing(const Contact &c) const { return routingId(c.id, c.ep, m_node->named()); }
    void insert(const Contact &c, bool dialledIn);
    bool fits(const Contact &c, bool dialledIn, const QByteArray &own) const;   // bucket, dialled-in and diversity limits
    void routingMaybeChanged();                                // 10.2: re-bucketed under a new own routing ID
    void remove(int i, bool reseed = true);
    void refreshSoon();                                        // every bucket and contact within 5 min
    void checkLocalAddresses(qint64 t);                        // a new local address: a local network signal
    // 10.2 per bucket (third audit, round 2 item): when a lookup last touched each bucket, and its spread
    QHash<int, QPair<qint64, qint64>> m_bucketTouched;
    int m_bucketRefreshes = 0, m_refreshSoon = 0;
    QSet<int> m_bucketsHeld;                                    // [ed3k-avail] buckets that ever held a contact (10.2)
    qint64 m_addrCheckedAt = 0;
    QSet<QHostAddress> m_local4, m_local6;
    QList<Contact> closest(const QByteArray &target, int n) const;
    void maintain();
    void firstContact();
    Node *m_node;
    QList<Entry> m_table;
    QList<Contact> m_seeds, m_kept;
    Endpoint m_firstObserved;
    QByteArray m_routing;                                      // the own routing ID the table is ordered by
    QHash<QByteArray, qint64> m_removedHosts;                  // host -> until: no other node ID from there
    QHash<QByteArray, QByteArray> m_removedIds;
    std::unique_ptr<RecordStore> m_store;
    RateCounter m_rate;                                        // requests per source host, and per host and kind
    QList<QPair<qint64, qint64>> m_load;                       // answers of the last minute: time, bytes
    qint64 m_loadBytes = 0;                                    // their sum
    QHash<QByteArray, qint64> m_blocked;                       // host + node ID -> until: stores refused (bad signatures)
    // review of 0862668, Low 3: a host whose stores failed the signature check 3 times in a minute, under any node
    // IDs, has a 16th of a host's checks (at least 3 a minute) for 10 min: host -> until
    QHash<QByteArray, qint64> m_badHosts;
    QByteArray m_asker;                                        // node ID of the request being answered
    QTimer m_timer;
    QString m_file;
    qint64 m_nextSelf = 0, m_nextSeeds = 0, m_nextSave = 0;
    // bootstrap.md 4.1: a table that held contacts and is empty again; the wait of the next rejoin (0: the first)
    bool m_everLinked = false, m_rejoining = false;
    int m_seedDials = 0;                                       // [ed3k-12] first-contact candidates dialled (Connection Test)
    qint64 m_rejoinWait = 0;
    qint64 m_redialAt = 0, m_redialWait = 0;                  // [ed3k-614d] spec 11 "Redial" (0: none due; 30 s)
    QSet<QByteArray> m_keptIndex;                              // [ed3k-614d] kept nodes seen as index nodes
    qint64 m_heard = 0, m_quietFrom = 0, m_lastTick = 0;      // m_lastTick on awakeNow()        // 10.2: last sign of a working network, silence counted from
    QSet<QByteArray> m_failedSites;                            // sites of failed attempts since then
    int m_selfLookups = 0, m_answered = 0, m_refreshes = 0;
    bool m_running = false, m_offline = false, m_passive = false;
    bool m_ended = false;                                      // [hot-603] stopped: lookups neither run nor start
};

// The walk of 10.4
class Lookup : public QObject {
    Q_OBJECT
public:
    Lookup(Kad *k, const KadRequestMsg &op, const Kad::Each &each, const Kad::Done &done, bool withIndex);
    void abandon();                                            // [hot-603] ended without calling back (Kad::stop)
private:
    enum State { New, Asked, Answered, Failed };
    // router: its Hello on the connection asked said ROUTER and nat = 1
    struct Cand { Contact c; QByteArray dist; State state = New; bool responsible = false, index = false, router = false; QList<quint64> results; bool stored = false, judged = false, declined = false; };
    void add(const Contact &c, bool index = false);
    QList<int> closestSet() const;
    int nextAllowed(const QList<int> &set, bool onlyCloser) const;
    void step();
    void ask(int i);
    void answered(int i, int type, const QByteArray &body, QuicConn *c);
    void finish();
    Kad *m_kad;
    Node *m_node;
    KadRequestMsg m_op;
    Kad::Each m_each;
    Kad::Done m_done;
    QList<Cand> m_c;
    int m_r, m_m, m_pending = 0;
    bool m_over = false;
};

} // namespace mx::ed3k
