// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX core: tracks uploads reported by every plugin (NetworkPlugin::uploadChanged /
// uploadFinished) for the lower Transfers pane. Final implementation (not part of the engine stub).
// Ids are made globally unique: "up:<net short name>:<plugin upload id>".
// Updates are coalesced to ≤ 2 per second per upload. Ended uploads become Completed (or keep
// Error / Cancelled / TimedOut: "Disconnected", "Cancelled by remote" ...) and leave the list by themselves:
// complete ones after transfers/clearCompleteUploadsSec with transfers/autoClearUploads, [ui-k] incomplete
// ones after transfers/clearIncompleteUploadsSec with transfers/clearIncompleteUploads. Both follow the
// settings live, also for the rows that ended before the change.
// [up-1] Their text is "Complete" only when the whole file was sent; any other normal end reads
// "Finished" or the plugin's own last word ("Cancelled by remote ...", "Stopped by the other side: ...").
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>

#include "mx/plugin.h"
#include "mx/types.h"

namespace mx {

class Database;
class Library;

class UploadTracker : public QObject {
    Q_OBJECT
public:
    explicit UploadTracker(Settings *settings, QObject *parent = nullptr);

    void attach(NetworkPlugin *plugin);          // listen to its upload signals
    void setLibrary(Library *library) { m_library = library; }   // per-file upload statistics
    // [iss-47] audit point 4: the uploads that sent file data, per network: bytes and how many, over every run (saved
    // with the other totals, in the stats table) and in this one. Each one that ends is a line in the log
    struct NetUploads {
        qint64 bytes = 0;
        qint64 sessions = 0;
        qint64 bytesThisRun = 0;
        qint64 sessionsThisRun = 0;
    };
    void setDatabase(Database *db);   // takes what was saved; what ends from now on is added to it
    QMap<Net, NetUploads> uploadTotals() const { return m_perNet; }
    // [iss-47] round 3: BitTorrent's bytes come from libtorrent's payload count of every torrent (what the rows'
    // "Uploaded" shows), told by the engine as it grows; an upload row of a peer that ends counts as one upload only (its
    // bytes are in that count already, and a row still open at the end of a run was never counted)
    void addTorrentBytes(qint64 bytes);

    QList<TransferInfo> uploads() const;
    int inContactCount() const;   // [iss-6] transferring, queued or connecting, without copying the list
    bool upload(const QString &id, TransferInfo *out) const;
    void clearUpload(const QString &id);         // remove a finished row (or cancel + remove a running one)
    void cancelUpload(const QString &id);        // ask the plugin to abort, then remove
    bool startNow(const QString &id);            // [glue-2] NetworkPlugin::startUploadNow
    bool setPriority(const QString &id, int priority);   // [glue-2] NetworkPlugin::setUploadPriority
    void clearFinished();
    int activeCount() const;
    // [up-1] the status of an upload that ended normally without sending the whole file
    static TypedText finishedUploadText() { return MX_TT("Finished"); }
    // [ui-k] an upload that ended before the other side had what it wanted: the rows of "Clear Incomplete"
    static bool isIncompleteEnd(TransferState s)
    {
        return s == TransferState::Cancelled || s == TransferState::TimedOut || s == TransferState::Error;
    }

signals:
    void uploadAdded(const mx::TransferInfo &t);
    void uploadChanged(const mx::TransferInfo &t);
    void uploadRemoved(const QString &id);
    // [ui-l] so many more bytes of this file were sent (every network but BitTorrent, whose torrents count
    // for themselves); negative: the last report had counted bytes that never left
    void bytesSent(const mx::FileHashes &file, qint64 bytes);

private:
    struct Item {
        TransferInfo info;
        QPointer<NetworkPlugin> plugin;
        QString pluginId;
        bool finished = false;
        bool dirty = false;
        qint64 endedMs = 0;   // m_clock when it ended
    };
    void onChanged(NetworkPlugin *p, const TransferInfo &t);
    void onFinished(NetworkPlugin *p, const QString &pluginId);
    void remove(const QString &id);
    void countBytes(NetworkPlugin *p, const QString &id, const TransferInfo &t);   // [ui-l]
    qint64 clearDueMs(const Item &item) const;   // [ui-k] m_clock time this ended row leaves, -1 = it stays
    void scheduleClear();
    void clearDue();
    static QString makeId(NetworkPlugin *p, const QString &pluginId);

    Settings *m_settings;
    Library *m_library = nullptr;
    Database *m_db = nullptr;                     // [iss-47]
    QMap<Net, NetUploads> m_perNet;               // [iss-47]
    QHash<QString, Item> m_items;
    QStringList m_order;
    QHash<QString, qint64> m_counted;   // [ui-l] bytes already said in bytesSent, per upload the plugin has not ended
    QTimer m_flush;
    QTimer m_clear;          // [ui-k] the next ended row to leave the list
    QElapsedTimer m_clock;
};

} // namespace mx
