// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: UI-facing service interfaces.
// The UI talks ONLY to these (obtained from mx::Core). Two implementations exist:
//   * the real one (src/core + network plugins)
//   * the mock one (src/mock) with canned WinMX-like data, used for --demo and UI screenshots.
// Threading: every method is called on the main (GUI) thread and every signal is emitted on the
// main thread. Implementations must never block: long work is asynchronous.
// Owner: coordinator. Additive changes only.
#pragma once

#include <QtCore/QObject>
#include <QtCore/QSet>
#include <functional>
#include "mx/diagnostics.h"
#include "mx/trackers.h"
#include "mx/publish_info.h"
#include "mx/folder_nets.h"   // [net-611]
#include "mx/network_map.h"   // [maps-1]
#include "mx/types.h"
#include "mx/ui_text.h"

namespace mx {

class I2p;

// ---------------------------------------------------------------- settings
// Typed key/value store with defaults, persisted in <profile>/settings.json (or ini).
// Keys are slash-separated paths, e.g. "transfers/maxDownloads". The catalogue of keys, types,
// defaults and ranges lives in mx/settings_keys.h + src/api/settings_schema.cpp so the Settings dialog, the engine and
// the plugins agree.
class Settings : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual QVariant value(const QString &key) const = 0;            // falls back to schema default
    virtual void setValue(const QString &key, const QVariant &v) = 0; // persists (debounced), emits changed
    virtual QVariant defaultValue(const QString &key) const = 0;
    virtual QStringList keys(const QString &prefix = QString()) const = 0;
    virtual void resetToDefaults(const QString &prefix = QString()) = 0;
    virtual void sync() = 0;                                          // flush to disk now, and wait until it is there
    // [freeze-611] flush to disk now without waiting for the disk (the file is written by a thread of its own)
    virtual void save() { sync(); }
    // convenience
    bool    b(const QString &k) const { return value(k).toBool(); }
    int     i(const QString &k) const { return value(k).toInt(); }
    qint64  i64(const QString &k) const { return value(k).toLongLong(); }
    QString s(const QString &k) const { return value(k).toString(); }
    QStringList sl(const QString &k) const { return value(k).toStringList(); }
signals:
    void changed(const QString &key, const QVariant &value);
};

// ---------------------------------------------------------------- networks page
class NetworkService : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual QList<NetworkStatus> networks() const = 0;       // one per protocol, fixed order
    virtual NetworkStatus status(Net n) const = 0;
    virtual ConnState overallState() const = 0;              // Connected if any network is usable
    virtual QString overallHeadline() const = 0;             // "Ready" / "Connecting..." / "Offline"
    virtual QString overallDetail() const = 0;               // "You can search and download now."
    virtual void connectAll() = 0;
    virtual void disconnectAll() = 0;
    virtual void setEnabled(Net n, bool on) = 0;             // persisted
    virtual bool isEnabled(Net n) const = 0;
    virtual void connectNetwork(Net n) = 0;
    virtual void disconnectNetwork(Net n) = 0;
    // servers / bootstrap nodes / hubs known per network (the black "protocol networks" list)
    virtual QList<ServerEntry> servers(Net n = Net::Unknown) const = 0;
    virtual void addServer(Net n, const QString &address, const QString &name = QString()) = 0;
    virtual void removeServer(Net n, const QString &id) = 0;
    virtual void connectServer(Net n, const QString &id) = 0;
    virtual void disconnectServer(Net n, const QString &id) = 0;
    // identity
    virtual QString screenName() const = 0;
    virtual void setScreenName(const QString &name) = 0;
    // title-bar numbers: P = connected peers/servers, S = known sources, plus any others
    virtual QString titleSummary() const = 0;                // "Online P=5 S=12"

    // ---- [added by glue-2] (all have defaults so the mock core keeps compiling)
    // The title-bar / status-box numbers as fields. Default: parsed from titleSummary()
    // ("P=", "S=", "spm=") and networks().
    virtual NetworkSummary summary() const;
    // Change a server's address / name (Networks ▸ Edit). Default: remove + add. Returns false if
    // the network has no such server.
    virtual bool editServer(Net n, const QString &id, const QString &address, const QString &name = QString())
    {
        removeServer(n, id);
        addServer(n, address, name);
        return true;
    }
    // Import a server list file (eD2k server.met, binary, or a text file with one "host:port"
    // [name] per line). Returns the number of servers added/updated, or -1 if unreadable/unsupported.
    virtual int importServerList(Net n, const QString &filePath) { Q_UNUSED(n) Q_UNUSED(filePath) return -1; }
    // Recent server messages (newest last; ≤ 200 per network). Net::Unknown = all networks.
    virtual QList<ServerMessage> serverMessages(Net n = Net::Unknown) const { Q_UNUSED(n) return {}; }
    // Measure the round trip to a user (TCP connect time to its address, or the network's own ping).
    // Answer: userPinged(u, ms) with ms = -1 when unreachable / not pingable.
    virtual void pingUser(const UserRef &u) { Q_UNUSED(u) }
    // [i2p-1] the I2P router (mx/i2p.h); null: this core has none. Its changed() tells when the state changed
    virtual I2p *i2p() const { return nullptr; }
    // [maps-1] the maps of the Networks page (mx/network_map.h). In these calls Net::Unknown stands for I2P, which is no Net
    virtual QList<Net> maps() const { return {}; }                           // the networks that have one
    virtual void watchMaps(const QSet<Net> &nets) { Q_UNUSED(nets) }         // instead of those named before
    virtual NetworkMap networkMap(Net n) const { Q_UNUSED(n) return {}; }    // as last read; empty while not watched
    virtual MapHistory mapHistory(Net n) const { Q_UNUSED(n) return {}; }    // the counters of the last hour
signals:
    void networkMapChanged(mx::Net n);                                       // [maps-1] at most once a second
    void networkChanged(const mx::NetworkStatus &st);
    void overallChanged();
    void serversChanged(mx::Net n);
    void screenNameChanged(const QString &name);
    // [added by glue-2]
    void summaryChanged();                                   // summary() numbers changed (≤ 1/s)
    void serverMessageReceived(const mx::ServerMessage &m);
    void userPinged(const mx::UserRef &u, int ms);
};

// ---------------------------------------------------------------- search page
class SearchService : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual quint32 startSearch(SearchQuery q) = 0;          // returns the id; results arrive async
    virtual void stopSearch(quint32 id) = 0;                 // stop receiving (keeps results)
    virtual void closeSearch(quint32 id) = 0;                // forget it
    virtual bool isRunning(quint32 id) const = 0;
    virtual QList<SearchHit> hits(quint32 id) const = 0;     // merged, current state
    virtual QStringList history() const = 0;                 // recent search strings (persisted)
    virtual void clearHistory() = 0;
    // [added by core] Fetch the file list of a bundle hit (torrent) lazily; when it arrives the hit's
    // `files` are filled and hitsChanged is emitted for it. No-op if unsupported.
    virtual void requestBundleFiles(quint32 id, const QString &hitKey) { Q_UNUSED(id) Q_UNUSED(hitKey) }
    // [added by glue-2] Search by hash: `linkOrHash` is a magnet:, ed2k:// link, or a raw hash
    // (32 hex = eD2k, 40 hex / 32 base32 = BitTorrent info-hash or SHA-1, 39 base32 = TTH,
    // 64 hex = SHA-256, optionally prefixed "ed2k:", "sha1:", "btih:", "tth:", "urn:..."). The
    // result is ONE hit for that file whose sources grow as networks answer. Returns the search
    // id like startSearch(). Default: a keyword search for the text.
    virtual quint32 searchHash(const QString &linkOrHash)
    {
        SearchQuery q;
        q.text = linkOrHash;
        return startSearch(q);
    }
    // [added by glue-2] Ping the sources of these hits; every answer updates SearchSource::pingMs
    // (-1 = unreachable) and sets extra["pinged"]=true, delivered through hitsChanged.
    virtual void pingHits(quint32 id, const QStringList &hitKeys) { Q_UNUSED(id) Q_UNUSED(hitKeys) }
    // [iss-2] the sources of this search that had more matches than they delivered, one entry per
    // source (empty = everything that matched arrived, as far as the sources tell). Kept while the
    // search is open, also after stopSearch().
    virtual QList<SearchCut> searchCuts(quint32 id) const { Q_UNUSED(id) return {}; }
    // [parent-files] the file list of a torrent a row comes from, whatever the search holds: from what is known (the
    // searches, the lists fetched before, the torrents of the BitTorrent network), the .torrent of a web index, Rats
    // and other users, and (ask.swarm is ignored: the core decides) the BitTorrent swarm. Returns a ticket (0: this core
    // cannot); then torrentFilesProgress (what is asked now, again when it changes), and exactly one of
    // torrentFilesReady / torrentFilesFailed, unless cancelTorrentFiles(ticket) came first.
    virtual quint32 fetchTorrentFiles(const TorrentFilesAsk &ask) { Q_UNUSED(ask) return 0; }
    virtual void cancelTorrentFiles(quint32 ticket) { Q_UNUSED(ticket) }
    // [parent-files] the file list of this torrent (v1 info hash or the first 20 bytes of a v2 one) if it is known now,
    // without asking anyone (empty: not known)
    virtual QList<BundleFile> knownTorrentFiles(const QByteArray &id) const { Q_UNUSED(id) return {}; }
signals:
    // [parent-files] answers to fetchTorrentFiles(): asked = one line per source asked now (shown in the window)
    void torrentFilesProgress(quint32 ticket, const QStringList &asked);
    void torrentFilesReady(quint32 ticket, const QString &name, const QList<mx::BundleFile> &files);
    void torrentFilesFailed(quint32 ticket, const QString &reason);
    void searchCutsChanged(quint32 id);                      // [iss-2] searchCuts(id) changed
    // A hit is new or was updated (more sources merged in). Identified by (queryId, key).
    void hitsChanged(quint32 id, const QList<mx::SearchHit> &addedOrUpdated);
    void searchProgress(quint32 id, mx::Net net, const QString &text); // "Kad: 37 results"
    void searchFinished(quint32 id);                         // every network done or timed out
    // [added by core] Rows absorbed into another hit (a later hit proved two rows are the same file):
    // remove these keys; the surviving row arrives in a hitsChanged right after.
    void hitsRemoved(quint32 id, const QStringList &keys);
    // [added by engine-4] answer to requestBundleFiles() when no network can deliver the file list
    // (index-only torrent nobody answers for, no info-hash, timeout ~20 s). The UI should then offer
    // the whole bundle (downloadHit() with no file selection downloads every file).
    void bundleFilesUnavailable(quint32 id, const QString &hitKey, const QString &reason);
};

// ---------------------------------------------------------------- transfers page
class TransferService : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // Starts (or joins, if the same file is already downloading) a download. Returns transfer id.
    virtual QString download(const DownloadRequest &req) = 0;
    // [ask-files] askFiles: as DownloadRequest::askFiles (the window's requests)
    virtual QString downloadHit(const SearchHit &hit, const QString &saveDir = QString(), bool askFiles = false) = 0;
    virtual QString downloadUri(const QString &uri, const QString &saveDir = QString()) = 0;
    // [ask-612] the window's starts: between setStartMode(...) and clearStartMode() every request is taken with this
    // DownloadRequest::ifExists (the window: IfExists::Ask) and, with again, as DownloadRequest::again. The local API, the
    // command line and the program's own starts never set it (their default: IfExists::NewName)
    virtual void setStartMode(int ifExists, bool again) { Q_UNUSED(ifExists) Q_UNUSED(again) }
    virtual void clearStartMode() {}
    // [ask-612] what of this request is here already: the library's file or a finished download's file of the same file
    // by a hash they share. Looks at no disk (the window checks the paths off its thread before it asks)
    virtual QList<HereFile> hereFor(const DownloadRequest &req) const { Q_UNUSED(req) return {}; }
    virtual QList<HereFile> hereForHit(const SearchHit &hit) const { Q_UNUSED(hit) return {}; }
    // [ask-612] the answer for a download that waits because files of the same names are in its folder
    // (TransferInfo::existWait 2, existingFilesFound): int(IfExists) NewName, UseMine or Cancel (the download goes; its
    // folder is not touched)
    virtual void answerExisting(const QString &id, int answer) { Q_UNUSED(id) Q_UNUSED(answer) }
    virtual QList<TransferInfo> downloads() const = 0;
    virtual QList<TransferInfo> uploads() const = 0;
    virtual TransferInfo transfer(const QString &id) const = 0;
    virtual void pause(const QString &id) = 0;
    virtual void resume(const QString &id) = 0;
    virtual void pauseAll() = 0;
    virtual void resumeAll() = 0;
    virtual void cancel(const QString &id, bool deleteData = true) = 0;   // remove + drop partial data
    virtual void retry(const QString &id) = 0;                // "Find more sources" / restart errored
    virtual void setPriority(const QString &id, int priority) = 0;
    virtual void clearCompleted() = 0;                        // remove finished rows (keeps files)
    virtual void clearUpload(const QString &id) = 0;
    virtual void cancelUpload(const QString &id) = 0;
    // bundles: the files to download, by BundleFile::index. [bundle-1] An EMPTY list means EVERY file (as
    // DownloadRequest::wantedFiles); there is no way to want no file (pause or remove the download instead): the Select
    // Files window keeps OK disabled while nothing is ticked, the local API refuses "files": []. Files it did not want
    // before are added to it (a finished download downloads again, a download of one file of the torrent becomes the
    // torrent's row); files that are no longer wanted keep what they have, and one that holds nothing goes from the disk
    virtual void setWantedFiles(const QString &id, const QList<int> &indexes) = 0;
    // [after-files] after setWantedFiles: the files it does not want that are complete go from the disk too (Select
    // Files, its tick box), at once for a finished row, when it completes otherwise. The incomplete ones of its own go
    // anyway when the row completes. Never a file that was on the disk before the download
    // [after2] `shown`: size and time of each unwanted file when the window showed it (unwantedFileStamps); a complete
    // file goes only when it is still so, of the torrent's size and with the torrent's content
    virtual void dropCompleteUnwanted(const QString &id, const QHash<int, QPair<qint64, qint64>> &shown) { Q_UNUSED(id) Q_UNUSED(shown) }
    virtual QHash<int, QPair<qint64, qint64>> unwantedFileStamps(const QString &id) const { Q_UNUSED(id) return {}; }
    // [after-files] the torrent of several files a file or folder on the disk came from (Shared Files, Other Files Of This
    // Torrent...): its row when it is in the list, else what was stored when its row completed or left the list
    virtual TorrentOrigin torrentOfPath(const QString &path) const { Q_UNUSED(path) return {}; }
    virtual void openFile(const QString &id) = 0;             // launch with the OS handler
    virtual void openFolder(const QString &id) = 0;
    virtual QString incomingDir() const = 0;

    // ---- [added by glue-2] (defaults keep the mock core compiling)
    // "Find More Sources": ask every network for sources again now (no state reset).
    virtual void findMoreSources(const QString &id) { retry(id); }
    // "Enter Queue / Retry": reconnect to every known source now (gets us into remote queues),
    // clearing back-off timers; errored downloads are revived like retry().
    virtual void enterQueue(const QString &id) { retry(id); }
    // Per source row (TransferSource::id): drop this source from the download (it is not re-added
    // when found again), or change its priority (-1 low, 0 normal, 1 high: order in which sources
    // are opened and get chunks).
    virtual void cancelSource(const QString &id, const QString &sourceId) { Q_UNUSED(id) Q_UNUSED(sourceId) }
    virtual void setSourcePriority(const QString &id, const QString &sourceId, int priority)
    { Q_UNUSED(id) Q_UNUSED(sourceId) Q_UNUSED(priority) }
    // Uploads: "Start Transfer" for a queued upload (give it a slot now) and its priority (queue
    // order). false = the network cannot do it for this upload.
    virtual bool startUploadNow(const QString &id) { Q_UNUSED(id) return false; }
    virtual bool setUploadPriority(const QString &id, int priority) { Q_UNUSED(id) Q_UNUSED(priority) return false; }
    // Manually Resume: start downloading `req` using `existingFile` (an incomplete file from an
    // earlier session / another client) as the data already received. Unverified data is checked
    // with the file's part hashes or at completion. The file is used in place (it becomes the
    // download's part file). Returns the transfer id, or empty on failure (unsupported, the file
    // is larger than the download, the same file is already downloading, ...).
    virtual QString resumeDownload(const DownloadRequest &req, const QString &existingFile)
    { Q_UNUSED(req) Q_UNUSED(existingFile) return QString(); }
    // Pick a different target: where the finished file goes (dir, file name; empty = keep).
    // false if the download is finished or its store cannot move (running torrents).
    virtual bool setDownloadTarget(const QString &id, const QString &dir, const QString &name = QString())
    { Q_UNUSED(id) Q_UNUSED(dir) Q_UNUSED(name) return false; }
    // Files in the incomplete folder (candidates for resumeDownload; ones in use carry downloadId).
    virtual QList<PartialFile> partialFiles() const { return {}; }
    virtual QString incompleteDir() const { return QString(); }

    // ---- [added by engine-4] per-download "Auto Find Sources" / "Auto Enter Queue" (the original WinMX
    // "AFS - AEQ" column and the two Transfers buttons act on the selected downloads).
    // minutes: look for more sources on every network every `minutes` (0 = Never: only on start,
    // when a network comes up and on "Find Sources Now"). n: wait in remote queues up to rank n
    // (0 = Never enter remote queues by itself; "Enter Queue" still does). -1 = back to the global
    // default (search/autoFindSourcesMin, search/autoEnterQueue). Persisted per download; the
    // effective values are reported in TransferInfo::autoFindSourcesMin / autoEnterQueue.
    virtual void setAutoFindSources(const QString &id, int minutes) { Q_UNUSED(id) Q_UNUSED(minutes) }
    virtual void setAutoEnterQueue(const QString &id, int n) { Q_UNUSED(id) Q_UNUSED(n) }

    // ---- [added by dl-1] download order (qBittorrent's "Download In Sequential Order" and
    // "Download First And Last Pieces First"): priorities, never conditions. Every network that
    // can follow does (libtorrent's sequential mode and piece priorities, the engine's range
    // choice for eD2k / Gnutella / HTTP / OctoMX); a source without the wanted range gives what it
    // has. Persisted per download, effective at once; reported in TransferInfo::sequential /
    // firstLastFirst. New downloads take transfers/sequentialDefault / transfers/firstLastDefault.
    virtual void setSequentialDownload(const QString &id, bool on) { Q_UNUSED(id) Q_UNUSED(on) }
    virtual void setFirstLastPiecesFirst(const QString &id, bool on) { Q_UNUSED(id) Q_UNUSED(on) }
    // Preview: the media files of a download, how much of each is on disk and whether a player can
    // start on it now (see mx/download_order.h for the rules).
    virtual PreviewInfo previewInfo(const QString &id) const { Q_UNUSED(id) return {}; }
    // The path a player should open for that file (fileIndex -1 = the single file): the partial
    // file itself when it is playable in place, else a read-only view or a temporary copy of what
    // is there. Empty + *error when it cannot be previewed now.
    virtual QString preparePreview(const QString &id, int fileIndex, QString *error)
    {
        Q_UNUSED(id) Q_UNUSED(fileIndex)
        if (error) *error = MX_TR("Preview is not supported by this core.");
        return QString();
    }

    // ---- [added by ui-j] removing a download from the list, keeping or deleting its file.
    // What the download has on disk now (what FileRemoval::Delete would remove, what always stays).
    // Default: nothing known (known = false), so an old core never deletes anything.
    virtual DownloadDiskInfo diskInfo(const QString &id) const { Q_UNUSED(id) return {}; }
    // [del-611] diskInfo() of several downloads without holding the caller: the engine looks at the disk on a thread of
    // its own (a torrent of 401 files on a slow disk took 590 ms) and calls done on the thread of context with one entry
    // per id, in their order (a download that is gone meanwhile: known false); never when context is gone first. The
    // default (cores that predate it) looks at once and calls done from the event loop
    virtual void diskInfoLater(const QStringList &ids, QObject *context, std::function<void(const QList<DownloadDiskInfo> &)> done);
    // [iss-47] round 3: the info-hash of the torrent a shared file is seeded as now (bt/seedLibrary; not while that
    // torrent is paused, its file not shared or its folder away), for Shared Files' Copy Torrent Magnet Link. Empty: none
    virtual QByteArray librarySeedOf(const QString &path) const { Q_UNUSED(path) return {}; }
    // [iss-51] Force Reannounce of a download that is a torrent: its trackers (each once its minimum interval is over)
    // and the DHT are asked for peers now; downloadNotice says what was done. canForceReannounce: false while it is not
    // a torrent that runs (*why for the tool tip; empty: it is not a torrent at all)
    virtual bool canForceReannounce(const QString &id, QString *why = nullptr) const { Q_UNUSED(id) Q_UNUSED(why) return false; }
    virtual void forceReannounce(const QString &id) { Q_UNUSED(id) }
    // Remove the download from the list; a running one is stopped first.
    //   Keep: a finished file stays where it is; partial data stays on disk with what is known about
    //     it, so Load Incomplete (partialFiles(): kept = true), the "matches incomplete local file"
    //     mark of Search and downloading the same file again continue it.
    //   Delete [api-2]: diskInfo(id).paths deleted for good (mx/trash.h), with every trace in the profile (resume data,
    //     the kept record); what the download did not create is never touched. [del-611] File by file, each only as it was
    //     looked at, then the download's own folders that are empty; a file in use is tried again for some minutes, then
    //     at the next start.
    //   Trash / TrashOrDelete: [del-611] 6.10 only (OctoMX no longer uses the trash): taken as Keep, never as Delete.
    // The outcome of a delete arrives in downloadFilesDeleted (after the files were closed).
    // Default: cancel(id, mode != Keep).
    virtual void removeDownload(const QString &id, FileRemoval mode) { cancel(id, mode != FileRemoval::Keep); }

    // ---- [added by ver-1] "Verify File" and "Restart Download" (Transfers context menu).
    // Verify File: every block of the download that is on disk is read again and checked against
    // the block hashes the download knows (torrent pieces, eD2k parts, tiger tree leaves) or, when
    // only a checksum of the whole file is known, the whole file. A running download stops fetching
    // while it is checked and goes on by itself afterwards. Damaged blocks, and only those, are
    // downloaded again (a finished download becomes unfinished again until they are back; it is not
    // shared as a complete file meanwhile). The outcome, in plain words, arrives in downloadNotice
    // and in the row's status text; Pause stops a check. canVerifyDownload: false (with *why for the
    // tool tip) when it cannot be done right now. Default: not supported.
    virtual bool canVerifyDownload(const QString &id, QString *why = nullptr) const
    {
        Q_UNUSED(id)
        if (why) *why = MX_TR("This core cannot verify downloads.");
        return false;
    }
    virtual bool verifyDownload(const QString &id) { Q_UNUSED(id) return false; }
    // Restart Download: what the download received (or the finished file) is disposed of by the
    // rules of removeDownload(id, TrashOrDelete) (diskInfo(id) says what and where), then the same
    // download (same id, sources, folder, name, priority, wanted files of a bundle and its own
    // options) starts again from zero, running even if it was paused; nothing of the old data is
    // trusted or reused. The UI asks first. Default: not supported.
    virtual bool canRestartDownload(const QString &id, QString *why = nullptr) const
    {
        Q_UNUSED(id)
        if (why) *why = MX_TR("This core cannot restart downloads.");
        return false;
    }
    virtual bool restartDownload(const QString &id) { Q_UNUSED(id) return false; }
    // ---- [added by i2p-1] how a torrent uses I2P (mode: int(mx::I2pMode), see TransferInfo::i2pMode).
    // false: not a torrent, or not supported.
    virtual bool setI2pMode(const QString &id, int mode) { Q_UNUSED(id) Q_UNUSED(mode) return false; }

    // ---- [added by trk-1] "Edit Trackers..." of a download that is a torrent or has one among its
    // sources. requestTrackers answers with downloadTrackers; editTrackers is kept with the download
    // (restart of OctoMX, Restart Download). canEditTrackers: false with *why for the tool tip.
    virtual bool canEditTrackers(const QString &id, QString *why = nullptr) const
    {
        Q_UNUSED(id)
        if (why) *why = MX_TR("This core cannot change trackers.");
        return false;
    }
    virtual void requestTrackers(const QString &id) { Q_UNUSED(id) }
    virtual bool editTrackers(const QString &id, const TrackerEdit &edit) { Q_UNUSED(id) Q_UNUSED(edit) return false; }

    // ---- [added by ui-l] the traffic of the file behind every row of both lists (key: the transfer id),
    // over all networks, each byte counted once. Built on every call: ask only while it is shown.
    virtual QHash<QString, FileTraffic> fileTraffic() const { return {}; }

    // ---- [added by iss-12] "Rename..." (issue #43) of a download in any state or a finished one. The name
    // shown and the name on the disk change: the file of a plain download or of a torrent of one file,
    // the top folder of a torrent of several files; `inner` names a file or folder inside such a torrent
    // instead (a path as in TransferInfo::files, or the folder part of one). What identifies the download
    // does not change: no hash, no source, the torrent's info-hash and what peers and trackers see stay,
    // nothing is hashed again. newName is one name (mx/file_names.h: repaired names are taken as they are
    // repaired, a folder or an existing file is refused, never overwritten). A plain file is renamed at
    // once; a torrent's files are renamed by BitTorrent: true = started, the outcome arrives in
    // downloadRenamed (and the row). false = refused at once, *error says why in plain words.
    // canRenameDownload: false with *why (tool tip) when it cannot be renamed now. Default: not supported.
    virtual bool canRenameDownload(const QString &id, QString *why = nullptr) const
    {
        Q_UNUSED(id)
        if (why) *why = MX_TR("This core cannot rename downloads.");
        return false;
    }
    virtual bool renameDownload(const QString &id, const QString &newName, const QString &inner = QString(), QString *error = nullptr)
    {
        Q_UNUSED(id) Q_UNUSED(newName) Q_UNUSED(inner)
        if (error) *error = MX_TR("This core cannot rename downloads.");
        return false;
    }
signals:
    void transferAdded(const mx::TransferInfo &t);
    void transferChanged(const mx::TransferInfo &t);          // throttled to ~1/s per transfer
    void transferRemoved(const QString &id, bool wasUpload);
    void downloadCompleted(const mx::TransferInfo &t);
    // [added by engine-4] a download()/downloadHit()/downloadUri()/resumeDownload() request that did
    // not create (or join) a download: `what` = the hit key (downloadHit), the URI, or the request's
    // name; `reason` is human-readable ("Nothing to download: the index gave no link or hash", ...).
    // Emitted before the call returns its empty id.
    void downloadNotStarted(const QString &what, const QString &reason);
    // [added by ui-j] the files of a removeDownload(id, Delete): deleted for good, and the ones still there with one reason
    // per failed path. [del-611] trashed is always empty (nothing goes to the trash any more)
    void downloadFilesDeleted(const QString &id, const QString &name, const QStringList &trashed, const QStringList &deleted,
                              const QStringList &failed, const QStringList &errors);
    // [del-611] files of a delete OctoMX left alone on purpose (not failed: it chose not to delete them), told once:
    // the folder they are in and why, in one plain sentence (a core text)
    void downloadFilesLeft(const QString &id, const QString &name, const QStringList &folders, const QString &reason);
    // [added by ver-1] the outcome of verifyDownload() / restartDownload() in one plain sentence
    // ("Verified: 'name' is intact."), for the Transfers page's notice
    void downloadNotice(const QString &id, const QString &text);
    void downloadTrackers(const QString &id, const mx::TorrentTrackers &trackers);   // [trk-1] answer to requestTrackers()
    // [iss-12] the outcome of renameDownload(): ok, or why nothing changed (also in downloadNotice)
    void downloadRenamed(const QString &id, bool ok, const QString &text);
    // [ask-files] the user is to choose the files of this torrent download (DownloadRequest::askFiles): its file list
    // came and it waits (TransferInfo::chooseFiles 2), or a request for the whole torrent would add files to a
    // download of it (`proposed`: the files it would want then; the download goes on as it was until the choice).
    // The answer is setWantedFiles(id, ...); for a waiting download nothing else starts it
    void filesToChoose(const QString &id, const QList<int> &proposed);
    // [ask-612] files of the same names are in the folder of this new torrent download: it writes nothing and waits for
    // answerExisting(id, ...) (TransferInfo::existWait 2); not again after a restart (the row says that it waits)
    void existingFilesFound(const QString &id);
};

// ---------------------------------------------------------------- shared files page
class LibraryService : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual QList<SharedFolder> folders() const = 0;
    virtual void addFolder(const QString &path, bool recursive = true) = 0;
    virtual void removeFolder(const QString &path) = 0;
    virtual void rescan() = 0;
    virtual QList<SharedFile> files(const QString &folder = QString()) const = 0;
    virtual int fileCount() const = 0;
    virtual qint64 totalBytes() const = 0;
    virtual bool isScanning() const = 0;
    virtual QString scanStatus() const = 0;                   // "Hashing 12 of 340: foo.mp3"
    // [added by hash-1] why the hashing shown by scanStatus() does not run at full speed: "paused",
    // "slower while downloads run"; empty = nothing holds it back
    virtual QString hashingNote() const { return QString(); }
    virtual void unshareFile(const QString &path) = 0;        // exclude one file (persisted)
    // [added by glue-3] "Shared File Types" dialog: checked group ids (see mx::sharedTypeIds()) and the
    // "Other file extensions" line. The core shares / announces / serves / lets browse only matching
    // files (persisted as library/sharedTypes + library/otherExtensions).
    virtual QStringList sharedTypes() const { return sharedTypeIds(); }
    virtual void setSharedTypes(const QStringList &typeIds) { Q_UNUSED(typeIds) }
    virtual QString otherExtensions() const { return QString(); }
    virtual void setOtherExtensions(const QString &extensions) { Q_UNUSED(extensions) }
    // [added by glue-3] exclude / re-include a sub folder of a shared folder (persisted; files below
    // it disappear from files()/the networks). "Share without sub folders" = addFolder(path, false).
    virtual void excludeFolder(const QString &path, bool excluded) { if (excluded) unshareFile(path); }
    virtual QStringList excludedFolders() const { return {}; }
    // [added by glue-3] standard Music / Videos / Pictures / Downloads folders that exist ("Scan For Media").
    virtual QStringList suggestMediaFolders() const { return {}; }
    // [added by ui-j] these files / folders were deleted from the disk (Shared Files ▸ Delete File...):
    // drop them (and everything below a folder) from the library now, so the page and what other
    // users browse or find update at once. Not an exclusion: a new file at the same place is shared
    // again. Default: rescan().
    virtual void forgetPaths(const QStringList &paths) { Q_UNUSED(paths) rescan(); }
    // [pubview] where a shared file is really published (mx/publish_info.h): one entry per network that serves
    // files, in the order of Net. Cheap (asks each network about this one file); call it for the rows on the
    // screen. Empty: not a shared file, or the core cannot tell.
    virtual QList<PublishInfo> publishInfo(const QString &path) const { Q_UNUSED(path) return {}; }
    // [pubview] a folder and everything below it: per network, how many files are in each state. Returns what is
    // counted already (possibly from a few seconds ago, empty the first time) and starts a new count when the
    // last one is older than a few seconds; the count runs in small steps, never one pass over all files on the
    // window's thread, and publishTotalsReady(folder) says when it is there.
    virtual QList<PublishTotals> folderPublishInfo(const QString &folder) const { Q_UNUSED(folder) return {}; }
    // [pubview] when the totals folderPublishInfo() gives now were counted (invalid: none yet)
    virtual QDateTime folderPublishCountedAt(const QString &folder) const { Q_UNUSED(folder) return {}; }
    // [net-611] the networks switched off for folders (mx/folder_nets.h): the stored choices, and switching network n
    // on or off for these folders (spelled as files() spells their paths; a folder of no shared folder is ignored).
    // Off takes effect at once: every network stops offering the files, their uploads there end. Default: none.
    virtual FolderNets folderNets() const { return {}; }
    virtual void setFolderNet(const QStringList &folders, Net n, bool on) { Q_UNUSED(folders) Q_UNUSED(n) Q_UNUSED(on) }
    // [net-611] removeFolder(folder) would forget something the user chose: networks switched off below it, or files
    // and folders unshared below it (that no other shared folder holds). The interface asks first then
    virtual bool forgetsWithFolder(const QString &folder) const { Q_UNUSED(folder) return false; }
signals:
    void foldersChanged();
    void filesChanged();
    void scanProgress(int done, int total, const QString &currentFile);
    void publishTotalsReady(const QString &folder);   // [pubview] a count of folderPublishInfo() is complete
    void folderNetsChanged();                          // [net-611] the choices changed
    // [net-611] a folder with choices is gone from a drive that is there and was not found at another place: its
    // choices were removed
    void folderNetsForgotten(const QString &folder);
};

// ---------------------------------------------------------------- chat page
class ChatService : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void refreshRoomList() = 0;                       // async → roomListChanged
    // [added by glue-3] networks that offer chat rooms (running ChatBackend plugins; "List Channels"
    // network choice) and a room-list refresh on one of them (async → roomListChanged; roomList()
    // keeps the rooms of every network, ChatRoomInfo::net tells them apart).
    virtual QList<Net> chatNetworks() const { return {Net::Overlay}; }
    virtual void refreshRoomList(Net net) { Q_UNUSED(net) refreshRoomList(); }
    virtual QList<ChatRoomInfo> roomList() const = 0;
    virtual void joinRoom(const QString &roomIdOrName) = 0;   // creates the room if it does not exist
    virtual void leaveRoom(const QString &roomId) = 0;
    virtual QList<ChatRoomInfo> joinedRooms() const = 0;
    virtual QList<ChatUser> roomUsers(const QString &roomId) const = 0;
    virtual QList<ChatMessage> backlog(const QString &roomId) const = 0;
    virtual void sendMessage(const QString &roomId, const QString &text) = 0; // handles "/me", "/topic"...
    virtual void sendPrivateMessage(const UserRef &to, const QString &text) = 0;
    virtual void setTopic(const QString &roomId, const QString &topic) = 0;
    virtual QStringList favouriteRooms() const = 0;           // auto-join list (persisted)
    virtual void setFavouriteRoom(const QString &roomIdOrName, bool fav) = 0;
signals:
    void roomListChanged();
    void roomJoined(const mx::ChatRoomInfo &room);
    void roomLeft(const QString &roomId);
    void roomUpdated(const mx::ChatRoomInfo &room);           // topic / user count
    void roomUsersChanged(const QString &roomId);
    void messageReceived(const mx::ChatMessage &msg);         // room messages AND private messages
    void backlogCleared(const QString &roomId);               // [added by core] "/clear": wipe the view
    // [added by ovl-2] delivery of a PM we sent (msgId as in the echoed ChatMessage, status a PmDelivery,
    // detail: why it was not delivered / refused, empty otherwise)
    void privateMessageStatus(const mx::UserRef &to, const QString &msgId, int status, const QString &detail);
};

// ---------------------------------------------------------------- hotlist, browse, ignore
class UserService : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual QList<HotlistEntry> hotlist() const = 0;
    virtual void addToHotlist(const UserRef &u) = 0;
    virtual void removeFromHotlist(const UserRef &u) = 0;
    virtual void setNote(const UserRef &u, const QString &note) = 0;
    virtual QList<UserRef> ignored() const = 0;
    virtual void ignore(const UserRef &u, bool on) = 0;
    virtual bool isIgnored(const UserRef &u) const = 0;
    // Browse a user's shared files (overlay, eD2k "view shared files", Gnutella browse-host).
    // Returns a request id; results arrive in chunks.
    virtual quint32 browse(const UserRef &u) = 0;
    virtual void cancelBrowse(quint32 requestId) = 0;
    virtual void whois(const UserRef &u) = 0;                 // → whoisResult
    // [added by glue-3] whois with a request id (never 0) → whoisReply(requestId, ...) exactly once
    // (info["error"] set when the user could not be asked / timed out). whoisResult is still emitted.
    virtual quint32 requestWhois(const UserRef &u) { whois(u); return 0; }
    // [added by ovl-2] the user is us (our own row in a room, a search result, a Hotlist entry), by id
    virtual bool isSelf(const UserRef &u) const { Q_UNUSED(u) return false; }
    // [iss-15] what the user's own network offers for them: the Browse / Send Message / Whois entries are greyed
    // for the others (eD2k offers none of them, Gnutella only Browse). Default: everything.
    enum UserAction { CanBrowseUser = 0x1, CanMessageUser = 0x2, CanWhoisUser = 0x4 };
    virtual int userActions(const UserRef &u) const { Q_UNUSED(u) return CanBrowseUser | CanMessageUser | CanWhoisUser; }
signals:
    void hotlistChanged();
    void ignoredChanged();
    void browseResults(quint32 requestId, const mx::UserRef &u, const QList<mx::BrowseEntry> &files, bool finished);
    void browseFailed(quint32 requestId, const mx::UserRef &u, const QString &reason);
    void whoisResult(const mx::UserRef &u, const QVariantMap &info);
    void whoisReply(quint32 requestId, const mx::UserRef &u, const QVariantMap &info); // [glue-3]
};

// ---------------------------------------------------------------- bandwidth page
class BandwidthService : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual QList<BandwidthSample> history(int seconds = 600) const = 0;
    virtual BandwidthSample current() const = 0;
    virtual qint64 totalDownloaded() const = 0;               // session
    virtual qint64 totalUploaded() const = 0;
    // [added by ui-l] the file data in them (no searches, no messages of the networks)
    virtual qint64 filesDownloaded() const { return totalDownloaded(); }
    virtual qint64 filesUploaded() const { return totalUploaded(); }
    virtual qint64 allTimeDownloaded() const = 0;             // persisted
    virtual qint64 allTimeUploaded() const = 0;
signals:
    void sample(const mx::BandwidthSample &s);                // once per second
};

// ---------------------------------------------------------------- connection test [added by diag-1]
// "Connection Test": ports, port mapping, reachability, outbound health and a "why is this slow"
// diagnosis per active download. report() is cheap (built from cached facts); startTest() runs the
// active checks (bind checks, port mapping, DNS, a UDP tracker handshake, a DHT ping, waiting a
// bounded time for passive evidence) and reports progress until testFinished.
class DiagnosticsService : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual DiagReport report() const = 0;
    virtual void startTest() = 0;
    virtual void cancelTest() = 0;
    virtual bool isTesting() const = 0;
    // The public TCP port checker asked by checkPortsOnline() (host name shown in the UI; empty =
    // none configured, the button is then disabled). Only ever used when the user asks.
    virtual QString portCheckService() const { return QString(); }
    // Ask the public port checker (and OctoMX overlay peers, if any are connected) whether our
    // TCP ports can be reached from the internet. Results arrive in the report (reportChanged).
    virtual void checkPortsOnline() {}
    // The one-sentence diagnosis of a download (empty = nothing to say); also in TransferInfo::diagnosis.
    virtual QString downloadDiagnosis(const QString &transferId) const { Q_UNUSED(transferId) return QString(); }
    // [fw-ui] the connected networks that others cannot reach from the internet (empty: none, or not known)
    virtual QList<ReachNote> reachNotes() const { return {}; }
signals:
    void reportChanged();                                    // <= 1/s
    void testProgress(int percent, const QString &step);
    void testFinished(bool cancelled);
};

// ---------------------------------------------------------------- [str-1] the local streaming API
// What the Settings page shows of it (src/core/stream, docs/API.md).
struct StreamApiState {
    bool        available = false;   // this core has the API
    bool        enabled = false;     // api/enabled
    bool        listening = false;
    int         port = 0;
    QStringList addresses;           // where it listens ("127.0.0.1", "::1", "192.168.1.20")
    QString     baseUrl;             // "http://127.0.0.1:17580/api/v1/"
    QString     error;               // why it does not listen ("Port 17580 is in use by another program ...")
    int         streams = 0;         // open streams
    int         players = 0;         // player connections reading now
};

// ---------------------------------------------------------------- the facade
class Core : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual Settings *settings() = 0;
    virtual NetworkService *network() = 0;
    virtual SearchService *search() = 0;
    virtual TransferService *transfers() = 0;
    virtual LibraryService *library() = 0;
    virtual ChatService *chat() = 0;
    virtual UserService *users() = 0;
    virtual BandwidthService *bandwidth() = 0;
    virtual QString profileDir() const = 0;
    virtual QString versionString() const = 0;                // MX_VERSION_STRING (title bar)
    virtual void start() = 0;                                 // load state, start enabled networks
    virtual void shutdown() = 0;                              // save everything, stop networks
    // [safe-1] the safe quit in steps, so the program can show "Closing: saving downloads...":
    // beginShutdown() stops the transfers and starts writing and syncing what was received (returns
    // at once); shutdownBusy() = something is still being saved, shutdownBytesLeft() = how much is
    // still on its way to the disk (bytes); closeNow() = do not wait any more (what is not saved yet
    // is downloaded again). shutdown() finishes (and waits for what is left unless closeNow()).
    virtual void beginShutdown() {}
    virtual bool shutdownBusy() const { return false; }
    virtual qint64 shutdownBytesLeft() const { return 0; }
    virtual void closeNow() {}
    // [safe-1] the last session ended without the safe quit (a crash, a kill, a power cut)
    virtual bool lastStopWasUnclean() const { return false; }
    // [ui-k] ... but only after everything had been saved (a crash while closing): nothing is checked
    virtual bool lastStopLostNothing() const { return false; }
    // [iss-11] what the last session wrote about itself shortly before it ended (memory in use, memory
    // free on the computer, open files, what was running, the last memory lines); empty = nothing known.
    // Read at start(), before this session writes its own.
    virtual QString lastStopRecord() const { return QString(); }
    // [ui-k] after shutdown(): the process may be ended by the system at any moment from here on (the
    // session ends, the console closes); that is no unclean stop. Else the core's destructor says so.
    virtual void sessionOver() {}
    // [freeze-611] the window's hook: while busy() is true (a menu or popup is open, which on X11 holds the pointer and
    // keyboard of the whole desktop) the core's deferred database writes wait, each queue at most 10 s
    virtual void setWritesWaitWhile(std::function<bool()> busy) { Q_UNUSED(busy) }
    virtual bool isMock() const { return false; }
    // [added by diag-1] the Connection Test service; nullptr = not available (old cores)
    virtual DiagnosticsService *diagnostics() { return nullptr; }
    // [str-1] the local streaming API (off by default; settings api/*): its state for the Settings page
    virtual StreamApiState streamApiState() const { return {}; }
signals:
    void statusMessage(const QString &text);                  // status-bar text
    void shutdownFinished();
    void streamApiChanged();                                  // [str-1] streamApiState() changed
};

// Factories. createRealCore is defined in src/core (target mxcore); it takes ownership of the
// plugins (the app creates them: see each src/net/<name>/<name>_plugin.h factory function).
// createMockCore is defined in src/mock (target mxmock).
class NetworkPlugin;
Core *createRealCore(const QString &profileDir, const QList<NetworkPlugin *> &plugins, QObject *parent = nullptr);
Core *createMockCore(const QString &profileDir, QObject *parent = nullptr);

} // namespace mx
