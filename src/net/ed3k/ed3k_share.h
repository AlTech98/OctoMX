// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: what we share: the BLAKE3 trees of the library's files, their records on the network, and the
// uploads (Protocol.md 10.4, 10.7, 12). Files are read through LibraryAccess by their known hashes only:
// what the library does not share (any more) cannot be read here.
#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QSet>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <atomic>
#include <memory>
#include "mx/profile_clock.h"

#include "ed3k_kad.h"
#include "ed3k_node.h"
#include "ed3k_tree.h"
#include "mx/hash_gate.h"
#include "mx/plugin.h"

namespace mx::ed3k {

struct SharedRoot {
    QByteArray root;
    SharedFile file;
};

class ShareIndex : public QObject {
    Q_OBJECT
public:
    // clock: the profile's clock (PluginContext::profileClock) on which the times of sweep() count; null: the wall clock
    ShareIndex(LibraryAccess *lib, const QString &dataDir, const ProfileClock *clock = nullptr, QObject *parent = nullptr);
    ~ShareIndex() override;
    void setFiles(const QList<SharedFile> &files);
    const QHash<QByteArray, SharedRoot> &files() const { return m_files; }
    const SharedRoot *find(const QByteArray &root) const;
    std::shared_ptr<HashTree> tree(const QByteArray &root);     // null for a file of one block
    void forget(const QByteArray &root);                        // its data does not match any more
    int waiting() const { return int(m_queue.size()) + (m_busy ? 1 : 0); }
    // [pubview] the root of a file shared now whose tree is done (empty: not done); whether it waits to be read
    QByteArray rootOf(const SharedFile &f) const;
    bool waitsForTree(const SharedFile &f) const;
    LibraryAccess *library() const { return m_lib; }
    QThreadPool *pool() { return &m_pool; }                     // disk reads; done before this object goes
    int hashedFiles() const { return m_hashedNow; }             // files read for their root since the start
    static inline std::atomic<int> s_reads{0};                  // tests: blocks read by the hashing
    // [audit-611] the trees of files that are not shared any more go (roots.txt, trees/, roots-seen.txt): a root that
    // was not listed for 24 h of running time after complete scans of the library (LibraryAccess::scanComplete), or,
    // while its file is away (LibraryAccess::awayFiles), 90 days after it was last listed. Every s_sweepEveryMs.
    void sweep();
    int forgottenRoots() const { return m_forgotten; }
    static inline qint64 s_sweepClockShift = 0;                 // tests: ms added to the clock
    static inline int s_sweepEveryMs = 10 * 60 * 1000;
    static inline qint64 s_sweepRunExtraMs = 0;                 // tests: running time added at each sweep()
    static constexpr qint64 kUnlistedRunMs = 24LL * 3600 * 1000;
    static constexpr qint64 kAwayMs = 90LL * 24 * 3600 * 1000;
signals:
    void changed();
private:
    void next();
    static QByteArray keyOf(const SharedFile &f);
    QString treeFile(const QByteArray &root) const;
    LibraryAccess *m_lib;
    QString m_dir;
    QHash<QByteArray, QByteArray> m_roots;                      // key of a file -> root (saved)
    QHash<QByteArray, SharedRoot> m_files;                      // root -> file shared now
    QList<SharedFile> m_queue;
    QSet<QString> m_queuedPaths;                                // [net-612] the paths of m_queue (waitsForTree)
    QHash<QByteArray, std::shared_ptr<HashTree>> m_trees;
    std::shared_ptr<std::atomic_bool> m_stop;
    // [ed3k-12] the library's own rules for reading the shares (mx/hash_gate.h): after the library has read
    // all of its own files (a "last" job, as torrents of the shared files), the user's pause and limit,
    // slower while downloads run
    std::shared_ptr<HashGate> m_gate;
    std::shared_ptr<HashGate::Job> m_job = std::make_shared<HashGate::Job>(true);
    QThreadPool m_pool;
    QThreadPool m_hashPool;                                     // one thread, at idle priority for good
    // [ed3k-12] a file read tells the publisher at most once a second: every change makes it go over all files
    QTimer m_changeSoon;
    bool m_busy = false;
    int m_hashedNow = 0;
    // [ed3k-12] the file read now, and the generation of reads: setFiles() moves it on when that file is no longer
    // shared, which ends the read in flight (it looks between two blocks) and drops its result
    SharedFile m_reading;
    std::shared_ptr<std::atomic<quint64>> m_readGen = std::make_shared<std::atomic<quint64>>(0);
    bool stillShared(const SharedFile &f, const QDateTime &mtime) const;
    // [audit-611]
    struct Seen { qint64 listedMs = 0; qint64 unlistedRunMs = 0; };
    QHash<QByteArray, Seen> m_seen;                             // key of a file -> when it was listed (saved)
    QSet<QByteArray> m_listedKeys;                              // the keys of the last list
    QTimer m_sweepTimer;
    QElapsedTimer m_runClock;
    bool m_rewriteRoots = false;                                // roots.txt has lines twice or damaged ones
    bool m_orphansDone = false;
    int m_forgotten = 0;
    qint64 sweepNow() const;
    qint64 ageOf(qint64 stamp) const;                           // ProfileClock::ageMs, with s_sweepClockShift
    const ProfileClock *m_clock = nullptr;
    void saveSeen() const;
    void rewriteRoots() const;
};

// Puts source and keyword records on the network and renews them.
class Publisher : public QObject {
    Q_OBJECT
public:
    Publisher(Node *n, ShareIndex *s, QObject *parent = nullptr);
    ~Publisher() override;
    void start() { m_timer.start(s_tickMs); }
    void stop() { m_timer.stop(); }
    void filesChanged();
    void addressChanged();
    void slept(qint64 ms, qint64 nowMs);                       // [ed3k-614c] the computer slept `ms`: due sooner by that
    int published() const { return m_published; }               // files whose source record is out
    bool busyForTests() const { return m_running > 0; }        // [hot-603] a store is on its way
    // [small-611] <dataDir>/publish.dat: what the storing nodes hold of ours (when each source record was stored and
    // the address it names, when each keyword part was stored and the `expires` signed), so that a start stores only
    // what ended or what names another address. Read here (damaged, cut, from the future or of another node: not
    // there); written at most once a minute while something changed, and at the end
    void setStateFile(const QString &path);
    void save();
    int lookupsForTests() const { return m_lookups; }          // lookups with a store begun by this run
    int sourceLookupsForTests() const { return m_sourceLookups; }   // of them for source records
    int runningForTests() const { return m_running; }
    int mostRunningForTests() const { return m_mostRunning; }
    // at a time; a new one at most every second (tick). [ed3k-614c] issue 63: 8, was 3: with slow lookups (dead
    // contacts, 5 s each) 3 at a time held the source records of 690 files at most (lookups of 60 s), 8 hold 1,840;
    // the asks per lookup and the pace of one a second stay, so no node is asked more
    static constexpr int kMaxLookups = 8;
    int keywordCount() const { return int(m_words.size()); }    // measurements: keyword records (parts of 256 files)
    int keywordsDue() const                                     // ... not stored yet, or due again within the hour
    {
        int n = 0;
        for (const Item &i : m_words) n += i.due < Node::now() + 3600 * 1000;
        return n;
    }
    static inline qint64 s_clockShift = 0;                      // tests: seconds added to the wall clock
    static inline int s_tickMs = 1000;                          // [net-612] tests whose clock runs faster: as often in it
    // 10.4 "Storing many source records" (spec 334c62b): the files of a start whose store time was never kept take
    // first deadlines spread over its first 4 h (ms; the tests' helpers set 0); [small-611] fewer files over less: 20 s
    // a file, so 720 files and more take the 4 h
    static inline qint64 s_startSpread = 4 * 3600 * 1000;
    static inline qint64 s_spreadEach = 20 * 1000;
    static qint64 unixNow();
    qint64 keywordDueIn(const QString &word) const;             // tests: ms until the keyword is stored again, -1: none
    qint64 sourceDueIn(const QByteArray &root) const;           // tests: likewise the file's source record
    // [pubview] a file's source record as this run knows it: stored (a responsible node took it) at storedAt (Unix
    // seconds) for our address of that time; due again at `due` (Node::now() ms); spread: a first deadline of a start
    struct SourceRecord { bool known = false, stored = false, spread = false, failed = false; qint64 storedAt = 0, due = 0; };
    SourceRecord sourceRecord(const QByteArray &root) const;
    // [maps-1] how far the records are, for the map. failed: the last store failed; full: no node took the last store and
    // at least one was full. A word with more than 256 files counts once for every 256
    struct Counts { int done = 0, waiting = 0, failed = 0, full = 0; };
    Counts sourceCounts() const;
    Counts wordCounts() const;
    static constexpr qint64 kSourceLifeSec = 5 * 3600;         // how long a node keeps a source record (ed3k_kad.cpp)
    SignedMsg recordForTests(const QByteArray &root, const QByteArray &target) const { return recordFor(root, target); }
private:
    // a keyword with more than 256 files goes in several Stores of 256 records (10.3): one item per part
    struct Item { QByteArray target; QByteArray root; QString word; qint64 due = 0; int part = 0; bool out = false, spread = false;
                  bool full = false;                            // [maps-1] a keyword part: see Counts
                  bool failed = false;                          // [net-612] its last store failed (tried again at `due`)
                  qint64 storedAt = 0;                          // [pubview] Unix seconds of the last store taken
                  qint64 storedAwake = 0;                       // [ed3k-614c] ... on Kad::awakeNow() (0: not this run)
                  QByteArray addr;                              // [small-611] a source: the address it named (addrKey)
                  qint64 expires = 0;                           // [small-611] a keyword part: the `expires` signed
                  int count = 0;                                // [small-611] a keyword part: files under the word then
                  bool running = false; };                      // [small-611] its lookup is on its way
    struct Saved { qint64 storedAt = 0, expires = 0; QByteArray addr; int count = 0; };   // [small-611] publish.dat
    QByteArray addrKey() const;                                 // [small-611] the address our source records name now
    PeerAddr namedAddr() const;                                 // [ed3k-614c] ours, with the relays named while one holds
    void load();
    void tick();
    void storeSource(int i);
    void storeKeyword(int i);
    qint64 dueOf(const Item &i) const;                         // [ed3k-614c] `due`, sooner while it names an old address
    QList<QByteArray> rootsFor(const QString &word, int part) const;      // the files of one Store, sorted
    SignedMsg recordFor(const QByteArray &root, const QByteArray &target) const;
    QList<SignedMsg> signedFor(const QString &word, const QByteArray &target, int part = 0) const;
    // keyword-load.md 3 at the index node: each file has a level per keyword; a refresh first tries one level
    // up, a FULL level moves it down, up to 15; done(any) tells whether the index node said anything that counts
    void storeAtIndex(const QString &word, const QList<QByteArray> &roots, const std::function<void(bool counted, bool placed)> &done);   // placed: it stored one at least
public:
    int levelOf(const QString &word, const QByteArray &root) const { return m_levels.value(word + '\n' + root.toHex(), 0); }
    // the levels belong to one index node: another one logged in to starts every file at level 0 (second audit, 10)
    void useIndexNode(const QByteArray &id);
    void setLevelForTests(const QString &word, const QByteArray &root, int level) { m_levels.insert(word + '\n' + root.toHex(), level); }
    QList<int> keywordParts(const QString &word) const         // tests: records in each Store of a keyword
    {
        QList<int> l;
        for (const Item &i : m_words)
            if (i.word == word) l << int(signedFor(i.word, i.target, i.part).size());
        return l;
    }
private:
    Node *m_node;
    ShareIndex *m_share;
    QList<Item> m_sources, m_words;
    QHash<QByteArray, qsizetype> m_sourceAt;                    // [net-612] root -> its index in m_sources
    QHash<QByteArray, QStringList> m_wordsOf;                   // [ed3k-12] root and name -> its keywords, made once
    static QByteArray wordsKey(const SharedRoot &f) { return f.root + f.file.name.toUtf8(); }
    QHash<QString, int> m_levels;                              // word and root -> level at the index node
    QByteArray m_levelsAt;                                     // that index node's ID
    mutable QHash<QByteArray, qint64> m_lastExpires;           // [small-611] target and root -> `expires` signed last
    mutable QHash<QByteArray, qint64> m_targetExpires;         // [small-611] target -> the latest `expires` signed there
    QHash<QByteArray, qint64> m_targetFloor;                   // [small-611] ... by the last run (publish.dat)
    QHash<QByteArray, Saved> m_savedSources, m_savedWords;      // [small-611] read and not yet taken by an item (target;
                                                               // target and part)
    QString m_stateFile;
    QByteArray m_nodeId, m_addr;                               // [small-611] our node; the address named now
    bool m_dirty = false;
    qint64 m_lastSave = 0;
    QTimer m_timer;
    // [ed3k-614c] the source records that name another address than ours are due from m_restoreAt on (0: none);
    // m_unsettledFrom: the first change since the last pass made; whether a pass was made in this run
    qint64 m_restoreAt = 0, m_unsettledFrom = 0;
    bool m_restoreMade = false;
    QList<Contact> m_namedRelays;                              // [ed3k-614c] the relays our address key holds
    qint64 m_start = 0;
    qint64 m_awakeGap = 0;                                     // [ed3k-614c] Kad::awakeNow() - Node::now(), the most seen
    bool m_awakeGapKnown = false;
    int m_running = 0, m_lookups = 0, m_sourceLookups = 0, m_mostRunning = 0;   // [small-611] lookups on their way;
                                                               // begun in all; of them for sources; most at a time
    int m_published = 0;
};

class Uploads : public QObject {
    Q_OBJECT
public:
    Uploads(Node *n, ShareIndex *s, const PluginContext &ctx, QObject *parent = nullptr);
    ~Uploads() override;
    void accept(Exchange *x, QuicConn *c, const QByteArray &request);
    void cancel(const QString &uploadId);
    void stopAll();
    int active() const;
    int waiting() const;
    struct Peer { QByteArray root; bool slot = false; };
    QHash<QByteArray, Peer> peers() const;                      // [maps-1] node ID -> what it takes or waits for
    int badChecks() const { return m_badChecks; }              // tests: BadBlock reports acted on
    // counts over the last 24 h, sliding by the hour (second audit, 10): key -> hour -> count
    using Hourly = QHash<QByteArray, QMap<qint64, qint64>>;
    static qint64 lastDay(Hourly &h, const QByteArray &key);    // what counts now; older hours dropped
    static void addNow(Hourly &h, const QByteArray &key, qint64 n);
    static qint64 dayWait(const Hourly &h, const QByteArray &key, qint64 over);   // seconds until `over` leaves
    int sentAtSize(const QByteArray &peer) { const Up *u = of(peer); return u ? int(u->sentAt.size()) : -1; }   // tests
    qint64 lastWantOf(const QByteArray &peer) { const Up *u = of(peer); return u ? u->lastWant : -1; }   // tests
    bool queuedForTests(const QByteArray &peer) { return of(peer); }
    bool slotForTests(const QByteArray &peer) { const Up *u = of(peer); return u && u->slot; }
    qint64 holdUntilForTests(const QByteArray &peer) { const Up *u = of(peer); return u ? u->holdUntil : -1; }
    bool placeKeptForTests(const QByteArray &peer) const { return m_places.contains(peer); }
    // 12.5 entries per host and site, 12.4 hash values per minute (spec 334c62b), and a global cap of our own;
    // tests lower them and set privateExempt false (a private address of a named network is exempt, 4.6)
    int entriesPerHost = 16, entriesPerSite = 64;
    int maxQueue = 100;                                         // peers that wait here at the same time
    qint64 valuesPerHost = 64000, valuesPerSite = 256000, valuesAll = 2000000;
    // a host's and a site's share of the overall cap never below one full request (third audit, H1; spec d674522)
    qint64 valuesShareFloor = 32000;
    int markEndsForTests(const QByteArray &peer) const;         // barrier marks its exchange still holds
    // 12.4 leaves the cap over all hosts to the uploader (fourth fix round, 8): with an upload limit, HashAnswers
    // (32 B a value, sent outside the limiter) take at most a quarter of it, at least 32,000 values a minute (one
    // full request, spec d674522); never more than valuesAll
    qint64 valuesOverall() const;
    // tests: 0 when n values from this host and site are admitted now (and counted), else the seconds until they fit
    qint64 valuesWaitForTests(const QByteArray &host, const QByteArray &site, qint64 n);
    bool privateExempt = true;
    int unackedForTests = 0;                                    // so many next looks read the barrier as not acked
    // [timers-615] tests: a pump from outside (the stream drained, a message came), and the retries the upload
    // limiter left pending (one timer each)
    void pumpForTests(const QByteArray &peer) { pump(peer); }
    int retriesForTests() const { int k = 0; for (const Up &u : m_ups) k += u.throttled; return k; }
signals:
    void changed(const mx::TransferInfo &t);
    void finished(const QString &uploadId);
    void fileBytes(qint64 up);
private:
    struct Up {
        QString id;
        QPointer<Exchange> x;
        QPointer<QuicConn> c;
        QByteArray peer, root;
        FileHashes hashes;                                      // [net-611] of the file asked for (why it ended)
        QList<QPair<quint64, quint32>> want;
        QByteArray block;                                       // being sent
        quintptr flow = 0;                                      // [limit-616] r2 its key in the upload limit (an Up
                                                                // moves when m_ups grows: its address is no key)
        quint64 blockOffset = 0;                                // its offset (third audit, L5)
        // third audit, L3 (12.5 "While connected"): a changed `have` goes to a slot holder at most once per 5 min,
        // to a queued peer with the next 30 min ping
        qint64 haveSentAt = 0;
        bool havePending = false;
        qint64 at = 0;                                          // bytes of it handed to QUIC
        qint64 queued = 0, slotSince = 0, slotBytes = 0, total = 0, lastWant = 0, lastPing = 0, mark = 0, markAt = 0;
        qint64 holdUntil = 0;                                   // the slot waits this long for a new file stream (12.5)
        qint64 holdSince = 0;
        int rate = 0, readToken = 0;
        QHash<quint64, qint64> sentAt;                          // block offset -> when its Block went out on this stream
        QByteArray host, site;                                  // of the connection it came on (12.5 entry bounds)
        QByteArray have;                                        // its last FileRequest.have (complete: no hold)
        // 12.2: a FileRequest came while the FileStatus taking the slot was not acknowledged: it may have crossed
        bool lateAnswer = false;
        qint64 barrierAt = 0;                                   // the stream's bytes up to that FileStatus
        int barrierMark = 0;                                    // that FileStatus waits behind a Block: its mark
        bool slot = false, mustAnswer = false, pinged = false, reading = false, exempt = false;
        bool throttled = false;                                 // [timers-615] a retry of the upload limiter waits
    };
    struct Place { qint64 queued = 0, until = 0; };
    Up *of(const QByteArray &peer);
    void message(const QByteArray &peer);
    void status(Up *u, bool full, bool brief, quint32 wantSources = 0);
    void promote();
    void takeSlot(Up *u, const QByteArray &why);
    void pump(const QByteArray &peer);
    void drop(const QByteArray &peer, const TypedText &text, bool keepPlace = false);
    void sharesChanged();                               // [net-611] files that left the list: their uploads end now
    TypedText goneText(const Up &u) const;              // [net-611] why: no longer shared, or its folder is off here
    void streamEnded(const QByteArray &peer, bool connectionLost);
    void detach(Up *u);
    void finishBlock(Up &u);                            // the rest of a Block in writing, counted (detach, drop)
    void countWritten(Up &u, qint64 n);                 // file bytes written outside pump(): traffic, file, slot
    void tick();
    void report(const Up &u, const TypedText &endText = {});
    // 12.2: a piece that could not be read (or not within 45 s) is cleared from `have` until it reads again
    void unreadable(const QByteArray &root, quint64 offset, const QByteArray &reader = {});   // reader: whose read it was
    void readStarted(int token);
    void tellHave(Up *u, qint64 offset);
    void haveChanged(Up *u);                                    // L3: told as 12.5 allows
    struct Read { QByteArray root; qint64 offset = 0; QByteArray peer; };
    QHash<int, Read> m_reads;                                   // reads on their way: token -> what
    int m_nextRead = 0;
    bool held(const QByteArray &root, quint64 offset) const;
    std::optional<QByteArray> haveOf(const QByteArray &root, qint64 size) const;   // none: the complete file
    void badBlock(const QByteArray &peer, quint64 offset);
    int rank(const Up &u) const;
    Node *m_node;
    ShareIndex *m_share;
    PluginContext m_ctx;
    QHash<QByteArray, Up> m_ups;                                // one per node ID
    quintptr m_nextFlow = 0;                                    // [limit-616] r2 Up::flow
    QHash<QByteArray, Place> m_places;                          // a lost connection keeps its place for 30 min (12.5)
    // 12.4 (spec 334c62b): hash values per minute per host, per site and over all; key -> (minute, count)
    QHash<QByteArray, QPair<qint64, qint64>> m_valuesMinute;
    qint64 valuesWait(const QByteArray &host, const QByteArray &site, qint64 n);   // 0: admitted; else seconds
    bool barrierAcked(Up &u);                             // 12.2: the FileStatus taking the slot acknowledged
    Hourly m_valuesSent;                                         // peer + root -> hash values sent
    Hourly m_badReports;                                         // peer -> BadBlock reports checked
    int m_badChecks = 0;
    // [timers-615] the one retry of every upload the limit holds back, taken in turns (one that came first each time took
    // what the others were waiting for)
    QTimer m_retry;
    quint64 m_turn = 0;
    void throttle(Up *u);
    void retry();
    QHash<QByteArray, qint64> m_badChecked;                     // root + block offset -> last check (1 per block and hour)
    QHash<QByteArray, QHash<qint64, qint64>> m_unreadable;      // root -> piece -> until (then read again)
    QTimer m_timer;
    int m_next = 1;
    qint64 m_day = 0;
    // [ed3k-avail] source exchange (12.1): the peers that asked for a file within the last hour on a verified
    // connection, their observed IPv4 endpoint and relays; named only while they said they hold a piece
    struct Seen { PeerRec rec; bool holds = false; qint64 at = 0; };
    QHash<QByteArray, QHash<QByteArray, Seen>> m_seen;          // root -> node ID -> what it was seen with
    QHash<QByteArray, qint64> m_sourcesSent;                    // node ID + root -> when sources were last named to it
    void noteAsker(const QByteArray &peer, const QByteArray &root, QuicConn *c, const FileRequestMsg &m);
    QList<PeerRec> sourcesFor(const QByteArray &root, const QByteArray &asker, quint32 want);
};

} // namespace mx::ed3k
