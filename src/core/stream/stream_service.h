// SPDX-License-Identifier: GPL-3.0-or-later
// [str-1] OctoMX core: the local streaming API (docs/API.md). Off by default (api/enabled).
//
// Another program searches every network, reads the results, selects one (a file of a bundle) and
// gets a stream link: http://<host>:<port>/stream/<id>/<key>/<file name>, plain HTTP with Range,
// for any player. The engine fetches what the players read, when they read it (the stream
// download, see core/engine/download_stream.cpp); the bytes live in a cache below
// <incomplete>/Streams that is dropped when the stream stops, at the next start, by the cache limit
// and by the idle time (or kept as a normal download: api/keepStreams).
//
// Safety: 127.0.0.1 and ::1 only unless api/allowLan (then also the private addresses of this
// computer, never a public one); an access token on every API call (Authorization: Bearer), a key
// derived from it in every stream link; Host header checked (DNS rebinding), no CORS, calls from
// web pages (an Origin header) refused, only GET / HEAD / POST / DELETE, size, connection and time
// limits (HttpServer). The API reads and writes nothing but its streams: no settings, no shared
// folders, no other files.
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QSet>
#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>

#include <memory>

#include "core/engine/range_set.h"
#include "mx/dht_counts.h"
#include "core/stream/http_server.h"
#include "mx/plugin.h"
#include "mx/services.h"

namespace mx {

class DownloadEngine;
class UploadTracker;
class Library;

namespace stream {

class StreamReader;

class StreamService : public QObject {
    Q_OBJECT
public:
    struct Tuning {
        int     pollMs = 100;                      // read positions to the engine, waiting players
        int     bufferSec = 30;                    // read-ahead: seconds of playing ahead of each read position
        qint64  minBuffer = qint64(4) << 20;       // ... at least (and for an unknown bit rate)
        qint64  maxBuffer = qint64(64) << 20;      // ... at most
        int     urgentSec = 4;                     // the part right after a read position: deadlines
        int     stallNoSourceMs = 60000;           // a player waits this long and no source is there: closed
        int     stallMs = 300000;                  // a player waits this long in any case: closed
        int     metaWaitMs = 300000;               // the size / file list of a torrent: wait this long (the stall time)
        int     maxSearches = 16;
        int     maxStreams = 8;
        int     endedKeepMs = 10 * 60 * 1000;      // an ended stream's status stays readable this long
        int     cleanWaitMs = 10 * 60 * 1000;      // [del-611] the caches of earlier runs wait for the library's first scan
        int     idleMinuteMs = 60000;              // one minute of api/idleMin (tests shrink it)
        int     releaseMs = 20000;                 // no player connected this long: the sources are let go
        int     pausedMs = 3000;                   // a player that took nothing this long has paused
        int     deleteWaitMs = 15000;              // [api-2] DELETE /downloads/<id> with files: wait this long for the outcome (then 202)
        int     removedKeepMs = 10 * 60 * 1000;    // [api-2] a removed download's record stays readable (410) this long
    };

    StreamService(Settings *settings, SearchService *search, DownloadEngine *engine, NetworkService *network,
                  TorrentBackend *torrents, const QString &profileDir, QObject *parent = nullptr);
    ~StreamService() override;

    void start();                 // after the engine started: old caches go, the API listens if switched on
    void shutdown();              // before the engine shuts down: streams end (dropped or kept)
    StreamApiState state() const;
    void setTuning(const Tuning &t) { m_tune = t; }
    const Tuning &tuning() const { return m_tune; }
    HttpServer *server() { return &m_http; }
    void setUploads(UploadTracker *uploads) { m_uploads = uploads; }   // [iss-47] the upload totals in the status
    void setLibrary(Library *library);   // [pubview] /api/v1/shared/published (shared_api.cpp)
    // [iss-47] round 3: the DHT's counts of a network in the status (BitTorrent's)
    void setDhtCounts(Net net, const DhtCountsSource *src) { m_dhtNet = net; m_dhtCounts = src; }

    // ---- for the HTTP handler and tests
    void handle(const HttpRequest &req, HttpResponse &resp);
    QString streamKey(const QString &streamId) const;    // the access key in a stream link
    static QString newToken();

signals:
    void stateChanged();

private:
    friend class StreamReader;
    struct Search {
        quint32 api = 0, sid = 0;
        SearchQuery query;
        bool typeFilter = false;
        QList<SearchQuery> filters;    // [api-2] "types": a result matches when one of them matches (empty = typeFilter)
        qint64 createdMs = 0;
    };
    struct Reader;
    struct Stream {
        QString id, downloadId, name, mime, hitKey;
        quint32 search = 0;
        int file = -1;                 // bundle file index (-1 = the single file)
        bool fileCompared = false;     // the torrent's own file list was compared with the search result's
        bool owned = false;            // the stream created its download (its cache is its own)
        bool normal = false;           // "download it normally" was asked
        QString cacheDir;
        qint64 size = -1;
        qint64 bitrate = 0;            // bytes/s from the search result's duration (0 = unknown)
        qint64 lastRate = 0;           // the rate of the last player that left (a seek: the next one)
        qint64 createdMs = 0, lastPlayerMs = 0;
        qint64 lastReadMs = 0;         // a player took bytes
        qint64 dropAtMs = -1;          // the idle time ends then (-1 = a player reads)
        bool ended = false;
        qint64 endedMs = 0;
        QString state = QStringLiteral("waiting for a player");   // [api-2] the documented first state (was "waiting" until the first second)
        QString error;
        QString endReason;
        QList<StreamReader *> readers;
        int nextReader = 1;
        qint64 served = 0;             // bytes sent to players
        qint64 unverifiedServed = 0;   // ... before any check could prove them
        engine::RangeSet unverifiedSet;
        qint64 failedServed = 0;       // unverified bytes sent that failed their check later
        bool overLimit = false;
        QString torrentId;             // to delete its folder once libtorrent let it go
        int notedFiles = 0;            // [del-611] the files of its torrent named in the note of its cache
        qint64 longestWaitMs = 0;
    };

    void applySettings();
    void listenNow();
    void tick();                  // pollMs: reads to the engine; 1 s: status texts, idle, limits
    void housekeeping();
    void cleanLeftovers();
    void cleanStep();   // [audit-611]
    void cleanDrop();
    bool torrentInUse(const QString &tid) const;
    // [del-611] a folder in the stream caches folder as it was judged: the incomplete folder can be any folder (Downloads,
    // Videos), and what is in <incomplete>/Streams the user's. A folder goes only when it is provably a stream cache of
    // OctoMX's: named with a download id, and its note (core/engine/own_note.h) says so, or (6.10 had no note) it holds
    // only what a stream writes (its part file, the files of the torrent whose folder it is, libtorrent's part file).
    // Of a folder with the note too only what a stream writes goes (the files of its torrent as the note names them, or as
    // the session knows them); anything else in it stays, named in the log, and so does the folder
    struct CachePlan {
        QString dir;
        bool go = false;
        QString why, detail;    // why it stays (a fixed text), and what in it (a name of the user's)
        QStringList files;      // what goes (the shared files are looked up in it on the main thread)
        QStringList take;       // the same, below the folder (what the safe walk deletes)
        QStringList kept;       // a cache with OctoMX's note: files in it that a stream does not write (they stay)
        bool noted = false;     // OctoMX's note says it is a stream cache, or a stream of this run made it
    };
    static CachePlan judgeCache(const QString &root, const QString &dir, bool ours, const QStringList &torrentFiles);
    bool streamTorrent(const QString &tid, const TorrentSnapshot &sn, QString *why) const;   // [del-611]
    bool sharedAny(const QStringList &files, const QString &dir, bool noted) const;                                         // [del-611]
    void nameOnce(const QString &path, const QString &why, const QString &detail = QString());   // [del-611]
    void noteCache(const Stream *s);   // [del-611] the note of a stream's cache (made by it, its torrent)
    QSet<QString> m_named;   // [del-611] what stays, named in the log once per run
    struct CleanJob {
        QString root;
        QStringList ids, torrents, used;
        QSet<QString> visited, btih;
        QList<CachePlan> drop;   // what the listing found unused (each looked at again before it goes)
        int next = 0, nextTorrent = 0, nextDrop = 0;
        bool again = false;
    };
    std::shared_ptr<CleanJob> m_clean;
    QThreadPool m_cleanPool;   // (one job at a time: m_clean)
    bool m_stopping = false;
    void endStream(Stream *s, const QString &reason, bool allowKeep = true);
    // [del-611] ours: the cache of a stream of this run (else judged as one of an earlier one, with the torrent's files)
    void deleteCacheLater(const QString &dir, const QString &torrentId, int attempt = 0, bool ours = true, const QStringList &torrentFiles = {});
    Stream *streamById(const QString &id) const;
    Search *searchById(quint32 id) const;
    QJsonObject streamJson(const Stream *s) const;
    QJsonObject cacheJson() const;   // every stream's cache against the limit
    QJsonObject hitJson(const Search *se, const SearchHit &h, bool full) const;
    QList<SearchHit> searchHits(const Search *se) const;
    static QString hitKeyOf(const SearchHit &h);
    void pushReads(Stream *s);
    void readerGone(StreamReader *r);
    QString linkFor(const Stream *s, const QByteArray &host) const;
    QByteArray hostFor(const HttpRequest &req) const;
    bool hostAllowed(const QByteArray &host) const;
    bool tokenOk(const QByteArray &given) const;
    // routes
    void apiCall(const HttpRequest &req, HttpResponse &resp);
    void streamCall(const HttpRequest &req, HttpResponse &resp, const QByteArray &id, const QByteArray &key);
    void selectResult(const HttpRequest &req, HttpResponse &resp, const QJsonObject &body);

    // ---- [api-2] downloads (download_api.cpp)
    struct Removed {                   // a download removed through the API: readable for a while (410)
        QString id, name, files;       // files: "keep", "trash", "delete"
        bool pending = false;          // the outcome has not arrived yet (rowPending || filesPending)
        bool rowPending = false;       // the engine has not removed the row yet (a move to the target folder ends first)
        bool filesPending = false;     // trash / delete: the files' outcome has not arrived yet
        bool wasFinished = false;      // finished when the removal was asked for
        bool finished = false;         // finished when it left the list (the engine's outcome)
        QStringList kept, trashed, deleted, failed, errors;
        QString inPlaceFile, streamEnded;
        qint64 removedMs = 0;
        QJsonObject last;              // its status just before
    };
    void downloadsCall(const HttpRequest &req, HttpResponse &resp, const QList<QByteArray> &seg, const QByteArray &m,
                       const QJsonObject &body);
    // [pubview] shared_api.cpp
    void sharedCall(const HttpRequest &req, HttpResponse &resp, const QList<QByteArray> &seg, const QByteArray &m);
    static QJsonObject publishJson(const PublishInfo &i);
    static QJsonObject totalsJson(const PublishTotals &t);
    void startDownload(HttpResponse &resp, const QJsonObject &body);
    void removeDownloadCall(HttpResponse &resp, const QString &id, const QString &files);
    void changeDownload(HttpResponse &resp, const QString &id, const QJsonObject &body);
    QJsonObject downloadJson(const TransferInfo &t, bool full, bool withSources) const;
    QJsonObject downloadTotals(const QList<TransferInfo> &all) const;
    QList<TransferInfo> listedDownloads() const;      // the Transfers list without the streams' own caches
    bool listed(const QString &id) const;
    Stream *streamOfDownload(const QString &id) const;
    void promoteStream(Stream *s);                    // a stream's own cache becomes a normal download (the stream goes on)
    Removed *removedById(const QString &id) const;
    QJsonObject removedJson(const Removed *r) const;
    Removed *beginRemoval(const TransferInfo &t, const QString &files);
    void downloadRemoved(const QString &id, bool finished, const QStringList &kept, const QString &inPlaceFile);
    void filesDeleted(const QString &id, const QStringList &trashed, const QStringList &deleted, const QStringList &failed,
                      const QStringList &errors);
    void loadOrigins();
    void saveOrigins();
    void markApiDownload(const QString &id);
    QJsonArray typesJson() const;
    QString downloadWarning(const QString &fileName, const QString &suspect) const;
    bool hitDownloadable(const SearchHit &h, QString *why) const;
    QJsonObject downloadsStatusJson() const;
    static QString stateWord(TransferState s);
    static bool stateFromWord(const QString &w, TransferState *s);

    Settings *m_settings;
    SearchService *m_search;
    DownloadEngine *m_engine;
    NetworkService *m_network;
    UploadTracker *m_uploads = nullptr;   // [iss-47]
    QPointer<Library> m_library;   // [pubview]
    Net m_dhtNet = Net::Unknown;          // [iss-47] round 3
    const DhtCountsSource *m_dhtCounts = nullptr;
    TorrentBackend *m_torrents;
    QSet<QString> m_cachesLeaving;   // [flaky-1] caches whose torrent is still leaving libtorrent's session (deleteCacheLater)
    QString m_profile;
    Tuning m_tune;
    HttpServer m_http;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_lastHouseMs = 0;
    bool m_started = false;
    bool m_listening = false;
    QString m_error;
    QHash<quint32, Search *> m_searches;
    quint32 m_nextSearch = 1;
    QList<Stream *> m_streams;
    QStringList m_allowedHosts;
    QSet<uint> m_askedFiles;     // bundles whose file list a select call asked for once
    QSet<QString> m_apiDownloads;   // [api-2] downloads started through the API ("origin": "api"), <profile>/api_downloads.json
    QList<Removed *> m_removed;     // [api-2] removed through the API, readable for removedKeepMs
};

} // namespace stream
} // namespace mx
