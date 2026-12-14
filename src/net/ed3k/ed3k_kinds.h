// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: the record kinds a storing node keeps beside SOURCE and KEYWORD (Protocol.md 10.3 "Every ROUTER stores
// every record kind of version 1"): NOTE and the kinds of the extensions, each checked, bounded, ordered and
// answered as its document says. Owned by RecordStore, whose limits over all targets, totals, signature hooks
// and paging salt they share.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QMap>
#include <QtCore/QSet>
#include <functional>
#include <optional>

#include "ed3k_base.h"
#include "ed3k_wire.h"

namespace mx::ed3k {

class RecordStore;

// ---------------------------------------------------------------- record contents (proto/ed3k.proto)
// What a storing node reads of them; integers as sent (uint64), so a range check sees what a uint32 would cut.
struct HeadRec {                                        // file-set.md 5.2
    QByteArray id, root;
    quint64 seq = 0, size = 0;
    QString name;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct SetRefRec {                                      // file-set.md 6
    QByteArray set;
    quint64 size = 0, setFiles = 0, setSize = 0;
    QString name;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct SealedRec {                                      // hidden-set.md 3
    quint64 seq = 0;
    QByteArray data;
    std::optional<quint64> epoch;                       // subscription.md 8.3: written when present, also at 0
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct GrantRec {                                       // multi-author-set.md 1.1
    QByteArray id;
    quint64 number = 0, required = 0;
    QList<QByteArray> keys;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct SignedGrantRec {
    QByteArray body, key;
    QList<SignatureMsg> sigs;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct CoSigRec {
    quint64 signer = 0;
    QList<SignatureMsg> sigs;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct JointRec {                                       // multi-author-set.md 1.3
    QByteArray head;                                    // a serialised Head, as signed
    std::optional<SignedGrantRec> grant;
    QList<CoSigRec> cosigs;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct CertRec {                                        // multi-author-set.md 3.2
    QByteArray issuer;
    QString name;
    quint64 expires = 0;
    QList<SignatureMsg> sigs;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct PartRec {                                        // multi-author-set.md 3.4
    QByteArray setKey, id, root;
    std::optional<CertRec> cert;
    quint64 seq = 0, size = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct GateRec { QByteArray node, gate; };              // hops.md 4.3
struct GatesRec {
    quint64 issued = 0;
    QList<GateRec> gates;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct AliasRec {                                       // alias.md 1, usenet-post.md 6.1
    QString scheme, name, entry, password;
    QByteArray id, root;
    quint64 rel = 0, size = 0, setFiles = 0, setSize = 0, checked = 0, missing = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct DelegationRec {                                  // name.md 2
    QByteArray key;
    quint64 issued = 0, expires = 0, scope = 0;
    QList<SignatureMsg> sigs;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct NameRec {                                        // name.md 3.2
    QByteArray zone, sub;
    QString label;
    quint64 seq = 0;
    QStringList links;
    std::optional<DelegationRec> delegation;
    QByteArray delegationBytes;                         // as received, for the order of 3.2
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct ClaimRec {                                       // name.md 4.2
    QString name;
    QByteArray zone;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct ProxyAdRec {                                     // proxy.md 9
    QString host;
    quint64 floor = 0, maxSize = 0, quota = 0;
    bool resumable = false;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct ServiceAdRec {                                   // service.md 5.1
    QString svc, info, offer, payUrl;
    quint64 unit = 0, ahead = 0, maxUnits = 0, callsMax = 0, freeUnits = 0, maxBody = 0, load = 0, pay = 0, holdUnits = 0;
    std::optional<quint64> price;                       // optional: CREDIT only with it (Protocol.md 0 presence)
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
// a Record (Protocol.md 10.7) with one content field: expires, then `field` holding `content`
QByteArray recordBody(quint64 expires, int field, const QByteArray &content);

// the grammars the storing node checks
bool validLabelName(QByteArrayView name);              // name.md 1.1: a name of labels, or empty
bool validGlobalLabel(QByteArrayView label);           // name.md 1.1: one label of 3 to 63 bytes
bool validScheme(QByteArrayView scheme);               // alias.md 1
bool validServiceName(QByteArrayView svc);             // service.md 1
// Protocol.md 10.7 signature rules over any input: one per algorithm, none of algorithm 0, Ed25519 verifies
bool signaturesValid(const QList<SignatureMsg> &sigs, QByteArrayView key, QByteArrayView data);

// ---------------------------------------------------------------- the store
class KindStore {
public:
    explicit KindStore(RecordStore &rs) : m_rs(rs) {}
    static bool stores(int kind) { return kind >= int(Kind::Note) && kind <= int(Kind::Svc); }
    static bool isSigned(int kind);                     // a record signature (PROXY and SVC: the ad)
    static bool usesSigner(int kind);                   // Store.signer counts (10.7); ignored for the others
    static qint64 lifetime(int kind);                   // 10.3 "Lifetimes"; MAIL: after the target's first record
    // the connection a Store came on
    struct From { QByteArray id, key; Endpoint ep; };
    // a search or store of one of these kinds at a responsible node; false: Error{MALFORMED}
    bool answer(const KadRequestMsg &m, const From &from, bool over, KadAnswerMsg *a, qint64 nowSec);
    // one record each; `key` the publisher key it is checked and counted under, signer: it came in Store.signer
    StoreResult putSigned(Kind kind, const QByteArray &target, const SignedMsg &s, const QByteArray &key,
                          const Endpoint &from, qint64 nowSec, bool signer = false);
    StoreResult putPeer(Kind kind, const QByteArray &target, const From &from, const PeerRec &p, qint64 nowSec);  // LIVE, SUB
    StoreResult putFriend(const QByteArray &target, const From &from, const QByteArray &sealed, qint64 nowSec);
    StoreResult putMail(const QByteArray &target, const QByteArray &sealed, const Endpoint &from, qint64 nowSec);
    StoreResult putAd(Kind kind, const QByteArray &target, const From &from, const PeerRec &p, const SignedMsg &ad,
                      qint64 nowSec);                   // PROXY, SVC
    void find(Kind kind, const QByteArray &target, quint32 offset, KadAnswerMsg *a, qint64 nowSec) const;
    // ANON records of a target in `anon`, paged after the SOURCE records already in `a` (10.3 "Paging")
    void findAnon(const QByteArray &target, quint32 offset, KadAnswerMsg *a, qint64 nowSec, bool alone = false) const;
    bool spill(const QByteArray &target, int kind, qint64 nowSec) const;
    void expire(qint64 nowSec);
    void rePage();                                      // the paging salt changed
    int held(Kind kind, const QByteArray &target) const;                         // tests
    QSet<QByteArray> heldKeysForTests(Kind kind, const QByteArray &target) const;
    QByteArray siteForTests(Kind kind, const QByteArray &target, const QByteArray &id = {}) const;   // of a held record
    int sites(Kind kind, const QByteArray &target, const QByteArray &group, qint64 nowSec) const;   // tests
    int refusedSites(Kind kind, const QByteArray &target, const QByteArray &group) const;          // tests
    int refusedZones(Kind kind, const QByteArray &target) const;                                   // tests
    qint64 heldBytesForTests() const;                   // counted afresh: targets, records, remembered sites
    int quotaHeldForTests() const;                      // items kept for the quota only
    // per target (initial values of the documents)
    int notesPerTarget = 64, peersPerTarget = 10000, partsPerTarget = 1024, friendsPerTarget = 32, anonPerTarget = 64,
        groupsPerTarget = 64, mailPerTarget = 4096, adsPerTarget = 64, refusedPerTarget = 64;
    // over all targets (ip-diversity 2.4): HEAD and HIDDEN together, GATE, NAME, MAIL
    int headsPerHost = 1024, headsPerSite = 4096, gatesPerHost = 64, gatesPerSite = 256, namesPerHost = 1024,
        namesPerSite = 4096, mailPerHost = 4096, mailPerSite = 16384,
        proxiesPerHost = 64, proxiesPerSite = 256;              // proxy.md 9, ip-diversity 2.4 (spec 334c62b)
private:
    struct Item {
        SignedMsg s;                                    // a signed record, or the ad of PROXY and SVC
        PeerRec p;                                      // LIVE, SUB, PROXY, SVC
        QByteArray data;                                // FRIEND, MAIL: the sealed bytes
        QByteArray key;                                 // publisher key; node ID for the kinds bound to the connection
        QByteArray group;                               // MEMBER set, ALIAS root, CLAIM zone
        QByteArray host, site, page;
        QByteArray tie, same;                           // the kind's order: lower `tie` wins; NAME: `same` content
        quint64 rank = 0, seq = 0;
        qint64 expires = 0, end = 0, stored = 0, first = 0;    // record's expires, deletion, last and first store
        bool exempt = false;
        bool viaSigner = false;                         // stored from a Store with signer (10.7)
        bool quotaOnly = false;                         // expired, kept for 10.8 only: no body, counted at its size
        int bytes = 0;
    };
    struct Refused { QMap<QByteArray, qint64> sites; QSet<QByteArray> keys; qint64 since = 0; };
    struct Bucket {
        QMap<QByteArray, Item> items;                   // by publisher (and group); one per target: by ""; MAIL: H(bytes)
        QMap<QByteArray, int> hosts, sites;             // items per host and site under the target
        QMap<QByteArray, QMap<QByteArray, qint64>> groupSites;     // group -> site -> until (sites of STORED stores)
        QMap<QByteArray, Refused> refused;              // CLAIM: zones answered FULL
        qint64 siteBytes = 0;                           // what groupSites and refused take, in the store's bytes
        QList<QByteArray> arrival;                      // MAIL: order of arrival
        quint64 epoch = 0;
    };
    static QByteArray bucketKey(int kind, const QByteArray &target) { return char(kind) + target; }
    static int itemBytes(const Item &e);
    static bool newer(int kind, const Item &n, const Item &h);
    // 10.7: a direct Store of a record matching one held from a Store with signer (same publisher, equal expires or
    // bytes) is STORED: the held record takes this Store's host and site (fourth fix round, 3: every kind)
    static bool corroborates(int kind, const Item &held, const Item &n, bool signer);
    static Item corroborated(const Item &held, const Item &n);
    int overall(int kind) const;                        // the class of a limit over all targets, -1 none
    bool overAll(int kind, const Item &e, bool hostHeld, bool siteHeld) const;
    bool busy(bool fresh, qint64 goes, qint64 bytes, bool newBucket) const;
    static qint64 siteBytesOf(const Bucket &b);         // the remembered sites (groupSites, refused) of a target
    void charge(Bucket &b);                             // their bytes into the store's, after a change
    void trimRefused(Bucket &b, const QByteArray &keep) const;   // refusedPerTarget at most; `keep` stays
    bool roomForSite() const;                           // a further remembered site within the store's bytes
    StoreResult verify(const QByteArray &host, const std::function<bool()> &valid);
    void add(const QByteArray &bk, Bucket &b, const QByteArray &id, const Item &e);
    void drop(Bucket &b, int kind, const QByteArray &id);
    void full(int kind, const QByteArray &target, qint64 nowSec);   // spill for the kind's lifetime
    int siteCount(const Bucket &b, const QByteArray &group, qint64 t) const;
    bool bind(PeerRec *p, const Endpoint &remote) const;
    Item fromStore(const Endpoint &from, qint64 t) const;
    QByteArray pageOf(int kind, const Item &e) const;
    StoreResult placeOne(int kind, const QByteArray &target, Item e, bool signer, const QList<std::function<bool()>> &sigs);
    StoreResult placeOwn(int kind, const QByteArray &target, const QByteArray &id, Item e, bool ordered,
                         const QList<std::function<bool()>> &sigs, bool signer = false);
    StoreResult placeShared(int kind, const QByteArray &target, Item e, bool signer, const QList<std::function<bool()>> &sigs);
    void findGroups(int kind, const Bucket &b, quint32 offset, KadAnswerMsg *a, qint64 t) const;
    RecordStore &m_rs;
    QHash<QByteArray, Bucket> m_buckets;                // kind || target
    QHash<QByteArray, qint64> m_full;                   // kind || target -> end of the lifetime of a record answered FULL
    QHash<QByteArray, int> m_allHost[5], m_allSite[5];  // the limits over all targets, by overall()
};

} // namespace mx::ed3k
