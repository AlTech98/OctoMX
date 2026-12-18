// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] What one download sees of the rest of the program: the one place where "a hidden download uses
// nothing of the open side" is enforced. A Download reaches the networks, the hash links, the shared
// files and the torrent sessions only through its host, and its host is this view.
//   hidden (a torrent "only over I2P"): there are no networks, no hash links and no shared files; of the
//     torrent backend only the torrents that are there over I2P exist, and a torrent it adds is one of them.
//   open: torrents that are there over I2P do not exist. When new torrents may only be used over I2P, an
//     open download cannot start one (a web link that turns out to be a torrent, a torrent found for a file).
#pragma once

#include <QtCore/QUrl>

#include <algorithm>

#include "core/engine/download.h"
#include "mx/i2p.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"

namespace mx::engine {

class HostView : public EngineHost, private TorrentBackend {
public:
    explicit HostView(EngineHost *real) : m_real(real) {}

    I2pMode mode = I2pMode::Off;   // of the torrents this download starts
    bool hidden = false;           // it is a torrent "only over I2P"
    EngineHost *real() const { return m_real; }
    TorrentBackend *realBackend() const { return m_real->backend(); }

    // ---- EngineHost: the open side
    QList<NetworkPlugin *> plugins() const override { return hidden ? QList<NetworkPlugin *>() : m_real->plugins(); }
    bool pluginUsable(NetworkPlugin *p) const override { return !hidden && m_real->pluginUsable(p); }
    NetworkPlugin *pluginFor(Net n) const override { return hidden ? nullptr : m_real->pluginFor(n); }
    HashLinksDao *links() const override { return hidden ? nullptr : m_real->links(); }
    Library *library() const override { return hidden ? nullptr : m_real->library(); }
    TorrentBackend *backend() const override { return m_real->backend() ? const_cast<HostView *>(this) : nullptr; }
    // ---- and what is not of any side
    Settings *settings() const override { return m_real->settings(); }
    DownloadsDao *dao() const override { return m_real->dao(); }
    QThreadPool *pool() const override { return m_real->pool(); }
    const Tuning &tuning() const override { return m_real->tuning(); }
    QString incomingDir() const override { return m_real->incomingDir(); }
    QString incompleteDir() const override { return m_real->incompleteDir(); }
    bool keptPart(const QString &path) const override { return m_real->keptPart(path); }   // [slsk-1] files, of no side
    bool partInList(const QString &path, const Download *except) const override { return m_real->partInList(path, except); }
    int openSourcesGlobal() const override { return m_real->openSourcesGlobal(); }
    qint64 bufferedGlobal() const override { return m_real->bufferedGlobal(); }
    void changed(Download *d, bool important) override { m_real->changed(d, important); }
    void finished(Download *d) override { m_real->finished(d); }
    // [ask-612] an "only over I2P" download takes up no file that was there (Download::foreignDataStops): no claims
    QHash<QString, OwnClaim> ownClaims(const QString &tid, const QString &save, bool *pending = nullptr) const override
    {
        if (pending) *pending = false;
        return hidden ? QHash<QString, OwnClaim>() : m_real->ownClaims(tid, save, pending);
    }
    void completedFile(Download *d) override { m_real->completedFile(d); }
    void notice(Download *d, const QString &text) override { m_real->notice(d, text); }
    void sharingChanged() override { m_real->sharingChanged(); }
    // [iss-10] issue #41: a hidden download has no library (its file is offered over I2P only)
    bool librarySeeds(const QStringList &paths) const override { return !hidden && m_real->librarySeeds(paths); }
    bool i2pReady() const override { return m_real->i2pReady(); }
    void renamed(Download *d, bool ok, const QString &text) override { m_real->renamed(d, ok, text); }   // [iss-12]
    QString renameMarkerDir() const override { return m_real->renameMarkerDir(); }
    bool pathUsedByOther(const Download *self, const QString &p) const override { return m_real->pathUsedByOther(self, p); }
    QStringList torrentNamesIn(const Download *self, const QString &dir) const override { return m_real->torrentNamesIn(self, dir); }
    void restartWithSize(Download *d, qint64 size, const Sentence &text) override { m_real->restartWithSize(d, size, text); }
    void disposeFiles(const DisposeJob &job, std::function<void(const DisposeDone &)> done) override { m_real->disposeFiles(job, std::move(done)); }   // [del-1]
    void filesToChoose(Download *d, const QList<int> &proposed) override { m_real->filesToChoose(d, proposed); }   // [ask-files]
    void existingFiles(Download *d) override { m_real->existingFiles(d); }   // [ask-612]
    void withholdFiles(Download *d, const QStringList &paths) override { m_real->withholdFiles(d, paths); }   // [net-611] files, of no side
    void releaseWithheld(Download *d, const QString &dir) override { m_real->releaseWithheld(d, dir); }

private:
    // ---- TorrentBackend
    TorrentBackend *be() const { return m_real->backend(); }
    bool sees(const QString &id) const { return (be()->torrentI2pMode(id) == I2pMode::Only) == hidden; }

    QString addTorrent(const QString &uri, const QByteArray &file, const QString &dir, bool paused, const QList<int> &wanted, QString *error) override
    {
        if (!hidden && mode == I2pMode::Only) {
            if (error) *error = MX_TR("This is a torrent, and new torrents are only used over I2P: take its magnet link or its .torrent file");
            return QString();
        }
        const QString id = be()->addTorrentI2p(uri, file, dir, paused, wanted, hidden ? I2pMode::Only : mode, error);
        if (id.isEmpty() || sees(id)) return id;
        if (error) *error = MX_TR("This torrent is in the list already, only over I2P");
        return QString();
    }
    QString addTorrentI2p(const QString &uri, const QByteArray &file, const QString &dir, bool paused, const QList<int> &wanted, I2pMode, QString *error) override
    { return addTorrent(uri, file, dir, paused, wanted, error); }
    I2pMode torrentI2pMode(const QString &id) const override { return be()->torrentI2pMode(id); }
    QStringList torrents() const override
    {
        QStringList out;
        for (const QString &id : be()->torrents())
            if (sees(id)) out << id;
        return out;
    }
    TorrentSnapshot snapshot(const QString &id) const override { return sees(id) ? be()->snapshot(id) : TorrentSnapshot(); }
    TorrentDiag torrentDiagnostics(const QString &id) const override { return sees(id) ? be()->torrentDiagnostics(id) : TorrentDiag(); }
    QByteArray pieceHash(const QString &id, int piece) const override { return sees(id) ? be()->pieceHash(id, piece) : QByteArray(); }
    void removeTorrent(const QString &id, bool deleteFiles) override { if (sees(id)) be()->removeTorrent(id, deleteFiles); }
    // [seed-611] a torrent without its row (mx/plugin.h)
    bool keepWithoutRow(const QString &id) override { return sees(id) && be()->keepWithoutRow(id); }
    bool takeRowBack(const QString &id) override { return sees(id) && be()->takeRowBack(id); }
    QList<int> foreignFiles(const QString &id, const QList<int> &indexes) override { return sees(id) ? be()->foreignFiles(id, indexes) : indexes; }
    FileOrigins fileOrigins(const QString &id) override { return sees(id) ? be()->fileOrigins(id) : FileOrigins(); }   // [own2-612]
    bool holdsTorrent(const QString &id) const override { return sees(id) && be()->holdsTorrent(id); }
    bool hasNamesGate() const override { return be()->hasNamesGate(); }   // [ask-612]
    bool namesWait(const QString &id) const override { return sees(id) && be()->namesWait(id); }   // [ask-612]
    bool decideNames(const QString &id, const QMap<int, QString> &names) override { return sees(id) && be()->decideNames(id, names); }
    void removeLeftPartFiles(const QStringList &folders, const QStringList &ids) override { if (!hidden) be()->removeLeftPartFiles(folders, ids); }
    void pauseTorrent(const QString &id) override { if (sees(id)) be()->pauseTorrent(id); }
    void resumeTorrent(const QString &id) override { if (sees(id)) be()->resumeTorrent(id); }
    bool setSeedingPaused(const QString &id, bool p) override { return sees(id) && be()->setSeedingPaused(id, p); }   // [iss-5]
    void setWantedFiles(const QString &id, const QList<int> &i) override { if (sees(id)) be()->setWantedFiles(id, i); }
    void setTorrentPriority(const QString &id, int p) override { if (sees(id)) be()->setTorrentPriority(id, p); }
    void recheck(const QString &id) override { if (sees(id)) be()->recheck(id); }
    void dropFiles(const QString &id, const QList<int> &f) override { if (sees(id)) be()->dropFiles(id, f); }   // [after-files]
    void dropFilesDone(const QString &id, bool removed) override { if (sees(id)) be()->dropFilesDone(id, removed); }
    void cutMoveSettled(const QString &id) override { if (sees(id)) be()->cutMoveSettled(id); }   // [net-611]
    void reannounce(const QString &id) override { if (sees(id)) be()->reannounce(id); }
    void reservePieces(const QString &id, const QList<int> &p, bool on) override { if (sees(id)) be()->reservePieces(id, p, on); }
    void injectPiece(const QString &id, int piece, const QByteArray &data) override { if (sees(id)) be()->injectPiece(id, piece, data); }
    bool seedLocalFile(const QString &path, QString *error) override { return !hidden && be()->seedLocalFile(path, error); }
    QObject *torrentEvents() override { return be()->torrentEvents(); }
    bool moveStorage(const QString &id, const QString &dir) override { return sees(id) && be()->moveStorage(id, dir); }
    bool setDownloadOrder(const QString &id, bool seq, bool fl) override { return sees(id) && be()->setDownloadOrder(id, seq, fl); }
    bool setStreamPieces(const QString &id, const QList<QPair<int, int>> &p, bool restrict, int m) override { return sees(id) && be()->setStreamPieces(id, p, restrict, m); }
    void setStreamCacheDir(const QString &dir) override { be()->setStreamCacheDir(dir); }
    bool confirmPiecesOnDisk(const QString &id, const QList<int> &p) override { return be()->confirmPiecesOnDisk(id, p); }
    bool flushTorrent(const QString &id) override { return sees(id) && be()->flushTorrent(id); }
    // [trk-1] Edit Trackers: a torrent only over I2P has only trackers inside I2P (the session keeps no other, also not one
    // the user adds), and those of Settings, I2P come with it
    bool requestTrackers(const QString &id) override { return sees(id) && be()->requestTrackers(id); }
    bool editTrackers(const QString &id, const TrackerEdit &edit) override { return sees(id) && be()->editTrackers(id, edit); }
    // [iss-12] Rename...: also for a torrent that is not added yet (its names hold from the add on)
    bool renameTorrentFiles(const QString &id, const QMap<int, QString> &paths, QString *error) override
    {
        if (sees(id) || !be()->torrents().contains(id)) return be()->renameTorrentFiles(id, paths, error);
        if (error) *error = MX_TR("no such torrent");
        return false;
    }
    bool followRenamedFile(const QString &from, const QString &to) override { return !hidden && be()->followRenamedFile(from, to); }
    TorrentTrackers trackersIn(const QString &uri) const override
    {
        TorrentTrackers r = be()->trackersIn(uri);
        if (!hidden) return r;
        const auto inside = [](const Tracker &t) { return QUrl(t.url).host().endsWith(QLatin1String(".i2p"), Qt::CaseInsensitive); };
        r.list.erase(std::remove_if(r.list.begin(), r.list.end(), [&](const Tracker &t) { return !inside(t); }), r.list.end());
        if (!r.isPrivate)
            for (const QString &u : settings()->value(QString(keys::i2p::Trackers)).toStringList()) {
                const Tracker t{u.trimmed()};
                if (inside(t) && std::none_of(r.list.begin(), r.list.end(), [&](const Tracker &x) { return x.url == t.url; })) r.list << t;
            }
        return r;
    }

    EngineHost *m_real;
};

} // namespace mx::engine
