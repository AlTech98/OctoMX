// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-612] A new torrent meets files of the same names in its folder (the owner: "nothing is written to, truncated or
// renamed until the user has answered"). Before 6.12 libtorrent took such a file as the torrent's data and wrote into it.
//   1. armExisting(): every new download (DownloadRequest::ifExists). When it adds its torrent new, the torrent wants
//      nothing (askHolds()) and the session does not decide the names of its files: the engine's gate holds them
//      (TorrentBackend::setNamesGate, namesHeldFor()). Every file is at priority 0 then and nothing of the torrent is
//      written, also over a restart (Record::namesDecided stays false).
//   2. lookExisting(): its file list is known (and chosen, [ask-files]): its folder is looked at off the main thread (a
//      folder on a network drive never makes the window wait). Each file of the torrent there (a file, a folder or a
//      link of that name; the disk tells upper and lower case apart or not, as it does for every program) is in the way,
//      unless OctoMX made it for this torrent in this folder and it is still as it was then (EngineHost::ownClaims: an
//      earlier row removed with its files kept; a torrent still in the session is not held at all).
//   3. existLooked(): only wanted files count for the question. A file in the way that is not wanted gets a free name
//      in any case: libtorrent writes the pieces it shares with a wanted file into an unwanted file that is there (its
//      part file is used only for files that are not there). Then, by the answer (the request's, or the user's):
//        NewName  the download goes beside them: "Name (2).ext", a torrent of several files its top folder "Folder (2)";
//        UseMine  the files are checked against the torrent and the rest is downloaded into them; they are recorded as
//                 on the disk before the download (a delete keeps them, the remove dialog says so);
//        Ask      it waits (existWait() 2: no place in the queue, the status says why, the window asks;
//                 answerExisting() gives the answer). The answer looks at the folder once more right before the names
//                 are decided: a file that came meanwhile is asked about again ("use my file" was not said for it).
//   4. endExisting(): the names go to the session (decideNames, the free names of other rows on top), the files it wants
//      are given, it runs. Until the session is seen without the hold for a while (existStage 3) a restart decides again
//      with the same names.
// Only over I2P: files in the way stop it as Download::foreignDataStops does (the rule is not weaker here).
#include "core/engine/download.h"

#include "core/engine/torrent_store.h"
#include "core/log.h"
#include "mx/file_names.h"
#include "mx/log_text.h"
#include "mx/ui_text.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QThread>
#include <QtCore/QThreadPool>

namespace mx::engine {

namespace {

QString hexId(const QByteArray &btih) { return QString::fromLatin1(btih.toHex()); }

constexpr qint64 kGateQuietMs = 30000;   // existStage 3: the session is seen without the hold this long: decided
// the answer of a look while the session does not hold the names (they were decided before it looked): kRelease, the
// session may still ask (a restart: the engine came before the session's records); kReleaseLast, it has not for
// kGateQuietMs
constexpr int kRelease = -3;
constexpr int kReleaseLast = -4;

}   // namespace

// the torrent as the session has it: its store's snapshot, or (a row that waits does not run, and has no store) the
// backend's
TorrentSnapshot Download::existSnap() const
{
    if (m_torrent) {
        m_torrent->refresh();
        if (m_torrent->hasMetadata()) return m_torrent->snap();
    }
    TorrentBackend *be = m_host->backend();
    return be && !m_torrentId.isEmpty() ? be->snapshot(m_torrentId) : TorrentSnapshot();
}

bool Download::existPad(int i, const QString &rel) const
{
    return (m_torrent && m_torrent->isPadFile(i)) || TorrentStore::padPath(rel);
}

namespace {

bool there(const QString &path)
{
    const QFileInfo fi(path);
    return fi.exists() || fi.isSymLink();
}

QString slashed(const QString &p)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(p));
}

} // namespace

void Download::armExisting(int ifExists, const QList<int> &mine)
{
    m_ifExists = qBound(int(IfExists::NewName), ifExists, int(IfExists::UseMine));
    m_existMine = mine;
    m_existArmed = true;
}

bool Download::namesHeldFor(const QString &tid, const QString &fromUrl) const
{
    if (m_existStage <= 0 || tid.isEmpty()) return false;
    if (m_torrentId == tid || m_addingTorrent) return true;
    if (!m_torrentId.isEmpty()) return false;
    if (m_rec.hashes.btih.size() == 20) return hexId(m_rec.hashes.btih) == tid;
    // its .torrent is fetched by the session: the torrent added from that address only (urlTorrentAdded gives the id
    // after the add), never any other torrent added meanwhile
    return !m_pendingTorrentUrl.isEmpty() && !fromUrl.isEmpty() && m_pendingTorrentUrl.trimmed() == fromUrl.trimmed();
}

// The look at the folder (see above). answer: the user's (IfExists), -2: the request's policy
void Download::lookExisting(int answer)
{
    TorrentBackend *be = m_host->backend();
    if (m_existStage <= 0 || m_existStage == 3 || !be || m_torrentId.isEmpty()) return;
    if (m_existLooking || m_askFiles > 0) return;   // [ask-files] the files it wants are chosen first
    const TorrentSnapshot sn = existSnap();
    if (!sn.hasMetadata || sn.savePath.isEmpty() || sn.files.isEmpty()) return;
    if (!be->namesWait(m_torrentId)) {
        // its metadata is here and the session does not hold its names: decided before (a stop right after the decision),
        // or the session has not asked yet (a restart). Its files are given only after a look at them where they are now
        // (existLooked: nothing in the way); an answer of the user waits for the session (the tick looks again)
        if (answer >= -2 && (m_existStage != 1 || answer != -2)) return;
        if (answer == -2) answer = kRelease;
    }
    QSet<int> wanted(m_rec.wantedFiles.cbegin(), m_rec.wantedFiles.cend());
    struct Item {
        int index;
        QString rel;
        qint64 size;
        bool want;
    };
    QList<Item> items;
    for (int i = 0; i < sn.files.size(); ++i) {
        const QString rel = slashed(sn.files.at(i).path);
        if (existPad(i, rel)) continue;
        items << Item{i, rel, sn.files.at(i).size, wanted.isEmpty() || wanted.contains(i)};
    }
    if (items.isEmpty()) return;
    const QString save = slashed(sn.savePath);
    // what OctoMX made for this torrent here before (an earlier row removed with its files kept): its own, no question.
    // A stamp still being taken: the tick looks again
    bool pending = false;
    const QHash<QString, EngineHost::OwnClaim> claims = m_host->ownClaims(m_torrentId, save, &pending);
    if (pending) {
        qCInfo(lcEngine) << m_rec.id << "waits for the stamps of the files its torrent made here before";
        return;
    }
    const QSet<int> mine(m_existMine.cbegin(), m_existMine.cend());
    m_existLooking = true;
    const quint32 seq = ++m_existSeq;
    qCInfo(lcEngine) << m_rec.id << "looks whether files of its torrent are in its folder already (" << items.size() << "files)";
    QPointer<Download> self(this);
    // the test seam of tst_engine_rename_review: MX_TEST_EXIST_LOOK_MS=<ms> makes each look that long (the torrent is
    // held meanwhile)
    const int seamMs = Q_LIKELY(!qEnvironmentVariableIsSet("MX_TEST_EXIST_LOOK_MS")) ? 0 : qEnvironmentVariableIntValue("MX_TEST_EXIST_LOOK_MS");
    m_host->pool()->start([self, seq, answer, save, items, claims, mine, seamMs]() {
        if (seamMs > 0) QThread::msleep(ulong(seamMs));
        // off the main thread: each file of the torrent, the top folder, and the free names it would get
        QVariantMap found;
        QVariantList in;
        QString top;
        bool oneTop = true;
        for (const Item &it : items) {
            const QString first = it.rel.contains(QLatin1Char('/')) ? it.rel.section(QLatin1Char('/'), 0, 0) : QString();
            if (first.isEmpty() || (!top.isEmpty() && first.compare(top) != 0)) oneTop = false;
            if (top.isEmpty()) top = first;
            const QString abs = save + QLatin1Char('/') + it.rel;
            if (!there(abs)) continue;
            const QFileInfo fi(abs);
            QVariantMap f;
            f.insert(QStringLiteral("i"), it.index);
            f.insert(QStringLiteral("rel"), it.rel);
            f.insert(QStringLiteral("want"), it.want);
            f.insert(QStringLiteral("same"), fi.isFile() && fi.size() == it.size);
            if (const auto c = claims.constFind(it.rel); c != claims.cend() && fi.isFile() && !fi.isSymLink() && fi.size() == c->size
                && fi.lastModified().toMSecsSinceEpoch() == c->mtimeMs)
                f.insert(QStringLiteral("own"), true);   // exactly as OctoMX left it
            if (mine.contains(it.index) && fi.isFile() && !fi.isSymLink()) f.insert(QStringLiteral("mine"), true);
            // a free name beside it ("name (2).ext") for an unwanted one, and for a torrent of one file
            const QString dirRel = it.rel.contains(QLatin1Char('/')) ? it.rel.section(QLatin1Char('/'), 0, -2) : QString();
            const QString dir = dirRel.isEmpty() ? save : save + QLatin1Char('/') + dirRel;
            const QString leaf = it.rel.section(QLatin1Char('/'), -1);
            const QString free = names::freeName(dir, leaf);
            if (free != leaf) f.insert(QStringLiteral("free"), dirRel.isEmpty() ? free : dirRel + QLatin1Char('/') + free);
            in << f;
        }
        found.insert(QStringLiteral("in"), in);
        if (oneTop && !top.isEmpty()) {
            found.insert(QStringLiteral("top"), top);
            found.insert(QStringLiteral("topThere"), there(save + QLatin1Char('/') + top));
            const QString freeTop = names::freeName(save, top);
            if (freeTop != top) found.insert(QStringLiteral("freeTop"), freeTop);
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, seq, answer, found] {
            if (self) self->existLooked(seq, answer, found);
        });
    });
}

void Download::existLooked(quint32 seq, int answer, const QVariantMap &found)
{
    if (seq != m_existSeq) return;
    m_existLooking = false;
    TorrentBackend *be = m_host->backend();
    if (m_existStage <= 0 || m_existStage == 3 || !be || m_torrentId.isEmpty()) return;
    const bool released = !be->namesWait(m_torrentId);   // its names were decided before (or the session has not asked yet)
    if (released && answer >= -2) return;   // a look for a decision: the session holds the names no longer; the tick looks again
    if (!released && answer <= kRelease) answer = -2;   // the session asked meanwhile: the look decides as any other
    QStringList wantedIn;
    int same = 0;
    QMap<int, QString> unwantedFree, singleFree;
    QSet<int> wantedIdx;
    for (const QVariant &v : found.value(QStringLiteral("in")).toList()) {
        const QVariantMap f = v.toMap();
        const int i = f.value(QStringLiteral("i")).toInt();
        const QString freeRel = f.value(QStringLiteral("free")).toString();
        if (f.value(QStringLiteral("own")).toBool()) continue;   // made by OctoMX for this torrent: taken up (kept on a delete, as before)
        if (f.value(QStringLiteral("mine")).toBool() && f.value(QStringLiteral("want")).toBool()) continue;   // the request's (mineFiles): taken up
        if (f.value(QStringLiteral("want")).toBool()) {
            wantedIn << f.value(QStringLiteral("rel")).toString();
            wantedIdx.insert(i);
            if (f.value(QStringLiteral("same")).toBool()) ++same;
            if (!freeRel.isEmpty()) singleFree.insert(i, freeRel);
        } else if (!freeRel.isEmpty()) {
            unwantedFree.insert(i, freeRel);   // never written into: libtorrent would put shared pieces there
        }
    }
    const bool anyIn = !wantedIn.isEmpty() || !unwantedFree.isEmpty();
    if (hidden() && anyIn) {   // [i2p-1] as strict as Download::foreignDataStops: it stops, nothing is taken up
        qCWarning(lcEngine) << m_rec.id << "only over I2P, and files of its torrent are in its folder: stopped";
        m_existStage = 1;
        setError(MX_TT("its files were in its folder already, and they did not come over I2P: started, it may take them up, and the "
                       "others in the torrent would see them at once. Move them away, or remove it and add it again into another folder"),
                 true);
        return;
    }
    if (released) {
        // the names are what they are: nothing (of the user's) at them, or the request takes the files up: its files are
        // given. Else it waits for the session to ask (a restart); once it has not for a while, it stops: nothing of it
        // is written, the row says why
        const bool inWay = !wantedIn.isEmpty() || !unwantedFree.isEmpty();
        if (!inWay || (wantedIn.size() > 0 && unwantedFree.isEmpty() && m_ifExists == int(IfExists::UseMine))) {
            existRelease();
            return;
        }
        if (answer != kReleaseLast) {
            qCInfo(lcEngine) << m_rec.id << "files of its torrent are in its folder, and the session does not hold its names: it waits";
            return;
        }
        qCWarning(lcEngine) << m_rec.id << "files of its torrent are in its folder, and its names were decided before it looked: stopped";
        setError(MX_TT("files of the same names are in its folder, and the names of its files were decided before it could look at "
                       "them: nothing of it is written. Move those files away and resume it, or remove it"),
                 true);
        return;
    }
    const int policy = answer != -2 ? answer : m_ifExists;
    if (wantedIn.isEmpty()) {
        if (m_existStage == 2) qCInfo(lcEngine) << m_rec.id << "the files that were in the way are gone: it goes on";
        endExisting(unwantedFree, false, found);
        return;
    }
    const QSet<QString> asked(m_existRel.cbegin(), m_existRel.cend());
    bool onlyAsked = true;
    for (const QString &r : std::as_const(wantedIn)) onlyAsked = onlyAsked && asked.contains(r);
    if (policy == int(IfExists::NewName)) {
        QMap<int, QString> names;
        const QString top = found.value(QStringLiteral("top")).toString();
        const QString freeTop = found.value(QStringLiteral("freeTop")).toString();
        if (!top.isEmpty() && !freeTop.isEmpty()) {
            // a torrent of several files: its top folder gets the free name, every file goes there
            const TorrentSnapshot sn = existSnap();
            for (int i = 0; i < sn.files.size(); ++i) {
                const QString rel = slashed(sn.files.at(i).path);
                if (existPad(i, rel)) continue;
                names.insert(i, freeTop + rel.mid(top.size()));
            }
        } else {
            names = unwantedFree;
            for (auto it = singleFree.cbegin(); it != singleFree.cend(); ++it) names.insert(it.key(), it.value());
        }
        qCInfo(lcEngine) << m_rec.id << wantedIn.size() << "file(s) of its torrent are in its folder already: it is saved under new names";
        const QString shown = !freeTop.isEmpty() && !top.isEmpty() ? freeTop : QFileInfo(names.value(*wantedIdx.cbegin())).fileName();
        m_host->notice(this, MX_TR("\"%1\" was in the folder already: the download is saved as \"%2\" beside it, and the file there stays "
                                   "as it is.")
                                 .arg(outsideText(wantedIn.size() == 1 ? QFileInfo(wantedIn.first()).fileName() : top),
                                      outsideText(shown)));
        endExisting(names, false, found);
        return;
    }
    if (policy == int(IfExists::UseMine) && (answer == -2 || onlyAsked)) {
        qCInfo(lcEngine) << m_rec.id << wantedIn.size() << "file(s) in its folder are used: checked against the torrent, the rest goes into them";
        endExisting(unwantedFree, true, found);
        return;
    }
    // Ask (or "use my file" was said for other files than the ones there now): it waits for the user
    const bool again = m_existStage == 2;
    m_existStage = 2;
    m_existRel = wantedIn;
    m_existSame = same;
    m_existSave = slashed(existSnap().savePath);
    qCInfo(lcEngine) << m_rec.id << wantedIn.size() << "file(s) of its torrent are in its folder already: it waits for the user's answer"
                     << (!again ? "" : m_existTold ? "(asked again: the files there changed)" : "(asked again after the start)");
    if (TorrentBackend *b = m_host->backend()) b->pauseTorrent(m_torrentId);
    persist(true);
    updateStatus();
    markDirty(true);
    m_existTold = true;
    if (again && answer == -2) {   // waited before (also before a restart, as [ask-files]: the row says it, the window is not opened again)
        m_host->finished(this);   // → rebalance: no place in the queue
        return;
    }
    m_host->existingFiles(this);   // the engine takes it out of the queue (wantsToRun) and tells the window
}

void Download::endExisting(const QMap<int, QString> &names, bool useMine, const QVariantMap &found)
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty()) return;
    m_existStage = 3;
    m_existGiven = names;
    m_existQuietSinceMs = 0;
    m_existRel.clear();
    m_existSame = 0;
    // what was on the disk before it, with the names it has from now on: a file it keeps is kept on a delete (it was the
    // user's), a free name is its own. Taken from the look (no second look at the disk)
    {
        const TorrentSnapshot sn = existSnap();
        QSet<int> in;
        for (const QVariant &v : found.value(QStringLiteral("in")).toList()) in.insert(v.toMap().value(QStringLiteral("i")).toInt());
        m_preexisting.clear();
        for (int i = 0; i < sn.files.size(); ++i)
            if (in.contains(i) && !names.contains(i)) m_preexisting << sn.files.at(i).path;
        const QString top = found.value(QStringLiteral("top")).toString();
        bool topMoved = false;
        for (auto it = names.cbegin(); it != names.cend() && !top.isEmpty(); ++it)
            topMoved = topMoved || !it.value().startsWith(top + QLatin1Char('/'));
        m_topExisted = !top.isEmpty() && !topMoved && found.value(QStringLiteral("topThere")).toBool();
        m_ownKnown = true;
        m_dirtyBlob = true;
    }
    persist(true);   // stage 3 and the names first: a stop right after the session took them gives them again (existTick)
    // [mine-614d] the files at its names leave the networks' lists before the session has the names (it opens them to
    // write a moment after, and cuts one of another size: before, they were held only at the engine's next look)
    m_host->sharingChanged();
    if (!be->decideNames(m_torrentId, names))
        qCInfo(lcEngine) << m_rec.id << "the names of its torrent were decided already";
    if (m_torrent) m_torrent->refresh();   // its files under the names they have now (a delete right after looks at those)
    qCInfo(lcEngine) << m_rec.id << "the names of its torrent are decided:" << names.size() << "new name(s)" << (useMine ? "(the user's files are used)" : "");
    giveExistWanted();
    persist(true);
    updateStatus();
    markDirty(true);
    m_host->finished(this);   // → rebalance: it takes its place in the queue
    if (m_active) {
        be->resumeTorrent(m_torrentId);
        findSources(true);
        lookupHashLinks();
        openMoreSources();
        emit needsSchedule();
    }
}

bool Download::answerExisting(int answer)
{
    if (m_existStage != 2) return false;
    if (answer != int(IfExists::NewName) && answer != int(IfExists::UseMine)) return false;
    qCInfo(lcEngine) << m_rec.id << "the user's answer about the files in its folder:" << (answer == int(IfExists::NewName) ? "a new name" : "use them");
    lookExisting(answer);   // once more right before the names are decided
    return true;
}

// existStage 3: the hold is gone from the session for a while: the names were decided (a restart before that decides
// again with the same names)
void Download::existTick(qint64 now)
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty() || m_existStage <= 0) return;
    const bool waits = be->namesWait(m_torrentId);
    if (m_existStage == 3) {
        if (waits) {   // asked again (a restart before the session had them): the same names, then its files
            m_existQuietSinceMs = 0;
            qCInfo(lcEngine) << m_rec.id << "the session asks for the names again: the ones decided before";
            be->decideNames(m_torrentId, m_existGiven);
            if (m_torrent) m_torrent->refresh();
            giveExistWanted();
            return;
        }
        // a restart after the session had the names: the files it wanted were held in memory only (the resume data of a
        // held torrent has every file at priority 0): given again
        if (!m_existWantGiven && existSnap().hasMetadata) {
            qCInfo(lcEngine) << m_rec.id << "its names were decided before the stop: its files are given again";
            giveExistWanted();
        }
        if (!m_existQuietSinceMs) m_existQuietSinceMs = now;
        if (now - m_existQuietSinceMs >= kGateQuietMs) {
            m_existStage = 0;
            m_existGiven.clear();
            persist(true);
        }
        return;
    }
    if (waits) {
        m_existQuietSinceMs = 0;
        if (m_existStage == 1 || (m_existStage == 2 && !m_existTold)) lookExisting();   // [ask-612] a restart asks again
        return;
    }
    // held (1 or 2), but the session does not hold its names: decided before (a stop right after the decision, before
    // this record had it) once the torrent has its metadata and has been there a while
    if (!existSnap().hasMetadata) return;
    if (!m_existQuietSinceMs) m_existQuietSinceMs = now;
    if (now - m_existQuietSinceMs < kGateQuietMs || m_errorState) return;
    m_existQuietSinceMs = now;   // looked at again in kGateQuietMs (after a stop: at Resume)
    lookExisting(kReleaseLast);
}

// the files it wants, to the session (also after a restart that lost them: Worker::setWantedFiles holds them only in
// memory while the names are held)
void Download::giveExistWanted()
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty()) return;
    noteEverWanted(m_rec.wantedFiles);   // [after2]
    be->setWantedFiles(m_torrentId, askHolds() ? QList<int>{-1} : wantedNow());
    m_existWantGiven = true;
    if (m_torrent) m_torrent->refresh();   // the files it wants now (a delete right after proves what libtorrent makes by them)
}

void Download::existRelease()
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty()) return;
    qCInfo(lcEngine) << m_rec.id << "its torrent's names were decided before, and nothing of the user's is at them: it no longer waits";
    m_existStage = 0;
    m_existRel.clear();
    noteEverWanted(m_rec.wantedFiles);
    if (!askHolds()) be->setWantedFiles(m_torrentId, wantedNow());
    m_existWantGiven = true;   // given in this session (a delete right after: libtorrent may make them, see diskPlan)
    if (m_torrent) m_torrent->refresh();
    persist(true);
    updateStatus();
    m_host->finished(this);
}

QVariantMap Download::existState() const
{
    QVariantMap m;
    if (m_ifExists) m.insert(QStringLiteral("p"), m_ifExists);
    if (m_existArmed) m.insert(QStringLiteral("armed"), true);
    if (m_existStage) m.insert(QStringLiteral("s"), m_existStage);
    if (!m_existRel.isEmpty()) m.insert(QStringLiteral("rel"), m_existRel);
    if (m_existSame) m.insert(QStringLiteral("same"), m_existSame);
    if (!m_existSave.isEmpty()) m.insert(QStringLiteral("save"), m_existSave);
    if (!m_existMine.isEmpty()) {
        QVariantList l;
        for (int i : m_existMine) l << i;
        m.insert(QStringLiteral("mine"), l);
    }
    if (!m_existGiven.isEmpty()) {
        QVariantMap g;
        for (auto it = m_existGiven.cbegin(); it != m_existGiven.cend(); ++it) g.insert(QString::number(it.key()), it.value());
        m.insert(QStringLiteral("given"), g);
    }
    return m;
}

void Download::restoreExist(const QVariantMap &m)
{
    m_ifExists = qBound(int(IfExists::NewName), m.value(QStringLiteral("p")).toInt(), int(IfExists::UseMine));
    m_existArmed = m.value(QStringLiteral("armed")).toBool();
    m_existStage = qBound(0, m.value(QStringLiteral("s")).toInt(), 3);
    m_existRel = m.value(QStringLiteral("rel")).toStringList();
    m_existSame = m.value(QStringLiteral("same")).toInt();
    m_existSave = m.value(QStringLiteral("save")).toString();
    m_existMine.clear();
    for (const QVariant &v : m.value(QStringLiteral("mine")).toList()) m_existMine << v.toInt();
    m_existGiven.clear();
    const QVariantMap g = m.value(QStringLiteral("given")).toMap();
    for (auto it = g.cbegin(); it != g.cend(); ++it) m_existGiven.insert(it.key().toInt(), it.value().toString());
    if (m_existStage == 2 && m_existRel.isEmpty()) m_existStage = 1;   // looked at again
}

} // namespace mx::engine
