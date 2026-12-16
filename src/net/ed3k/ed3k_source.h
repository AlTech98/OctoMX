// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: one peer as a source of one file (Protocol.md 12, the downloader's side). The engine gets only
// bytes that were verified: a 256 KiB block is checked against the file's root before any of it is
// handed on, so a bad block has a known sender.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QMap>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>
#include <memory>

#include "ed3k_node.h"
#include "mx/plugin.h"

namespace mx::ed3k {

class Ed3kSource;

// Verified hash values of one file under one size, shared by its sources.
struct FileValues {
    QByteArray root;
    qint64 size = 0;
    QHash<qint64, QByteArray> cv;                    // block -> value
    QSet<QByteArray> valuesFrom;                     // node IDs whose values are in cv
    // [small-611] whose values cv holds, for the log: first block -> (end, node ID), ranges apart; a later answer
    // replaces the values it covers, so it takes their blocks over (noteValues)
    QMap<qint64, std::pair<qint64, QByteArray>> cvFrom;
    void noteValues(qint64 first, qint64 count, const QByteArray &node);
    QByteArray valuesOf(qint64 block) const;         // the node whose value of `block` is in cv; empty: not known
    bool sizeProven = false;                         // the final block passed under this size (12.3)
    QByteArray lastBlock;                            // that final block, fetched first, until the engine takes it
    // fifth fix round (12.3): one source fetches block n-1 at a time (another after 30 s or when it goes); the
    // first time a source with a slot was held back for the proof (never restarted: the wait ends 20 s after it)
    Ed3kSource *finalBy = nullptr;
    qint64 finalSince = 0, heldSince = 0;
    QSet<Ed3kSource *> sources;                      // every source of this file
    // verified bytes of this download already on disk (a resumed download), empty when not there; whether block
    // n-1 is there (-1: not looked yet)
    std::function<QByteArray(qint64 offset, qint64 length)> fromDisk;
    int finalOnDisk = -1;
    qint64 finalPartSince = 0;                       // third audit, L1: when the final part's values were first awaited
};

// What the sources of all downloads share (Protocol.md 12, 12.3 to 12.5):
// - who is not used as a source of which file, for 4 h, kept when the engine lets the source go and over a
//   restart (wall clock, in <dataDir>/avoid.txt);
// - one file stream per uploader: of several downloads at one uploader one talks to it at a time, the
//   others wait for their turn;
// - the uploaders we are queued at, so a SlotOffer finds the download it is for;
// - the ratio rule of 12: below 20 KiB/s of upload limit, at most 3, 4 or 5 times that down.
class SourceHub : public QObject {
    Q_OBJECT
public:
    explicit SourceHub(const QString &dataDir, QObject *parent = nullptr);
    bool avoided(const QByteArray &root, const QByteArray &node) const;
    void avoid(const QByteArray &root, const QByteArray &node, qint64 seconds = 4 * 3600);
    bool takeTurn(const QByteArray &node, Ed3kSource *s);     // true: s may open its stream now
    void leaveTurn(const QByteArray &node, Ed3kSource *s);    // the next one waiting gets it
    Ed3kSource *turnOf(const QByteArray &node) const;
    // another download waits for this uploader and wants ranges of it (not one that gave its turn away idle)
    bool othersWant(const QByteArray &node, const Ed3kSource *self) const;
    qint64 othersAskedSince(const QByteArray &node, const Ed3kSource *self) const;   // the longest waiting with ranges, 0: none
    void slotChanged(const QByteArray &node);                 // the holder got or lost its slot, or the turn moved
    void queuedAt(const QByteArray &node);
    void slotOffer(Exchange *x, QuicConn *c, const QByteArray &body);
    // an offer no source can take yet, for a download that wants the file: kept until a source opens for it
    std::function<QString(const QByteArray &root)> wantedBy;   // root -> download ID; empty: none wants it
    std::function<PeerAddr()> ownAddr;                         // our relays go in the FileRequest that answers an offer
    bool takeParked(const QByteArray &node, const QByteArray &root, Exchange **x, QuicConn **c);
    // the engine let a source go and will not open it soon: an offer of that uploader for that file is
    // answered NOT_FOUND at once. Until the download looks for sources again (paused or removed), or until
    // the engine opens that source again (it left a long queue, Auto Enter Queue; the user banned or removed it)
    enum Refusal { UntilResumed, UntilOpened };
    void refuse(const QByteArray &node, const QByteArray &root, Refusal until);
    void allow(const QByteArray &node, const QByteArray &root) { m_refused.remove(root + node); }
    void allowRoot(const QByteArray &root);                    // those until resumed
    // how much of `want` file bytes may come in now under the ratio rule: room asks, use takes
    qint64 ratioRoom(qint64 want, RateLimiter *limiter);
    void ratioUse(qint64 n, RateLimiter *limiter);
    qint64 ratioGrant(qint64 want, RateLimiter *limiter) { const qint64 n = ratioRoom(want, limiter); ratioUse(n, limiter); return n; }
    static qint64 ratioLimit(int uploadLimit);                // bytes/s, 0 = none
    static qint64 unixNow();
    static inline qint64 s_clockShift = 0;                    // tests: seconds added to the wall clock
signals:
    void offerWaits(const QString &downloadId, const mx::ed3k::PeerAddr &uploader);   // a source is wanted for it
private:
    struct Parked { QPointer<Exchange> x; QPointer<QuicConn> c; QByteArray root; };
    void save() const;
    QString m_path;
    QHash<QByteArray, qint64> m_avoid;                        // root + node ID -> until (Unix seconds)
    QHash<QByteArray, QList<QPointer<Ed3kSource>>> m_turns;  // node ID -> the source talking first, then the waiting
    QHash<QByteArray, qint64> m_queued;                       // node ID -> until (Node::now)
    QHash<QByteArray, Parked> m_parked;                       // node ID -> an offer waiting for a source
    QHash<QByteArray, Refusal> m_refused;                     // root + node ID -> until when
    QSet<QByteArray> m_slotNews;                              // nodes whose waiting downloads are told soon
    qint64 m_tokens = 0, m_tokensAt = 0;
};

class Ed3kSource : public RangeSource {
    Q_OBJECT
public:
    Ed3kSource(Node *n, SourceHub *hub, RateLimiter *limiter, std::shared_ptr<FileValues> f, const PeerAddr &peer,
               const SearchSource &desc);
    ~Ed3kSource() override;
    SearchSource descriptor() const override;
    State state() const override { return m_state; }
    QString stateText() const override { return m_text.english(); }
    TypedText stateTyped() const override { return m_text; }
    QString clientName() const override;
    QList<QPair<qint64, qint64>> available() const override;
    qint64 preferredRequestSize() const override { return kBlock; }
    int maxPendingRequests() const override;
    void open() override;
    void request(qint64 offset, qint64 length) override;
    void cancelRequests() override;
    void close() override;
    void setCloseReason(const QString &code, const QString &text) override { m_closeCode = code; m_closeText = text; }
    QByteArray peerId() const { return m_peer.id; }
    // SourceHub: the turn at this uploader came; an uploader offers a slot (false: not taken here)
    void turnCame();
    bool takeOffer(Exchange *x, QuicConn *c);
    bool hasStream() const { return bool(m_x); }
    // waits for the uploader and wants it: one that never had its turn, or one that gave it away with nothing
    // to ask and has been asked for ranges since (it stays Ready while it waits, so the engine can ask it)
    bool wantsTurn() const { return m_waitTurn && !m_yielded; }
    // waits for its turn with ranges the engine asked of it since then (0: not)
    qint64 askedWhileWaiting() const { return m_waitTurn && !m_x ? m_askedSince : 0; }
    bool hasSlot() const { return m_x && m_slot; }
    // waiting for its turn: the download holding the uploader has a slot there, or not (SourceHub::slotChanged)
    void holderSlot(bool has);
    QByteArray root() const { return m_f->root; }
    qint64 comeBackIn() const;                       // ms until it asks the uploader again; -1 = no such wait
    bool waitsForValues() const { return m_hashFirst >= 0; }   // tests: a HashRequest is outstanding
    int heldForTests() const { return int(m_unverified.size()); }   // tests: blocks held unchecked
    // tests: blocks of one part of hash values (12.4: 4,096, 1 GiB of file)
    static void setPartBlocksForTests(qint64 blocks) { s_partBlocks = blocks; }
signals:
    void ed2kHashSeen(const QByteArray &ed2k);       // a claim of the uploader
    void fileBytes(qint64 down);
    void badBlock(const QByteArray &nodeId);
    // [ed3k-avail] source exchange (12.1): peers the uploader names for this file, checked as 10.3 says
    void sourcesNamed(const QList<mx::ed3k::PeerAddr> &peers);
private:
    struct Req { qint64 off = 0, len = 0, done = 0; };
    void setState(State s, const TypedText &text);
    void connectNow();
    void startStream(QuicConn *c, Exchange *offer = nullptr);
    void readMore();
    bool onFrame(int type, const QByteArray &body);  // false: the stream is over
    void onStatus(const FileStatusMsg &s);
    void blockComplete();
    bool takeBlock(qint64 b, const QByteArray &d, bool compressed);   // false: the source failed; [small-611] compressed: for the log
    void verifyHeld();
    void askMore();
    void deliver();
    void comeBackAfter(qint64 seconds, const TypedText &text);
    void giveBack(State st, const TypedText &text);    // waiting: its requests go back to the engine, no fault of it
    void streamGone();
    void fail(const TypedText &text, bool avoid = false);
    void endStream();

    QPointer<Node> m_node;                           // gone when the network is switched off
    QPointer<SourceHub> m_hub;
    RateLimiter *m_limiter;
    std::shared_ptr<FileValues> m_f;
    PeerAddr m_peer;
    SearchSource m_desc;
    State m_state = Idle;
    TypedText m_text;
    QString m_agent, m_closeCode, m_closeText;
    QPointer<Exchange> m_x;
    QPointer<QuicConn> m_conn;
    QList<Req> m_reqs;
    QHash<qint64, QByteArray> m_blocks;              // verified, not all handed on yet
    QHash<qint64, QByteArray> m_unverified;          // arrived while their values were not there (a false size)
    QSet<qint64> m_unverifiedZ;                      // [small-611] those of them that came compressed (the log)
    QList<qint64> m_asked;                           // blocks outstanding at the uploader
    QByteArray m_have;                               // piece bitmap; missing bits are 1
    BlockMsg m_in;                                   // the block arriving now (size 0 = none)
    QByteArray m_inData;
    qint64 m_hashFirst = -1, m_hashAt = 0;
    int m_hashCount = 0;
    qint64 m_lateFirst = -1;                         // a HashRequest given up after 30 s: its answer may still come
    // third audit, H1 (12.4, spec d674522): after a BUSY to a HashRequest this source is asked again no sooner than
    // its retry_after (60 s without one) and for half as many values
    // third audit, H1; review of 0862668, M-1: after BUSY to a HashRequest the source waits as told (retry_after, 60 s
    // without one, up to 24 h). Meanwhile the parts it has no values for are not offered to the engine (available()),
    // so other sources take them, its no-values clock stands still, and when the wait is over it asks again by
    // itself, for half as many; each full answer doubles the count again up to 32,000
    qint64 m_hashMax = 32000, m_hashRetryAt = 0;
    void askValuesAgain(qint64 t);                   // the wait is over: values for a part it has, none asked
    QSet<qint64> m_partsRefused;                     // parts this stream said NOT_FOUND to (a partial source, 12.4)
    void askValues(qint64 block, qint64 t);          // the values of the part of `block` not in yet, at most m_hashMax
    int m_lateCount = 0;
    qint64 m_idleSince = 0;                          // nothing asked of the uploader since then
    qint64 m_askedSince = 0;                         // waiting for its turn, asked for ranges since then
    QTimer m_waitReqs;                               // requests taken while waiting go back before the engine's timeout
    bool m_handing = false;                          // asks no more blocks: the turn goes once they are in
    qint64 m_lastBytes = 0, m_heldSince = 0, m_rateAt = 0, m_rateBytes = 0, m_noValuesSince = 0;
    int m_rate = 0;
    quint32 m_rank = 0, m_recheck = 0;
    bool m_known = false, m_slot = false, m_named = false, m_waitTurn = false, m_noHashes = false;
    bool m_yielded = false;                          // gave the uploader away with nothing to ask
    bool m_waitsForProof = false;                    // asks nothing until the size is proven (12.3), the watch asks again
    bool m_finalFailed = false;                      // was the fetcher of block n-1 and did not bring it in 30 s
    bool hasFinal() const;                           // its `have` holds block n-1
    bool servesFinal() const;                        // can serve block n-1 now: a slot, a stream, asked, not failed at it
    bool finalOnDisk();                              // block n-1 is on disk already (a resumed download)
    bool holdsForProof(qint64 t) const;              // blocks wait unchecked for the size proof (sixth fix round)
    bool finalInFlight() const;
    void judgeOthers();                              // the size just proven: every other source's held blocks checked                      // block n-1 asked here and not in yet (seventh fix round)
    bool finalOnCourse(qint64 t) const;              // its block n-1 comes fast enough to keep fetching it
    qint64 m_finalAskedAt = 0;                       // when this source asked block n-1
    // [ed3k-avail] source exchange (12.1): asked in the first FileRequest of a stream and again on it every 10 min,
    // as often as an uploader answers (at most once per 10 min)
    static constexpr quint32 kWantSources = 20;
    qint64 m_sourcesAskedAt = 0;
    void takeNamed(const QList<PeerRec> &l);
    inline static qint64 s_partBlocks = 4096;
    void diskProof();                                // with its values, block n-1 on disk proves the size
    void valuesCame();                               // [ed3k2-604] waiting sources offer more: told to the engine
    void leaveFinal();                               // gone: not the fetcher of block n-1 any more
    QTimer m_watch;
    QTimer m_again;
    QTimer m_comeBack;                               // asks the uploader again at the time it said
};

} // namespace mx::ed3k
