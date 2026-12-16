// SPDX-License-Identifier: GPL-3.0-or-later
// [audit-611] A profile with something in every store, made through the program's own code, and what must become of
// each entry. The same file is built against the code of 6.10 (tests/core/profile610.sh: the profile of a user who
// updates, written by 6.10 itself; the check that 6.10 opens the cleaned profile again) and against this tree
// (tst_profile_sweep, when no 6.10 build is at hand). It uses nothing that 6.10 does not have.
//
// Layout below `root`: profile/ (the profile), share/ (a shared folder), share/excluded/ (unshared there), outside/
// (files hashed once, not shared), away/ (a shared folder whose drive is away: removed after), and
// manifest.json (what is alive and what is dead, hash by hash).
#pragma once

#include "core/dao.h"
#include "core/database.h"
#include "core/engine/upload_totals.h"
#include "core/json_settings.h"
#include "core/library.h"
#include "mx/simple_settings.h"
#include "mx/settings_keys.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSaveFile>

namespace mx::profile610 {

struct Scale {
    int files = 40;          // shared files that stay
    int dead = 20;           // shared files deleted
    int outside = 10;        // files outside the shares, still there
    int goneOutside = 10;    // files outside the shares, gone (no drive noted: away for the sweep, 90 days)
    int away = 10;           // files of the shared folder that is away
    int rows = 300;          // finished rows of Transfers
    int sourcesPerRow = 200; // other networks' sources of each finished row (and 2 BitTorrent ones)
    int running = 2;         // running rows with too many sources
    int runningSources = 2500;
    int deadLinks = 30;      // hash links of nothing
    int deadUploads = 20;    // upload totals of nothing (files), and as many of torrents
};

inline Scale heavyScale()
{
    Scale s;
    s.files = 20000;
    s.dead = 2000;
    s.outside = 1000;
    s.goneOutside = 1000;
    s.away = 500;
    s.rows = 5000;
    s.sourcesPerRow = 200;   // 1,000,000 sources of finished rows
    s.running = 4;
    s.deadLinks = 20000;
    s.deadUploads = 10000;
    return s;
}

inline QByteArray fake(const char *kind, const QString &what, int len)
{
    return QCryptographicHash::hash((QString::fromLatin1(kind) + QLatin1Char(':') + what).toUtf8(), QCryptographicHash::Sha256).left(len);
}

inline FileHashes hashesOf(const QString &what)
{
    FileHashes h;
    h.ed2k = fake("ed2k", what, 16);
    h.aich = fake("aich", what, 20);
    h.sha1 = fake("sha1", what, 20);
    h.tth = fake("tth", what, 24);
    return h;
}

inline QString hex(const QByteArray &b) { return QString::fromLatin1(b.toHex()); }

inline bool writeBytes(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

// A file on the disk and its row in the hash cache (as the library stores it after reading it).
inline void cacheFile(LibraryDao &dao, const QString &path, const QString &what, bool create = true)
{
    if (create) writeBytes(path, ("OctoMX test file " + what).toUtf8());
    const QFileInfo fi(path);
    LibraryRecord r;
    r.path = QDir::cleanPath(fi.absoluteFilePath());
    r.size = create ? fi.size() : 100;
    r.mtimeMs = create ? fi.lastModified().toMSecsSinceEpoch() : 1600000000000;
    r.hashes = hashesOf(what);
    r.hashedAt = QDateTime::currentDateTime();
    dao.store(r);
}

// Makes the profile and writes manifest.json. false: something could not be written.
inline bool makeProfile(const QString &root, const Scale &sc)
{
    const QDir r(root);
    const QString prof = r.filePath(QStringLiteral("profile")), share = r.filePath(QStringLiteral("share")),
                  outside = r.filePath(QStringLiteral("outside")), gone = r.filePath(QStringLiteral("gone-outside")),
                  away = r.filePath(QStringLiteral("away"));
    for (const QString &d : {prof, share, outside, away}) QDir().mkpath(d);
    QJsonObject man;
    auto list = [&man](const char *key, const QString &v) {
        QJsonArray a = man.value(QLatin1String(key)).toArray();
        a.append(v);
        man.insert(QLatin1String(key), a);
    };
    Database db;
    if (!db.open(QDir(prof).filePath(QStringLiteral("octomx.db")))) return false;
    LibraryDao lib(&db);
    lib.addFolder(QDir::cleanPath(share), true);
    lib.addFolder(QDir::cleanPath(away), true);
    // [net-611] a folder unshared once and deleted since (the row of library_excluded means nothing now), and one there
    lib.setExcluded(QDir::cleanPath(share + QStringLiteral("/excluded")), true);
    QDir().mkpath(share + QStringLiteral("/excluded"));
    lib.setExcluded(QDir::cleanPath(share + QStringLiteral("/deleted-excluded")), true);
    list("excludedAlive", QDir::cleanPath(share + QStringLiteral("/excluded")));
    list("excludedDead", QDir::cleanPath(share + QStringLiteral("/deleted-excluded")));
    for (int i = 0; i < sc.files; ++i) {
        const QString w = QStringLiteral("alive-%1").arg(i);
        cacheFile(lib, QStringLiteral("%1/d%2/a%3.mp3").arg(share).arg(i / 1000).arg(i), w);
        list("filesShared", hex(hashesOf(w).ed2k));
    }
    for (int i = 0; i < sc.dead; ++i) {
        const QString w = QStringLiteral("dead-%1").arg(i);
        cacheFile(lib, QStringLiteral("%1/dead/x%2.mp3").arg(share).arg(i), w);
        list("filesDead", hex(hashesOf(w).ed2k));
    }
    for (int i = 0; i < sc.outside; ++i) {
        const QString w = QStringLiteral("outside-%1").arg(i);
        cacheFile(lib, QStringLiteral("%1/u%2.mp3").arg(outside).arg(i), w);
        list("filesOutside", hex(hashesOf(w).ed2k));
    }
    for (int i = 0; i < sc.goneOutside; ++i) {
        const QString w = QStringLiteral("gone-outside-%1").arg(i);
        cacheFile(lib, QStringLiteral("%1/g%2.mp3").arg(gone).arg(i), w, false);
        list("filesGoneOutside", hex(hashesOf(w).ed2k));
    }
    for (int i = 0; i < sc.away; ++i) {
        const QString w = QStringLiteral("away-%1").arg(i);
        cacheFile(lib, QStringLiteral("%1/w%2.mp3").arg(away).arg(i), w);
        list("filesAway", hex(hashesOf(w).ed2k));
    }
    db.flush();
    // the rows of Transfers: finished ones with many sources, running ones with too many
    DownloadsDao dl(&db);
    HashLinksDao links(&db);
    auto sources = [](int row, int n, Net net, const QString &tag) {
        QList<SearchSource> out;
        for (int k = 0; k < n; ++k) {
            SearchSource s;
            s.net = net;
            s.user.net = net;
            s.user.id = QStringLiteral("%1-%2-%3").arg(tag).arg(row).arg(k);
            s.uri = net == Net::BitTorrent ? QStringLiteral("magnet:?xt=urn:btih:%1&k=%2").arg(row).arg(k)
                                           : QStringLiteral("ed2k-peer://10.%1.%2.%3:4662").arg(row % 250).arg(k / 250).arg(k % 250);
            out << s;
        }
        return out;
    };
    for (int i = 0; i < sc.rows + sc.running; ++i) {
        const bool running = i >= sc.rows;
        DownloadRecord rec;
        rec.id = QStringLiteral("row-%1").arg(i);
        rec.name = QStringLiteral("row %1.mp3").arg(i);
        rec.size = 1000 + i;
        rec.hashes = hashesOf(QStringLiteral("row-%1").arg(i));
        rec.hashes.btih = fake("btih", rec.id, 20);
        rec.state = running ? int(TransferState::Paused) : int(TransferState::Completed);
        rec.savePath = QDir(prof).filePath(QStringLiteral("incoming/") + rec.name);
        rec.added = QDateTime::currentDateTime();
        if (!running) rec.completed = rec.added;
        if (!dl.upsert(rec)) return false;
        // added in turns, so that last_seen orders them (the newest ones are kept)
        const QList<SearchSource> other = sources(i, running ? sc.runningSources : sc.sourcesPerRow, Net::ED2K, QStringLiteral("e"));
        for (int k = 0; k < other.size(); k += 500) dl.addSources(rec.id, other.mid(k, 500));
        dl.addSources(rec.id, sources(i, 2, Net::BitTorrent, QStringLiteral("b")));
        list(running ? "rowsRunning" : "rowsFinished", rec.id);
        // the row's own hash link: alive with the row
        links.upsert(rec.hashes, rec.size, rec.name, QStringLiteral("download"));
        list("linksAlive", hex(rec.hashes.ed2k));
    }
    // the hash links of shared files seeded as torrents: alive with the file; of away files too
    for (int i = 0; i < qMin(sc.files, 2000); ++i) {
        FileHashes h = hashesOf(QStringLiteral("alive-%1").arg(i));
        h.btih = fake("btih", QStringLiteral("seed-%1").arg(i), 20);
        links.upsert(h, -1, QString(), QStringLiteral("library"));
        list("linksAlive", hex(h.ed2k));
    }
    for (int i = 0; i < sc.away; ++i) {
        FileHashes h = hashesOf(QStringLiteral("away-%1").arg(i));
        h.btih = fake("btih", QStringLiteral("away-%1").arg(i), 20);
        links.upsert(h, -1, QString(), QStringLiteral("library"));
        list("linksAlive", hex(h.ed2k));
    }
    // ... and of things that are gone: deleted shared files, removed rows
    for (int i = 0; i < sc.deadLinks; ++i) {
        FileHashes h = hashesOf(QStringLiteral("dead-link-%1").arg(i));
        h.btih = fake("btih", QStringLiteral("dead-link-%1").arg(i), 20);
        links.upsert(h, -1, QString(), i % 2 ? QStringLiteral("library") : QStringLiteral("download"));
        list("linksDead", hex(h.ed2k));
    }
    // upload totals per file (eD2k uploads of shared files and of rows; of deleted files) and of torrents that left
    {
        engine::UploadTotals up(&db);
        up.load();
        for (int i = 0; i < qMin(sc.files, 2000); ++i) {
            const FileHashes h = hashesOf(QStringLiteral("alive-%1").arg(i));
            up.add(h, 1000 + i);
            list("uploadsAlive", QStringLiteral("t") + hex(h.tth));
        }
        for (int i = 0; i < qMin(sc.rows, 2000); ++i) {
            up.addTorrent(hex(fake("btih", QStringLiteral("row-%1").arg(i), 20)), 5000 + i, 0);
            list("uploadsAlive", QStringLiteral("btih:") + hex(fake("btih", QStringLiteral("row-%1").arg(i), 20)));
        }
        for (int i = 0; i < sc.deadUploads; ++i) {
            const FileHashes h = hashesOf(QStringLiteral("dead-upload-%1").arg(i));
            up.add(h, 700 + i);
            list("uploadsDead", QStringLiteral("t") + hex(h.tth));
            const QString t = hex(fake("btih", QStringLiteral("gone-torrent-%1").arg(i), 20));
            up.addTorrent(t, 800 + i, 0);
            list("uploadsDead", QStringLiteral("btih:") + t);
        }
        up.setClosing();
    }
    db.flush();
    db.close();
    // the files of the shares that were deleted, the away drive that is not there now
    QDir(share + QStringLiteral("/dead")).removeRecursively();
    QDir(away).removeRecursively();
    // update packages: older and the same version (never installable again), a newer one on its way and ready
    const QDir up(QDir(prof).filePath(QStringLiteral("updates")));
    QDir().mkpath(up.path());
    for (const char *n : {"OctoMX-5.15-linux-x86_64.tar.xz", "OctoMX-6.02-linux-x86_64.tar.xz.part"}) {
        writeBytes(up.filePath(QLatin1String(n)), QByteArray(4096, 'u'));
        list("packagesDead", QLatin1String(n));
    }
    for (const char *n : {"OctoMX-99.0-linux-x86_64.tar.xz", "OctoMX-99.1-linux-x86_64.tar.xz.part", "notes of mine.txt"}) {
        writeBytes(up.filePath(QLatin1String(n)), QByteArray(4096, 'n'));
        list("packagesAlive", QLatin1String(n));
    }
    // logs above the number kept (5)
    for (int i = 1; i <= 9; ++i) {
        const QString n = QStringLiteral("octomx.%1.log").arg(i);
        writeBytes(QDir(prof).filePath(QStringLiteral("logs/") + n), "old log\n");
        list(i <= 5 ? "logsAlive" : "logsDead", n);
    }
    // the routers of 12 networks (UPnP), remembered by 6.10 without a time
    {
        JsonSettings s(QDir(prof).filePath(QStringLiteral("settings.json")));
        s.load();
        QVariantMap igd;
        for (int i = 0; i < 12; ++i)
            igd.insert(QStringLiteral("192.168.%1.1").arg(i), QVariantMap{{QStringLiteral("location"), QStringLiteral("http://192.168.%1.1:5000/desc.xml").arg(i)},
                                                                         {QStringLiteral("controlUrl"), QStringLiteral("/ctl")},
                                                                         {QStringLiteral("serviceType"), QStringLiteral("urn:schemas-upnp-org:service:WANIPConnection:1")}});
        s.setValue(QStringLiteral("diag/igdCache"), igd);
        s.setValue(QStringLiteral("misc/logKeepFiles"), 5);
        s.sync();
    }
    // leftovers of the stores other workers own (seed-611, del-611, frag-611): checked once their sweeps are merged
    writeBytes(QDir(prof).filePath(QStringLiteral("bt/torrents/") + QString(40, QLatin1Char('d')) + QStringLiteral(".fastresume")), "d8:file-format22:libtorrent resume filee");
    list("btStrayDead", QString(40, QLatin1Char('d')) + QStringLiteral(".fastresume"));
    {
        const QString gonePath = QDir::cleanPath(r.filePath(QStringLiteral("deleted-folder/inner.bin")));
        QSaveFile f(QDir(prof).filePath(QStringLiteral("withheld-files.json")));
        if (f.open(QIODevice::WriteOnly)) {
            const QJsonObject e{{QStringLiteral("path"), gonePath}, {QStringLiteral("size"), 10}, {QStringLiteral("mtime"), 1600000000000.0}};
            f.write(QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("files"), QJsonArray{e}}}).toJson());
            f.commit();
        }
        list("withheldDead", gonePath);
    }
    {   // [frag-611] the origin of a multi-file torrent whose files were deleted with their folder
        const QString saveDir = QDir::cleanPath(r.filePath(QStringLiteral("deleted-torrent-folder")));
        const QString btih = hex(fake("btih", QStringLiteral("origin-gone"), 20));
        const QJsonObject o{{QStringLiteral("btih"), btih}, {QStringLiteral("name"), QStringLiteral("gone bundle")},
                            {QStringLiteral("save"), saveDir}, {QStringLiteral("link"), QString()},
                            {QStringLiteral("files"), QJsonArray{QJsonArray{0, QStringLiteral("gone bundle/a.bin"), 10},
                                                                 QJsonArray{1, QStringLiteral("gone bundle/b.bin"), 20}}}};
        QSaveFile f(QDir(prof).filePath(QStringLiteral("torrent-origins.json")));
        if (f.open(QIODevice::WriteOnly)) {
            f.write(QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("torrents"), QJsonArray{o}}}).toJson());
            f.commit();
        }
        list("originsDead", btih);
    }
    QFile mf(r.filePath(QStringLiteral("manifest.json")));
    if (!mf.open(QIODevice::WriteOnly)) return false;
    mf.write(QJsonDocument(man).toJson());
    return true;
}

inline QJsonObject manifestOf(const QString &root)
{
    QFile f(QDir(root).filePath(QStringLiteral("manifest.json")));
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}

// The cleaned profile opened by this code (6.10 when built there): it opens, shares the files that stay with their
// hashes, has every row and every hash link that stays. Empty: all well, else what is missing.
inline QStringList checkProfile(const QString &root)
{
    QStringList bad;
    const QJsonObject man = manifestOf(root);
    if (man.isEmpty()) return {QStringLiteral("no manifest")};
    const QString prof = QDir(root).filePath(QStringLiteral("profile"));
    Database db;
    QString err;
    if (!db.open(QDir(prof).filePath(QStringLiteral("octomx.db")), &err)) return {QStringLiteral("the database does not open: ") + err};
    if (db.recovered() != Database::NotNeeded) bad << QStringLiteral("the database was recovered");
    {
        SimpleSettings settings;
        Library lib(&settings, &db);
        lib.start();
        if (!lib.waitIdle(600000)) bad << QStringLiteral("the library did not finish");
        QSet<QString> shared;
        for (const SharedFile &f : lib.sharedFiles()) shared.insert(hex(f.hashes.ed2k));
        for (const QJsonValue &v : man.value(QLatin1String("filesShared")).toArray())
            if (!shared.contains(v.toString())) bad << QStringLiteral("a shared file is not shared: ") + v.toString();
        lib.stop();
    }
    DownloadsDao dl(&db);
    QSet<QString> ids;
    for (const DownloadRecord &r : dl.all()) ids.insert(r.id);
    for (const char *k : {"rowsFinished", "rowsRunning"})
        for (const QJsonValue &v : man.value(QLatin1String(k)).toArray())
            if (!ids.contains(v.toString())) bad << QStringLiteral("a row is gone: ") + v.toString();
    HashLinksDao links(&db);
    for (const QJsonValue &v : man.value(QLatin1String("linksAlive")).toArray()) {
        FileHashes h;
        h.ed2k = QByteArray::fromHex(v.toString().toLatin1());
        if (links.find(h).isEmpty()) bad << QStringLiteral("a hash link is gone: ") + v.toString();
    }
    db.close();
    if (bad.size() > 20) bad = bad.mid(0, 20) << QStringLiteral("...");
    return bad;
}

} // namespace mx::profile610
