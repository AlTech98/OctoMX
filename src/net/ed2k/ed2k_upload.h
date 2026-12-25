// SPDX-License-Identifier: GPL-3.0-or-later
// Serving our shared files to other eD2k clients: answers file requests, keeps a fair FIFO
// upload queue (longest waiting first), hands out a configurable number of slots, sends
// OP_QUEUERANKING, reads blocks through LibraryAccess and sends them (zlib-compressed when that
// helps and the peer supports it), honouring the shared RateLimiter.
#pragma once

#include "ed2k_io.h"
#include "ed2k_packet.h"
#include "ed2k_util.h"

#include "mx/types.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>

#include <atomic>

namespace mx::ed2k {

class Ed2kCore;
class PeerConnection;

class UploadManager : public QObject {
    Q_OBJECT
public:
    explicit UploadManager(Ed2kCore *core);
    ~UploadManager() override;

    void handlePacket(PeerConnection *pc, const Packet &p);
    // OP_REASKFILEPING from a queued client (client UDP)
    void handleUdpReask(quint32 ip, quint16 port, const QByteArray &payload, bool obfuscated);
    int udpReasksAnswered() const { return m_udpReasks; }
    void peerConnected(PeerConnection *pc);      // handshake done (maybe a queued client came back)
    void peerClosed(PeerConnection *pc);
    void stop();
    // [net-3] the shared files changed: a client asking for (or receiving) a file that is no longer
    // shared is told "no such file" and leaves the queue; a running upload of it stops
    void sharedFilesChanged();
    void slotsFreed();   // [net-3] the shared pool has room again

    int activeUploads() const;
    int queueLength() const { return int(m_waiting.size()); }
    qint64 totalUploaded() const { return m_totalUploaded; }
    int rateBps() const;
    // [glue-3] queued clients are reported as uploads in state Queued (same id while the slot is
    // granted); the Transfers page can force a slot, reorder the queue or drop a client
    bool startUploadNow(const QString &uploadId);        // false: unknown / not waiting
    bool setUploadPriority(const QString &uploadId, int priority);   // -1 back ... 1 front
    bool cancelUpload(const QString &uploadId);          // drop a waiting client or end a session
    QStringList waitingUploadIds() const;                // queue order (tests)
    // [share-ed2k] r2 tests: how long a slot may ask for nothing before it is given back, and how long its client
    // is then not offered a slot again (45 s and 90 s)
    static void setNoRequestTimesForTests(qint64 idleMs, qint64 holdMs);
    int packedBlocks() const { return m_packedBlocks; }   // blocks sent zlib-compressed
    // [aich-615] the limits of OP_AICHREQUEST, all by the client's IP address (never its user hash, which it chooses):
    // computations at once (all clients), one at a time per address; kAichPerIp part computations per address in
    // kAichPerIpWindowMs and kAichPerMinute in any minute for all (each reads one 9.28 MB part: at most about 56 MB a
    // minute in all, 28 MB per address in 10 minutes); beyond them "not available" at once, nothing read. An answer and
    // a refusal are kept (asked again meanwhile: the same again, nothing read), at most kAichKept of them, the oldest
    // dropped first
    static constexpr int kAichJobs = 2, kAichKept = 64, kAichPerIp = 3, kAichPerMinute = 6;
    static constexpr qint64 kAichPerIpWindowMs = 10LL * 60 * 1000;
    static constexpr qint64 kAichKeepMs = 10LL * 60 * 1000, kAichRefusalKeepMs = 60LL * 1000;
    // [aich-615] r2 tests: other numbers for kAichPerIp and kAichPerMinute (one address on loopback asks for many parts)
    static void setAichLimitsForTests(int perIp, int perMinute);
    static void setMaxQueueForTests(int n);   // [kad-616] the queue's length (1000)
    // [kad-616] r4 a client waits in our upload queue with this connection as its way to a slot (a LowID one has no
    // other: a source that ends must not close it under the client)
    bool queuedOn(const PeerConnection *pc) const;
    int plainBlocks() const { return m_plainBlocks; }

private:
    struct Block { qint64 start = 0, end = 0; };
    struct Client {
        QString key;                 // userhash hex or ip:port
        QPointer<PeerConnection> pc;
        QPointer<PeerConnection> askedOn;   // asked for the file on a second connection while the session ran on `pc`
        QByteArray askedHash;
        QByteArray userHash;
        quint32 ip = 0;
        quint16 port = 0;
        quint16 udpPort = 0;
        quint8 udpVersion = 0;
        bool cryptUdp = false;
        quint8 cryptOptions = 0;       // [enc-1] supports 0x01 / requests 0x02 / requires 0x04 (hello)
        bool lowId = false;
        QString name, software;
        QByteArray fileHash;
        mx::SharedFile file;
        qint64 waitingSinceMs = 0;
        qint64 lastAskMs = 0;
        bool uploading = false;
        bool addNextConnect = false;
        bool connectingBack = false;
        QList<Block> blocks;          // requested, not yet sent
        QList<Block> sentBlocks;      // recently sent (dedupe of re-requested blocks)
        QList<Block> askedRanges;     // [share-ed2k] r2 the last ranges asked, as asked (log of a slot that stops asking)
        qint64 holdUntilMs = 0;       // [share-ed2k] r2 its slot asked for nothing: no slot offered before this
        bool askAgain = false;        // [kad-616] its slot on the kept buddy link asked for nothing: none until it asks
        qint64 queuedBytes = 0;       // payload handed to the socket this session
        bool sessionOver = false;
        qint64 sessionBytes = 0;
        qint64 sessionStartMs = 0;
        qint64 lastRequestMs = 0;
        QString uploadId;
        qint64 rateWindowBytes = 0;
        int rateBps = 0;
        bool compress = false;
        bool i64 = false;
        int counter = 0;
        bool readPending = false;     // a block is being read / packed on the worker thread
        bool partial = false;         // the file is a running download: serve verified parts only
        int priority = 0;             // [glue-3] queue priority (-1, 0, 1)
        bool forced = false;          // [glue-3] "Start Transfer": slot regardless of the slot count
        int reportedRank = -1;        // [glue-3] last rank reported to the core
        mx::TypedText endText;              // [net-3] why the session ended (the row's last word), empty = finished
        qint64 logBytes = 0;                // [limit-616] sessionBytes and the waits of its connection at the last log line
        qint64 logLimitMs = 0, logSocketMs = 0, logDataMs = 0;
        qint64 readMs = 0, readSinceMs = 0, logReadMs = 0;   // [limit-616] r2 time with a read of ours on its way
        int requests = 0, logRequests = 0;                  // [limit-616] r2 block requests received
    };
    void logUploads();                      // [limit-616] the upload log line, every 10 s under a shared limit
    struct ReadJob { QString key; int counter = 0; Block block; };
    void startRead(Client &c, const Block &b);
    void onReadDone(const ReadJob &job, const QList<QPair<QByteArray, qint64>> &packets, bool ok, bool packed);

    bool lookupFile(const QByteArray &hash, mx::SharedFile *out) const;
    Client *clientFor(PeerConnection *pc, bool create);
    void onStartUpload(PeerConnection *pc, const QByteArray &hash);
    void onRequestParts(PeerConnection *pc, const Packet &p, bool i64);
    void answerFileName(PeerConnection *pc, const QByteArray &hash, Reader &extInfo, const mx::SharedFile &f);
    void answerFileStatus(PeerConnection *pc, const mx::SharedFile &f);
    void answerHashset(PeerConnection *pc, const QByteArray &hash);
    void answerMultiPacket(PeerConnection *pc, const Packet &p);
    void sendNoFile(PeerConnection *pc, const QByteArray &hash);
    // [share-ed2k] 4 a client asked for a file: counted, and one log line per connection and file
    void noteFileRequest(PeerConnection *pc, const QByteArray &hash);
    // [share-ed2k] 1b OP_REQUESTSOURCES (version 0) / OP_REQUESTSOURCES2 (its version): the sources we know
    void answerSources(PeerConnection *pc, const QByteArray &hash, quint8 sx2Version);
    // [share-ed2k] 1b the parts a client has of the file it asks for (its extended info): empty = not known
    static void rememberParts(PeerConnection *pc, const QByteArray &hash, const QList<bool> &parts);
    static QList<bool> partsOf(const PeerConnection *pc, const QByteArray &hash);
    // [share-ed2k] B4 the part hashes of a shared file the library has none for, computed from the file
    void computeHashset(const mx::SharedFile &f);
    void onHashsetComputed(const QByteArray &hash, const QList<QByteArray> &parts);
    // [aich-615] OP_AICHREQUEST: the recovery data of one part of a complete shared file (eMule's OP_AICHANSWER), its
    // block hashes read from the disk on m_aichPool; a refusal is eMule's "not available" (OP_AICHANSWER, the file hash)
    void answerAichRequest(PeerConnection *pc, const Packet &p);
    void refuseAich(PeerConnection *pc, const QByteArray &hash, int part, const QString &why);
    void sendAich(PeerConnection *pc, const QByteArray &hash, int part, const QByteArray &payload, bool kept);
    void computeAich(const mx::SharedFile &f, quint16 part, const QList<QByteArray> &partHashes, const QByteArray &key);
    struct AichDone { QByteArray payload; QString why; qint64 atMs = 0; };   // payload empty: refused for `why`
    void storeAichDone(const QByteArray &key, const AichDone &done);
    void onAichComputed(const QByteArray &key, const mx::SharedFile &f, quint16 part, const QList<QByteArray> &partHashes,
                        const QList<QByteArray> &blocks);
    void process();
    bool slotFree();          // [net-3] the shared pool, or eD2k's own slot count
    void reportWaiting();     // [net-3] how many queued clients could start now (the pool's fairness)
    int startableWaiting() const;   // [limit-616] r2b queued clients that could start now (connected, or HighID)
    void startSession(Client &c);
    void countSentOn(Client &c);   // [up-1] the session's byte counter follows its connection
    void endSession(Client &c, const QString &why, bool requeue);
    void pumpClient(Client &c);
    void sendRanks();
    void enqueue(Client &c);                  // [glue-3] add to m_waiting (priority order) + report Queued
    void dropClient(const QString &key);      // [glue-3] remove a waiting client (+ uploadFinished)
    void sortWaiting();
    void reportQueue();
    Client *clientByUploadId(const QString &uploadId);
    QHash<QString, qint64> m_blocked;         // [glue-3] key → cancelled until (ms), no re-queue
    void report(Client &c, bool finished = false);
    void tick();
    mx::TransferInfo info(const Client &c) const;
    QList<QByteArray> partHashes(const mx::SharedFile &f) const;

    Ed2kCore *m_core;
    QHash<QString, Client> m_clients;    // uploading + waiting, by key
    QList<QString> m_waiting;            // FIFO order of waiting keys
    QTimer m_tick;
    int m_logTicks = 0;   // [limit-616]
    QElapsedTimer m_clock;
    qint64 m_totalUploaded = 0;
    int m_counter = 0;
    QList<qint64> m_slotsFigures;   // [limit-616] the figures of the slots line of the log as last written, and when
    QString m_slotsPool;
    qint64 m_slotsLineMs = 0;
    int m_packedBlocks = 0, m_plainBlocks = 0;
    int m_udpReasks = 0;
    QThreadPool m_pool;               // disk reads + compression of upload blocks
    QHash<QString, qint64> m_sxAskedMs;   // [share-ed2k] 1b client key -> when it last got sources from us
    // [share-ed2k] B4 computed part hashes (verified against the file hash), the clients waiting for them, and
    // when a computation failed (not tried again for 10 minutes)
    QHash<QByteArray, QList<QByteArray>> m_computedParts;
    QHash<QByteArray, QList<QPointer<PeerConnection>>> m_hashsetWaiting;
    QHash<QByteArray, qint64> m_hashsetFailedMs;
    // [aich-615] OP_AICHREQUEST, by file hash + part (2 bytes): the clients waiting for a computation (its connection
    // and IP address), the job each address waits for (one at a time), what was answered or refused a moment ago,
    // when computations started (per address and for all)
    QHash<QByteArray, QList<QPair<QPointer<PeerConnection>, quint32>>> m_aichWaiting;
    QHash<quint32, QByteArray> m_aichIpJob;
    QHash<QByteArray, AichDone> m_aichDone;
    QHash<quint32, QList<qint64>> m_aichIpStarts;
    QList<qint64> m_aichStarts;
    std::atomic<bool> m_aichStop{false};   // [aich-615] r2 set when the manager goes: a reading job stops within 1 MiB
    QThreadPool m_aichPool;           // never the upload's pool: a running upload's reads do not wait behind it
};

} // namespace mx::ed2k
