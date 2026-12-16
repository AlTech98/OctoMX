// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine: [ui-l] how much was uploaded of every file, over all networks together (the "Uploaded"
// and "Ratio" columns of the Transfers lists).
//
// Every byte is counted in exactly one place:
//   * BitTorrent: libtorrent counts per torrent and keeps it in the resume data. The sum of a torrent
//     that leaves the session is taken over here, so the same torrent added again goes on from it.
//   * every other network: here, by the file's hashes (UploadTracker::bytesSent).
// Stored in the database (kv, ns "fileUploads"), at most every 10 seconds.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QSet>
#include <QtCore/QTimer>


#include "mx/types.h"

namespace mx {
class Database;
class TorrentBackend;
}

namespace mx::engine {

class UploadTotals {
public:
    explicit UploadTotals(Database *db);

    void load();                       // once; the first time with what the library counted until now
    // file: path = where it lies (empty = not known; kept from before)
    void add(const FileHashes &file, qint64 bytes, const QString &path = QString());
    void addTorrent(const QString &torrentId, qint64 total, qint64 session);   // it left the session
    // [lt-1] the same for a shared file seeded as a torrent: kept with the file, so it is still there when
    // the file comes back as another torrent (a new name)
    void addSeed(const FileHashes &file, qint64 total, qint64 session, const QString &path);
    void flush();
    void setClosing() { m_closing = true; flush(); }   // from now on every change is written at once

    using Ids = QSet<int>;
    Ids ofFile(const FileHashes &file) const;
    Ids ofTorrent(const QString &torrentId) const;
    Ids at(const QString &path) const;            // the file at exactly this path
    Ids below(const QString &dir) const;          // the files in this folder
    QString pathOf(int id) const { return m_entries.value(id).path; }
    void sum(const Ids &ids, qint64 *total, qint64 *session) const;
    // the same place always gives the same text (links in its folder are followed; folders are remembered)
    QString place(const QString &path) const;
    // [audit-611] the profile sweep (core/profile_sweep.h): a copy of every entry, judged on the sweep's thread; then
    // the ones nothing refers to are dropped, unless they counted more since the copy. Returned are their keys in the
    // database, which the sweep deletes on its own thread (only rows not written since the copy).
    struct SweepEntry {
        int id = 0;
        QString key;
        FileHashes hashes;
        QString path;
        qint64 total = 0;
    };
    QList<SweepEntry> sweepCopy() const;
    QStringList drop(const QList<SweepEntry> &dead);

private:
    struct Entry {
        QString key;          // in the database
        FileHashes hashes;    // no BitTorrent ones
        QString path;
        qint64 total = 0;
        qint64 session = 0;
    };
    int newEntry(const QString &key, const FileHashes &hashes);
    void index(int id);
    void changed(const QString &key);

    Database *m_db;
    QHash<int, Entry> m_entries;
    QHash<QByteArray, int> m_byHash;   // kind letter + hash
    QHash<QString, int> m_byKey;
    QSet<QString> m_dirty;             // keys to write (gone from m_byKey: to delete)
    QTimer m_timer;
    int m_next = 1;
    bool m_closing = false;
    mutable QHash<QString, QString> m_folders;
};

// A download as fileTraffic() needs it: its row and the torrents that hold its data.
struct TrafficRow {
    TransferInfo info;
    QStringList torrents;
};
QHash<QString, FileTraffic> fileTraffic(const QList<TrafficRow> &downloads, const QList<TransferInfo> &uploads,
                                        const TorrentBackend *torrents, const UploadTotals &totals);

} // namespace mx::engine
