// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/engine/upload_totals.h"

#include "core/database.h"
#include "mx/plugin.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include <algorithm>

namespace mx::engine {

namespace {
const QString kNs = QStringLiteral("fileUploads");
const QString kImported = QStringLiteral("library-imported");
const QString kTorrent = QStringLiteral("btih:");

// the hashes of the file itself, as index keys (strongest first)
QList<QByteArray> hashKeys(const FileHashes &h)
{
    QList<QByteArray> out;
    const std::pair<char, const QByteArray *> kinds[] = {{'2', &h.sha256}, {'t', &h.tth},  {'s', &h.sha1},
                                                         {'e', &h.ed2k},   {'a', &h.aich}, {'m', &h.md5}};
    for (const auto &k : kinds)
        if (!k.second->isEmpty()) out << k.first + *k.second;
    return out;
}

FileHashes withoutTorrent(FileHashes h)
{
    h.btih.clear();
    h.btFileIndex = -1;
    h.btFileRoot.clear();
    return h;
}
} // namespace

UploadTotals::UploadTotals(Database *db)
    : m_db(db)
{
    m_timer.setSingleShot(true);
    m_timer.setInterval(10000);
    QObject::connect(&m_timer, &QTimer::timeout, &m_timer, [this] { flush(); });
}

void UploadTotals::load()
{
    if (!m_db || !m_db->isOpen()) return;
    bool imported = false;
    QSqlQuery q = m_db->exec(QStringLiteral("SELECT key, value FROM kv WHERE ns=?"), {kNs});
    while (q.next()) {
        const QString key = q.value(0).toString();
        if (key == kImported) {
            imported = true;
            continue;
        }
        const QVariantMap m = QJsonDocument::fromJson(q.value(1).toByteArray()).object().toVariantMap();
        const int id = newEntry(key, FileHashes::fromVariant(m.value(QStringLiteral("hashes")).toMap()));
        m_entries[id].total = m.value(QStringLiteral("sent")).toLongLong();
        m_entries[id].path = m.value(QStringLiteral("path")).toString();
    }
    if (imported) return;
    q = m_db->exec(QStringLiteral("SELECT path, uploaded, ed2k, aich, sha1, tth, sha256, md5 FROM library_files WHERE uploaded>0"));
    while (q.next()) {
        FileHashes h;
        h.ed2k = q.value(2).toByteArray();
        h.aich = q.value(3).toByteArray();
        h.sha1 = q.value(4).toByteArray();
        h.tth = q.value(5).toByteArray();
        h.sha256 = q.value(6).toByteArray();
        h.md5 = q.value(7).toByteArray();
        add(h, q.value(1).toLongLong(), q.value(0).toString());
    }
    for (Entry &e : m_entries) e.session = 0;
    m_dirty.insert(kImported);
    flush();
}

int UploadTotals::newEntry(const QString &key, const FileHashes &hashes)
{
    const int id = m_next++;
    Entry e;
    e.key = key;
    e.hashes = hashes;
    m_entries.insert(id, e);
    m_byKey.insert(key, id);
    index(id);
    return id;
}

void UploadTotals::index(int id)
{
    for (const QByteArray &k : hashKeys(m_entries.value(id).hashes)) m_byHash.insert(k, id);
}

UploadTotals::Ids UploadTotals::ofFile(const FileHashes &file) const
{
    Ids out;
    for (const QByteArray &k : hashKeys(file)) {
        const int id = m_byHash.value(k);
        if (id && !m_entries.value(id).hashes.conflicts(withoutTorrent(file))) out.insert(id);
    }
    return out;
}

void UploadTotals::add(const FileHashes &fileIn, qint64 bytes, const QString &path)
{
    const FileHashes file = withoutTorrent(fileIn);
    const QList<QByteArray> keys = hashKeys(file);
    if (keys.isEmpty()) return;
    const Ids known = ofFile(file);
    const int id = known.isEmpty() ? newEntry(QString::fromLatin1(keys.first().left(1) + keys.first().mid(1).toHex()), file)
                                   : *std::min_element(known.cbegin(), known.cend());
    Entry &e = m_entries[id];
    // a network that knows more hashes shows that two counts were of one file
    for (int other : known) {
        if (other == id) continue;
        const Entry o = m_entries.take(other);
        e.hashes.mergeFrom(o.hashes);
        e.total += o.total;
        e.session += o.session;
        m_byKey.remove(o.key);
        changed(o.key);
    }
    e.hashes.mergeFrom(file);
    if (!path.isEmpty()) e.path = place(path);
    e.total = qMax<qint64>(0, e.total + bytes);
    e.session = qMax<qint64>(0, e.session + bytes);
    const QString key = e.key;
    index(id);
    changed(key);
}

void UploadTotals::addSeed(const FileHashes &file, qint64 total, qint64 session, const QString &path)
{
    if (total <= 0) return;
    add(file, total, path);
    for (int id : ofFile(file)) m_entries[id].session = qMax<qint64>(0, m_entries[id].session - total + session);
}

void UploadTotals::addTorrent(const QString &torrentId, qint64 total, qint64 session)
{
    if (torrentId.isEmpty() || total <= 0) return;
    const QString key = kTorrent + torrentId;
    int id = m_byKey.value(key);
    if (!id) id = newEntry(key, {});
    m_entries[id].total += total;
    m_entries[id].session += session;
    changed(key);
}

void UploadTotals::changed(const QString &key)
{
    m_dirty.insert(key);
    if (m_closing) flush();
    else if (!m_timer.isActive()) m_timer.start();
}

void UploadTotals::flush()
{
    m_timer.stop();
    if (m_dirty.isEmpty() || !m_db || !m_db->isOpen()) return;
    QList<QPair<QString, QByteArray>> rows;   // an empty value = delete
    for (const QString &key : std::as_const(m_dirty)) {
        if (key == kImported) {
            rows << qMakePair(key, QByteArray("1"));
            continue;
        }
        const int id = m_byKey.value(key);
        QByteArray value;
        if (id) {
            const Entry &e = m_entries[id];
            QVariantMap m{{QStringLiteral("sent"), e.total}};
            if (!e.hashes.isEmpty()) m.insert(QStringLiteral("hashes"), e.hashes.toVariant());
            if (!e.path.isEmpty()) m.insert(QStringLiteral("path"), e.path);
            value = QJsonDocument(QJsonObject::fromVariantMap(m)).toJson(QJsonDocument::Compact);
        }
        rows << qMakePair(key, value);
    }
    m_dirty.clear();
    // [audit-611] updated: the profile's clock, which only moves forward (ProfileSweep spares a total written after it
    // took its copies; a wall clock set back would make a new one look older)
    const qint64 at = m_db->clock().now();
    m_db->deferWrite([rows, at](QSqlDatabase &db) {
        for (const auto &r : rows) {
            QSqlQuery q(db);
            if (r.second.isEmpty()) {
                q.prepare(QStringLiteral("DELETE FROM kv WHERE ns=? AND key=?"));
            } else {
                q.prepare(QStringLiteral("INSERT INTO kv (value,ns,key,updated) VALUES (?,?,?,?)"
                                         " ON CONFLICT(ns,key) DO UPDATE SET value=excluded.value, updated=excluded.updated"));
                q.addBindValue(r.second);
            }
            q.addBindValue(kNs);
            q.addBindValue(r.first);
            if (!r.second.isEmpty()) q.addBindValue(at);
            q.exec();
        }
    });
}

QList<UploadTotals::SweepEntry> UploadTotals::sweepCopy() const   // [audit-611]
{
    QList<SweepEntry> out;
    out.reserve(m_entries.size());
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) out << SweepEntry{it.key(), it->key, it->hashes, it->path, it->total};
    return out;
}

QStringList UploadTotals::drop(const QList<SweepEntry> &dead)   // [audit-611]
{
    QStringList gone;
    for (const SweepEntry &e : dead) {
        const auto it = m_entries.find(e.id);
        if (it == m_entries.end() || it->key != e.key || it->total != e.total) continue;   // gone, or counting again
        for (const QByteArray &k : hashKeys(it->hashes))
            if (m_byHash.value(k) == it.key()) m_byHash.remove(k);
        m_byKey.remove(it->key);
        m_dirty.remove(it->key);
        gone << it->key;
        m_entries.erase(it);
    }
    return gone;
}

UploadTotals::Ids UploadTotals::ofTorrent(const QString &torrentId) const
{
    const int id = m_byKey.value(kTorrent + torrentId);
    return id ? Ids{id} : Ids{};
}

UploadTotals::Ids UploadTotals::at(const QString &path) const
{
    Ids out;
    if (path.isEmpty()) return out;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it)
        if (it->path == path) out.insert(it.key());
    return out;
}

UploadTotals::Ids UploadTotals::below(const QString &dir) const
{
    Ids out;
    if (dir.isEmpty()) return out;
    const QString d = dir + QLatin1Char('/');
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it)
        if (it->path.startsWith(d)) out.insert(it.key());
    return out;
}

void UploadTotals::sum(const Ids &ids, qint64 *total, qint64 *session) const
{
    for (int id : ids) {
        const auto it = m_entries.constFind(id);
        if (it == m_entries.cend()) continue;
        *total += it->total;
        *session += it->session;
    }
}

QString UploadTotals::place(const QString &path) const
{
    const QString p = QDir::cleanPath(QDir::fromNativeSeparators(path));
    const int slash = int(p.lastIndexOf(QLatin1Char('/')));
    if (slash < 0) return p;
    const QString dir = p.left(slash);
    auto it = m_folders.constFind(dir);
    if (it == m_folders.cend()) {
        const QString real = QFileInfo(dir).canonicalFilePath();
        if (real.isEmpty()) return p;   // not there (now): not remembered
        it = m_folders.insert(dir, real);
    }
    return it.value() + p.mid(slash);
}

// ------------------------------------------------------------------------------------------------

QHash<QString, FileTraffic> fileTraffic(const QList<TrafficRow> &downloads, const QList<TransferInfo> &uploads,
                                        const TorrentBackend *backend, const UploadTotals &totals)
{
    struct Torrent {
        qint64 total = 0, session = 0;
        int up = 0;
        QString file;   // the path of a torrent of one file
    };
    QHash<QString, Torrent> torrents;
    QHash<QString, QString> torrentAt;
    if (backend) {
        for (const QString &id : backend->torrents()) {
            const TorrentSnapshot sn = backend->snapshot(id);
            Torrent t;
            t.total = sn.uploadedBytes;
            t.session = sn.uploadedSession;
            t.up = sn.rateUpBps;
            if (sn.files.size() == 1 && !sn.savePath.isEmpty()) {
                t.file = totals.place(sn.savePath + QLatin1Char('/') + sn.files.first().path);
                torrentAt.insert(t.file, id);
            }
            torrents.insert(id, t);
        }
    }
    QHash<int, int> rate;   // what the other networks send of a file now
    for (const TransferInfo &u : uploads)
        if (u.state == TransferState::Transferring && !u.networks.contains(Net::BitTorrent))
            for (int id : totals.ofFile(u.hashes)) rate[id] += u.rateUpBps;

    struct Parts {
        UploadTotals::Ids files;
        QSet<QString> torrents;
    };
    const auto value = [&](const Parts &p) {
        FileTraffic v;
        UploadTotals::Ids ids = p.files;
        for (int id : p.files) v.rateUpBps += rate.value(id);
        for (const QString &id : p.torrents) {
            const Torrent t = torrents.value(id);
            v.uploadedTotal += t.total;
            v.uploadedSession += t.session;
            v.rateUpBps += t.up;
            ids += totals.ofTorrent(id);   // what it sent before it was added again
        }
        totals.sum(ids, &v.uploadedTotal, &v.uploadedSession);
        return v;
    };

    QHash<QString, FileTraffic> out;
    QHash<int, QString> rowOfFile;
    QHash<QString, QString> rowOfTorrent;
    for (const TrafficRow &d : downloads) {
        Parts p;
        p.files = totals.ofFile(d.info.hashes);
        p.torrents = QSet<QString>(d.torrents.cbegin(), d.torrents.cend());
        if (!d.info.savePath.isEmpty()) {
            const QString at = totals.place(d.info.savePath);
            if (d.info.isBundle) p.files += totals.below(at);          // files of it sent over the other networks
            else if (const QString t = torrentAt.value(at); !t.isEmpty()) p.torrents.insert(t);   // the finished file, seeded
            if (!d.info.isBundle)   // [lt-1] ... under the name it has now
                for (int id : std::as_const(p.files))
                    if (const QString t = torrentAt.value(totals.pathOf(id)); !t.isEmpty()) p.torrents.insert(t);
        }
        FileTraffic v = value(p);
        v.size = d.info.size;
        v.rateDownBps = d.info.rateDownBps;
        out.insert(d.info.id, v);
        for (int id : std::as_const(p.files)) rowOfFile.insert(id, d.info.id);
        for (const QString &id : std::as_const(p.torrents)) rowOfTorrent.insert(id, d.info.id);
    }
    for (const TransferInfo &u : uploads) {
        Parts p;
        QString row;
        if (u.networks.contains(Net::BitTorrent)) {
            const QString id = QString::fromLatin1(u.hashes.btih.toHex());
            p.torrents.insert(id);
            p.files = totals.at(torrents.value(id).file);
            row = rowOfTorrent.value(id);
        } else {
            p.files = totals.ofFile(u.hashes);
            for (int id : std::as_const(p.files)) {
                if (const QString t = torrentAt.value(totals.pathOf(id)); !t.isEmpty()) p.torrents.insert(t);
                // (one file of a bundle has its own numbers, not those of the bundle)
                if (const QString r = rowOfFile.value(id); !r.isEmpty() && out.value(r).size == u.size) row = r;
            }
        }
        if (!row.isEmpty()) {   // a download of the same file: the same numbers
            const FileTraffic v = out.value(row);
            out.insert(u.id, v);
            continue;
        }
        FileTraffic v = value(p);
        v.size = u.size;
        out.insert(u.id, v);
    }
    return out;
}

} // namespace mx::engine
