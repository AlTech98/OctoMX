// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: the upload queue. A user asks for a file (by the path our list gave it), waits for a slot
// and is then asked whether the file may come; we open the file connection and send from the offset
// the user names. Slots are the shared ones (mx::UploadSlots) when the core gives them.
#pragma once

#include "slsk_proto.h"

#include "mx/plugin.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>

#include <memory>
#include <vector>

class QTcpSocket;

namespace mx::slsk {

class PeerLink;
class SoulseekPlugin;

class UploadQueue : public QObject {
    Q_OBJECT
    struct Up;
    using UpPtr = std::shared_ptr<Up>;
public:
    explicit UploadQueue(SoulseekPlugin *plugin);
    ~UploadQueue() override;

    // A user asks for a file. false = refused (the user is told, unless `legacy`: the caller answers)
    bool request(PeerLink *l, const QByteArray &rawPath, bool legacy = false);
    void answered(const QString &user, quint32 token, bool yes, const QString &why);
    bool makePlace(int mine);
    int place(const QString &user, const QString &path) const;   // 1 = next, 0 = not in the queue
    void cancel(const QString &id);
    bool startNow(const QString &id);
    bool setPriority(const QString &id, int priority);
    void dropRefused();              // files no longer shared, users now ignored
    void wentOffline();
    // [share-gnut] the server connection is lost and is made again by itself: uploads that are sending go on
    // (their connections are the users' own), the queue keeps its order, the ones being asked or dialled go
    // back to their places at the front (no try counted). Returns how many go on and how many wait.
    QPair<int, int> serverLost();
    void cameOnline() { promote(); }
    void tick();
    int slotTotal() const;
    int queued() const;
    bool knows(const QString &user) const;
    bool busyWith(const QString &user) const;   // a file of his is being asked for, made ready or sent
    int running() const;
    bool slotFree() const;
    QList<mx::TransferInfo> rows() const;
    QList<mx::MapNode> mapNodes(QSet<QString> *users) const;   // [maps-1] slsk_map.cpp: the file connections; who has a file in the queue

public slots:
    void promote();
    void promoteSoon() { if (!m_soon.isActive()) m_soon.start(0); }

private:
    enum Stage { Waiting, Asking, Dialling, Sending, Ending };
    struct Up {
        QString id, user, path;
        QByteArray rawPath;          // as the user wrote it: sent back the same way
        mx::SharedFile file;
        Stage stage = Waiting;
        quint32 token = 0;
        int priority = 0, fails = 0, shownRank = -1;
        bool forced = false, slot = false;
        qint64 since = 0, notBefore = 0;
        bool asked = false;          // [share-gnut] the TransferRequest went out: `since` is when
        QPointer<QTcpSocket> sock;
        bool throttled = false;      // [slots-615] the limit holds it back: the queue's one retry asks again
        quint32 ip = 0;              // who asked
        QByteArray offsetBytes;
        bool sending = false;
        qint64 pos = 0, sent = 0, start = 0, startedAt = 0, rateBytes = 0, rateAt = 0;
        int rate = 0;
        mx::TransferInfo info;
    };

    UpPtr byId(const QString &id) const;
    void begin(const UpPtr &u);
    void dial(const UpPtr &u);
    void onData(const UpPtr &u);
    void pump(const UpPtr &u);
    void throttle(const UpPtr &u);   // [slots-615]
    void retry();
    void socketEnded(const UpPtr &u);
    void putBack(const UpPtr &u, const mx::TypedText &why);
    void end(const UpPtr &u, mx::TransferState st, const mx::TypedText &text);
    void tellDenied(const UpPtr &u, const QString &why);
    void release(const UpPtr &u);
    void report(const UpPtr &u, mx::TransferState st, const mx::TypedText &text);
    void reportQueue();
    void sortQueue();

    SoulseekPlugin *m_p;
    QList<UpPtr> m_ups;              // in queue order
    int m_next = 1;
    bool m_promoting = false;
    QTimer m_soon;
    QElapsedTimer m_clock;
    // [slots-615] the one retry of the upload limit for all the uploads it holds back, precise, every 25 ms: they are
    // pumped in turns, a different one first each time (the one after the one that came first last time). With a timer
    // each, at the same period, the one whose timer came first took the tokens every time (three uploads at 300 KB/s
    // had 299, 1 and 0 KiB/s)
    QTimer m_retry;
    quintptr m_lastFirst = 0;
};

} // namespace mx::slsk
