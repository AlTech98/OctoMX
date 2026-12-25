// SPDX-License-Identifier: GPL-3.0-or-later
// Gnutella module: HTTP/1.1 upload server session (one per incoming or pushed connection):
// /uri-res/N2R?urn:sha1:..., /get/<index>/<name>, /uri-res/N2X (THEX), browse host ("GET /" with
// Accept: application/x-gnutella-packets), Range, remote queueing (X-Queue / PARQ X-Queued),
// alt-locs, rate limiting through the shared RateLimiter.
#pragma once

#include "gnut_headers.h"
#include "gnut_http.h"
#include "gnut_util.h"
#include "mx/plugin.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>

class QTcpSocket;

namespace mx::gnut {

class UploadSession;

// [slots-615] The one retry of the upload limit for all the uploads of the plugin it holds back, precise, every 25 ms:
// they are pumped in turns, a different one first each time (the one after the one that came first last time). With a
// pump timer each, at the same period, the one whose timer came first took the tokens every time (three uploads at
// 300 KB/s had 299, 1 and 0 KiB/s)
class UploadTurns : public QObject {
public:
    explicit UploadTurns(QObject *parent = nullptr);
    void hold(UploadSession *s);   // s asks the limiter again at the next retry, not before
private:
    void retry();
    QTimer m_retry;
    QList<QPointer<UploadSession>> m_held;
    quintptr m_lastFirst = 0;
};

class ServeHost {
public:
    virtual ~ServeHost() = default;
    virtual mx::LibraryAccess *library() = 0;
    virtual mx::RateLimiter *limiter() = 0;
    virtual UploadTurns *uploadTurns() { return nullptr; }   // [slots-615] none: a pump timer of each upload
    virtual QString userAgent() const = 0;
    virtual bool sharedBySha1(const QByteArray &sha1, mx::SharedFile *out) = 0;
    virtual bool sharedByTth(const QByteArray &tth, mx::SharedFile *out) = 0;
    virtual bool sharedByIndex(quint32 index, mx::SharedFile *out) = 0;
    virtual quint32 indexOf(const mx::SharedFile &f) = 0;
    // Upload slot for `key` (peer ip + file). 1 = granted, 0 = queued (*q filled), -1 = refused.
    virtual int acquireSlot(UploadSession *s, const QString &key, const QString &parqId, QueueInfo *q) = 0;
    virtual void releaseSlot(UploadSession *s) = 0;
    virtual bool browseAllowed(const HostPort &peer) = 0;
    virtual QList<QByteArray> browsePackets() = 0;         // encoded QueryHit messages of our share
    // THEX of a shared file: DIME bytes, or empty + *retryAfter > 0 while it is being computed
    virtual QByteArray thexFor(const mx::SharedFile &f, int *retryAfter) = 0;
    virtual QByteArray tthFor(const mx::SharedFile &f) = 0;  // known TTH root (library or computed)
    virtual QList<HostPort> altLocsFor(const QByteArray &sha1, const HostPort &exclude) = 0;
    virtual void addAltLocs(const QByteArray &sha1, const QList<HostPort> &hosts) = 0;
    virtual void reportUpload(const mx::TransferInfo &t) = 0;
    virtual void reportUploadFinished(const QString &id) = 0;
    virtual void noteIncomingHttp(const HostPort &peer, const QString &what) = 0;   // log / stats
    // [share-gnut] per-file traces: a request for a shared file, bytes of it written to the downloader
    virtual void noteFileRequest(const mx::SharedFile &f) { Q_UNUSED(f) }
    virtual void noteFileBytes(const mx::SharedFile &f, qint64 bytes) { Q_UNUSED(f) Q_UNUSED(bytes) }
    // [share-gnut] round 2: the downloader is ourselves (its X-Node is one of our endpoints, its
    // X-FW-Node-Info names our GUID): not served
    virtual bool isSelf(const HostPort &a, const QByteArray &guid) const { Q_UNUSED(a) Q_UNUSED(guid) return false; }
};

class UploadSession : public QObject {
    Q_OBJECT
public:
    // `sock` is connected; `initial` = bytes already read from it (the start of the first request).
    UploadSession(ServeHost *host, QTcpSocket *sock, const QByteArray &initial, bool pushed, QObject *parent = nullptr);
    ~UploadSession() override;
    QString uploadId() const { return m_uploadId; }
    HostPort peer() const { return m_peer; }
    void cancel();                                      // abort (cancelUpload)
    // [net-3] the file left the shares: stop, say why ([net-611] folderOff: it is shared, only its folder is switched off
    // for Gnutella)
    void stopNotShared(bool folderOff = false);
    const mx::SharedFile &file() const { return m_file; }   // [net-3] the file of the last request
    bool transferring() const { return m_remaining > 0; }
    const mx::TransferInfo &transferInfo() const { return m_info; }   // [glue-3] for queue rows
    QString slotKey() const { return m_slotKey; }                       // [glue-3] "ip/sha1" of the last request
    void pumpHeld();                                    // [slots-615] the plugin's retry: asks the limiter again

signals:
    void finished();                                    // connection gone; deleteLater() follows

private:
    void onReadyRead();
    void writeMeta(const QByteArray &bytes);   // [glue-3] metered header write
    void handleRequest(const HeaderBlock &req);
    void serveFile(const HeaderBlock &req, const mx::SharedFile &f, bool head);
    void serveThex(const HeaderBlock &req, const mx::SharedFile &f, bool head);
    void serveBrowse(const HeaderBlock &req, bool head);
    void sendSimple(int code, const QString &reason, const QList<QPair<QString, QString>> &extra = {},
                    const QByteArray &body = QByteArray(), bool close = false);
    void pump();
    void throttle(int ms);   // [slots-615] held back by the limit: the plugin's one retry, else the pump timer
    void endUpload(mx::TransferState st, const mx::TypedText &text);
    void report(bool force);
    void closeNow();

    ServeHost *m_host;
    QTcpSocket *m_sock;
    HostPort m_peer;
    bool m_pushed;
    HeaderReader m_hdr;
    QTimer m_idle, m_pumpTimer, m_reportTimer;
    bool m_closeAfter = false;
    bool m_haveSlot = false;
    bool m_queued = false;
    QString m_slotKey;        // [glue-3] last answer was "Queued": the row belongs to the queue entry
    // current body
    mx::SharedFile m_file;
    qint64 m_offset = 0, m_remaining = 0;
    // upload session (per file)
    QString m_uploadId;
    QByteArray m_uploadSha1;
    qint64 m_sentTotal = 0;
    qint64 m_rateBytes = 0;
    int m_rateBps = 0;
    QElapsedTimer m_rateClock;
    QString m_peerAgent;
    mx::TransferInfo m_info;
    bool m_done = false;
    bool m_held = false;     // [slots-615] waits for the plugin's retry: nothing else asks the limiter meanwhile
};

} // namespace mx::gnut
