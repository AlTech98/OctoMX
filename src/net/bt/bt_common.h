// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: BitTorrent plugin internals shared by the facade and the session worker.
// Private to mxnet_bt.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QDateTime>
#include <QtCore/QLoggingCategory>
#include <QtCore/QMap>
#include <QtCore/QSet>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVariantMap>

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/info_hash.hpp>
#include <libtorrent/settings_pack.hpp>
#include <libtorrent/sha1_hash.hpp>

#include "mx/i2p.h"   // [iss-10] I2pTunnels
#include "mx/torrent_trace.h"   // [iss-47]
#include "mx/trackers.h"
#include "mx/types.h"

Q_DECLARE_LOGGING_CATEGORY(lcBt)

namespace mx {
class Settings;
namespace bt {

// Everything the session needs from mx::Settings, read on the main thread and handed to the worker.
struct Config {
    // network
    int listenPort = 6881;          // 0 = let the OS pick
    bool randomizePorts = false;    // pick a random port in [20000, 60000) once per process start
    QString bindInterface;          // empty = all
    // [net-2] the chosen adapter's addresses now (mx/net_policy.h); empty with bindInterface set:
    // the adapter is missing, the session stays offline (nothing falls back to another adapter)
    QStringList bindAddresses;
    bool ipv6 = true;
    bool dht = true, pex = true, lsd = true, utp = true, upnp = true, natpmp = true;
    bool coreMapsPorts = false;     // [diag-1] the core's PortMapper forwards our ports: libtorrent's UPnP / NAT-PMP off
    int announcePort = 0;           // [diag-1] external port the router gave us (0 = the listen port)
    QString encryption = QStringLiteral("enabled");   // enabled | forced | disabled
    int maxConnections = 300, maxConnectionsPerTorrent = 80;
    int maxUploads = 40, maxUploadsPerTorrent = 4;      // [bt-defaults] the schema's defaults (16 and 10 up to 6.00)
    int maxActiveDownloads = 5, maxActiveSeeds = 50;
    double seedRatioLimit = 2.0;    // 0 = unlimited
    int seedTimeLimitMin = 0;       // 0 = unlimited
    QString seedLimitAction = QStringLiteral("pause");
    bool seedCompleted = true;
    bool announceToAllTrackers = true;
    QStringList extraTrackers;
    QStringList autoTrackers;       // [iss-4] bt/autoTrackers on: bt/autoTrackerList read, each once (off: empty)
    QStringList bootstrapNodes;     // "host:port" (settings), user-added ones live in dataDir
    bool anonymousMode = false;
    bool superSeeding = false;
    bool preallocate = false;
    bool webSeeds = true;
    // proxy
    QString proxyType = QStringLiteral("none");       // none | socks4 | socks5 | http
    QString proxyHost;
    int proxyPort = 1080;
    bool proxyAuth = false;
    QString proxyUser, proxyPassword;
    bool proxyPeers = true, proxyHostnames = true;
    // bandwidth: the limits themselves come from ctx.limiter->budgetBps() (or setRateLimits())
    bool limitLan = false;          // bandwidth/limitLan: LAN peers are limited too
    // not (yet) in the settings schema: fixed defaults until keys for them are added
    bool allowMultipleConnectionsPerIp = false;
    bool validateHttpsTrackers = true;
    // [i2p-1] bt_i2p.h
    bool i2pOnly = false;           // this is the session of the "Only over I2P" torrents
    QString i2pHost;                // the SAM bridge (empty: none now)
    int i2pPort = 0;
    mx::I2pTunnels i2pTunnels;      // [iss-10] issue #38: the tunnels of this session's I2P destination
    QStringList i2pTrackers;
    // identity
    QString clientName = QStringLiteral("OctoMX");
    QString clientVersion = QStringLiteral(MX_VERSION_STRING);

    static Config fromSettings(const Settings *s);
};

// Persisted per-torrent record (<dataDir>/torrents/<id>.json); libtorrent's own state is in
// <id>.fastresume, the metadata in <id>.torrent.
struct Record {
    QString id;
    QString uri;            // magnet (if added by magnet)
    QString savePath;
    QString name;
    QDateTime added;
    int priority = 0;       // -1 / 0 / 1
    QString seededPath;     // seedLocalFile(): the local file this torrent shares
    bool seedLimitReached = false;
    // [iss-47] the user let a torrent the seeding limit had stopped seed again: the limit counts from then (what it had
    // sent in all, and its seeding time, at that moment)
    qint64 seedBaseUpload = 0;
    qint64 seedBaseSecs = 0;
    // [net-3] a downloaded torrent's files as the Library shared them: a file seen in the shared list
    // and then taken out of it (unshared folder, rule, type, removed from Shared Files) stops the
    // seeding (notShared) until every such file is shared again
    QStringList sharedFiles;
    bool notShared = false;
    TorrentTrace trace;     // [iss-47] audit point 4: what proves it is announced and reached (saved with the record)
    // [iss-5] the user paused the seeding of this finished torrent: it stays paused (also over a restart, also without
    // resume data) until the user resumes it; neither the shared-files rule nor the seeding limits resume it
    bool seedPaused = false;
    TrackerEdit trackers;   // [trk-1] the user changed the tracker list
    int i2p = 0;                    // [i2p-1] 1: also over I2P
    qint64 startAfter = 0;          // [i2p-1] moved to or from "only": not in the session before (ms since 1970)
    bool notRun = false;            // [i2p-1] never ran in the normal session (only such a torrent can become "only");
                                    // records without it count as having run
    bool takeNothing = false;       // [i2p-1] a new magnet link in the hidden session, its metadata not seen yet: what lies on the
                                    // disk did not come over I2P, so libtorrent does not check the files when the metadata comes
                                    // (it would take them up while running; the engine stops such a download, Download::foreignDataStops)
    // [iss-12] files the user renamed (bt_rename.h): file index -> path relative to the save folder ('/', the top
    // folder of a torrent of several files included). namesTo: a rename that runs, written before its first file is
    // touched (the names it goes to); a stop in the middle leaves each file under its old or its new name, the next
    // start takes the one it finds and finishes the rename
    QMap<int, QString> names;
    QMap<int, QString> namesTo;
    // [eng-1] with namesTo: where each file the rename moves was before it (the folders it empties are removed at its
    // end, also at the next start when a stop cut it); the record can be written again in the middle of a rename with
    // names that are partly new, so names alone does not keep them
    QMap<int, QString> namesFrom;
    // [iss-12] while a rename runs (written with namesTo, kept when a stop cuts it, applied at the next add):
    // heldRun: the run state it gets back (1 running, 2 auto managed: running or queued, 3 paused by the user;
    // 0 nothing held); afterRename: what was asked for meanwhile (kAfter* bits)
    int heldRun = 0;
    int afterRename = 0;
    static constexpr int kAfterRemove = 1, kAfterDeleteFiles = 2, kAfterQuiet = 4, kAfterRecheck = 8;
    // [iss-12] the names of its files are decided (BtPlugin::freeNames: a file another torrent, another download or
    // the library has gets a free name) before it can write a byte. A .torrent is decided before the add; a magnet
    // link downloads nothing (all files priority 0) until its metadata is decided, wantFiles are then the files it
    // fetches (empty: all). A record of an earlier version counts as decided; a record that is not repeats the
    // decision at the start (nothing of it was written)
    bool namesDecided = false;
    // [ask-612] its names are the engine's to decide (TorrentBackend::setNamesGate held it at the add): after a restart
    // the session waits for the engine again (never decides them by itself before the engine's rows are read)
    bool engineNames = false;
    // [del-611] a move of its files (Change Destination) that runs: the folder it goes to, written before libtorrent
    // touches a file; a stop in the middle leaves it, the next start finds where the files are (Worker::settleCutMove)
    QString movingTo;
    // [net-611] with movingTo: when the move began (ms since 1970 on the system's clock: it is compared with the birth
    // times the system gives the copies libtorrent makes) and the files that were not in the folder it goes to then,
    // each with the identity of what is to arrive there (mx::FileIdentity::toVariant; empty when nothing was there to
    // note): the file in the folder it leaves (a rename keeps it), or one an earlier move there put there already. Only
    // such a file in the new folder is the move's own (Worker::movedHere)
    qint64 movingSince = 0;
    QMap<int, QVariantMap> movingOwn;
    // [net-611] the drive of the folder it leaves (mx::storageRootOf): a later start takes the move as done only when that
    // drive is there and the files are gone from it (mx::fileFate Deleted); a drive that is away decides nothing
    QString movingFromRoot;
    // [net-611] after a move a stop cut, settled at the new place: it counts as finished, seeds and is shared only after
    // a full check of its files there (cleared when that check ended)
    bool fullCheck = false;
    QList<int> wantFiles;
    // [iss-12] Pause or Resume while its resume data waits (the names not decided, or held for them): 2 runs (auto
    // managed), 3 paused by the user, 0 none; given back at the start, cleared once a resume data of it is written
    int namesRun = 0;
    // [frag-611] the origin of the files libtorrent made. absent: files that were not on the disk when this torrent
    // first wanted them, looked at before libtorrent could write a byte of them (a record of an earlier version has
    // none: no file of it has an origin). origins: the identity (mx::FileIdentity) each of them had when the worker
    // first saw it on the disk, made by libtorrent. Only such a file can go by its known blocks (Download::dropReleased)
    QSet<int> absent;
    QMap<int, QVariantMap> origins;
    // [seed-611] without its row in Transfers: not a key of the record (6.10 writes records again with the keys it knows)
    // but its note in <torrents>/rowless.json (bt_norow.cpp)
    bool noRow = false;
    // [frag-611] a drop of files that runs (bt_drop.cpp): what goes, the content the engine checks, the pieces written
    // back from the sidecar <id>.dropedges and the mark its edited resume data carries. Empty: none (a sidecar is a stray)
    QVariantMap drop;
    QVariantMap toVariant() const;
    static Record fromVariant(const QVariantMap &m);
};

QString hexId(const lt::info_hash_t &ih);
// [net-3] bt/webSeeds off: a torrent is added without its web seeds (url-list / httpseeds), so
// libtorrent never asks them (removing them after the torrent was added came too late)
void stripWebSeeds(lt::add_torrent_params &atp, bool webSeedsOn);          // v1 hex, else truncated v2 hex
// [i2p-616] the record of a torrent "only over I2P" is on the disk (read or not: a lock, a virus scanner, rights keep it
// as it is, [seed-611]): the open session never takes that torrent. openDataDir: the open session's folder (bt)
bool hiddenRecordExists(const QString &openDataDir, const QString &id);
QString toHex(const lt::sha1_hash &h);
// [trk-1] (bt_trackers.cpp) the trackers of a torrent that is being added
QList<Tracker> trackersOf(const lt::add_torrent_params &atp);
void addExtraTrackers(lt::add_torrent_params &atp, const QStringList &extra);   // bt/extraTrackers, in a tier of their own
void applyTrackerEdit(lt::add_torrent_params &atp, const TrackerEdit &edit);     // what the user changed wins
QString endpointString(const QString &host, int port);
bool parseHostPort(const QString &s, QString *host, int *port, int defaultPort);

// libtorrent settings for the config. online=false → no listen socket, no DHT/LSD/UPnP/NAT-PMP.
// [bw-2] request queue and send buffer sizes that suit the rate limits (see bt_common.cpp)
void applyRatePacing(lt::settings_pack &p, int downBps, int upBps, int upPeers);
lt::settings_pack makeSettingsPack(const Config &c, bool online, int effectiveListenPort,
                                   const QStringList &userNodes, int downBps, int upBps);

// Linux/BSD: locate the system CA bundle and export SSL_CERT_FILE / SSL_CERT_DIR so the
// statically linked OpenSSL inside libtorrent verifies HTTPS trackers. No-op on Windows (libtorrent
// loads the Windows ROOT store itself) and when the variables are already set. Returns what it used.
QString setupCaBundle();

// [lt-1] A random port that TCP and UDP can both listen on now (on these addresses; none: all). libtorrent
// binds TCP to port 0 and UDP to the port it got: on Windows that port is often reserved for UDP
// (Hyper-V, WSL: "excluded port ranges"), the bind is refused and nothing listens, so no DHT and no
// trackers until the next start. 0: none found.
int pickListenPort(const QStringList &addresses, bool ipv6);

// Atomic file helpers (write to temp + rename), the content is on the disk before it replaces the old
// file. synced false: written plainly, for a file that is cheap to lose (a sync takes 10 ms and more on
// a hard disk).
bool writeFileAtomic(const QString &path, const QByteArray &data, QString *error = nullptr, bool synced = true);
// [small-611] test seam (tst_bt_record): the next n writes of a file whose name ends with `suffix` (".json", ".fastresume",
// ".torrent") fail as a file held open by another program makes them fail on Windows; n = 0 ends it
void failWritesForTest(const QString &suffix, int n);
// [seed-611] a record that only lets a file seed may end when its file was away (mx::fileFate) for longer than this; one
// that keeps a file from being shared never ends by time while the library lists the file as offline
inline constexpr qint64 kAwayMaxMs = 90LL * 24 * 3600 * 1000;
QByteArray readFile(const QString &path, qint64 maxSize = 64 * 1024 * 1024);

} // namespace bt
} // namespace mx
