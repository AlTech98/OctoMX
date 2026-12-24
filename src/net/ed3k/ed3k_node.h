// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: one node: its connections with their Hello, requests and answers, what others see as our
// address, relays and hole punching (Protocol.md 4.6, 5.5, 8, 9). A leaf uses Kad and is never put into
// routing tables. With Options::router it is a Kad router while reachable from outside (2): others put it in
// their tables, it keeps records for the targets in its zone, relays for leaves and probes for reach tests.
// With Options::indexNode it keeps records for every target (11) and relays.
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QMap>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>
#include <functional>
#include <memory>

#include "ed3k_quic.h"
#include "ed3k_wire.h"

namespace mx::ed3k {

class Kad;

// A peer as records describe it
struct PeerAddr {
    QByteArray id;                     // 16 bytes
    Endpoint ep;                       // direct address, may be invalid
    QList<Contact> relays;             // at most 2
    bool usable() const { return id.size() == 16 && (ep.isValid() || !relays.isEmpty()); }
    static PeerAddr from(const PeerRec &p, bool namedNetwork);   // checked as 10.3 says
    PeerRec rec() const;                                         // without the id
};

// One exchange seen as frames
class Exchange : public QObject {
    Q_OBJECT
public:
    Exchange(QuicStream *s, QObject *parent);
    QuicStream *stream() const { return m_s; }
    FrameReader reader;
    void send(Msg type, const QByteArray &body, bool finish = false);
    void sendFrame(const QByteArray &frame, bool finish = false);   // a frame made already (packedFrame)
    void error(Err code, quint32 retryAfter = 0);                // an Error, then the end
    // while the payload of a Block is written (outside of frames, 12.3), every other frame waits for its end
    // and goes out then, in order (5.1: frames never interleave)
    void holdFrames(bool hold);
    bool holding() const { return m_hold; }
    // the stream offset at the end of the frame sent last (fourth fix round, 1): 0 when it is written already (its end
    // is stream()->written()), else a mark whose end markEnd() gives once holdFrames(false) wrote it, -1 before
    // Ends are dropped once acknowledged (fifth fix round): such a mark then gives 0
    int markLast();
    qint64 markEnd(int mark) const { return m_markEnds.value(mark, mark <= m_ackedMark ? 0 : -1); }
    int markEndsForTests() const { return int(m_markEnds.size()); }
    void pruneMarks();                                         // drops the ends the peer acknowledged
private:
    struct Held { QByteArray frame; bool finish = false; int mark = 0; };
    QPointer<QuicStream> m_s;
    bool m_hold = false;
    QList<Held> m_held;
    int m_marks = 0, m_ackedMark = 0;                // marks up to m_ackedMark are acknowledged, their ends dropped
    QMap<int, qint64> m_markEnds;
};

class Node : public QObject {
    Q_OBJECT
public:
    struct Options {
        QString network;               // empty = the public one
        QString agent;
        bool indexNode = false;
        int storeNeedsContacts = 10;   // bootstrap.md 4.1
        bool assumeClosed = false;     // tests: behave as behind a router
        bool router = false;           // a Kad router while open (2): ROUTER and RELAY, records, prober B
        int relaySlots = 16;           // leaves a router relays for (9.4: at least 1, SHOULD 8)
        bool testAnyAddress = false;   // tests: reach tests also of peers at local addresses
        bool privateExempt = true;     // tests: false, so local addresses of a named network count per address too
        // 10.3 "Declining": whole kinds this node declines (answered DECLINED per record), by the operator's
        // choice only; empty by default: a ROUTER stores every kind of version 1
        QSet<int> declineKinds;
    };
    enum Nat : int { NatUnknown = 0, NatOpen, NatCone, NatSymmetric };
    struct Session {
        QPointer<QuicConn> conn;
        HelloMsg hello;                // theirs
        bool helloDone = false;
        bool relayForUs = false;       // we hold a reservation there
        bool leafOfOurs = false;       // it holds one here
        bool asked = false;            // a reservation was asked for
        qint64 since = 0, lastUse = 0;
        // [maps-1] for the map only: how long the last KadRequest or Relay took to its answer (-1: none yet), and the
        // relay that introduced both sides (9.5); empty: reached directly
        int answerMs = -1;
        QByteArray helper;
    };
    using Answer = std::function<void(int type, const QByteArray &body)>;     // type -1: failed
    using Connected = std::function<void(QuicConn *c)>;                        // null: not reached

    Node(std::shared_ptr<Identity> id, const Options &o, QObject *parent = nullptr);
    ~Node() override;
    QuicEndpoint *quic() const { return m_quic; }
    Kad *kad() const { return m_kad; }
    const Options &options() const { return m_opt; }
    QByteArray id() const { return m_quic->identity().nodeId(); }
    bool named() const { return m_quic->namedNetwork(); }
    void start(QUdpSocket *s);
    // [hot-603] closes every connection and is the end of every callback it runs for others: no lookup calls back
    // after it (Kad::stop), no request is answered or started, a dial's waiter is told "not reached" (nullptr), from
    // the node's own loop or the dial's, and checks its own life. Owners of callbacks may go once it returned.
    void shutdown();

    // Reaches a peer: an open connection, a direct dial, or a punch through its relays.
    // outbound: a connection this node dialled (an inbound one does not do): the routing table verifies contacts
    // only on such (10.2, spec 334c62b)
    void reach(const PeerAddr &p, const Connected &cb, int timeoutMs = 25000, bool outbound = false);
    void request(QuicConn *c, Msg type, const QByteArray &body, int timeoutMs, const Answer &cb);
    const Session *session(QuicConn *c) const;
    QuicConn *connectionTo(const QByteArray &id, bool dialledOnly = false) const;
    void touch(QuicConn *c);                          // keeps it from being closed as idle

    Endpoint ownEndpoint() const;                     // what we advertise; invalid when not known
    Endpoint adopted() const { return m_adopted; }
    Endpoint lastAdopted() const { return m_lastAdopted; }      // the table keeps its order while none is adopted
    Nat nat() const;
    // ROUTER in Hello: only while the reach tests or unasked connections show it open (9.2), never behind a NAT
    // ROUTER only with an adopted endpoint (second audit, 10): before, the node is responsible for nothing (9.2)
    bool actsAsRouter() const { return m_opt.router && nat() == NatOpen && m_adopted.isValid(); }
    void setClosedForTests(bool closed) { m_opt.assumeClosed = closed; }   // reachability lost, or back
    void adoptForTests(const Endpoint &e);                      // as if reports had adopted e (invalid: none)
    int relayedLeaves() const;
    int probesSent() const { return m_probes; }               // tests: PROBEs sent as B of a reach test
    QList<Contact> relays() const;                    // at most 2 that hold a reservation for us
    PeerAddr ownAddr() const;
    bool sourceReachable() const;                     // 10.4 "Unreachable source"
    void setMappedPort(quint16 external) { m_mapped = external; }
    int sessions() const { return int(m_sessions.size()); }
    const QHash<QuicConn *, Session> &sessionMap() const { return m_sessions; }   // [maps-1]
    int testsWithoutProbe() const { return m_testsWithoutProbe; }                 // [maps-1] reach tests in a row no PROBE came for
    int incomingCount() const { return m_incoming; }
    void recheckReachability();
    // 9.2 "Address moved": a local address change, the end of offline or a resume from sleep (10.2) opens a
    // 10 min window in which 3 new sites agreeing move the adopted endpoint at once
    void localSignal(bool v4 = true);   // a local network signal in that family (9.2); either ends the 9.5 marks
    qint64 signalAtForTests() const { return m_signalAt; }
    void addReport(const Endpoint &site, const Endpoint &seen);   // what a peer of that site sees as our address
    // 4.6: an accepted connection from `from` beyond 64 open with one host or 256 with one site is closed
    void askReachTestForTests() { askReachTest(); }
    bool relaysHeldForTests() const { return relaysHeld(); }
    QuicConn *dialForTests(const QByteArray &id, const Endpoint &to);   // a dial of its own, as in a dial race
    // [ed3k-12] Protocol.md 14.2: a dial by the obf_id a derived eD2k user hash gives (12 bytes); the handshake
    // proves the node ID starts with it (else WRONG_PEER)
    QuicConn *dialByObfId(const QByteArray &obfId, const Endpoint &to) { return dialForTests(obfId, to); }
    int closeDialledForTests(const QuicConn *keep);             // closes the others we dialled; returns how many it closed
    qint64 nextReachTestIn() const { return m_nextTest - now(); }
    int rateKeysForTests() const { return m_rate.size(); }
    void dropProbesForTests(bool drop) { m_dropProbes = drop; }   // as if a NAT dropped them
    void declinePunchesForTests(bool d) { m_declinePunches = d; } // as a relay, a declining answer for every target
    void answerPunchesForTests(const Endpoint &e) { m_punchAnswer = e; }   // as a relay, this endpoint for every target
    int redialsForTests() const { return m_redials; }
    // [hot-603] tests: a request this returns true for (its type and body) is left open, never answered
    std::function<bool(int type, const QByteArray &body)> holdForTests;
    int heldForTests() const { return m_held; }
    void busyPunchesForTests(qint64 retry) { m_busyPunches = retry; }   // as a relay, BUSY with this retry_after (0: none; <0: off)
    int punchesForTests() const { return m_punchesAsked; }      // Punches asked of it as a relay
    int probeDialsForTests() const { return m_probeDials; }     // PROBE sources dialled (9.5 step 4)
    bool unreachableForTests(const QByteArray &id) const { return m_unreachable.value(id, 0) > now(); }
    void markUnreachableForTests(const QByteArray &id) { m_unreachable.insert(id, now() + 30 * 60000); }
    int handshakesForTests() const;                             // connections whose handshake still runs
    QList<quint64> punchNoncesForTests(const QByteArray &id) const;   // of the dial to that peer, oldest first
    void unaskedForTests(const QByteArray &site) { m_unasked.insert(site, now()); }   // a connection we did not ask for
    void ageForTests(qint64 ms);                                // evidence and reports as if that much older
    bool openEvidence() const;                                  // unasked connections or PROBEs of 2 sites, < 60 min
    int pendingTestsForTests() const { return int(m_testNonces.size() + m_testSites.size()); }
    qint64 testBackoff() const;                                // tests: the wait after a test that asked no prober
    int reachTestsForwarded() const { return m_forwarded; }   // tests: B asked as A
    static QString utf8Prefix(const QString &s, int bytes);   // the longest start of s in at most `bytes` of UTF-8
    static bool openLimitReached(const QList<Endpoint> &open, const Endpoint &from, bool namedNetwork);

    void ban(const QByteArray &id, qint64 seconds);
    bool banned(const QByteArray &id) const;
    // failed dials are limited per file (root; empty = none) and address (ip-diversity.md 2.5)
    bool mayDial(const Endpoint &e, const QByteArray &root) const;
    void dialFailed(const Endpoint &e, const QByteArray &root);

    // exchanges that belong to file transfers
    std::function<void(Exchange *x, QuicConn *c, const QByteArray &fileRequest)> onFileRequest;
    // an uploader offers a slot (12.5); unset: DENIED, as from a node we are not queued at
    std::function<void(Exchange *x, QuicConn *c, const QByteArray &slotOffer)> onSlotOffer;
    static qint64 now();                              // ms, monotonic
    // a second of the queue waits of 12.5 (come back after `recheck`, `retry_after`, the 30 min a place is kept):
    // 1000 ms; tests make it shorter
    static qint64 second() { return s_second; }
    static void setSecondForTests(qint64 ms) { s_second = ms; }
signals:
    void sessionReady(mx::ed3k::QuicConn *c);
    void addressChanged();
    void logLine(const QString &text);
private:
    friend class PeerDial;
    static inline qint64 s_second = 1000;
public:
    static inline qint64 s_nowShift = 0;                        // tests: ms added to now()
    static inline qint64 s_helloWaitMs = 30000;                 // 5.5: the peer's Hello within 30 s (tests: shorter)
    // tests: now() stands at this value while it is >= 0 (the rate limits "a minute" of a check that must not depend
    // on how fast the machine runs it); Node::Frozen sets and clears it
    static inline qint64 s_frozenAt = -1;
    struct Frozen {
        Frozen() { s_frozenAt = Node::now(); }
        ~Frozen() { s_frozenAt = -1; }
        Frozen(const Frozen &) = delete;
        Frozen &operator=(const Frozen &) = delete;
    };
private:
    struct Report { Endpoint ep; qint64 at = 0; };
    void addConn(QuicConn *c);
    void onStream(QuicConn *c, QuicStream *s);
    void dispatch(Exchange *x, QuicConn *c, int type, const QByteArray &body);
    void helloReceived(QuicConn *c, const HelloMsg &h);
    HelloMsg ownHello(QuicConn *c) const;
    void onPunch(Exchange *x, QuicConn *c, const PunchMsg &p);
    void onReachTest(Exchange *x, QuicConn *c, const ReachTestMsg &t);
    void forwardReachTest(Exchange *x, const ReachTestMsg &f, QList<PeerAddr> bs);
    void probeBurst(const QByteArray &id, const Endpoint &to, quint64 nonce, int left);
    void observe(QuicConn *c, const Endpoint &seen);
    void reclassify();
    void askReachTest();
    void wantRelays();
    bool relaysHeld() const;
    bool relayRoom() const;                                    // a free slot for one more leaf
    void sweep();

    Options m_opt;
    QuicEndpoint *m_quic = nullptr;
    Kad *m_kad = nullptr;
    QHash<QuicConn *, Session> m_sessions;
    QHash<QuicConn *, QList<QPointer<Exchange>>> m_early;      // exchanges that wait for the Hello
    QHash<QByteArray, QPointer<QObject>> m_dials;              // node ID -> PeerDial
    QHash<QByteArray, qint64> m_unreachable;                   // node ID -> until
    // third audit, transport 2: a relay's BUSY to a Punch holds for (R, T) on the node, not on one dial
    QHash<QByteArray, qint64> m_relayBusy;                     // relay ID + target ID -> until
    qint64 m_busyPunches = -1;
    QHash<QByteArray, QPair<QByteArray, qint64>> m_introduced;  // [maps-1] node ID -> the relay that asked us to open for it, when
    int m_punchesAsked = 0, m_probeDials = 0;
    QHash<QByteArray, qint64> m_bans;                          // node ID -> until
    // new connections per node ID and host, reach tests and PROBEs, punches: per key and minute, O(1) a request
    RateCounter m_rate;
    QHash<QByteArray, QList<qint64>> m_failedDials;
    QHash<QByteArray, Report> m_reports;                       // site -> what it sees as our address
    QHash<QByteArray, qint64> m_sentTo;                        // host -> last time we dialled it
    QHash<QByteArray, qint64> m_unasked;                       // site -> a connection we did not ask for
    QHash<quint64, qint64> m_testNonces;                       // reach tests of ours: nonce -> expires
    QHash<quint64, QByteArray> m_testSites;
    int m_testsWithoutProbe = 0, m_forwarded = 0, m_probes = 0;
    qint64 m_lastWithoutProbe = 0;                              // when the last test without PROBE was asked
    mutable bool m_open = false;
    bool m_declinePunches = false;
    Endpoint m_punchAnswer;
    qint64 m_startedAt = 0;
    bool m_firstTestDone = false;
    int m_redials = 0;                                // `open` once evidence came, until testing again ends it
    int m_held = 0;                                   // [hot-603] requests left open by holdForTests
    bool m_wasRouter = false, m_dropProbes = false;
    qint64 m_testBackoff = 30000;                              // 9.2: a test that asked no prober is retried after this
    QHash<QByteArray, qint64> m_testAsked;                     // site -> when a test was last asked there (in turn)
    QHash<QByteArray, qint64> m_probed;                        // site of the asked peer -> a PROBE arrived
    Endpoint m_adopted, m_lastAdopted;
    QByteArray m_lastAddress;                                   // a symmetric node: the address that had the lead last
    qint64 m_signalAt = 0;
    quint16 m_mapped = 0;
    int m_incoming = 0;
    qint64 m_nextTest = 0;
    QTimer m_sweep;
    bool m_down = false;
    std::shared_ptr<bool> m_live = std::make_shared<bool>(true);   // [hot-603] false from shutdown(); outlives the node
signals:
    void probeSeen(quint64 nonce, const mx::ed3k::Endpoint &from);
};

// One attempt to reach a peer (9.5)
class PeerDial : public QObject {
    Q_OBJECT
public:
    PeerDial(Node *n, const PeerAddr &p, bool outbound = false);
    // third audit, transport 3: a caller is answered at its own timeout, but a dial that is punching goes on until
    // its tries are over (and T is marked unreachable), at most kLife; a later reach() for T joins it
    void wait(const Node::Connected &cb, int timeoutMs);
    QList<quint64> nonces() const { return m_nonceList; }
    static constexpr int kLife = 120000;
private:
    void dial(const Endpoint &to, int timeoutMs, const QByteArray &helper = {});   // [maps-1] helper: the relay of the punch
    void dialAnswer(const Endpoint &to, int timeoutMs);   // the relay's answer: a silent dial to it starts again
    void punch();
    void nextRelay(bool declined);     // this relay of the try did not give a way
    void finish(QuicConn *c);
    void checkOver();
    Node *m_node;
    PeerAddr m_peer;
    bool m_outbound = false;           // only a connection it dialled finishes it
    int m_open = 0;                    // handshakes running
    // 9.5 (spec 334c62b): a try asks T's listed relays in turn until one answers with an endpoint, a fresh nonce
    // each; a try ends when every one was asked
    int m_relay = 0, m_tries = 0, m_inTry = 0;
    QByteArray m_asked;                // [maps-1] the relay asked last
    // third audit, transport 2: a PROBE counts only with the nonce of the punch running, before its answer or
    // within 5 s after it; at most one PROBE source per family and punch
    quint64 m_nonce = 0;
    QList<quint64> m_nonceList;        // every nonce of this dial (tests)
    qint64 m_answerAt = 0;             // when the relay's answer of this punch came; 0: not yet
    QSet<bool> m_probeFamilies;        // families (v4?) a PROBE source was dialled in, this punch
    bool m_allDeclined = true;
    bool m_asking = false, m_done = false, m_punching = false;
    QHash<quint64, Node::Connected> m_waiting;
    quint64 m_lastWaiter = 0;
    QHash<QByteArray, QPointer<QuicConn>> m_dialled;   // endpoint -> its handshake
    QTimer m_punchTimer;
};

} // namespace mx::ed3k
