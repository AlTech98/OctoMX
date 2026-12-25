// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/seed_limit.h"
#include "mx/value_formats.h"
#include "core/engine/download.h"
#include "core/engine/i2p_view.h"
#include "core/engine/own_endpoints.h"   // [share-gnut]

#include "core/dao.h"
#include "core/database.h"   // [up-615] Database::kSliceMs
#include "core/library.h"
#include "core/log.h"
#include "core/search_merge.h"
#include "mx/settings_keys.h"
#include "mx/file_identity.h"
#include "mx/trash.h"
#include "mx/log_text.h"
#include "mx/file_names.h"   // [iss-12]
#include "mx/ui_text.h"
#include "mxhash/aich.h"   // [aich-616]
#include "mxhash/ed2k.h"
#include "mxhash/encoding.h"
#include "mxhash/links.h"
#include "mxhash/tiger_tree.h"

#include <QtCore/QCborValue>
#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QMap>
#include <QtCore/QPointer>
#include <QtCore/QTimeZone>
#include <QtCore/QRandomGenerator>
#include <QtCore/QRegularExpression>
#include <QtCore/QThreadPool>
#include <QtConcurrent/QtConcurrentRun>   // [net-611]
#include <QtCore/QFutureWatcher>
#include "mx/background.h"
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QtEndian>   // [aich-616]

#include <algorithm>
#include <limits>
#include <utility>

namespace mx::engine {

namespace {
constexpr qint64 kHugeLen = qint64(1) << 50;
bool torrentFileComplete(const TorrentSnapshot &sn, const TorrentFile &f);   // [hot-603b] below

// [iss-10] a text of the program (a notice, a store or torrent error) about this download, for its log line: its
// name, its folders and paths marked, the rest kept readable
QString valuesMarked(const DownloadRecord &r, const QString &partPath, const QString &text)
{
    QStringList v{r.name, r.uri};
    for (const QString &p : {r.savePath, r.saveDir, partPath}) v << p << QDir::toNativeSeparators(p);
    return userPathsIn(userValuesIn(text, v));
}

QString hexId(const QByteArray &btih) { return QString::fromLatin1(btih.toHex()); }

// Drop hash fields of the wrong length (plugins are untrusted input).
FileHashes sanitized(const FileHashes &h)
{
    FileHashes o = h;
    auto chk = [](QByteArray &b, int n) { if (!b.isEmpty() && b.size() != n) b.clear(); };
    chk(o.btih, 20); chk(o.btFileRoot, 32); chk(o.ed2k, 16); chk(o.aich, 20); chk(o.sha1, 20);
    chk(o.tth, 24); chk(o.sha256, 32); chk(o.md5, 16); chk(o.blake3, 32);
    if (o.btFileIndex < -1 || o.btFileIndex > 1000000) o.btFileIndex = -1;
    return o;
}

int kindCount(const FileHashes &h)
{
    return int(!h.btih.isEmpty()) + int(!h.ed2k.isEmpty()) + int(!h.aich.isEmpty()) + int(!h.sha1.isEmpty())
           + int(!h.tth.isEmpty()) + int(!h.sha256.isEmpty()) + int(!h.md5.isEmpty())
           + int(!h.blake3.isEmpty());
}

// kinds present in `more` but not in `base`
FileHashes newKinds(const FileHashes &base, const FileHashes &more)
{
    FileHashes n;
    if (base.btih.isEmpty()) { n.btih = more.btih; n.btFileIndex = more.btFileIndex; }
    if (base.ed2k.isEmpty()) n.ed2k = more.ed2k;
    if (base.aich.isEmpty()) n.aich = more.aich;
    if (base.sha1.isEmpty()) n.sha1 = more.sha1;
    if (base.tth.isEmpty()) n.tth = more.tth;
    if (base.sha256.isEmpty()) n.sha256 = more.sha256;
    if (base.md5.isEmpty()) n.md5 = more.md5;
    if (base.blake3.isEmpty()) n.blake3 = more.blake3;
    return n;
}

QString safeFileName(QString n)
{
    static const QRegularExpression bad(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]"));
    n.replace(bad, QStringLiteral("_"));
    n = n.trimmed();
    while (n.startsWith(QLatin1Char('.'))) n.remove(0, 1);
    if (n.isEmpty()) n = QStringLiteral("download");
    return n.left(200);
}

QString stateTextOf(RangeSource *rs)
{
    QString t = rs ? rs->stateText() : QString();
    return t.left(80);
}

// [lang-1] review 3: the same with its values typed
TypedText stateTypedOf(RangeSource *rs)
{
    return rs ? rs->stateTyped() : TypedText();
}

// [engine-4] eD2k server / Kad keyword results name a file but no peer: the network knows sources
// and is asked for them (findSources); such an entry is nothing anyone can connect to.
bool isPlaceholder(const SearchSource &s)
{
    if (s.net == Net::Ed3k) return s.user.id.isEmpty();   // [ed3k-1]
    if (s.net != Net::ED2K && s.net != Net::Kad) return false;
    if (!s.user.address.isEmpty() || !s.user.id.isEmpty()) return false;
    return s.uri.isEmpty() || s.uri.startsWith(QLatin1String("ed2k://"), Qt::CaseInsensitive);
}

// [merge-1] "12.3 MB" for status lines
QString humanBytes(qint64 n)
{
    if (n < 1024) return countNoun(n, MX_TR("byte"));   // [plural-1] "1 byte", "512 bytes"
    if (n < 1024 * 1024) return MX_TR("%1 KB").arg(n / 1024);
    if (n < (qint64(1) << 30)) return MX_TR("%1 MB").arg(double(n) / (1 << 20), 0, 'f', 1);
    return MX_TR("%1 GB").arg(double(n) / (qint64(1) << 30), 0, 'f', 2);
}

// one peer reached through two networks of the same protocol family is one source
QString addressKey(const SearchSource &s)
{
    if (s.user.address.isEmpty()) return QString();
    const int fam = (s.net == Net::Kad) ? int(Net::ED2K) : int(s.net);
    return QString::number(fam) + QLatin1Char('|') + s.user.address;
}

} // namespace

static TypedText damagedNote(qint64 n, int unit, bool onResume);   // [plural-1] below endVerify

QString valueFormatBytes(qint64 n) { return humanBytes(n); }   // mx/value_formats.h

// ============================================================================ construction

Download::Download(EngineHost *host, const DownloadRecord &rec, QObject *parent)
    : QObject(parent), m_view(std::make_unique<HostView>(host)), m_host(m_view.get()), m_rec(rec)
{
    m_rec.hashes = sanitized(m_rec.hashes);
    const TransferState st = TransferState(m_rec.state);
    m_userPaused = st == TransferState::Paused;
    m_errorState = st == TransferState::Error;
    if (!m_rec.hashes.btih.isEmpty()) m_torrentId = hexId(m_rec.hashes.btih);
    connect(this, &Download::needsSchedule, this, [this] {
        if (m_schedPending) return;
        m_schedPending = true;
        QTimer::singleShot(0, this, [this] {
            m_schedPending = false;
            schedule();
        });
    });
}

Download::~Download()
{
    *m_cutProofStop = true;   // [net-611] a read of cut copies ends
    for (auto &s : m_slots) {
        if (s->rs) {
            QObject::disconnect(s->rs, nullptr, this, nullptr);
            s->rs->close();
            s->rs->deleteLater();
        }
    }
}

bool Download::isFinished() const
{
    const TransferState s = TransferState(m_rec.state);
    return s == TransferState::Completed || s == TransferState::Seeding || s == TransferState::Cancelled;
}

// [ver-1] not while it is checked (Verify File) or while a restart waits for its old files to go
bool Download::wantsToRun() const
{
    return !isFinished() && !m_userPaused && !m_errorState && !m_verify.running && !m_restartPending
           && !m_checkFirst   // [safe-1] checked first after an unclean stop
           && m_askFiles != 2    // [ask-files] it waits for the user's choice of its files: no place in the queue
           && m_existStage != 2;   // [ask-612] it waits for the answer about the files in its folder
}

QString Download::partPath() const
{
    if (!m_partPath.isEmpty()) return m_partPath;
    return QDir(m_host->incompleteDir()).filePath(m_rec.id + QStringLiteral(".part"));
}

// ============================================================================ persistence

void Download::restoreState(const QByteArray &blob)
{
    m_partFresh = false;   // [slsk-1] who knows what its name held: an older record can be back
    if (blob.isEmpty()) return;
    const QVariantMap m = QCborValue::fromCbor(blob).toVariant().toMap();
    if (m.value(QStringLiteral("v")).toInt() != 1) return;
    const qint64 clamp = m_rec.size > 0 ? m_rec.size : -1;
    m_restoreHeld = RangeSet::fromVariant(m.value(QStringLiteral("held")).toList(), clamp);
    m_restoreVerified = RangeSet::fromVariant(m.value(QStringLiteral("verified")).toList(), clamp);
    const QString tid = m.value(QStringLiteral("torrentId")).toString();
    if (tid.size() == 40) m_torrentId = tid;
    m_pendingTorrentUrl = m.value(QStringLiteral("pendingUrl")).toString();
    m_partPath = m.value(QStringLiteral("partPath")).toString();
    m_fallbackTorrent = m.value(QStringLiteral("fallbackTorrent")).toString();
    m_askFiles = qBound(0, m.value(QStringLiteral("askFiles")).toInt(), 3);   // [ask-files]
    restoreExist(m.value(QStringLiteral("exist")).toMap());   // [ask-612]
    m_deadEnd = m.value(QStringLiteral("deadEnd")).toBool();
    // [set-1] stored before 5.5: a dead end was a mismatch unless its text says the sources failed
    m_deadEndBanned = m_deadEnd && m.value(QStringLiteral("deadEndBanned"), !m_rec.errorText.startsWith(QLatin1String("File/User Unavailable"))).toBool();
    for (const QVariant &v : m.value(QStringLiteral("ed2kParts")).toList())
        if (v.toByteArray().size() == 16) m_ed2kParts << v.toByteArray();
    m_ed2kProvisional = !m_ed2kParts.isEmpty() && m.value(QStringLiteral("ed2kProvisional")).toBool();
    m_provisionalRoot = m_ed2kProvisional ? m.value(QStringLiteral("ed2kProvRoot")).toByteArray() : QByteArray();
    m_ed2kSetProvider = m.value(QStringLiteral("ed2kSetProvider")).toString();
    m_tthUnit = m.value(QStringLiteral("tthUnit")).toLongLong();
    for (const QVariant &v : m.value(QStringLiteral("tthLeaves")).toList())
        if (v.toByteArray().size() == 24) m_tthLeaves << v.toByteArray();
    if (m_tthLeaves.isEmpty()) m_tthUnit = 0;
    m_hinted = sanitized(FileHashes::fromVariant(m.value(QStringLiteral("hinted")).toMap()));
    for (const QVariant &v : m.value(QStringLiteral("rejected")).toList())
        m_rejected << FileHashes::fromVariant(v.toMap());
    const QVariantMap strikes = m.value(QStringLiteral("strikes")).toMap();
    for (auto it = strikes.constBegin(); it != strikes.constEnd(); ++it) m_strikes.insert(it.key(), it.value().toInt());
    for (const QVariant &v : m.value(QStringLiteral("banned")).toList()) m_banned.insert(v.toString());
    for (const QVariant &v : m.value(QStringLiteral("badSets")).toList()) m_badSetFrom.insert(v.toString());   // [up-1]
    // [aich-616] parts that waited for AICH recovery data, and the sources whose data the root did not prove
    for (const QVariant &v : m.value(QStringLiteral("aichWait")).toList()) {
        const qint64 s = v.toLongLong();
        if (s >= 0 && s % PartStore::Ed2kPart == 0 && (m_rec.size <= 0 || s < m_rec.size) && m_aichResume.size() < 4096) m_aichResume << s;
    }
    for (const QVariant &v : m.value(QStringLiteral("aichBad")).toList()) m_aichBadFrom.insert(v.toString());
    m_aichOff = m.value(QStringLiteral("aichOff")).toBool();   // [aich-616] r2 both hold for the root stored with them
    // units holding bytes kept on the root's word, with those bytes: [aich-616] r3 taken only once the store shows it holds
    // them (resumeAichRecoveries), a state saved before the kept bytes were synced does not
    for (const QVariant &v : m.value(QStringLiteral("aichKept")).toList()) {
        const QVariantMap k = v.toMap();
        const qint64 s = k.value(QStringLiteral("u"), -1).toLongLong();
        const RangeSet kept = RangeSet::fromVariant(k.value(QStringLiteral("r")).toList());
        if (s >= 0 && s % PartStore::Ed2kPart == 0 && !kept.isEmpty() && kept.first() >= s && kept.last() <= s + PartStore::Ed2kPart
            && m_aichKeptRestore.size() < 4096)
            m_aichKeptRestore << qMakePair(s, kept);
    }
    m_aichStateRoot = QByteArray::fromHex(m.value(QStringLiteral("aichRoot")).toString().toLatin1());
    m_cutWaiting = m.value(QStringLiteral("cutWaiting")).toBool();   // [net-611]
    m_cutWaitUserPaused = m.value(QStringLiteral("cutWaitUserPaused")).toBool();
    m_cutWaitPausedFor = m_cutWaiting ? ShownText::untyped(m.value(QStringLiteral("cutWaitPausedFor")).toString()) : ShownText();   // [net-612]
    if (m.contains(QStringLiteral("removeMode"))) {   // [api-2]
        const int rm = m.value(QStringLiteral("removeMode")).toInt();
        if (rm >= int(FileRemoval::Keep) && rm <= int(FileRemoval::Delete)) m_removeMode = rm;
        m_removeKeepIfFinished = m.value(QStringLiteral("removeKeepIfFinished")).toBool();
    }
    for (const QVariant &v : m.value(QStringLiteral("removed")).toList()) {
        m_userRemoved.insert(v.toString());
        m_banned.insert(v.toString());
    }
    const QVariantMap prio = m.value(QStringLiteral("srcPrio")).toMap();
    for (auto it = prio.constBegin(); it != prio.constEnd(); ++it) m_srcPriority.insert(it.key(), qBound(-1, it.value().toInt(), 1));
    m_singleSource = m.value(QStringLiteral("singleSource")).toBool();
    m_copyKey = m.value(QStringLiteral("copyKey")).toString();   // [slsk-1]
    m_copyPath = m.value(QStringLiteral("copyPath")).toString();
    m_copyLatin1 = m.value(QStringLiteral("copyLatin1")).toBool();
    m_copyMixed = m.value(QStringLiteral("copyMixed")).toBool();
    m_partNoSum = m.value(QStringLiteral("partNoSum")).toBool();
    m_wholeFileFailures = m.value(QStringLiteral("wholeFails")).toInt();
    // [ed3k-1] the link's size and hashes while another size is tried, and what is settled about the size
    m_linkSize = m.value(QStringLiteral("linkSize")).toLongLong();
    if (m.contains(QStringLiteral("linkHashes"))) m_linkHashes = FileHashes::fromVariant(m.value(QStringLiteral("linkHashes")).toMap());
    m_sizeTried = m.value(QStringLiteral("sizeTried")).toBool();
    m_linkConfirmed = m.value(QStringLiteral("linkConfirmed")).toBool();
    m_sizeProven = m.value(QStringLiteral("sizeProven")).toBool();
    m_trialAt = m.value(QStringLiteral("trialAt")).toLongLong();
    m_trialQueuedMs = qMax<qint64>(0, m.value(QStringLiteral("trialQueued")).toLongLong());   // [ed3k-avail]
    if (m_sizeTried && m_rec.size != linkSize() && !isFinished()) {
        // [ed3k-12] what is left of the trial: a program that crashes or is restarted again and again does not
        // extend it (review Low 2). A clock set back gives at most one whole trial again
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (m_trialAt <= 0 || m_trialAt > now) m_trialAt = now;
        QTimer::singleShot(trialLeft(), this, &Download::sizeTrialOver);
    }
    m_trackers = m.value(QStringLiteral("trackers")).toStringList();
    const QVariantMap te = m.value(QStringLiteral("trackerEdit")).toMap();   // [trk-1]
    m_trackerEdit = TrackerEdit::fromVariant(te);
    restoreRenameState(m);   // [iss-12]
    m_trackerTorrent = te.value(QStringLiteral("torrent")).toString();
    m_trackerPending = te.value(QStringLiteral("pending")).toBool();
    const QVariantMap vbn = m.value(QStringLiteral("verifiedByNet")).toMap();
    for (auto it = vbn.constBegin(); it != vbn.constEnd(); ++it) m_verifiedByNet.insert(it.key().toInt(), it.value().toLongLong());
    if (m.value(QStringLiteral("errorPaused")).toBool()) m_userPaused = true;
    m_sharePaused = m.value(QStringLiteral("sharePaused")).toBool() && isFinished();   // [iss-5]
    m_widenKept.clear();   // [bundle-1]
    for (const QVariant &v : m.value(QStringLiteral("widenKept")).toList()) m_widenKept << v.toInt();
    // [engine-4] per-download AFS / AEQ
    m_afs = m.contains(QStringLiteral("afs")) ? qBound(-1, m.value(QStringLiteral("afs")).toInt(), 1440) : -1;
    m_aeq = m.contains(QStringLiteral("aeq")) ? qBound(-1, m.value(QStringLiteral("aeq")).toInt(), 100000) : -1;
    // [dl-1] download order
    m_seq = m.value(QStringLiteral("seq")).toBool();
    m_firstLast = m.value(QStringLiteral("fl")).toBool();
    // [ui-j] ownership of the files on disk
    if (m.contains(QStringLiteral("own"))) {
        const QVariantMap own = m.value(QStringLiteral("own")).toMap();
        m_ownKnown = true;
        m_preexisting = own.value(QStringLiteral("pre")).toStringList();
        m_topExisted = own.value(QStringLiteral("topExisted")).toBool();
        m_made = own.value(QStringLiteral("made")).toStringList();   // [own2-612]
    }
    for (const QVariant &v : m.value(QStringLiteral("leftovers")).toList()) {   // [after-files]
        const QVariantList l = v.toList();
        if (l.size() == 3) m_leftovers.insert(l.at(0).toString(), Leftover{l.at(1).toLongLong(), l.at(2).toLongLong()});
    }
    // [after2] the files ever wanted (absent: an older version wrote the row, nothing of it is known)
    m_everKnown = m.contains(QStringLiteral("ever"));
    if (m_everKnown) {
        const QVariantMap ev = m.value(QStringLiteral("ever")).toMap();
        m_everAll = ev.value(QStringLiteral("all")).toBool();
        m_everWanted.clear();
        for (const QVariant &v : ev.value(QStringLiteral("files")).toList()) m_everWanted.insert(v.toInt());
    }
    m_notOwned = m.value(QStringLiteral("notOwned")).toBool();
    initI2pMode(I2pMode(qBound(0, m.value(QStringLiteral("i2p")).toInt(), 2)), !m.value(QStringLiteral("i2pFile")).toBool());   // [i2p-1]
    followSession();
    // [ver-1] a finished file repaired in place, a damaged one, one without any checksum, a restart
    m_repairPath = m.value(QStringLiteral("repairPath")).toString();
    m_damaged = m.value(QStringLiteral("damaged")).toBool();
    m_noChecksum = m.value(QStringLiteral("noSum")).toBool();
    // [del-611] 6.11 writes 2: a plain true was written by 6.10, whose restart promised the trash where there was one
    const QVariant restart = m.value(QStringLiteral("restartPending"));
    m_restartPending = restart.toBool();
    m_restartFrom610 = m_restartPending && restart.typeId() == QMetaType::Bool;
    m_restartNote = m_restartPending ? m.value(QStringLiteral("restartNote")).toStringList() : QStringList();
    m_cutMoveTo = m.value(QStringLiteral("movingTo")).toString();   // [del-611]
    m_repairWhole = !m_repairPath.isEmpty() && m.value(QStringLiteral("repairWhole")).toBool();
    m_checkFirst = m.value(QStringLiteral("checkFirst")).toBool();   // [safe-1]
    m_verifyWanted = m.value(QStringLiteral("verifyWait")).toBool();   // [iss-11]
    m_suspect = RangeSet::fromVariant(m.value(QStringLiteral("suspect")).toList(), clamp);
    // [merge-1] networks matched by name and size: confirmed / dropped
    const QVariantMap cn = m.value(QStringLiteral("candNets")).toMap();
    for (auto it = cn.constBegin(); it != cn.constEnd(); ++it) {
        const QVariantMap c = it.value().toMap();
        CandNet x;
        x.failed = c.value(QStringLiteral("failed")).toInt();
        x.confirmed = c.value(QStringLiteral("confirmed")).toBool();
        x.dropped = c.value(QStringLiteral("dropped")).toBool();
        x.fetched = c.value(QStringLiteral("fetched")).toLongLong();
        x.why = c.value(QStringLiteral("why")).toString();
        m_candNets.insert(it.key().toInt(), x);
    }
    m_confirmedClaims = sanitized(FileHashes::fromVariant(m.value(QStringLiteral("confirmedClaims")).toMap()));
    const QVariantMap cf = m.value(QStringLiteral("confirmedFrom")).toMap();
    for (auto it = cf.constBegin(); it != cf.constEnd(); ++it) m_confirmedFrom.insert(it.key(), it.value().toInt());
    m_completionNote = m.value(QStringLiteral("completionNote")).toString();
    m_stalledSwap = m.value(QStringLiteral("stalledSwap")).toBool();
    m_candidateHints = sanitized(FileHashes::fromVariant(m.value(QStringLiteral("candidateHints")).toMap()));
    for (const QVariant &v : m.value(QStringLiteral("btCandidates")).toList())
        if (v.toByteArray().size() == 20) m_btCandidates << v.toByteArray();
    // [eng-1]
    const QVariantMap sw = m.value(QStringLiteral("btSwarm")).toMap();
    for (auto it = sw.constBegin(); it != sw.constEnd(); ++it) m_btSwarm.insert(QByteArray::fromHex(it.key().toLatin1()), it.value().toInt());
    const QVariantMap bn = m.value(QStringLiteral("btNames")).toMap();
    for (auto it = bn.constBegin(); it != bn.constEnd(); ++it) m_btNames.insert(QByteArray::fromHex(it.key().toLatin1()), it.value().toString());
    const QString pt = m.value(QStringLiteral("promoteTorrent")).toString();
    if (pt.size() == 40) {
        m_restorePromote = pt;
        m_restorePromoteTrusted = m.value(QStringLiteral("promoteTrusted")).toBool();
    }
    // [iss-47] finished files whose hash had not ended at the stop: asked for again, as at completion (with
    // priority; its end publishes their links). A file that is gone is not.
    if (isFinished())
        for (const QString &p : m.value(QStringLiteral("awaitHash")).toStringList())
            if (QFileInfo::exists(p)) m_awaitHashPaths.insert(p);
    if (!m_awaitHashPaths.isEmpty())
        QTimer::singleShot(0, this, [this] {
            if (Library *lib = m_host->library())
                for (const QString &p : QStringList(m_awaitHashPaths.cbegin(), m_awaitHashPaths.cend())) lib->requestHash(p);
        });
    // [up-615] a finished torrent the backend restored before this start reports nothing new: looked at once now
    if (isFinished() && !m_torrentId.isEmpty()) QTimer::singleShot(0, this, [this] { torrentBack(); });
}

QByteArray Download::saveState() const
{
    QVariantMap m;
    m.insert(QStringLiteral("v"), 1);
    m.insert(QStringLiteral("store"), isTorrent() ? QStringLiteral("torrent") : QStringLiteral("part"));
    const RangeSet held = m_part ? m_part->persistable() : m_restoreHeld;
    const RangeSet ver = m_part ? m_part->persistableVerified() : m_restoreVerified;   // [safe-1] synced only
    m.insert(QStringLiteral("held"), held.toVariant());
    m.insert(QStringLiteral("verified"), ver.toVariant());
    if (!m_torrentId.isEmpty()) m.insert(QStringLiteral("torrentId"), m_torrentId);
    if (!m_pendingTorrentUrl.isEmpty()) m.insert(QStringLiteral("pendingUrl"), m_pendingTorrentUrl);
    if (!m_partPath.isEmpty()) m.insert(QStringLiteral("partPath"), m_partPath);
    if (!m_fallbackTorrent.isEmpty()) m.insert(QStringLiteral("fallbackTorrent"), m_fallbackTorrent);
    if (m_askFiles) m.insert(QStringLiteral("askFiles"), m_askFiles);   // [ask-files]
    if (const QVariantMap e = existState(); !e.isEmpty()) m.insert(QStringLiteral("exist"), e);   // [ask-612]
    if (m_deadEnd) m.insert(QStringLiteral("deadEnd"), true);
    if (m_deadEnd) m.insert(QStringLiteral("deadEndBanned"), m_deadEndBanned);   // [set-1]
    QVariantList parts, leaves;
    for (const QByteArray &b : m_ed2kParts) parts << b;
    for (const QByteArray &b : m_tthLeaves) leaves << b;
    if (!parts.isEmpty()) m.insert(QStringLiteral("ed2kParts"), parts);
    if (!parts.isEmpty() && m_ed2kProvisional) {
        m.insert(QStringLiteral("ed2kProvisional"), true);
        m.insert(QStringLiteral("ed2kProvRoot"), m_provisionalRoot);
    }
    if (!parts.isEmpty() && !m_ed2kSetProvider.isEmpty()) m.insert(QStringLiteral("ed2kSetProvider"), m_ed2kSetProvider);
    if (!leaves.isEmpty()) {
        m.insert(QStringLiteral("tthUnit"), m_tthUnit);
        m.insert(QStringLiteral("tthLeaves"), leaves);
    }
    if (!m_hinted.isEmpty()) m.insert(QStringLiteral("hinted"), m_hinted.toVariant());
    QVariantList rej;
    for (const FileHashes &h : m_rejected) rej << h.toVariant();
    if (!rej.isEmpty()) m.insert(QStringLiteral("rejected"), rej);
    QVariantMap strikes;
    for (auto it = m_strikes.constBegin(); it != m_strikes.constEnd(); ++it) strikes.insert(it.key(), it.value());
    if (!strikes.isEmpty()) m.insert(QStringLiteral("strikes"), strikes);
    QVariantList banned;
    for (const QString &k : m_banned) banned << k;
    if (!banned.isEmpty()) m.insert(QStringLiteral("banned"), banned);
    QVariantList badSets;   // [up-1]
    for (const QString &k : m_badSetFrom) badSets << k;
    if (!badSets.isEmpty()) m.insert(QStringLiteral("badSets"), badSets);
    QVariantList aichWait, aichBad;   // [aich-616]
    for (auto it = m_aichRec.cbegin(); it != m_aichRec.cend(); ++it)
        if (m_part && it->store == m_part.get()) aichWait << it.key();
    if (!m_part) for (qint64 s : m_aichResume) aichWait << s;
    for (const QString &k : m_aichBadFrom) aichBad << k;
    if (!aichWait.isEmpty()) m.insert(QStringLiteral("aichWait"), aichWait);
    if (!aichBad.isEmpty()) m.insert(QStringLiteral("aichBad"), aichBad);
    if (m_aichOff) m.insert(QStringLiteral("aichOff"), true);   // [aich-616] r2
    QVariantList aichKept;
    for (auto it = m_aichReclaimed.constBegin(); it != m_aichReclaimed.constEnd(); ++it)   // [aich-616] r3 with its bytes
        aichKept << QVariantMap{{QStringLiteral("u"), it.key()}, {QStringLiteral("r"), it.value().toVariant()}};
    if (!aichKept.isEmpty()) m.insert(QStringLiteral("aichKept"), aichKept);
    if ((m_aichOff || !aichBad.isEmpty()) && !m_aichStateRoot.isEmpty())
        m.insert(QStringLiteral("aichRoot"), QString::fromLatin1(m_aichStateRoot.toHex()));
    if (m_cutWaiting) m.insert(QStringLiteral("cutWaiting"), true);   // [net-611] paused for it: resumed when it is settled
    if (m_cutWaiting && m_cutWaitUserPaused) m.insert(QStringLiteral("cutWaitUserPaused"), true);   // unless the user paused it
    if (m_cutWaiting && !m_cutWaitPausedFor.isEmpty()) m.insert(QStringLiteral("cutWaitPausedFor"), QString(m_cutWaitPausedFor));   // [net-612]
    if (m_removeMode >= 0) {   // [api-2] a removal that waits for the move (done at the next start after a quit)
        m.insert(QStringLiteral("removeMode"), m_removeMode);
        if (m_removeKeepIfFinished) m.insert(QStringLiteral("removeKeepIfFinished"), true);
    }
    QVariantList removed;
    for (const QString &k : m_userRemoved) removed << k;
    if (!removed.isEmpty()) m.insert(QStringLiteral("removed"), removed);
    QVariantMap prio;
    for (auto it = m_srcPriority.constBegin(); it != m_srcPriority.constEnd(); ++it) prio.insert(it.key(), it.value());
    if (!prio.isEmpty()) m.insert(QStringLiteral("srcPrio"), prio);
    if (m_singleSource) m.insert(QStringLiteral("singleSource"), true);
    if (!m_copyKey.isEmpty()) {   // [slsk-1]
        m.insert(QStringLiteral("copyKey"), m_copyKey);
        m.insert(QStringLiteral("copyPath"), m_copyPath);
        if (m_copyLatin1) m.insert(QStringLiteral("copyLatin1"), true);
    }
    if (m_copyMixed) m.insert(QStringLiteral("copyMixed"), true);
    if (m_partNoSum) m.insert(QStringLiteral("partNoSum"), true);
    if (m_wholeFileFailures) m.insert(QStringLiteral("wholeFails"), m_wholeFileFailures);
    if (m_linkSize > 0 && m_linkSize != m_rec.size) m.insert(QStringLiteral("linkSize"), m_linkSize);   // [ed3k-1]
    if (!m_linkHashes.isEmpty()) m.insert(QStringLiteral("linkHashes"), m_linkHashes.toVariant());
    if (m_sizeTried) m.insert(QStringLiteral("sizeTried"), true);
    if (m_sizeTried && m_trialAt > 0) m.insert(QStringLiteral("trialAt"), m_trialAt);
    if (m_sizeTried && m_trialQueuedMs > 0) m.insert(QStringLiteral("trialQueued"), m_trialQueuedMs);   // [ed3k-avail]
    if (m_linkConfirmed) m.insert(QStringLiteral("linkConfirmed"), true);
    if (m_sizeProven) m.insert(QStringLiteral("sizeProven"), true);
    if (!m_trackers.isEmpty()) m.insert(QStringLiteral("trackers"), m_trackers);
    if (!m_trackerEdit.isEmpty()) m.insert(QStringLiteral("trackerEdit"), trackerEditState(m_trackerPending));   // [trk-1]
    saveRenameState(m);   // [iss-12]
    QVariantMap vbn;
    for (auto it = m_verifiedByNet.constBegin(); it != m_verifiedByNet.constEnd(); ++it) vbn.insert(QString::number(it.key()), it.value());
    if (!vbn.isEmpty()) m.insert(QStringLiteral("verifiedByNet"), vbn);
    if (m_userPaused && !m_rec.errorText.isEmpty()) m.insert(QStringLiteral("errorPaused"), true);
    if (m_sharePaused && isFinished()) m.insert(QStringLiteral("sharePaused"), true);   // [iss-5]
    if (!m_awaitHashPaths.isEmpty() && isFinished())   // [iss-47]
        m.insert(QStringLiteral("awaitHash"), QStringList(m_awaitHashPaths.cbegin(), m_awaitHashPaths.cend()));
    if (!m_widenKept.isEmpty() && !isFinished()) {   // [bundle-1]
        QVariantList kept;
        for (int i : m_widenKept) kept << i;
        m.insert(QStringLiteral("widenKept"), kept);
    }
    if (m_afs >= 0) m.insert(QStringLiteral("afs"), m_afs);
    if (m_aeq >= 0) m.insert(QStringLiteral("aeq"), m_aeq);
    if (m_seq) m.insert(QStringLiteral("seq"), true);          // [dl-1]
    if (m_firstLast) m.insert(QStringLiteral("fl"), true);
    if (m_ownKnown) {   // [ui-j]
        QVariantMap own;
        own.insert(QStringLiteral("pre"), m_preexisting);
        own.insert(QStringLiteral("topExisted"), m_topExisted);
        if (!m_made.isEmpty()) own.insert(QStringLiteral("made"), m_made);   // [own2-612]
        m.insert(QStringLiteral("own"), own);
    }
    if (!m_leftovers.isEmpty()) {   // [after-files]
        QVariantList l;
        for (auto it = m_leftovers.cbegin(); it != m_leftovers.cend(); ++it) l << QVariant(QVariantList{it.key(), it->size, it->mtimeMs});
        m.insert(QStringLiteral("leftovers"), l);
    }
    if (m_everKnown) {   // [after2]
        QVariantList files;
        for (int i : std::as_const(m_everWanted)) files << i;
        m.insert(QStringLiteral("ever"), QVariantMap{{QStringLiteral("all"), m_everAll}, {QStringLiteral("files"), files}});
    }
    if (m_notOwned) m.insert(QStringLiteral("notOwned"), true);
    if (m_view->mode != I2pMode::Off) m.insert(QStringLiteral("i2p"), int(m_view->mode));   // [i2p-1]
    if (m_view->mode == I2pMode::Only && !m_view->hidden) m.insert(QStringLiteral("i2pFile"), true);
    if (!m_repairPath.isEmpty()) m.insert(QStringLiteral("repairPath"), m_repairPath);   // [ver-1]
    if (m_damaged) m.insert(QStringLiteral("damaged"), true);
    if (m_noChecksum) m.insert(QStringLiteral("noSum"), true);
    if (m_restartPending) m.insert(QStringLiteral("restartPending"), m_restartFrom610 ? QVariant(true) : QVariant(2));   // [del-611]
    if (m_restartPending && m_restartNote.size() == 2) m.insert(QStringLiteral("restartNote"), m_restartNote);
    // [del-611] [net-611] also a cut one not taken up yet, or one that waits for the drive it left: the next start asks
    // the backend again how it stands
    if (const QString mt = !m_movingTo.isEmpty() ? m_movingTo : !m_cutMoveTo.isEmpty() ? m_cutMoveTo : m_cutWaitTo; !mt.isEmpty())
        m.insert(QStringLiteral("movingTo"), mt);
    if (m_repairWhole) m.insert(QStringLiteral("repairWhole"), true);
    if (m_checkFirst) m.insert(QStringLiteral("checkFirst"), true);   // [safe-1]
    // [iss-11] asked for and not yet ended: a check that a stop interrupts runs again after the next start
    if (m_verifyWanted || (m_verify.running && !m_checkFirstRun)) m.insert(QStringLiteral("verifyWait"), true);
    if (!m_suspect.isEmpty()) m.insert(QStringLiteral("suspect"), m_suspect.toVariant());
    if (!m_candNets.isEmpty()) {   // [merge-1]
        QVariantMap cn;
        for (auto it = m_candNets.constBegin(); it != m_candNets.constEnd(); ++it) {
            QVariantMap c;
            c.insert(QStringLiteral("failed"), it->failed);
            c.insert(QStringLiteral("confirmed"), it->confirmed);
            c.insert(QStringLiteral("dropped"), it->dropped);
            c.insert(QStringLiteral("fetched"), it->fetched);
            if (!it->why.isEmpty()) c.insert(QStringLiteral("why"), it->why);
            cn.insert(QString::number(it.key()), c);
        }
        m.insert(QStringLiteral("candNets"), cn);
    }
    if (!m_confirmedClaims.isEmpty()) m.insert(QStringLiteral("confirmedClaims"), m_confirmedClaims.toVariant());
    if (!m_confirmedFrom.isEmpty()) {
        QVariantMap cf;
        for (auto it = m_confirmedFrom.constBegin(); it != m_confirmedFrom.constEnd(); ++it) cf.insert(it.key(), it.value());
        m.insert(QStringLiteral("confirmedFrom"), cf);
    }
    if (!m_completionNote.isEmpty()) m.insert(QStringLiteral("completionNote"), m_completionNote);
    if (m_stalledSwap) m.insert(QStringLiteral("stalledSwap"), true);
    if (!m_candidateHints.isEmpty()) m.insert(QStringLiteral("candidateHints"), m_candidateHints.toVariant());
    if (!m_btCandidates.isEmpty()) {
        QVariantList bl;
        for (const QByteArray &b : m_btCandidates) bl << b;
        m.insert(QStringLiteral("btCandidates"), bl);
    }
    // [eng-1] the swarm figures rank the candidates again after a restart; a metadata fetch that was
    // running is adopted again (the backend restores its torrent)
    if (!m_btSwarm.isEmpty()) {
        QVariantMap sw;
        for (auto it = m_btSwarm.constBegin(); it != m_btSwarm.constEnd(); ++it) sw.insert(QString::fromLatin1(it.key().toHex()), it.value());
        m.insert(QStringLiteral("btSwarm"), sw);
    }
    if (!m_btNames.isEmpty()) {
        QVariantMap bn;
        for (auto it = m_btNames.constBegin(); it != m_btNames.constEnd(); ++it) bn.insert(QString::fromLatin1(it.key().toHex()), it.value());
        m.insert(QStringLiteral("btNames"), bn);
    }
    const QString pt = !m_promoteTorrent.isEmpty() ? m_promoteTorrent : m_restorePromote;
    if (!pt.isEmpty() && m_fallbackTorrent.isEmpty() && !m_torrent) {
        m.insert(QStringLiteral("promoteTorrent"), pt);
        m.insert(QStringLiteral("promoteTrusted"), !m_promoteTorrent.isEmpty() ? m_promoteTrusted : m_restorePromoteTrusted);
    }
    return QCborValue::fromVariant(m).toCbor();
}

void Download::persist(bool full)
{
    if (m_removed) return;   // [up-615] its record is deleted: a late call does not write it back
    DownloadsDao *dao = m_host->dao();
    m_lastPersistMs = nowMs();
    m_dirtyBlob = false;
    if (streamRestricts()) return;   // [str-1] a stream's cache is never stored: no record claims it
    if (Store *s = store()) {
        if (s->kind() == Store::Part)
            m_rec.done = (m_part->scheme() == PartStore::NoUnits) ? m_part->heldBytes() : m_part->verifiedBytes();
        else if (m_torrent->hasMetadata())
            m_rec.done = m_torrent->snap().totalDone;
    }
    m_rec.engineState = saveState();
    if (!dao) return;
    if (full) {
        dao->upsert(m_rec);
    } else {
        dao->updateProgress(m_rec.id, m_rec.state, m_rec.done, m_rec.statusText);
        dao->setEngineState(m_rec.id, m_rec.engineState);
    }
}

void Download::markDirty(bool important)
{
    m_dirtyBlob = true;
    m_host->changed(this, important);
}

// ============================================================================ stores

Store *Download::store() const
{
    if (m_torrent) return m_torrent.get();
    return m_part.get();
}

void Download::ensureStore()
{
    if (store() || (!m_pendingTorrentUrl.isEmpty() && !hidden())) return;
    if (hidden()) {   // [i2p-1] the torrent over I2P or nothing
        QString err;
        if (!startTorrent(&err)) setError(err.isEmpty() ? MX_TT("Only over I2P needs a torrent") : TypedText::either(err), false);
        return;
    }
    if (!m_repairPath.isEmpty()) {   // [ver-1] a finished file repaired in place: its own file is the part file
        createPartStore();
        return;
    }
    if (!m_fallbackTorrent.isEmpty() && m_host->backend()) {
        // restored while running as a part file next to a torrent that had no metadata yet
        m_promoteTorrent = m_fallbackTorrent;
        m_promoteTrusted = !m_stalledSwap;   // [merge-1]
        m_promoteFile = -1;
        m_torrentId.clear();
        if (m_host->backend()->torrents().contains(m_promoteTorrent)) {
            m_host->backend()->takeRowBack(m_promoteTorrent);   // [seed-611] a row has it again
            m_host->backend()->setWantedFiles(m_promoteTorrent, {-1});
            m_host->backend()->resumeTorrent(m_promoteTorrent);
        } else {
            hash::ParsedLink l;
            l.kind = hash::ParsedLink::Magnet;
            l.hashes.btih = hash::fromHex(m_fallbackTorrent);
            l.trackers = m_trackers;
            QString err;
            giveTrackerEdit(m_fallbackTorrent);   // [trk-1]
            giveTorrentNames(m_fallbackTorrent);   // [iss-12]
            m_host->backend()->addTorrent(hash::formatMagnet(l), QByteArray(), m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir,
                                          false, {-1}, &err);
        }
        m_host->backend()->reannounce(m_promoteTorrent);   // [eng-1] tried again at once after a restart
        m_promoteSinceMs = m_promoteAnnounceMs = nowMs();
        m_promotePeersMax = 0;
        createPartStore();
        return;
    }
    TorrentBackend *be = m_host->backend();
    const QString uri = m_rec.uri.trimmed();
    const bool torrentUri = uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)
                            || (!uri.contains(QLatin1String("://")) && uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive))
                            || uri.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)
                            || ((uri.startsWith(QLatin1String("http"), Qt::CaseInsensitive)) && uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive));
    if (be && (!m_torrentId.isEmpty() || !m_rec.hashes.btih.isEmpty()
               || (torrentUri && !uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)))) {
        QString err;
        if (startTorrent(&err)) return;
        if (!err.isEmpty()) {
            qCWarning(lcEngine) << m_rec.id << "cannot add torrent:" << err;
            if (m_rec.hashes.ed2k.isEmpty() && m_rec.hashes.sha1.isEmpty() && m_slots.empty()) {
                setError(TypedText::either(err), false);
                return;
            }
        } else {
            return;   // pending .torrent URL fetch
        }
    }
    createPartStore();
    // [eng-1] restored while the metadata of a candidate torrent was being fetched: the backend
    // restored that torrent too; take it again (it was "already in the backend" before, so the
    // download never asked for it again) and announce it at once
    if (!m_restorePromote.isEmpty() && be && m_promoteTorrent.isEmpty()) {
        const QString pt = m_restorePromote;
        m_restorePromote.clear();
        bool rejected = false;
        for (const FileHashes &r : std::as_const(m_rejected)) if (r.btih == hash::fromHex(pt)) rejected = true;
        if (!rejected && be->torrents().contains(pt)) {
            m_promoteTorrent = pt;
            m_promoteTrusted = m_restorePromoteTrusted;
            m_promoteFile = -1;
            m_promoteSinceMs = nowMs();
            m_promoteAnnounceMs = m_promoteSinceMs;
            m_promotePeersMax = 0;
            be->takeRowBack(pt);   // [seed-611] a row has it again
            be->setWantedFiles(pt, {-1});
            be->resumeTorrent(pt);
            be->reannounce(pt);
            qCInfo(lcEngine) << m_rec.id << "promotion: fetching metadata of" << pt.left(8) << "again (restored)";
        }
    }
}

void Download::createPartStore()
{
    const bool prealloc = !m_streamOn && m_host->settings() && m_host->settings()->b(keys::transfers::Preallocate);   // [str-1] a cache is sparse
    m_partPath = partPath();   // fixed from now on (a later incompleteDir change does not orphan it)
    m_part = std::make_unique<PartStore>(m_host->pool(), m_partPath, m_rec.size > 0 ? m_rec.size : -1, prealloc);
    m_part->restore(m_restoreHeld, m_restoreVerified);
    m_part->open();
    attachStore(m_part.get());
    applyHashSets();
    mapSourcesToFiles();
    resumeAichRecoveries();   // [aich-616]
}

bool Download::startTorrent(QString *error)
{
    TorrentBackend *be = m_host->backend();
    if (!be) return false;
    QString id = m_torrentId;
    const QString saveDir = m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir;
    if (id.isEmpty() || !be->torrents().contains(id)) {
        QString uri = m_rec.uri.trimmed();
        if (!m_pendingTorrentUrl.isEmpty()) uri = m_pendingTorrentUrl;
        // the index offered the .torrent itself: metadata without needing peers (Internet Archive
        // items are often seeded only by web seeds, which cannot serve metadata for a magnet)
        if (!hidden() && !m_torrentUrlHint.isEmpty() && !m_triedTorrentUrl && m_pendingTorrentUrl.isEmpty()
            && (uri.isEmpty() || uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) || !uri.endsWith(QLatin1String(".torrent")))) {
            m_triedTorrentUrl = true;
            uri = m_torrentUrlHint;
        }
        if (!uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) && !uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive)
            && !uri.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
            uri.clear();
        }
        if (uri.isEmpty() || (!m_rec.hashes.btih.isEmpty() && !uri.startsWith(QLatin1String("magnet:"))
                              && !QFileInfo::exists(uri) && !uri.startsWith(QLatin1String("http")))) {
            if (m_rec.hashes.btih.isEmpty()) return false;
            hash::ParsedLink l;
            l.kind = hash::ParsedLink::Magnet;
            l.hashes.btih = m_rec.hashes.btih;
            l.name = networkName();   // [iss-12] the torrent's own name
            if (m_rec.size > 0 && !m_rec.isBundle) l.size = m_rec.size;
            l.trackers = m_trackers;
            uri = hash::formatMagnet(l);
        }
        QString err;
        giveTrackerEdit(!id.isEmpty() ? id : m_rec.hashes.btih.isEmpty() ? QString() : hexId(m_rec.hashes.btih));   // [trk-1]
        giveTorrentNames(!id.isEmpty() ? id : m_rec.hashes.btih.isEmpty() ? QString() : hexId(m_rec.hashes.btih));   // [iss-12]
        // [ask-612] a new download whose torrent is not in the session: its names wait for the look at its folder. Not
        // when its files are taken up as they are and every file is wanted (nothing could be given another name): a file
        // that is there keeps its time then (libtorrent sets the size of a file again when it becomes wanted, Linux
        // gives it a new time)
        const bool useAll = m_ifExists == int(IfExists::UseMine) && m_rec.wantedFiles.isEmpty() && !askHolds();
        if (m_existArmed && m_existStage == 0 && be->hasNamesGate() && !useAll) {
            const QString known = !id.isEmpty() ? id : m_rec.hashes.btih.size() == 20 ? hexId(m_rec.hashes.btih) : QString();
            if (known.isEmpty() || !be->torrents().contains(known)) m_existStage = 1;
        }
        m_addingTorrent = true;   // [iss-12] its own file is not another row's (knownFile)
        // [ask-files] while the user is to choose its files: its file list only, no file wanted
        noteEverWanted(askHolds() ? QList<int>{-1} : m_rec.wantedFiles);   // [after2] before libtorrent can write
        id = be->addTorrent(uri, QByteArray(), saveDir, true, askHolds() ? QList<int>{-1} : m_rec.wantedFiles, &err);
        m_addingTorrent = false;
        if (id.isEmpty()) {
            if (err.isEmpty() && uri.startsWith(QLatin1String("http"), Qt::CaseInsensitive)) {
                m_pendingTorrentUrl = uri;   // the backend fetches it → urlTorrentAdded
                qCInfo(lcEngine) << m_rec.id << "fetching .torrent" << userText(uri);
                markDirty(true);
                return false;
            }
            if (error) *error = err.isEmpty() ? MX_TR("cannot add torrent") : err;
            return false;
        }
    }
    m_pendingTorrentUrl.clear();
    // [ask-612] a .torrent whose torrent was in the session already (its names were decided then): nothing to look at
    if (m_existStage == 1 && m_existArmed && m_torrentId.isEmpty() && be->snapshot(id).hasMetadata && !be->namesWait(id)) m_existStage = 0;
    m_existArmed = false;   // looked at once, when it was added
    // [seed-611] the same torrent added again while it goes on without its row (addTorrent gave the id of the one in the
    // session): this row's torrent from now on, taken before the row reaches it. The row takes it as it is: its folder
    // (its files are there) and the files it seeds stay wanted beside the ones the row asks for
    if (const TorrentSnapshot was = be->snapshot(id); was.noRow && be->takeRowBack(id)) {
        QStringList notices;
        if (!was.savePath.isEmpty() && QDir::cleanPath(was.savePath) != QDir::cleanPath(saveDir)) {
            qCInfo(lcEngine) << m_rec.id << "the torrent" << id.left(8) << "seeds from" << userText(QDir::toNativeSeparators(was.savePath))
                             << "without a row: this row has it there";
            m_rec.saveDir = QDir::cleanPath(was.savePath);
            notices << MX_TR("\"%1\" was already here and seeding, so the download goes on in its folder, %2, not in %3.")
                           .arg(outsideText(m_rec.name), outsideText(QDir::toNativeSeparators(QDir::cleanPath(was.savePath))),
                                outsideText(QDir::toNativeSeparators(QDir::cleanPath(saveDir))));
        }
        if (was.hasMetadata && !askHolds()) {
            QList<int> real, want, fresh;
            for (int i = 0; i < was.files.size(); ++i)
                if (!TorrentStore::padPath(QDir::fromNativeSeparators(was.files.at(i).path))) real << i;
            for (int i : std::as_const(real)) {
                const bool seeded = was.files.at(i).priority > 0;
                if (m_rec.wantedFiles.isEmpty() || m_rec.wantedFiles.contains(i) || seeded) want << i;
                // a file the torrent did not want that is on the disk in its folder: a file of the user's, or one this
                // torrent made earlier (frag-611's origin). Never written into: the backend tells which are not its own
                if (!seeded && want.contains(i)
                    && QFileInfo::exists(QDir(was.savePath).filePath(QDir::fromNativeSeparators(was.files.at(i).path))))
                    fresh << i;
            }
            const QList<int> foreign = fresh.isEmpty() ? QList<int>() : be->foreignFiles(id, fresh);
            if (!foreign.isEmpty()) {
                QStringList names;
                for (int i : foreign) {
                    want.removeAll(i);
                    names << QFileInfo(QDir::fromNativeSeparators(was.files.at(i).path)).fileName();
                }
                qCWarning(lcEngine) << m_rec.id << "takes up the torrent" << id.left(8) << "without the files" << foreign
                                    << ": a file that is not the torrent's lies under each name in its folder";
                notices << MX_TR("%1 of \"%2\" is not downloaded: a file that this torrent did not make has its name in %3, and it stays "
                                 "as it is.")
                               .arg(outsideText(names.join(QStringLiteral(", "))), outsideText(m_rec.name),
                                    outsideText(QDir::toNativeSeparators(QDir::cleanPath(was.savePath))));
            }
            m_rec.wantedFiles = want.size() == real.size() ? QList<int>() : want;
            noteEverWanted(want);   // [after2]
            be->setWantedFiles(id, want);
            qCInfo(lcEngine) << m_rec.id << "takes up the torrent" << id.left(8) << "that went on without its row: files" << want;
        }
        if (!notices.isEmpty())   // [seed-611] what the user did not choose, said where they see it
            QTimer::singleShot(0, this, [this, notices] {
                for (const QString &n : notices) m_host->notice(this, n);
            });
    }
    m_torrentId = id;
    giveTrackerEdit(id);   // [trk-1] changed before the torrent was known
    const QByteArray raw = hash::fromHex(id);
    if (raw.size() == 20 && m_rec.hashes.btih.isEmpty()) m_rec.hashes.btih = raw;
    m_torrent = std::make_unique<TorrentStore>(be, id, m_host->pool(), &m_host->tuning());
    attachStore(m_torrent.get());
    if (askHolds()) be->setWantedFiles(id, {-1});   // [ask-files] also a torrent the session had already
    else wishGivenAgain(be, id);   // [part-612]
    applyTorrentOrder();   // [dl-1] before resuming (the backend does not persist the order flags)
    foreignDataStops();   // [i2p-1] before it runs
    if (m_active) be->resumeTorrent(id);
    else be->pauseTorrent(id);
    if (m_rec.priority) be->setTorrentPriority(id, m_rec.priority);
    takeCutMove();   // [del-611] before anything may complete it
    onTorrentChanged();
    if (m_torrent->hasMetadata()) onTorrentMetadata();
    persist(true);
    return true;
}

void Download::attachStore(Store *s)
{
    connect(s, &Store::unitVerified, this, &Download::onUnitVerified);
    connect(s, &Store::unitFailed, this, &Download::onUnitFailed);
    connect(s, &Store::unitAbandoned, this, &Download::onUnitAbandoned);
    connect(s, &Store::storeError, this, &Download::onStoreError);
    connect(s, &Store::changed, this, [this] { markDirty(); });
    if (m_torrent && s == m_torrent.get()) QTimer::singleShot(0, this, [this] { torrentBack(); });   // [up-615]
}

void Download::applyHashSets()
{
    if (!m_part) return;
    if (!m_ed2kParts.isEmpty()) {
        m_part->setEd2kParts(m_ed2kParts);
    } else if (!m_repairPath.isEmpty() && !m_tthLeaves.isEmpty() && m_tthUnit > 0 && m_tthUnit < PartStore::Ed2kPart) {
        // [ver-1] a file repaired in place is checked by its finer block hashes: a block the check did
        // not reach is judged alone (the disk's damage), never together with what sources sent again
        m_part->setTthLeaves(m_tthUnit, m_tthLeaves);
    } else if (!m_rec.hashes.ed2k.isEmpty() && m_rec.size > 0 && m_rec.size < PartStore::Ed2kPart) {
        m_part->setEd2kParts({m_rec.hashes.ed2k});   // single-part file: the file hash is the part hash
    } else if (!m_tthLeaves.isEmpty() && m_tthUnit > 0) {
        m_part->setTthLeaves(m_tthUnit, m_tthLeaves);
    }
}

// ============================================================================ control

void Download::activate()
{
    if (m_active || isFinished()) return;
    m_active = true;
    m_activatedMs = m_lastDataMs = nowMs();
    m_seenSourceSinceActivation = false;
    m_metaStalled = false;
    ensureStore();
    if (!m_active) return;   // stopped while its store was made (an error, or [i2p-1] Download::foreignDataStops)
    // [ver-1] damage only the whole-file checksum shows: the networks are asked for block hashes
    if (m_repairWhole && !m_awaitSetsUntil) m_awaitSetsUntil = m_activatedMs + m_host->tuning().verifyHashSetWaitMs;
    if (m_torrent) m_host->backend()->resumeTorrent(m_torrentId);
    mapSourcesToFiles();
    findSources(true);
    lookupHashLinks();
    openMoreSources();
    schedule();
    updateStatus();
    maybeComplete();
}

void Download::deactivate()
{
    if (!m_active) {
        updateStatus();
        return;
    }
    m_active = false;
    closeAllSources(m_userPaused ? QStringLiteral("paused") : QStringLiteral("dropped"));
    stopFindSources();
    if (m_torrent) {
        m_torrent->releaseAll();
        m_host->backend()->pauseTorrent(m_torrentId);
    }
    updateStatus();
    persist(true);
}

void Download::setUserPaused(bool paused)
{
    if (paused && m_verifyWanted) {   // [iss-11] Pause ends the wait for a check as it stops a check
        m_verifyWanted = false;
        qCInfo(lcEngine) << m_rec.id << "Verify File: no longer waits (paused)";
        persist(true);
        markDirty(true);
    }
    if (paused && m_verify.running) {   // [ver-1] Pause stops a check; what was not read yet keeps its status
        m_verify.stopped = true;
        if (!isFinished()) m_userPaused = true;
        stopVerify();
        if (isFinished()) return;
    }
    if (paused) m_awaitSetsUntil = 0;   // [ver-1] the wait for block hashes starts again on resume
    if (isFinished()) {
        setSharePaused(paused);   // [iss-5] a finished torrent: its seeding
        return;
    }
    if (m_cutWaiting) {
        // [net-611] its files are on a drive that is away: paused for that (it would write them elsewhere). What the user
        // wants is kept for the end of the wait: a Pause now holds then, a Resume now runs it then
        if (paused != m_cutWaitUserPaused || !m_cutWaitPausedFor.isEmpty()) {
            m_cutWaitUserPaused = paused;
            m_cutWaitPausedFor.clear();   // [net-612] the user's choice now, not the program's pause from before the wait
            persist(true);
        }
        if (!paused) {
            qCInfo(lcEngine) << m_rec.id << "not resumed: a move a stop cut waits for the drive it left (a start of OctoMX settles it)";
            if (m_host) m_host->notice(this, m_moveError);
        }
        return;
    }
    if (paused == m_userPaused && !(!paused && !m_rec.errorText.isEmpty())) return;
    const bool hadError = !m_rec.errorText.isEmpty();
    m_userPaused = paused;
    if (!paused) {
        m_verifyNote.clear();   // [ver-1]
        m_rec.errorText.clear();
        m_errorState = false;
        resetBrokenStore();
        // [iss-12] a running torrent that waits (its names step failed: the row says why): Resume tries it again
        if (hadError && m_active && m_torrent && m_host->backend()) m_host->backend()->resumeTorrent(m_torrentId);
    }
    if (paused) deactivate();
    updateStatus();
    persist(true);
}

static bool torrentData(bool hasTorrentStore, bool hasPart, const QString &partPath, const QString &torrentId);

// [iss-5] ---- Pause / Resume of a finished torrent's seeding
bool Download::canPauseSharing(QString *why) const
{
    auto no = [why](const QString &t) {
        if (why) *why = t;
        return false;
    };
    if (!isFinished() || TransferState(m_rec.state) == TransferState::Cancelled) return no(MX_TR("It is not finished."));
    if (!torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId))
        return no(MX_TR("Its file is offered from Shared Files (eD2k, Gnutella, OctoMX and Soulseek share what is there); only the "
                                 "seeding of a finished torrent is paused here."));
    if (m_verify.running) return no(MX_TR("It is being verified now."));
    if (m_verifyWanted) return no(MX_TR("It waits to be verified: a few files are checked at a time."));   // [iss-11]
    TorrentBackend *be = m_host->backend();
    const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
    if (sn.id.isEmpty()) return no(MX_TR("The torrent is no longer in the BitTorrent session."));
    if (!sn.notSeeding.isEmpty()) return no(MX_TR("It does not seed: %1.").arg(programText(sn.notSeeding)));
    return true;
}

// [iss-47] round 2: the seeding limit stopped it: Resume lets it seed again (the backend counts the limit from then)
bool Download::seedLimitStopped() const
{
    if (!isFinished() || m_torrentId.isEmpty() || m_sharePaused) return false;
    TorrentBackend *be = m_host->backend();
    const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
    return !sn.id.isEmpty() && !sn.seedPaused && sn.notSeeding == seedLimitReachedText();
}

int Download::sharing() const
{
    if (!isFinished() || !torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId)) return -1;
    if (m_sharePaused || seedLimitStopped()) return 0;   // [iss-47] Resume is offered for both
    return canPauseSharing(nullptr) ? 1 : -1;
}

QList<Net> Download::offeredNetworks() const
{
    QSet<int> nets;
    if (!isFinished() || TransferState(m_rec.state) == TransferState::Cancelled) return {};
    // BitTorrent switched on (Settings): a hidden download sees no plugin at all, so the setting is asked
    Settings *st = m_host->settings();
    const QVariant btOn = st ? st->value(keys::enabledKey(Net::BitTorrent)) : QVariant();
    const bool btUsable = !btOn.isValid() || btOn.toBool();
    // its torrent seeds; one only over I2P while I2P is there to reach it
    if (sharing() == 1 && btUsable && (!hidden() || m_host->i2pReady())) nets.insert(int(Net::BitTorrent));
    QStringList paths;
    if (!m_rec.savePath.isEmpty() && !m_rec.isBundle) paths << QFileInfo(m_rec.savePath).absoluteFilePath();
    if (m_torrent && m_torrent->hasMetadata()) {
        paths << liveTorrentPaths();   // [load-604] made once per file list (a torrent of 2,000 files: 2,000 paths)
    } else if (!m_torrent && torrentData(false, m_part != nullptr, m_partPath, m_torrentId)) {
        paths << finishedTorrentPaths();   // [iss-47] finished before this start: the backend knows its files
    }
    paths.removeDuplicates();
    if (!nets.contains(int(Net::BitTorrent)) && btUsable && m_host->librarySeeds(paths)) nets.insert(int(Net::BitTorrent));
    // what Shared Files gives the networks (hashed files), each network asked until one file is offered there
    // ([load-604] file by file, and no further once every network has one: a torrent of 2,000 files asked the library
    // for every file at every look, up to 114 ms)
    Library *lib = m_host->library();
    QList<NetworkPlugin *> serve;
    bool serveKnown = false;
    for (const QString &p : std::as_const(paths)) {
        if (!lib) break;
        SharedFile f;
        if (!lib->sharedFileAt(p, &f) || !f.hashed || f.size <= 0) continue;
        if (!serveKnown) {   // the networks that may offer a shared file, asked once a file is shared
            serveKnown = true;
            const bool overlayHidden = st && st->s(keys::i2p::OverlayMode) == QLatin1String("only");
            for (NetworkPlugin *pl : m_host->plugins()) {
                const Net n = pl->net();
                if (n == Net::BitTorrent || n == Net::Unknown || !(pl->capabilities() & NetworkPlugin::CanServe) || !m_host->pluginUsable(pl)
                    || pl->status().state != ConnState::Connected)
                    continue;
                if (n == Net::Overlay && overlayHidden) continue;   // shares nothing there (OverlayPlugin::applyShared)
                serve << pl;
            }
        }
        for (qsizetype i = serve.size() - 1; i >= 0; --i) {
            NetworkPlugin *pl = serve.at(i);
            const Net n = pl->net();
            if (f.netsOff & FolderNets::bit(n)) continue;   // [net-611] G6: switched off for its folder
            if (((n != Net::ED2K && n != Net::Kad) || f.hashes.ed2k.size() == 16) && pl->fileOffered(f)) {   // [iss-15] really offered
                nets.insert(int(n));
                serve.removeAt(i);
            }
        }
        if (serve.isEmpty()) break;
    }
    QList<Net> out;
    for (int n : std::as_const(nets)) out << Net(n);
    std::sort(out.begin(), out.end(), [](Net a, Net b) { return int(a) < int(b); });
    return out;
}

QList<Net> Download::offeredNow() const
{
    if (!isFinished()) {   // finished again later: asked anew then
        m_offeredKnown = false;
        return {};
    }
    if (!m_offeredKnown) {
        m_offered = offeredNetworks();
        m_offeredKnown = true;
    }
    return m_offered;
}

bool Download::refreshOffered()
{
    const QList<Net> before = m_offeredKnown ? m_offered : QList<Net>();
    const bool known = m_offeredKnown;
    m_offeredKnown = false;
    return offeredNow() != before || !known;
}

void Download::setSharePaused(bool paused)
{
    if (paused == m_sharePaused && (paused || !seedLimitStopped())) return;   // [iss-47] or the limit stopped it
    if (paused && !canPauseSharing(nullptr)) return;
    m_sharePaused = paused;
    if (TorrentBackend *be = m_host->backend()) {
        if (!be->setSeedingPaused(m_torrentId, paused)) {   // a backend without it: plain pause / resume
            const bool seed = !m_host->settings() || m_host->settings()->b(keys::bt::SeedCompleted);
            if (paused) be->pauseTorrent(m_torrentId);
            else if (seed) be->resumeTorrent(m_torrentId);
        }
    }
    qCInfo(lcEngine) << m_rec.id << (paused ? "seeding paused by the user" : "seeding resumed by the user") << m_torrentId.left(8);
    persist(true);
    markDirty(true);
}

void Download::syncSharePause()
{
    if (!isFinished()) {
        m_sharePaused = false;   // downloads again (a damaged piece, a restart): it runs, the backend was told
        return;
    }
    if (m_verify.running) return;
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty()) return;
    const TorrentSnapshot sn = be->snapshot(m_torrentId);
    if (sn.id.isEmpty() || !sn.finished || sn.state == TransferState::Verifying) return;
    if (m_sharePaused && !sn.seedPaused) {
        qCInfo(lcEngine) << m_rec.id << "the torrent backend does not hold the pause of its seeding: paused again";
        be->setSeedingPaused(m_torrentId, true);
    } else if (!m_sharePaused && sn.seedPaused) {
        m_sharePaused = true;   // the backend's record is newer (a crash between the two writes): what it does is shown
        persist(true);
        markDirty(true);
    }
}

void Download::resetBrokenStore()
{
    // a part store that hit an I/O error is rebuilt (the incomplete dir may have changed / have
    // space again); what was durable on disk is kept
    if (!m_part || !m_part->hasError()) return;
    m_restoreHeld = m_part->persistable();
    m_restoreVerified = m_part->persistableVerified();
    disconnect(m_part.get(), nullptr, this, nullptr);
    m_part->abandon();
    m_part.reset();
    if (m_restoreHeld.isEmpty()) {
        QFile::remove(partPath());
        m_partPath.clear();   // nothing kept: may move to the (new) incomplete dir
    }
}

void Download::retry()
{
    if (isFinished()) return;
    m_deadEnd = false;
    m_deadEndBanned = false;
    if (m_errorState || m_userPaused) {
        m_errorState = false;
        m_userPaused = false;
        m_rec.errorText.clear();
        resetBrokenStore();
        if (!store() && !m_pendingTorrentUrl.isEmpty()) m_pendingTorrentUrl.clear();
    }
    for (auto &s : m_slots) {
        s->retryAtMs = 0;
        if (!s->banned) s->failures = 0;
    }
    if (m_active) {
        findSources(true);
        lookupHashLinks();
        if (m_torrent) m_host->backend()->reannounce(m_torrentId);
        openMoreSources();
        schedule();
    }
    updateStatus();
    persist(true);
}

void Download::cancel(bool deleteData)
{
    m_active = false;
    if (m_verifyJob) m_verifyJob->stop();   // [ver-1]
    m_verify.running = false;
    dropPreview();   // [dl-1]
    closeAllSources(QStringLiteral("cancelled"));
    stopFindSources();
    if (m_torrent) {
        m_torrent->releaseAll();
        // [del-611] libtorrent never deletes a user's file (it would take the files without stamps or claims): every delete
        // of a download's data goes through the engine's disposer
        m_host->backend()->removeTorrent(m_torrentId, false);
    }
    if (!m_promoteTorrent.isEmpty() && m_host->backend()) m_host->backend()->removeTorrent(m_promoteTorrent, false);
    if (m_part) {
        if (deleteData && !isFinished()) m_part->removeFile();
        else m_part->abandon();
    } else if (deleteData && !isFinished()) {
        QFile::remove(partPath());
    }
    dropPreview();   // [dl-1] again: on Windows the link goes only once the part file is closed
}

// ============================================================================ [ui-j] removal

namespace {
bool onDisk(const QString &p)
{
    const QFileInfo fi(p);
    return fi.exists() || fi.isSymLink();
}
bool padPath(const QString &p)
{
    return p.startsWith(QLatin1String(".pad/")) || p.contains(QLatin1String("/.pad/"));
}

// [ui-j] [own-612] which files of a torrent are on the disk now (TorrentFile::path, pad files left out) and whether its
// top folder is: the record of what a download did not make, taken before libtorrent or a promotion can write
struct OnDiskNow {
    QStringList files;
    bool top = false;
};
OnDiskNow onDiskNow(const TorrentSnapshot &sn)
{
    OnDiskNow out;
    const QDir dir(sn.savePath);
    QString top;
    for (const TorrentFile &f : sn.files) {
        const QString rel = QDir::fromNativeSeparators(f.path);   // [del-1] libtorrent writes backslashes on Windows
        if (TorrentStore::padPath(f.path) || padPath(rel)) continue;
        if (top.isEmpty() && rel.contains(QLatin1Char('/'))) top = rel.section(QLatin1Char('/'), 0, 0);
        if (onDisk(dir.filePath(rel))) out.files << f.path;
    }
    out.top = !top.isEmpty() && onDisk(dir.filePath(top));
    return out;
}
} // namespace

// [load-604] the files of the running torrent as offeredNetworks() looks them up, made again when its folder or a path
// of its list changes (a sum of the paths: far less work than making them)
QStringList Download::liveTorrentPaths() const
{
    const TorrentSnapshot &sn = m_torrent->snap();
    size_t sum = 0;
    for (const TorrentFile &f : sn.files) sum = qHashMulti(sum, f.path);
    const QString key = sn.savePath + QLatin1Char('\n') + QString::number(sn.files.size()) + QLatin1Char('\n') + QString::number(sum);
    if (key == m_livePathsKey && !sn.renaming) return m_livePaths;
    QStringList out;
    out.reserve(sn.files.size());
    for (int i = 0; i < sn.files.size(); ++i)
        if (!m_torrent->isPadFile(i)) out << QFileInfo(QDir(sn.savePath).filePath(sn.files.at(i).path)).absoluteFilePath();
    if (sn.renaming) return out;   // names on the way: not kept
    m_livePaths = out;
    m_livePathsKey = key;
    return out;
}

// [iss-47] #47: a torrent of several files that finished before this start has no store, and its record names only
// its folder: without this its Network column knew no file of it and said BitTorrent only. The same files as with a
// store (every file but the pad files). Asked every 2.5 s (checkOffered), so the list is kept; what can change its
// files' paths is in the key, and a rename, a move or new metadata clear it as well.
QStringList Download::finishedTorrentPaths() const
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty()) return {};
    QString key = m_torrentId + QLatin1Char('\n') + m_rec.savePath + QLatin1Char('\n') + m_rec.saveDir + QLatin1Char('\n');
    for (auto it = m_fileNames.cbegin(); it != m_fileNames.cend(); ++it) key += QLatin1Char('\n') + QString::number(it.key()) + QLatin1Char('=') + it.value();
    if (key == m_offerKey) return m_offerPaths;
    const TorrentSnapshot sn = be->snapshot(m_torrentId);
    if (sn.id.isEmpty() || !sn.hasMetadata || sn.renaming) return {};   // not known (yet): asked again at the next check
    QStringList out;
    for (const TorrentFile &f : sn.files)
        if (!padPath(QDir::fromNativeSeparators(f.path))) out << QFileInfo(QDir(sn.savePath).filePath(f.path)).absoluteFilePath();
    m_offerPaths = out;
    m_offerKey = key;
    return out;
}

// [i2p-1] A new "only" torrent whose files were in its folder already, at the first look at its metadata: they did not
// come over I2P (removed earlier keeping them, or left by a download on the normal network), and a swarm that saw them
// there at once could tie it to where they came from. It stops with a word why: added with its metadata it has not run
// yet; a magnet link got its metadata while running, and the hidden session did not check its files then
// (bt::Record::takeNothing). True when it stopped.
bool Download::foreignDataStops()
{
    if (!m_torrent || m_ownKnown) return false;
    m_torrent->refresh();
    noteOwnership(m_torrent->snap());
    if (!hidden() || m_preexisting.isEmpty() || isFinished()) return false;
    qCWarning(lcEngine) << m_rec.id << "only over I2P, and its files were on the disk before it: stopped";
    setError(MX_TT("its files were in its folder already, and they did not come over I2P: started, it may take them up, and the "
                            "others in the torrent would see them at once. Move them away, or remove it and add it again into another folder"), true);
    return true;
}

void Download::noteOwnership(const TorrentSnapshot &sn)
{
    if (m_ownKnown || !sn.hasMetadata || sn.savePath.isEmpty()) return;
    m_ownKnown = true;
    const OnDiskNow now = onDiskNow(sn);   // [own-612] the same look as a promotion's (TorrentStore::isPadFile = padPath)
    m_preexisting << now.files;
    m_topExisted = now.top;
    if (!m_preexisting.isEmpty() || m_topExisted)
        qCInfo(lcEngine) << m_rec.id << "files on the disk before this download (kept on delete):" << m_preexisting.size()
                         << (m_topExisted ? "and its folder" : "");
    m_dirtyBlob = true;
}

namespace {
// [own2-612] a piece the torrent has that lies wholly inside the file: written while the file was wanted (a piece of a
// file libtorrent does not want is never asked for; the edge of one is in its .parts file)
bool holdsWholePiece(const TorrentSnapshot &sn, const TorrentFile &f)
{
    const qint64 L = sn.pieceLength;
    if (L <= 0 || f.size < L) return false;
    for (qint64 p = (f.offset + L - 1) / L; (p + 1) * L <= f.offset + f.size && p < sn.have.size(); ++p)
        if (sn.have.testBit(int(p))) return true;
    return false;
}
} // namespace

// [del-1] what a delete needs, without a look at the disk (engine/disposer.h): the disk is looked at by it when the files
// are free (listDisk). Paths with '/' between folders: libtorrent writes backslashes on Windows
DiskPlan Download::diskPlan(bool forDelete) const
{
    DiskPlan pl;
    pl.finished = isFinished();
    pl.total = m_rec.size;
    TorrentBackend *be = m_host->backend();
    const bool hasPart = m_part || !m_partPath.isEmpty() || (!isFinished() && onDisk(partPath()));
    const bool torrent = m_torrent || (!hasPart && !m_torrentId.isEmpty());
    if (torrent) {
        pl.kind = DiskPlan::Kind::Torrent;
        TorrentSnapshot sn;
        if (m_torrent && forDelete) m_torrent->refresh();   // [ask-612] the session's names now, not the store's last tick
        if (m_torrent) sn = m_torrent->snap();
        else if (be && be->torrents().contains(m_torrentId)) sn = be->snapshot(m_torrentId);
        QString save = sn.savePath;
        const auto add = [&pl](const QString &path, qint64 done) {
            pl.files << QDir::fromNativeSeparators(path);
            pl.done << done;
        };
        // [own2-612] a delete: which files hold what this download wrote. What it wrote goes (as before); a file of which it
        // can show no byte stays unless the look proves it its own (DiskPlan::unproven): the identity libtorrent's file
        // got (the backend's origin), made after this plan while the torrent may still write, an empty one of 0 bytes, or
        // one of a file it wanted that holds only zeros and has its size (made by libtorrent, nothing written yet)
        const bool proofs = forDelete && m_ownKnown;
        TorrentBackend::FileOrigins fo;
        if (proofs && sn.hasMetadata && be && !m_torrentId.isEmpty() && be->torrents().contains(m_torrentId)) fo = be->fileOrigins(m_torrentId);
        QSet<QString> known;   // made by it or there before: decided by those
        if (proofs) {
            for (const QString &p : std::as_const(m_made)) known << p << QDir::fromNativeSeparators(p);
            for (const QString &p : std::as_const(m_preexisting)) known << p << QDir::fromNativeSeparators(p);
        }
        const auto unproven = [&](const QString &path, const QVariantMap &how) {
            const QString rel = QDir::fromNativeSeparators(path);
            if (!known.contains(path) && !known.contains(rel)) pl.unproven.insert(rel, how);
        };
        if (proofs) pl.takenMs = QDateTime::currentMSecsSinceEpoch();
        // [ask-612] the files it wanted were given to the session a moment ago (its names were held): libtorrent may make
        // them although the snapshot does not show their priorities yet
        const QList<int> givenNow = proofs && m_existWantGiven && !askHolds() ? wantedNow() : QList<int>();
        if (sn.hasMetadata) {
            for (int i = 0; i < sn.files.size(); ++i) {
                const TorrentFile &f = sn.files.at(i);
                if ((m_torrent && m_torrent->isPadFile(i)) || padPath(QDir::fromNativeSeparators(f.path))) continue;
                add(f.path, f.done);
                if (!proofs) continue;
                // ever wanted (a row without the note: every file); wanted now: libtorrent writes into the file itself
                const bool ever = !m_everKnown || m_everAll || m_everWanted.contains(i);
                const bool now = f.priority > 0 || givenNow.contains(i);
                const qint64 written = fo.known && i < fo.written.size() ? fo.written.at(i) : 0;
                if (ever && (now ? f.done > 0 || written > 0 : holdsWholePiece(sn, f))) continue;
                QVariantMap how{{QStringLiteral("index"), i}};   // (engine::applyLeftWord)
                if (fo.origins.contains(i)) how.insert(QStringLiteral("origin"), fo.origins.value(i));
                if (ever && now) how.insert(QStringLiteral("after"), true);
                if (ever) how.insert(QStringLiteral("zeros"), f.size);   // libtorrent's file before its first block
                if (f.size == 0) how.insert(QStringLiteral("empty"), true);
                unproven(f.path, how);
            }
        } else if (m_rec.isBundle && !m_rec.files.isEmpty()) {
            for (const BundleFile &b : m_rec.files) {
                add(b.path, b.done);
                if (proofs && b.done <= 0) unproven(b.path, {});   // [own2-612] no metadata: nothing written now
            }
        } else if (!m_rec.savePath.isEmpty()) {
            add(QFileInfo(m_rec.savePath).fileName(), isFinished() ? m_rec.size : m_rec.done);
            if (proofs && !isFinished() && m_rec.done <= 0) unproven(QFileInfo(m_rec.savePath).fileName(), {});   // [own2-612]
            save = QFileInfo(m_rec.savePath).absolutePath();
        }
        if (save.isEmpty()) save = m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir;
        pl.save = QDir::cleanPath(QDir(QDir::fromNativeSeparators(save)).absolutePath());   // [del2] clean: checked below
        for (const QString &p : m_preexisting) pl.preexisting << QDir::fromNativeSeparators(p);
        pl.ownKnown = m_ownKnown;
        pl.topExisted = m_topExisted;
        if (!m_torrentId.isEmpty()) pl.parts = QDir(pl.save).absoluteFilePath(QLatin1Char('.') + m_torrentId + QStringLiteral(".parts"));
    } else if (isFinished()) {
        pl.kind = DiskPlan::Kind::Finished;
        pl.path = m_rec.savePath.isEmpty() ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(m_rec.savePath));   // [del2]
        pl.adopted = m_notOwned || m_rec.statusText.contains(QLatin1String("already in your library"));
        pl.size = m_rec.size;
    } else {
        pl.kind = DiskPlan::Kind::Partial;
        pl.path = m_part ? m_part->path() : partPath();
        if (!pl.path.isEmpty()) pl.path = QDir::cleanPath(QDir::fromNativeSeparators(pl.path));   // [del2]
        pl.held = m_part ? m_part->written().total() : m_restoreHeld.total();   // [safe-1] in the file now
        pl.recDone = m_rec.done;
        pl.ownPart = ownPartFile(pl.path);
    }
    // what the delete may remove: hidden from the library until it is gone (its folder, when the download made it)
    if (pl.kind == DiskPlan::Kind::Torrent) {
        const QDir dir(pl.save);
        const QString top = pl.files.isEmpty() || !pl.files.first().contains(QLatin1Char('/')) ? QString() : pl.files.first().section(QLatin1Char('/'), 0, 0);
        if (!top.isEmpty() && pl.ownKnown && !pl.topExisted) {
            pl.busy << QDir::cleanPath(dir.absoluteFilePath(top));
        } else {
            const QSet<QString> pre(pl.preexisting.cbegin(), pl.preexisting.cend());
            for (const QString &f : std::as_const(pl.files))
                if (pl.ownKnown && !pre.contains(f)) pl.busy << QDir::cleanPath(dir.absoluteFilePath(f));
        }
        if (!pl.parts.isEmpty()) pl.busy << pl.parts;
    } else if (!pl.path.isEmpty() && !pl.adopted) {
        pl.busy << pl.path;
    }
    return pl;
}

DownloadDiskInfo Download::diskInfo(QStringList *pruneDirs) const
{
    const DiskPlan pl = diskPlan(true);
    DownloadDiskInfo di = listDisk(pl, pruneDirs);
    if (!di.kept.isEmpty())
        di.keptWhy = keptWhy(pl, di.kept);
    return di;
}

QString Download::keptWhy(const DiskPlan &pl, const QStringList &kept)
{
    switch (pl.kind) {
    case DiskPlan::Kind::Torrent: {
        if (!pl.ownKnown) return MX_TR("OctoMX cannot tell whether this download created it");
        // [own2-612] a file nothing proves its own stays for that reason; both kinds kept: both reasons
        bool before = kept.isEmpty() || pl.unproven.isEmpty(), unknown = false;
        if (!before) {
            const QDir dir(pl.save);
            for (const QString &k : kept)
                (pl.unproven.contains(QDir::fromNativeSeparators(dir.relativeFilePath(k))) ? unknown : before) = true;
        }
        const QString b = MX_TR("it was on the disk before this download started"), u = MX_TR("OctoMX cannot tell whether this download created it");
        return before && unknown ? b + QStringLiteral("; ") + u : unknown ? u : b;
    }
    case DiskPlan::Kind::Finished:
        return pl.adopted ? MX_TR("it was in your library before this download")
                          : MX_TR("it is not the file this download finished (its size changed)");
    default:
        return QString();
    }
}

// [api-2]
void Download::removeAfterMove(std::function<void()> then, FileRemoval mode, bool keepIfFinished)
{
    m_afterMove = std::move(then);
    m_removeMode = int(mode);
    m_removeKeepIfFinished = keepIfFinished;
    setState(TransferState::Verifying, removalStatusText());
    persist(true);   // stored at once: a quit before the move ends does not lose it
}

bool Download::pendingRemoval(FileRemoval *mode, bool *keepIfFinished) const
{
    if (m_removeMode < 0) return false;
    if (mode) *mode = FileRemoval(m_removeMode);
    if (keepIfFinished) *keepIfFinished = m_removeKeepIfFinished;
    return true;
}

void Download::cancelFinalCheck(int waitMs)
{
    m_removing = true;
    if (m_part) {
        m_part->abandon();        // the check polls the cancel flag (and writes not started yet are dropped: unclaimed)
        m_part->drain(waitMs);
    }
    m_completing = false;
    m_finishPhase = Finishing::None;
    qCInfo(lcEngine) << m_rec.id << "removed during its final check: the check is cancelled, it is removed as a partial download";
}

void Download::stopFinishing()
{
    m_removing = true;
    m_completing = false;
    m_moveRetries = 0;
    m_finishPhase = Finishing::None;
}

void Download::stopForRemoval(bool keepData, bool torrentStays)
{
    m_active = false;
    if (m_verifyJob) m_verifyJob->stop();   // [ver-1]
    m_verify.running = false;
    dropPreview();
    closeAllSources(QStringLiteral("cancelled"));   // the uploaders learn that the user removed the download
    stopFindSources();
    TorrentBackend *be = m_host->backend();
    if (m_torrent) m_torrent->releaseAll();
    if (be && !torrentStays && !m_torrentId.isEmpty() && be->torrents().contains(m_torrentId)) be->removeTorrent(m_torrentId, false);
    if (be && !m_promoteTorrent.isEmpty() && m_promoteTorrent != (torrentStays ? m_torrentId : QString())) be->removeTorrent(m_promoteTorrent, false);
    if (m_part) {
        if (keepData) {
            m_part->syncNow(60000);   // [safe-1] what is held reaches the disk, synced, then the kept record
            m_restoreHeld = m_part->persistable();
            m_restoreVerified = m_part->persistableVerified();
        }
        m_part->close();
    }
    dropPreview();   // again: on Windows the link goes only once the part file is closed
    // [up-615] the engine deletes its record next and the object a turn of the event loop later: what was posted before
    // (a slice of torrentBack, a look again) takes nothing in and saves nothing, or the removed row is back after a restart
    m_removing = true;
    m_removed = true;
}

void Download::setPriority(int p)
{
    m_rec.priority = qBound(-1, p, 1);
    if (m_torrent) m_host->backend()->setTorrentPriority(m_torrentId, m_rec.priority);
    persist(true);
    markDirty(true);
}

void Download::setWantedFiles(const QList<int> &idxIn)
{
    if (takeChoice(idxIn)) return;   // [ask-files] the user's choice of the files of a download that waits for it
    // [bundle-1] an empty list is every file (Select Files with all ticked): the backend is given them one by one (an
    // empty list there wants nothing)
    QList<int> idx = idxIn;
    if (idx.isEmpty() && m_torrent && m_torrent->hasMetadata()) {
        for (int i = 0; i < m_torrent->snap().files.size(); ++i)
            if (!m_torrent->isPadFile(i)) idx << i;
    } else if (idx.isEmpty() && !m_torrentId.isEmpty() && m_host->backend()) {
        // [after-files] a finished row of an earlier session has no store: its torrent's files from the backend
        const TorrentSnapshot sn = m_host->backend()->snapshot(m_torrentId);
        for (int i = 0; sn.hasMetadata && i < sn.files.size(); ++i)
            if (!padPath(QDir::fromNativeSeparators(sn.files.at(i).path))) idx << i;
    }
    // [bundle-1] files it does not want yet (Select Files, Other Files Of This Torrent...): it widens first (one file of
    // the torrent becomes the torrent's row, a finished one downloads again); then what was unticked goes
    QList<int> more;
    for (int i : std::as_const(idx))
        if (!wantedNow().contains(i)) more << i;
    if (!more.isEmpty() && canWiden()) {
        widen(more, {});
        QList<int> want = idx;
        std::sort(want.begin(), want.end());
        if (wantedNow() == want) return;
    }
    m_rec.wantedFiles = idxIn.isEmpty() ? QList<int>() : idx;
    for (BundleFile &f : m_rec.files) f.wanted = idxIn.isEmpty() || idx.contains(f.index);   // [int-604] what Select Files ticks before the torrent is in the session
    if (m_torrent) {
        noteEverWanted(idx);   // [after2]
        m_host->backend()->setWantedFiles(m_torrentId, idx);
        // [frag-611] what was unticked goes while it downloads: 2 s after the last change, at most once in 30 s
        if (!isFinished() && m_host->tuning().dropUnwanted && m_host->tuning().dropWhileRunning && !idxIn.isEmpty())
            m_dropRunAt = qMax(nowMs() + 2000, m_dropRunLast > 0 ? m_dropRunLast + 30000 : 0);
    }
    persist(true);
    markDirty(true);
}

// ============================================================================ [bundle-1] more of its torrent

namespace {
QString slashed(QString p) { return p.replace(QLatin1Char('\\'), QLatin1Char('/')); }
} // namespace

bool Download::canWiden() const
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty() || hidden() || streamRestricts() || askHolds()) return false;   // [ask-files] it asks
    if (m_promoting || !m_promoteTorrent.isEmpty() || m_completing || m_removing || m_verify.running || m_restartPending
        || !m_movingTo.isEmpty() || isRenaming())
        return false;
    if (!be->torrents().contains(m_torrentId)) return false;
    const TorrentSnapshot sn = m_torrent ? m_torrent->snap() : be->snapshot(m_torrentId);
    return sn.hasMetadata && sn.files.size() > 1;
}

// [part-612] a file the row wants that the session's torrent does not want: a tick libtorrent did not take (6.11: its part
// file read short, "file too short"; the torrent kept its earlier priorities in its resume data, and after a restart
// nothing gave the tick again). Given again before the torrent runs; nothing is unticked here (a file the torrent wants
// beside the row's stays wanted)
void Download::wishGivenAgain(TorrentBackend *be, const QString &id)
{
    const TorrentSnapshot sn = be->snapshot(id);
    if (!sn.hasMetadata || sn.files.isEmpty()) return;
    QList<int> want = wantedNow(), missing;
    for (int i : std::as_const(want))
        if (i < sn.files.size() && sn.files.at(i).priority <= 0 && !padPath(slashed(sn.files.at(i).path))) missing << i;
    if (missing.isEmpty()) return;
    for (int i = 0; i < sn.files.size(); ++i)
        if (sn.files.at(i).priority > 0 && !want.contains(i)) want << i;
    std::sort(want.begin(), want.end());
    qCInfo(lcEngine) << m_rec.id << "the torrent" << id.left(8) << "does not want the files" << missing
                     << "that the row wants (a choice it did not take): given again";
    be->setWantedFiles(id, want);
}

QList<int> Download::wantedNow() const
{
    TorrentBackend *be = m_host->backend();
    QList<int> real;
    if (be && !m_torrentId.isEmpty()) {
        const TorrentSnapshot sn = m_torrent ? m_torrent->snap() : be->snapshot(m_torrentId);
        for (int i = 0; i < sn.files.size(); ++i)
            if (!padPath(slashed(sn.files.at(i).path))) real << i;
    }
    QList<int> out;
    if (!m_rec.wantedFiles.isEmpty()) {
        for (int i : m_rec.wantedFiles)
            if (i >= 0 && (real.isEmpty() || real.contains(i)) && !out.contains(i)) out << i;
    } else if (!m_rec.isBundle && m_rec.hashes.btFileIndex >= 0) {
        out << m_rec.hashes.btFileIndex;
    } else {
        out = real;
    }
    std::sort(out.begin(), out.end());
    return out;
}

QList<int> Download::missingFiles(const QList<int> &want) const
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty()) return {};
    const TorrentSnapshot sn = m_torrent ? m_torrent->snap() : be->snapshot(m_torrentId);
    QList<int> asked = want;
    if (asked.isEmpty())
        for (int i = 0; i < sn.files.size(); ++i) asked << i;
    const QList<int> now = wantedNow();
    QList<int> out;
    for (int i : std::as_const(asked))
        if (i >= 0 && i < sn.files.size() && !padPath(slashed(sn.files.at(i).path)) && !now.contains(i) && !out.contains(i)) out << i;
    std::sort(out.begin(), out.end());
    return out;
}

int Download::torrentFileIndex(const QString &bundlePath) const
{
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty() || bundlePath.isEmpty()) return -1;
    const TorrentSnapshot sn = m_torrent ? m_torrent->snap() : be->snapshot(m_torrentId);
    const QString bp = slashed(bundlePath);
    for (int i = 0; i < sn.files.size(); ++i) {
        const QString p = slashed(sn.files.at(i).path);
        if (p == bp || p.endsWith(QLatin1Char('/') + bp) || bp.endsWith(QLatin1Char('/') + p)) return i;
    }
    return -1;
}

bool Download::widen(const QList<int> &add, const QList<SearchSource> &sources)
{
    TorrentBackend *be = m_host->backend();
    if (!canWiden()) return false;
    const TorrentSnapshot sn = m_torrent ? m_torrent->snap() : be->snapshot(m_torrentId);
    const QList<int> fresh = missingFiles(add);
    const QList<int> before = wantedNow();
    QList<int> all = before;
    for (int i : fresh) all << i;
    std::sort(all.begin(), all.end());
    QList<int> real;
    for (int i = 0; i < sn.files.size(); ++i)
        if (!padPath(slashed(sn.files.at(i).path))) real << i;
    if (!fresh.isEmpty()) {
        const bool wasFinished = isFinished();
        qCInfo(lcEngine) << m_rec.id << "wants more of its torrent" << m_torrentId.left(8) << ": files" << before << "+" << fresh
                         << (wasFinished ? "(it was complete)" : "");
        // the files it has complete stay shared while the rest downloads; nothing of them is fetched again (the backend
        // keeps their pieces)
        m_widenKept.clear();
        for (int i : before)
            if (i < sn.files.size() && sn.files.at(i).size > 0 && sn.files.at(i).done >= sn.files.at(i).size) m_widenKept << i;
        if (!m_rec.isBundle) {
            // one file of the torrent becomes the torrent's row: the sources of the other networks serve that file
            // (found there by its own hashes), the identity is the torrent
            const int idx = before.value(0, m_rec.hashes.btFileIndex);
            FileHashes file = m_rec.hashes;
            file.btih.clear();
            file.btFileIndex = -1;
            QList<SearchSource> changed;
            if (idx >= 0 && idx < sn.files.size()) {
                for (auto &s : m_slots) {
                    if (s->desc.net == Net::BitTorrent) continue;
                    if (!s->desc.extra.contains(QStringLiteral("bundlePath"))) {
                        s->desc.extra.insert(QStringLiteral("bundlePath"), slashed(sn.files.at(idx).path));
                        s->desc.extra.insert(QStringLiteral("size"), sn.files.at(idx).size);
                    }
                    if (!file.isEmpty() && !s->desc.extra.contains(QStringLiteral("hashes")))
                        s->desc.extra.insert(QStringLiteral("hashes"), file.toVariant());
                    changed << s->desc;
                }
            }
            if (!changed.isEmpty() && recordDao()) recordDao()->addSources(m_rec.id, changed);
            m_rec.hashes = FileHashes();
            m_rec.hashes.btih = hash::fromHex(m_torrentId);
            m_hinted = FileHashes();
            m_rec.isBundle = true;
            m_rec.files.clear();
        }
        m_rec.wantedFiles = all.size() == real.size() ? QList<int>() : all;
        m_rec.savePath.clear();   // the torrent's folder (onTorrentMetadata)
        noteEverWanted(all);   // [after2]
        be->setWantedFiles(m_torrentId, all);
        if (wasFinished) {
            m_completionNote.clear();
            m_rec.completed = QDateTime();
            m_finishedBefore = false;
            if (m_sharePaused) {   // [iss-5] its seeding was paused: it downloads now
                m_sharePaused = false;
                if (!be->setSeedingPaused(m_torrentId, false)) be->resumeTorrent(m_torrentId);
            }
            setState(TransferState::Queued, transferStateTyped(TransferState::Queued));
        }
        if (m_torrent) {
            m_torrent->refresh();
            onTorrentMetadata();   // the torrent's name, size, files and folder
        } else {
            const QString top = sn.files.isEmpty() ? sn.name : slashed(sn.files.first().path).section(QLatin1Char('/'), 0, 0);
            m_rec.savePath = QDir(sn.savePath).filePath(top.isEmpty() ? sn.name : top);
            if (!sn.name.isEmpty()) m_rec.name = sn.name;
        }
        m_host->sharingChanged();
    }
    if (!sources.isEmpty()) addSources(sources, nullptr, true);
    persist(true);
    markDirty(true);
    emit needsSchedule();
    return true;
}

void Download::beginShutdown()
{
    m_quitting = true;
    // [ver-1] a check that runs now leaves everything as it was stored (what it found so far is
    // persisted already; a finished file's record stays finished)
    if (m_verifyJob) m_verifyJob->stop();
    for (auto &s : m_slots) {
        if (s->rs) {
            QObject::disconnect(s->rs, nullptr, this, nullptr);
            s->rs->setCloseReason(QStringLiteral("quit"), QString());   // [up-1]
            s->rs->close();
            s->rs->deleteLater();
            s->rs = nullptr;
            s->reqs.clear();
        }
    }
    if (m_torrent) m_torrent->releaseAll();
    stopFindSources();
    if (m_part) {
        // a final check or a copy to the target folder is not waited for: it runs again at the next
        // start (the copy is never seen half done, PartStore::moveTo)
        if (m_completing) m_part->abandon();
        m_part->flushToDisk();
    }
}

bool Download::shutdown(int waitMs)
{
    beginShutdown();
    const bool saved = !m_part || m_part->syncNow(qMax(0, waitMs));
    persist(true);
    return saved;
}

qint64 Download::unsavedBytes() const
{
    return m_part ? m_part->unsyncedBytes() : 0;   // held, not synced yet: queued writes included
}

void Download::setCheckFirst(bool on)
{
    if (m_checkFirst == on) return;
    m_checkFirst = on;
    m_checkFirstSinceMs = on ? nowMs() : 0;
    if (!on) m_checkFirstRun = false;
    if (on) m_suspect = m_part ? m_part->held() : m_restoreHeld;
    qCInfo(lcEngine) << m_rec.id << (on ? "to be checked before its data is trusted (the last session ended unexpectedly)"
                                        : "checked: its data is trusted again");
    markDirty(true);
}

// [small-611] why its files are checked before it runs or is shared: after an unclean stop, or (flush-1) because the
// torrent backend did not say in flushGiveUpMs that it wrote everything (waitFlush): no stop at all then
const char *Download::checkFirstWhy() const
{
    return m_flushChecked ? "check before it is announced (the torrent backend did not say that it wrote everything):"
                          : "check after an unclean stop:";
}

bool Download::startCheckFirst()
{
    if (!m_checkFirst || m_verify.running || m_quitting) return false;
    if (isFinished()) {
        setCheckFirst(false);
        return false;
    }
    QString why;
    if (!canVerify(&why)) {
        // busy for a moment (finishing, a promotion, a move, BitTorrent checking its resume data, the
        // backend still restoring the torrent at start): later; else there is nothing to check
        const bool torrentish = torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId);
        const bool soon = m_completing || m_promoting || !m_movingTo.isEmpty() || m_restartPending
                          || (torrentish && m_rec.done > 0 && nowMs() - m_checkFirstSinceMs < 60000);
        if (soon) return false;
        qCInfo(lcEngine).noquote() << m_rec.id << checkFirstWhy() << "nothing to check (" << why << ")";   // [small-611]
        setCheckFirst(false);
        persist(true);
        m_host->finished(this);   // it may run now
        return false;
    }
    m_checkFirstRun = true;
    qCInfo(lcEngine).noquote() << m_rec.id << checkFirstWhy() << "verifying" << (m_userPaused ? "(paused, stays paused)" : "");   // [small-611]
    if (!startVerify()) {
        m_checkFirstRun = false;
        return false;
    }
    return m_verify.running || !m_checkFirst;
}

void Download::resolveInterruptedMove()
{
    const QString part = partPath();
    QString target, tmp;
    if (!PartStore::readMoveMarker(part, &target, &tmp)) return;
    if (!tmp.isEmpty()) QFile::remove(tmp);   // a copy that did not finish
    const bool partThere = QFileInfo::exists(part);
    const bool arrived = !isFinished() && !target.isEmpty() && QFileInfo(target).isFile() && (m_rec.size <= 0 || QFileInfo(target).size() == m_rec.size);
    if (arrived) {
        // the file reached the target folder (renamed, or copied, synced and renamed) before the stop;
        // only the record did not know yet
        if (partThere) QFile::remove(part);
        qCInfo(lcEngine) << m_rec.id << "the move to the target folder was interrupted after the file arrived: complete at" << userText(target);
        completeAt(target, m_rec.hashes, {}, {}, false);
    } else if (!isFinished()) {
        qCInfo(lcEngine) << m_rec.id << "the move to the target folder was interrupted before the file arrived: it runs again";
    }
    QFile::remove(PartStore::moveMarkerPath(part));
}

void Download::mergeRequest(const DownloadRequest &req)
{
    learnHashes(req.hashes, true, QStringLiteral("joined request"));
    if (m_rec.size <= 0 && req.size > 0) {
        m_rec.size = req.size;
        if (m_part) m_part->setSize(req.size);
    }
    if (m_rec.uri.isEmpty()) m_rec.uri = req.uri;
    addSources(req.sources, nullptr, true);
    persist(true);
    markDirty(true);
}

// ============================================================================ identities

void Download::learnHashes(const FileHashes &moreIn, bool trusted, const QString &why)
{
    const FileHashes more = sanitized(moreIn);
    if (more.isEmpty()) return;
    for (const FileHashes &r : std::as_const(m_rejected))
        if (r.matches(more) && !m_rec.hashes.matches(more)) return;   // proven wrong before
    if (m_rec.hashes.conflicts(more)) {
        qCWarning(lcEngine) << m_rec.id << "rejecting conflicting hashes from" << why;
        return;
    }
    if (!trusted) {
        const FileHashes fresh = newKinds(m_rec.hashes, more);
        if (fresh.isEmpty() || m_hinted.conflicts(fresh)) return;
        const FileHashes before = m_hinted;
        m_hinted.mergeFrom(fresh);
        if (kindCount(before) != kindCount(m_hinted)) {
            qCInfo(lcEngine) << m_rec.id << "hint from" << why << ":" << m_hinted.toVariant().keys();
            markDirty();
            if (m_active) findSources(true);
            // [eng-1] after the current batch of sources: a better torrent of the same batch may still
            // take the hint's place (addBtCandidate)
            if (!fresh.btih.isEmpty()) QTimer::singleShot(0, this, [this] { if (m_promoteTorrent.isEmpty()) considerPromotion(); });
        }
        return;
    }
    const FileHashes fresh = newKinds(m_rec.hashes, more);
    if (fresh.isEmpty()) return;
    m_rec.hashes.mergeFrom(fresh);
    // a hint that became trusted
    FileHashes h2;
    if (!m_hinted.isEmpty()) {
        if (!m_rec.hashes.btih.isEmpty()) m_hinted.btih.clear();
        if (!m_rec.hashes.ed2k.isEmpty()) m_hinted.ed2k.clear();
        if (!m_rec.hashes.sha1.isEmpty()) m_hinted.sha1.clear();
        if (!m_rec.hashes.tth.isEmpty()) m_hinted.tth.clear();
        if (!m_rec.hashes.aich.isEmpty()) m_hinted.aich.clear();
        if (!m_rec.hashes.sha256.isEmpty()) m_hinted.sha256.clear();
        if (!m_rec.hashes.md5.isEmpty()) m_hinted.md5.clear();
        if (!m_rec.hashes.blake3.isEmpty()) m_hinted.blake3.clear();
    }
    qCInfo(lcEngine) << m_rec.id << "learned" << fresh.toVariant().keys() << "from" << why;
    if (m_ed2kProvisional && !fresh.ed2k.isEmpty()) {
        if (fresh.ed2k == m_provisionalRoot) {
            m_ed2kProvisional = false;
            qCInfo(lcEngine) << m_rec.id << "provisional ed2k hash set confirmed by the trusted ed2k hash";
        } else {
            dropProvisionalSet(QStringLiteral("its part hash set does not match the trusted ed2k hash"));
        }
    }
    // sources found through these kinds are now trusted
    for (auto &s : m_slots)
        if (!s->trusted && s->claimed.isEmpty() == false && m_rec.hashes.matches(s->claimed) && !m_rec.hashes.conflicts(s->claimed))
            s->trusted = true;
    applyHashSets();
    // [core-5] a tree kept aside for a provisional TTH root that is trusted now
    if (!fresh.tth.isEmpty() && !m_hintTthLeaves.isEmpty()) {
        const QList<QByteArray> leaves = m_hintTthLeaves;
        const qint64 unit = m_hintTthUnit;
        m_hintTthLeaves.clear();
        m_hintTthUnit = 0;
        if (hash::TigerTree::rootFromLevel(leaves) == fresh.tth) learnHashSet(QStringLiteral("tth-leaves"), unit, leaves);
    }
    persist(true);
    markDirty(true);
    if (m_active) findSources(true);
    if (!fresh.btih.isEmpty() && m_part) considerPromotion();
}

// [core-5] After the whole file verified against the trusted kinds: a provisional hint that
// contradicts the real hashes was a lie. Reject it, and ban every source that claimed a hash
// the file does not have (a Gnutella source naming a wrong TTH, ...); the download itself is fine.
void Download::checkClaimsAgainst(const FileHashes &verified)
{
    if (!m_hinted.isEmpty() && m_hinted.conflicts(verified)) {
        qCWarning(lcEngine) << m_rec.id << "provisional hashes proved wrong by the whole-file check:" << m_hinted.toVariant().keys();
        m_rejected << m_hinted;
        m_hinted = FileHashes();
        m_hintTthLeaves.clear();
        m_hintTthUnit = 0;
    }
    for (auto &sp : m_slots) {
        const FileHashes claim = sanitized(FileHashes::fromVariant(sp->desc.extra.value(QStringLiteral("hashes")).toMap()));
        if (!claim.isEmpty() && claim.conflicts(verified))
            ban(sp.get(), MX_TT("claimed hashes the file does not have"));
    }
}

void Download::learnHashSet(const QString &kind, qint64 unit, const QList<QByteArray> &hashes)
{
    if (hashes.isEmpty() || hashes.size() > 2000000) return;
    if (kind == QLatin1String("ed2k-parts")) {
        if ((!m_ed2kParts.isEmpty() && !m_ed2kProvisional) || m_rec.hashes.ed2k.isEmpty() || m_rec.size <= 0) return;
        for (const QByteArray &h : hashes) if (h.size() != 16) return;
        const int full = hash::Ed2kHasher::partCount(m_rec.size), data = hash::Ed2kHasher::dataPartCount(m_rec.size);
        if (hashes.size() != full && hashes.size() != data) {
            qCWarning(lcEngine) << m_rec.id << "ed2k hash set with" << hashes.size() << "entries, expected" << full;
            return;
        }
        if (hash::Ed2kHasher::fileHashFromParts(hashes) != m_rec.hashes.ed2k) {
            qCWarning(lcEngine) << m_rec.id << "ed2k hash set does not match the file hash, ignored";
            return;
        }
        if (!adoptEd2kSet(hashes.mid(0, data), QString(), true)) return;
    } else if (kind == QLatin1String("tth-leaves")) {
        if (m_rec.hashes.tth.isEmpty() && !m_hinted.tth.isEmpty() && m_tthLeaves.isEmpty() && hashes.size() <= 2000000
            && hash::TigerTree::rootFromLevel(hashes) == m_hinted.tth) {
            // [core-5] a tree for a provisional root (e.g. a Gnutella source's THEX): kept aside
            m_hintTthUnit = unit;
            m_hintTthLeaves = hashes;
            qCInfo(lcEngine) << m_rec.id << "TTH tree for the provisional root kept aside:" << hashes.size() << "x" << unit;
            return;
        }
        if (!m_tthLeaves.isEmpty() || m_rec.hashes.tth.isEmpty() || m_rec.size <= 0) return;
        if (unit < 1024 || (unit & (unit - 1)) != 0) return;
        for (const QByteArray &h : hashes) if (h.size() != 24) return;
        const qint64 expect = qMax<qint64>(1, (m_rec.size + unit - 1) / unit);
        if (hashes.size() != expect) return;
        if (hash::TigerTree::rootFromLevel(hashes) != m_rec.hashes.tth) {
            qCWarning(lcEngine) << m_rec.id << "TTH leaves do not match the root, ignored";
            return;
        }
        m_tthUnit = unit;
        m_tthLeaves = hashes;
        qCInfo(lcEngine) << m_rec.id << "trusted TTH level:" << hashes.size() << "x" << unit;
    } else {
        return;   // aich-leaves: not used for verification (the trusted ed2k / TTH sets and the whole-file check cover it)
    }
    applyHashSets();
    if (m_awaitHashSetUntil) m_awaitHashSetUntil = 0;
    if (m_repairWhole && m_part && m_part->scheme() != PartStore::NoUnits) {   // [ver-1] the damage can be located now
        m_awaitSetsUntil = 0;
        m_repairWhole = false;
        qCInfo(lcEngine) << m_rec.id << "block hashes arrived: the damaged parts are found and fetched again";
        setVerifyNote(MX_TT("block hashes arrived: only the damaged parts are downloaded again"), false);
        emit needsSchedule();
    }
    persist(false);
    markDirty();
}

// [engine-3] A set is trusted when it reduces to the trusted ed2k hash. Without a trusted ed2k
// hash it is used provisionally: parts are checked against it (bad data is caught and blamed early),
// sources whose claims are unconfirmed still get nothing, and the final whole-file check against
// the trusted kinds decides: a set that proves wrong bans its sender and is dropped.
bool Download::adoptEd2kSet(const QList<QByteArray> &data, const QString &providerKey, bool trusted)
{
    if (!m_ed2kParts.isEmpty() && m_ed2kParts != data) {
        if (!m_ed2kProvisional) return false;   // keep the trusted one
        dropProvisionalSet(QStringLiteral("a trusted part hash set contradicts it"));
    }
    const bool wasProvisional = m_ed2kProvisional;
    m_ed2kParts = data;
    m_ed2kProvisional = !trusted;
    m_provisionalFailures = 0;           // [up-1]
    m_provisionalCorroborated = false;
    m_provisionalRoot.clear();   // set by the caller for a provisional set
    if (!providerKey.isEmpty() || !trusted) m_ed2kSetProvider = providerKey;
    if (trusted)
        qCInfo(lcEngine).noquote() << m_rec.id << (wasProvisional ? "provisional ed2k hash set confirmed:" : "trusted ed2k hash set:") << data.size()
                                   << (providerKey.isEmpty() ? QStringLiteral("parts") : QStringLiteral("parts from ") + userText(providerKey));
    else
        qCInfo(lcEngine) << m_rec.id << "provisional ed2k hash set:" << data.size() << "parts from" << userText(providerKey)
                         << "(reduces to no trusted hash; checked by the whole-file hashes at the end)";
    return true;
}

void Download::banKey(const QString &key, const QString &why)
{
    if (key.isEmpty()) return;
    if (SourceSlot *s = slotFor(key)) { ban(s, TypedText::either(why)); return; }
    if (m_banned.contains(key)) return;
    m_banned.insert(key);
    qCInfo(lcEngine) << m_rec.id << "banned source" << userText(key) << ":" << why;
    m_dirtyBlob = true;
}

// [up-1] A hash set that proved wrong is dropped, and the source that sent it is never asked to
// judge again, but it is NOT banned for the set: a set is only a claim about the file, the data a
// source sends is checked on its own (a 5.2 node that shared a file it was still downloading sent
// a set computed over the holes of its copy while its bytes were right). Bad data still costs
// strikes and bans as before.
void Download::rejectHashSetOf(const QString &key, const QString &why)
{
    if (key.isEmpty()) return;
    m_badSetFrom.insert(key);
    if (SourceSlot *s = slotFor(key)) s->ignoreHashSets = true;
    qCInfo(lcEngine).noquote() << m_rec.id << "hash sets of" << userText(key) << "are not used any more:" << why << "(the source itself is still used, its data is checked)";
    m_dirtyBlob = true;
}

void Download::dropProvisionalSet(const QString &why)
{
    if (!m_ed2kProvisional) return;
    qCWarning(lcEngine) << m_rec.id << "dropping the provisional ed2k hash set from" << userText(m_ed2kSetProvider) << ":" << why;
    rejectHashSetOf(m_ed2kSetProvider, why);
    m_provisionalFailures = 0;
    m_provisionalCorroborated = false;
    m_deferredBlackBox.clear();
    m_rejected << FileHashes();
    m_rejected.last().ed2k = m_provisionalRoot;
    m_ed2kParts.clear();
    m_ed2kProvisional = false;
    m_provisionalRoot.clear();
    m_ed2kSetProvider.clear();
    if (m_part) m_part->clearUnits();
    m_blackBox.clear();
    m_aichCorruptBytes.clear();   // [aich-616]
    m_aichReclaimed.clear();
    m_aichWrote.clear();   // [aich-616] r3
    m_aichBadBlocks.clear();
    m_aichAvoid.clear();
    m_aichAgain.clear();
    m_isolated.clear();
    m_unitOwner.clear();
    m_failedBy.clear();
    m_struck.clear();   // [aich-616] r4
    m_failsNoVerdict.clear();
    applyHashSets();
    markDirty(true);
}

void Download::onSourceHashSet(SourceSlot *s, const QString &kind, qint64 unit, const QList<QByteArray> &hashes)
{
    if (kind == RangeSource::aichRecoveryKind()) { onAichRecoveryData(s, unit, hashes); return; }   // [aich-616] empty: none
    if (isFinished() || hashes.isEmpty() || hashes.size() > 2000000) return;
    if (kind == QLatin1String("tth-leaves")) {   // only against the trusted TTH root
        learnHashSet(kind, unit, hashes);
        return;
    }
    if (kind != QLatin1String("ed2k-parts") || m_rec.size < PartStore::Ed2kPart || m_rec.isBundle) return;
    // [up-1] a source whose set proved wrong once is not asked to judge again
    if (s->ignoreHashSets || m_badSetFrom.contains(s->key)) return;
    // [up-1] a torrent download is judged by its piece hashes: an eD2k part set adds nothing, and an
    // unconfirmed one could only do harm later (5.2 banned the sender when it was refuted)
    if (m_torrent && !m_part) {
        qCDebug(lcEngine) << m_rec.id << "ed2k part hash set from" << userText(s->key) << "not needed: BitTorrent piece hashes judge this download";
        return;
    }
    for (const QByteArray &h : hashes)
        if (h.size() != 16) { rejectHashSetOf(s->key, QStringLiteral("malformed part hash set")); return; }
    const int full = hash::Ed2kHasher::partCount(m_rec.size), dataParts = hash::Ed2kHasher::dataPartCount(m_rec.size);
    if (hashes.size() != full && hashes.size() != dataParts) { rejectHashSetOf(s->key, QStringLiteral("part hash set of the wrong length")); return; }
    const QByteArray root = hash::Ed2kHasher::fileHashFromParts(hashes);
    const QList<QByteArray> data = hashes.mid(0, dataParts);
    if (!m_rec.hashes.ed2k.isEmpty()) {
        if (root != m_rec.hashes.ed2k) {
            // [up-1] provably wrong and from this source: dropped, never asked again, no ban
            rejectHashSetOf(s->key, QStringLiteral("its part hash set does not match the file's ed2k hash"));
            return;
        }
        if (!m_ed2kParts.isEmpty() && !m_ed2kProvisional) return;   // already have it
        if (!adoptEd2kSet(data, s->key, true)) return;
    } else {
        for (const FileHashes &r : std::as_const(m_rejected))
            if (!r.ed2k.isEmpty() && r.ed2k == root) { rejectHashSetOf(s->key, QStringLiteral("it sent a part hash set proven wrong before")); return; }
        if (!m_ed2kParts.isEmpty()) {
            if (data != m_ed2kParts)
                qCWarning(lcEngine) << m_rec.id << userText(s->key) << "sent a part hash set that differs from the provisional one of" << userText(m_ed2kSetProvider);
            return;
        }
        if (!adoptEd2kSet(data, s->key, false)) return;
        m_provisionalRoot = root;
    }
    applyHashSets();
    if (m_awaitHashSetUntil) m_awaitHashSetUntil = 0;
    if (m_repairWhole && m_part && m_part->scheme() != PartStore::NoUnits) {   // [ver-1]
        m_awaitSetsUntil = 0;
        m_repairWhole = false;
        qCInfo(lcEngine) << m_rec.id << "block hashes arrived from" << userText(s->key) << ": the damaged parts are found and fetched again";
        setVerifyNote(MX_TT("block hashes arrived: only the damaged parts are downloaded again"), false);
    }
    persist(false);
    markDirty();
    emit needsSchedule();
}

// [engine-3] Corruption black box (the idea of eMule's CCorruptionBlackBox): when a unit with
// several contributors fails, remember a SHA-1 of every byte range each of them delivered. When
// the unit later verifies, the same ranges are hashed again from the good data: a contributor
// whose ranges differ provably sent bad bytes (banned at once), one whose ranges match is innocent
// (its strike is forgiven).
void Download::recordBlackBox(qint64 s, qint64 e, const QList<SourceSlot *> &contributors)
{
    QList<BlackBoxEntry> entries;
    QList<Range> all;
    for (SourceSlot *c : contributors) {
        BlackBoxEntry be;
        be.key = c->key;
        const RangeSet part = c->contributed.intersected(s, e);
        for (const Range &r : part.ranges()) be.ranges << r;
        if (be.ranges.isEmpty() || be.ranges.size() > 4096) continue;
        all << be.ranges;
        entries << be;
    }
    if (entries.isEmpty()) return;
    QPointer<Download> self(this);
    m_part->sha1Ranges(all, [self, s, entries](const QList<QByteArray> &hashes) mutable {
        if (!self || hashes.size() < 1) return;
        int i = 0;
        for (BlackBoxEntry &be : entries)
            for (int k = 0; k < be.ranges.size(); ++k) be.sha1 << hashes.value(i++);
        self->m_blackBox[s] << entries;   // a repeated failure adds to what earlier attempts recorded
    });
}

void Download::checkBlackBox(qint64 s, const QSet<QString> &struck)
{
    const QList<BlackBoxEntry> entries = m_blackBox.take(s);
    QList<Range> all;
    for (const BlackBoxEntry &be : entries) all << be.ranges;
    if (all.isEmpty() || !m_part) return;
    QPointer<Download> self(this);
    m_part->sha1Ranges(all, [self, entries, struck, s](const QList<QByteArray> &good) {
        if (!self) return;
        int i = 0;
        QSet<QString> done, proven;
        for (const BlackBoxEntry &be : entries) {
            qint64 badBytes = 0, goodBytes = 0;
            for (int k = 0; k < be.ranges.size(); ++k, ++i) {
                const qint64 len = be.ranges[k].second - be.ranges[k].first;
                if (be.sha1.value(k).isEmpty() || good.value(i).isEmpty() || be.sha1.value(k) != good.value(i)) badBytes += len;
                else goodBytes += len;
            }
            SourceSlot *src = self->slotFor(be.key);
            if (be.perBlock && badBytes > 0) {
                // [aich-616] judged block by block (refineBlackBox): eMule's rule (CorruptionBlackBox.cpp:33, :351, :365):
                // banned when its bad bytes, each bad range counted as at least one 184 320-byte block, are more than
                // 32% of its bad and right bytes in the file. Its strike for the part stays
                qint64 counted = 0;
                for (int k = 0; k < be.ranges.size(); ++k) {
                    const int at = i - int(be.ranges.size()) + k;
                    if (be.sha1.value(k).isEmpty() || good.value(at).isEmpty() || be.sha1.value(k) != good.value(at))
                        counted += qMax<qint64>(be.ranges[k].second - be.ranges[k].first, hash::AichHasher::BlockSize);
                }
                const qint64 corrupt = (self->m_aichCorruptBytes[be.key] += counted);
                const qint64 right = goodBytes + (src ? src->verifiedBytes : 0);
                done.insert(be.key);
                qCInfo(lcEngine) << self->m_rec.id << "black box: unit" << s << ":" << userText(be.key) << "had sent" << badBytes
                                 << "bad bytes of" << badBytes + goodBytes << "(counted" << corrupt << "bad of" << corrupt + right << "in the file)";
                if (corrupt * 100 > 32 * (corrupt + right))
                    self->banKey(be.key, MX_TR("File Mismatch: proven to have sent corrupt data"));
                else if (src && !struck.contains(be.key) && !proven.contains(be.key))
                    self->strike(src, MX_TT("File Mismatch (002/004)"));   // [aich-616] r4 the strike on proof (none at the failure)
                proven.insert(be.key);
                continue;
            }
            if (done.contains(be.key) && badBytes == 0) continue;   // judged (and forgiven) already
            done.insert(be.key);
            if (badBytes > 0) {
                qCInfo(lcEngine) << self->m_rec.id << "black box: unit" << s << ":" << userText(be.key) << "had sent" << badBytes << "bad bytes";
                self->banKey(be.key, MX_TR("File Mismatch: proven to have sent corrupt data"));
            } else if (src && struck.contains(be.key) && src->strikes > 0 && !src->banned) {
                --src->strikes;   // its bytes were right: forgive
                self->m_strikes.insert(src->key, src->strikes);
                qCInfo(lcEngine) << self->m_rec.id << "black box: unit" << s << ":" << userText(be.key) << "was innocent";
            }
        }
        self->m_dirtyBlob = true;
    });
}

// ============================================================================ [aich-616] AICH recovery
// A 9 728 000-byte eD2k part failed its MD4 check (onUnitFailed: the bytes are dropped, the senders struck as before).
// With an AICH root the download trusts (m_rec.hashes.aich: a link's h=, or the eD2k plugin's 6.15 trust rule) the
// part's unit is frozen in the store (not fetched, not written), an eD2k source that said that root is asked for the
// part's recovery data (OP_AICHREQUEST), the data is checked against the trusted root (AichHasher::
// blocksFromRecoveryData), every 184 320-byte block of the part is read from the disk and compared with its proven
// hash, and the blocks that match are held again (PartStore::reclaim) while the others are fetched again from any
// network. The part is then checked by its MD4 part hash as any part: AICH never marks anything verified, it only
// spares fetching proven blocks again. Without a trusted root, a source to ask, or data the root proves: the part is
// fetched whole again, as before. The rules taken from eMule 0.50a (PartFile.cpp:6086 RequestAICHRecovery, :6160
// AICHRecoveryDataAvailable, DownloadClient.cpp:2331 ProcessAICHAnswer, SHAHashSet.cpp:1073 ClientAICHRequestFailed):
// only with a trusted root; not for a file or part of at most one block; one ask per part at a time, to a random source
// that supports AICH and said that root; a failed ask (none, not proven, gone) is asked of another; a source whose data
// is not proven is not asked again; proven block hashes are used again for the same part; all blocks proven but the
// MD4 still bad: the root and the part hashes disagree, no recovery any more; no source that said the root: given up
// at once (PartFile.cpp:6126). Bounded here: at most aichMaxAsks asks and aichAnswerMs for an answer per part; while
// the download runs, aichConnectWaitMs for a source that said the root to connect (aichWaitMs after a restart, when
// the sources have not said anything yet). [aich-616] r2: a part whose MD4 check fails again after a recovery kept
// blocks was kept on the root's word wrongly, or got a bad block again: the root is not used for the download any more
// (the next attempt is the whole part, no kept bytes), and the senders of that attempt are not blamed for it (the kept
// bytes had no sender; the black box judges them once the part verifies).
bool Download::aichRecoverable(qint64 s, qint64 e) const
{
    if (!m_part || m_torrent || m_aichOff || m_ed2kProvisional || m_part->scheme() != PartStore::Ed2kParts
        || m_part->unitSize() != PartStore::Ed2kPart)
        return false;
    if (m_rec.hashes.aich.size() != 20 || m_rec.size <= hash::AichHasher::BlockSize || s % PartStore::Ed2kPart != 0
        || e - s <= hash::AichHasher::BlockSize || e > m_rec.size)
        return false;
    return !m_aichRec.contains(s);
}

// [aich-616] r2 what the download learnt about AICH holds for one root: a new trusted root (or none) starts afresh: the
// sources whose data did not prove the old root, the switch-off, the proven hashes and who said the old root
void Download::syncAichRoot()
{
    if (m_aichStateRoot == m_rec.hashes.aich) return;
    m_aichStateRoot = m_rec.hashes.aich;
    if (!m_aichBadFrom.isEmpty() || m_aichOff) m_dirtyBlob = true;
    m_aichBadFrom.clear();
    m_aichOff = false;
    m_aichProven.clear();
    m_aichSaidBy.clear();
}

// [aich-616] r2 the root is not trusted to keep blocks any more: every running recovery ends (its part whole again)
void Download::switchAichOff(const QString &why)
{
    m_aichOff = true;
    m_aichProven.clear();
    m_aichWrote.clear();   // [aich-616] r3 no recovery any more: nothing to judge by them
    m_aichBadBlocks.clear();
    m_aichAvoid.clear();
    m_aichAgain.clear();
    m_dirtyBlob = true;
    qCWarning(lcEngine).noquote() << m_rec.id << "AICH recovery is not used for this download any more:" << why;
    const QList<qint64> running = m_aichRec.keys();
    for (qint64 u : running) endAichRecovery(u, QStringLiteral("AICH recovery is off for the download"));
}

void Download::forgetAichUnit(qint64 s)   // [aich-616] r3 the unit verified
{
    m_aichReclaimed.remove(s);
    m_aichWrote.remove(s);
    m_aichBadBlocks.remove(s);
    m_aichAvoid.remove(s);
    m_aichAgain.remove(s);
}

// [aich-616] r3 a unit that held kept blocks failed again. The part hash is the judge: a wrong byte is in the unit, in
// a kept block (the root proved it wrongly: a wrong root) or in a block fetched again (its sender sent it wrong again).
// Who wrote what tells the cases apart only so far:
//  * every byte of the unit, kept and fetched again, came from one source: that source sent a wrong byte, whatever the
//    root (OneSender: it is blamed);
//  * a bad block came again from a source that had not sent that block the first time (an honest source fetched it
//    again and the part still fails: the root is in question), or who wrote what is not fully known: Off (round 2);
//  * else every bad block came again from a source that had sent it the first time, and the kept bytes came from others
//    as well: the root may be right (that source sends its block wrong every time) or wrong (an honest source sends
//    a block the same way twice where a wrong root is wrong, and the wrong byte is in another source's kept block).
//    Nobody can be blamed: Again, once per unit, then Off.
// Blaming a source that sent a bad block twice (the simpler rule) would ban that honest source in the second case
Download::AichAfterKept Download::judgeAichRefetch(qint64 s, qint64 e, const RangeSet &kept, const QHash<QString, RangeSet> &wrote,
                                                   QString *sender) const
{
    const QHash<QString, RangeSet> before = m_aichWrote.value(s);
    const QList<Range> bad = m_aichBadBlocks.value(s);
    if (before.isEmpty() || bad.isEmpty() || wrote.isEmpty()) return AichAfterKept::Off;
    RangeSet badSet, beforeAll, wroteAll;
    for (const Range &b : bad) badSet.add(b.first, b.second);
    for (const RangeSet &r : before) beforeAll.add(r);
    for (const RangeSet &r : wrote) wroteAll.add(r);
    RangeSet unit = kept;
    unit.add(badSet);
    // the unit is the kept bytes and the bad blocks, the writers of all of it are known for the first attempt and the
    // writers of every bad block for this one, and nothing was written over a kept byte
    if (!unit.contains(s, e) || !beforeAll.contains(s, e) || wroteAll.intersected(badSet) != badSet || !wroteAll.intersected(kept).isEmpty())
        return AichAfterKept::Off;
    for (const Range &b : bad) {
        QSet<QString> first;
        for (auto it = before.constBegin(); it != before.constEnd(); ++it)
            if (it.value().intersects(b.first, b.second)) first.insert(it.key());
        for (auto it = wrote.constBegin(); it != wrote.constEnd(); ++it)
            if (it.value().intersects(b.first, b.second) && !first.contains(it.key())) return AichAfterKept::Off;
    }
    QSet<QString> all;
    for (auto it = before.constBegin(); it != before.constEnd(); ++it)
        if (!it.value().intersected(kept).isEmpty()) all.insert(it.key());
    for (auto it = wrote.constBegin(); it != wrote.constEnd(); ++it)
        if (!it.value().isEmpty()) all.insert(it.key());
    if (all.size() == 1) {
        *sender = *all.constBegin();
        return AichAfterKept::OneSender;
    }
    return m_aichAgain.value(s) < 1 ? AichAfterKept::Again : AichAfterKept::Off;
}

void Download::startAichRecovery(qint64 s, qint64 e)
{
    syncAichRoot();
    if (!aichRecoverable(s, e)) return;
    m_part->freeze(s, e);
    AichRecovery r;
    r.store = m_part.get();
    r.root = m_rec.hashes.aich;
    m_aichRec.insert(s, r);
    qCInfo(lcEngine) << m_rec.id << "AICH recovery of part" << s / PartStore::Ed2kPart << "starts";
    if (m_aichProvenRoot == r.root && m_aichProven.contains(s)) {   // eMule PartFile.cpp:6100 IsPartDataAvailable
        checkAichBlocks(s);
        return;
    }
    askAichRecovery(s);
}

void Download::askAichRecovery(qint64 s)
{
    for (;;) {
        auto it = m_aichRec.find(s);
        if (it == m_aichRec.end() || it->hashing || !it->askedKey.isEmpty()) return;
        if (it->asked.size() >= m_host->tuning().aichMaxAsks) {
            endAichRecovery(s, QStringLiteral("no source gave recovery data the root proves"));
            return;
        }
        QList<SourceSlot *> can;
        bool said = false;   // [aich-616] r2 a source that may still be asked said this root (connected now or not)
        for (auto &sp : m_slots) {
            SourceSlot *x = sp.get();
            if (x->banned || it->asked.contains(x->key) || m_aichBadFrom.contains(x->key)) continue;
            if (x->rs && x->rs->aichRootSaid(it->root)) m_aichSaidBy.insert(x->key);
            if (m_aichSaidBy.contains(x->key)) said = true;
            if (x->rs && x->rs->canAskAichRecovery(it->root)) can << x;
        }
        if (can.isEmpty()) {
            // eMule PartFile.cpp:6126: nobody to ask, given up at once. Waited for only when it can help: a source that said
            // the root may connect (aichConnectWaitMs), or the program just started and no source has said anything yet
            // (aichWaitMs); aichTick asks again meanwhile. A pause (its sources closed) waits too
            if (!said && !it->resumed && m_active) {
                endAichRecovery(s, QStringLiteral("no source of the download said this AICH root"));
                return;
            }
            if (!it->waitSinceMs) it->waitSinceMs = nowMs();
            return;
        }
        SourceSlot *pick = can.at(int(QRandomGenerator::global()->bounded(quint32(can.size()))));
        it->asked.insert(pick->key);
        if (!pick->rs->askAichRecovery(s / PartStore::Ed2kPart, it->root)) continue;
        it->askedKey = pick->key;
        it->askedAtMs = nowMs();
        it->waitSinceMs = 0;
        qCInfo(lcEngine) << m_rec.id << "AICH recovery of part" << s / PartStore::Ed2kPart << ": recovery data asked of" << userText(pick->key);
        return;
    }
}

void Download::onAichRecoveryData(SourceSlot *src, qint64 part, const QList<QByteArray> &entries)
{
    const qint64 s = part * PartStore::Ed2kPart;
    auto it = m_aichRec.find(s);
    if (part < 0 || it == m_aichRec.end() || it->askedKey != src->key) {
        qCDebug(lcEngine) << m_rec.id << "AICH recovery data nobody asked for ignored, from" << userText(src->key);
        return;
    }
    it->askedKey.clear();
    if (entries.isEmpty()) {
        qCInfo(lcEngine) << m_rec.id << "AICH recovery of part" << part << ":" << userText(src->key) << "gave none";
        askAichRecovery(s);
        return;
    }
    if (m_rec.hashes.aich != it->root) {
        endAichRecovery(s, QStringLiteral("the trusted AICH root changed"));
        return;
    }
    bool wellFormed = entries.size() <= hash::AichHasher::kMaxRecoveryHashes;
    QList<hash::AichHasher::RecoveryHash> data;
    for (const QByteArray &e : entries) {
        if (!wellFormed) break;
        if (e.size() != 24) { wellFormed = false; break; }
        data.append({qFromBigEndian<quint32>(e.constData()), e.mid(4)});
    }
    QList<QByteArray> blocks;
    if (!wellFormed || !hash::AichHasher::blocksFromRecoveryData(m_rec.size, part, data, it->root, &blocks)) {
        m_aichBadFrom.insert(src->key);
        m_dirtyBlob = true;
        qCInfo(lcEngine) << m_rec.id << "AICH recovery of part" << part << ": the recovery data of" << userText(src->key)
                         << "is not proven by the trusted root: it is not asked again (not banned for it)";
        askAichRecovery(s);
        return;
    }
    m_aichProven.insert(s, blocks);
    m_aichProvenRoot = it->root;
    checkAichBlocks(s);
}

void Download::checkAichBlocks(qint64 s)
{
    auto it = m_aichRec.find(s);
    if (it == m_aichRec.end() || !m_part || it->store != m_part.get()) return;
    const qint64 e = qMin(s + PartStore::Ed2kPart, m_rec.size);
    QList<Range> blocks;
    for (qint64 pos = s; pos < e; pos += hash::AichHasher::BlockSize) blocks << Range(pos, qMin(pos + hash::AichHasher::BlockSize, e));
    const QList<QByteArray> proven = m_aichProven.value(s);
    if (proven.size() != blocks.size()) {
        endAichRecovery(s, QStringLiteral("the proven block hashes do not fit the part"));
        return;
    }
    it->hashing = true;
    QPointer<Download> self(this);
    PartStore *store = m_part.get();
    // on the store's I/O thread, behind every write accepted before the freeze (none is accepted after it)
    m_part->sha1Ranges(blocks, [self, s, e, store, blocks, proven](const QList<QByteArray> &onDisk) {
        if (!self || self->m_part.get() != store || !self->m_aichRec.contains(s)) return;
        if (self->m_aichRec.value(s).root != self->m_rec.hashes.aich) {   // the root lost its trust meanwhile: keep nothing
            self->m_aichRec[s].hashing = false;
            self->endAichRecovery(s, QStringLiteral("the trusted AICH root changed"));
            return;
        }
        RangeSet good;
        QList<Range> badList;
        for (int k = 0; k < blocks.size(); ++k) {
            if (onDisk.value(k).size() == 20 && onDisk.value(k) == proven.at(k)) good.add(blocks.at(k).first, blocks.at(k).second);
            else badList << blocks.at(k);
        }
        self->finishAichCheck(s, e, good, badList, int(blocks.size()));
    });
}

void Download::finishAichCheck(qint64 s, qint64 e, const RangeSet &good, const QList<Range> &badList, int blocks)
{
    m_aichRec.remove(s);
    const qint64 part = s / PartStore::Ed2kPart;
    const int badBlocks = int(badList.size());
    qint64 badBytes = 0;
    for (const Range &b : badList) badBytes += b.second - b.first;
    if (badBlocks == 0) {
        // eMule PartFile.cpp:6229: every block is right by the root, the part is wrong by its MD4 hash: one of the two is
        // wrong. Nothing is kept on the root's word: the part is fetched whole again, and the root is not used again
        m_part->thaw(s, e);
        switchAichOff(QStringLiteral("every block of part %1 matches the AICH root but the part hash says the part is bad").arg(part));
        emit needsSchedule();
        return;
    }
    refineBlackBox(s, e);   // queued before the thaw: it reads what the senders had sent
    m_part->reclaim(good);
    if (!good.isEmpty()) m_aichReclaimed.insert(s, good);   // [aich-616] r2 bytes held on the root's word, no sender
    m_aichBadBlocks.insert(s, badList);   // [aich-616] r3 judgeAichRefetch: who fetches these again
    m_part->thaw(s, e);
    ++m_aichRecoveries;
    m_aichKeptBytes += good.total();
    m_aichRefetchBytes += badBytes;
    qCInfo(lcEngine) << m_rec.id << "AICH recovery of part" << part << ":" << blocks - badBlocks << "of" << blocks
                     << "blocks are right and kept," << badBlocks << "(" << badBytes << "bytes) are fetched again";
    m_dirtyBlob = true;
    markDirty();
    emit needsSchedule();
}

void Download::endAichRecovery(qint64 s, const QString &why)
{
    auto it = m_aichRec.find(s);
    if (it == m_aichRec.end()) return;
    PartStore *store = it->store;
    m_aichRec.erase(it);
    if (m_part && store == m_part.get()) m_part->thaw(s, qMin(s + PartStore::Ed2kPart, m_rec.size));
    qCInfo(lcEngine).noquote() << m_rec.id << "AICH recovery of part" << s / PartStore::Ed2kPart << "given up:" << why
                               << "- the whole part is fetched again";
    m_dirtyBlob = true;
    markDirty();
    emit needsSchedule();
}

void Download::aichTick(qint64 now)
{
    syncAichRoot();
    const Tuning &t = m_host->tuning();
    const QList<qint64> units = m_aichRec.keys();
    for (qint64 s : units) {
        auto it = m_aichRec.find(s);
        if (it == m_aichRec.end()) continue;
        if (!m_part || it->store != m_part.get()) {   // the store went, its frozen range with it
            m_aichRec.erase(it);
            continue;
        }
        if (it->hashing) continue;
        if (it->root != m_rec.hashes.aich || m_aichOff) {   // the root lost its trust (or was replaced) while the recovery ran
            endAichRecovery(s, QStringLiteral("the trusted AICH root changed"));
            continue;
        }
        if (!it->askedKey.isEmpty()) {
            SourceSlot *src = slotFor(it->askedKey);
            const bool gone = !src || !src->rs;
            if (!gone && now - it->askedAtMs <= t.aichAnswerMs) continue;
            qCInfo(lcEngine) << m_rec.id << "AICH recovery of part" << s / PartStore::Ed2kPart << ":" << userText(it->askedKey)
                             << (gone ? "is gone" : "did not answer in time");
            if (gone && !m_active) it->asked.remove(it->askedKey);   // closed by a pause: it may be asked again
            it->askedKey.clear();
        }
        if (!m_active) {   // paused: the wait for a source counts only while the download runs
            it->waitSinceMs = 0;
            continue;
        }
        askAichRecovery(s);
        it = m_aichRec.find(s);
        if (it != m_aichRec.end() && it->askedKey.isEmpty() && !it->hashing && it->waitSinceMs
            && now - it->waitSinceMs > (it->resumed ? t.aichWaitMs : t.aichConnectWaitMs))
            endAichRecovery(s, QStringLiteral("no source can give recovery data"));
    }
}

// The black box of the part (recordBlackBox: one SHA-1 per range each sender had sent, often the whole part) is cut at
// the 184 320-byte blocks while the unit is still frozen, so that checkBlackBox, once the part verifies, knows which of
// a sender's blocks were bad and which right, and judges it by eMule's share rule instead of "any bad byte". An entry
// is cut only when its ranges on the disk are still exactly what it recorded (else it stays as it was)
void Download::refineBlackBox(qint64 s, qint64 e)
{
    const auto bit = m_blackBox.constFind(s);
    if (bit == m_blackBox.constEnd() || !m_part) return;
    const qint64 B = hash::AichHasher::BlockSize;
    const QList<BlackBoxEntry> entries = *bit;
    QList<BlackBoxEntry> fine;
    QList<Range> all;
    for (const BlackBoxEntry &be : entries) {
        BlackBoxEntry f;
        f.key = be.key;
        f.perBlock = true;
        for (const Range &r : be.ranges) {
            const qint64 a = qMax(r.first, s), z = qMin(r.second, e);
            for (qint64 b = s + ((a - s) / B) * B; b < z; b += B) f.ranges << Range(qMax(a, b), qMin(z, b + B));
        }
        if (f.ranges.size() > 4096) f.ranges.clear();
        all << be.ranges << f.ranges;
        fine << f;
    }
    QPointer<Download> self(this);
    m_part->sha1Ranges(all, [self, s, entries, fine](const QList<QByteArray> &hashes) mutable {
        if (!self || self->m_blackBox.value(s).size() != entries.size()) return;
        QList<BlackBoxEntry> out;
        int i = 0;
        for (int k = 0; k < entries.size(); ++k) {
            bool same = !fine[k].ranges.isEmpty();
            for (int j = 0; j < entries[k].ranges.size(); ++j, ++i)
                if (hashes.value(i).isEmpty() || hashes.value(i) != entries[k].sha1.value(j)) same = false;
            for (int j = 0; j < fine[k].ranges.size(); ++j, ++i) fine[k].sha1 << hashes.value(i);
            out << (same ? fine[k] : entries[k]);
        }
        self->m_blackBox[s] = out;
    });
}

void Download::resumeAichRecoveries()
{
    const QList<qint64> units = m_aichResume;
    m_aichResume.clear();
    const QList<QPair<qint64, RangeSet>> kept = m_aichKeptRestore;
    m_aichKeptRestore.clear();
    if (!m_part) return;
    for (const auto &k : kept) {   // [aich-616] r3 a mark only where the store holds the kept bytes (and has not verified them)
        const qint64 e = qMin(k.first + PartStore::Ed2kPart, m_rec.size);
        if (m_part->held().intersected(k.first, e).intersected(k.second) == k.second && !m_part->verified().intersects(k.first, e))
            m_aichReclaimed.insert(k.first, k.second);
        else
            qCInfo(lcEngine) << m_rec.id << "unit" << k.first << ": the bytes AICH had kept were not stored; it is fetched as any unit";
    }
    syncAichRoot();
    for (qint64 s : units) {
        const qint64 e = qMin(s + PartStore::Ed2kPart, m_rec.size);
        // stored together with the held ranges: a part that waited is not held; a record that says otherwise is not used
        if (m_part->held().intersects(s, e) || m_part->verified().intersects(s, e) || !aichRecoverable(s, e)) continue;
        m_part->freeze(s, e);
        AichRecovery r;
        r.store = m_part.get();
        r.root = m_rec.hashes.aich;
        r.resumed = true;
        m_aichRec.insert(s, r);
        qCInfo(lcEngine) << m_rec.id << "AICH recovery of part" << s / PartStore::Ed2kPart << "goes on after the restart";
    }
}

bool Download::matchesLink(const FileHashes &known, qint64 size) const
{
    if (!m_rec.hashes.matches(known)) return false;
    return size <= 0 || m_rec.size <= 0 || m_rec.isBundle || size == m_rec.size;
}

void Download::hashLinksFound(const FileHashes &all, qint64 size)
{
    if (hidden() || (size > 0 && m_rec.size > 0 && !m_rec.isBundle && size != m_rec.size)) return;
    learnHashes(all, false, QStringLiteral("hash link"));
}

// ============================================================================ sources

SourceSlot *Download::slotFor(const QString &key) const { return m_byKey.value(key); }

void Download::addSources(const QList<SearchSource> &sources, NetworkPlugin *from, bool fromRequest)
{
    if (hidden()) return;   // [i2p-1]
    QList<SearchSource> toStore;
    bool hintsGrew = false;
    int n = 0;
    for (const SearchSource &src : sources) {
        if (++n > 1000) break;
        if (src.net == Net::Unknown) continue;
        if (OwnEndpoints::isOwn(src, m_host->plugins())) continue;   // [share-gnut] never a download from ourselves
        const bool candidate = src.extra.value(QStringLiteral("candidate")).toBool()
                               || src.extra.value(QStringLiteral("hint")).toBool()   // [iss-47] round 3: named by an OctoMX user
                               || (src.net == Net::Soulseek && !m_rec.hashes.isEmpty());   // [slsk-1] no hashes there: never proven
        if (src.net == Net::BitTorrent) {
            const QString uri = src.uri.trimmed();
            const QString tu = src.extra.value(QStringLiteral("torrentUrl")).toString();
            if (!candidate) {   // [engine-4] what the index said about the swarm (shown while no peer answers)
                const QString pn = src.extra.value(QStringLiteral("providerName")).toString();
                if (src.seeds > m_indexSeeds || (m_indexName.isEmpty() && !pn.isEmpty())) {
                    m_indexSeeds = qMax(m_indexSeeds, src.seeds);
                    m_indexPeers = qMax(m_indexPeers, src.peers);
                    if (!pn.isEmpty()) m_indexName = pn;
                    else if (!src.connection.isEmpty() && m_indexName.isEmpty()) m_indexName = src.connection;
                }
            }
            // [engine-4] the .torrent of a torrent-cache site (itorrents & co.: Cloudflare, dead mirrors, a
            // 60 s timeout) only delays a magnet that has trackers and the DHT; it is preferred only where the
            // magnet alone is known not to work (Internet Archive items, seeded by web seeds) or no
            // info-hash is known at all
            if (m_torrentUrlHint.isEmpty() && !candidate && tu.startsWith(QLatin1String("http"), Qt::CaseInsensitive)) {
                const QString host = QUrl(tu).host().toLower();
                const bool magnetOk = uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) && uri.contains(QLatin1String("btih:"), Qt::CaseInsensitive);
                if (!magnetOk || host == QLatin1String("archive.org") || host.endsWith(QLatin1String(".archive.org"))) m_torrentUrlHint = tu;
            }
            if (uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)) {
                const hash::ParsedLink l = hash::parseMagnet(uri);
                if (l.isValid()) {
                    bool newTr = false;
                    for (const QString &t : l.trackers)
                        if (!m_trackers.contains(t) && m_trackers.size() < 50) { m_trackers << t; newTr = true; }
                    if (candidate && !l.hashes.btih.isEmpty() && tu.startsWith(QLatin1String("http"), Qt::CaseInsensitive))
                        m_btTorrentUrls.insert(l.hashes.btih, tu);   // [merge-1] metadata without peers
                    bool rejectedBt = false;
                    for (const FileHashes &r : std::as_const(m_rejected)) if (!r.btih.isEmpty() && r.btih == l.hashes.btih) rejectedBt = true;
                    if (candidate && m_candNets.value(int(Net::BitTorrent)).dropped) rejectedBt = true;
                    if (l.hashes.btih.size() == 20) {
                        // [eng-1] what the index said about this torrent's swarm ranks it among the candidates
                        const QByteArray &bh = l.hashes.btih;
                        if (src.seeds >= 0 || src.peers >= 0) m_btSwarm[bh] = qMax(m_btSwarm.value(bh, -1), qMax(0, src.seeds) + qMax(0, src.peers));
                        else if (!m_btSwarm.contains(bh)) m_btSwarm.insert(bh, -1);
                        QString nm = src.extra.value(QStringLiteral("insideBundle")).toString();
                        if (nm.isEmpty()) nm = l.name;
                        if (!nm.isEmpty() && !m_btNames.contains(bh)) m_btNames.insert(bh, nm.left(80));
                    }
                    if (!l.hashes.btih.isEmpty() && !rejectedBt && l.hashes.btih != m_rec.hashes.btih) {
                        // [merge-1] a further torrent that may hold the file: tried when the first one fails.
                        // [eng-1] also when the download's own identity is a torrent (it may be a dead one),
                        // and the one with the larger swarm is tried first
                        if (candidate && (!m_rec.hashes.btih.isEmpty() || (!m_hinted.btih.isEmpty() && m_hinted.btih != l.hashes.btih))) {
                            addBtCandidate(l.hashes.btih);
                        } else if (m_rec.hashes.btih.isEmpty()) {
                            learnHashes(l.hashes, !candidate, candidate ? QStringLiteral("candidate magnet") : QStringLiteral("BitTorrent source"));
                        }
                    }
                    if (newTr && m_torrent && l.hashes.btih == m_rec.hashes.btih) {
                        QString err;
                        m_host->backend()->addTorrent(uri, QByteArray(), QString(), true, {}, &err);   // merges trackers
                    }
                }
            } else if (uri.startsWith(QLatin1String("http"), Qt::CaseInsensitive) && m_rec.uri.isEmpty()) {
                m_rec.uri = uri;   // .torrent URL
            }
            continue;
        }
        if (isPlaceholder(src)) {
            // [engine-4] the network has the file but named no peer: ask it (findSources), count it
            const int reported = qMax(1, qMax(src.seeds, src.peers));
            m_reportedByNet[int(src.net)] = qMax(m_reportedByNet.value(int(src.net)), reported);
            if (candidate) {
                // [merge-1] a copy matched by name and size that names no peer: its hash is asked for
                // (findSources), what that finds is checked like the copy itself
                const FileHashes claim = sanitized(FileHashes::fromVariant(src.extra.value(QStringLiteral("hashes")).toMap()));
                bool rejected = false;
                for (const FileHashes &r : std::as_const(m_rejected)) if (!claim.isEmpty() && r.matches(claim)) rejected = true;
                const FileHashes fresh = newKinds(m_rec.hashes, claim);
                if (!rejected && !fresh.isEmpty() && !m_rec.hashes.conflicts(claim) && !m_hinted.conflicts(fresh)
                    && !m_candNets.value(netFamily(src.net)).dropped) {
                    const int before = kindCount(m_hinted);
                    m_hinted.mergeFrom(fresh);
                    m_candidateHints.mergeFrom(fresh);
                    if (kindCount(m_hinted) != before) hintsGrew = true;
                }
            }
            continue;
        }
        const QString key = sourceKey(src);
        if (m_banned.contains(key)) continue;
        SourceSlot *known = slotFor(key);
        if (!known) {
            // [engine-4] the same peer under another id (search hit "ip:port" vs. user hash)
            known = slotByAddress(src);
            if (known) {
                m_byKey.insert(key, known);
                if (src.uri.startsWith(QLatin1String("ed2k-peer://")) && !known->desc.uri.startsWith(QLatin1String("ed2k-peer://"))) {
                    known->desc.uri = src.uri;
                    if (!src.user.id.isEmpty()) known->desc.user.id = src.user.id;
                }
            }
        }
        if (SourceSlot *s = known) {
            // [slsk-1] a Soulseek source may name another path: noted and stored, used once nothing is held (openSlot)
            const QVariant path = s->desc.extra.value(QStringLiteral("path"));
            const QVariantMap before = s->desc.extra;
            for (auto it = src.extra.constBegin(); it != src.extra.constEnd(); ++it) s->desc.extra.insert(it.key(), it.value());
            if (s->desc.extra != before) s->descUnsaved = true;   // [ed3k-1] stored once it works (onSourceState)
            if (s->desc.net == Net::Soulseek && s->desc.extra.value(QStringLiteral("path")) != path) {
                if (!src.extra.contains(QStringLiteral("latin1"))) s->desc.extra.remove(QStringLiteral("latin1"));
                if (recordDao()) recordDao()->addSources(m_rec.id, {s->desc});
                s->descUnsaved = false;
            }
            if (s->failures > 0 && !s->rs) s->retryAtMs = qMin(s->retryAtMs, nowMs() + 5000);
            continue;
        }
        auto slot = std::make_unique<SourceSlot>();
        slot->key = key;
        slot->desc = src;
        slot->order = m_nextOrder++;
        slot->candidateFromName = src.extra.value(QStringLiteral("nameSearch")).toBool();
        if (candidate) {
            // [merge-1] a network dropped from this download (its copy failed the check) stays dropped
            // for copies with no hash of their own
            const CandNet cn = m_candNets.value(netFamily(src.net));
            if (cn.dropped && !cn.confirmed && FileHashes::fromVariant(src.extra.value(QStringLiteral("hashes")).toMap()).isEmpty()) continue;
            slot->trusted = false;
            slot->wasCandidate = true;
            slot->claimed = sanitized(FileHashes::fromVariant(src.extra.value(QStringLiteral("hashes")).toMap()));
            bool rejected = false;
            for (const FileHashes &r : std::as_const(m_rejected))
                if (!slot->claimed.isEmpty() && r.matches(slot->claimed)) rejected = true;
            if (rejected || m_rec.hashes.conflicts(slot->claimed)) continue;
            // its hashes become a hint, so the other networks are asked for sources by them too
            const FileHashes fresh = newKinds(m_rec.hashes, slot->claimed);
            if (!fresh.isEmpty() && !m_hinted.conflicts(fresh)) {
                const int before = kindCount(m_hinted);
                m_hinted.mergeFrom(fresh);
                if (kindCount(m_hinted) != before) hintsGrew = true;
            }
        } else if (!fromRequest && from && !netUsesHashOf(src.net, m_rec.hashes)) {
            slot->trusted = false;             // found only through an unconfirmed hint
            slot->claimed = m_hinted;
            // [merge-1] the hint came from a copy matched by name and size: this is that copy
            if (!m_candidateHints.isEmpty() && netUsesHashOf(src.net, m_candidateHints)) slot->wasCandidate = true;
        }
        slot->strikes = m_strikes.value(key);
        slot->ignoreHashSets = m_badSetFrom.contains(key);   // [up-1]
        slot->priority = m_srcPriority.value(key, 0);
        m_byKey.insert(key, slot.get());
        if (const QString ak = addressKey(src); !ak.isEmpty() && !m_byAddr.contains(ak)) m_byAddr.insert(ak, slot.get());
        if (!fromRequest) ++m_foundByNet[int(src.net)];
        m_slots.push_back(std::move(slot));
        toStore << src;
    }
    if (!toStore.isEmpty() && recordDao()) recordDao()->addSources(m_rec.id, toStore);   // [str-1]
    if (hintsGrew && m_active) findSources(true);
    if (!toStore.isEmpty() && m_deadEnd && m_errorState) {
        qCInfo(lcEngine) << m_rec.id << "new sources after giving up, trying again";
        m_deadEnd = false;
        m_errorState = false;
        m_rec.errorText.clear();
        m_host->finished(this);   // → rebalance activates it
    }
    if (!toStore.isEmpty()) {
        m_seenSourceSinceActivation = true;
        mapSourcesToFiles();
        if (m_active) {
            if (!store()) ensureStore();
            openMoreSources();
            emit needsSchedule();
        }
        markDirty(true);
    }
}

void Download::mapSourcesToFiles()
{
    for (auto &s : m_slots) mapSlot(s.get());
}

bool Download::mapSlot(SourceSlot *s)
{
    if (!m_torrent) {
        s->fileIndex = 0;
        s->base = 0;
        s->span = m_rec.size > 0 ? m_rec.size : -1;
        return true;
    }
    if (!m_torrent->hasMetadata()) {
        s->fileIndex = -1;
        return false;
    }
    const QList<TorrentFile> &files = m_torrent->snap().files;
    int idx = -1;
    QString bp = s->desc.extra.value(QStringLiteral("bundlePath")).toString();
    bp.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (!bp.isEmpty()) {
        for (int i = 0; i < files.size(); ++i) {
            QString p = files.at(i).path;
            p.replace(QLatin1Char('\\'), QLatin1Char('/'));
            if (p == bp || p.endsWith(QLatin1Char('/') + bp)) { idx = i; break; }
        }
    } else {
        QList<int> real;
        for (int i = 0; i < files.size(); ++i) if (!m_torrent->isPadFile(i)) real << i;
        if (m_rec.hashes.btFileIndex >= 0 && m_rec.hashes.btFileIndex < files.size()) idx = m_rec.hashes.btFileIndex;
        else if (real.size() == 1) idx = real.first();
        else {
            qint64 want = s->desc.extra.value(QStringLiteral("size")).toLongLong();
            if (want <= 0 && !m_rec.isBundle) want = m_rec.size;
            int hits = 0;
            for (int i : real) if (want > 0 && files.at(i).size == want) { idx = i; ++hits; }
            if (hits != 1) idx = -1;
        }
    }
    if (idx >= 0 && files.at(idx).size <= 0) idx = -1;
    s->fileIndex = idx;
    if (idx < 0) return false;
    s->base = files.at(idx).offset;
    s->span = files.at(idx).size;
    return true;
}

bool Download::slotUsable(const SourceSlot *s) const
{
    if (s->banned || s->strikes >= m_host->tuning().strikesToBan) return false;
    if (!m_host->pluginFor(s->desc.net)) return false;
    if (m_torrent && s->fileIndex < 0) return false;
    if (m_torrent && m_torrent->snap().files.value(s->fileIndex).priority <= 0 && !m_promoting) return false;
    if (spareSource(s)) return false;   // [slsk-1]
    const bool copy = oneCopy() && (s->desc.net == Net::Soulseek || !m_copyKey.isEmpty());   // [slsk-1]
    if (copy && !copyUsable(s, nowMs())) return false;
    if (!s->trusted && !copy) {
        // nothing could confirm its data before the end, unless the engine decided to try the
        // candidates provisionally (no verifiable source; the whole-file check decides) [engine-4]
        if (m_part && m_part->scheme() == PartStore::NoUnits && !provisionalUsable(s)) return false;
        if (!m_part && !m_torrent) return false;
    }
    if (s->aeqParked && s->retryAtMs > nowMs()) return false;   // [engine-4] queue longer than AEQ
    // [ed3k-1] another size on trial: the other networks' sources were found by the link's hashes, of the link's
    // size, and nothing checks their data before the whole file: they wait for the proof or the way back
    if (s->desc.net != Net::Ed3k && sizeOnTrial()) return false;
    return true;
}

bool Download::slotReady(const SourceSlot *s) const
{
    if (!s->rs || s->banned) return false;
    const RangeSource::State st = s->rs->state();
    return st == RangeSource::Ready || st == RangeSource::Busy;
}

int Download::openSources() const
{
    int n = 0;
    for (const auto &s : m_slots) if (s->rs) ++n;
    return n;
}

int Download::knownSources() const
{
    int n = 0;
    for (const auto &s : m_slots) if (!s->banned) ++n;
    return n;
}

void Download::openMoreSources()
{
    if (!m_active || isFinished() || m_completing || m_quitting || !store() || askHolds()) return;   // [ask-files]
    if (m_streamIdle && streamRestricts()) return;   // [str-1] no player: the sources are let go
    if (m_part && !m_part->acceptingData()) return;
    const Tuning &t = m_host->tuning();
    int limit = t.maxOpenSourcesPerDownload;
    if (m_host->settings()) limit = qMin(limit, qMax(1, m_host->settings()->i(keys::transfers::MaxSourcesPerDownload)));
    if (m_singleSource) limit = 1;
    if (oneCopy() && std::any_of(m_slots.cbegin(), m_slots.cend(), [](const auto &x) { return x->desc.net == Net::Soulseek; }))
        limit = qMin(limit, 4);   // [slsk-1] one of them sends it: no places in many queues
    int open = openSources();
    if (open >= limit) return;
    const qint64 now = nowMs();
    QList<SourceSlot *> cands;
    for (auto &s : m_slots)
        if (!s->rs && slotUsable(s.get()) && s->retryAtMs <= now) cands << s.get();
    std::stable_sort(cands.begin(), cands.end(), [](const SourceSlot *a, const SourceSlot *b) {
        if (a->priority != b->priority) return a->priority > b->priority;   // [glue-2] user priority
        if (a->trusted != b->trusted) return a->trusted;
        if (a->strikes != b->strikes) return a->strikes < b->strikes;
        if (a->desc.net == Net::Soulseek && b->desc.net == Net::Soulseek && a->failures == b->failures)
            return a->desc.freeSlots > b->desc.freeSlots;   // [slsk-1] who can send at once
        return a->failures < b->failures;
    });
    for (SourceSlot *s : cands) {
        if (open >= limit || m_host->openSourcesGlobal() >= t.maxOpenSourcesGlobal) break;
        openSlot(s);
        if (s->rs) ++open;
    }
}

void Download::openSlot(SourceSlot *s)
{
    NetworkPlugin *p = m_host->pluginFor(s->desc.net);
    if (!p) return;
    FileHashes h = m_rec.hashes;
    qint64 size = m_rec.size > 0 ? m_rec.size : 0;
    if (m_torrent) {
        size = s->span;
        const bool downloadsFile = m_rec.hashes.btFileIndex == s->fileIndex
                                   || (!m_rec.isBundle && m_rec.hashes.btFileIndex < 0);
        if (!downloadsFile) {
            h = FileHashes();
            h.btih = m_rec.hashes.btih;
            h.btFileIndex = s->fileIndex;
        } else {
            h.btFileIndex = s->fileIndex;
        }
    }
    if (!s->trusted && !s->claimed.isEmpty()) {
        FileHashes c = s->claimed;
        c.mergeFrom(h);
        h = c;
    } else if (s->wasCandidate || (m_rec.isBundle && m_torrent && s->desc.extra.contains(QStringLiteral("hashes")))) {
        // [merge-1] a confirmed copy of another network is still found there by its own hash; [bundle-1] so is a source
        // of one file of a torrent that became the torrent's row
        FileHashes c = sanitized(FileHashes::fromVariant(s->desc.extra.value(QStringLiteral("hashes")).toMap()));
        if (!c.isEmpty() && !c.conflicts(h)) {
            c.mergeFrom(h);
            h = c;
        }
    }
    // hints help the remote identify the file (our data is verified regardless)
    if (!m_hinted.conflicts(h)) h.mergeFrom(m_hinted);
    // [aich-615] r2 an AICH root the download does not trust (a hint's, a claim's) is not handed on: the eD2k core takes
    // the root it is given as the download's own and would stop hearing what the sources agree on. Only the download's
    // own root goes out (none while it has none), also when a claim's root was merged over it above
    h.aich = m_rec.hashes.aich;
    SearchSource d = s->desc;
    if (d.net == Net::Soulseek && s->key == m_copyKey && copyHeld() && hasNoChecksum()) {   // [slsk-1] the copy goes on
        d.extra.insert(QStringLiteral("path"), m_copyPath);
        d.extra.insert(QStringLiteral("latin1"), m_copyLatin1);
    }
    s->path = d.extra.value(QStringLiteral("path")).toString();
    RangeSource *rs = p->openSource(m_rec.id, h, size, d);
    const qint64 now = nowMs();
    if (!rs) {
        ++s->failures;
        s->lastError = MX_TT("File/User Unavailable (%1 cannot reach it)").user(netName(s->desc.net));
        s->retryAtMs = now + qMin<qint64>(30LL * 60 * 1000, qint64(m_host->tuning().sourceRetryBaseMs) << qMin(s->failures, 6));
        return;
    }
    if (!rs->parent()) rs->setParent(this);
    s->rs = rs;
    s->plugin = p;
    s->openedMs = now;
    s->reqs.clear();
    connectSource(s);
    rs->open();
}

void Download::connectSource(SourceSlot *s)
{
    RangeSource *rs = s->rs;
    s->naReset();   // [ed3k2-604] a new connection starts without a pause
    connect(rs, &RangeSource::stateChanged, this, [this, s, rs] { if (s->rs == rs) onSourceState(s); });
    connect(rs, &RangeSource::availabilityChanged, this, [this, s, rs] {
        if (s->rs != rs) return;
        s->naReset();   // [ed3k2-604] its map changed: asked again at once
        emit needsSchedule();
    });
    connect(rs, &RangeSource::data, this, [this, s, rs](qint64 off, const QByteArray &b) { if (s->rs == rs) onSourceData(s, off, b); });
    connect(rs, &RangeSource::requestFinished, this, [this, s, rs](qint64 off, qint64 len, bool ok, const QString &err) {
        if (s->rs == rs) onSourceFinished(s, off, len, ok, err);
    });
    connect(rs, &QObject::destroyed, this, [this, s, rs] {
        if (s->rs == rs || s->rs.isNull()) { s->reqs.clear(); emit needsSchedule(); }
    });
    connect(rs, &RangeSource::hashSetReceived, this, [this, s, rs](const QString &kind, qint64 unit, const QList<QByteArray> &h) {
        if (s->rs == rs) onSourceHashSet(s, kind, unit, h);
    });
}

void Download::closeSlot(SourceSlot *s, bool failed, const TypedText &why, const QString &code)
{
    if (s->rs) {
        RangeSource *rs = s->rs;
        QObject::disconnect(rs, nullptr, this, nullptr);
        s->rs = nullptr;
        rs->setCloseReason(!code.isEmpty() ? code : s->banned ? RangeSource::closeBanned() : QStringLiteral("dropped"), why.english());   // [up-1] told to the uploader
        rs->close();
        rs->deleteLater();
    }
    s->reqs.clear();
    for (auto it = m_unitOwner.begin(); it != m_unitOwner.end();) it = (it.value() == s) ? m_unitOwner.erase(it) : std::next(it);
    if (failed) {
        ++s->failures;
        s->lastError = why.english().trimmed().isEmpty() ? MX_TT("File/User Unavailable") : why;
        s->retryAtMs = nowMs() + qMin<qint64>(30LL * 60 * 1000, qint64(m_host->tuning().sourceRetryBaseMs) << qMin(s->failures, 6));
        if (recordDao()) recordDao()->markSourceFailed(m_rec.id, s->desc.net, s->desc.uri, s->desc.user.id);   // [str-1]
        qCDebug(lcEngine) << m_rec.id << "source" << userText(s->key) << "closed:" << why.logged();
    }
    emit needsSchedule();
    QTimer::singleShot(0, this, [this] { openMoreSources(); });
}

void Download::closeAllSources(const QString &code)
{
    for (auto &s : m_slots) {
        if (!s->rs) continue;
        RangeSource *rs = s->rs;
        QObject::disconnect(rs, nullptr, this, nullptr);
        s->rs = nullptr;
        rs->setCloseReason(code, QString());   // [up-1] the uploader learns why we stopped
        rs->close();
        rs->deleteLater();
        s->reqs.clear();
    }
}

void Download::onSourceState(SourceSlot *s)
{
    RangeSource *rs = s->rs;
    if (!rs) return;
    const RangeSource::State st = rs->state();
    // [ed3k-1] the size an ed3k source has the file at (its FileStatus, 12.3), read only of sources opened
    // through the plugin of Net::Ed3k: the key means nothing coming from any other plugin
    const bool ed3k = s->desc.net == Net::Ed3k;
    const qint64 fileSize = ed3k ? rs->descriptor().extra.value(QStringLiteral("fileSize")).toLongLong() : 0;
    // ... and the size the plugin proved: the final block checked under the root with that size
    if (ed3k && !m_sizeProven && m_rec.size > 0 && rs->descriptor().extra.value(QStringLiteral("sizeProven")).toLongLong() == m_rec.size) {
        m_sizeProven = true;
        m_dirtyBlob = true;
        qCInfo(lcEngine) << m_rec.id << "size" << m_rec.size << "proven by" << userText(s->key);
        persist(true);
    }
    if (st == RangeSource::Failed || st == RangeSource::Closed) {
        closeSlot(s, true, stateTypedOf(rs));
        markDirty();
        if (fileSize > 0) noteSize(s, fileSize);
        return;
    }
    if (st == RangeSource::Queued) {   // [engine-4] Auto Enter Queue
        enforceQueueLimit(s);
        if (!s->rs) { markDirty(); return; }
    } else {
        s->queueRank = 0;
    }
    if (st == RangeSource::Ready || st == RangeSource::Busy) {
        m_seenSourceSinceActivation = true;
        const SearchSource d = rs->descriptor();
        if (d.extra != s->desc.extra && !d.extra.isEmpty()) {
            const bool slsk = s->desc.net == Net::Soulseek;   // [slsk-1] the path it was opened with is not news
            const QVariantMap before = s->desc.extra;
            for (auto it = d.extra.constBegin(); it != d.extra.constEnd(); ++it)
                if ((!slsk || (it.key() != QLatin1String("path") && it.key() != QLatin1String("latin1")))
                    && it.key() != QLatin1String("fileSize") && it.key() != QLatin1String("sizeProven"))
                    s->desc.extra.insert(it.key(), it.value());   // [ed3k-1] what a connection said is of it only
            if (s->desc.extra != before) s->descUnsaved = true;
        }
        // etag & co survive a restart [str-1]; [ed3k-1] written when something is not stored yet: what this
        // connection said, or what a search merged into a known source meanwhile (our reviewer's Low 2)
        if (s->descUnsaved && recordDao()) {
            recordDao()->addSources(m_rec.id, {s->desc});
            s->descUnsaved = false;
        }
        // unknown size / name from an HTTP-like source (http plugin contract)
        if (m_part && !m_torrent) {
            if (d.extra.value(QStringLiteral("isTorrentFile")).toBool()) {
                QString url = d.extra.value(QStringLiteral("finalUrl")).toString();
                if (url.isEmpty()) url = d.uri;
                qCInfo(lcEngine) << m_rec.id << "source is a .torrent file, handing" << userText(url) << "to BitTorrent";
                closeSlot(s, false, TypedText::outside(QStringLiteral("torrent file")));
                s->banned = true;
                if (m_host->backend() && m_part->heldBytes() == 0) {
                    m_part->removeFile();
                    m_part.reset();
                    m_rec.uri = url;
                    m_pendingTorrentUrl = url;
                    QString err;
                    if (!startTorrent(&err) && !err.isEmpty()) setError(TypedText::either(err), false);
                    persist(true);
                }
                return;
            }
            const QList<QPair<qint64, qint64>> av = rs->available();
            qint64 total = -1;
            if (av.size() == 1 && av.first().first == 0 && av.first().second > 0) total = av.first().second;
            const qint64 xs = d.extra.value(QStringLiteral("size")).toLongLong();
            if (total < 0 && xs > 0) total = xs;
            if (m_rec.size <= 0 && total > 0) {
                m_rec.size = total;
                m_part->setSize(total);
                s->span = total;
                applyHashSets();
                persist(true);
            } else if (m_rec.size > 0 && total > 0 && total != m_rec.size && s->desc.net == Net::Http) {
                qCWarning(lcEngine) << m_rec.id << "source" << userText(s->key) << "has size" << total << "expected" << m_rec.size;
                ban(s, MX_TT("File Mismatch (size)"));
                return;
            }
            const QString fn = d.extra.value(QStringLiteral("fileName")).toString();
            if (!fn.isEmpty() && m_rec.done == 0 && m_part->heldBytes() == 0 && s->desc.net == Net::Http) {
                const QString urlName = QFileInfo(QUrl(s->desc.uri).path()).fileName();
                if (m_rec.name.isEmpty() || m_rec.name == urlName || m_rec.name == QUrl(s->desc.uri).host()) {
                    if (fn != m_rec.name) {
                        m_rec.name = safeFileName(fn);
                        persist(true);
                    }
                }
            }
        }
        if (s->failures > 0 && s->bytes > 0) s->failures = 0;
        emit needsSchedule();
    }
    if (fileSize > 0) noteSize(s, fileSize);
    markDirty();
}

void Download::cancelSlotRequests(SourceSlot *s, const QString &why)
{
    if (s->reqs.isEmpty()) return;
    s->reqs.clear();
    s->cancelGraceUntilMs = nowMs() + 15000;
    if (s->rs) s->rs->cancelRequests();
    qCDebug(lcEngine) << m_rec.id << "cancelled requests of" << userText(s->key) << ":" << why;
    emit needsSchedule();
}

void Download::strike(SourceSlot *s, const TypedText &why)
{
    if (s->banned) return;   // [aich-616] r4
    ++s->strikes;
    m_strikes.insert(s->key, s->strikes);
    qCInfo(lcEngine) << m_rec.id << "strike" << s->strikes << "for" << userText(s->key) << ":" << why.logged();
    if (s->strikes >= m_host->tuning().strikesToBan) ban(s, why);
    m_dirtyBlob = true;
}

// [aich-616] r4 the black box records every sender of the failed unit (recordBlackBox: a part store, trusted senders,
// each with 1 to 4096 ranges) and judges them all once the unit verifies
bool Download::blackBoxRecords(qint64 s, qint64 e, const QList<SourceSlot *> &contributors) const
{
    if (!m_part || m_torrent || contributors.isEmpty()) return false;
    for (const SourceSlot *c : contributors) {
        const qsizetype n = c->contributed.intersected(s, e).ranges().size();
        if (!c->trusted || n == 0 || n > 4096) return false;
    }
    return true;
}

void Download::ban(SourceSlot *s, const TypedText &why)
{
    if (s->banned) return;
    s->banned = true;
    s->lastError = why;
    m_banned.insert(s->key);
    qCInfo(lcEngine) << m_rec.id << "banned source" << userText(s->key) << ":" << why.logged();
    closeSlot(s, false, why);
    m_dirtyBlob = true;
}

void Download::onSourceData(SourceSlot *s, qint64 fileOff, const QByteArray &bytes)
{
    Store *st = store();
    if (!st || bytes.isEmpty()) return;
    const qint64 now = nowMs();
    if (fileOff < 0 || fileOff > (qint64(1) << 52)) {
        strike(s, MX_TT("data at an invalid offset"));
        cancelSlotRequests(s, QStringLiteral("bad data"));
        return;
    }
    const qint64 off = s->base + fileOff;
    Request *r = nullptr;
    for (Request &q : s->reqs)
        if (q.off + q.got == off && q.got < q.len) { r = &q; break; }
    if (!r) {
        if (now < s->cancelGraceUntilMs) return;     // late data after a cancel
        strike(s, MX_TT("unrequested / out-of-order data"));
        cancelSlotRequests(s, QStringLiteral("protocol violation"));
        return;
    }
    QByteArray b = bytes;
    const bool overlong = r->got + b.size() > r->len;
    if (overlong) b.truncate(int(r->len - r->got));
    r->got += b.size();
    r->lastDataMs = now;
    r = nullptr;   // strike() below may close the slot and clear s->reqs
    s->rate.add(now, b.size());
    m_lastDataMs = now;
    if (s->naOff >= 0 || s->naUntilMs) s->naReset();   // [ed3k2-604] data came: no pause
    if (s->trusted) m_lastTrustedDataMs = now;   // [engine-4]
    if (s->key == m_copyKey || (m_copyKey.isEmpty() && s->desc.net != Net::Soulseek)) m_copyDataMs = now;   // [slsk-1] (a web link's copy too)
    if (s->span >= 0 && fileOff + b.size() > s->span) b.truncate(int(qMax<qint64>(0, s->span - fileOff)));
    if (needsNewPart()) {   // [slsk-1] (its data is gone meanwhile; schedule() makes the file)
        cancelSlotRequests(s, QStringLiteral("a new part file"));
        return;
    }
    if (m_part && !m_torrent && !copyAccepts(s)) {   // [slsk-1]
        closeSlot(s, true, MX_TT("Not used: it is another copy"));
        return;
    }
    m_partFresh = false;
    const RangeSet acc = st->deliver(off, b);
    if (!acc.isEmpty()) {
        const qint64 n = acc.total();
        s->bytes += n;
        s->contributed.add(acc);
        if (s->wasCandidate && !s->trusted) m_candNets[netFamily(s->desc.net)].fetched += n;   // [merge-1]
    }
    m_dirtyBlob = true;
    if (overlong) strike(s, MX_TT("more data than requested"));
}

void Download::onSourceFinished(SourceSlot *s, qint64 fileOff, qint64 len, bool ok, const QString &err)
{
    const qint64 off = s->base + fileOff;
    int idx = -1;
    for (int i = 0; i < s->reqs.size(); ++i)
        if (s->reqs.at(i).off == off) { idx = i; break; }
    if (idx < 0) return;   // cancelled / unknown: ignore
    const Request r = s->reqs.takeAt(idx);
    Q_UNUSED(len)
    if (ok) {
        if (r.got > 0) s->failures = 0;
        if (r.got < r.len) {
            if (m_part && m_part->extent() < 0 && r.sequential) {
                // EOF of an unknown-length transfer: now we know the size
                const qint64 size = r.off + r.got;
                if (size > 0) {
                    qCInfo(lcEngine) << m_rec.id << "unknown-size transfer ended at" << size << "bytes";
                    m_rec.size = size;
                    m_part->setSize(size);
                    s->span = size;
                    persist(true);
                }
            } else if (r.got == 0) {
                ++s->failures;
            }
        }
    } else if (err == RangeSource::rangeNotAvailableError()) {
        // [up-1] a partial source does not hold that range (any more): not its fault; its
        // available() map no longer offers it, the scheduler asks elsewhere
        // [ed3k2-604] a source whose map and answers disagree (the same range back again, or a second one, with no data
        // and no change of its map between) is not asked for a while, a pause that grows (then each one given back
        // makes the next, and it is asked one range at a time); one log line per pause
        const bool same = s->naOff == r.off && s->naEnd == r.end();
        s->naOff = r.off;
        s->naEnd = r.end();
        if (++s->naBacks == 1 && !same && s->naPauses == 0) qCDebug(lcEngine) << m_rec.id << "range not available on" << userText(s->key);
        if (same || s->naBacks >= 2 || s->naPauses > 0) {
            const qint64 pause = qMin<qint64>(qint64(250) << qMin(s->naPauses, 6), 10000);
            ++s->naPauses;
            s->naBacks = 0;
            s->naUntilMs = nowMs() + pause;
            qCDebug(lcEngine) << m_rec.id << "ranges not available on" << userText(s->key) << "again: not asked for" << pause << "ms";
            // [timers-615] one per source: coarse, which may come up to 5 % early (Qt), so a 16th more: not before
            // naUntilMs, or schedule() would pass the source over until the next tick (needsSchedule every 250 ms)
            QTimer::singleShot(int(pause + pause / 16) + 1, Qt::CoarseTimer, this, [this] { emit needsSchedule(); });
        }
    } else if (err.startsWith(QLatin1String("HTTP server does not support byte ranges"))) {
        // mx::kHttpErrorNoRanges: not a failure, this source only serves from offset 0
        s->desc.extra.insert(QStringLiteral("supportsRanges"), false);
    } else {
        ++s->failures;
        qCDebug(lcEngine) << m_rec.id << "request failed on" << userText(s->key) << ":" << err;
        if (s->failures >= 3) {
            closeSlot(s, true, TypedText::either(err));
            return;
        }
    }
    emit needsSchedule();
    QTimer::singleShot(0, this, [this] { maybeComplete(); });
}

RangeSet Download::slotAvailability(const SourceSlot *s) const
{
    RangeSet out;
    if (!s->rs) return out;
    const qint64 span = s->span;
    const QList<QPair<qint64, qint64>> av = s->rs->available();
    int n = 0;
    for (const auto &p : av) {
        if (++n > 100000) break;
        qint64 a = p.first, b = p.second;
        if (a < 0 || b <= a) continue;
        if (span >= 0) { if (a >= span) continue; b = qMin(b, span); }
        out.add(s->base + a, s->base + b);
    }
    if (av.isEmpty()) out.add(s->base, s->base + (span >= 0 ? span : kHugeLen));
    return out;
}

// ============================================================================ scheduler

void Download::schedule()
{
    m_lastScheduleMs = nowMs();
    Store *st = store();
    if (!m_active || !st || !st->acceptingData() || m_completing || m_promoting) return;
    if (m_host->bufferedGlobal() > m_host->tuning().maxBufferedBytes) return;
    if (!m_partFresh && !m_torrent && !m_part->openChecked() && (m_partNoSum || hasNoChecksum())) return;   // [slsk-1] the file first
    if (needsNewPart()) {   // [slsk-1]
        newPart();
        persist(true);
        emit needsSchedule();
        return;
    }
    const RangeSet target = streamTarget(st->fetchTarget());   // [str-1] a stream: only what the players need
    RangeSet inflight;
    for (const auto &s : m_slots) inflight.add(s->inflight());
    if (target.isEmpty()) return;
    RangeSet freeSet = target;
    freeSet.remove(inflight);
    const qint64 ext = st->extent();
    const Tuning &t = m_host->tuning();
    qint64 avgChunk = 256 * 1024;
    QList<SourceSlot *> ready;
    for (auto &s : m_slots) {
        if (!slotReady(s.get()) || !slotUsable(s.get())) continue;
        if (s->holdUntilMs > m_lastScheduleMs) continue;
        if (s->naUntilMs > m_lastScheduleMs) continue;   // [ed3k2-604]
        ready << s.get();
        avgChunk = qMax<qint64>(avgChunk, s->rs->preferredRequestSize());
    }
    if (ready.isEmpty()) return;
    if (oneCopy() && !chooseCopy(ready)) {   // [slsk-1]
        emit needsSchedule();
        return;
    }
    if (ready.isEmpty()) return;
    const qint64 left = target.total();
    const bool endgame = freeSet.isEmpty() && !inflight.isEmpty()
                         && (ext > 0 && (left * 100 <= ext * t.endgamePercent || left <= avgChunk * t.endgameChunks))
                         && (!streamRestricts() || !m_streamUrgentWaiting.isEmpty());   // [str-1] a stream: only for a waiting player
    const qint64 now = m_lastScheduleMs;
    std::stable_sort(ready.begin(), ready.end(), [now](const SourceSlot *a, const SourceSlot *b) {
        if (a->priority != b->priority) return a->priority > b->priority;   // [glue-2] user priority first
        return a->rate.rate(now, 10) > b->rate.rate(now, 10);
    });
    if (m_singleSource) {
        SourceSlot *keep = ready.first();
        for (SourceSlot *s : ready) if (!s->reqs.isEmpty()) { keep = s; break; }
        ready = {keep};
    }
    for (SourceSlot *s : ready) {
        const int maxReq = s->naPauses > 0 ? 1 : qBound(1, s->rs->maxPendingRequests(), 16);   // [ed3k2-604]
        while (s->reqs.size() < maxReq) {
            Request r;
            if (!pickChunk(s, freeSet, inflight, endgame, &r)) break;
            issue(s, r);
            if (!s->rs) break;   // the source died inside request()
            freeSet.remove(r.off, r.end());
            inflight.add(r.off, r.end());
        }
    }
}

bool Download::pickChunk(SourceSlot *s, const RangeSet &freeSet, const RangeSet &inflight, bool endgame, Request *out)
{
    Store *st = store();
    const RangeSet avail = slotAvailability(s);
    if (avail.isEmpty()) return false;
    RangeSet cand = freeSet.intersected(avail);
    RangeSet foreignOwned;
    for (auto it = m_unitOwner.constBegin(); it != m_unitOwner.constEnd(); ++it)
        if (it.value() != s) foreignOwned.add(st->unitAt(it.key()).first, st->unitAt(it.key()).second);
    cand.remove(foreignOwned);
    // [engine-3] a failed unit is re-fetched from a DIFFERENT source when one is ready
    // [aich-616] r3 so is one whose recovery is tried again, from another than the sources of its bad blocks (m_aichAvoid)
    for (qint64 u : std::as_const(m_isolated)) {
        // [aich-616] r4 a source without the whole unit stays out of an isolated unit while one with the whole unit is
        // ready: the unit is to come from one source (r3 let only a source with the whole unit own it, but shared it)
        if (!m_unitOwner.contains(u) && !avail.contains(st->unitAt(u).first, st->unitAt(u).second)) {
            bool whole = false;
            for (const auto &o : m_slots)
                if (o.get() != s && !o->banned && o->trusted && slotReady(o.get())
                    && slotAvailability(o.get()).contains(st->unitAt(u).first, st->unitAt(u).second)) {
                    whole = true;
                    break;
                }
            if (whole) {
                cand.remove(st->unitAt(u).first, st->unitAt(u).second);
                continue;
            }
        }
        const bool avoided = m_aichAvoid.value(u).contains(s->key);
        if (m_unitOwner.contains(u) || (!m_failedBy.value(u).contains(s->key) && !avoided)) continue;
        // ... or, when every ready source contributed, from the one with the better track record
        bool other = false;
        for (const auto &o : m_slots) {
            if (o.get() == s || o->banned || !o->trusted || !slotReady(o.get())
                || !slotAvailability(o.get()).contains(st->unitAt(u).first, st->unitAt(u).second)) continue;
            if (m_aichAvoid.value(u).contains(o->key)) continue;   // an avoided source is no better one for anybody
            if (avoided) { other = true; break; }
            const bool contributed = m_failedBy.value(u).contains(o->key);
            if (!contributed || o->strikes < s->strikes || (o->strikes == s->strikes && o->verifiedBytes > s->verifiedBytes + PartStore::Ed2kPart)) {
                other = true;
                break;
            }
        }
        if (other) cand.remove(st->unitAt(u).first, st->unitAt(u).second);
    }
    auto restrictTrust = [&](RangeSet &set) {
        if (s->trusted) return;
        if (oneCopy() && s->key == m_copyKey) return;   // [slsk-1]
        if (m_part && m_part->scheme() == PartStore::NoUnits && provisionalUsable(s)) return;   // [engine-4]
        if (m_ed2kProvisional && m_part && m_part->scheme() == PartStore::Ed2kParts) { set = RangeSet(); return; }
        RangeSet ok;
        for (const Range &r : set.ranges())
            for (qint64 p = r.first; p < r.second;) {
                const Range u = st->unitAt(p);
                const qint64 e = qMin(r.second, qMax(u.second, p + 1));
                if (st->canVerifyUnit(p)) ok.add(p, e);
                p = e;
            }
        // [merge-1] the waste cap: an unconfirmed network works on a few units at a time
        RangeSet allowed;
        if (candidateCapped(s, &allowed)) ok = ok.intersected(allowed);
        set = ok;
    };
    restrictTrust(cand);
    const qint64 pref = qBound<qint64>(16 * 1024, s->rs->preferredRequestSize(), 32LL << 20);
    const qint64 fileEnd = s->span >= 0 ? s->base + s->span : kHugeLen;

    // unknown size: one sequential request from the end of what we hold
    if (st->extent() < 0) {
        if (cand.isEmpty() || !s->reqs.isEmpty()) return false;
        out->off = cand.first();
        out->len = kHugeLen;
        out->sequential = true;
        return true;
    }
    if (s->sequentialOnly()) {
        if (cand.isEmpty() || !s->reqs.isEmpty()) return false;
        const qint64 first = cand.first();
        const qint64 redundant = first - s->base;
        int others = 0;
        for (const auto &o : m_slots) if (o.get() != s && slotReady(o.get()) && !o->sequentialOnly()) ++others;
        const qint64 allowance = qMax<qint64>(16LL << 20, (s->span > 0 ? s->span : 0) / 10);
        if (redundant > allowance && others > 0) return false;
        out->off = s->base;
        out->len = qMin(cand.runEnd(first), fileEnd) - s->base;
        out->sequential = true;
        return out->len > 0;
    }
    if (s->rs->forwardOnly()) {   // [slsk-1] one offset, then straight on to the end
        constexpr qint64 kSkip = 8LL << 20;   // so much already held may lie in its way
        if (cand.isEmpty()) return false;
        qint64 from = s->rs->streamPosition(), at = -1;
        if (from >= 0) from += s->base;
        if (!s->reqs.isEmpty()) from = qMax(from, s->reqs.last().end());
        if (from < 0) {
            // where it can go on longest; with others at work, the second half of that run (they come
            // from its beginning)
            Range best(0, 0);
            for (const Range &r : cand.ranges()) if (r.second - r.first > best.second - best.first) best = r;
            bool others = false;
            for (const auto &o : m_slots) if (o.get() != s && slotReady(o.get()) && slotUsable(o.get())) others = true;
            at = best.first;
            if (others) at = qMax(at, st->unitAt(at + (best.second - at) / 2).first);
        } else {
            for (const Range &r : cand.ranges()) {
                if (r.second <= from) continue;
                at = qMax(r.first, from);
                break;
            }
            if (at < 0 || at - from > kSkip) return false;   // it ends, and waits for its turn again if needed
        }
        qint64 end = qMin(qMin(cand.runEnd(at), at + pref), fileEnd);
        if (!s->trusted && !oneCopy()) end = qMin(end, qMax(st->unitAt(at).second, at + 1));   // [merge-1] the waste cap
        out->off = at;
        out->len = end - at;
        return out->len > 0;
    }
    // [slsk-1] A source that only goes forward (Soulseek) brings every byte ahead of it over its line, also those
    // another source has brought meanwhile. So the others take what lies elsewhere first, and then its run from the
    // end: the two meet, and nothing comes twice. (A slow machine saw eD2k overtake it from its own position, and
    // half of what both sent was thrown away.)
    RangeSet lane, ahead;   // the free run ahead of such a source; what it has asked for
    for (const auto &o : m_slots) {
        if (o.get() == s || !o->rs || !o->rs->forwardOnly() || !slotReady(o.get())) continue;
        qint64 from = o->rs->streamPosition();
        if (from >= 0) from += o->base;
        if (!o->reqs.isEmpty()) from = qMax(from, o->reqs.last().end());
        if (from < 0) continue;
        ahead.add(o->inflight());
        for (const Range &r : freeSet.ranges()) {
            if (r.second <= from) continue;
            if (r.first - from <= (8LL << 20)) lane.add(qMax(r.first, from), r.second);   // (as far as it skips)
            break;
        }
    }
    const auto fromTheEnd = [&](const RangeSet &set) {
        const Range last = set.ranges().last();
        const qint64 start = qMax(qMax(last.first, st->unitAt(last.second - 1).first), last.second - pref);
        out->off = start;
        out->len = last.second - start;
        return out->len > 0;
    };
    QList<SourceSlot *> peers;
    QList<RangeSet> peerAvail;
    for (const auto &o : m_slots)
        if (o.get() != s && slotReady(o.get())) { peers << o.get(); peerAvail << slotAvailability(o.get()); }
    // [slsk-1] (before the run of a forward-only source is left to it: a player, or the order, does not wait for it)
    // [dl-1] download order first (sequential / first and last); a priority, never a condition:
    // nothing of it in this source's candidates → rarest-first below
    qint64 bestPos = -1;
    if ((m_seq || m_firstLast || m_streamOn) && orderedStart(s, cand, peerAvail, &bestPos)) {   // [str-1] the players first
        const Range u = st->unitAt(bestPos);
        const qint64 end = qMin(qMin(cand.runEnd(bestPos), bestPos + pref), qMin(qMax(u.second, bestPos + 1), fileEnd));
        if (end > bestPos) {
            out->off = bestPos;
            out->len = end - bestPos;
            return true;
        }
        bestPos = -1;
    }
    if (!lane.isEmpty() && !cand.isEmpty()) {
        RangeSet elsewhere = cand;
        elsewhere.remove(lane);
        if (elsewhere.isEmpty()) return fromTheEnd(cand);
        cand = elsewhere;
    }
    if (cand.isEmpty()) {
        if (!endgame) return false;
        RangeSet dup = inflight;
        dup.remove(s->inflight());
        dup.remove(foreignOwned);
        if (streamRestricts()) dup = dup.intersected(m_streamUrgentWaiting);   // [str-1] what a player waits for, twice at most
        dup = dup.intersected(avail);
        // [slsk-1] only what is still missing: the rest of a request can hold what others brought meanwhile (one that
        // goes only forward reads past it), and fetching that again went on and on
        dup = dup.intersected(st->fetchTarget());
        restrictTrust(dup);
        if (dup.isEmpty()) return false;
        // [slsk-1] what a forward-only source has asked for: last, and from its end (unless a player waits for it)
        if (!ahead.isEmpty() && (!m_streamOn || dup.intersected(m_streamUrgentWaiting).isEmpty())) {
            RangeSet other = dup;
            other.remove(ahead);
            if (other.isEmpty()) return fromTheEnd(dup);
            dup = other;
        }
        const qint64 start = dup.first();
        const Range u = st->unitAt(start);
        const qint64 end = qMin(qMin(dup.runEnd(start), start + pref), qMin(qMax(u.second, start + 1), fileEnd));
        if (end <= start) return false;
        out->off = start;
        out->len = end - start;
        return true;
    }
    // rarest-first over units, preferring units already in progress
    const RangeSet target = st->fetchTarget();
    int bestProgress = 2, bestRarity = INT_MAX;
    int examined = 0;
    for (const Range &r : cand.ranges()) {
        for (qint64 p = r.first; p < r.second && examined < 400; ++examined) {
            const Range u = st->unitAt(p);
            const qint64 ue = qMin(r.second, qMax(u.second, p + 1));
            const bool inProgress = !target.contains(u.first, u.second) || inflight.intersects(u.first, u.second);
            const int prog = inProgress ? 0 : 1;
            int rarity = 0;
            for (const RangeSet &pa : peerAvail) if (pa.contains(p)) ++rarity;
            if (prog < bestProgress || (prog == bestProgress && rarity < bestRarity)) {
                bestProgress = prog;
                bestRarity = rarity;
                bestPos = p;
            }
            p = ue;
        }
        if (examined >= 400) break;
    }
    if (bestPos < 0) return false;
    const Range u = st->unitAt(bestPos);
    const qint64 end = qMin(qMin(cand.runEnd(bestPos), bestPos + pref), qMin(qMax(u.second, bestPos + 1), fileEnd));
    if (end <= bestPos) return false;
    out->off = bestPos;
    out->len = end - bestPos;
    return true;
}

// ============================================================================ [slsk-1] one copy

// A Soulseek user gives up a whole upload slot and sends the file in one go: not for a few pieces of a
// torrent whose peers are there. It helps when nobody in the swarm is.
bool Download::spareSource(const SourceSlot *s) const
{
    if (!m_torrent || s->desc.net != Net::Soulseek) return false;
    if (s->rs && s->rs->streamPosition() >= 0) return false;   // it sends already: go on
    return m_torrent->snap().peers + m_torrent->snap().seeds > 0;
}

bool Download::oneCopy() const
{
    // (a magnet that never gave its file list cannot check anything either: its part file is a file without a hash)
    return m_part && !m_torrent && !m_promoting && !m_rec.isBundle && m_part->scheme() == PartStore::NoUnits && hasNoChecksum();
}

bool Download::hasNoChecksum() const
{
    FileHashes h = m_rec.hashes;
    h.btih.clear();
    h.btFileIndex = -1;
    return h.isEmpty();
}

// The name of a part file belongs to one copy, for ever. Without a hash the first byte needs a name that never held
// one: an older record (power cut, restored database) that claims a part of the old file finds it gone, or as it was.
bool Download::needsNewPart() const
{
    return !m_partFresh && m_part && !m_torrent && !m_promoting && !m_streamOn && m_repairPath.isEmpty()
           && (m_partNoSum || hasNoChecksum()) && m_part->openChecked() && !copyHeld();
}

void Download::newPart()
{
    for (auto &s : m_slots) {
        cancelSlotRequests(s.get(), QStringLiteral("a new part file"));
        s->contributed.clear();
    }
    dropPreview();
    disconnect(m_part.get(), nullptr, this, nullptr);
    // a file the user had it continue, or that waits among the kept ones, stays as it is
    if (ownPartFile(m_part->path()) && !m_host->keptPart(m_part->path())) m_part->removeFile();
    else m_part->close();
    m_part.release()->deleteLater();   // (it may be the sender)
    m_partPath = freshPartPath();
    m_partFresh = true;
    m_partNoSum = false;
    m_copyKey.clear();
    m_copyPath.clear();
    m_copyMixed = false;
    m_restoreHeld = RangeSet();
    m_restoreVerified = RangeSet();
    createPartStore();
}

bool Download::copyHeld() const
{
    return m_part && m_part->heldBytes() + m_part->bufferedBytes() > 0;
}

// The only way for bytes into the part file. False: the source sends another copy than the held part is from,
// and no hash could tell the two apart.
bool Download::copyAccepts(const SourceSlot *s)
{
    const bool slsk = s->desc.net == Net::Soulseek;
    if (!m_partNoSum && hasNoChecksum()) m_partNoSum = true;
    if (!slsk && m_copyKey.isEmpty()) return true;   // no Soulseek here
    if (!copyHeld()) {
        m_copyKey = slsk ? s->key : QString();
        m_copyPath = slsk ? s->path : QString();
        m_copyLatin1 = slsk && s->rs && s->rs->descriptor().extra.value(QStringLiteral("latin1")).toBool();
        m_copyMixed = false;
        return true;
    }
    if (slsk && s->key == m_copyKey && s->path == m_copyPath) return true;
    if (hasNoChecksum()) return false;
    m_copyMixed = true;   // fine as long as there is a hash to check against (dropMixed)
    return true;
}

// Held from several copies, and the hash that was to prove them turned out wrong and was forgotten.
bool Download::dropMixed()
{
    if (!m_copyMixed || !m_part || m_torrent || m_promoting || !hasNoChecksum()) return false;
    qCInfo(lcEngine) << m_rec.id << "no hash is known any more: the whole file comes from one user, from the start";
    dropCopy();
    return true;
}

bool Download::ownPartFile(const QString &path) const
{
    const QString n = QFileInfo(path).fileName();
    return n == m_rec.id + QStringLiteral(".part")
           || (n.startsWith(m_rec.id + QLatin1Char('-')) && n.endsWith(QLatin1String(".part")) && n.size() == m_rec.id.size() + 14);
}

QString Download::freshPartPath() const
{
    return QDir(m_host->incompleteDir())
        .filePath(QStringLiteral("%1-%2.part").arg(m_rec.id).arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0')));
}

void Download::dropCopy()
{
    if (m_streamOn || !m_repairPath.isEmpty()) {   // (a cache is never stored; a repair has a hash)
        for (auto &s : m_slots) {
            cancelSlotRequests(s.get(), QStringLiteral("another copy"));
            s->contributed.clear();
        }
        m_copyKey.clear();
        m_copyPath.clear();
        m_copyMixed = false;
        m_part->discardUnverified();
    } else {
        newPart();
    }
    persist(true);
}

// Part files of copies that this download gave up, left by a stop at the wrong moment.
void Download::removeStaleParts() const
{
    const QStringList names = {m_rec.id + QStringLiteral(".part"), m_rec.id + QStringLiteral("-*.part")};
    removeStaleParts(QDir(m_host->incompleteDir()).entryInfoList(names, QDir::Files));
}

// [freeze-611] the same with the files of the incomplete folder listed once for every download (DownloadEngine::start):
// `l` may hold any files, only the ones the rule below names go
void Download::removeStaleParts(const QFileInfoList &l) const
{
    const QString mine = QFileInfo(partPath()).fileName();   // (not the path: the folder can have two, a link for one)
    if (!ownPartFile(mine)) return;
    for (const QFileInfo &fi : l)
        if (ownPartFile(fi.filePath()) && fi.fileName().compare(mine, Qt::CaseInsensitive) != 0 && !m_host->keptPart(fi.filePath())
            && !m_host->partInList(fi.filePath(), this))
            QFile::remove(fi.absoluteFilePath());
}

// May this user be asked? Everybody while nothing is held; then only the one the held part is from,
// until that one has been away for long.
bool Download::copyUsable(const SourceSlot *s, qint64 now) const
{
    if (!m_copyKey.isEmpty() && s->key == m_copyKey) return true;
    const qint64 held = m_part->heldBytes() + m_part->bufferedBytes();
    const SourceSlot *cur = m_copyKey.isEmpty() ? nullptr : slotFor(m_copyKey);
    if (cur && !cur->reqs.isEmpty()) return false;
    const bool slsk = s->desc.net == Net::Soulseek;
    // (the copies of other networks matched by name and size wait for what can check them, as before)
    if (!slsk && !s->trusted && !m_rec.hashes.isEmpty()) return false;
    if (held == 0) return true;
    if (!slsk && m_copyKey.isEmpty()) return true;   // the held part is the web links' copy
    // (not in the list any more, as after a restart with an older database: waited for like one who is away)
    if (!m_copyKey.isEmpty() && (m_banned.contains(m_copyKey) || (cur && (cur->banned || cur->strikes >= m_host->tuning().strikesToBan))))
        return true;
    // fifth review, Q: whichever network the held part came over, its source stays away: another copy, from the start
    return now - qMax(m_copyDataMs, m_activatedMs) > m_host->tuning().copyPatienceMs
                                                      + held * 1000 / qMax(1, m_host->tuning().copyRefetchBps);
}

bool Download::chooseCopy(QList<SourceSlot *> &ready)
{
    bool other = false;   // a source of another network that this download trusts without a hash (a web link)
    SourceSlot *first = nullptr, *cur = nullptr;
    for (SourceSlot *s : std::as_const(ready)) {
        if (!m_copyKey.isEmpty() && s->key == m_copyKey) {
            if (!copyHeld() || s->path == m_copyPath) cur = s;
            else closeSlot(s, false, TypedText::outside(QStringLiteral("not needed")));   // opened again with the path of the held part
        }
        else if (s->desc.net == Net::Soulseek) { if (!first) first = s; }
        else other = true;
    }
    if (!cur && (other || !first)) {
        ready.erase(std::remove_if(ready.begin(), ready.end(), [](SourceSlot *s) { return s->desc.net == Net::Soulseek; }), ready.end());
        // fifth review, Q: the held part is a user's who stayed away, and a web link is there: it starts again
        if (!other || m_copyKey.isEmpty() || !copyHeld()) return true;
        for (const auto &s : m_slots) if (!s->reqs.isEmpty()) { ready.clear(); return true; }
        if (m_part->bufferedBytes() > 0) { ready.clear(); return true; }
        qCInfo(lcEngine) << m_rec.id << "no hash is known: the user of the held part stayed away, the file comes from the start"
                         << "from the other sources";
        dropCopy();
        return false;
    }
    if (cur) {
        ready = {cur};
        return true;
    }
    for (const auto &s : m_slots) if (!s->reqs.isEmpty()) { ready.clear(); return true; }
    if (m_part->bufferedBytes() > 0) { ready.clear(); return true; }   // still being written
    const bool drop = copyHeld();
    qCInfo(lcEngine) << m_rec.id << "no hash is known: the whole file comes from one user"
                     << (drop ? "now, from the start (the other user stayed away)" : "");
    if (drop) dropCopy();
    m_copyKey = first->key;
    m_copyPath = first->path;
    m_copyDataMs = nowMs();
    m_dirtyBlob = true;
    ready = {first};
    QTimer::singleShot(0, this, [this, key = m_copyKey] {   // leave the queues of the others
        if (m_copyKey != key || !oneCopy()) return;
        for (auto &s : m_slots)
            if (s->rs && s->key != key && s->desc.net == Net::Soulseek) closeSlot(s.get(), false, TypedText::outside(QStringLiteral("not needed")));
    });
    return !drop;
}

void Download::issue(SourceSlot *s, const Request &rIn)
{
    Request r = rIn;
    r.startMs = r.lastDataMs = nowMs();
    if (Store *st = store()) {
        const qint64 u = st->unitAt(r.off).first;
        // [aich-616] r3 only a source that has the whole unit owns it: one that has a few of its blocks (an AICH re-fetch
        // of scattered blocks) held the rest away from every other source for ever
        if (m_isolated.contains(u) && !m_unitOwner.contains(u) && slotAvailability(s).contains(u, st->unitAt(r.off).second))
            m_unitOwner.insert(u, s);
    }
    s->reqs << r;
    if (s->slowSinceMs == 0) s->slowSinceMs = r.startMs;
    RangeSource *rs = s->rs;
    rs->request(r.off - s->base, r.len);
}

void Download::checkTimeouts(qint64 now)
{
    for (auto &sp : m_slots) {
        SourceSlot *s = sp.get();
        if (!s->rs || s->reqs.isEmpty()) continue;
        for (const Request &r : std::as_const(s->reqs)) {
            if (now - r.lastDataMs > m_host->tuning().requestTimeoutMs) {
                ++s->failures;
                // [aich-616] r2 an isolated unit's owner that stopped sending gives the unit up: another ready source may
                // fetch it (pickChunk prefers one that did not send the failed copy). Kept, a stalled owner that stays
                // connected held the unit for ever (its failure count starts again at each state change)
                for (auto it = m_unitOwner.begin(); it != m_unitOwner.end();) it = (it.value() == s) ? m_unitOwner.erase(it) : std::next(it);
                cancelSlotRequests(s, QStringLiteral("request timed out"));
                if (s->failures >= 3) closeSlot(s, true, MX_TT("Timed Out"));
                break;
            }
        }
    }
}

void Download::replaceSlowSources(qint64 now)
{
    const Tuning &t = m_host->tuning();
    SourceSlot *fast = nullptr;
    int fastRate = 0;
    for (auto &sp : m_slots) {
        if (!slotReady(sp.get())) continue;
        const int r = sp->rate.rate(now, 5);
        if (r > fastRate) { fastRate = r; fast = sp.get(); }
    }
    if (!fast) return;
    const bool fastStarved = fast->reqs.size() < qBound(1, fast->rs->maxPendingRequests(), 16);
    for (auto &sp : m_slots) {
        SourceSlot *s = sp.get();
        if (s == fast || !s->rs || s->reqs.isEmpty()) { if (s->reqs.isEmpty()) s->slowSinceMs = 0; continue; }
        if (s->priority > 0) continue;   // [glue-2] the user wants this one
        const int r = s->rate.rate(now, 10);
        if (r >= t.slowRateBps) { s->slowSinceMs = 0; continue; }
        if (s->slowSinceMs == 0) s->slowSinceMs = now;
        if (now - s->slowSinceMs < t.slowForMs) continue;
        if (!fastStarved || fastRate < qMax(20 * 1024, 8 * qMax(r, 1))) continue;
        if (s->lastReplacedMs && now - s->lastReplacedMs < 3LL * t.slowForMs) continue;
        qCInfo(lcEngine) << m_rec.id << "replacing slow source" << userText(s->key) << "(" << r << "B/s vs" << fastRate << "B/s)";
        cancelSlotRequests(s, QStringLiteral("slow"));
        s->holdUntilMs = now + t.slowHoldMs;
        s->lastReplacedMs = now;
        s->slowSinceMs = 0;
    }
}

void Download::cancelRedundant()
{
    Store *st = store();
    if (!st) return;
    const RangeSet target = st->fetchTarget();
    for (auto &sp : m_slots) {
        SourceSlot *s = sp.get();
        if (s->reqs.isEmpty()) continue;
        bool allRedundant = true;
        for (const Request &r : std::as_const(s->reqs)) {
            if (r.sequential && st->extent() < 0) { allRedundant = false; break; }
            if (target.intersects(r.off + r.got, r.end())) { allRedundant = false; break; }
        }
        if (allRedundant) cancelSlotRequests(s, QStringLiteral("endgame: already received elsewhere"));
    }
}

// ============================================================================ verification results

void Download::onUnitVerified(qint64 s, qint64 e)
{
    if (m_suspect.intersects(s, e)) {   // [safe-1] proven now
        m_suspect.remove(s, e);
        m_dirtyBlob = true;
    }
    const QSet<QString> struck = m_struck.take(s);   // [aich-616] r4 only those struck are forgiven
    m_failedBy.remove(s);
    m_failsNoVerdict.remove(s);
    m_isolated.remove(s);
    m_unitOwner.remove(s);
    m_aichProven.remove(s);   // [aich-616]
    forgetAichUnit(s);
    // [up-1] judged by a provisional set: data of sources other than the set's sender that matches it
    // corroborates the set; data of its sender alone proves nothing about the others
    bool providerOnly = m_ed2kProvisional && m_part && m_part->scheme() == PartStore::Ed2kParts;
    if (providerOnly) {
        bool any = false;
        for (auto &sp : m_slots)
            if (sp->contributed.coveredIn(s, e) > 0) {
                any = true;
                if (sp->key != m_ed2kSetProvider) providerOnly = false;
            }
        if (!any) providerOnly = false;
        if (!providerOnly && !m_provisionalCorroborated) {
            m_provisionalCorroborated = true;
            qCInfo(lcEngine) << m_rec.id << "the provisional hash set is corroborated: data of other sources matches it";
            const QList<qint64> deferred = m_deferredBlackBox;   // their good data is on disk: judge them now
            m_deferredBlackBox.clear();
            for (qint64 u : deferred) checkBlackBox(u, {});
        }
    }
    const bool blackBox = m_blackBox.contains(s);   // it decides about the earlier contributors
    if (blackBox && providerOnly && !m_provisionalCorroborated) m_deferredBlackBox << s;
    else if (blackBox) checkBlackBox(s, struck);
    for (auto &sp : m_slots) {
        SourceSlot *src = sp.get();
        const qint64 n = src->contributed.coveredIn(s, e);
        if (n <= 0) continue;
        if (!blackBox && struck.contains(src->key) && src->strikes > 0 && !src->banned) {
            --src->strikes;   // it delivered good data for the same unit: forgive
            m_strikes.insert(src->key, src->strikes);
        }
        src->contributed.remove(s, e);
        src->verifiedBytes += n;
        m_verifiedByNet[int(src->desc.net)] += n;
        src->failures = 0;
        if (!src->trusted) candidateConfirmed(src);
    }
    m_dirtyBlob = true;
    markDirty();
    QTimer::singleShot(0, this, [this] { maybeComplete(); });
}

void Download::onUnitFailed(qint64 s, qint64 e)
{
    QList<SourceSlot *> contributors, untrusted;
    for (auto &sp : m_slots) {
        if (!sp->contributed.intersects(s, e)) continue;
        contributors << sp.get();
        if (!sp->trusted) untrusted << sp.get();
    }
    const RangeSet kept = m_aichReclaimed.take(s);   // [aich-616] r2 the failure drops the kept bytes too
    const bool aichKept = !kept.isEmpty();
    // [aich-616] r3 who wrote what of the unit in this attempt (forgotten below), what that says after kept blocks, and
    // who wrote the bytes the next recovery looks at: the kept bytes' writers and this attempt's
    QHash<QString, RangeSet> wrote;
    for (SourceSlot *c : std::as_const(contributors)) wrote.insert(c->key, c->contributed.intersected(s, e));
    QString oneSender;
    const AichAfterKept after = aichKept ? judgeAichRefetch(s, e, kept, wrote, &oneSender) : AichAfterKept::Off;
    if (m_part && !m_torrent) {
        QHash<QString, RangeSet> next;
        if (aichKept)
            for (auto it = m_aichWrote.value(s).constBegin(); it != m_aichWrote.value(s).constEnd(); ++it)
                if (const RangeSet k = it.value().intersected(kept); !k.isEmpty()) next.insert(it.key(), k);
        for (auto it = wrote.constBegin(); it != wrote.constEnd(); ++it)
            if (!it.value().isEmpty()) next[it.key()].add(it.value());
        m_aichWrote.insert(s, next);
    }
    ++m_unitFailures;
    m_failedUnitBytes += e - s;
    // [aich-616] r4 decided before the senders' ranges are forgotten: a strike only on proof, for the units AICH works on
    // (an eD2k part with a trusted root) and an isolated unit that failed with several senders, both with a black box
    const bool boxed = blackBoxRecords(s, e, contributors);
    const bool proofOnly = boxed && !m_ed2kProvisional && m_part->scheme() == PartStore::Ed2kParts && m_rec.hashes.aich.size() == 20;
    const int failsNoVerdict = ++m_failsNoVerdict[s];
    if (m_part && !m_torrent && !contributors.isEmpty() && untrusted.isEmpty()) recordBlackBox(s, e, contributors);
    for (SourceSlot *c : std::as_const(contributors)) c->contributed.remove(s, e);
    qCInfo(lcEngine) << m_rec.id << "unit" << s << "-" << e << "failed verification;" << contributors.size() << "contributors";
    if (m_suspect.intersects(s, e)) {
        // [safe-1] it holds bytes written before an unclean stop that no check had proven: the disk lost
        // them (a sync it did not do); nobody is blamed, the unit is fetched again
        qCInfo(lcEngine) << m_rec.id << "the unit held bytes from before the unclean stop: nobody is blamed";
        m_suspect.remove(s, e);
        m_unitOwner.remove(s);
        m_dirtyBlob = true;
        markDirty();
        emit needsSchedule();
        return;
    }
    if (contributors.isEmpty() && !m_repairPath.isEmpty()) {
        // [ver-1] a finished file repaired in place: these bytes came from the disk, not from a source
        m_unitOwner.remove(s);
        m_dirtyBlob = true;
        markDirty();
        emit needsSchedule();
        return;
    }
    if (m_ed2kProvisional && !m_provisionalCorroborated && m_part && m_part->scheme() == PartStore::Ed2kParts) {
        // [up-1] judged by a set nobody vouches for: the set may be the liar, not the senders. No
        // strikes; the second failure drops the set (its sender's sets are not used again) and the
        // data is checked at the next level (trusted hashes, the whole file)
        ++m_provisionalFailures;
        qCInfo(lcEngine) << m_rec.id << "unit failed against the provisional hash set (" << m_provisionalFailures << "): no strikes";
        if (m_provisionalFailures >= 2) dropProvisionalSet(QStringLiteral("parts of other sources do not match it"));
        m_unitOwner.remove(s);
        m_dirtyBlob = true;
        markDirty();
        emit needsSchedule();
        return;
    }
    // [aich-616] r4 the AICH branches come first: with kept bytes a candidate's copy is judged as any source's (M2: an
    // honest candidate that fetched again a block a wrong root rejected was banned for the root's kept block)
    if (aichKept && after == AichAfterKept::OneSender) {
        // [aich-616] r3 every byte of the unit came from one source, the kept ones in the first attempt and the blocks
        // fetched again in this one: the part hash says that source sent a wrong byte, whatever the root says. It is
        // banned as an isolated re-fetch that failed again; AICH stays on and the part is recovered again (the proven
        // hashes keep the blocks that match them again), its bad blocks now from another source
        SourceSlot *x = slotFor(oneSender);
        qCInfo(lcEngine) << m_rec.id << "unit" << s << "failed again after an AICH recovery kept blocks; every byte of it came from"
                         << userText(oneSender);
        if (x && !x->trusted) candidateFailed(x, MX_TT("Did not match: a block failed the check"));
        else if (x) ban(x, MX_TT("File Mismatch (002/004): isolated re-fetch failed again"));
        m_isolated.insert(s);
    } else if (aichKept && after == AichAfterKept::Again) {
        // [aich-616] r3 each bad block came again from a source that had sent it the first time, and the kept bytes came
        // from others too: whether those sources or the root are wrong is not known (an honest source that sent a block
        // where a wrong root is wrong sends it the same way twice). Nobody is blamed, AICH stays on, and the part is
        // recovered again once (m_aichAgain) with its bad blocks fetched from the sources that sent them only when no
        // other source can (m_aichAvoid); failing again after that it goes as below
        qCInfo(lcEngine) << m_rec.id << "unit" << s << "failed again after an AICH recovery kept blocks, its bad blocks sent again by"
                         << "their first senders: nobody is blamed, the part is recovered again";
        ++m_aichAgain[s];
        for (auto it = wrote.constBegin(); it != wrote.constEnd(); ++it) m_aichAvoid[s].insert(it.key());
        m_isolated.insert(s);
    } else if (aichKept) {
        // [aich-616] r2 the unit held bytes an AICH recovery kept on the root's word, and (r3) a block found bad came again
        // from a source that had not sent it before, or who sent what is not known (after a restart): a wrong root (a
        // link's wrong h=) keeps wrong bytes that way. Who sent the rest is not blamed for this failure (no strike, no
        // isolation ban; the black box recorded them and judges them once the part verifies), the root is not used for
        // the download any more, and the unit stays isolated: the next attempt is the whole part, no kept byte, from
        // one source when one with the whole part is ready ([aich-616] r4 pickChunk keeps partial sources out then),
        // which is blamed by the rules below if it fails
        qCInfo(lcEngine) << m_rec.id << "unit" << s << "failed again after an AICH recovery kept blocks: its senders are not blamed";
        m_unitOwner.remove(s);
        switchAichOff(QStringLiteral("part %1 failed its hash check again after AICH recovery kept blocks").arg(s / PartStore::Ed2kPart));
        m_dirtyBlob = true;
        markDirty();
        emit needsSchedule();
        return;
    } else if (!untrusted.isEmpty()) {
        // [merge-1] the judge said no: that source is banned; its network is dropped after a few
        for (SourceSlot *c : untrusted) candidateFailed(c, MX_TT("Did not match: a block failed the check"));
    } else if (contributors.size() == 1 && m_isolated.contains(s)) {
        ban(contributors.first(), MX_TT("File Mismatch (002/004): isolated re-fetch failed again"));
    } else if (failsNoVerdict <= kFailsNoVerdict && (proofOnly || (boxed && m_isolated.contains(s)))) {
        // [aich-616] r4 no strike at the failure: a strike only on proof. For an eD2k part with a trusted root the black
        // box recorded every sender's ranges and judges them once the part verifies (checkBlackBox strikes or bans
        // whoever sent a wrong byte, nobody else); before, every sender was struck at once, and an honest source that
        // shared parts with a liar was banned when three of them failed before the first verdict. An isolated unit that
        // failed with several senders (isolation was not achieved: no source with the whole unit was ready) strikes
        // nobody either, on any network with a black box. Without one: strikes as before. Bound: after
        // kFailsNoVerdict failures of the unit without a verdict its failures strike as before
        qCInfo(lcEngine) << m_rec.id << "unit" << s << "failed: no strike, the black box judges its senders once it verifies";
        for (SourceSlot *c : contributors) m_failedBy[s].insert(c->key);   // the re-fetch goes to another source first
        m_isolated.insert(s);
    } else {
        for (SourceSlot *c : contributors) {
            strike(c, MX_TT("File Mismatch (002/004)"));
            m_failedBy[s].insert(c->key);
            m_struck[s].insert(c->key);
        }
        m_isolated.insert(s);
    }
    m_unitOwner.remove(s);
    startAichRecovery(s, e);   // [aich-616] the blame above stays as it was; only what is fetched again can shrink
    m_dirtyBlob = true;
    markDirty();
    emit needsSchedule();
}

void Download::onUnitAbandoned(qint64 s, qint64 e)
{
    for (auto &sp : m_slots) {
        sp->contributed.remove(s, e);
        for (const Request &r : std::as_const(sp->reqs))
            if (r.off < e && r.end() > s) { cancelSlotRequests(sp.get(), QStringLiteral("unit no longer needed")); break; }
    }
    emit needsSchedule();
}

void Download::onStoreError(const QString &text, bool diskFull)
{
    qCWarning(lcEngine).noquote() << m_rec.id << "store error:" << valuesMarked(m_rec, m_partPath, text);
    setError(diskFull ? MX_TT("Disk full") : TypedText::either(text), true);
}

// ============================================================================ discovery

void Download::findSources(bool force)
{
    if (!m_active || isFinished() || askHolds()) return;   // [ask-files] the other networks wait for the choice
    const qint64 now = nowMs();
    // [engine-4] the re-ask interval is the download's Auto Find Sources setting (original WinMX "AFS"):
    // a fixed period, 0 = never by itself (only on start, network up, new hashes, "Find Sources Now")
    qint64 interval = m_host->tuning().findSourcesBaseMs;
    if (interval <= 0) {
        const int afs = effectiveAfs();
        interval = afs > 0 ? qint64(afs) * m_host->tuning().afsMinuteMs : -1;
    }
    FileHashes h = m_rec.hashes;
    h.mergeFrom(m_hinted);
    if (m_rec.hashes.aich.isEmpty()) h.aich.clear();   // [aich-615] r2 no unconfirmed AICH root (see openSource)
    const QByteArray key = QCborValue::fromVariant(h.toVariant()).toCbor();
    if (!force && (interval < 0 || (m_lastFindMs && now - m_lastFindMs < interval))) return;
    if (force && m_lastFindMs && now - m_lastFindMs < 2000 && key == m_lastFindKey) return;   // debounce bursts
    m_lastFindMs = now;
    m_lastAskMs = now;
    m_lastFindKey = key;
    if (!force) ++m_findRound;
    const qint64 size = m_rec.isBundle ? 0 : m_rec.size;
    for (NetworkPlugin *p : m_host->plugins()) {
        if (!(p->capabilities() & NetworkPlugin::CanFindSources) || !m_host->pluginUsable(p)) continue;
        p->findSources(m_rec.id, h, size, networkName());   // [iss-12] the name the networks know
        if (netUsesHashOf(p->net(), h) && p->net() != Net::Http) m_askedNets.insert(int(p->net()));
    }
    markDirty();
}

void Download::networkCameUp(NetworkPlugin *p)
{
    if (!m_active || isFinished() || !p || !m_host->pluginUsable(p) || askHolds()) return;   // [ask-files]
    FileHashes h = m_rec.hashes;
    h.mergeFrom(m_hinted);
    if (m_rec.hashes.aich.isEmpty()) h.aich.clear();   // [aich-615] r2 no unconfirmed AICH root (see openSource)
    if ((p->capabilities() & NetworkPlugin::CanSearch) && !m_nameSearchRunning && m_nameSearches > 0 && m_nameSearches < 6
        && !m_nameSearchNets.contains(p->net())) {
        // [engine-4] a keyword network that was not up for the last size+name search: search again soon
        m_nextNameSearchMs = qMin(m_nextNameSearchMs, nowMs() + 5000);
    }
    if (m_torrent && p->net() == Net::BitTorrent && m_host->backend()) {
        // [engine-4] the DHT was not up when the torrent was added: announce now instead of in 15 min
        m_host->backend()->reannounce(m_torrentId);
        m_lastReannounceMs = nowMs();
    }
    if (p->capabilities() & NetworkPlugin::CanFindSources) {
        p->findSources(m_rec.id, h, m_rec.isBundle ? 0 : m_rec.size, networkName());
        if (netUsesHashOf(p->net(), h) && p->net() != Net::Http) m_askedNets.insert(int(p->net()));
        m_lastAskMs = nowMs();
    }
    if ((p->capabilities() & NetworkPlugin::CanHashLinks) && !m_rec.hashes.isEmpty()) p->lookupHashLinks(m_rec.hashes, m_rec.size);
}

void Download::stopFindSources()
{
    for (NetworkPlugin *p : m_host->plugins())
        if (p->capabilities() & NetworkPlugin::CanFindSources) p->stopFindSources(m_rec.id);
}

void Download::lookupHashLinks()
{
    if (m_rec.hashes.isEmpty() || askHolds()) return;   // [ask-files]
    if (HashLinksDao *links = m_host->links()) {
        for (const HashLinkRecord &r : links->find(m_rec.hashes, m_rec.isBundle ? -1 : (m_rec.size > 0 ? m_rec.size : -1))) {
            const bool ours = r.origin == QLatin1String("library") || r.origin == QLatin1String("download");
            learnHashes(r.hashes, ours, QStringLiteral("local hash link (%1)").arg(r.origin));
        }
    }
    for (NetworkPlugin *p : m_host->plugins())
        if ((p->capabilities() & NetworkPlugin::CanHashLinks) && m_host->pluginUsable(p))
            p->lookupHashLinks(m_rec.hashes, m_rec.size);
}

void Download::publishLinks(const FileHashes &all)
{
    if (kindCount(all) < 2) return;
    const QString key = QString::fromLatin1(QCborValue::fromVariant(all.toVariant()).toCbor().toHex());
    if (m_publishedLinks.contains(key)) return;
    m_publishedLinks.insert(key);
    if (HashLinksDao *links = m_host->links()) links->upsert(all, m_rec.isBundle ? -1 : m_rec.size, networkName(), QStringLiteral("download"));
    const quint32 off = folderNetsOff();   // [net-611] G5: not on a network switched off for its folder
    for (NetworkPlugin *p : m_host->plugins())
        if ((p->capabilities() & NetworkPlugin::CanHashLinks) && m_host->pluginUsable(p) && !(off & FolderNets::bit(p->net())))
            p->publishHashLinks(all, m_rec.size, networkName());
}

// [net-611] the networks switched off for the folder this download is saved into (Shared Files)
quint32 Download::folderNetsOff() const
{
    Library *lib = m_host->library();
    if (!lib) return 0;
    const QString target = !m_rec.savePath.isEmpty() ? m_rec.savePath
                         : !m_rec.saveDir.isEmpty()  ? m_rec.saveDir
                         : m_host->settings() ? m_host->settings()->s(keys::transfers::IncomingDir) : QString();
    return target.isEmpty() ? 0 : lib->netsOffAt(target);
}

// ============================================================================ completion

void Download::maybeComplete()
{
    if (m_completing || isFinished() || !m_active || askHolds()) return;   // [ask-files] wanting nothing is not finished
    if (streamRestricts()) return;   // [str-1] a stream's cache never becomes a finished file
    if (m_torrent) {
        if (!m_torrent->hasMetadata() || !m_torrent->snap().finished || m_torrent->reservedCount() != 0) return;
        if (m_checkFirst) return;   // [safe-1] the recheck decides first
        // [del-611] its files are being moved (Change Destination): it completes where they are when the move is done (the
        // row, the library, the sharing and the record would get the folder they leave); a move is not started once the
        // completion began (setTarget)
        if (!m_movingTo.isEmpty()) return;
        // [merge-1] "finished" alone is not enough: right after a promotion the snapshot can still be the
        // metadata-only one (no file wanted = finished) before the recheck; every wanted file must be done
        const TorrentSnapshot &sn = m_torrent->snap();
        // [bundle-1] the snapshot shows the files it wants now (a widening reaches the backend's report a moment later)
        for (int i : wantedNow())
            if (i < sn.files.size() && sn.files.at(i).priority <= 0) return;
        bool wanted = false;
        for (int i = 0; i < sn.files.size(); ++i) {
            if (m_torrent->isPadFile(i) || sn.files.at(i).priority <= 0) continue;
            wanted = true;
            if (sn.files.at(i).done >= 0 && sn.files.at(i).done < sn.files.at(i).size) return;
        }
        if (wanted) completeTorrent();
        return;
    }
    if (!m_part || m_part->extent() < 0 || m_part->hasError()) return;
    if (!m_part->openChecked()) return;   // [slsk-1] a record can claim what the file no longer holds
    if (m_part->bufferedBytes() > 0) return;
    if (m_repairWhole) return;   // [ver-1] damage only the whole-file checksum shows: block hashes first
    if (dropMixed()) {   // [slsk-1]
        emit needsSchedule();
        return;
    }
    if (m_part->fullyVerified()) {
        finalizePart();
        return;
    }
    if (m_part->fullyHeld() && m_part->verifyingCount() == 0) {
        if (m_awaitHashSetUntil && nowMs() < m_awaitHashSetUntil) return;
        finalizePart();
    }
}

void Download::finalizePart()
{
    m_completing = true;
    closeAllSources(QStringLiteral("done"));
    stopFindSources();
    setState(TransferState::Verifying, transferStateTyped(TransferState::Verifying));
    const bool verify = !m_host->settings() || m_host->settings()->b(keys::transfers::VerifyCompleted);
    const bool fine = m_part->fullyVerified();
    if (fine && !verify) {
        finishPart(m_rec.hashes, {}, {}, false);
        return;
    }
    m_finishPhase = Finishing::FinalCheck;   // [api-2]
    m_part->finalCheck([this, fine](const PartStore::FinalResult &r) {
        if (m_quitting) return;   // [safe-1] cancelled by the quit: it runs again at the next start
        if (m_removing) return;   // [api-2] cancelled by a removal: the download is gone
        if (!r.ok) {
            m_completing = false;
            setError(r.error.isEmpty() ? MX_TT("Cannot read the downloaded file") : TypedText::either(r.error), true);
            return;
        }
        // every known hash kind is checked; [merge-1] a kind that only a confirmed name-and-size
        // candidate brought (not the judge's) that disagrees is reported, it does not fail the file
        QStringList mismatch, foreign;
        const FileHashes &t = m_rec.hashes;
        const FileHashes &cc = m_confirmedClaims;
        auto cmp = [&](const QByteArray &a, const QByteArray &b, const QByteArray &claimed, const char *n) {
            if (a.isEmpty() || b.isEmpty() || a == b) return;
            (!claimed.isEmpty() && claimed == a ? foreign : mismatch) << QLatin1String(n);
        };
        cmp(t.ed2k, r.hashes.ed2k, cc.ed2k, "ed2k");
        cmp(t.sha1, r.hashes.sha1, cc.sha1, "sha1");
        cmp(t.sha256, r.hashes.sha256, cc.sha256, "sha256");
        cmp(t.md5, r.hashes.md5, cc.md5, "md5");
        cmp(t.blake3, r.hashes.blake3, cc.blake3, "blake3");
        cmp(t.tth, r.hashes.tth, cc.tth, "tth");
        cmp(t.aich, r.hashes.aich, cc.aich, "aich");
        // the judge's kinds all agree: a disagreeing kind of another network is that copy's fault
        if (mismatch.isEmpty() && !foreign.isEmpty()) {
            m_completionNote = disagreementNote(foreign);
            qCWarning(lcEngine).noquote() << m_rec.id << "complete, but" << m_completionNote;
            forgetKinds(foreign);
            for (const QString &k : std::as_const(foreign)) m_confirmedFrom.remove(k);
            if (dropMixed()) {   // [slsk-1] that was the only hash
                m_completing = false;
                updateStatus();
                openMoreSources();
                emit needsSchedule();
                return;
            }
        }
        if (!mismatch.isEmpty()) mismatch << foreign;
        if (!mismatch.isEmpty()) {
            if (fine && m_ed2kProvisional) {
                // every part matched a set that reduces to no trusted hash, the file does not: the set lied
                qCWarning(lcEngine) << m_rec.id << "all parts matched the provisional hash set but the file hashes differ:" << mismatch;
                // [up-1] its own data matched its own set and makes another file: that is the data's fault
                if (SourceSlot *p = slotFor(m_ed2kSetProvider); p && p->verifiedBytes > 0)
                    ban(p, MX_TT("File Mismatch: the parts it sent and its part hash set describe another file"));
                dropProvisionalSet(QStringLiteral("its part hash set does not describe the wanted file"));
                wholeFileFailed(mismatch);
                return;
            }
            if (fine) {
                setError(MX_TT("File Mismatch (002/004)"), true);
                m_completing = false;
                qCWarning(lcEngine) << m_rec.id << "all units verified but whole-file hashes differ:" << mismatch;
                return;
            }
            wholeFileFailed(mismatch);
            return;
        }
        if (!fine) creditWholeFile();   // [engine-4] no units: the whole file verified at once
        m_part->markAllVerified();
        // [ver-1] a file that had no checksum before cannot be verified later (its hashes are those of
        // whatever arrived); one that had: the block hashes of the checked file are kept for Verify File
        const FileHashes &id = m_rec.hashes;
        const bool hadSum = !id.ed2k.isEmpty() || !id.sha1.isEmpty() || !id.sha256.isEmpty() || !id.md5.isEmpty()
                            || !id.tth.isEmpty() || !id.aich.isEmpty() || !id.blake3.isEmpty();
        if (!hadSum) m_noChecksum = true;
        else if (!m_rec.hashes.conflicts(r.hashes)) keepBlockHashes(r.tthUnit, r.tthLevel, r.ed2kParts, r.hashes);
        setCheckFirst(false);   // [safe-1] every byte was just checked
        finishPart(r.hashes, r.ed2kParts, r.aichParts, true);
    }, !m_rec.hashes.blake3.isEmpty());
}

void Download::wholeFileFailed(const QStringList &mismatch)
{
    m_completing = false;
    ++m_wholeFileFailures;
    qCWarning(lcEngine) << m_rec.id << "whole-file verification failed (" << mismatch.join(QLatin1Char(',')) << ") attempt"
                        << m_wholeFileFailures;
    if (!m_suspect.isEmpty() && m_part) {
        // [safe-1] the file holds bytes from before an unclean stop that no block hash could prove: the
        // disk may have lost them; nobody is blamed, everything not verified is fetched again
        qCInfo(lcEngine) << m_rec.id << "the file held bytes from before the unclean stop: nobody is blamed";
        --m_wholeFileFailures;
        m_suspect.clear();
        for (auto &sp : m_slots) sp->contributed.clear();
        m_part->discardUnverified();
        persist(true);
        updateStatus();
        openMoreSources();
        emit needsSchedule();
        return;
    }
    QList<SourceSlot *> contributors;
    for (auto &sp : m_slots) if (!sp->contributed.isEmpty()) contributors << sp.get();
    // [engine-4] candidates used provisionally are the suspects: ban them, reject their claim and
    // start over without them (their bytes cannot be told apart from the others' without units)
    QList<SourceSlot *> untrusted;
    for (SourceSlot *c : std::as_const(contributors)) if (!c->trusted) untrusted << c;
    if (!untrusted.isEmpty()) {
        for (SourceSlot *c : std::as_const(untrusted)) candidateFailed(c, MX_TT("File Mismatch: the candidate has a different file"));
        if (!m_provisionalClaim.isEmpty()) {
            m_rejected << m_provisionalClaim;
            if (m_provisionalClaim.matches(m_hinted)) { m_rejected << m_hinted; m_hinted = FileHashes(); }
        }
        qCWarning(lcEngine) << m_rec.id << "provisional candidates failed the whole-file check:" << untrusted.size() << "banned";
        m_provisionalClaim = FileHashes();
        m_provisional = false;
        m_awaitHashSetUntil = 0;
        for (SourceSlot *c : std::as_const(contributors)) c->contributed.clear();
        m_part->discardUnverified();
        persist(true);
        updateStatus();
        openMoreSources();
        emit needsSchedule();
        return;
    }
    // 1) a finer hash set may still come and locate the bad part: wait for it (once)
    const bool setPossible = (!m_rec.hashes.ed2k.isEmpty() && m_rec.size >= PartStore::Ed2kPart && m_ed2kParts.isEmpty())
                             || (!m_rec.hashes.tth.isEmpty() && m_tthLeaves.isEmpty());
    if (setPossible && m_wholeFileFailures == 1) {
        m_awaitHashSetUntil = nowMs() + 5 * 60 * 1000;
        setState(TransferState::Verifying, MX_TT("Waiting for hash set..."));
        findSources(true);
        for (SourceSlot *c : contributors) strike(c, MX_TT("whole-file mismatch"));
        markDirty(true);
        openMoreSources();
        return;
    }
    m_awaitHashSetUntil = 0;
    // 2) restart, one source at a time, so the next failure names the culprit
    for (SourceSlot *c : contributors) {
        if (m_singleSource && contributors.size() <= 2) ban(c, MX_TT("whole-file mismatch in single-source mode"));
        else strike(c, MX_TT("whole-file mismatch"));
        c->contributed.clear();
    }
    m_singleSource = true;
    if (m_wholeFileFailures >= 5) {
        setError(MX_TT("File Mismatch (002/004)"), true);
        return;
    }
    m_part->discardUnverified();
    persist(true);
    updateStatus();
    openMoreSources();
    emit needsSchedule();
}

void Download::finishPart(const FileHashes &all, const QList<QByteArray> &ed2kParts, const QList<QByteArray> &aichParts, bool haveAll)
{
    if (m_removing) return;   // [api-2] removed while it waited for a preview player (the retry timer)
    m_finishPhase = Finishing::Moving;
    const QString dir = m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir;
    // [dl-1] a preview player may hold the file: drop our link first; if the player still has it
    // open without delete sharing (Windows), the rename fails and we wait for it instead of copying
    const bool previewed = !m_previewPath.isEmpty() || m_moveRetries > 0;
    dropPreview();
    if (!m_moveRetries) setState(TransferState::Verifying, MX_TT("Moving..."));
    auto done = [this, all, haveAll, ed2kParts, aichParts, previewed](bool ok, const QString &path, const QString &err) {
        // [api-2] a removal waited for this outcome: it runs once the outcome is applied (moved: the
        // download is finished; not moved: it is removed as a partial one, the part file is its data)
        const auto removal = [this] {
            // the quit: not now (the list is being saved); the stored mode removes it at the next start
            if (m_quitting) return;
            if (const std::function<void()> then = std::exchange(m_afterMove, nullptr)) then();
        };
        if (!ok && previewed && m_moveRetries < 17280 && !m_afterMove) {   // a day of 5 s retries
            m_finishPhase = Finishing::RetryWait;
            ++m_moveRetries;
            setState(TransferState::Verifying, MX_TT("Complete, waiting for the preview player to close the file..."));
            QTimer::singleShot(5000, this, [this, all, ed2kParts, aichParts, haveAll] { finishPart(all, ed2kParts, aichParts, haveAll); });
            return;
        }
        m_moveRetries = 0;
        dropPreview();   // [dl-1] Windows: the link could not go while our own handle was open
        if (!ok) {
            if (m_quitting) return;   // [safe-1] a copy cancelled by the quit runs again at the next start
            m_completing = false;
            if (m_afterMove) {   // [api-2] it is being removed: as a partial download (the part file is still its data)
                removal();
                return;
            }
            setError(MX_TT("Cannot move to the incoming folder: %1").maybe(err), true);
            return;
        }
        completeAt(path, all, ed2kParts, aichParts, haveAll);
        removal();
    };
    // [ver-1] a finished file repaired in place stays where it is (no move, no "name (1)" copy)
    if (!m_repairPath.isEmpty() && QFileInfo(m_part->path()).absoluteFilePath() == QFileInfo(m_repairPath).absoluteFilePath())
        m_part->finishInPlace(done);
    else
        m_part->moveTo(dir, safeFileName(m_rec.name), done, !previewed, m_host->torrentNamesIn(this, dir));   // [iss-12] not a torrent's file
}

// [safe-1] the finished file is at `path` (synced before the rename or copy)
void Download::completeAt(const QString &path, const FileHashes &all, const QList<QByteArray> &ed2kParts,
                          const QList<QByteArray> &aichParts, bool haveAll)
{
    m_rec.savePath = path;
    if (haveAll) {
        FileHashes h = all;
        h.btih.clear();
        h.btFileIndex = -1;
        checkClaimsAgainst(h);   // [core-5]
        if (!m_rec.hashes.conflicts(h)) m_rec.hashes.mergeFrom(h);
    }
    m_rec.completed = QDateTime::currentDateTime();
    m_rec.errorText.clear();
    m_active = false;
    setState(TransferState::Completed, m_completionNote.isEmpty() ? transferStateTyped(TransferState::Completed)
                                                                  : MX_TT("%1, but %2").arg(transferStateTyped(TransferState::Completed)).ours(m_completionNote));
    qCInfo(lcEngine) << m_rec.id << "complete:" << userText(path);
    logShares();
    if (haveAll) publishLinks(m_rec.hashes);
    if (Library *lib = m_host->library()) {
        m_awaitHashPaths.insert(QFileInfo(path).absoluteFilePath());
        // our final pass already produced every hash: the library must not read the file again
        if (haveAll) lib->addHashed(path, all, ed2kParts, aichParts);
        else lib->requestHash(path);
    }
    m_completing = false;
    if (!m_promoteTorrent.isEmpty()) QTimer::singleShot(0, this, [this] { tryPromote(); });   // [iss-47] round 3: its metadata may be here
    m_suspect.clear();   // [safe-1] the whole file is proven now
    if (!m_repairPath.isEmpty()) {   // [ver-1] a repaired file: where it was, with its name
        qCInfo(lcEngine) << m_rec.id << "repaired in place:" << userText(path);
        m_repairPath.clear();
        m_repairWhole = false;
        m_damaged = false;
    }
    persist(true);
    m_host->finished(this);
    m_host->completedFile(this);
    // the move's marker stays until the next start sees this record (resolveInterruptedMove): a power
    // cut may still take the last database commit, never the marker before it
}

void Download::completeTorrent()
{
    m_completing = true;
    m_finishPhase = Finishing::None;   // [api-2] a torrent's files stay where they are: nothing to wait for
    closeAllSources(QStringLiteral("done"));
    stopFindSources();
    m_torrent->releaseAll();
    const TorrentSnapshot &sn = m_torrent->snap();
    const bool seed = !m_host->settings() || m_host->settings()->b(keys::bt::SeedCompleted);
    if (!seed) m_host->backend()->pauseTorrent(m_torrentId);
    QStringList paths;
    for (int i = 0; i < sn.files.size(); ++i) {
        const TorrentFile &f = sn.files.at(i);
        if (m_torrent->isPadFile(i) || f.priority <= 0) continue;
        paths << QDir(sn.savePath).filePath(f.path);
    }
    if (m_rec.isBundle || paths.size() != 1) {
        // [iss-12] libtorrent's paths have "\" on Windows: the top folder was the whole path of the first file there
        QString top = sn.files.isEmpty() ? sn.name : QDir::fromNativeSeparators(sn.files.first().path).section(QLatin1Char('/'), 0, 0);
        m_rec.savePath = QDir(sn.savePath).filePath(top.isEmpty() ? sn.name : top);
    } else {
        m_rec.savePath = paths.first();
    }
    // [safe-1] the files are synced to the disk before the download is announced as finished. The
    // backend reports a piece as verified while its blocks may still wait in its memory to be written:
    // it writes them first (flushTorrent), then the files are synced
    const auto sync = [this, paths] {
        if (m_torrent) m_torrent->syncFiles(paths, [this] { completeTorrentSynced(); });
    };
    if (m_host->backend() && m_host->backend()->flushTorrent(m_torrentId)) {
        m_afterFlush = sync;
        m_flushAsks = 1;
        m_flushSinceMs = nowMs();
        waitFlush();
    } else {
        sync();
    }
}

// [flush-1] never announced while the backend may still hold data of it: a late answer is waited for (the files
// would be hashed and offered with their last blocks missing). Asked again now and then (the answer may be lost: the
// torrent left the session, a new session); with no answer at all for flushGiveUpMs its files are checked again (the
// check reads them back) before it may be announced; after such a check the next long wait ends without an answer
void Download::waitFlush()
{
    QTimer::singleShot(qMax(100, m_host->tuning().flushAskAgainMs), this, [this] {
        if (!m_afterFlush || m_quitting || isFinished()) return;
        TorrentBackend *be = m_host->backend();
        if (nowMs() - m_flushSinceMs >= m_host->tuning().flushGiveUpMs) {
            if (m_flushChecked) {
                qCWarning(lcEngine) << m_rec.id << "the torrent backend did not say that it wrote everything, also after its files were"
                                    << "checked again: they were read back then, it is announced";
                m_flushChecked = false;
                onTorrentFlushed();
                return;
            }
            qCWarning(lcEngine) << m_rec.id << "the torrent backend did not say in" << (nowMs() - m_flushSinceMs) / 1000
                                << "s that it wrote everything: its files are checked again before it is announced";
            m_afterFlush = nullptr;
            m_completing = false;
            m_flushChecked = true;
            setCheckFirst(true);   // maybeComplete() waits for the check; it completes again after it
            if (!startCheckFirst()) m_host->finished(this);
            return;
        }
        if (m_flushAsks == 1) {
            qCWarning(lcEngine) << m_rec.id << "the torrent backend has not said yet that it wrote everything: asked again, it is announced"
                                << "when it has";
            setState(TransferState::Verifying, MX_TT("Verifying..."));   // complete, not announced yet
        }
        ++m_flushAsks;
        if (be && !be->flushTorrent(m_torrentId)) {   // out of the backend: nothing of it is held there any more
            qCInfo(lcEngine) << m_rec.id << "the torrent is not in the backend any more: nothing of it waits to be written";
            onTorrentFlushed();
            return;
        }
        waitFlush();
    });
}

void Download::onTorrentFlushed()
{
    if (!m_afterFlush) return;
    const std::function<void()> next = std::exchange(m_afterFlush, nullptr);
    next();
}

void Download::completeTorrentSynced()
{
    if (!m_torrent || isFinished() || m_quitting) return;
    const TorrentSnapshot &sn = m_torrent->snap();
    QStringList paths;
    for (int i = 0; i < sn.files.size(); ++i) {
        const TorrentFile &f = sn.files.at(i);
        if (m_torrent->isPadFile(i) || f.priority <= 0) continue;
        paths << QDir(sn.savePath).filePath(f.path);
    }
    m_rec.completed = QDateTime::currentDateTime();
    m_active = false;
    m_widenKept.clear();   // [bundle-1]
    if (m_rec.isBundle && sn.totalSize > 0) m_rec.size = sn.totalSize;   // [bundle-1] what it wants now (a widening changed it)
    setState(TransferState::Completed, transferStateTyped(TransferState::Completed));
    qCInfo(lcEngine) << m_rec.id << "torrent complete:" << userText(m_rec.savePath) << "injected" << m_torrent->injectedCount()
                     << "pieces /" << m_torrent->injectedBytes() << "bytes from other networks";
    logShares();
    if (hidden()) {
        unshareHidden();   // [i2p-1] before the library may look at them
    } else if (Library *lib = m_host->library()) {
        for (const QString &p : std::as_const(paths)) {
            m_awaitHashPaths.insert(QFileInfo(p).absoluteFilePath());
            lib->requestHash(p);
        }
    }
    m_completing = false;
    persist(true);
    m_host->finished(this);
    m_host->completedFile(this);
    m_dropLooked = false;
    m_dropLate = m_host->tuning().dropLateLooks;
    m_dropFresh = true;   // [after-files] what libtorrent leaves now is what this session wrote
    lookForUnwanted();
}

// ============================================================================ I2P

I2pMode Download::i2pMode() const { return m_view->hidden || m_view->mode != I2pMode::Only ? m_view->mode : I2pMode::Off; }
bool Download::hidden() const { return m_view->hidden; }
bool Download::canSetI2pMode() const
{
    if (isRenaming()) return false;   // [iss-12] its files are moving
    // [net-612] a move of its files runs, or its session put it off: the other session would not carry it out (or run it on
    // files it uses meanwhile)
    if (torrentMoveRunning()) return false;
    if (m_torrent || hidden()) return true;
    TorrentBackend *be = m_view->realBackend();
    if (!be || m_torrentId.isEmpty()) return false;
    const TorrentSnapshot sn = be->snapshot(m_torrentId);
    return !sn.id.isEmpty() && sn.seededPath.isEmpty();   // (not a shared file that is seeded as a torrent)
}

// [i2p-1] Whether the torrent never ran openly: what it showed there (its pieces, what it had left) could tie it to the
// I2P address, and through that to every other torrent that is only there over I2P. [i2p-616] issue #70: no longer a
// refusal; the user is asked first (TransferInfo::i2pOnlyClosed)
bool Download::onlyAllowed() const
{
    if (hidden()) return true;
    TorrentBackend *be = m_view->realBackend();
    if (!be || m_torrentId.isEmpty()) return false;
    const TorrentSnapshot sn = be->snapshot(m_torrentId);
    if (sn.id.isEmpty() || sn.ranOpenly) return false;
    if (!m_preexisting.isEmpty()) return false;   // its files were on the disk before it: they did not come over I2P
    return !(m_part && m_part->heldBytes() > 0);   // nothing came from the other networks either
}

void Download::initI2pMode(I2pMode mode, bool torrent)
{
    m_view->mode = mode;
    m_view->hidden = mode == I2pMode::Only && torrent;
}

// The stricter side wins: a crash between two steps of a change may leave the engine's database and the
// torrent session of different opinions.
void Download::followSession()
{
    TorrentBackend *be = m_view->realBackend();
    if (!be || m_torrentId.isEmpty() || !be->torrents().contains(m_torrentId)) return;
    const bool only = be->torrentI2pMode(m_torrentId) == I2pMode::Only;
    if (only == hidden()) return;
    if (!only && !be->setTorrentI2pMode(m_torrentId, I2pMode::Only)) {
        // the session refuses (its files move, it is a shared file seeded as a torrent, its record cannot be written;
        // [i2p-616] having run on the normal network is no reason any more). The download follows it (as "only" it could
        // not reach that torrent, and would show "only" for one that runs openly). [i2p-616] Since 6.16 the engine writes
        // "only" after the session and leaves it before it (setI2pMode()): this state comes from an older version
        qCWarning(lcEngine) << m_rec.id << "its torrent session keeps it on the normal network: not only over I2P";   // [i2p-616]
        initI2pMode(be->torrentI2pMode(m_torrentId), true);
        QTimer::singleShot(0, this, [this] {   // not while the rest of the state is read
            persist(true);
            //: [i2p-616] Transfers status line, at the start: a torrent that was "Only Over I2P" could not be moved back there
            //: (its files were being moved or renamed, it is a shared file seeded as a torrent, or its record could not be
            //: written). %1 the torrent's name
            m_host->notice(this, MX_TR("\"%1\" could not go back to \"Only Over I2P\", so it is no longer limited to I2P. You can choose Only Over I2P for it again.").arg(outsideText(m_rec.name)));
        });
        return;
    }
    qCInfo(lcEngine) << m_rec.id << "only over I2P, as" << (only ? "its torrent session says" : "the download says");
    initI2pMode(I2pMode::Only, true);
}

// The files of a torrent that is only there over I2P are taken out of the shared files, as with "Unshare"
// on the Shared Files page: offered openly, they would show who has them.
QStringList Download::unshareHidden()
{
    Library *lib = m_view->real()->library();
    TorrentBackend *be = m_view->realBackend();
    if (!lib || !be || m_torrentId.isEmpty()) return {};
    const TorrentSnapshot sn = be->snapshot(m_torrentId);
    QSet<QString> tops;   // the torrent's folder, or its file: where it is and where it is moved to
    for (const QString &dir : {sn.savePath, m_movingTo})
        for (const TorrentFile &f : sn.files)
            if (!dir.isEmpty()) tops.insert(QDir::cleanPath(QDir(dir).filePath(QDir::fromNativeSeparators(f.path).section(QLatin1Char('/'), 0, 0))));
    QStringList made;   // [i2p-616] the exclusions made now (one that was there before is not touched again)
    for (const QString &t : std::as_const(tops))
        if (!lib->excludedPaths().contains(QDir::cleanPath(t))) {
            lib->unshareFile(t);
            made << t;
        }
    return made;
}

bool Download::setI2pMode(I2pMode mode)
{
    if (mode == i2pMode()) return true;
    TorrentBackend *be = m_view->realBackend();
    if (!canSetI2pMode() || !be) return false;   // [i2p-616] issue #70: one that ran openly too (asked first)
    const I2pMode before = m_view->mode;
    // [i2p-616] what is written first is the stricter side ("only"), so that a crash between the two writes leaves the
    // engine open and the session "only", never the other way round: at the next start the open session would run the
    // torrent (announce it, with the open peer id) before followSession() moved it. To "only": what leaves the open side,
    // then the session (its hidden record is on the disk before it returns), the engine last. Leaving "only": the engine
    // first, then the session
    QStringList unshared;   // [i2p-616] what this change took out of the shared files
    if (mode == I2pMode::Only) {   // first what leaves the open side
        closeAllSources();
        stopFindSources();
        unshared = unshareHidden();
    } else if (before == I2pMode::Only) {
        initI2pMode(mode, true);
        persist(true);
        if (const auto &stop = m_host->tuning().i2pStopBetweenWrites; stop && stop(m_rec.id)) return false;   // [i2p-616] tests
    }
    if (be->torrents().contains(m_torrentId) && !be->setTorrentI2pMode(m_torrentId, mode)) {
        if (m_view->mode != before) {
            initI2pMode(before, true);
            persist(true);
        }
        if (mode == I2pMode::Only && m_active) {   // [i2p-616] it stays open: its sources again
            m_lastFindMs = 0;
            findSources(true);
            openMoreSources();
        }
        if (Library *lib = m_view->real()->library(); lib && !unshared.isEmpty()) {   // [i2p-616] and its files shared as before
            qCInfo(lcEngine) << m_rec.id << "stays open: its files are shared again";
            for (const QString &p : std::as_const(unshared)) lib->reshareFile(p);
        }
        return false;
    }
    if (mode == I2pMode::Only) {
        if (const auto &stop = m_host->tuning().i2pStopBetweenWrites; stop && stop(m_rec.id)) return false;   // [i2p-616] tests
        initI2pMode(mode, true);   // [i2p-616] after the session: see above
    }
    applyTorrentOrder();   // [i2p-2] the order (first and last pieces first, a stream's pieces): the backend keeps none, the other session has it now
    if (mode != I2pMode::Only) {
        initI2pMode(mode, true);
        if (m_active) {
            m_lastFindMs = 0;
            findSources(true);
            openMoreSources();
        }
    }
    m_host->sharingChanged();
    persist(true);
    markDirty(true);
    return true;
}

void Download::onFileHashed(const SharedFile &f)
{
    const QString p = QFileInfo(f.path).absoluteFilePath();
    if (!m_awaitHashPaths.contains(p)) return;
    FileHashes all = sanitized(f.hashes);
    const bool torrentRow = torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId);
    if (!torrentRow) {
        m_awaitHashPaths.remove(p);
        if (m_rec.hashes.conflicts(all)) {
            qCWarning(lcEngine) << m_rec.id << "library hashes of the completed file differ from the download identity!";
            return;
        }
        m_rec.hashes.mergeFrom(all);
        publishLinks(m_rec.hashes);
        persist(true);
        markDirty();
        return;
    }
    // [iss-47] a torrent that finished before this start has no store: its files are the backend's. Not reported by
    // it yet (just started): again in a moment
    HashedFiles t;
    if (!hashedFilesNow(&t)) {
        // [up-615] issue 65: never given up for good (a library of large torrents takes far longer than the waits to come
        // back into the session after a start). The file stays awaited (persisted: asked for again at the next start) and
        // is done when the backend reports the torrent with its metadata (torrentBack); the latest hash of it counts
        m_hashedLater.insert(p, f);
        if (++m_hashWaits <= 30)
            QTimer::singleShot(m_host->tuning().hashWaitMs, this, [this, p] {
                if (awaitsHashOf(p) && m_hashedLater.contains(p)) onFileHashed(m_hashedLater.value(p));
            });
        return;
    }
    if (takeHashed(f, t)) {
        persist(true);
        markDirty();
    }
    if (m_hashedLater.contains(p)) lookAgainSoon();
}

// [up-615] the torrent is in the session but not complete there (being checked after a start): looked at again a few
// times (30, as the waits above), then when the backend reports it again
void Download::lookAgainSoon()
{
    if (m_unfinishedArmed || m_unfinishedWaits >= 30) return;
    ++m_unfinishedWaits;
    m_unfinishedArmed = true;
    QTimer::singleShot(m_host->tuning().hashWaitMs, this, [this] {
        m_unfinishedArmed = false;
        torrentBack();
    });
}

bool Download::hashedFilesNow(HashedFiles *t) const   // [up-615] C2
{
    TorrentBackend *be = m_host->backend();
    t->sn = m_torrent ? m_torrent->snap() : be && !m_torrentId.isEmpty() ? be->snapshot(m_torrentId) : TorrentSnapshot();
    if (!t->sn.hasMetadata) return false;
    const QDir dir(t->sn.savePath);
    t->at.reserve(t->sn.files.size());
    for (int i = 0; i < t->sn.files.size(); ++i) {
        const QString &path = t->sn.files.at(i).path;
        if (!(m_torrent ? m_torrent->isPadFile(i) : padPath(QDir::fromNativeSeparators(path)))) ++t->real;
        t->at.insert(QFileInfo(dir.filePath(path)).absoluteFilePath(), i);
    }
    return true;
}

// [up-615] C1: a record of a torrent learns a file's hashes from the library only on the torrent's own proof that the file
// at that place is its file: a wrong identity is published as a hash link and handed out as an eD2k link, a missing one
// only costs sources. 0: proven (index); 1: not now (the torrent is not complete in the session: asked again when it is);
// 2: not its file, or nothing shows it (the file was written after the completion): nothing is taken
int Download::torrentFileProof(const SharedFile &f, const HashedFiles &t, const QString &path, int *index, const char **why) const
{
    if (!t.sn.finished) {
        *why = "the torrent is not complete in the session";
        return 1;
    }
    const auto it = t.at.constFind(path);
    if (it == t.at.cend()) {
        *why = "the file is not one of the torrent's files";
        return 2;
    }
    const TorrentFile &tf = t.sn.files.at(*it);
    if (tf.done != tf.size || tf.size != f.size) {
        *why = "the torrent does not have all of that file, or the file has another size";
        return 2;
    }
    if (!m_rec.completed.isValid() || !f.mtime.isValid()) {
        *why = "the time of the completion or of the file's last write is not known";
        return 2;
    }
    if (f.mtime > m_rec.completed.addSecs(kCompletedSlackSec)) {
        *why = "the file was written after the torrent completed it";
        return 2;
    }
    *index = *it;
    return 0;
}

bool Download::takeHashed(const SharedFile &f, const HashedFiles &t)   // [up-615] what onFileHashed did for a torrent's row
{
    const QString p = QFileInfo(f.path).absoluteFilePath();
    int index = -1;
    const char *why = "";
    const int proof = torrentFileProof(f, t, p, &index, &why);
    if (proof == 1) {   // stays awaited; said once for the row
        if (!m_unfinishedSaid) qCInfo(lcEngine) << m_rec.id << "takes in the library's hashes of its files when the torrent is complete in the session";
        m_unfinishedSaid = true;
        m_hashedLater.insert(p, f);
        return false;
    }
    if (proof != 0 && !m_hashNotTaken.contains(p)) {
        m_hashNotTaken.insert(p);
        qCInfo(lcEngine).noquote() << m_rec.id << "does not take in the library's hashes of" << userText(p) << "(" << why << ")";
    }
    m_awaitHashPaths.remove(p);
    m_hashedLater.remove(p);
    if (proof == 2) return true;   // only the awaited file goes from the record
    m_hashNotTaken.remove(p);
    FileHashes all = sanitized(f.hashes);
    all.btih = m_rec.hashes.btih;
    all.btFileIndex = t.real == 1 ? -1 : index;   // single-file torrent: the torrent IS the file
    if (!m_rec.isBundle) {
        FileHashes h = all;
        if (m_rec.hashes.conflicts(h)) {
            // [merge-1] the torrent's pieces are the judge and they verified every byte: a kind
            // another network brought that differs means that copy was not the same file
            QStringList kinds;
            auto diff = [&](const QByteArray &a, const QByteArray &b, const char *n) {
                if (!a.isEmpty() && !b.isEmpty() && a != b) kinds << QLatin1String(n);
            };
            diff(m_rec.hashes.ed2k, h.ed2k, "ed2k");
            diff(m_rec.hashes.sha1, h.sha1, "sha1");
            diff(m_rec.hashes.tth, h.tth, "tth");
            diff(m_rec.hashes.aich, h.aich, "aich");
            diff(m_rec.hashes.sha256, h.sha256, "sha256");
            diff(m_rec.hashes.md5, h.md5, "md5");
            diff(m_rec.hashes.blake3, h.blake3, "blake3");
            m_completionNote = disagreementNote(kinds);
            qCWarning(lcEngine).noquote() << m_rec.id << "torrent complete, but" << m_completionNote;
            forgetKinds(kinds);
            for (const QString &k : std::as_const(kinds)) m_confirmedFrom.remove(k);
            if (isFinished())
                setState(TransferState(m_rec.state), MX_TT("%1, but %2").arg(transferStateTyped(TransferState::Completed)).ours(m_completionNote));
        }
        if (!m_rec.hashes.conflicts(h)) m_rec.hashes.mergeFrom(h);
    }
    FileHashes pub = all;
    if (!pub.btih.isEmpty()) {
        if (!m_rec.isBundle) pub.mergeFrom(m_rec.hashes);
        publishLinks(pub);
    }
    return true;
}

void Download::torrentBack()   // [up-615]
{
    if (m_backRunning || m_removing || !isFinished()) return;
    QList<SharedFile> todo;
    for (auto it = m_hashedLater.cbegin(); it != m_hashedLater.cend(); ++it)
        if (awaitsHashOf(it.key())) todo << it.value();
    // a give-up before 6.15 left no awaited file: the library's file at the row's place (hashed, of its size, no hash that
    // differs), when the torrent proves it is its file (takeHashed). After a restart the library may never say "hashed"
    // again for it
    const QString p = m_rec.savePath.isEmpty() ? QString() : QFileInfo(m_rec.savePath).absoluteFilePath();
    Library *lib = m_host->library();
    SharedFile f;
    const bool heal = !m_rec.isBundle && m_rec.hashes.ed2k.isEmpty() && !p.isEmpty() && !hidden() && lib && !awaitsHashOf(p)
                      && !m_hashNotTaken.contains(p) && lib->sharedFileAt(p, &f) && f.hashed && f.size == m_rec.size
                      && !m_rec.hashes.conflicts(sanitized(f.hashes));
    if (todo.isEmpty() && !heal) return;
    auto t = std::make_shared<HashedFiles>();
    if (!hashedFilesNow(t.get())) return;
    if (!t->sn.finished) {   // when it is complete in the session
        if (!todo.isEmpty()) lookAgainSoon();
        return;
    }
    m_unfinishedWaits = 0;
    if (heal) {
        qCInfo(lcEngine) << m_rec.id << "looks at the library's hashes of its finished file";
        m_awaitHashPaths.insert(p);
        todo << f;
    }
    m_backRunning = true;
    takeHashedFrom(t, todo, 0, false);
}

// [up-615] C2: a torrent of thousands of files comes back: its files a slice at a time, the record saved once at the end
void Download::takeHashedFrom(std::shared_ptr<const HashedFiles> t, QList<SharedFile> todo, int from, bool changed)
{
    if (m_removing) {   // removed between two slices (its deleteLater comes after this call): nothing taken or saved
        m_backRunning = false;
        return;
    }
    // a slice ends after 50 files or about 8 ms (Database::kSliceMs): each file taken is a write of the database
    QElapsedTimer clock;
    clock.start();
    int end = from;
    while (end < todo.size() && end < from + 50 && clock.elapsed() < Database::kSliceMs) {
        const SharedFile &f = todo.at(end++);
        if (awaitsHashOf(QFileInfo(f.path).absoluteFilePath())) changed = takeHashed(f, *t) || changed;
    }
    if (end < todo.size()) {
        QTimer::singleShot(0, this, [this, t, todo, end, changed] { takeHashedFrom(t, todo, end, changed); });
        return;
    }
    m_backRunning = false;
    if (changed) {
        persist(true);
        markDirty();
    }
    if (!m_hashedLater.isEmpty()) lookAgainSoon();
}

// ============================================================================ promotion part → torrent

bool Download::canFallBackToPart() const
{
    if (m_rec.isBundle || !m_torrent || hidden() || askHolds()) return false;   // [ask-files] the list only
    if (m_rec.size <= 0) {
        // [engine-3] size unknown (magnet without xl): an HTTP(S) source tells it (Content-Length /
        // EOF): the part store handles an unknown size; promotion matches the file by that size
        for (const auto &sl : m_slots) if (!sl->banned && sl->desc.net == Net::Http) return true;
        return false;
    }
    for (const auto &sl : m_slots) if (!sl->banned) return true;   // HTTP / eD2k / overlay ... sources
    FileHashes other = m_rec.hashes;
    other.mergeFrom(m_hinted);
    other.btih.clear();
    other.btFileRoot.clear();
    return !other.isEmpty();                                         // other networks can look it up
}

void Download::fallBackToPart()
{
    TorrentBackend *be = m_host->backend();
    const QString id = m_torrentId;
    qCInfo(lcEngine) << m_rec.id << "no torrent metadata yet, continuing as a part-file download from the other"
                     << "sources; it is promoted back to the torrent when the metadata arrives";
    disconnect(m_torrent.get(), nullptr, this, nullptr);
    m_torrent->releaseAll();
    m_torrent.reset();
    m_torrentId.clear();
    m_fallbackTorrent = id;
    m_promoteTorrent = id;
    m_promoteTrusted = true;
    m_promoteFile = -1;
    // [eng-1] its metadata has been asked for since the activation: another candidate torrent may get
    // its turn at once (watchPromotion)
    m_promoteSinceMs = m_activatedMs ? m_activatedMs : nowMs();
    m_promoteAnnounceMs = nowMs();
    m_promotePeersMax = 0;
    if (be) {
        be->setWantedFiles(id, {-1});   // keep fetching metadata, download nothing meanwhile
        be->resumeTorrent(id);
    }
    createPartStore();
    // [merge-1] a torrent that gives no file list cannot judge anything: when the other copies are
    // only matched by name and size, their hashes judge the part file now and the torrent becomes the
    // copy to check (its piece must match our data before it is taken)
    const FileHashes &t = m_rec.hashes;
    if (t.ed2k.isEmpty() && t.sha1.isEmpty() && t.tth.isEmpty() && t.sha256.isEmpty() && t.md5.isEmpty() && t.aich.isEmpty()
        && t.blake3.isEmpty()) {
        FileHashes claim = m_candidateHints;
        if (claim.isEmpty()) {
            QList<QPair<FileHashes, int>> claims;
            for (const auto &sp : m_slots) {
                if (sp->banned || !sp->wasCandidate || sp->claimed.isEmpty()) continue;
                bool grouped = false;
                for (auto &c : claims) if (c.first.matches(sp->claimed)) { ++c.second; grouped = true; break; }
                if (!grouped) claims << qMakePair(sp->claimed, 1);
            }
            std::stable_sort(claims.begin(), claims.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
            if (!claims.isEmpty()) claim = claims.first().first;
        }
        claim.btih.clear();
        claim.btFileIndex = -1;
        if (!claim.isEmpty() && !m_rec.hashes.conflicts(claim)) {
            m_promoteTrusted = false;
            m_stalledSwap = true;
            learnHashes(claim, true, QStringLiteral("roles changed: the torrent gives no file list, the other copy's hashes check the blocks"));
            qCInfo(lcEngine) << m_rec.id << "roles changed: the torrent gives no file list; it must match a held piece before it is used";
        }
    }
    mapSourcesToFiles();
    findSources(true);
    openMoreSources();
    persist(true);
    markDirty(true);
    emit needsSchedule();
}

void Download::considerPromotion()
{
    // [iss-47] round 3 review C: only while it runs. A paused download can have an open part file (served after a
    // restart, [share-ed2k]); a torrent named for it meanwhile is tried when it runs again (tick)
    if (!m_active) return;
    TorrentBackend *be = m_host->backend();
    if (!be || !m_part || m_promoting || !m_promoteTorrent.isEmpty() || !m_promoteUrl.isEmpty() || m_completing || isFinished()) return;
    QByteArray btih = m_rec.hashes.btih;
    bool trusted = true;
    if (btih.isEmpty()) { btih = m_hinted.btih; trusted = false; }
    if (btih.size() != 20 || m_rec.size <= 0) return;
    const QString id = hexId(btih);
    for (const FileHashes &r : std::as_const(m_rejected)) if (r.btih == btih) return;
    if (m_promoteBlocked == btih) return;   // [merge-1] asked before (the tick retries)
    const bool existed = be->torrents().contains(id);
    if (existed) {
        m_promoteBlocked = btih;
        // the torrent is already managed (another download / seeding): do not take it over
        qCInfo(lcEngine) << m_rec.id << "torrent identity" << id.left(8) << "already exists in the backend; not promoting";
        return;
    }
    hash::ParsedLink l;
    l.kind = hash::ParsedLink::Magnet;
    l.hashes.btih = btih;
    l.trackers = m_trackers;
    l.name = m_btNames.value(btih);
    giveTrackerEdit(id);   // [trk-1]
    QString err;
    const QString saveDir = m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir;
    m_promoteSinceMs = m_promoteAnnounceMs = nowMs();   // [eng-1] the fetch clock (watchPromotion)
    m_promotePeersMax = 0;
    // [merge-1] an index that offers the .torrent itself: the metadata without peers (web-seeded items)
    const QString url = m_btTorrentUrls.value(btih);
    if (!url.isEmpty() && m_promoteUrl.isEmpty()) {
        const QString got = be->addTorrent(url, QByteArray(), saveDir, false, {-1}, &err);
        if (got.isEmpty() && err.isEmpty()) {
            m_promoteUrl = url;
            m_promoteExpect = btih;
            m_promoteTrusted = trusted;
            qCInfo(lcEngine) << m_rec.id << "promotion: fetching the .torrent of" << id.left(8) << userText(url);
            return;
        }
        m_btTorrentUrls.remove(btih);
        if (!got.isEmpty()) {
            m_promoteTorrent = got;
            m_promoteTrusted = trusted;
            m_promoteFile = -1;
            be->setWantedFiles(got, {-1});
            if (be->snapshot(got).hasMetadata) tryPromote();
            return;
        }
    }
    // wanted = {-1}: fetch metadata only, download nothing (bt plugin: invalid indexes are ignored)
    const QString got = be->addTorrent(hash::formatMagnet(l), QByteArray(), saveDir, false, {-1}, &err);
    if (got.isEmpty()) {
        qCInfo(lcEngine) << m_rec.id << "promotion: cannot add torrent:" << err;
        m_promoteBlocked = btih;
        return;
    }
    m_promoteTorrent = got;
    m_promoteTrusted = trusted;
    m_promoteFile = -1;
    const int sw = m_btSwarm.value(btih, -1);
    qCInfo(lcEngine) << m_rec.id << "promotion: fetching metadata of" << got.left(8) << (trusted ? "(trusted)" : "(hint)")
                     << "(" << userText(btLabel(btih)) << ", swarm" << (sw < 0 ? QStringLiteral("unknown") : QString::number(sw)) << "by the index,"
                     << m_trackers.size() << "trackers," << m_btCandidates.size() << "other candidate torrents)";
    markDirty(true);
    if (be->snapshot(got).hasMetadata) tryPromote();
}

void Download::tryPromote()
{
    TorrentBackend *be = m_host->backend();
    // [iss-47] round 3: while the download finishes (its last check, its move) its data is on the way to its place: the
    // torrent waits for the finished file (completeAt asks again); a finished one is checked against that file
    if (!be || m_promoteTorrent.isEmpty() || m_promoting || m_completing || (!m_part && !isFinished())) return;
    const TorrentSnapshot sn = be->snapshot(m_promoteTorrent);
    if (!sn.hasMetadata || sn.pieceLength <= 0) return;
    auto reject = [this, be](const QString &why) {
        qCInfo(lcEngine) << m_rec.id << "promotion rejected:" << why;
        FileHashes r;
        r.btih = hash::fromHex(m_promoteTorrent);
        // [eng-1]; [lang-1] review 2: whole texts, the torrent's name or number is the only value of someone else
        const QString btName = m_btNames.value(r.btih);
        m_btNoteShort.clear();
        m_btNote = btName.isEmpty() ? MX_TT("The file of torrent %1 does not match (%2), dropped").user(hexId(r.btih).left(8)).ours(why)
                                    : MX_TT("The file of \"%1\" does not match (%2), dropped").user(btName).ours(why);
        m_btCandidates.removeAll(r.btih);
        m_rejected << r;
        if (m_hinted.btih == r.btih) m_hinted.btih.clear();
        if (!m_promoteTrusted && m_rec.hashes.btih == r.btih) {   // [merge-1] the torrent was the other copy
            m_rec.hashes.btih.clear();
            m_rec.hashes.btFileIndex = -1;
        }
        be->removeTorrent(m_promoteTorrent, false);
        m_promoteTorrent.clear();
        m_fallbackTorrent.clear();
        m_dirtyBlob = true;
        if (!m_promoteTrusted) QTimer::singleShot(0, this, [this] { nextTorrentCandidate(); });   // [merge-1]
    };
    // the file of the torrent with our size (name as tie-breaker)
    int idx = -1, hits = 0;
    for (int i = 0; i < sn.files.size(); ++i) {
        if (sn.files.at(i).size != m_rec.size) continue;
        if (QFileInfo(sn.files.at(i).path).fileName() == networkName() || hits == 0) idx = i;
        ++hits;
    }
    if (m_rec.hashes.btFileIndex >= 0 && m_rec.hashes.btFileIndex < sn.files.size()
        && sn.files.at(m_rec.hashes.btFileIndex).size == m_rec.size)
        idx = m_rec.hashes.btFileIndex;
    if (idx < 0) {
        reject(MX_TR("no file of size %1 in the torrent").arg(QString::number(m_rec.size)));
        return;
    }
    const TorrentFile f = sn.files.at(idx);
    if (isFinished()) {
        checkTorrentAgainstFile(sn, idx, reject);
        return;
    }
    // check one piece we already hold against the torrent's piece hash
    const qint64 L = sn.pieceLength;
    int checkPiece = -1;
    const RangeSet held = m_part->durable();
    for (qint64 p = (f.offset + L - 1) / L; (p + 1) * L <= f.offset + f.size; ++p) {
        if (held.contains(p * L - f.offset, (p + 1) * L - f.offset)) { checkPiece = int(p); break; }
    }
    bool roleSwap = false;
    if (checkPiece < 0) {
        if (m_promoteTrusted && m_part->heldBytes() == 0) {
            // nothing to check and nothing to lose: just switch
        } else if (!m_promoteTrusted && m_part->heldBytes() == 0) {
            // [merge-1] a torrent matched by name and size, nothing held yet: its piece hashes are the
            // finest judge known completely, so the roles change: the torrent judges, the copy the
            // download started from is now the one "with the same name and size" (checked per piece)
            roleSwap = true;
        } else {
            m_promoteFile = idx;   // wait until we hold a whole piece (re-checked on tick)
            return;
        }
    }
    m_promoting = true;
    m_promoteFile = idx;
    auto doPromote = [this, be, sn, f, idx, roleSwap]() {
        const QString target = QDir(sn.savePath).filePath(f.path);
        for (auto &s : m_slots) cancelSlotRequests(s.get(), QStringLiteral("promotion"));
        setState(TransferState::Verifying, MX_TT("Verifying..."));
        // [own-612] what of the torrent is on the disk before the move and before libtorrent may write: its own file comes by
        // the move (moveExact never replaces a file), every other file there now and its folder stay as not made by it
        OnDiskNow before = onDiskNow(sn);
        // [own-612] a file the user chose to continue (Load Incomplete, Manually Resume) or a finished file repaired in
        // place is the user's: moved to the torrent's place it stays the user's (never deleted with the download)
        if (!m_repairPath.isEmpty() || m_notOwned || !ownPartFile(m_part->path())) before.files << f.path;
        m_part->moveExact(target, [this, be, idx, target, roleSwap, before, made = f.path](bool ok, const QString &err) {
            if (!ok) {
                qCWarning(lcEngine) << m_rec.id << "promotion: move failed:" << err << "- staying a part-file download";
                m_promoting = false;
                // [own-612] a file at the torrent's place is not this download's: this torrent cannot take it (not tried
                // again in this run). Nothing was moved: the part file is where it was, the file there is left alone
                if (onDisk(target)) m_promoteBlocked = hash::fromHex(m_promoteTorrent);
                be->removeTorrent(m_promoteTorrent, false);
                m_promoteTorrent.clear();
                m_restoreHeld = m_part->written();   // [safe-1] moveExact synced the file before it tried
                m_restoreVerified = m_part->verified();
                m_part.reset();
                createPartStore();
                emit needsSchedule();
                return;
            }
            const QString id = m_promoteTorrent;
            qCInfo(lcEngine) << m_rec.id << "promoted to torrent" << id.left(8) << "file" << idx << "→" << userText(target);
            // [own-612] the record of what it made, as a torrent takes it when its metadata comes (noteOwnership)
            m_ownKnown = true;
            m_preexisting = before.files;
            m_topExisted = before.top;
            m_made = before.files.contains(made) ? QStringList() : QStringList{made};   // [own2-612] the moved file is its own
            if (!m_preexisting.isEmpty() || m_topExisted)
                qCInfo(lcEngine) << m_rec.id << "files on the disk before the promotion (kept on delete):" << m_preexisting.size()
                                 << (m_topExisted ? "and its folder" : "");
            m_partPath.clear();   // [own-612] its part file is the torrent's file now
            if (!m_promoteTrusted && !roleSwap) {   // [merge-1] a torrent matched by name and size: its pieces matched our data
                CandNet &cn = m_candNets[int(Net::BitTorrent)];
                cn.confirmed = true;
                cn.dropped = false;
                qCInfo(lcEngine) << m_rec.id << "the BitTorrent copy is the same file: a piece matched; the judge is now BitTorrent piece hashes";
            } else if (roleSwap) {
                // [merge-1] the sources of the identity the download started with become copies
                // "with the same name and size": capped, confirmed or dropped by the pieces
                FileHashes claim = m_rec.hashes;
                claim.btih.clear();
                claim.btFileIndex = -1;
                int swapped = 0;
                for (auto &sp : m_slots) {
                    SourceSlot *x = sp.get();
                    if (!x->trusted || x->wasCandidate || x->banned || x->desc.net == Net::BitTorrent) continue;
                    x->trusted = false;
                    x->wasCandidate = true;
                    x->claimed = claim;
                    if (!x->desc.extra.contains(QStringLiteral("hashes"))) x->desc.extra.insert(QStringLiteral("hashes"), claim.toVariant());
                    ++swapped;
                }
                m_confirmedClaims.mergeFrom(claim);
                for (const QString &k : claim.toVariant().keys())
                    if (k != QLatin1String("btFileIndex")) m_confirmedFrom.insert(k, -1);
                qCInfo(lcEngine) << m_rec.id << "roles changed: BitTorrent piece hashes judge now," << swapped
                                 << "source(s) of the first identity are checked per piece";
            }
            m_rec.hashes.btih = hash::fromHex(id);
            m_rec.hashes.btFileIndex = idx;
            m_hinted.btih.clear();
            m_torrentId = id;
            m_promoteTorrent.clear();
            m_fallbackTorrent.clear();
            m_existArmed = false;   // [mine-612] the session decided its names (it was added for its metadata): no look comes
            m_rec.wantedFiles = {idx};
            m_rec.savePath = target;
            m_restoreHeld.clear();
            m_restoreVerified.clear();
            m_part.reset();
            noteEverWanted({idx});   // [after2]
            be->setWantedFiles(id, {idx});
            be->recheck(id);
            m_torrent = std::make_unique<TorrentStore>(be, id, m_host->pool(), &m_host->tuning());
            attachStore(m_torrent.get());
            if (m_active) be->resumeTorrent(id); else be->pauseTorrent(id);
            m_promoting = false;
            mapSourcesToFiles();
            publishLinks(m_rec.hashes);
            keepNameInTorrent(idx);   // [iss-12] a renamed download keeps its name in the torrent
            persist(true);
            markDirty(true);
            emit needsSchedule();
        });
    };
    if (checkPiece < 0) {
        doPromote();
        return;
    }
    const QByteArray expect = be->pieceHash(m_promoteTorrent, checkPiece);
    const qint64 s = qint64(checkPiece) * L - f.offset;
    m_part->sha1Range(s, s + L, [this, expect, doPromote, reject, checkPiece](const QByteArray &got) {
        if (got.isEmpty() || expect.size() != 20 || got != expect) {
            m_promoting = false;
            reject(MX_TR("piece %1 does not match our data").arg(checkPiece));
            return;
        }
        qCInfo(lcEngine) << m_rec.id << "promotion: piece" << checkPiece << "matches our data";
        doPromote();
    });
}

// [iss-47] round 3: a torrent that may hold the file got its metadata after the other networks had finished the file:
// one of its pieces that lies wholly in the file is read from the finished file. The same: the torrent is one more name
// of the file (its info-hash and file index are kept, the hash links say so), its metadata download ends; another
// file: rejected as before. A file too small for a whole piece of it says nothing: the torrent is let go
void Download::checkTorrentAgainstFile(const TorrentSnapshot &sn, int idx, const std::function<void(const QString &)> &reject)
{
    TorrentBackend *be = m_host->backend();
    const TorrentFile f = sn.files.at(idx);
    const qint64 L = sn.pieceLength;
    const qint64 p = (f.offset + L - 1) / L;
    const QString path = m_rec.savePath;
    if ((p + 1) * L > f.offset + f.size || m_rec.isBundle || path.isEmpty()) {
        qCInfo(lcEngine) << m_rec.id << "finished before the torrent's metadata came; no whole piece of it to check: let go";
        be->removeTorrent(m_promoteTorrent, false);
        m_promoteTorrent.clear();
        m_fallbackTorrent.clear();
        return;
    }
    const QByteArray expect = be->pieceHash(m_promoteTorrent, int(p));
    const qint64 from = p * L - f.offset;
    m_promoting = true;
    QPointer<Download> self(this);
    m_host->pool()->start([self, path, from, L, expect, idx, reject, p]() {
        QByteArray got;
        QFile file(path);
        if (file.open(QIODevice::ReadOnly) && file.seek(from)) {
            const QByteArray b = file.read(L);
            if (b.size() == L) got = QCryptographicHash::hash(b, QCryptographicHash::Sha1);
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, got, expect, idx, reject, p]() {
            if (!self) return;
            Download *d = self.data();
            d->m_promoting = false;
            if (d->m_promoteTorrent.isEmpty() || !d->isFinished()) return;
            if (got.isEmpty()) {   // the file cannot be read now (moved, a folder away): asked again on a later metadata
                qCInfo(lcEngine) << d->m_rec.id << "the finished file could not be read to check the torrent";
                return;
            }
            if (expect.size() != 20 || got != expect) {
                reject(MX_TR("piece %1 does not match our data").arg(p));
                return;
            }
            const QString id = d->m_promoteTorrent;
            qCInfo(lcEngine) << d->m_rec.id << "the torrent" << id.left(8) << "holds the finished file (piece" << p << "matches): kept as its torrent";
            if (d->m_rec.hashes.btih.isEmpty() || d->m_rec.hashes.btih == hash::fromHex(id)) {
                d->m_rec.hashes.btih = hash::fromHex(id);
                d->m_rec.hashes.btFileIndex = idx;
            }
            CandNet &cn = d->m_candNets[int(Net::BitTorrent)];
            cn.confirmed = true;
            cn.dropped = false;
            d->m_hinted.btih.clear();
            if (TorrentBackend *b = d->m_host->backend()) b->removeTorrent(id, false);
            d->m_promoteTorrent.clear();
            d->m_fallbackTorrent.clear();
            d->publishLinks(d->m_rec.hashes);
            d->m_dirtyBlob = true;
            d->persist(true);
            d->markDirty(true);
        });
    });
}

// ============================================================================ torrent events

void Download::onTorrentMetadata()
{
    m_offerKey.clear();   // [iss-47] the backend has (other) metadata
    if (!m_torrent) {
        torrentBack();   // [up-615]
        tryPromote();
        return;
    }
    m_torrent->refresh();
    const TorrentSnapshot &sn = m_torrent->snap();
    if (!sn.hasMetadata) return;
    foreignDataStops();   // [i2p-1]
    noteOwnership(sn);   // [ui-j] before libtorrent writes: which of its files were there already
    if (hidden()) unshareHidden();   // [i2p-1]
    int real = 0;
    QList<BundleFile> files;
    for (int i = 0; i < sn.files.size(); ++i) {
        if (m_torrent->isPadFile(i)) continue;
        ++real;
        BundleFile b;
        b.path = QDir::fromNativeSeparators(sn.files.at(i).path);   // '/' also on Windows (the windows split it into folders)
        b.size = sn.files.at(i).size;
        b.index = i;
        files << b;
    }
    bool changedRec = false;
    if (real > 1 && !m_rec.isBundle) { m_rec.isBundle = true; changedRec = true; }
    if (real == 1 && (m_rec.isBundle || QFileInfo(m_rec.name).suffix().toLower() != QFileInfo(files.first().path).suffix().toLower()
                      || (m_rec.size > 0 && files.first().size > 0 && m_rec.size != files.first().size))) {
        // [merge-1] an index flagged it as a folder ("Sintel 2010 720p mkv"): the metadata says one
        // file, so it is a plain file download (name and size of that file: the background search
        // by name and size can start, sources of other networks map onto it)
        m_rec.isBundle = false;
        m_rec.files.clear();
        const BundleFile &only = files.first();
        const QString base = QFileInfo(only.path).fileName();
        if (!base.isEmpty() && QFileInfo(m_rec.name).suffix().toLower() != QFileInfo(base).suffix().toLower()) m_rec.name = base;
        if (only.size > 0) m_rec.size = only.size;
        qCInfo(lcEngine) << m_rec.id << "the torrent holds one file:" << userText(m_rec.name) << m_rec.size << "bytes";
        changedRec = true;
    }
    if (m_rec.isBundle && m_rec.files.size() != files.size()) { m_rec.files = files; changedRec = true; }
    if (!sn.name.isEmpty() && (m_rec.name.isEmpty() || m_rec.name.size() == 40 || m_rec.isBundle) && m_rec.name != sn.name) {
        m_rec.name = sn.name;
        changedRec = true;
    }
    if (m_rec.size <= 0 || m_rec.isBundle) {
        const qint64 sz = sn.totalSize > 0 ? sn.totalSize : m_torrent->payloadSize();
        if (sz != m_rec.size) { m_rec.size = sz; changedRec = true; }
    }
    if (m_rec.savePath.isEmpty()) {
        m_rec.savePath = QDir(sn.savePath).filePath(real == 1 && !sn.files.isEmpty() ? sn.files.first().path : sn.name);
        changedRec = true;
    }
    if (readTorrentNames(sn)) changedRec = true;   // [iss-12] renamed earlier (the backend kept the names)
    mapSourcesToFiles();
    if (changedRec) persist(true);
    if (m_askFiles == 1 || m_askFiles == 3) fileListArrived(real);   // [ask-files] one file downloads now, several wait for the choice
    if (m_existStage == 1 || (m_existStage == 2 && !m_existTold)) lookExisting();   // [ask-612] the files in its folder
    applyTorrentOrder();   // [dl-1] the band pieces are known now
    openMoreSources();
    emit needsSchedule();
    markDirty(true);
}

void Download::onTorrentChanged()
{
    syncTorrentNames();   // [iss-12] also a finished seed (no store): the names the backend has
    if (!m_cutMoveTo.isEmpty()) takeCutMove();   // [net-611] its report came with this snapshot
    if (!m_torrent) {
        torrentBack();   // [up-615] a finished seed (no store) reported again
        return;
    }
    const bool had = m_torrent->hasMetadata();
    m_torrent->refresh();
    if (!had && m_torrent->hasMetadata()) onTorrentMetadata();
    const TorrentSnapshot &sn = m_torrent->snap();
    if (m_btBytesAtStart < 0 && sn.hasMetadata) m_btBytesAtStart = sn.totalDone;
    if (sn.rateDownBps > 0) m_lastDataMs = nowMs();
    markDirty();
    if (m_verify.running && m_verify.torrent) pollTorrentVerify();   // [ver-1]
    if (sn.finished) QTimer::singleShot(0, this, [this] { maybeComplete(); });
}

void Download::onTorrentPieceFinished(int piece)
{
    if (m_torrent) m_torrent->onPieceFinished(piece);
    streamPieceDone(piece);   // [str-1]
}

void Download::onTorrentPieceFailed(int piece)
{
    if (m_torrent) m_torrent->onPieceFailed(piece);
}

void Download::onTorrentFinished()
{
    if (!m_torrent) return;
    m_torrent->refresh();
    QTimer::singleShot(0, this, [this] { maybeComplete(); });
}

void Download::onTorrentError(const QString &text)
{
    if (text.isEmpty()) {   // [iss-12] what it waited for is done (BtPlugin: the names step succeeded after a failure)
        if (m_rec.errorText.isEmpty() || m_errorState) return;
        m_rec.errorText.clear();
        markDirty(true);
        return;
    }
    qCWarning(lcEngine).noquote() << m_rec.id << "torrent error:" << valuesMarked(m_rec, m_partPath, text);
    m_rec.errorText = TypedText::outside(text.left(300));   // [lang-1] the torrent library's words
    markDirty(true);
}

// [ui-j] the torrent of a download removed earlier left the backend after this download took the same
// torrent up again: add it anew (nothing is wrong with this download)
void Download::torrentReAdd()
{
    if (m_torrent) {
        disconnect(m_torrent.get(), nullptr, this, nullptr);
        m_torrent.reset();
    }
    qCInfo(lcEngine) << m_rec.id << "the torrent of the earlier removal is gone: adding it again";
    if (m_active) {
        ensureStore();
        emit needsSchedule();
    }
    markDirty(true);
}

void Download::onTorrentRemoved()
{
    if (!m_movingTo.isEmpty()) {   // [net-611] its move cannot end now
        qCWarning(lcEngine) << m_rec.id << "its torrent left the session while its files were being moved to" << userText(m_movingTo);
        m_movingTo.clear();
        moveEnded();
    }
    if (!m_torrent) return;
    qCWarning(lcEngine) << m_rec.id << "torrent removed from the backend behind our back";
    m_torrent.reset();
    if (!isFinished()) setError(MX_TT("Torrent removed"), true);
}

void Download::onUrlTorrentAdded(const QString &url, const QString &id)
{
    if (!waitsForUrl(url)) return;
    if (!m_promoteUrl.isEmpty() && url == m_promoteUrl) {   // [merge-1] the .torrent of a candidate torrent
        m_promoteUrl.clear();
        TorrentBackend *be = m_host->backend();
        if (!be) return;
        if (id != hexId(m_promoteExpect)) {
            qCInfo(lcEngine) << m_rec.id << "promotion: the .torrent is another torrent (" << id.left(8) << "), trying its magnet";
            be->removeTorrent(id, false);
            m_btTorrentUrls.remove(m_promoteExpect);
            considerPromotion();
            return;
        }
        m_promoteTorrent = id;
        m_promoteFile = -1;
        be->setWantedFiles(id, {-1});
        qCInfo(lcEngine) << m_rec.id << "promotion: .torrent of" << id.left(8) << "added";
        if (be->snapshot(id).hasMetadata) tryPromote();
        return;
    }
    m_pendingTorrentUrl.clear();
    if (!m_rec.hashes.btih.isEmpty() && id != hexId(m_rec.hashes.btih)) {
        qCWarning(lcEngine) << m_rec.id << ".torrent from" << userText(url) << "is a different torrent (" << id.left(8) << "), using the magnet";
        if (m_host->backend()) m_host->backend()->removeTorrent(id, false);
        QString err;
        if (!startTorrent(&err) && !err.isEmpty()) setError(TypedText::either(err), false);
        return;
    }
    m_torrentId = id;
    QString err;
    if (!startTorrent(&err)) setError(err.isEmpty() ? MX_TT("cannot add torrent") : TypedText::either(err), false);
    if (m_active) {
        openMoreSources();
        emit needsSchedule();
    }
}

void Download::onUrlTorrentFailed(const QString &url, const QString &error)
{
    if (!waitsForUrl(url)) return;
    if (!m_promoteUrl.isEmpty() && url == m_promoteUrl) {   // [merge-1] fall back to the magnet
        qCInfo(lcEngine) << m_rec.id << "promotion: .torrent fetch failed (" << error << "), using the magnet";
        m_promoteUrl.clear();
        m_btTorrentUrls.remove(m_promoteExpect);
        considerPromotion();
        return;
    }
    m_pendingTorrentUrl.clear();
    if (url == m_torrentUrlHint && !m_rec.hashes.btih.isEmpty()) {
        qCInfo(lcEngine) << m_rec.id << ".torrent fetch failed (" << error << "), using the magnet";
        QString err;
        if (!startTorrent(&err) && !err.isEmpty()) setError(TypedText::either(err), false);
        return;
    }
    setError(MX_TT("Cannot fetch .torrent: %1").maybe(error), false);
}

// ============================================================================ tick + status

void Download::tick(qint64 now)
{
    if (m_part && !m_torrent && m_rec.hashes.aich.size() == 20) {   // [aich-616] r2 who said the trusted root, connected or not later
        syncAichRoot();
        for (auto &sp : m_slots)
            if (sp->rs && !m_aichSaidBy.contains(sp->key) && sp->rs->aichRootSaid(m_rec.hashes.aich)) m_aichSaidBy.insert(sp->key);
    }
    if (!m_aichRec.isEmpty()) aichTick(now);   // [aich-616]
    if (m_existStage > 0) existTick(now);   // [ask-612]
    // [after-files] a finished row of an earlier session (6.02 left the fragments): once its torrent's state is known
    if (m_disposing.isEmpty() && !m_torrentId.isEmpty() && (m_dropAskedMs > 0 || m_torrent)) {   // [after-files] the backend closed the files of the drop?
        TorrentBackend *be = m_host->backend();
        const TorrentSnapshot sn = !be ? TorrentSnapshot() : m_torrent && m_torrent->hasMetadata() ? m_torrent->snap() : be->snapshot(m_torrentId);
        // [frag-611] each answer once: files released (also by a drop a stop cut, taken up at the start), or nothing now
        const bool fresh = sn.dropSerial > m_dropSerialSeen;
        if (fresh) m_dropSerialSeen = sn.dropSerial;
        if (!sn.dropReleased.isEmpty() && (fresh || m_dropAskedMs > 0)) dropReleased(sn);
        else if (m_dropAskedMs > 0 && fresh && sn.dropReleased.isEmpty() && !sn.dropRunning) m_dropAskedMs = 0;   // nothing now
        else if (m_dropAskedMs > 0 && now - m_dropAskedMs > 10 * 60 * 1000) {   // the backend refused it (not finished)
            m_dropAskedMs = 0;
            qCInfo(lcEngine) << m_rec.id << "the BitTorrent side did not answer in 10 minutes on the unwanted files of its torrent: the engine no longer waits for it";   // [drop-616]
        }
        // [frag-611] unticked while it downloads: they go now
        if (m_dropRunAt > 0 && now >= m_dropRunAt && m_dropAskedMs == 0 && !sn.dropRunning) {
            m_dropRunAt = 0;
            const QList<int> files = isFinished() ? QList<int>() : runningDropFiles(sn);
            if (!files.isEmpty()) {
                m_dropRunLast = now;
                m_dropWithComplete = false;
                qCInfo(lcEngine) << m_rec.id << "unwanted files of its torrent go from the disk while it downloads:" << files.size();
                dropAsked(be, files);
            }
        }
    }
    if (!m_dropLooked && isFinished() && !m_torrentId.isEmpty() && (now / 1000) % 5 == 0) lookForUnwanted();
    if (m_sharePaused || (isFinished() && !m_torrentId.isEmpty() && (now / 1000) % 10 == 0)) syncSharePause();   // [iss-5]
    if (m_errorState && !(m_deadEnd && m_deadEndBanned) && !isFinished() && m_host->settings() && m_host->settings()->b(keys::transfers::AutoRetry)) {
        const qint64 interval = qint64(qMax(5, m_host->settings()->i(keys::transfers::RetryIntervalSec))) * 1000;
        const int maxAttempts = m_host->settings()->i(keys::transfers::RetryMaxAttempts);
        if (!m_errorAtMs) m_errorAtMs = now;
        if (now - m_errorAtMs >= interval && (maxAttempts <= 0 || m_retryAttempts < maxAttempts)) {
            ++m_retryAttempts;
            m_errorAtMs = 0;
            qCInfo(lcEngine) << m_rec.id << "auto-retry" << m_retryAttempts << "after:" << m_rec.errorText;
            retry();
            m_host->finished(this);   // → rebalance (activates it again)
            return;
        }
    } else {
        m_errorAtMs = 0;
    }
    if (m_sizeTried && m_rec.size != linkSize() && !isFinished()) {
        // [ed3k-avail] the authors' finding 1: time in which sources only keep us queued is not counted in the trial
        bool queued = false, slot = false;
        for (const auto &s : m_slots) {
            if (!s->rs) continue;
            const RangeSource::State st = s->rs->state();
            queued = queued || st == RangeSource::Queued;
            slot = slot || st == RangeSource::Ready || st == RangeSource::Busy;
        }
        if (queued && !slot && m_trialTickMs > 0 && now > m_trialTickMs) m_trialQueuedMs += now - m_trialTickMs;
        m_trialTickMs = now;
    }
    if (m_torrent && m_active && !m_torrent->hasMetadata() && !m_metaStalled) {
        const int sec = m_host->settings() && m_host->settings()->value(QString(keys::transfers::MetadataTimeoutSec)).isValid()
                            ? m_host->settings()->i(keys::transfers::MetadataTimeoutSec) : 90;
        // [eng-1] a torrent nobody serves while the search knows a better one holding the same file
        // (the row "Big Buck Bunny.mp4" was one dead single-file torrent and a folder with 500 peers):
        // the part file and that candidate after a third of the time
        QByteArray better;
        const TorrentSnapshot &sn0 = m_torrent->snap();
        const bool betterKnown = sn0.peers + sn0.seeds == 0 && btCandidateReady(now, &better)
                                 && btRank(better, now) > btRank(m_rec.hashes.btih, now);
        qint64 limitMs = qint64(qMax(1, sec)) * 1000 / (betterKnown ? 3 : 1);
        if (streamRestricts()) limitMs = qMin<qint64>(limitMs, m_host->tuning().streamMetadataFallbackMs);   // [str-1] a player waits
        // [iss-7] a web source of a known size does not wait the metadata timeout (90 s): libtorrent
        // cannot use a web seed before the metadata and web seeds cannot give it; the part file checks
        // what it can (nothing but the size when the link has no other hash) and the torrent's pieces
        // check every byte once the metadata comes (promotion, then libtorrent's recheck)
        bool web = false;
        if (m_rec.size > 0)
            for (const auto &sl : m_slots) if (!sl->banned && sl->desc.net == Net::Http) { web = true; break; }
        const bool webEarly = web && !betterKnown;
        if (webEarly)
            limitMs = qMin<qint64>(limitMs, qint64(m_host->tuning().webSeedMetadataWaitMs) * (sn0.peers + sn0.seeds == 0 ? 1 : 3));
        if (now - m_activatedMs > limitMs) {
            if (webEarly)
                qCInfo(lcEngine) << m_rec.id << "no torrent metadata after" << (now - m_activatedMs) / 1000 << "s with"
                                 << sn0.peers + sn0.seeds << "peer(s): the web source starts now";
            if (betterKnown)
                qCInfo(lcEngine) << m_rec.id << "torrent" << m_torrentId.left(8) << "has no peers after" << (now - m_activatedMs) / 1000
                                 << "s; the search knows" << userText(btLabel(better)) << "with a larger swarm";
            m_metaStalled = true;
            if (canFallBackToPart()) {
                fallBackToPart();
                return;
            }
            qCInfo(lcEngine) << m_rec.id << "no torrent metadata after" << sec << "s and nothing else to try, still looking";
            markDirty(true);
        }
    }
    if (m_torrent && m_active && m_host->backend()) {
        // [engine-4] a torrent nobody serves is announced again (DHT + trackers): every 2 min for the
        // first 10 min, then every Auto-Find-Sources interval (libtorrent alone waits up to 30 min)
        const TorrentSnapshot &sn0 = m_torrent->snap();
        if (sn0.peers + sn0.seeds == 0 && !sn0.finished) {
            const int afs = effectiveAfs();
            const qint64 every = now - m_activatedMs < 600000 ? 120000 : qint64(afs > 0 ? afs : 30) * m_host->tuning().afsMinuteMs;
            if (now - qMax(m_lastReannounceMs, m_activatedMs) >= every) {
                m_lastReannounceMs = now;
                m_host->backend()->reannounce(m_torrentId);
                qCDebug(lcEngine) << m_rec.id << "no peers: announcing the torrent again";
            }
        }
    }
    if (m_verify.running && m_verify.torrent && m_torrent) pollTorrentVerify();   // [ver-1]
    if (m_repairWhole && m_awaitSetsUntil && now > m_awaitSetsUntil) {   // [ver-1] no block hashes came
        giveUpRepair(MX_TR("no network gave block hashes to locate the damage"));
        return;
    }
    if (m_verifyNoteUntilMs && now > m_verifyNoteUntilMs) {
        m_verifyNoteUntilMs = 0;
        m_verifyNote.clear();
    }
    if (m_torrent) {
        m_torrent->refresh();
        if (m_active && m_torrent->hasMetadata()) {
            QHash<int, TorrentStore::Lane> lanes;
            for (const auto &s : m_slots) {
                if (s->fileIndex < 0 || !slotReady(s.get()) || !slotUsable(s.get())) continue;
                if (slotAvailability(s.get()).isEmpty()) continue;   // [ed3k2-604] holds nothing now: no pieces kept for it
                TorrentStore::Lane &l = lanes[s->fileIndex];
                l.file = s->fileIndex;
                ++l.readySources;
                l.rateBps += s->rate.rate(now, 10);
                if (s->rs->forwardOnly()) {   // [slsk-1]
                    l.forwardFrom = s->base + qMax<qint64>(0, s->rs->streamPosition());
                    if (!s->reqs.isEmpty()) l.forwardFrom = qMax(l.forwardFrom, s->reqs.last().end());
                }
            }
            m_torrent->plan(lanes.values(), now);
        }
    }
    if (m_active) {
        checkTimeouts(now);
        replaceSlowSources(now);
        cancelRedundant();
        findSources(false);
        considerProvisional(now);   // [engine-4]
        openMoreSources();
        if (!m_promoteTorrent.isEmpty()) tryPromote();
        // [merge-1] a torrent hinted before the part file existed (or the next candidate torrent)
        else if (m_part && !m_promoting && (!m_hinted.btih.isEmpty() || !m_rec.hashes.btih.isEmpty())) considerPromotion();
        watchPromotion(now);   // [eng-1] no file list: announce again, the next candidate, set-aside ones back
        if (checkDeadEnd(now)) return;
        if (m_awaitHashSetUntil && now > m_awaitHashSetUntil) {
            m_awaitHashSetUntil = 0;
            wholeFileFailed({QStringLiteral("no hash set arrived")});
        }
        maybeComplete();
        emit needsSchedule();
    }
    // rate smoothing
    int raw = 0;
    for (const auto &s : m_slots) if (s->rs) raw += s->rate.rate(now, 5);
    if (m_torrent) raw += m_torrent->snap().rateDownBps;
    m_rateEma = m_lastRateSampleMs ? 0.6 * m_rateEma + 0.4 * raw : raw;
    m_lastRateSampleMs = now;
    updateStatus();
    if (m_dirtyBlob && now - m_lastPersistMs >= m_host->tuning().persistIntervalMs) persist(false);
}

void Download::setState(TransferState st, const TypedText &text)
{
    const bool changed = int(st) != m_rec.state || text.english() != m_rec.statusText;
    m_rec.state = int(st);
    m_rec.statusText = text;
    if (changed) {
        if (recordDao()) recordDao()->updateProgress(m_rec.id, m_rec.state, m_rec.done, m_rec.statusText);   // [str-1]
        markDirty(true);
    }
}

void Download::setError(const TypedText &text, bool pauseIt)
{
    m_rec.errorText = text;
    if (pauseIt) {
        m_userPaused = true;
        m_errorState = false;
    } else {
        m_errorState = true;
    }
    if (m_active) {
        m_active = false;
        closeAllSources();
        stopFindSources();
        if (m_torrent) {
            m_torrent->releaseAll();
            m_host->backend()->pauseTorrent(m_torrentId);
        }
    }
    updateStatus();
    persist(true);
    m_host->finished(this);   // frees the queue slot
}

void Download::updateStatus()
{
    if (isFinished() || m_completing) return;
    if (m_userPaused) {
        TypedText why = m_rec.errorText.isEmpty() ? m_verifyNote : m_rec.errorText.toTyped();   // [ver-1] the check's outcome
        if (why.isEmpty() && m_repairWhole) why = MX_TT("damaged; block hashes are asked for when it runs");
        // [lang-1] review 2: the check's outcome is a text of ours, an error may come from elsewhere
        if (m_rec.errorText.isEmpty() && !why.isEmpty())
            setState(TransferState::Paused, MX_TT("Paused (%1)").ours(why));   // review 3: the classic wording
        else
            setState(TransferState::Paused, why.isEmpty() ? transferStateTyped(TransferState::Paused) : MX_TT("Paused (%1)").arg(why));
        return;
    }
    if (m_errorState) {
        setState(TransferState::Error, m_rec.errorText.isEmpty() ? transferStateTyped(TransferState::Error) : m_rec.errorText.toTyped());
        return;
    }
    if (m_askFiles == 2) {   // [ask-files] the user is to choose its files (double click or Select Files...)
        setState(TransferState::Queued, MX_TT("Waiting: choose its files"));
        return;
    }
    if (m_existStage == 2) {   // [ask-612] files of the same names are in its folder: the user answers (double click)
        setState(TransferState::Queued, MX_TT("Waiting: a file of this name is in its folder"));
        return;
    }
    if (!m_active) {
        setState(TransferState::Queued, transferStateTyped(TransferState::Queued));
        return;
    }
    if (m_promoting) {
        setState(TransferState::Verifying, transferStateTyped(TransferState::Verifying));
        return;
    }
    if (m_awaitHashSetUntil) return;
    if (m_repairWhole && m_awaitSetsUntil) {   // [ver-1]
        setState(TransferState::Verifying, MX_TT("Damaged: asking the networks for block hashes to find the damaged parts..."));
        return;
    }
    if (!m_movingTo.isEmpty()) {   // [engine-3] torrent move_storage running
        setState(TransferState(m_rec.state), MX_TT("Moving..."));
        return;
    }
    const qint64 now = nowMs();
    bool transferring = false, queued = false, connecting = false;
    int bestRank = INT_MAX;
    for (const auto &s : m_slots) {
        if (!s->rs) continue;
        if (s->rate.lastActivityMs() && now - s->rate.lastActivityMs() < 5000) transferring = true;
        const RangeSource::State st = s->rs->state();
        if (st == RangeSource::Queued) {
            queued = true;
            const int r = s->rs->descriptor().extra.value(QStringLiteral("queueRank")).toInt();
            if (r > 0) bestRank = qMin(bestRank, r);
            else {
                static const QRegularExpression num(QStringLiteral("(\\d+)"));
                const auto mm = num.match(s->rs->stateText());
                if (mm.hasMatch()) bestRank = qMin(bestRank, mm.captured(1).toInt());
            }
        } else if (st == RangeSource::Connecting || st == RangeSource::Idle || st == RangeSource::Ready || st == RangeSource::Busy) {
            connecting = true;
        }
    }
    if (m_torrent) {
        const TorrentSnapshot &sn = m_torrent->snap();
        if (!m_torrent->hasMetadata()) {
            // [engine-4] say what we wait for: peers to ask for the torrent's file list
            const int conn = sn.peers + sn.seeds;
            TypedText what;
            if (conn > 0) what = MX_TT("getting the file list from %1").arg(mx::typedNoun(conn, MX_TR("peer")));
            else what = MX_TT("looking for peers (DHT, trackers)");
            // [lang-1] review 3: the classic wording, typed: the notes of the index and the trackers follow the
            // sentence as before (withSourceNotes)
            if (m_askFiles == 1)   // [ask-files] only the list is fetched; the user chooses the files when it is here
                setState(TransferState::FindingSources, m_metaStalled ? MX_TT("Fetching its file list: no peer has sent it yet, still asking")
                                                        : conn > 0    ? MX_TT("Fetching its file list from %1").arg(mx::typedNoun(conn, MX_TR("peer")))
                                                                      : MX_TT("Fetching its file list: looking for peers (DHT, trackers)"));
            else if (m_metaStalled && conn == 0)
                setState(TransferState::FindingSources, withSourceNotes(MX_TT("No sources found yet, still looking"), true));
            else if (!m_indexName.isEmpty())   // [core-5] a hit from a torrent index: the original WinMX wording
                setState(TransferState::FindingSources, fetchingFromIndexText());
            else
                setState(TransferState::FindingSources, withSourceNotes(MX_TT("Finding sources... %1").ours(what), false));
            return;
        }
        if (sn.state == TransferState::Verifying) {
            setState(TransferState::Verifying, transferStateTyped(TransferState::Verifying));
            return;
        }
        if (sn.rateDownBps > 0 || transferring) {
            setState(TransferState::Transferring, transferStateTyped(TransferState::Transferring));
            return;
        }
        if (sn.peers + sn.seeds > 0 || connecting) {
            // [engine-4] peers connected but nobody sends: say so (a swarm of stuck leechers looks
            // like "Connecting..." forever otherwise)
            if (sn.seeds == 0 && sn.peers > 0 && !connecting && now - m_activatedMs > 60000) {
                setState(TransferState::Connecting,
                         withSourceNotes(MX_TT("Connected to %1, none has the missing parts yet").arg(mx::typedNoun(sn.peers, MX_TR("peer"))), true));
            }
            else
                setState(TransferState::Connecting, transferStateTyped(TransferState::Connecting));
            return;
        }
        if (queued) {
            setState(TransferState::RemotelyQueued, bestRank < INT_MAX ? MX_TT("Remotely Queued (%1)").num(bestRank)
                                                                       : transferStateTyped(TransferState::RemotelyQueued));
            return;
        }
        // [engine-4] metadata known, nobody connected
        if (now - m_activatedMs > 180000) {
            const TypedText head = withSourceNotes(MX_TT("No peers found yet"), true);
            setState(TransferState::FindingSources, head.english() == QLatin1String("No peers found yet")
                                                        ? MX_TT("No peers found yet, asking again every few minutes")
                                                        : MX_TT("%1, asking again every few minutes").arg(head));
        } else {
            setState(TransferState::FindingSources, withSourceNotes(MX_TT("Finding sources... looking for peers (DHT, trackers)"), false));
        }
        return;
    }
    if (m_pendingTorrentUrl.size()) {
        setState(TransferState::FindingSources, fetchingFromIndexText());
        return;
    }
    if (transferring) {
        setState(TransferState::Transferring, transferStateTyped(TransferState::Transferring));
    } else if (queued) {
        setState(TransferState::RemotelyQueued, bestRank < INT_MAX ? MX_TT("Remotely Queued (%1)").num(bestRank)
                                                                   : transferStateTyped(TransferState::RemotelyQueued));
    } else if (connecting) {
        setState(TransferState::Connecting, transferStateTyped(TransferState::Connecting));
    } else {
        const int timeout = m_host->settings() ? m_host->settings()->i(keys::transfers::PendingDownloadTimeoutSec) : 300;
        const int waiting = waitingUnverified();
        // [engine-4] what source discovery is doing right now, so a waiting download is not a mystery
        const TypedText disc = discoveryText(now);
        const bool btihOnly = !m_rec.hashes.btih.isEmpty() && m_rec.hashes.ed2k.isEmpty() && m_rec.hashes.sha1.isEmpty()
                              && m_rec.hashes.tth.isEmpty() && m_rec.hashes.sha256.isEmpty() && m_rec.hashes.md5.isEmpty()
                              && m_rec.hashes.blake3.isEmpty();
        // [lang-1] review 2: whole sentences, the discovery part a text of ours (discoveryText); the English is
        // the classic one ("<state> - <what discovery does>", as discoveryText began with "- ")
        if (waiting > 0)
            setState(TransferState::FindingSources,
                     MX_TN("Finding sources... (%n unverified source waits for %1) - %2", "Finding sources... (%n unverified sources wait for %1) - %2", waiting).ours(btihOnly ? MX_TT("the torrent's file list") : MX_TT("a part hash set")).ours(disc));
        else if (now - qMax(m_lastDataMs, m_activatedMs) > qint64(timeout) * 1000 && openSources() == 0)
            setState(TransferState::TimedOut, MX_TT("Timed Out (Waiting for Network Reply) - %1").ours(disc));
        else
            setState(TransferState::FindingSources, MX_TT("Finding sources... - %1").ours(disc));
    }
}

bool Download::checkDeadEnd(qint64 now)
{
    // Every source we ever had is banned (fake / corrupt) or failed over and over, and nothing came
    // in for a while: stop with a clear error instead of retrying forever (manual Retry or new
    // sources revive it). BitTorrent swarms are libtorrent's business and never count as dead.
    if (m_torrent || !m_promoteTorrent.isEmpty() || m_slots.empty() || isFinished()) return false;
    int banned = 0, dead = 0, considered = 0;
    for (const auto &s : m_slots) {
        if (s->rs) return false;
        if (s->removedByUser) continue;   // [glue-2] the user dropped it: neither good nor bad
        ++considered;
        if (s->banned) ++banned;
        else if (s->failures >= 5) ++dead;
        else return false;
    }
    if (considered == 0) return false;
    const bool allBanned = banned == considered;
    if (!allBanned && now - qMax(m_lastDataMs, m_activatedMs) < m_host->tuning().deadEndMs) return false;
    // [set-1] only a download whose every source sent the wrong file stays stopped; one whose sources
    // all failed is tried again by "Automatically retry failed downloads" too (sources come back
    // online), so Retry every / Retry attempts mean something (they applied to torrent errors only)
    m_deadEnd = true;            // new sources revive it
    m_deadEndBanned = allBanned;
    qCWarning(lcEngine) << m_rec.id << "giving up:" << banned << "sources banned," << dead << "failed repeatedly";
    setError(allBanned ? MX_TT("File Mismatch: every source sent bad data or the wrong file")
                       : MX_TT("File/User Unavailable: every source failed"), false);
    return true;
}

int Download::waitingUnverified() const
{
    // untrusted (candidate / hint-only) sources that cannot be used because nothing could verify
    // their data before the whole file is there (no trusted part hashes / TTH leaves yet)
    if (!m_part || m_part->scheme() != PartStore::NoUnits) return 0;
    int n = 0;
    for (const auto &s : m_slots) if (!s->trusted && !s->banned && !provisionalUsable(s.get())) ++n;
    return n;
}

qint64 Download::bufferedBytes() const
{
    const Store *s = store();
    return s ? s->bufferedBytes() : 0;
}

TransferInfo Download::info() const
{
    TransferInfo t;
    const qint64 now = nowMs();
    t.id = m_rec.id;
    t.name = m_rec.name;
    t.originalName = originalName();   // [iss-12]
    t.savePath = m_rec.savePath;
    if (t.savePath.isEmpty() || (!isFinished() && m_part)) t.savePath = isFinished() ? m_rec.savePath : (m_part ? m_part->path() : m_rec.savePath);
    t.size = m_rec.size;
    t.done = m_rec.done;
    t.state = TransferState(m_rec.state);
    t.statusText = m_rec.statusText.isEmpty() ? ShownText(transferStateTyped(t.state)) : m_rec.statusText;
    t.errorText = m_rec.errorText;
    t.hashes = m_rec.hashes;
    t.isBundle = m_rec.isBundle;
    t.files = m_rec.files;
    t.chooseFiles = choosingFiles();   // [ask-files]
    t.existWait = m_existStage == 3 ? 0 : m_existStage;   // [ask-612]
    if (m_existStage == 2) {
        t.existFiles = m_existRel;
        t.existFolder = QDir::toNativeSeparators(m_existSave);
        t.existSameSize = m_existSame;
    }
    t.priority = m_rec.priority;
    t.added = m_rec.added;
    t.completed = m_rec.completed;
    t.finishedBefore = m_finishedBefore && isFinished() && m_rec.completed == m_completedBefore;   // [ui-k]
    // [engine-4] every known source is a row (truthful state, original WinMX wording), not only open sessions
    QSet<int> nets;
    const bool showRows = !isFinished();
    int active = 0;
    for (const auto &s : m_slots) if (!s->banned) ++t.sourcesTotal;
    if (showRows) sourceRows(t.sources, nets, &active, now);
    else for (const auto &s : m_slots) if (s->rs && s->rate.lastActivityMs() && now - s->rate.lastActivityMs() < 5000) ++active;
    t.sourcesActive = active;
    if (m_torrent) {
        const TorrentSnapshot &sn = m_torrent->snap();
        if (m_torrent->hasMetadata() && !isFinished()) {
            t.size = sn.totalSize;
            t.done = sn.totalDone;
        }
        t.sourcesTotal += qMax(sn.peers + sn.seeds, qMax(0, sn.peersTotal) + qMax(0, sn.seedsTotal));
        int peersActive = 0;
        if (showRows) {
            torrentRows(t.sources, nets, &peersActive);
        } else {
            for (const TransferSource &p : sn.sources) if (p.rateBps > 0) ++peersActive;
        }
        t.sourcesActive += peersActive;
        if (sn.rateDownBps > 0 || peersActive > 0) nets.insert(int(Net::BitTorrent));
        if (m_torrent->hasMetadata()) {
            QList<BundleFile> files;
            for (int i = 0; i < sn.files.size(); ++i) {
                if (m_torrent->isPadFile(i)) continue;
                BundleFile b;
                b.path = QDir::fromNativeSeparators(sn.files.at(i).path);   // '/' also on Windows (the windows split it into folders)
                b.size = sn.files.at(i).size;
                b.index = i;
                b.done = sn.files.at(i).done;
                b.wanted = sn.files.at(i).priority > 0;
                files << b;
            }
            if (m_rec.isBundle) t.files = files;
            else if (files.size() > 1) {   // [bundle-1] one file of a torrent of several
                t.torrentName = sn.name;
                t.torrentFiles = files;
            }
        }
        t.rateUpBps = sn.rateUpBps;
    } else if (m_rec.isBundle && !m_rec.files.isEmpty()) {
        // [after-files] no store (finished in an earlier session): what it wants as the row says, what is here as the
        // torrent counts it (Select Files on a completed row marks those files as here)
        const QSet<int> wanted(m_rec.wantedFiles.cbegin(), m_rec.wantedFiles.cend());
        const TorrentSnapshot sn = !m_torrentId.isEmpty() && m_host->backend() ? m_host->backend()->snapshot(m_torrentId) : TorrentSnapshot();
        const bool known = !sn.id.isEmpty() && sn.hasMetadata;
        for (BundleFile &b : t.files) {
            b.wanted = wanted.isEmpty() || wanted.contains(b.index);
            if (known && b.index >= 0 && b.index < sn.files.size()) {
                const TorrentFile &f = sn.files.at(b.index);
                b.done = torrentFileComplete(sn, f) ? f.size : qMin(f.done, f.size);
            } else {
                b.done = isFinished() && b.wanted ? b.size : -1;
            }
        }
    } else if (!m_rec.isBundle && m_rec.hashes.btFileIndex >= 0 && !m_torrentId.isEmpty() && m_host->backend()) {
        // [bundle-1] finished in an earlier session (no store): the torrent its file is part of, as the backend has it
        const TorrentSnapshot sn = m_host->backend()->snapshot(m_torrentId);
        if (sn.hasMetadata) {
            QList<BundleFile> files;
            for (int i = 0; i < sn.files.size(); ++i) {
                if (padPath(QDir::fromNativeSeparators(sn.files.at(i).path))) continue;
                BundleFile b;
                b.path = QDir::fromNativeSeparators(sn.files.at(i).path);   // '/' also on Windows (the windows split it into folders)
                b.size = sn.files.at(i).size;
                b.index = i;
                b.done = sn.files.at(i).done;
                b.wanted = sn.files.at(i).priority > 0;
                files << b;
            }
            if (files.size() > 1) {
                t.torrentName = sn.name;
                t.torrentFiles = files;
            }
        }
    }
    if (m_part && !isFinished()) {
        t.done = (m_part->scheme() == PartStore::NoUnits) ? m_part->heldBytes() : m_part->verifiedBytes();
        if (m_part->extent() < 0) t.size = 0;
        // [eng-1] a torrent that holds this file is known: BitTorrent has its line from that moment on
        if (showRows && btCandidateKnown()) {
            TransferSource r;
            r.net = r.user.net = Net::BitTorrent;
            QByteArray cur = hash::fromHex(m_promoteTorrent);
            if (cur.isEmpty() && !m_promoteExpect.isEmpty() && !m_promoteUrl.isEmpty()) cur = m_promoteExpect;
            if (cur.isEmpty()) cur = !m_hinted.btih.isEmpty() ? m_hinted.btih : m_rec.hashes.btih;
            const QString n = m_btNames.value(cur);
            r.user.name = cur.isEmpty() ? QStringLiteral("BitTorrent") : n.isEmpty() ? MX_TR("Torrent #%1").arg(outsideText(hexId(cur).left(8))) : MX_TR("Torrent \"%1\"").arg(outsideText(n));
            // no connection text: the Network column says "BT", not "BT BitTorrent"
            r.statusText = btPartStatus(now);
            t.sources.prepend(r);
        }
    }
    if (isFinished() && t.size > 0) t.done = t.size;
    if (showRows && m_active) discoveryRows(t.sources);
    t.autoFindSourcesMin = effectiveAfs();   // [engine-4]
    t.autoEnterQueue = effectiveAeq();
    t.sequential = m_seq;                // [dl-1]
    t.i2pMode = canSetI2pMode() ? int(i2pMode()) : -1;   // [i2p-1]
    t.i2pOnlyClosed = t.i2pMode >= 0 && !onlyAllowed();
    t.i2pNow = t.i2pMode > 0 && m_host->i2pReady();   // [iss-10] issue #41
    t.firstLastFirst = m_firstLast;
    t.orderFollowedBy = orderFollowers();
    // [core-5] the Network column of the parent row: the networks feeding the download now plus
    // every network it has a usable (not banned) source on, also while nothing is transferring
    if (!isFinished()) {
        // [bundle-1] a source of one file of a torrent (another network's copy of that file) counts while that file is
        // wanted and still missing: a widened row does not name a network that has nothing more to give it
        QSet<QString> idle;
        if (m_rec.isBundle && m_torrent && m_torrent->hasMetadata()) {
            const TorrentSnapshot &sn = m_torrent->snap();
            for (const TorrentFile &f : sn.files)
                if (f.priority <= 0 || (f.size > 0 && f.done >= f.size)) idle.insert(slashed(f.path));
        }
        for (const auto &s : m_slots) {
            if (s->banned || s->removedByUser || s->desc.net == Net::Unknown) continue;
            const QString bp = slashed(s->desc.extra.value(QStringLiteral("bundlePath")).toString());
            if (!bp.isEmpty() && s->desc.net != Net::BitTorrent && !idle.isEmpty() && std::any_of(idle.cbegin(), idle.cend(), [&bp](const QString &p) {
                    return p == bp || p.endsWith(QLatin1Char('/') + bp) || bp.endsWith(QLatin1Char('/') + p);
                }))
                continue;
            nets.insert(int(s->desc.net));
        }
        if (m_torrent || !m_pendingTorrentUrl.isEmpty()) nets.insert(int(Net::BitTorrent));
        if (m_part && btCandidateKnown()) nets.insert(int(Net::BitTorrent));   // [eng-1] a candidate already
        // [iss-10] issue #41: sources were found, none is usable now (banned, removed): where they were found
        if (nets.isEmpty())
            for (const auto &s : m_slots)
                if (s->desc.net != Net::Unknown) nets.insert(int(s->desc.net));
    } else {
        nets.clear();   // [iss-10] issue #41: a finished file: where it is offered now, not where it came from
        for (Net n : offeredNow()) nets.insert(int(n));   // [iss-47] round 3: as the engine's check took it last
    }
    nets.remove(int(Net::Unknown));
    for (int n : nets) t.networks << Net(n);
    // [iss-10] the networks the file really came over first, most bytes first (verified bytes of every session,
    // this session's bytes of the sources, the torrent's own), then the others in the usual order: a list too long
    // for the cell ends in "...", the networks that matter stay in view
    QHash<int, qint64> got = m_verifiedByNet;
    QHash<int, qint64> session;
    for (const auto &s : m_slots)
        if (s->desc.net != Net::Unknown) session[int(s->desc.net)] += s->bytes;
    for (auto it = session.constBegin(); it != session.constEnd(); ++it) got[it.key()] = qMax(got.value(it.key()), it.value());
    if (m_torrent)
        got[int(Net::BitTorrent)] += qMax<qint64>(0, m_torrent->snap().totalDone - m_torrent->injectedBytes());
    std::sort(t.networks.begin(), t.networks.end(), [&got](Net a, Net b) {
        const qint64 ga = got.value(int(a)), gb = got.value(int(b));
        return ga != gb ? ga > gb : int(a) < int(b);
    });
    t.rateDownBps = (m_active && !isFinished()) ? int(m_rateEma) : 0;
    if (t.rateDownBps > 0 && t.size > t.done) t.etaSec = int(qMin<qint64>((t.size - t.done) / qMax(1, t.rateDownBps), 99 * 3600));
    if (!isFinished()) pieceMapOf(&t.pieceMap, &t.pieceFill);   // [ui-i]
    if (!isFinished()) {   // [diag-1]
        t.diagnosis = m_diagnosis;
        t.diagnosisLevel = m_diagnosisLevel;
    }
    if (isFinished() && torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId)) {   // [iss-5] its seeding
        t.sharing = sharing();
        if (m_sharePaused) {
            t.statusText = MX_TT("%1, paused").arg(mx::transferStateTyped(TransferState::Completed));
        } else if (TorrentBackend *be = m_host->backend()) {
            const QString why = be->snapshot(m_torrentId).notSeeding;
            if (!why.isEmpty()) t.statusText = MX_TT("%1, not seeding: %2").arg(mx::transferStateTyped(TransferState::Completed)).ours(why);
            // [iss-47] round 3: the state stays Completed ("Complete", as every finished row of the classic list); the
            // text says the seeding as it says its pause and why it does not seed
            //: [iss-47] round 3, Transfers status of a finished torrent that uploads to other BitTorrent users (seeds).
            //: %1 is "Complete"; beside "%1, paused" and "%1, not seeding: %2"
            else if (t.sharing == 1 && QString(t.statusText) == transferStateText(TransferState::Completed))   // not over a note
                t.statusText = MX_TT("%1, seeding").arg(mx::transferStateTyped(TransferState::Completed));
        }
    }
    // [mine-614b] a download of a torrent that also holds a file the user took out of the shared files (or out of
    // BitTorrent) since it was complete: the torrent is stopped, it would offer that file's pieces; shared again, it goes on
    if (!isFinished() && m_active && !m_userPaused && m_torrent && m_torrent->hasMetadata()) {
        const TorrentSnapshot &sn = m_torrent->snap();
        if (sn.paused && !sn.unsharedFile.isEmpty() && sn.unsharedFile != QLatin1String("?"))
            //: Transfers, the Status of a torrent download that stopped: %1 is the name of a file of the same torrent
            //: that the user took out of Shared Files (or out of BitTorrent there) after it was complete. The torrent
            //: would offer that file to other users; it downloads again when the file is shared again
            t.statusText = MX_TT("Stopped: \"%1\" is no longer shared on BitTorrent").user(QFileInfo(sn.unsharedFile).fileName());
    }
    if (!m_verify.running && !m_verifyNote.isEmpty() && m_verifyNoteUntilMs > now && !isFinished() && !m_userPaused)
        t.statusText = MX_TT("%1 (verified: %2)").arg(t.statusText.toTyped()).arg(m_verifyNote);   // [lang-1] review 5: the status with its pieces   // [ver-1] the check's outcome, a moment
    if (m_verify.running) {   // [ver-1] Verify File: the state of the row while it is checked
        t.state = TransferState::Verifying;
        t.statusText = verifyStatusText();
        t.rateDownBps = 0;
        t.etaSec = -1;
    }
    if (m_verifyWanted && !m_verify.running) {   // [iss-11] Verify File waits for its turn
        t.statusText = isFinished() ? MX_TT("%1, waiting to verify").arg(transferStateTyped(TransferState::Completed))
                                    : MX_TT("Waiting to verify (%1)").arg(t.statusText.toTyped());   // [lang-1] review 3: typed
    }
    if (m_checkFirst && !isFinished())   // [safe-1]
        t.statusText = m_verify.running ? MX_TT("%1 (OctoMX was not closed properly)").arg(t.statusText.toTyped())
                                        : (m_userPaused ? MX_TT("Paused, waiting to be checked (OctoMX was not closed properly)")
                                                        : MX_TT("Waiting to be checked (OctoMX was not closed properly)"));
    if (m_streamOn && !m_streamNote.isEmpty() && !isFinished()) {   // [str-1] what the API does with it
        // [lang-1] review 2: one text of ours, the note and the state each a text of ours
        t.statusText = m_streamRestrict ? m_streamNote : MX_TT("%1 (%2)").arg(m_streamNote).arg(t.statusText.toTyped());
        if (m_streamRestrict) t.etaSec = -1;
    }
    return t;
}

// [ui-i] the map of the file for the Transfers bar. In progress = the ranges requested from open
// sources right now (and what the store receives / checks now); a restored download whose store does
// not exist yet shows what its stored state says it has.
void Download::pieceMapOf(QByteArray *state, QByteArray *fill) const
{
    state->clear();
    fill->clear();
    if (m_torrent && !m_active) {
        // paused / queued by us: libtorrent may not have reported the pause yet, nothing arrives
        TorrentSnapshot sn = m_torrent->snap();
        sn.downloading.clear();
        TorrentStore::mapOf(sn, {}, 512, state, fill);
        return;
    }
    if (const Store *st = store()) {
        RangeSet inFlight;
        for (const auto &s : m_slots) {
            if (!s->rs) continue;
            for (const Request &q : s->reqs) inFlight.add(q.off, q.end());
        }
        st->pieceMap(512, inFlight, state, fill);
        return;
    }
    if (!m_torrentId.isEmpty()) {
        TorrentBackend *be = m_host->backend();
        if (be && be->torrents().contains(m_torrentId)) {
            TorrentSnapshot sn = be->snapshot(m_torrentId);
            sn.downloading.clear();   // not running in this session: nothing is arriving
            TorrentStore::mapOf(sn, {}, 512, state, fill);
        }
        return;
    }
    if (m_rec.size <= 0 || !m_pendingTorrentUrl.isEmpty()) return;
    // the same choice as PartStore: with fine units only verified bytes count, else the held ones
    const bool units = !m_ed2kParts.isEmpty() || (!m_tthLeaves.isEmpty() && m_tthUnit > 0)
                       || (!m_rec.hashes.ed2k.isEmpty() && m_rec.size < PartStore::Ed2kPart);
    RangeSet complete = m_restoreVerified;
    if (!units) complete.add(m_restoreHeld);
    PartStore::mapOf(512, m_rec.size, complete, state, fill);
}

// [diag-1] Connection Test counters (cheap: walks the slots once)
diag::DownloadFacts Download::diagFacts() const
{
    diag::DownloadFacts f;
    const qint64 now = nowMs();
    f.id = m_rec.id;
    f.name = m_rec.name;
    f.state = TransferState(m_rec.state);
    f.active = m_active;
    f.paused = m_userPaused || f.state == TransferState::Paused;
    f.finished = isFinished();
    f.error = hasError();
    f.isTorrent = m_torrent != nullptr;
    f.torrentId = m_torrentId;
    f.fetchingTorrentFile = !m_pendingTorrentUrl.isEmpty();
    f.indexSeeds = m_indexSeeds;
    f.indexPeers = m_indexPeers;
    f.indexName = m_indexName;
    f.size = m_rec.size;
    f.done = m_rec.done;
    f.rateBps = m_active ? int(m_rateEma) : 0;
    f.activeSec = m_active && m_activatedMs > 0 ? (now - m_activatedMs) / 1000 : 0;
    for (const auto &sp : m_slots) {
        const SourceSlot *s = sp.get();
        if (s->isTorrentLink || s->removedByUser) continue;
        if (s->banned) {
            ++f.sourcesBanned;
            continue;
        }
        ++f.sourcesKnown;
        f.knownByNet[int(s->desc.net)] += 1;
        if (s->rs) {
            const RangeSource::State st = s->rs->state();
            if (st == RangeSource::Queued) {
                ++f.sourcesQueued;
                if (s->queueRank > 0 && (f.bestQueueRank == 0 || s->queueRank < f.bestQueueRank)) f.bestQueueRank = s->queueRank;
            }
            if (st != RangeSource::Failed && st != RangeSource::Closed) ++f.sourcesOpen;
            if (s->rate.lastActivityMs() && now - s->rate.lastActivityMs() < 5000) ++f.sourcesTransferring;
        } else if (s->failures > 0 || !s->lastError.isEmpty()) {
            ++f.sourcesFailed;
            if (!s->lastError.isEmpty()) f.failReasons[s->lastError.left(80)] += 1;
        }
    }
    return f;
}

bool Download::setDiagnosis(const ShownText &text, int level)
{
    if (text == m_diagnosis && level == m_diagnosisLevel) return false;
    m_diagnosis = text;
    m_diagnosisLevel = level;
    return true;
}

TransferInfo Download::briefInfo() const
{
    TransferInfo t;
    t.id = m_rec.id;
    t.name = m_rec.name;
    t.originalName = originalName();   // [iss-12]
    t.size = m_rec.size;
    t.done = m_rec.done;
    t.state = TransferState(m_rec.state);
    t.statusText = m_rec.statusText;
    t.hashes = m_rec.hashes;
    t.isBundle = m_rec.isBundle;
    t.priority = m_rec.priority;
    t.savePath = m_rec.savePath;
    t.rateDownBps = (m_active && !isFinished() && !m_verify.running) ? int(m_rateEma) : 0;   // [ui-l]
    t.sequential = m_seq;                // [dl-1]
    t.i2pMode = canSetI2pMode() ? int(i2pMode()) : -1;   // [i2p-1]
    t.i2pOnlyClosed = t.i2pMode >= 0 && !onlyAllowed();
    t.i2pNow = t.i2pMode > 0 && m_host->i2pReady();   // [iss-10] issue #41
    t.firstLastFirst = m_firstLast;
    if (m_verify.running) {              // [ver-1]
        t.state = TransferState::Verifying;
        t.statusText = verifyStatusText();
    }
    return t;
}

QVariantMap Download::debugInfo() const
{
    QVariantMap m;
    m.insert(QStringLiteral("store"), m_torrent ? QStringLiteral("torrent") : m_part ? QStringLiteral("part") : QStringLiteral("none"));
    m.insert(QStringLiteral("torrentId"), m_torrentId);
    m.insert(QStringLiteral("active"), m_active);
    m.insert(QStringLiteral("checkFirst"), m_checkFirst);   // [safe-1]
    if (m_part) {
        m.insert(QStringLiteral("syncedBytes"), m_part->synced().total());
        m.insert(QStringLiteral("writtenBytes"), m_part->written().total());
        m.insert(QStringLiteral("syncs"), m_part->syncCount());
        m.insert(QStringLiteral("verifyingUnits"), m_part->verifyingCount());
    }
    QVariantMap byNet;
    for (auto it = m_verifiedByNet.constBegin(); it != m_verifiedByNet.constEnd(); ++it) byNet.insert(netName(Net(it.key())), it.value());
    QVariantMap recvNet;
    for (const auto &s : m_slots) {
        const QString n = netName(s->desc.net);
        recvNet[n] = recvNet.value(n).toLongLong() + s->bytes;
    }
    m.insert(QStringLiteral("verifiedByNet"), byNet);
    m.insert(QStringLiteral("receivedByNet"), recvNet);
    if (m_torrent) {
        m.insert(QStringLiteral("injectedPieces"), m_torrent->injectedCount());
        m.insert(QStringLiteral("injectedBytes"), m_torrent->injectedBytes());
        m.insert(QStringLiteral("reservedPieces"), m_torrent->reservedCount());
        m.insert(QStringLiteral("piecePreverifyFailures"), m_torrent->pieceFailures());
        m.insert(QStringLiteral("totalDone"), m_torrent->snap().totalDone);
        m.insert(QStringLiteral("btPeers"), m_torrent->snap().peers + m_torrent->snap().seeds);
        m.insert(QStringLiteral("btBytesEstimate"), qMax<qint64>(0, m_torrent->snap().totalDone - m_torrent->injectedBytes()
                                                                          - qMax<qint64>(0, m_btBytesAtStart)));
    }
    if (m_part) {
        m.insert(QStringLiteral("held"), m_part->heldBytes());
        m.insert(QStringLiteral("verified"), m_part->verifiedBytes());
        m.insert(QStringLiteral("scheme"), int(m_part->scheme()));
        m.insert(QStringLiteral("hashSetProvider"), m_ed2kSetProvider);
        m.insert(QStringLiteral("hashSetProvisional"), m_ed2kProvisional);
        m.insert(QStringLiteral("partPath"), m_part->path());
    }
    int banned = 0, strikes = 0;
    QVariantList srcList;
    for (const auto &s : m_slots) {
        if (s->banned) ++banned;
        strikes += s->strikes;
        QVariantMap sm;
        sm.insert(QStringLiteral("key"), s->key);
        sm.insert(QStringLiteral("bytes"), s->bytes);
        sm.insert(QStringLiteral("verified"), s->verifiedBytes);
        sm.insert(QStringLiteral("strikes"), s->strikes);
        sm.insert(QStringLiteral("banned"), s->banned);
        sm.insert(QStringLiteral("trusted"), s->trusted);
        sm.insert(QStringLiteral("open"), s->isOpen());
        sm.insert(QStringLiteral("file"), s->fileIndex);
        sm.insert(QStringLiteral("candidate"), s->wasCandidate);
        sm.insert(QStringLiteral("net"), netName(s->desc.net));
        if (!s->lastError.isEmpty()) sm.insert(QStringLiteral("why"), s->lastError);
        srcList << sm;
    }
    m.insert(QStringLiteral("sources"), srcList);
    m.insert(QStringLiteral("banned"), banned);
    m.insert(QStringLiteral("strikes"), strikes);
    m.insert(QStringLiteral("singleSource"), m_singleSource);
    m.insert(QStringLiteral("wholeFileFailures"), m_wholeFileFailures);
    m.insert(QStringLiteral("unitFailures"), m_unitFailures);
    if (!m_movingTo.isEmpty()) m.insert(QStringLiteral("movingTo"), m_movingTo);
    if (!m_moveError.isEmpty()) m.insert(QStringLiteral("moveError"), m_moveError);
    m.insert(QStringLiteral("saveDir"), m_rec.saveDir);
    m.insert(QStringLiteral("failedUnitBytes"), m_failedUnitBytes);
    m.insert(QStringLiteral("aichRecoveries"), m_aichRecoveries);   // [aich-616]
    m.insert(QStringLiteral("aichKeptBytes"), m_aichKeptBytes);
    m.insert(QStringLiteral("aichRefetchBytes"), m_aichRefetchBytes);
    m.insert(QStringLiteral("aichRecovering"), int(m_aichRec.size()));
    m.insert(QStringLiteral("aichOff"), m_aichOff);
    m.insert(QStringLiteral("aichBadFrom"), int(m_aichBadFrom.size()));
    if (m_part) m.insert(QStringLiteral("frozenRanges"), m_part->frozen().toVariant());
    m.insert(QStringLiteral("hinted"), m_hinted.toVariant());
    // [merge-1] the judge and the networks matched only by name and size
    m.insert(QStringLiteral("judge"), judgeText());
    QVariantMap cn;
    for (auto it = m_candNets.constBegin(); it != m_candNets.constEnd(); ++it) {
        QVariantMap c;
        c.insert(QStringLiteral("failed"), it->failed);
        c.insert(QStringLiteral("confirmed"), it->confirmed);
        c.insert(QStringLiteral("dropped"), it->dropped);
        c.insert(QStringLiteral("fetched"), it->fetched);
        cn.insert(netName(Net(it.key())), c);
    }
    m.insert(QStringLiteral("candNets"), cn);
    if (!m_completionNote.isEmpty()) m.insert(QStringLiteral("completionNote"), m_completionNote);
    m.insert(QStringLiteral("torrentCandidates"), int(m_btCandidates.size()));
    // [eng-1] the torrent whose metadata is fetched, the ranked candidates and the BitTorrent row
    m.insert(QStringLiteral("promoteTorrent"), m_promoteTorrent);
    m.insert(QStringLiteral("hintedBtih"), hexId(m_hinted.btih));
    QStringList cands;
    for (const QByteArray &c : m_btCandidates) cands << hexId(c);
    m.insert(QStringLiteral("btCandidateList"), cands);
    if (m_part) m.insert(QStringLiteral("btPartStatus"), btCandidateKnown() ? btPartStatus(nowMs()).english() : QString());
    if (m_torrent) m.insert(QStringLiteral("btSwarmStatus"), btSwarmStatus().english());
    // [dl-1] the block map in store coordinates ([[start, end], ...]: held bytes / complete pieces)
    m.insert(QStringLiteral("sequential"), m_seq);
    m.insert(QStringLiteral("firstLast"), m_firstLast);
    if (m_part) {
        m.insert(QStringLiteral("heldRanges"), m_part->held().toVariant());
    } else if (m_torrent && m_torrent->hasMetadata()) {
        const TorrentSnapshot &sn = m_torrent->snap();
        RangeSet have;
        for (int p = 0; p < sn.have.size(); ++p)
            if (sn.have.testBit(p)) have.add(qint64(p) * sn.pieceLength, qMin(m_torrent->payloadSize(), qint64(p + 1) * sn.pieceLength));
        m.insert(QStringLiteral("heldRanges"), have.toVariant());
        m.insert(QStringLiteral("orderBackend"), m_orderBackendOk);
    }
    // [ui-i] what the map of the Transfers bar is made of (tests and mxcli maplog compare it with the disk)
    {
        RangeSet inFlight;
        for (const auto &s : m_slots) {
            if (!s->rs) continue;
            for (const Request &q : s->reqs) inFlight.add(q.off, q.end());
        }
        m.insert(QStringLiteral("inFlightRanges"), inFlight.toVariant());
        if (m_part) {
            m.insert(QStringLiteral("verifiedRanges"), m_part->verified().toVariant());
            m.insert(QStringLiteral("partSize"), m_part->size());
        } else if (m_torrent && m_torrent->hasMetadata()) {
            const TorrentSnapshot &sn = m_torrent->snap();
            m.insert(QStringLiteral("pieceLength"), sn.pieceLength);
            QVariantList dl, files;
            for (int p = 0; p < sn.downloading.size(); ++p)
                if (sn.downloading.testBit(p)) dl << p;
            m.insert(QStringLiteral("downloadingPieces"), dl);
            QVariantList moving;
            for (int p : m_torrent->reservedPieces()) moving << p;
            m.insert(QStringLiteral("reservedPieceList"), moving);
            for (int i = 0; i < sn.files.size(); ++i) {
                const TorrentFile &f = sn.files.at(i);
                files << QVariantMap{{QStringLiteral("path"), f.path}, {QStringLiteral("offset"), f.offset},
                                     {QStringLiteral("size"), f.size}, {QStringLiteral("priority"), f.priority}};
            }
            m.insert(QStringLiteral("files"), files);
            m.insert(QStringLiteral("savePath"), sn.savePath);
        } else if (!m_torrent && !m_part && !m_torrentId.isEmpty() && m_host->backend()
                   && m_host->backend()->torrents().contains(m_torrentId)) {
            // restored, not resumed: the map comes from the backend's snapshot (pieceMapOf)
            const TorrentSnapshot sn = m_host->backend()->snapshot(m_torrentId);
            m.insert(QStringLiteral("mapFrom"), QStringLiteral("snapshot"));
            m.insert(QStringLiteral("pieceLength"), sn.pieceLength);
            RangeSet have;
            qint64 end = 0;
            for (const TorrentFile &f : sn.files) end = qMax(end, f.offset + f.size);
            for (int p = 0; p < sn.have.size(); ++p)
                if (sn.have.testBit(p)) have.add(qint64(p) * sn.pieceLength, qMin(end, qint64(p + 1) * sn.pieceLength));
            m.insert(QStringLiteral("heldRanges"), have.toVariant());
            QVariantList files;
            for (const TorrentFile &f : sn.files)
                files << QVariantMap{{QStringLiteral("path"), f.path}, {QStringLiteral("offset"), f.offset},
                                     {QStringLiteral("size"), f.size}, {QStringLiteral("priority"), f.priority}};
            m.insert(QStringLiteral("files"), files);
            m.insert(QStringLiteral("savePath"), sn.savePath);
        } else if (!m_torrent && !m_part && m_torrentId.isEmpty()) {
            // restored part file, not resumed: the map comes from the stored ranges (pieceMapOf)
            const bool units = !m_ed2kParts.isEmpty() || (!m_tthLeaves.isEmpty() && m_tthUnit > 0)
                               || (!m_rec.hashes.ed2k.isEmpty() && m_rec.size < PartStore::Ed2kPart);
            m.insert(QStringLiteral("mapFrom"), QStringLiteral("stored"));
            m.insert(QStringLiteral("scheme"), units ? 1 : 0);
            m.insert(QStringLiteral("verifiedRanges"), m_restoreVerified.toVariant());
            RangeSet held = m_restoreHeld;
            held.add(m_restoreVerified);
            m.insert(QStringLiteral("heldRanges"), held.toVariant());
            m.insert(QStringLiteral("partSize"), m_rec.size);
            m.insert(QStringLiteral("partPath"), partPath());
        }
    }
    return m;
}

// ============================================================================ [glue-2] user actions

void Download::findMoreSources()
{
    if (isFinished()) return;
    m_findRound = 0;                       // back to the short re-ask interval
    if (!m_active) return;                 // Locally Queued / paused: asked when it starts
    findSources(true);
    lookupHashLinks();
    if (m_torrent) m_host->backend()->reannounce(m_torrentId);
    markDirty(true);
}

void Download::enterQueue()
{
    if (isFinished()) return;
    if (m_errorState || m_deadEnd) {
        retry();                           // revives errored downloads (and reopens everything)
        m_host->finished(this);            // → rebalance activates it
        return;
    }
    m_queueOverride = true;                // [engine-4] the user wants to wait in every remote queue
    for (auto &s : m_slots) {
        if (s->banned) continue;
        s->retryAtMs = 0;
        s->failures = 0;
        s->holdUntilMs = 0;
        s->aeqParked = false;
    }
    if (m_active) {
        openMoreSources();
        emit needsSchedule();
    }
    updateStatus();
    markDirty(true);
}

bool Download::removeSource(const QString &key)
{
    SourceSlot *s = slotFor(key);
    if (!s || s->removedByUser) return false;
    s->removedByUser = true;
    m_userRemoved.insert(key);
    qCInfo(lcEngine) << m_rec.id << "source removed by the user:" << userText(key);
    ban(s, MX_TT("removed by the user"));
    m_dirtyBlob = true;
    markDirty(true);
    return true;
}

bool Download::setSourcePriority(const QString &key, int priority)
{
    SourceSlot *s = slotFor(key);
    priority = qBound(-1, priority, 1);
    if (!s) return false;
    s->priority = priority;
    if (priority == 0) m_srcPriority.remove(key);
    else m_srcPriority.insert(key, priority);
    if (priority > 0 && !s->rs && m_active) {
        s->retryAtMs = 0;
        s->holdUntilMs = 0;
        openMoreSources();
    }
    emit needsSchedule();
    m_dirtyBlob = true;
    markDirty(true);
    return true;
}

// [net-611] a seam for the tests: the cut move is taken up only right after the backend's report of the move's end (the
// order a row that is not started at once, a paused or queued one, can see)
static bool cutTakeAfterReport() { return qEnvironmentVariableIntValue("MX_ENGINE_TEST_CUT_TAKE_AFTER_REPORT") == 1; }

void Download::onTorrentStorageMoved(const QString &path, bool ok, const QString &error)
{
    m_offerKey.clear();   // [iss-47] its files are somewhere else now
    const bool heldTake = cutTakeAfterReport() && !std::exchange(m_testMoveReported, true);
    // [net-611] the backend moved it again after a cut move (Worker::settleCutMove) and that move has ended before this
    // row took the cut move up: nothing is left to take up (else it would wait as "Moving..." for a report that came)
    bool cutEnded = false;
    if (m_movingTo.isEmpty() && !m_cutMoveTo.isEmpty()) {
        qCInfo(lcEngine) << m_rec.id << "a move a stop cut ended before it was taken up:" << (ok ? "done" : "failed");
        endCutWait(std::exchange(m_cutMoveTo, QString()));   // one that waited for its drive: settled by this start
        cutEnded = true;
    }
    if (m_movingTo.isEmpty() && ok && QDir::cleanPath(path) == QDir::cleanPath(m_rec.saveDir)) {
        if (cutEnded) {
            persist(true);
            m_host->sharingChanged();
            moveEnded();
            updateStatus();
            markDirty(true);
        }
        if (heldTake) takeCutMove();
        return;
    }
    const QString wanted = m_movingTo;
    m_movingTo.clear();
    if (ok) {
        const QString was = QDir::cleanPath(m_rec.saveDir);
        m_rec.saveDir = QDir::cleanPath(path.isEmpty() ? wanted : path);
        // [del-611] the row's path moves along (it was taken from the folder it left)
        const QString sp = QDir::cleanPath(m_rec.savePath);
        if (!was.isEmpty() && !sp.isEmpty() && engine::pathKey(sp).startsWith(engine::pathKey(was) + QLatin1Char('/')))
            m_rec.savePath = m_rec.saveDir + sp.mid(was.size());
        m_moveError.clear();
        qCInfo(lcEngine) << m_rec.id << "torrent storage moved to" << userText(m_rec.saveDir);
    } else {
        m_moveError = error.isEmpty() ? MX_TR("move failed") : error;
        qCWarning(lcEngine) << m_rec.id << "moving the torrent to" << userText(wanted) << "failed:" << m_moveError;
    }
    persist(true);
    if (m_torrent) onTorrentChanged();
    m_host->sharingChanged();   // [net-611] the move's place is not busy any more (movePlace)
    moveEnded();   // [net-611] a removal that waited for it
    updateStatus();
    markDirty(true);
    if (heldTake) takeCutMove();   // the seam: what the row does when it takes it up only now
}

// [net-611] a cut move that waited for the drive it left is settled by this start: the row runs again; what was withheld
// for it in the folder it went to is the outcome's to decide (withheld anew where it is given up)
void Download::endCutWait(const QString &to)
{
    if (!m_cutWaiting) return;
    m_cutWaiting = false;
    m_cutWaitTo.clear();
    m_moveError.clear();
    m_host->releaseWithheld(this, QDir::cleanPath(to));
    const bool userPaused = std::exchange(m_cutWaitUserPaused, false);
    const ShownText programPause = std::exchange(m_cutWaitPausedFor, ShownText());   // [net-612]
    qCInfo(lcEngine) << m_rec.id << "the drive a cut move left is there again: the move is settled now"
                     << (userPaused ? "(it stays paused: the user paused it)" : !programPause.isEmpty() ? "(it stays paused for the reason it had before)" : "");
    if (userPaused || !programPause.isEmpty()) {   // the wait's reason goes, the user's Pause stays; the program's with its reason
        if (programPause.isEmpty()) m_rec.errorText.clear();
        else m_rec.errorText = programPause.toTyped();
        m_errorState = false;
        updateStatus();
        persist(true);
        markDirty(true);
    } else {
        setUserPaused(false);
    }
    m_host->finished(this);   // its place in the queue is decided again
}

// [net-611]
bool Download::torrentMoveRunning() const
{
    if (!m_movingTo.isEmpty()) return true;
    TorrentBackend *be = m_host->backend();
    return !m_cutMoveTo.isEmpty() && be && !m_torrentId.isEmpty() && be->torrents().contains(m_torrentId);
}

void Download::moveEnded()
{
    if (m_afterTorrentMove.empty()) return;
    const std::vector<std::function<void()>> ops = std::exchange(m_afterTorrentMove, {});
    QTimer::singleShot(0, this, [ops] {   // after what the end of the move does to the row (it may complete)
        for (const auto &op : ops) op();
    });
}

// [net-611] where its files go while a move of them runs (also one a stop cut, until the backend told how it ended): its
// top folder (or its file) in the folder it goes to. What the move makes there is never read or offered meanwhile (a
// copy across drives has its full size before a byte is in it)
QString Download::movePlace() const
{
    const QString to = !m_movingTo.isEmpty() ? m_movingTo : m_cutMoveTo;
    const QString top = QFileInfo(m_rec.savePath).fileName();
    if (to.isEmpty() || top.isEmpty() || (!m_torrent && m_torrentId.isEmpty())) return QString();
    return QDir::cleanPath(QDir(to).filePath(top));
}

// [del-611] a move of its files that a stop cut: the backend settled it at its start (Worker::settleCutMove) and its
// snapshot tells how ([net-611] TorrentSnapshot::cut*); one it found done is taken up here (its report came before this
// row was there). Taken up once, from the first snapshot of the torrent:
//   moved again now         a move runs (it completes where its files are when it ends: maybeComplete waits)
//   copies in both folders  the copies the move made in the new folder (proven its own by the backend) are deleted by
//                           the engine's rules (the disposer: each only as it is now, below that folder, no link on the
//                           way, not another download's); when all went the move is asked for again, else what stays is
//                           withheld and it stays where it is
//   not provable            nothing is deleted, the files the move may have made there are withheld, it stays where it is
// The row is told why it stays (a notice)
void Download::takeCutMove()
{
    TorrentBackend *be = m_host->backend();
    if (m_cutMoveTo.isEmpty() || !be || m_torrentId.isEmpty()) return;
    if (cutTakeAfterReport() && !m_testMoveReported) return;   // the seam (see onTorrentStorageMoved)
    const TorrentSnapshot sn = be->snapshot(m_torrentId);   // also before this row has its store
    if (sn.id.isEmpty()) return;   // the backend has not told of it yet
    const QString to = QDir::cleanPath(std::exchange(m_cutMoveTo, QString()));
    if (!sn.cutWaiting) endCutWait(to);
    // the snapshot may be older than the report of the move's end (its cut* still set): a torrent that is in the folder
    // the cut move went to has nothing left to move
    if (sn.cutMoveTo.isEmpty() || QDir::cleanPath(sn.cutMoveTo) != to || (!sn.cutWaiting && QDir::cleanPath(sn.savePath) == to)) {
        if (QDir::cleanPath(sn.savePath) == to && to != QDir::cleanPath(m_rec.saveDir)) {
            onTorrentStorageMoved(to, true, QString());
        } else {
            // [net-612] the session never began it: it had put it off (a drop of files, its names, an add that waited) and
            // forgot it with the stop. The user's Change Destination is asked for again (not for a row being removed)
            const bool again = sn.cutMoveTo.isEmpty() && m_torrent && m_removeMode < 0 && m_afterTorrentMove.empty()
                               && to != QDir::cleanPath(m_rec.saveDir) && QDir::cleanPath(sn.savePath) != to;
            persist(true);
            m_host->sharingChanged();   // movePlace
            moveEnded();
            markDirty(true);
            if (again) {
                qCInfo(lcEngine) << m_rec.id << "a move to" << userText(to) << "was not begun before the stop: asked for again";
                if (!setTarget(to, QString())) {
                    m_moveError = MX_TR("not moved to %1: the move had not begun when OctoMX was closed, and it cannot be done now")
                                      .arg(outsideText(QDir::toNativeSeparators(to)));
                    qCWarning(lcEngine) << m_rec.id << "the move to" << userText(to) << "that was not begun before the stop cannot be asked for now";
                    m_host->notice(this, m_moveError);
                    markDirty(true);
                }
            }
        }
        return;
    }
    const auto staysWith = [this, be, to](const QStringList &withheld, const QString &why) {
        if (!withheld.isEmpty()) m_host->withholdFiles(this, withheld);
        m_moveError = why;
        qCWarning(lcEngine) << m_rec.id << "a move a stop cut is given up, it stays where it is;" << withheld.size()
                            << "files in" << userText(to) << "are withheld";
        if (be) be->cutMoveSettled(m_torrentId);
        if (!why.isEmpty()) m_host->notice(this, why);
        persist(true);
        updateStatus();
        markDirty(true);
    };
    if (sn.cutWaiting) {
        // [net-611] the drive of the folder it left is not there: nothing is decided, it waits paused where it was until a
        // later start; what the move may have made in the new folder is never offered
        if (!sn.cutWithheld.isEmpty()) m_host->withholdFiles(this, sn.cutWithheld);
        if (!m_cutWaiting) {   // the user's Pause from before (a later start: as saved)
            // [net-612] a pause the program made with its reason (setError(..., true): paused, not in error) is not the
            // user's: after the wait it is paused for that reason again
            const bool programPause = m_userPaused && !m_errorState && !m_rec.errorText.isEmpty();
            m_cutWaitUserPaused = m_userPaused && !programPause;
            m_cutWaitPausedFor = programPause ? m_rec.errorText : ShownText();
        }
        m_cutWaiting = true;
        m_cutWaitTo = to;
        m_moveError = sn.cutWhy;
        qCWarning(lcEngine) << m_rec.id << "a move a stop cut waits for the drive it left;" << sn.cutWithheld.size() << "files in"
                            << userText(to) << "are withheld";
        setError(TypedText::either(sn.cutWhy), true);
        if (!sn.cutWhy.isEmpty()) m_host->notice(this, sn.cutWhy);
        moveEnded();
        markDirty(true);
        return;
    }
    if (!sn.cutWithheld.isEmpty() || !sn.cutWhy.isEmpty()) {
        staysWith(sn.cutWithheld, sn.cutWhy);
        moveEnded();
        return;
    }
    m_movingTo = to;   // completed only where its files are when the move has ended
    setState(TransferState(m_rec.state), MX_TT("Moving..."));
    persist(true);
    m_host->sharingChanged();   // movePlace
    markDirty(true);
    if (sn.cutCopies.isEmpty()) {
        qCInfo(lcEngine) << m_rec.id << "a move a stop cut is done again now:" << userText(to);
        return;
    }
    // [net-611] the copies: each goes only as it is now, as the backend proved it the move's own, when its content proves
    // it too (read beside the file it was copied from, off the main thread) and when the library does not list it
    QList<CutProofAsk> asks;
    QStringList stays;
    for (int i = 0; i < sn.cutCopies.size(); ++i) {
        const QString p = QDir::cleanPath(sn.cutCopies.at(i));
        const engine::FileStamp st = engine::stampOf(p);
        const mx::FileIdentity proven = mx::FileIdentity::fromVariant(sn.cutCopyIds.value(i));
        Library *lib = m_host->library();
        if (st.link || !st.id.known || !proven.known || !st.id.sameFile(proven) || st.size != proven.size
            || sn.cutCopyFrom.value(i).isEmpty() || (lib && lib->sharedFileAt(p, nullptr))) {
            stays << p;
            continue;
        }
        asks << CutProofAsk{p, QDir::cleanPath(sn.cutCopyFrom.value(i)), st};
    }
    qCInfo(lcEngine) << m_rec.id << "a move a stop cut left copies in" << userText(to) << ":" << asks.size()
                     << "are read beside the files they were copied from;" << stays.size() << "changed since they were looked at";
    QPointer<Download> self(this);
    runCutProof(asks, [self, to, stays](const QList<CutProofAsk> &proven, const QStringList &unproven) {
        if (!self) return;
        engine::DisposeJob job;
        job.id = self->m_rec.id;
        job.name = self->m_rec.name;
        job.save = to;
        for (const CutProofAsk &a : proven) {
            job.paths << a.copy;
            job.stamps.insert(a.copy, a.stamp);   // the disposer looks at it once more right before the delete
        }
        if (!unproven.isEmpty())
            qCWarning(lcEngine) << self->m_rec.id << unproven.size() << "files in" << userText(to)
                                << "are not copies of the files they would be: they stay";
        const auto done = [self, to, all = stays + unproven + job.paths](const engine::DisposeDone &) {
            if (!self) return;
            QStringList left = all;   // what is still there (failed, changed, unproven, or not asked for)
            for (int i = int(left.size()) - 1; i >= 0; --i)
                if (!QFileInfo::exists(left.at(i)) && !QFileInfo(left.at(i)).isSymLink()) left.removeAt(i);
            TorrentBackend *b = self->m_host->backend();
            if (left.isEmpty() && b && b->moveStorage(self->m_torrentId, to)) {
                qCInfo(lcEngine) << self->m_rec.id << "the copies of a cut move went: moving it again to" << userText(to);
                return;
            }
            self->m_movingTo.clear();
            //: Transfers: why a Change Destination did not end (a stop cut the move; at the next start the copies it made
            //: could not all be deleted). %1 the folder it went to
            self->m_moveError = MX_TR("OctoMX was closed while its files were being moved to %1, and the copies it made there could not "
                                      "all be deleted: it stays where it is, and those copies are not shared")
                                    .arg(QDir::toNativeSeparators(to));
            if (!left.isEmpty()) self->m_host->withholdFiles(self, left);
            qCWarning(lcEngine) << self->m_rec.id << "a move a stop cut is given up:" << left.size() << "files stay in" << userText(to)
                                << "(withheld)";
            if (b) b->cutMoveSettled(self->m_torrentId);
            self->m_host->notice(self, self->m_moveError);
            self->persist(true);
            self->moveEnded();
            self->updateStatus();
            self->markDirty(true);
        };
        // only when every copy is proven: one that is not means the files there are not (all) the move's
        if (!unproven.isEmpty() || !stays.isEmpty() || job.paths.isEmpty()) done(engine::DisposeDone{});
        else self->m_host->disposeFiles(job, done);
    });
}

namespace {
// [net-611] one thread of its own for the reads of cut copies (a lowered thread of a shared pool stays lowered)
QThreadPool &cutProofPool()
{
    static QThreadPool pool;
    pool.setMaxThreadCount(1);
    return pool;
}
} // namespace

void Download::runCutProof(const QList<CutProofAsk> &asks, std::function<void(const QList<CutProofAsk> &, const QStringList &)> then)
{
    if (asks.isEmpty()) {
        then({}, {});
        return;
    }
    auto *watch = new QFutureWatcher<QPair<QList<CutProofAsk>, QStringList>>(this);
    connect(watch, &QFutureWatcherBase::finished, this, [watch, then] {
        const auto r = watch->result();
        watch->deleteLater();
        then(r.first, r.second);
    });
    watch->setFuture(QtConcurrent::run(&cutProofPool(), [asks, stop = m_cutProofStop] {
        background::lowerThread(background::Level::Low);
        QList<CutProofAsk> proven;
        QStringList unproven;
        for (const CutProofAsk &a : asks) {
            engine::SampleStamp expected;
            expected.size = a.stamp.size;
            expected.mtimeMs = a.stamp.mtimeMs;
            expected.id = a.stamp.id;
            if (!*stop && engine::contentIsCutCopy(a.copy, a.from, expected, stop.get())) proven << a;
            else unproven << a.copy;
        }
        return qMakePair(proven, unproven);
    }));
}

bool Download::setTarget(const QString &dir, const QString &name)
{
    if (!m_repairPath.isEmpty() || m_verify.running) return false;   // [ver-1] repaired where it is
    if (isRenaming()) return false;   // [iss-12] its files are moving
    if (isFinished() || m_completing) return false;
    if (m_cutWaiting) {   // [net-611] its files are on a drive that is away: nothing is moved until a start settles that
        qCInfo(lcEngine) << m_rec.id << "Change Destination refused: a move a stop cut waits for the drive it left";
        m_host->notice(this, m_moveError);
        return false;
    }
    if (m_torrent) {
        // [engine-3] libtorrent owns the files: move them with move_storage (async; the
        // directory changes when the backend confirms). A torrent keeps its own file names.
        const QString cur = m_torrent->snap().name;
        if (!name.trimmed().isEmpty() && name.trimmed() != cur && safeFileName(name.trimmed()) != cur) return false;
        if (dir.trimmed().isEmpty() || !m_movingTo.isEmpty()) return false;
        if (!torrentClash().isEmpty()) return false;   // [iss-12] the move would take another torrent's file along
        const QString d = QDir::cleanPath(QDir(dir.trimmed()).absolutePath());
        const QString now = m_torrent->snap().savePath.isEmpty() ? m_rec.saveDir : m_torrent->snap().savePath;
        if (!now.isEmpty() && QDir::cleanPath(QDir(now).absolutePath()) == d) return true;
        // [iss-12] none of its files where another download or torrent has or will write one
        for (const TorrentFile &f : m_torrent->snap().files) {
            const QString p = QDir::fromNativeSeparators(f.path);
            if (!p.startsWith(QLatin1String(".pad/")) && !p.contains(QLatin1String("/.pad/")) && takenByOther(QDir(d).filePath(p))) {
                qCInfo(lcEngine) << m_rec.id << "not moved: another download or torrent uses a file of it in" << userText(d);
                return false;
            }
        }
        TorrentBackend *be = m_host->backend();
        if (!be || !be->moveStorage(m_torrentId, d)) return false;
        m_movingTo = d;
        if (hidden()) unshareHidden();   // [i2p-1] also in the new place, before the library sees it there
        m_moveError.clear();
        qCInfo(lcEngine) << m_rec.id << "moving torrent storage to" << userText(d);
        setState(TransferState(m_rec.state), MX_TT("Moving..."));
        persist(true);   // [del-611] a stop in the middle: the next start knows where it went (m_cutMoveTo)
        m_host->sharingChanged();   // [net-611] where it goes is busy now, also at the next start (movePlace)
        markDirty(true);
        return true;
    }
    const QString n = name.trimmed().isEmpty() ? QString() : safeFileName(name.trimmed());   // [ui-l] no name = keep it (it became "download")
    if (dir.trimmed().isEmpty() && n.isEmpty()) return false;
    if (!dir.trimmed().isEmpty()) m_rec.saveDir = QDir::cleanPath(dir.trimmed());
    if (!n.isEmpty()) m_rec.name = n;
    qCInfo(lcEngine) << m_rec.id << "new target:" << userText(m_rec.saveDir) << userText(m_rec.name);
    persist(true);
    markDirty(true);
    return true;
}

// [slsk-1] what a stored state claims, and of which file
qint64 Download::heldInState(const QByteArray &blob, QString *partPath)
{
    const QVariantMap m = QCborValue::fromCbor(blob).toVariant().toMap();
    if (partPath) *partPath = m.value(QStringLiteral("partPath")).toString();
    return RangeSet::fromVariant(m.value(QStringLiteral("held")).toList(), -1).total();
}

QByteArray Download::stateForExistingFile(const QString &path, qint64 held)
{
    QVariantMap m;
    m.insert(QStringLiteral("v"), 1);
    m.insert(QStringLiteral("store"), QStringLiteral("part"));
    RangeSet h;
    if (held > 0) h.add(0, held);
    m.insert(QStringLiteral("held"), h.toVariant());
    m.insert(QStringLiteral("verified"), QVariantList());
    m.insert(QStringLiteral("partPath"), path);
    return QCborValue::fromVariant(m).toCbor();
}

// ============================================================================ [engine-4]

// [engine-4] completion evidence: verified bytes per network ("eD2k 41% · Gnutella 59%")
void Download::logShares() const
{
    QHash<int, qint64> by = m_verifiedByNet;
    if (m_torrent) {
        const qint64 bt = qMax<qint64>(0, m_torrent->snap().totalDone - m_torrent->injectedBytes() - qMax<qint64>(0, m_btBytesAtStart));
        if (bt > 0) by[int(Net::BitTorrent)] += bt;
    }
    qint64 total = 0;
    for (auto it = by.constBegin(); it != by.constEnd(); ++it) total += it.value();
    QStringList parts;
    for (auto it = by.constBegin(); it != by.constEnd(); ++it)
        if (it.value() > 0)
            parts << QStringLiteral("%1 %2 bytes (%3%)").arg(netName(Net(it.key()))).arg(it.value()).arg(total > 0 ? it.value() * 100 / total : 0);
    qCInfo(lcEngine).noquote() << m_rec.id << "bytes by network:" << (parts.isEmpty() ? QStringLiteral("(none this session)") : parts.join(QStringLiteral(", ")));
}

// [lang-1] review 3: the classic notes after a status sentence, typed: " (<index> reported 3 seeds, 5 peers)" and
// ", 4 trackers report no seeds" / ", trackers report 12 seeds"
TypedText Download::withSourceNotes(const TypedText &head, bool withTrackers) const
{
    TypedText out = head;
    if (m_indexSeeds > 0 || m_indexPeers > 0)
        out = MX_TT("%1 (%2 reported %3, %4)").arg(out)
                  .arg(m_indexName.isEmpty() ? MX_TT("the index") : TypedText::outside(m_indexName))
                  .arg(mx::typedNoun(qMax(0, m_indexSeeds), MX_TR("seed")))
                  .arg(mx::typedNoun(qMax(0, m_indexPeers), MX_TR("peer")));
    if (!withTrackers || !m_torrent)
        return out;
    // what the trackers themselves report (an index's seed count may be years old)
    static const QRegularExpression re(QStringLiteral("^Working \\((\\d+) seeds"));
    int best = -1, working = 0;
    for (const TransferSource &c : m_torrent->snap().channels) {
        const auto m = re.match(c.statusText);
        if (!m.hasMatch()) continue;
        ++working;
        best = qMax(best, m.captured(1).toInt());
    }
    if (working == 0)
        return out;
    return best <= 0 ? MX_TN("%1, %n tracker reports no seeds", "%1, %n trackers report no seeds", working).arg(out)
                     : MX_TT("%1, trackers report %2").arg(out).arg(mx::typedNoun(best, MX_TR("seed")));
}

// [core-5] "Fetching torrent from LimeTorrents..." while the torrent's metadata (or its .torrent
// file) is not there yet: the index that listed it, else the host the .torrent comes from
TypedText Download::fetchingFromIndexText() const
{
    QString who = m_indexName;
    if (who.isEmpty() && !m_pendingTorrentUrl.isEmpty()) {
        who = QUrl(m_pendingTorrentUrl).host();
        if (who.isEmpty()) who = m_pendingTorrentUrl.left(40);
    }
    // [lang-1] review 3: the index's name or host is someone else's; without one a whole text of ours
    if (who.isEmpty()) return MX_TT("Fetching torrent from the index...");
    return MX_TT("Fetching torrent from %1...").user(who);
}

SourceSlot *Download::slotByAddress(const SearchSource &src) const
{
    const QString ak = addressKey(src);
    return ak.isEmpty() ? nullptr : m_byAddr.value(ak);
}

int Download::effectiveAfs() const
{
    if (m_afs >= 0) return m_afs;
    return m_host->settings() ? qMax(0, m_host->settings()->i(keys::search::AutoFindSourcesMin)) : 10;
}

int Download::effectiveAeq() const
{
    if (m_aeq >= 0) return m_aeq;
    return m_host->settings() ? qMax(0, m_host->settings()->i(keys::search::AutoEnterQueue)) : 100;
}

void Download::setAutoFindSources(int minutes)
{
    m_afs = minutes < 0 ? -1 : qMin(minutes, 1440);
    qCInfo(lcEngine) << m_rec.id << "Auto Find Sources:" << (m_afs < 0 ? QStringLiteral("global") : QString::number(m_afs) + QStringLiteral(" min"));
    persist(false);
    markDirty(true);
}

void Download::setAutoEnterQueue(int n)
{
    m_aeq = n < 0 ? -1 : qMin(n, 100000);
    qCInfo(lcEngine) << m_rec.id << "Auto Enter Queue:" << (m_aeq < 0 ? QStringLiteral("global") : QString::number(m_aeq));
    const int aeq = effectiveAeq();
    // parked sources a looser limit admits again; queued sources a stricter one sends away
    for (auto &sp : m_slots) {
        SourceSlot *s = sp.get();
        if (s->aeqParked && aeq > 0 && (s->queueRank <= 0 || s->queueRank <= aeq)) {
            s->aeqParked = false;
            s->retryAtMs = 0;
            s->lastError.clear();
        }
    }
    QList<SourceSlot *> queued;
    for (auto &sp : m_slots) if (sp->rs && sp->rs->state() == RangeSource::Queued) queued << sp.get();
    for (SourceSlot *s : std::as_const(queued)) if (s->rs) enforceQueueLimit(s);
    if (m_active) openMoreSources();
    persist(false);
    markDirty(true);
}

void Download::enforceQueueLimit(SourceSlot *s)
{
    if (!s->rs) return;
    int rank = s->rs->descriptor().extra.value(QStringLiteral("queueRank")).toInt();
    if (rank <= 0) {
        static const QRegularExpression num(QStringLiteral("(\\d+)"));
        const auto mm = num.match(s->rs->stateText());
        if (mm.hasMatch()) rank = mm.captured(1).toInt();
    }
    s->queueRank = rank;
    if (m_queueOverride || s->priority > 0) return;   // "Enter Queue" / high priority: always wait
    const int aeq = effectiveAeq();
    const qint64 now = nowMs();
    if (aeq > 0) {
        if (rank <= 0 || rank <= aeq) return;
        // a long queue is only left when the download has something better to do
        bool better = m_torrent && m_torrent->snap().rateDownBps > 0;
        for (const auto &o : m_slots) {
            if (better) break;
            if (o.get() == s || o->banned || o->removedByUser) continue;
            if (o->rs && o->rate.lastActivityMs() && now - o->rate.lastActivityMs() < 10000) better = true;
            else if (!o->rs && !o->aeqParked && o->failures == 0 && o->retryAtMs <= now && slotUsable(o.get())) better = true;
        }
        if (!better) return;
    }
    const int afs = effectiveAfs();
    const TypedText why = aeq > 0 ? MX_TT("Remote queue too long (%1 > %2)").num(rank).num(aeq)
                                  : MX_TT("Not entering remote queues (Auto Enter Queue: Never)");
    qCInfo(lcEngine) << m_rec.id << "leaving the remote queue of" << userText(s->key) << ":" << why.logged();
    closeSlot(s, false, why, RangeSource::closeLeftQueue());   // [ed3k-1] the plugin knows it is not opened soon
    s->aeqParked = true;
    s->lastError = why;
    s->retryAtMs = now + qint64(afs > 0 ? afs : 30) * m_host->tuning().afsMinuteMs;
}

// ============================================================================ [merge-1] name-and-size candidates

void Download::candidateConfirmed(SourceSlot *src)
{
    const int fam = netFamily(src->desc.net);
    qCInfo(lcEngine) << m_rec.id << "candidate/hinted source" << userText(src->key) << "confirmed by a verified unit";
    src->trusted = true;
    CandNet &cn = m_candNets[fam];
    if (src->wasCandidate && !cn.confirmed) {
        cn.confirmed = true;
        cn.dropped = false;
        qCInfo(lcEngine).noquote() << m_rec.id << QStringLiteral("the %1 copy is the same file: confirmed by a verified unit (%2)")
                                                      .arg(netName(Net(fam)), judgeText());
    }
    const FileHashes claim = src->claimed;
    src->claimed = FileHashes();
    // a bundle's inner file has its own identity: never the download's
    if (m_rec.isBundle || claim.isEmpty() || m_rec.hashes.conflicts(claim)) return;
    const FileHashes fresh = newKinds(m_rec.hashes, claim);
    if (!fresh.isEmpty()) {
        m_confirmedClaims.mergeFrom(fresh);
        for (const QString &k : fresh.toVariant().keys()) if (k != QLatin1String("btFileIndex")) m_confirmedFrom.insert(k, fam);
    }
    learnHashes(claim, true, QStringLiteral("confirmed link"));
    publishLinks(m_rec.hashes);
}

void Download::candidateFailed(SourceSlot *c, const TypedText &why)
{
    const int fam = netFamily(c->desc.net);
    CandNet &cn = m_candNets[fam];
    const bool counts = c->wasCandidate && !cn.confirmed && !c->banned;
    // a hint proven wrong by this source: the hinted kinds it stood for go (findSources stops using them)
    if (!c->claimed.isEmpty() && c->claimed.matches(m_hinted) && !cn.confirmed) {
        m_rejected << m_hinted;
        m_hinted = FileHashes();
    }
    if (!c->wasCandidate && !c->claimed.isEmpty()) m_rejected << c->claimed;   // a hash-link hint: as before
    ban(c, why);
    if (!counts) return;
    ++cn.failed;
    int left = 0;
    for (const auto &sp : m_slots)
        if (!sp->banned && !sp->trusted && sp->wasCandidate && netFamily(sp->desc.net) == fam) ++left;
    qCInfo(lcEngine) << m_rec.id << netName(Net(fam)) << "candidate" << userText(c->key) << "failed the check (" << cn.failed
                     << "of that network," << left << "left)";
    if (cn.failed >= qMax(1, m_host->tuning().candidateNetFailures) || left == 0)
        dropNetwork(fam, MX_TR("check failed: %1").arg(countNoun(cn.failed, MX_TR("source")))   /* [plural-1] no verb to agree */);
}

void Download::dropNetwork(int fam, const QString &why)
{
    CandNet &cn = m_candNets[fam];
    if (cn.dropped || cn.confirmed) return;
    cn.dropped = true;
    cn.why = why;
    qCWarning(lcEngine).noquote() << m_rec.id << QStringLiteral("the %1 copy is a different file: dropped (%2, %3 fetched from it)")
                                                     .arg(netName(Net(fam)), why).arg(cn.fetched);
    for (auto &sp : m_slots) {
        SourceSlot *s = sp.get();
        if (s->banned || s->trusted || !s->wasCandidate || netFamily(s->desc.net) != fam) continue;
        if (!s->claimed.isEmpty()) m_rejected << s->claimed;
        ban(s, MX_TT("The %1 copy is a different file").user(netName(Net(fam))));
    }
    m_dirtyBlob = true;
    markDirty(true);
}

// The waste cap: a network no verified unit confirmed yet may have at most
// Tuning::candidateUnitsInFlight units of the judge in flight or unverified at once. Returns true
// when `s` is capped; *allowed = the units it may still work on (the ones already started).
bool Download::candidateCapped(const SourceSlot *s, RangeSet *allowed) const
{
    if (s->trusted || !s->wasCandidate) return false;
    const int fam = netFamily(s->desc.net);
    if (m_candNets.value(fam).confirmed) return false;
    const Store *st = store();
    if (!st) return false;
    QSet<qint64> units;
    RangeSet touched;
    auto addUnits = [&](qint64 a, qint64 b) {
        for (qint64 p = a; p < b;) {
            const Range u = st->unitAt(p);
            if (u.second <= p) break;
            if (!units.contains(u.first)) { units.insert(u.first); touched.add(u.first, u.second); }
            p = u.second;
        }
    };
    for (const auto &sp : m_slots) {
        const SourceSlot *o = sp.get();
        if (o->trusted || !o->wasCandidate || netFamily(o->desc.net) != fam) continue;
        for (const Request &r : o->reqs) addUnits(r.off + r.got, r.end());
        for (const Range &r : o->contributed.ranges()) addUnits(r.first, r.second);
    }
    if (units.size() < qMax(1, m_host->tuning().candidateUnitsInFlight)) return false;
    if (allowed) *allowed = touched;
    return true;
}

QString Download::judgeText() const
{
    if (m_torrent && m_torrent->hasMetadata()) return MX_TR("BitTorrent piece hashes");
    if (m_torrent) return MX_TR("BitTorrent piece hashes, once the torrent's file list is there");
    if (m_part) {
        switch (m_part->scheme()) {
        case PartStore::Ed2kParts: return m_ed2kProvisional ? MX_TR("eD2k part hashes (not confirmed yet)") : MX_TR("eD2k part hashes");
        case PartStore::TthLeaves: return MX_TR("the TTH tree");
        default: break;
        }
    }
    const FileHashes &t = m_rec.hashes;
    if (!t.ed2k.isEmpty() && !m_confirmedClaims.ed2k.size()) return MX_TR("the eD2k file hash (part hashes not there yet)");
    if (!t.sha1.isEmpty() && !m_confirmedClaims.sha1.size()) return MX_TR("the whole-file SHA-1");
    if (!t.btih.isEmpty()) return MX_TR("BitTorrent piece hashes, once the torrent's file list is there");
    if (!t.sha256.isEmpty() || !t.md5.isEmpty() || !t.tth.isEmpty() || !t.blake3.isEmpty()) return MX_TR("the whole-file hash");
    return MX_TR("nothing yet (no hash known)");
}

QString Download::disagreementNote(const QStringList &kinds) const
{
    QStringList nets, names;
    for (const QString &k : kinds) {
        const int fam = m_confirmedFrom.value(k, -1);
        const QString n = fam >= 0 ? netName(Net(fam))
                          : (k == QLatin1String("ed2k") || k == QLatin1String("aich")) ? netName(Net::ED2K)
                          : (k == QLatin1String("sha1") || k == QLatin1String("tth")) ? netName(Net::Gnutella)
                          : MX_TR("other network's");
        if (!nets.contains(n)) nets << n;
        names << (k == QLatin1String("ed2k") ? QStringLiteral("eD2k") : k.toUpper());
    }
    return MX_TR("the %1 copy was not the same file (its %2 hash differs; this file is complete by %3)")
        .arg(maybeProgramText(nets.join(QStringLiteral(" / "))), outsideText(names.join(QStringLiteral(", "))), programText(judgeText()));
}

void Download::forgetKinds(const QStringList &kinds)
{
    FileHashes r;
    for (const QString &k : kinds) {
        if (k == QLatin1String("ed2k")) { r.ed2k = m_rec.hashes.ed2k; m_rec.hashes.ed2k.clear(); }
        else if (k == QLatin1String("sha1")) { r.sha1 = m_rec.hashes.sha1; m_rec.hashes.sha1.clear(); }
        else if (k == QLatin1String("tth")) { r.tth = m_rec.hashes.tth; m_rec.hashes.tth.clear(); }
        else if (k == QLatin1String("aich")) { r.aich = m_rec.hashes.aich; m_rec.hashes.aich.clear(); }
        else if (k == QLatin1String("sha256")) { r.sha256 = m_rec.hashes.sha256; m_rec.hashes.sha256.clear(); }
        else if (k == QLatin1String("md5")) { r.md5 = m_rec.hashes.md5; m_rec.hashes.md5.clear(); }
        else if (k == QLatin1String("blake3")) { r.blake3 = m_rec.hashes.blake3; m_rec.hashes.blake3.clear(); }
    }
    if (!r.isEmpty()) m_rejected << r;
    for (const QString &k : kinds) {
        const int fam = m_confirmedFrom.value(k, -1);
        if (fam >= 0) {
            CandNet &cn = m_candNets[fam];
            cn.why = MX_TR("not the same file (whole-file hash)");
        }
    }
}

void Download::nextTorrentCandidate()
{
    const qint64 now = nowMs();
    // [eng-1] the best ranked candidate that is not set aside right now
    QByteArray next;
    for (auto it = m_btCandidates.begin(); it != m_btCandidates.end();) {
        bool rejected = false;
        for (const FileHashes &r : std::as_const(m_rejected)) if (r.btih == *it) rejected = true;
        if (rejected || *it == m_rec.hashes.btih) it = m_btCandidates.erase(it);
        else ++it;
    }
    if (btCandidateReady(now, &next)) {
        m_btCandidates.removeAll(next);
        qCInfo(lcEngine) << m_rec.id << "trying the next torrent that may hold this file:" << hexId(next).left(8)
                         << "(" << userText(btLabel(next)) << ")";
        m_hinted.btih = next;
        markDirty(true);
        considerPromotion();
        return;
    }
    if (!m_btCandidates.isEmpty()) return;   // set aside for a while: watchPromotion() comes back to them
    // every torrent matched by name and size proved to be another file
    if (m_rec.hashes.btih.isEmpty()) dropNetwork(int(Net::BitTorrent), MX_TR("its pieces do not match the data"));
}

// [eng-1] ---------------------------------------------------------------- candidate torrents

void Download::addBtCandidate(const QByteArray &btih)
{
    if (btih.size() != 20 || btih == m_rec.hashes.btih) return;
    const qint64 now = nowMs();
    // a hint whose metadata is not being fetched yet gives way to a torrent with a larger swarm
    const QByteArray hint = m_hinted.btih;
    const bool hintIdle = !hint.isEmpty() && m_promoteTorrent != hexId(hint) && m_promoteUrl.isEmpty() && !m_promoting;
    if (hintIdle && btih != hint && btRank(btih, now) > btRank(hint, now)) {
        m_hinted.btih = btih;
        m_btCandidates.removeAll(btih);
        if (!m_btCandidates.contains(hint)) m_btCandidates.prepend(hint);
        qCInfo(lcEngine) << m_rec.id << "torrent" << hexId(btih).left(8) << "(" << userText(btLabel(btih)) << ") is tried before"
                         << hexId(hint).left(8) << "(" << userText(btLabel(hint)) << "): larger swarm";
        markDirty();
        return;
    }
    if (btih == hint || m_btCandidates.contains(btih) || m_btCandidates.size() >= 20) return;
    m_btCandidates << btih;
    markDirty();
}

int Download::btRank(const QByteArray &btih, qint64 now) const
{
    Q_UNUSED(now)
    // seeds + peers an index reported first, unknown (web-seeded archives, indexes without figures)
    // next, a swarm reported empty last; every fetch that gave no file list costs it a rank
    const int sw = m_btSwarm.value(btih, -1);
    const int base = sw > 0 ? 2000000 + qMin(sw, 999999) : sw < 0 ? 1000000 : 0;
    return base - 3000000 * m_btTries.value(btih);
}

bool Download::btCandidateReady(qint64 now, QByteArray *best) const
{
    QByteArray b;
    int br = std::numeric_limits<int>::min();
    for (const QByteArray &c : m_btCandidates) {
        if (c == m_rec.hashes.btih || hexId(c) == m_promoteTorrent) continue;
        bool rejected = false;
        for (const FileHashes &r : std::as_const(m_rejected)) if (r.btih == c) rejected = true;
        if (rejected || m_btRetryAt.value(c) > now) continue;
        const int r = btRank(c, now);
        if (r > br) { br = r; b = c; }
    }
    if (best) *best = b;
    return !b.isEmpty();
}

QString Download::btLabel(const QByteArray &btih) const
{
    const QString n = m_btNames.value(btih);
    return n.isEmpty() ? QStringLiteral("torrent %1").arg(hexId(btih).left(8)) : QStringLiteral("\"%1\"").arg(n);   // the log only
}

bool Download::btCandidateKnown() const
{
    if (m_candNets.value(int(Net::BitTorrent)).dropped && m_rec.hashes.btih.isEmpty()) return false;
    return !m_promoteTorrent.isEmpty() || !m_promoteUrl.isEmpty() || m_promoting || !m_hinted.btih.isEmpty()
           || !m_rec.hashes.btih.isEmpty() || !m_btCandidates.isEmpty();
}

void Download::setAsideTorrent(qint64 now, const QString &why)
{
    TorrentBackend *be = m_host->backend();
    const QString id = m_promoteTorrent;
    const QByteArray bh = hash::fromHex(id);
    const int tries = ++m_btTries[bh];
    static const int backoffMin[] = {2, 5, 10, 20, 30};
    const int mins = backoffMin[qBound(0, tries - 1, 4)];
    m_btRetryAt.insert(bh, now + qint64(mins) * m_host->tuning().afsMinuteMs);
    if (!m_btCandidates.contains(bh)) m_btCandidates << bh;
    if (m_hinted.btih == bh) m_hinted.btih.clear();
    if (!m_promoteTrusted && m_rec.hashes.btih == bh) {   // the copy the row started from: a candidate now
        m_rec.hashes.btih.clear();
        m_rec.hashes.btFileIndex = -1;
    }
    if (be) be->removeTorrent(id, false);
    m_promoteTorrent.clear();
    m_fallbackTorrent.clear();
    m_promoteFile = -1;
    // [lang-1] review 3: the classic wording (btLabel), typed: the torrent's name is a value, whatever it holds
    const QString btName = m_btNames.value(bh);
    m_btNoteShort = btName.isEmpty() ? MX_TT("torrent %1 %2").user(hexId(bh).left(8)).ours(why)
                                     : MX_TT("\"%1\" %2").arg(TypedText::outside(btName)).ours(why);   // a typed value (collect.py: no o in a punctuation-only template)
    m_btNote = btName.isEmpty() ? MX_TT("torrent %1 %2, tried again in %3 min").user(hexId(bh).left(8)).ours(why).num(mins)
                                : MX_TT("\"%1\" %2, tried again in %3 min").user(btName).ours(why).num(mins);
    qCInfo(lcEngine) << m_rec.id << "promotion: torrent" << id.left(8) << why << "- set aside for" << mins << "min";
    m_dirtyBlob = true;
    markDirty(true);
    nextTorrentCandidate();
}

// The metadata fetch of a candidate torrent while the part file runs: announce it again while
// nobody answers, and give another candidate its turn when this one gives no file list in time.
void Download::watchPromotion(qint64 now)
{
    TorrentBackend *be = m_host->backend();
    if (!be || !m_part || m_promoting || m_completing) return;
    if (m_promoteTorrent.isEmpty()) {
        // nothing fetched right now: a set-aside candidate whose time has come, or a hint not asked for yet
        if (!m_promoteUrl.isEmpty()) return;
        if (!m_hinted.btih.isEmpty()) {   // a hint promotion cannot take (in the backend already, rejected) gives way
            bool rejected = m_promoteBlocked == m_hinted.btih;
            for (const FileHashes &r : std::as_const(m_rejected)) if (r.btih == m_hinted.btih) rejected = true;
            if (rejected && btCandidateReady(now)) m_hinted.btih.clear();
        }
        if (m_hinted.btih.isEmpty() &&(m_rec.hashes.btih.isEmpty() || m_promoteBlocked == m_rec.hashes.btih) && btCandidateReady(now))
            nextTorrentCandidate();
        return;
    }
    if (!m_promoteSinceMs) m_promoteSinceMs = now;
    const TorrentSnapshot sn = be->snapshot(m_promoteTorrent);
    if (sn.hasMetadata) return;   // tryPromote() takes it from here
    const int connected = sn.peers + sn.seeds;
    m_promotePeersMax = qMax(m_promotePeersMax, connected);
    const qint64 ran = now - m_promoteSinceMs;
    if (connected == 0) {
        const int afs = effectiveAfs();
        const qint64 am = m_host->tuning().afsMinuteMs;
        const qint64 every = ran < 10 * am ? 2 * am : qint64(afs > 0 ? afs : 30) * m_host->tuning().afsMinuteMs;
        if (now - qMax(m_promoteAnnounceMs, m_promoteSinceMs) >= every) {
            m_promoteAnnounceMs = now;
            be->reannounce(m_promoteTorrent);
            qCInfo(lcEngine) << m_rec.id << "promotion: no peers for torrent" << m_promoteTorrent.left(8) << "after" << ran / 1000
                             << "s, announcing it again (DHT and trackers)";
        }
    }
    if (ran >= promoteLimitMs(now) && !m_promoteTrusted && btCandidateReady(now)) {
        setAsideTorrent(now, m_promotePeersMax > 0
                                 ? MX_TR("gave no file list in %1 s (%2)").arg(QString::number(ran / 1000)).arg(countNoun(m_promotePeersMax, MX_TR("connected peer")))
                                 : MX_TR("had no peers in %1 s").arg(QString::number(ran / 1000)));
    }
}

// transfers/metadataTimeoutSec; a third of it while the torrent never had a peer and a candidate the
// search ranks higher is waiting (the dead single-file torrent before the folder with 500 peers)
qint64 Download::promoteLimitMs(qint64 now) const
{
    const int sec = m_host->settings() && m_host->settings()->value(QString(keys::transfers::MetadataTimeoutSec)).isValid()
                        ? m_host->settings()->i(keys::transfers::MetadataTimeoutSec) : 90;
    const qint64 full = qint64(qMax(1, sec)) * 1000;
    QByteArray better;
    if (m_promotePeersMax == 0 && btCandidateReady(now, &better) && btRank(better, now) > btRank(hash::fromHex(m_promoteTorrent), now))
        return full / 3;
    return full;
}

bool Download::provisionalUsable(const SourceSlot *s) const
{
    if (!m_provisional || s->trusted || s->banned) return false;
    if (m_provisionalClaim.isEmpty() || s->claimed.isEmpty()) return true;
    return !s->claimed.conflicts(m_provisionalClaim);
}

void Download::considerProvisional(qint64 now)
{
    if (m_provisional || !m_part || m_part->scheme() != PartStore::NoUnits || m_completing || m_promoting) return;
    if (now - m_activatedMs < qMax(1000, m_host->tuning().provisionalGraceMs)) return;
    // the whole-file check must be able to decide: a trusted whole-file hash is required (a torrent
    // identity alone cannot check a part file: its pieces need the metadata)
    const FileHashes &t = m_rec.hashes;
    if (t.ed2k.isEmpty() && t.sha1.isEmpty() && t.sha256.isEmpty() && t.md5.isEmpty() && t.tth.isEmpty() && t.aich.isEmpty()
        && t.blake3.isEmpty()) return;
    if (m_lastTrustedDataMs > m_activatedMs && now - m_lastTrustedDataMs < 30000) return;   // something verifiable flows
    QList<QPair<FileHashes, int>> claims;
    for (const auto &sp : m_slots) {
        const SourceSlot *s = sp.get();
        if (s->banned || s->removedByUser) continue;
        if (s->trusted) {
            if (s->rs && (s->rs->state() == RangeSource::Ready || s->rs->state() == RangeSource::Busy)) return;
            continue;
        }
        if (!m_host->pluginFor(s->desc.net)) continue;
        bool grouped = false;
        for (auto &c : claims)
            if (c.first.matches(s->claimed) && !c.first.conflicts(s->claimed)) { ++c.second; grouped = true; break; }
        if (!grouped) claims << qMakePair(s->claimed, 1);
    }
    if (claims.isEmpty()) return;
    std::stable_sort(claims.begin(), claims.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    m_provisional = true;
    m_provisionalClaim = claims.first().first;
    qCInfo(lcEngine).noquote() << m_rec.id << "no verifiable source served anything:" << claims.first().second
                               << "unverified candidate source(s) claiming" << m_provisionalClaim.toVariant().keys().join(QLatin1Char('+'))
                               << "are used provisionally, the whole-file check against the trusted hashes decides";
    markDirty(true);
    openMoreSources();
    emit needsSchedule();
}

void Download::creditWholeFile()
{
    for (auto &sp : m_slots) {
        SourceSlot *s = sp.get();
        const qint64 n = s->contributed.total();
        if (n <= 0) continue;
        s->verifiedBytes += n;
        m_verifiedByNet[int(s->desc.net)] += n;
        s->contributed.clear();
        if (!s->trusted) {
            qCInfo(lcEngine) << m_rec.id << "candidate source" << userText(s->key) << "confirmed by the whole-file check";
            s->trusted = true;
            s->claimed = FileHashes();
            if (s->wasCandidate) {   // [merge-1]
                CandNet &cn = m_candNets[netFamily(s->desc.net)];
                cn.confirmed = true;
                cn.dropped = false;
            }
        }
    }
    m_provisional = false;
    m_dirtyBlob = true;
}

void Download::addHitSources(const SearchHit &hit)
{
    if (isFinished() || hidden()) return;
    if (m_rec.isBundle && !hit.isBundle) return;   // [bundle-1] one file of its torrent: its sources came mapped to that file
    if (!hit.hashes.isEmpty() && !m_rec.hashes.conflicts(hit.hashes)) learnHashes(hit.hashes, true, QStringLiteral("search hit"));
    if (m_rec.size <= 0 && hit.size > 0 && !hit.isBundle) {
        m_rec.size = hit.size;
        if (m_part) m_part->setSize(hit.size);
    }
    addSources(hit.sources, nullptr, true);
}

int Download::connectedSources() const
{
    if (!m_active || isFinished()) return 0;
    int n = 0;
    for (const auto &s : m_slots) {
        if (!s->rs) continue;
        const RangeSource::State st = s->rs->state();
        if (st == RangeSource::Queued || st == RangeSource::Ready || st == RangeSource::Busy) ++n;
    }
    if (m_torrent) n += m_torrent->snap().peers + m_torrent->snap().seeds;
    return n;
}

// ---- background size+name search ([merge-1] per file, every network, the one name rule)
QList<Download::NameSubject> Download::nameSubjects() const
{
    QList<NameSubject> out;
    const qint64 minSize = 1 << 20;
    // a torrent without its file list: what it holds (one file or a folder) is not known yet
    if (m_torrent && !m_torrent->hasMetadata()) return out;
    if (!m_rec.isBundle) {
        const QString n = networkName();   // [iss-12] a renamed download is searched for under the name others have
        if (m_rec.size >= minSize && !n.isEmpty() && !SearchMerger::nameWords(n).isEmpty()
            && !SearchMerger::probableExtension(n).isEmpty())
            out << NameSubject{-1, n, QString(), m_rec.size};
        return out;
    }
    // a folder torrent: its large files, one search each (the largest first)
    QList<NameSubject> all;
    qint64 total = 0;
    if (m_torrent && m_torrent->hasMetadata()) {
        const QList<TorrentFile> &files = m_torrent->snap().files;
        for (int i = 0; i < files.size(); ++i) {
            if (m_torrent->isPadFile(i) || files.at(i).priority <= 0) continue;
            total += files.at(i).size;
            all << NameSubject{i, QFileInfo(files.at(i).path).fileName(), files.at(i).path, files.at(i).size};
        }
    } else {
        for (const BundleFile &f : m_rec.files) {
            if (SearchMerger::isPadFile(f.path) || !f.wanted) continue;
            total += f.size;
            all << NameSubject{f.index, QFileInfo(f.path).fileName(), f.path, f.size};
        }
    }
    std::stable_sort(all.begin(), all.end(), [](const NameSubject &a, const NameSubject &b) { return a.size > b.size; });
    qint64 covered = 0;
    for (const NameSubject &n : std::as_const(all)) {
        if (out.size() >= 4 || (total > 0 && covered * 10 >= total * 9)) break;
        if (n.size < minSize || SearchMerger::probableExtension(n.name).isEmpty() || SearchMerger::nameWords(n.name).isEmpty()) continue;
        out << n;
        covered += n.size;
    }
    return out;
}

bool Download::lacksSources(qint64 now) const
{
    Q_UNUSED(now)
    // "more peers as possible": search again while the download is slow or has few sources
    int usable = 0;
    for (const auto &s : m_slots) if (!s->banned && !s->removedByUser) ++usable;
    if (m_torrent) usable += m_torrent->snap().peers + m_torrent->snap().seeds;
    const qint64 left = qMax<qint64>(0, m_rec.size - m_rec.done);
    const qint64 eta = m_rateEma > 1 ? qint64(double(left) / m_rateEma) : std::numeric_limits<qint64>::max();
    return usable < 20 || eta > 15 * 60;
}

bool Download::wantsNameSearch(qint64 now) const
{
    if (!m_active || isFinished() || m_completing || m_promoting || m_nameSearchRunning || hidden() || askHolds()) return false;   // [ask-files]
    if (m_nameSearches >= qMax(1, m_host->tuning().nameSearchMax) || now - m_activatedMs < m_host->tuning().nameSearchDelayMs) return false;
    if (nameSubjects().isEmpty()) return false;
    if (m_nextNameSearchMs != 0 && now < m_nextNameSearchMs) return false;
    return m_nameSearches == 0 || lacksSources(now);
}

SearchQuery Download::nameSearchQuery() const
{
    SearchQuery q;
    const QList<NameSubject> subs = nameSubjects();
    if (subs.isEmpty()) return q;
    const NameSubject &sub = subs.at(m_subjectTurn % subs.size());
    QStringList words = SearchMerger::nameWords(sub.name);
    while (words.size() > 6) words.removeLast();
    while (words.size() > 1 && words.join(QLatin1Char(' ')).size() > 60) words.removeLast();
    q.text = words.join(QLatin1Char(' '));
    const QString ext = SearchMerger::probableExtension(sub.name);
    if (!ext.isEmpty() && ext.size() <= 5) q.extension = ext;
    // exactly this size for a plain file; a folder torrent that holds it is a little larger
    q.minSize = sub.size;
    q.maxSize = sub.size + sub.size / 2 + (64LL << 20);
    q.maxResults = 300;
    const bool haveTorrent = m_torrent || !m_rec.hashes.btih.isEmpty();
    for (NetworkPlugin *p : m_host->plugins()) {
        if (!(p->capabilities() & NetworkPlugin::CanSearch) || !m_host->pluginUsable(p)) continue;
        if (p->status().state != ConnState::Connected) continue;
        // a network that indexes files by a hash we trust finds the same file by findSources()
        if ((p->net() == Net::ED2K || p->net() == Net::Kad) && sub.file < 0 && !m_rec.hashes.ed2k.isEmpty()) continue;
        // a torrent download cannot take a second torrent: torrent-only networks have nothing for it
        if (p->net() == Net::Rats && haveTorrent) continue;
        if (!q.networks.contains(p->net())) q.networks << p->net();
    }
    q.extensions.clear();
    return q;
}

void Download::nameSearchStarted(qint64 now, const QList<Net> &nets)
{
    m_nameSearchRunning = true;
    m_nameSearchNets = nets;
    m_lastNameSearchMs = now;
    ++m_nameSearches;
    const QList<NameSubject> subs = nameSubjects();
    m_curSubject = subs.isEmpty() ? NameSubject() : subs.at(m_subjectTurn % subs.size());
    ++m_subjectTurn;
    // what each network is doing in this round (asked, or skipped and why)
    const bool haveTorrent = m_torrent || !m_rec.hashes.btih.isEmpty();
    for (NetworkPlugin *p : m_host->plugins()) {
        if (!(p->capabilities() & NetworkPlugin::CanSearch)) continue;
        NameNetStat &st = m_nameStats[int(p->net())];
        if (nets.contains(p->net())) {
            ++st.rounds;
            st.skipped.clear();
        } else if (!m_host->pluginUsable(p)) {
            st.skipped = MX_TR("switched off");
        } else if (p->status().state != ConnState::Connected) {
            st.skipped = MX_TR("not connected");
        } else if ((p->net() == Net::ED2K || p->net() == Net::Kad) && !m_rec.hashes.ed2k.isEmpty()) {
            st.skipped = MX_TR("not needed, looked up by the eD2k hash");
        } else if (p->net() == Net::Rats && haveTorrent) {
            st.skipped = MX_TR("not needed, only torrents there");
        }
    }
    qCInfo(lcEngine).noquote() << m_rec.id << "searching by size+name:" << userText(nameSearchQuery().text) << "size" << m_curSubject.size
                               << (m_curSubject.file >= 0 ? QStringLiteral("(file %1 of the torrent)").arg(m_curSubject.file) : QString())
                               << "on" << nets.size() << "network(s)";
    markDirty(true);
}

void Download::nameSearchHits(const QList<SearchHit> &hits)
{
    if (isFinished() || m_curSubject.size <= 0) return;
    const NameSubject sub = m_curSubject;
    const bool haveTorrent = m_torrent || !m_rec.hashes.btih.isEmpty();
    const qint64 minSize = 1 << 20;
    QList<SearchSource> add;
    auto rejectedClaim = [this](const FileHashes &hh) {
        for (const FileHashes &r : std::as_const(m_rejected)) if (!hh.isEmpty() && r.matches(hh)) return true;
        return false;
    };
    for (const SearchHit &h : hits) {
        // a folder torrent of another index: one of its files may be ours
        if (h.isBundle) {
            if (haveTorrent || h.hashes.btih.isEmpty()) continue;
            if (h.files.isEmpty()) {
                if (h.size >= sub.size && SearchMerger::sameName(h.fileName, sub.name) && m_wantFileLists.size() < 10
                    && !m_wantFileLists.contains(h.key))
                    m_wantFileLists << h.key;
                continue;
            }
            for (const BundleFile &f : h.files) {
                if (!SearchMerger::sameFile(QFileInfo(f.path).fileName(), f.size, sub.name, sub.size, minSize)) continue;
                FileHashes inner;
                inner.btih = h.hashes.btih;
                inner.btFileIndex = f.index;
                if (rejectedClaim(inner)) break;
                for (const SearchSource &bs : h.sources) {
                    if (bs.net != Net::BitTorrent) continue;
                    SearchSource s = bs;
                    if (f.index >= 0 && s.uri.startsWith(QLatin1String("magnet:"))) s.uri += QStringLiteral("&so=%1").arg(f.index);
                    s.extra.insert(QStringLiteral("nameSearch"), true);
                    s.extra.insert(QStringLiteral("candidate"), true);
                    s.extra.insert(QStringLiteral("hashes"), inner.toVariant());
                    add << s;
                    break;
                }
                ++m_nameStats[int(Net::BitTorrent)].copies;
                break;
            }
            continue;
        }
        const bool sizeOk = h.size == sub.size;
        if (!SearchMerger::sameFile(h.fileName, h.size, sub.name, sub.size, minSize)) {
            // (identical words only: the loose rule would count every file of that film)
            if (!sizeOk && SearchMerger::nameWords(h.fileName) == SearchMerger::nameWords(sub.name)) {
                QSet<int> nets;
                for (const SearchSource &s : h.sources) nets.insert(int(s.net));
                for (int n : nets) ++m_nameStats[n].otherSize;
            }
            continue;
        }
        const FileHashes hh = sanitized(h.hashes);
        if (sub.file < 0 && m_rec.hashes.conflicts(hh)) continue;
        if (rejectedClaim(hh)) continue;
        const bool same = sub.file < 0 && m_rec.hashes.matches(hh);   // the same file by hash: a real source
        QSet<int> nets;
        for (SearchSource s : h.sources) {
            if (s.net == Net::BitTorrent && (haveTorrent || m_rec.isBundle)) continue;   // one torrent per download
            nets.insert(int(s.net));
            ++m_nameStats[int(s.net)].sources;
            s.extra.insert(QStringLiteral("nameSearch"), true);
            const bool srcCandidate = !same || s.extra.value(QStringLiteral("candidate")).toBool();
            if (srcCandidate) {
                s.extra.insert(QStringLiteral("candidate"), true);
                if (!s.extra.contains(QStringLiteral("hashes"))) s.extra.insert(QStringLiteral("hashes"), hh.toVariant());
            }
            if (sub.file >= 0) {   // an inner file of our bundle
                s.extra.insert(QStringLiteral("bundlePath"), sub.path);
                s.extra.insert(QStringLiteral("size"), sub.size);
            }
            add << s;
        }
        for (int n : nets) ++m_nameStats[n].copies;
    }
    if (add.isEmpty()) {
        markDirty();
        return;
    }
    const size_t before = m_slots.size();
    addSources(add, nullptr, false);
    const int n = int(m_slots.size() - before);
    if (n > 0) {
        m_nameCandidates += n;
        qCInfo(lcEngine) << m_rec.id << "size+name search:" << n << "new candidate source(s)";
    }
    markDirty(true);
}

QStringList Download::takeFileListWants()
{
    QStringList w = m_wantFileLists;
    m_wantFileLists.clear();
    return w;
}

void Download::nameSearchFinished()
{
    if (!m_nameSearchRunning) return;
    m_nameSearchRunning = false;
    const int afs = effectiveAfs();
    const qint64 now = nowMs();
    const int subjects = int(nameSubjects().size());
    if (afs == 0) {
        // Auto Find Sources off: each file once
        m_nextNameSearchMs = m_subjectTurn < subjects ? now + 15000 : std::numeric_limits<qint64>::max();
    } else if (m_subjectTurn < subjects) {
        m_nextNameSearchMs = now + 15000;   // the other large files of a bundle first
    } else {
        // back-off: 2, 5, 10, 20, 30 min, then hourly (only while the download lacks speed or sources)
        static const int steps[] = {2, 5, 10, 20, 30, 60};
        const int round = qMax(0, m_nameSearches / qMax(1, subjects) - 1);
        m_nextNameSearchMs = now + qint64(steps[qMin(round, 5)]) * m_host->tuning().afsMinuteMs;
    }
    // a keyword network that came up while this search ran (typical right after start): ask it soon
    for (Net n : nameSearchQuery().networks)
        if (!m_nameSearchNets.contains(n)) { m_nextNameSearchMs = qMin(m_nextNameSearchMs, now + 5000); break; }
    markDirty(true);
}

TypedText Download::nameSearchNote(int net, qint64 now) const
{
    Q_UNUSED(now)
    const NameNetStat st = m_nameStats.value(net);
    if (st.rounds == 0) return st.skipped.isEmpty() ? TypedText() : MX_TT("Skipped: %1").ours(st.skipped);
    int found = 0, delivering = 0, confirmed = 0, failed = 0, waiting = 0;
    for (const auto &sp : m_slots) {
        const SourceSlot *s = sp.get();
        if (!s->candidateFromName || int(s->desc.net) != net) continue;
        ++found;
        if (s->banned) { ++failed; continue; }
        if (s->trusted && s->wasCandidate) ++confirmed;
        if (s->rs && s->rate.lastActivityMs() && nowMs() - s->rate.lastActivityMs() < 5000) ++delivering;
        else if (!s->trusted) ++waiting;
    }
    if (net == int(Net::BitTorrent) && st.copies > 0 && found == 0) {
        const CandNet cn = m_candNets.value(int(Net::BitTorrent));
        // [lang-1] review 2: whole texts
        const TypedText torrents = typedNoun(st.copies, MX_TR("torrent"));
        if (cn.confirmed) return MX_TT("%1 with the same size and name, confirmed, its swarm delivers").ours(torrents);
        if (cn.dropped) return MX_TT("%1 with the same size and name, did not match, dropped").ours(torrents);
        if (!m_promoteTorrent.isEmpty()) return MX_TT("%1 with the same size and name, fetching its file list to check it").ours(torrents);
        return MX_TT("%1 with the same size and name").ours(torrents);
    }
    if (st.copies == 0 && found == 0) {
        if (st.rounds == 1)
            return st.otherSize > 0 ? MX_TT("none (searched once), %1 with this name but another size").num(st.otherSize)
                                    : MX_TT("none (searched once)");
        return st.otherSize > 0 ? MX_TN("none (searched %n time), %1 with this name but another size",
                                        "none (searched %n times), %1 with this name but another size", st.rounds).num(st.otherSize)
                                : MX_TN("none (searched %n time)", "none (searched %n times)", st.rounds);
    }
    // [lang-1] review 2: the counts on lines of their own (each a whole text; the interface joins them with ", ")
    QList<TypedText> parts;
    parts << MX_TT("%1 with the same size and name").arg(typedNoun(qMax(st.copies, found), MX_TR("copy"), MX_TR("copies")));
    if (delivering) parts << /*: copies of the file found by name and size on one network, sources not checked by a hash yet (Transfers, a download's row "By name and size: eD2k"): those whose swarm delivers data now */ MX_TN("%n delivering", "%n delivering", delivering);
    if (confirmed) parts << /*: copies of the file found by name and size on one network, sources not checked by a hash yet (Transfers, a download's row "By name and size: eD2k"): those confirmed as the same file */ MX_TN("%n confirmed", "%n confirmed", confirmed);
    if (waiting) parts << /*: copies of the file found by name and size on one network, sources not checked by a hash yet (Transfers, a download's row "By name and size: eD2k"): those waiting to be checked */ MX_TN("%n waiting", "%n waiting", waiting, "copies");
    if (failed) parts << /*: copies of the file found by name and size on one network, sources not checked by a hash yet (Transfers, a download's row "By name and size: eD2k"): those that did not match and were dropped */ MX_TN("%n did not match, dropped", "%n did not match, dropped", failed);
    if (found == 0 && st.copies > 0) parts << MX_TT("already known");
    return typedList(parts);   // [lang-1] review 3: typed, ", " between
}

// ---- reporting: every known source is a row
TypedText Download::sourceStatus(const SourceSlot *s, qint64 now, int *rank) const
{
    // [merge-1] a source matched only by name and size says so until a verified unit confirms it
    const bool copy = oneCopy() && s->desc.net == Net::Soulseek;   // [slsk-1]
    // [lang-1] one text each, so the interface can translate them (the state is a text of ours: programText)
    auto unv = [&](const TypedText &state) {
        if (copy || (s->trusted && !s->wasCandidate))
            return state;
        return s->trusted ? MX_TT("%1 (confirmed)").ours(state)
             : s->wasCandidate ? MX_TT("%1 (same name and size, checked while downloading)").ours(state)
                               : MX_TT("%1 (unverified)").ours(state);
    };
    // the error may come from the other side: translated only when it is exactly one of ours
    auto retryIn = [now](const TypedText &error, qint64 at) {
        const qint64 left = at - now;
        return left >= 60000 ? MX_TT("%1, retry in %2 min").arg(error).num((left + 59999) / 60000)
                             : MX_TT("%1, retry in %2 s").arg(error).num(qMax<qint64>(1, (left + 999) / 1000));
    };
    if (s->banned) {
        *rank = 8;
        return MX_TT("Banned (%1)").arg(s->lastError.isEmpty() ? MX_TT("File Mismatch") : s->lastError.toTyped());
    }
    if (s->rs) {
        const RangeSource::State st = s->rs->state();
        if (s->rate.lastActivityMs() && now - s->rate.lastActivityMs() < 5000) {
            *rank = 0;
            // [ovl-2] an OctoMX source through a relayed circuit says so (another user carries the bytes)
            const bool relayed = stateTextOf(s->rs).contains(QLatin1String("relayed"));
            return unv(relayed ? MX_TT("Transferring (relayed)") : MX_TT("Transferring"));
        }
        if (st == RangeSource::Queued) {
            *rank = 2;
            if (s->queueRank > 0) return unv(MX_TT("Remotely Queued %1").num(s->queueRank));
            const TypedText t = stateTypedOf(s->rs);
            return unv(t.english().startsWith(QLatin1String("Remotely Queued"), Qt::CaseInsensitive) ? t : MX_TT("Remotely Queued"));
        }
        if (st == RangeSource::Ready || st == RangeSource::Busy) {
            *rank = 1;
            if (!s->reqs.isEmpty()) return unv(MX_TT("Connected, Negotiating..."));
            if (const Store *store = this->store()) {
                if (!slotAvailability(s).intersected(store->fetchTarget()).isEmpty() || store->fetchTarget().isEmpty())
                    return unv(MX_TT("Connected"));
                return unv(MX_TT("Connected, No Needed Parts"));
            }
            return unv(MX_TT("Connected"));
        }
        *rank = 3;
        const TypedText t = stateTypedOf(s->rs);
        return unv(t.isEmpty() ? MX_TT("Connecting to Remote User") : t);
    }
    if (!m_active) {
        *rank = 4;
        return m_userPaused ? MX_TT("Paused") : MX_TT("Not connected (download locally queued)");
    }
    if (!m_host->pluginFor(s->desc.net)) {
        *rank = 7;
        return MX_TT("Unavailable (%1 is offline)").user(netName(s->desc.net));
    }
    if (m_torrent && s->fileIndex < 0) {
        *rank = 7;
        return m_torrent->hasMetadata() ? MX_TT("Not used (no matching file in the torrent)")
                                        : MX_TT("Waiting for the torrent's file list");
    }
    if (spareSource(s)) {   // [slsk-1]
        *rank = 6;
        return MX_TT("Not needed: the BitTorrent swarm has the file (used when it has nobody)");
    }
    if (copy && !copyUsable(s, now)) {   // [slsk-1]
        *rank = 6;
        return MX_TT("Not used: the file comes from one user (no hash tells whether two copies are the same)");
    }
    if (!copy && !s->trusted && m_part && m_part->scheme() == PartStore::NoUnits && !provisionalUsable(s)) {
        *rank = 6;
        if (m_provisional) return MX_TT("Not used: claims a different file");
        if (!m_rec.hashes.btih.isEmpty() && m_rec.hashes.ed2k.isEmpty() && m_rec.hashes.sha1.isEmpty() && m_rec.hashes.tth.isEmpty()
            && m_rec.hashes.sha256.isEmpty() && m_rec.hashes.md5.isEmpty() && m_rec.hashes.blake3.isEmpty())
            return MX_TT("Not used yet: unverified (waiting for the torrent's file list to check it)");
        return MX_TT("Not used yet: unverified (needs a part hash set)");
    }
    if (s->aeqParked && s->retryAtMs > now) {
        *rank = 5;
        return retryIn(s->lastError.toTyped(), s->retryAtMs);
    }
    if (s->failures > 0 && s->retryAtMs > now) {
        *rank = 5;
        TypedText e = s->lastError.toTyped();
        const QString en = s->lastError;
        if (!en.startsWith(QLatin1String("Timed Out"), Qt::CaseInsensitive) && !en.startsWith(QLatin1String("Busy"), Qt::CaseInsensitive)
            && !en.startsWith(QLatin1String("File"), Qt::CaseInsensitive) && !en.startsWith(QLatin1String("Remote"), Qt::CaseInsensitive))
            e = en.isEmpty() ? MX_TT("File/User Unavailable") : MX_TT("File/User Unavailable (%1)").arg(e);
        return retryIn(e, s->retryAtMs);
    }
    *rank = 4;
    int limit = m_host->tuning().maxOpenSourcesPerDownload;
    if (m_host->settings()) limit = qMin(limit, qMax(1, m_host->settings()->i(keys::transfers::MaxSourcesPerDownload)));
    if (m_singleSource) limit = 1;
    if (openSources() >= limit) return MX_TN("Waiting (%n source already open)", "Waiting (%n sources already open)", openSources());
    return unv(MX_TT("Waiting for Network Reply..."));
}

void Download::sourceRows(QList<TransferSource> &out, QSet<int> &nets, int *active, qint64 now) const
{
    struct Row { int rank = 0; qint64 bytes = 0; int order = 0; TransferSource ts; };
    QList<Row> rows;
    rows.reserve(int(m_slots.size()));
    for (const auto &sp : m_slots) {
        const SourceSlot *s = sp.get();
        if (s->removedByUser) continue;
        const bool act = s->rs && s->rate.lastActivityMs() && now - s->rate.lastActivityMs() < 5000;
        if (act) { ++*active; nets.insert(int(s->desc.net)); }
        Row r;
        r.ts.net = s->desc.net;
        r.ts.user = s->desc.user;
        if (r.ts.user.name.isEmpty()) r.ts.user.name = s->desc.user.id.isEmpty() ? QUrl(s->desc.uri).host() : s->desc.user.id;
        if (r.ts.user.name.isEmpty()) r.ts.user.name = s->desc.user.address;
        if (r.ts.user.net == Net::Unknown) r.ts.user.net = s->desc.net;
        r.ts.statusText = sourceStatus(s, now, &r.rank);
        r.ts.bytes = s->bytes;
        r.ts.rateBps = s->rs ? s->rate.rate(now, 5) : 0;
        r.ts.connection = s->desc.connection.isEmpty() ? netName(s->desc.net) : s->desc.connection;
        r.ts.ownConnection = s->desc.ownConnection;   // [lang-1]
        r.ts.client = s->rs ? s->rs->clientName() : QString();
        r.ts.id = s->key;
        r.ts.priority = s->priority;
        r.bytes = s->bytes;
        r.order = s->order;
        rows << r;
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        if (a.bytes != b.bytes) return a.bytes > b.bytes;
        return a.order < b.order;
    });
    constexpr int kMaxRows = 60;   // the rest becomes one summary row (a tree of 2000 rows helps nobody)
    for (int i = 0; i < rows.size() && i < kMaxRows; ++i) out << rows.at(i).ts;
    if (rows.size() > kMaxRows) {
        TransferSource more;
        QHash<QString, int> byState;
        QSet<int> moreNets;
        for (int i = kMaxRows; i < rows.size(); ++i) {
            const TransferSource &x = rows.at(i).ts;
            more.bytes += x.bytes;
            more.rateBps += x.rateBps;
            moreNets.insert(int(x.net));
            const int rk = rows.at(i).rank;
            ++byState[rk <= 1 ? QStringLiteral("connected") : rk == 2 ? QStringLiteral("queued") : rk <= 4 ? QStringLiteral("waiting")
                     : rk == 8 ? QStringLiteral("banned") : QStringLiteral("unavailable")];
        }
        more.net = moreNets.size() == 1 ? Net(*moreNets.begin()) : Net::Unknown;
        more.user.net = more.net;
        more.user.name = MX_TR("+ %1").arg(countNoun(rows.size() - kMaxRows, MX_TR("more source")));   // [plural-1]
        more.ownName = true;   // [lang-1]
        // [lang-1] review 3: typed (these words were English in every language)
        QList<TypedText> parts;
        if (const int n = byState.value(QStringLiteral("connected"))) parts << /*: download sources (Transfers, the "+ 3 more sources" row of a download: the sources not shown one per row): connected */ MX_TN("%n connected", "%n connected", n);
        if (const int n = byState.value(QStringLiteral("queued"))) parts << /*: download sources that have us in their upload queue (Connection Test, a download's Other sources; Transfers, the "+ 3 more sources" row of a download) */ MX_TN("%n queued", "%n queued", n);
        if (const int n = byState.value(QStringLiteral("waiting"))) parts << /*: download sources (Transfers, the "+ 3 more sources" row of a download: the sources not shown one per row): waiting */ MX_TN("%n waiting", "%n waiting", n, "sources");
        if (const int n = byState.value(QStringLiteral("unavailable"))) parts << /*: download sources (Transfers, the "+ 3 more sources" row of a download: the sources not shown one per row): unavailable */ MX_TN("%n unavailable", "%n unavailable", n);
        if (const int n = byState.value(QStringLiteral("banned"))) parts << /*: download sources (Transfers, the "+ 3 more sources" row of a download: the sources not shown one per row): banned */ MX_TN("%n banned", "%n banned", n, "sources");
        more.statusText = typedList(parts);
        more.connection = more.net == Net::Unknown ? QString() : netName(more.net);
        out << more;
    }
}

namespace {
TypedText inTime(qint64 ms)
{
    const qint64 s = qMax<qint64>(1, (ms + 999) / 1000);
    return s < 90 ? MX_TT("%1 s").num(s) : MX_TT("%1 min").num((s + 59) / 60);
}
TypedText rateText(int bps)
{
    return bps >= 1024 * 1024 ? MX_TT("%1 MB/s").num(QStringLiteral("%1").arg(bps / 1048576.0, 0, 'f', 1)) : MX_TT("%1 KB/s").num(bps / 1024);
}
} // namespace
QString valueFormatRate(qint64 bps) { return rateText(int(qBound(qint64(0), bps, qint64(INT_MAX)))).english(); }   // mx/value_formats.h

// [eng-1] the BitTorrent row of a torrent download: what the swarm does, in plain words
TypedText Download::btSwarmStatus() const
{
    const TorrentSnapshot &sn = m_torrent->snap();
    const int connected = sn.peers + sn.seeds;
    const qint64 now = nowMs();
    if (!m_torrent->hasMetadata()) {
        if (connected > 0) return MX_TT("Getting the torrent's file list (%1)...").arg(mx::typedNoun(connected, MX_TR("peer")));
        if (!m_active) return MX_TT("Waiting for the torrent's file list");
        QByteArray better;   // the same rule as tick(): a third of the timeout, then the better torrent
        if (!m_metaStalled && btCandidateReady(now, &better) && btRank(better, now) > btRank(m_rec.hashes.btih, now)) {
            const int sec = m_host->settings() && m_host->settings()->value(QString(keys::transfers::MetadataTimeoutSec)).isValid()
                                ? m_host->settings()->i(keys::transfers::MetadataTimeoutSec) : 90;
            return MX_TT("No peers for this torrent yet, trying another torrent in %1").arg(inTime(m_activatedMs + qint64(qMax(1, sec)) * 1000 / 3 - now));
        }
        const qint64 next =qMax(m_lastReannounceMs, m_activatedMs) + (now - m_activatedMs < 600000 ? 120000 : qint64(qMax(1, effectiveAfs() > 0 ? effectiveAfs() : 30)) * m_host->tuning().afsMinuteMs);
        return MX_TT("No peers for this torrent yet, trying again in %1").arg(inTime(next - now));
    }
    TorrentBackend *be = m_host->backend();
    const TorrentDiag dg = be ? be->torrentDiagnostics(m_torrentId) : TorrentDiag();
    const int known = qMax(qMax(dg.knownPeers, 0), qMax(0, sn.seedsTotal) + qMax(0, sn.peersTotal));
    if (connected == 0) {
        if (!m_active || sn.paused) return MX_TT("Idle");
        return known > 0 ? MX_TN("Connecting to the swarm (%n peer known)...", "Connecting to the swarm (%n peers known)...", known)
                         : MX_TT("No peers for this torrent yet, asking DHT and trackers");
    }
    // [plural-1] the participle follows the first count, the noun its own
    const TypedText t = known > connected ? /*: Transfers, the Status of a torrent download. %n: peers connected; %1: the peers known ("40 peers") */ MX_TN("%n of %1 connected", "%n of %1 connected", connected).arg(mx::typedNoun(known, MX_TR("peer")))
                                          : MX_TN("%n peer connected", "%n peers connected", connected);
    if (sn.rateDownBps > 0) return MX_TT("%1, %2").arg(t).arg(rateText(sn.rateDownBps));
    return t;
}

// [eng-1] the BitTorrent row while the download runs as a part file and a torrent that holds the
// same file is being looked at (metadata, the piece check) or waits for its next turn
TypedText Download::btPartStatus(qint64 now) const
{
    TorrentBackend *be = m_host->backend();
    if (m_promoting) return MX_TT("Got the file list, checking that the torrent's file is this one...");
    if (!m_promoteUrl.isEmpty())
        return MX_TT("Fetching the .torrent file from %1...").user(QUrl(m_promoteUrl).host());
    if (!m_promoteTorrent.isEmpty() && be) {
        const TorrentSnapshot sn = be->snapshot(m_promoteTorrent);
        const int connected = sn.peers + sn.seeds;
        if (sn.hasMetadata) {
            if (m_promoteFile >= 0)
                return MX_TT("Got the file list; the torrent is compared with this file as soon as a whole piece is here (%1 held)").num(humanBytes(m_part ? m_part->heldBytes() : 0));
            return MX_TT("Got the file list, looking for this file in it...");
        }
        if (connected > 0) return MX_TT("Getting the torrent's file list (%1)...").arg(mx::typedNoun(connected, MX_TR("peer")));
        const qint64 ran = now - (m_promoteSinceMs ? m_promoteSinceMs : now);
        if (!m_promoteTrusted && btCandidateReady(now))
            return MX_TT("No peers for this torrent yet, trying another torrent in %1").arg(inTime(promoteLimitMs(now) - ran));
        const qint64 am = m_host->tuning().afsMinuteMs;
        const qint64 every = ran < 10 * am ? 2 * am : qint64(effectiveAfs() > 0 ? effectiveAfs() : 30) * m_host->tuning().afsMinuteMs;
        return MX_TT("No peers for this torrent yet, trying again in %1").arg(inTime(qMax(m_promoteAnnounceMs, m_promoteSinceMs) + every - now));
    }
    // between two tries: the earliest set-aside candidate
    qint64 next = 0;
    for (const QByteArray &c : m_btCandidates) {
        const qint64 at = m_btRetryAt.value(c);
        if (at > now && (!next || at < next)) next = at;
    }
    if (next) {
        const TypedText again = MX_TT("next torrent tried in %1").arg(inTime(next - now));
        // [lang-1] review 2: two whole texts of ours in one template, never a cut note joined with "+"
        return m_btNote.isEmpty() ? MX_TT("No torrent gave its file list yet, %1").ours(again)
                                  : MX_TT("%1; %2").ours(m_btNoteShort.isEmpty() ? m_btNote : m_btNoteShort).ours(again);
    }
    if (!m_btNote.isEmpty()) return m_btNote;
    const QByteArray cur = !m_hinted.btih.isEmpty() ? m_hinted.btih : m_rec.hashes.btih;
    if (!cur.isEmpty() && cur == m_promoteBlocked)
        return MX_TT("This torrent is another transfer already; it is not joined");
    return MX_TT("Waiting to ask for the torrent's file list");
}

void Download::torrentRows(QList<TransferSource> &out, QSet<int> &nets, int *active) const
{
    const TorrentSnapshot &sn = m_torrent->snap();
    QList<TransferSource> peers, seeds;
    for (TransferSource p : sn.sources) {
        if (p.net == Net::Unknown) p.net = Net::BitTorrent;
        if (p.user.net == Net::Unknown) p.user.net = p.net;
        if (p.rateBps > 0) { ++*active; nets.insert(int(p.net)); }
        if (p.net == Net::Http) seeds << p;   // web seeds are listed one by one
        else peers << p;
    }
    // [eng-1] one line that says what BitTorrent does, then where the peers come from: DHT, trackers,
    // PEX, web seeds (from the backend)
    {
        TransferSource sw;
        sw.net = sw.user.net = Net::BitTorrent;
        sw.user.name = MX_TR("BitTorrent swarm");
        sw.ownName = true;   // [lang-1]
        // no connection text: the Network column says "BT"
        sw.statusText = btSwarmStatus();
        sw.rateBps = sn.rateDownBps;   // delivering: the list's colour for a sending source
        out << sw;
    }
    for (TransferSource c : sn.channels) {
        if (c.net == Net::Unknown) c.net = Net::BitTorrent;
        if (c.user.net == Net::Unknown) c.user.net = c.net;
        out << c;
    }
    out << seeds;
    std::stable_sort(peers.begin(), peers.end(), [](const TransferSource &a, const TransferSource &b) {
        if (a.rateBps != b.rateBps) return a.rateBps > b.rateBps;
        return a.bytes > b.bytes;
    });
    constexpr int kTopPeers = 8;   // a big swarm is a few busy peers plus one summary row
    for (int i = 0; i < peers.size() && i < kTopPeers; ++i) out << peers.at(i);
    if (peers.size() > kTopPeers) {
        TransferSource more;
        more.net = more.user.net = Net::BitTorrent;
        for (int i = kTopPeers; i < peers.size(); ++i) {
            const TransferSource &p = peers.at(i);
            more.bytes += p.bytes;
            more.rateBps += p.rateBps;
        }
        more.user.name = MX_TR("+ %1").arg(countNoun(peers.size() - kTopPeers, MX_TR("more peer")));   // [plural-1]
        more.ownName = true;   // [lang-1]
        more.connection = QStringLiteral("BitTorrent");
        // [core-5] one clean status (original WinMX wording) for the summary row: empty while some of them send (the
        // speed column shows it), "Queued" when most of them keep us choked, else negotiating
        more.statusText = summaryPeerStatus(peers.mid(kTopPeers));
        out << more;
    }
}

TypedText Download::summaryPeerStatus(const QList<TransferSource> &rest)
{
    int sending = 0, queued = 0;
    for (const TransferSource &p : rest) {
        if (p.rateBps > 0) ++sending;
        else if (p.statusText.startsWith(QLatin1String("Remotely Queued")) || p.statusText == QLatin1String("Queued")) ++queued;
    }
    if (sending > 0) return TypedText();
    if (!rest.isEmpty() && queued * 2 >= rest.size()) return MX_TT("Queued");
    return MX_TT("Connected, Negotiating...");
}

void Download::discoveryRows(QList<TransferSource> &out) const
{
    const qint64 now = nowMs();
    QSet<int> listed;
    for (const TransferSource &s : std::as_const(out)) listed.insert(int(s.net));
    QSet<int> nets = m_askedNets;
    for (auto it = m_reportedByNet.constBegin(); it != m_reportedByNet.constEnd(); ++it) nets.insert(it.key());
    QList<int> sorted = nets.values();
    std::sort(sorted.begin(), sorted.end());
    const int afs = effectiveAfs();
    auto nextAsk = [&]() {
        if (afs == 0) return MX_TT("Auto Find Sources is off");
        if (afs < 0 || !m_lastFindMs) return TypedText();
        const qint64 left = m_lastFindMs + qint64(afs) * m_host->tuning().afsMinuteMs - now;
        return left > 60000 ? MX_TT("asking again in %1 min").num((left + 59999) / 60000) : MX_TT("asking again in less than a minute");
    };
    for (int n : std::as_const(sorted)) {
        if (listed.contains(n) || n == int(Net::BitTorrent) || n == int(Net::Http) || n == int(Net::Unknown)) continue;
        TransferSource r;
        r.net = r.user.net = Net(n);
        r.user.name = MX_TR("%1 network").arg(netName(Net(n)));
        r.ownName = true;   // [lang-1]
        r.connection = netName(Net(n));
        const int reported = m_reportedByNet.value(n);
        const qint64 ago = m_lastAskMs ? (now - m_lastAskMs) / 1000 : -1;
        const bool asking = m_lastAskMs && now - m_lastAskMs < qMin(60000, m_host->tuning().afsMinuteMs);
        // [merge-1] say what happened, never an endless "Waiting for Network Reply..."
        if (reported > 0)
            r.statusText = MX_TT("Search hit (%1): asking for addresses").arg(mx::typedNoun(reported, MX_TR("source")));
        else if (asking)
            r.statusText = MX_TT("Asked %1 s ago, waiting for answers").num(qMax<qint64>(0, ago));
        else {
            const TypedText next = nextAsk();   // [lang-1] review 3: whole texts, no piece in a place at the end
            r.statusText = next.isNull() ? MX_TT("Asked, nobody has this file yet") : MX_TT("Asked, nobody has this file yet (%1)").arg(next);
        }
        out << r;
    }
    // [merge-1] networks whose copy matched only by name and size
    QList<int> fams = m_candNets.keys();
    std::sort(fams.begin(), fams.end());
    for (int f : std::as_const(fams)) {
        const CandNet &cn = m_candNets[f];
        if (!cn.dropped && !cn.confirmed) continue;
        TransferSource r;
        r.net = r.user.net = Net(f);
        r.user.name = MX_TR("%1 copy").arg(netName(Net(f)));
        r.ownName = true;   // [lang-1]
        r.connection = netName(Net(f));
        if (cn.dropped)
            r.statusText = MX_TT("The %1 copy is a different file: dropped (%2, %3 fetched from it)").user(netName(Net(f))).ours(cn.why).num(humanBytes(cn.fetched));
        else
            r.statusText = MX_TT("The %1 copy is the same file: confirmed by %2").user(netName(Net(f))).ours(judgeText());
        out << r;
    }
    if (m_nameSearches > 0 || m_nameSearchRunning) {
        TransferSource r;
        r.user.name = MX_TR("Search by name and size");
        r.ownName = true;   // [lang-1]
        r.connection = MX_TR("Search");
        r.ownConnection = true;   // [lang-1]
        QStringList ns;
        for (Net n : m_nameSearchNets) ns << netShortName(n);
        if (m_nameSearchRunning) {
            // [lang-1] review 3: whole texts, the file's name in a place of its own
            r.statusText = m_curSubject.file >= 0 ? MX_TT("Searching %1 for the same size and name (%2) now...").user(ns.join(QStringLiteral(", "))).user(m_curSubject.name)
                                                  : MX_TT("Searching %1 for the same size and name now...").user(ns.join(QStringLiteral(", ")));
        } else {
            TypedText when;
            if (m_nextNameSearchMs == std::numeric_limits<qint64>::max() || m_nameSearches >= m_host->tuning().nameSearchMax)
                when = MX_TT("not again in this session");
            else if (m_nextNameSearchMs > now)
                // [lang-1] review 2: whole texts (a place for a piece of a sentence swallows what follows)
                when = (lacksSources(now) ? MX_TT("next in %1 min") : MX_TT("next in %1 min if the download is still slow"))
                           .num((m_nextNameSearchMs - now + 59999) / 60000);
            else
                when = lacksSources(now) ? MX_TT("again shortly") : MX_TT("again when the download slows down");
            r.statusText = MX_TT("Searched %1, %2; blocks are checked by %3").arg(m_nameSearches == 1 ? MX_TT("once") : MX_TN("%n time", "%n times", m_nameSearches)).arg(when).ours(judgeText());
        }
        out << r;
        // one row per network: what it gave (or why it was skipped)
        QList<int> keys = m_nameStats.keys();
        std::sort(keys.begin(), keys.end());
        for (int n : std::as_const(keys)) {
            const TypedText note = nameSearchNote(n, now);
            if (note.isEmpty()) continue;
            TransferSource x;
            x.net = x.user.net = Net(n);
            x.user.name = MX_TR("By name and size: %1").arg(netName(Net(n)));
            x.ownName = true;   // [lang-1]
            x.connection = MX_TR("Search");
            x.ownConnection = true;   // [lang-1]
            x.statusText = note;
            out << x;
        }
    }
}

TypedText Download::discoveryText(qint64 now) const
{
    QMap<int, int> byNet;
    for (const auto &s : m_slots) if (!s->banned && !s->removedByUser) ++byNet[int(s->desc.net)];
    QStringList known;
    int total = 0;
    for (auto it = byNet.constBegin(); it != byNet.constEnd(); ++it) {
        known << QStringLiteral("%1 %2").arg(netShortName(Net(it.key()))).arg(it.value());
        total += it.value();
    }
    // [lang-1] review 2: whole texts of ours (the network names are names); the status adds "- " around it
    const QString list = known.join(QStringLiteral(", "));   // network names and numbers: as they are
    const TypedText none = MX_TT("none known yet");
    QStringList asked;
    QList<int> a = m_askedNets.values();
    std::sort(a.begin(), a.end());
    for (int n : std::as_const(a)) asked << netShortName(Net(n));
    const QString askedList = asked.join(QStringLiteral(", "));
    if (m_nameSearchRunning)
        return total > 0 ? /*: Transfers, the Status of a download looking for sources. %n: the download sources known; %1: how many per network, as network names and numbers ("Gnut 3, eD2k 2") */ MX_TN("%n known (%1), searching by name", "%n known (%1), searching by name", total).user(list) : MX_TT("none known yet, searching by name");
    if (m_lastAskMs && now - m_lastAskMs < qMin(60000, m_host->tuning().afsMinuteMs) && !asked.isEmpty())
        return total > 0 ? /*: Transfers, the Status of a download looking for sources. %n: the download sources known; %1: how many per network, as network names and numbers ("Gnut 3, eD2k 2"); %2: the networks asked now */ MX_TN("%n known (%1), asking %2", "%n known (%1), asking %2", total).user(list).user(askedList) : MX_TT("none known yet, asking %1").user(askedList);
    const int afs = effectiveAfs();
    if (afs > 0 && m_lastFindMs) {
        const qint64 left = m_lastFindMs + qint64(afs) * m_host->tuning().afsMinuteMs - now;
        const qint64 min = (left + 59999) / 60000;
        if (left > 60000)
            return total > 0 ? /*: Transfers, the Status of a download looking for sources. %n: the download sources known; %1: how many per network, as network names and numbers ("Gnut 3, eD2k 2"); %2: minutes */ MX_TN("%n known (%1), next search in %2 min", "%n known (%1), next search in %2 min", total).user(list).num(min)
                             : MX_TT("none known yet, next search in %1 min").num(min);
        return total > 0 ? /*: Transfers, the Status of a download looking for sources. %n: the download sources known; %1: how many per network, as network names and numbers ("Gnut 3, eD2k 2") */ MX_TN("%n known (%1), next search in <1 min", "%n known (%1), next search in <1 min", total).user(list) : MX_TT("none known yet, next search in <1 min");
    }
    if (afs == 0)
        return total > 0 ? /*: Transfers, the Status of a download looking for sources. %n: the download sources known; %1: how many per network, as network names and numbers ("Gnut 3, eD2k 2") */ MX_TN("%n known (%1), Auto Find Sources off", "%n known (%1), Auto Find Sources off", total).user(list) : MX_TT("none known yet, Auto Find Sources off");
    return total > 0 ? /*: Transfers, the Status of a download looking for sources. %n: the download sources known; %1: how many per network, as network names and numbers ("Gnut 3, eD2k 2") */ MX_TN("%n known (%1)", "%n known (%1)", total).user(list) : none;
}


// ============================================================================ [up-1] serving a running download

// [share-ed2k] round 2 (see download.h). Only the plain part-file case of ensureStore(): a download that has or may
// get a torrent, a repair, a promotion or a check after an unclean stop is left to activate()
bool Download::openForServing()
{
    if (store() || m_active || isFinished() || hidden() || m_checkFirst || m_rec.isBundle || m_rec.size <= 0) return false;
    if (m_restoreVerified.isEmpty() || m_rec.hashes.isEmpty() || !m_rec.hashes.btih.isEmpty()) return false;
    if (!m_torrentId.isEmpty() || !m_pendingTorrentUrl.isEmpty() || !m_fallbackTorrent.isEmpty() || !m_repairPath.isEmpty()
        || !m_restorePromote.isEmpty())
        return false;
    const QString uri = m_rec.uri.trimmed();
    if (uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) || uri.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)
        || uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive))
        return false;
    if (!QFileInfo::exists(partPath())) return false;
    createPartStore();
    return true;
}

Download::ServeView Download::serveView() const
{
    ServeView v;
    if (hidden() || isFinished() || m_completing || m_promoting || m_rec.isBundle || m_rec.size <= 0 || m_rec.hashes.isEmpty()) return v;
    if (m_checkFirst) return v;   // [safe-1] nothing of it is served before its check after an unclean stop
    if (m_part) {
        // only units checked against trusted hashes: a provisional eD2k set (from a source nobody
        // vouches for) does not make data servable
        if (m_part->scheme() == PartStore::NoUnits) return v;
        if (m_part->scheme() == PartStore::Ed2kParts && m_ed2kProvisional) return v;
        v.verified = m_part->verified();
        if (v.verified.isEmpty() || m_part->extent() != m_rec.size) return v;
        v.hashes = m_rec.hashes;
        v.size = m_rec.size;
        v.name = m_rec.name;
        v.path = m_part->path();
        v.reader = m_part->verifiedReader();
        if (!m_ed2kProvisional && !m_ed2kParts.isEmpty() && !m_rec.hashes.ed2k.isEmpty()
            && m_ed2kParts.size() == hash::Ed2kHasher::dataPartCount(m_rec.size)) {
            QList<QByteArray> full = m_ed2kParts;
            if (full.size() != hash::Ed2kHasher::partCount(m_rec.size)) full << hash::Ed2kHasher::fileHashFromParts({});   // MD4 of nothing
            if (hash::Ed2kHasher::fileHashFromParts(full) == m_rec.hashes.ed2k) v.ed2kParts = full;
        }
        v.ok = true;
        return v;
    }
    if (m_torrent && m_torrent->hasMetadata()) {
        // libtorrent checked every piece it has against the torrent's piece hashes
        const TorrentSnapshot &sn = m_torrent->snap();
        int idx = m_rec.hashes.btFileIndex;
        if (idx < 0) {
            int real = 0;
            for (int i = 0; i < sn.files.size(); ++i)
                if (!m_torrent->isPadFile(i)) { idx = i; ++real; }
            if (real != 1) return v;
        }
        if (idx < 0 || idx >= sn.files.size() || sn.pieceLength <= 0) return v;
        const TorrentFile &f = sn.files.at(idx);
        if (f.size != m_rec.size || f.priority <= 0) return v;
        const qint64 pl = sn.pieceLength;
        const int p0 = int(f.offset / pl), p1 = int((f.offset + f.size - 1) / pl);
        for (int p = p0; p <= p1 && p < sn.have.size(); ++p) {
            if (!sn.have.testBit(p)) continue;
            const qint64 a = qMax<qint64>(0, qint64(p) * pl - f.offset), b = qMin<qint64>(f.size, qint64(p + 1) * pl - f.offset);
            if (b > a) v.verified.add(a, b);
        }
        if (v.verified.isEmpty()) return v;
        v.hashes = m_rec.hashes;
        v.size = f.size;
        v.name = m_rec.name;
        v.path = QDir(sn.savePath).filePath(f.path);
        v.btFile = idx;
        const QString path = v.path;
        const RangeSet ok = v.verified;   // a snapshot: pieces never stop being verified
        v.reader = [path, ok](qint64 off, qint64 len) -> QByteArray {
            if (len <= 0 || off < 0 || !ok.contains(off, off + len)) return {};
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly) || !file.seek(off)) return {};
            return file.read(qMin<qint64>(len, 16 << 20));
        };
        v.ok = true;
    }
    return v;
}

// [iss-12] see download.h (Rename...: a name another download uses or will use is refused)
bool Download::usesPath(const QString &absPath, bool caseSensitive) const
{
    if (m_removing || TransferState(m_rec.state) == TransferState::Cancelled) return false;
    auto key = [caseSensitive](const QString &p) {
        return names::sameNameKey(QDir::cleanPath(QDir::fromNativeSeparators(p)), caseSensitive);
    };
    const QString k = key(absPath);
    auto hit = [&](const QString &p) {
        if (p.isEmpty()) return false;
        const QString x = key(p);
        return x == k || x.startsWith(k + QLatin1Char('/'));   // the same, or inside a folder of that name
    };
    const QString dir = m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir;
    if (hit(m_rec.savePath)) return true;
    TorrentBackend *be = m_host->backend();
    const QString tid = !m_torrentId.isEmpty() ? m_torrentId : m_promoteTorrent;
    if (!tid.isEmpty() && be) {
        const TorrentSnapshot sn = be->snapshot(tid);
        if (!sn.id.isEmpty()) {
            const QString save = sn.savePath.isEmpty() ? dir : sn.savePath;
            if (hit(QDir(save).filePath(QStringLiteral(".") + tid + QStringLiteral(".parts")))) return true;   // libtorrent's part file
            if (!sn.hasMetadata) return hit(QDir(save).filePath(sn.name));
            for (const TorrentFile &f : sn.files)
                if (hit(QDir(save).filePath(QDir::fromNativeSeparators(f.path)))) return true;
            return false;
        }
    }
    if (!isFinished() && !m_torrent && m_torrentId.isEmpty())
        return hit(QDir(dir).filePath(safeFileName(m_rec.name)));   // where it goes when it is done
    return false;
}

// [iss-12] see download.h
QString Download::knownFile(qint64 *size) const
{
    if (m_removing || m_addingTorrent || TransferState(m_rec.state) == TransferState::Cancelled || m_rec.isBundle) return QString();
    const QString tid = !m_torrentId.isEmpty() ? m_torrentId : m_promoteTorrent;
    if (TorrentBackend *be = m_host->backend(); !tid.isEmpty() && be && !be->snapshot(tid).id.isEmpty())
        return QString();   // a torrent's file: the torrents count it
    if (size) *size = m_rec.size > 0 ? m_rec.size : -2;
    if (isFinished()) return QFileInfo(m_rec.savePath).isDir() ? QString() : m_rec.savePath;
    if (m_torrent || !m_torrentId.isEmpty()) return QString();
    const QString uri = m_rec.uri.trimmed();
    if (uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) || uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive)
        || !m_pendingTorrentUrl.isEmpty())
        return QString();   // a torrent's row that is not added yet: its names are decided when it is
    const QString dir = m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir;
    return QDir(dir).filePath(safeFileName(m_rec.name));   // where it goes when it is done
}

bool Download::ownsTorrent(const QString &id) const
{
    if (id.isEmpty()) return false;
    return m_torrentId == id || m_promoteTorrent == id
           || (m_rec.hashes.btih.size() == 20 && QString::fromLatin1(m_rec.hashes.btih.toHex()) == id);
}

QStringList Download::busyPaths() const
{
    // [ver-1] a finished file found damaged is not shared as a complete file (nor while it is repaired)
    const bool damagedNow = m_damaged || (m_verify.running && m_verify.finishedFile && m_verify.badUnits > 0);
    if (isFinished()) {
        // [frag-611] while a drop of its unwanted files runs, the shared pieces are written again into the wanted files
        // too (the same bytes, a new time): the library hashes them when it has ended, not in the middle
        QStringList dropping;
        if (m_torrent && m_torrent->hasMetadata() && m_torrent->snap().dropRunning) {
            const TorrentSnapshot &sn = m_torrent->snap();
            for (int i = 0; i < sn.files.size(); ++i)
                if (m_rec.wantedFiles.isEmpty() || m_rec.wantedFiles.contains(i)) dropping << QDir(sn.savePath).filePath(sn.files.at(i).path);
        }
        if (!damagedNow) return incompleteTorrentFiles() + m_disposing + dropping;   // [hot-603b] [after-files]
        QStringList out = incompleteTorrentFiles() + m_disposing;
        if (!m_rec.savePath.isEmpty()) out << m_rec.savePath;
        if (m_verify.torrent && m_torrent && m_torrent->hasMetadata()) {
            const TorrentSnapshot &sn = m_torrent->snap();
            for (const TorrentFile &f : sn.files) out << QDir(sn.savePath).filePath(f.path);
        }
        return out;
    }
    QStringList out;
    if (const QString mp = movePlace(); !mp.isEmpty()) out << mp;   // [net-611]
    if (!m_repairPath.isEmpty()) out << m_repairPath;   // [ver-1] also before its part store exists
    if (m_part) out << m_part->path();
    if (m_torrent || !m_torrentId.isEmpty() || !m_promoteTorrent.isEmpty()) {
        // [bundle-1] widened: the files it had complete stay shared, only the others are busy (not its whole folder)
        const bool kept = !m_widenKept.isEmpty() && m_torrent && m_torrent->hasMetadata();
        // [mine-612] its files are known: those, under the names decided, not its whole folder (a file of the user's in
        // it stays shared: one at a name of the torrent that got a free name, or any other). A file it does not want is
        // one of them: libtorrent writes the pieces it shares with wanted files into it. While the session holds its
        // names (the look, the question: existStage 1 or 2, and the backend says it holds them) nothing of it is
        // written and the files at its names are not its own: none. The stage alone is not enough: a record of the
        // engine lost at a power cut after the session had the names says 1 or 2 while the torrent downloads. The names
        // it decided are taken before the session's snapshot has them (the user's file is at the old name a moment
        // longer), and a rename of a file in it that runs, under its new name too
        const bool known = m_torrent && m_torrent->hasMetadata();
        if (known && (m_existStage == 1 || m_existStage == 2)) {
            TorrentBackend *be = m_host->backend();
            if (be && !m_torrentId.isEmpty() && be->namesWait(m_torrentId)) return out;
        }
        if (!m_rec.savePath.isEmpty() && !kept && !known) out << m_rec.savePath;
        if (known && m_renaming && !m_renameToAbs.isEmpty()) out << m_renameToAbs;
        if (known) {
            const TorrentSnapshot &sn = m_torrent->snap();
            for (int i = 0; i < sn.files.size(); ++i) {
                const TorrentFile &f = sn.files.at(i);
                if (kept && m_widenKept.contains(i) && f.size > 0 && f.done >= f.size) continue;
                const QString given = m_existStage == 3 ? m_existGiven.value(i) : QString();
                out << QDir(sn.savePath).filePath(given.isEmpty() ? f.path : given);
            }
        }
    }
    return out;
}

namespace {
// [hot-603b] complete by the torrent's own count: every byte of it checked (libtorrent's per file count, or every piece
// it touches in the have field); a file may have its whole length on the disk with holes in it
bool torrentFileComplete(const TorrentSnapshot &sn, const TorrentFile &f)
{
    if (f.size <= 0 || f.done >= f.size) return true;
    if (sn.pieceLength <= 0 || sn.numPieces <= 0 || sn.have.size() != sn.numPieces) return false;
    const qint64 a = f.offset / sn.pieceLength, b = (f.offset + f.size - 1) / sn.pieceLength;
    if (a < 0 || b >= sn.numPieces) return false;
    for (qint64 p = a; p <= b; ++p)
        if (!sn.have.testBit(int(p))) return false;
    return true;
}
} // namespace

QStringList Download::incompleteTorrentFiles() const
{
    if (!m_torrent && m_torrentId.isEmpty()) return {};
    if (m_existStage == 1 || m_existStage == 2) return {};   // [ask-612] held: nothing of it was written (the files there are not its)
    const bool finished = isFinished();
    // what the user asked for (the backend's priorities are not known while the torrent is out of the session)
    QSet<int> wanted(m_rec.wantedFiles.cbegin(), m_rec.wantedFiles.cend());
    if (wanted.isEmpty() && !m_rec.isBundle && m_rec.hashes.btFileIndex >= 0) wanted.insert(m_rec.hashes.btFileIndex);
    const bool all = wanted.isEmpty();
    if (finished && all) return {};   // every file wanted and the torrent finished: every file is complete
    TorrentSnapshot copy;
    const TorrentSnapshot *sn = nullptr;
    if (m_torrent && m_torrent->hasMetadata()) {
        sn = &m_torrent->snap();
    } else if (TorrentBackend *be = m_host->backend(); be && !m_torrentId.isEmpty()) {
        copy = be->snapshot(m_torrentId);   // shared data: no copy of its files
        if (!copy.id.isEmpty() && copy.hasMetadata) sn = &copy;
    }
    if (sn) {
        size_t names = 0;   // [ask-612] the names of its files (new names given, a rename): a list of the old ones is no use
        for (const TorrentFile &f : sn->files) names = qHashMulti(names, f.path);
        const size_t key = qHashMulti(1, sn->files.size(), sn->have.count(true), sn->numPieces, sn->savePath, finished,
                                      qHashRange(m_rec.wantedFiles.cbegin(), m_rec.wantedFiles.cend()), names);
        if (key == m_incompleteKey) return m_incomplete;
        QStringList out;
        const QDir dir(sn->savePath);
        for (int i = 0; i < sn->files.size(); ++i) {
            const TorrentFile &f = sn->files.at(i);
            if (f.size <= 0 || padPath(QDir::fromNativeSeparators(f.path)) || (m_torrent && m_torrent->isPadFile(i))) continue;
            if (finished && (all || wanted.contains(i))) continue;   // finished: its wanted files are complete
            if (!torrentFileComplete(*sn, f)) out << QDir::cleanPath(dir.filePath(QDir::fromNativeSeparators(f.path)));
        }
        m_incompleteKey = key;
        m_incomplete = out;
        return out;
    }
    // the torrent's state is not known (yet): the record's files, every one that was not wanted (and while it runs, all)
    const size_t key = qHashMulti(2, m_rec.files.size(), m_rec.savePath, finished, qHashRange(m_rec.wantedFiles.cbegin(), m_rec.wantedFiles.cend()));
    if (key == m_incompleteKey) return m_incomplete;
    QStringList out;
    if (m_rec.isBundle && !m_rec.savePath.isEmpty()) {
        const QFileInfo top(m_rec.savePath);
        bool fits = !m_rec.files.isEmpty();
        for (const BundleFile &b : m_rec.files)
            if (QDir::fromNativeSeparators(b.path).section(QLatin1Char('/'), 0, 0) != top.fileName()) fits = false;   // libtorrent's paths have '\\' on Windows
        if (!fits) {
            out << m_rec.savePath;   // the files cannot be placed: its whole folder
        } else {
            const QDir dir(top.absolutePath());
            for (const BundleFile &b : m_rec.files)
                if (b.size > 0 && !padPath(QDir::fromNativeSeparators(b.path)) && !(finished && (all || wanted.contains(b.index))))
                    out << QDir::cleanPath(dir.filePath(QDir::fromNativeSeparators(b.path)));
        }
    }
    m_incompleteKey = key;
    m_incomplete = out;
    return out;
}

// [net-611] by the pieces of the torrent's snapshot: each piece the file touches gives its part of the file to `have` or
// to `missing` (neighbours joined)
QHash<QString, engine::FileGaps> Download::incompleteTorrentGaps() const
{
    QHash<QString, engine::FileGaps> out;
    TorrentSnapshot copy;
    const TorrentSnapshot *sn = nullptr;
    if (m_torrent && m_torrent->hasMetadata()) {
        sn = &m_torrent->snap();
    } else if (TorrentBackend *be = m_host->backend(); be && !m_torrentId.isEmpty()) {
        copy = be->snapshot(m_torrentId);
        if (!copy.id.isEmpty() && copy.hasMetadata) sn = &copy;
    }
    if (!sn || sn->pieceLength <= 0 || sn->numPieces <= 0 || sn->have.size() != sn->numPieces) return out;
    const QSet<QString> wanted = [this] {
        const QStringList l = incompleteTorrentFiles();
        return QSet<QString>(l.cbegin(), l.cend());
    }();
    const QDir dir(sn->savePath);
    const auto add = [](engine::ByteRanges &r, qint64 off, qint64 len) {
        if (!r.isEmpty() && r.last().first + r.last().second == off) r.last().second += len;
        else r << qMakePair(off, len);
    };
    for (const TorrentFile &f : sn->files) {
        if (f.size <= 0) continue;
        const QString path = QDir::cleanPath(dir.filePath(QDir::fromNativeSeparators(f.path)));
        if (!wanted.contains(path)) continue;
        engine::FileGaps g;
        g.known = true;
        const qint64 a = f.offset / sn->pieceLength, b = (f.offset + f.size - 1) / sn->pieceLength;
        if (a < 0 || b >= sn->numPieces) continue;
        for (qint64 p = a; p <= b; ++p) {
            const qint64 from = qMax(p * sn->pieceLength, f.offset), to = qMin((p + 1) * sn->pieceLength, f.offset + f.size);
            if (to > from) add(sn->have.testBit(int(p)) ? g.have : g.missing, from - f.offset, to - from);
        }
        out.insert(path, g);
    }
    return out;
}

QList<int> Download::unwantedFiles(bool complete) const
{
    TorrentBackend *be = m_host->backend();
    if (!isFinished() || !be || m_torrentId.isEmpty() || !m_ownKnown || m_rec.wantedFiles.isEmpty() || m_rec.wantedFiles.contains(-1)) return {};
    if (!m_dropFresh && m_leftovers.isEmpty()) return {};   // a later start: only files recorded as OctoMX wrote them
    const TorrentSnapshot sn = be->snapshot(m_torrentId);   // [after2] the backend's newest, not the store's copy of it
    if (sn.id.isEmpty() || !sn.hasMetadata || !sn.finished || !sn.seededPath.isEmpty() || sn.savePath.isEmpty()) return {};
    QList<int> out;
    for (int i = 0; i < sn.files.size(); ++i)
        if (whyLeftoverStays(sn, i, complete).isEmpty()) out << i;
    return out;
}

// [frag-611] the unticked files of a torrent that downloads that may go now: the same rules as at the completion, with the
// files as libtorrent closes them (the backend's content check decides by their bytes); none that is complete
QList<int> Download::runningDropFiles(const TorrentSnapshot &sn)
{
    if (!m_host->tuning().dropUnwanted || !m_host->tuning().dropWhileRunning || !m_ownKnown || m_rec.wantedFiles.isEmpty()
        || m_rec.wantedFiles.contains(-1))
        return {};
    if (sn.id.isEmpty() || !sn.hasMetadata || sn.finished || !sn.seededPath.isEmpty() || sn.savePath.isEmpty()) return {};
    if (hidden() || streamRestricts() || m_completing || m_removing || m_verify.running || !m_movingTo.isEmpty() || isRenaming()) return {};
    const bool fresh = std::exchange(m_dropFresh, true);   // as libtorrent closes them (the content check decides)
    QList<int> out;
    for (int i = 0; i < sn.files.size(); ++i)
        if (whyLeftoverStays(sn, i, false).isEmpty()) out << i;
    if (out.isEmpty()) m_dropFresh = fresh;
    return out;
}

// [after-files] the rules a file of the torrent must meet to be deleted (docs/status/after-files.md): (a) this download made
// it (the ownership record taken when the metadata came, not its name), (b) not complete by the torrent's own count
// unless the user asked for complete ones too, (c) its size and time are still what OctoMX last saw written (a later
// start; this session takes it as it is when libtorrent closed it), (d) no other download claims it and the library
// does not list it, (e) no link on the way below the save folder, strictly below it, a plain file not larger than the
// torrent's file. Anything not known: it stays (an incomplete one stays withheld from sharing, [hot-603b])
QString Download::whyLeftoverStays(const TorrentSnapshot &sn, int i, bool complete) const
{
    if (i < 0 || i >= sn.files.size()) return QStringLiteral("not a file of the torrent");
    const TorrentFile &f = sn.files.at(i);
    if (!m_ownKnown) return QStringLiteral("not known which files this download made");
    if (!m_everKnown) return QStringLiteral("not known which files this download wanted");                  // [after2]
    if (!m_everAll && !m_everWanted.contains(i)) return QStringLiteral("never wanted by this download");
    if (m_rec.wantedFiles.isEmpty() || m_rec.wantedFiles.contains(i)) return QStringLiteral("wanted");
    const QString key = QDir::fromNativeSeparators(f.path);   // libtorrent's paths have '\\' on Windows
    if (padPath(key) || (m_torrent && m_torrent->isPadFile(i))) return QStringLiteral("a pad file");
    if (m_preexisting.contains(f.path) || m_preexisting.contains(key)) return QStringLiteral("on the disk before this download");   // (a)
    if (!complete && torrentFileComplete(sn, f)) return QStringLiteral("complete");                   // (b)
    const QString save = QDir::cleanPath(sn.savePath);
    const QString path = QDir::cleanPath(QDir(save).filePath(f.path));
    const QString rel = QDir(save).relativeFilePath(path);
    if (save.isEmpty() || rel.isEmpty() || rel == QLatin1String(".") || rel.startsWith(QLatin1String("..")) || QDir::isAbsolutePath(rel))
        return QStringLiteral("not below its save folder");
    for (QString p = path; p.size() > save.size(); p = QFileInfo(p).absolutePath()) {                   // (e)
        const QFileInfo c(p);
        if (c.isSymLink() || c.isJunction() || c.isShortcut()) return QStringLiteral("a link on the way");
    }
    const QFileInfo fi(path);
    if (!fi.isFile()) return QStringLiteral("not a file");
    if (fi.size() > f.size) return QStringLiteral("larger than the torrent's file");
    if (f.size <= 0) return QStringLiteral("an empty file of the torrent");
    if (complete && torrentFileComplete(sn, f)) {   // [after2] the tick box: as the window showed it, the torrent's size
        const auto sh = m_dropShown.constFind(i);
        if (sh == m_dropShown.cend() || fi.size() != f.size || sh->first != fi.size()
            || sh->second != fi.lastModified(QTimeZone::UTC).toMSecsSinceEpoch())
            return QStringLiteral("not as the window showed it");
    }
    if (m_host->pathUsedByOther(this, path)) return QStringLiteral("another download uses it");        // (d)
    if (Library *lib = m_host->library(); lib && !complete) {
        for (const SharedFile &s : lib->files(fi.absolutePath()))
            if (QDir::cleanPath(s.path) == path) return QStringLiteral("the library lists it");
    }
    if (!m_dropFresh) {                                                                                  // (c)
        const auto it = m_leftovers.constFind(key);
        if (it == m_leftovers.cend()) return QStringLiteral("not recorded as OctoMX wrote it");
        if (it->size != fi.size() || it->mtimeMs != fi.lastModified(QTimeZone::UTC).toMSecsSinceEpoch())
            return QStringLiteral("changed since OctoMX wrote it");
    }
    return {};
}

void Download::noteEverWanted(const QList<int> &wish)
{
    if (wish == QList<int>{-1}) return;
    const bool before = m_everAll;
    const qsizetype n = m_everWanted.size();
    if (wish.isEmpty()) m_everAll = true;
    for (int i : wish)
        if (i >= 0) m_everWanted.insert(i);
    if (m_everAll != before || m_everWanted.size() != n) persist(true);   // stored before libtorrent can write
}

QHash<int, QPair<qint64, qint64>> Download::unwantedFileStamps() const
{
    QHash<int, QPair<qint64, qint64>> out;
    TorrentBackend *be = m_host->backend();
    if (!be || m_torrentId.isEmpty()) return out;
    const TorrentSnapshot sn = m_torrent && m_torrent->hasMetadata() ? m_torrent->snap() : be->snapshot(m_torrentId);
    for (int i = 0; i < sn.files.size(); ++i) {
        if (m_rec.wantedFiles.isEmpty() || m_rec.wantedFiles.contains(i)) continue;
        const QFileInfo fi(QDir(sn.savePath).filePath(sn.files.at(i).path));
        if (fi.isFile()) out.insert(i, {fi.size(), fi.lastModified(QTimeZone::UTC).toMSecsSinceEpoch()});
    }
    return out;
}

void Download::askDropComplete(const QHash<int, QPair<qint64, qint64>> &shown)
{
    m_dropShown = shown;
    m_dropFresh = true;   // the user asked now (what goes is decided by its content, [after2])
    if (isFinished() && dropUnwantedFiles(true)) return;
    // [drop-612] not finished, or a drop is open (not answered, or its files are being deleted): asked when it ends
    // (lookForUnwanted from tick). Before, an ask while a drop was open was lost
    m_dropComplete = true;
    m_dropLooked = false;
}

// [after2] One look for the files of the torrent that may go, when its backend says "finished". At the completion that is
// often a moment late (the engine counts the pieces itself): looked at again (tick) until it does, or nothing ever went.
// Files that stay are named with their reason in the log
void Download::lookForUnwanted()
{
    TorrentBackend *be = m_host->backend();
    const TorrentSnapshot sn = be ? be->snapshot(m_torrentId) : TorrentSnapshot();
    if (!m_rec.wantedFiles.isEmpty() && m_ownKnown) {
        if (sn.id.isEmpty() || !sn.hasMetadata || !sn.finished) return;
        if (m_dropLate > 0) {   // tests: "finished" comes this many looks later
            --m_dropLate;
            return;
        }
    }
    // [frag-611] a drop asked before the end is not answered yet, or its files are being deleted: what is left is looked at
    // after it (tick asks again every 5 s). Taken for looked at here, files unticked since would stay for good
    if (m_dropAskedMs > 0 || !m_disposing.isEmpty()) return;
    m_dropLooked = true;
    const bool complete = std::exchange(m_dropComplete, false);
    if (dropUnwantedFiles(complete) || !m_dropFresh || m_rec.wantedFiles.isEmpty()) return;
    QMap<QString, int> stay;
    for (int i = 0; i < sn.files.size(); ++i)
        if (!m_rec.wantedFiles.contains(i) && QFileInfo(QDir(sn.savePath).filePath(sn.files.at(i).path)).isFile()) {
            const QString why = whyLeftoverStays(sn, i, complete);
            stay[why.isEmpty() ? QStringLiteral("not asked for now") : why] += 1;
        }
    for (auto it = stay.cbegin(); it != stay.cend(); ++it)
        qCInfo(lcEngine) << m_rec.id << "unwanted files stay:" << it.value() << "(" << it.key() << ")";
}

bool Download::dropUnwantedFiles(bool complete)
{
    if (!m_host->tuning().dropUnwanted || m_dropAskedMs > 0 || !m_disposing.isEmpty()) return false;
    const QList<int> files = unwantedFiles(complete);
    if (files.isEmpty()) return false;
    qCInfo(lcEngine) << m_rec.id << "unwanted files of its torrent go from the disk:" << files.size() << (complete ? "(complete ones too)" : "");
    m_dropWithComplete = complete;
    dropAsked(m_host->backend(), files);
    return true;
}

// [drop-616] The answer to this ask is a snapshot with a newer dropSerial than any the backend has shown before it (a new
// serial is made only for an answer). The serial of before is noted now: a row without a store (finished in an earlier
// session) looks at the snapshots only while it waits for an answer, and the backend's snapshot of an idle seed is renewed
// only when something changes. Before, the first look after the ask could find that snapshot of before, the answer of an
// older drop with nothing running, and take it for "nothing now": the release that followed was never looked at, the
// files stayed without a word and the drop stayed open in the backend until a restart
void Download::dropAsked(TorrentBackend *be, const QList<int> &files)
{
    m_dropSerialSeen = qMax(m_dropSerialSeen, be->snapshot(m_torrentId).dropSerial);
    if (m_torrent) m_dropSerialSeen = qMax(m_dropSerialSeen, m_torrent->snap().dropSerial);
    m_dropAskedMs = qMax<qint64>(1, nowMs());
    be->dropFiles(m_torrentId, files);
}

// [after-files] libtorrent has closed the files: each is looked at again by the rules, the ones that may go are recorded
// (size and time, stored with the row before anything is deleted) and given to the engine's disposer, for good; the
// rest stays. Then the backend checks the torrent and writes the shared pieces again
void Download::dropReleased(const TorrentSnapshot &sn)
{
    m_dropAskedMs = 0;
    TorrentBackend *be = m_host->backend();
    if (!be) return;
    const QString save = QDir::cleanPath(sn.savePath);
    QStringList paths;
    engine::Stamps stamps;
    QHash<QString, engine::ContentRule> contents;   // [after2]
    QMap<QString, int> stay;
    for (int i : sn.dropReleased) {
        const QString why = whyLeftoverStays(sn, i, m_dropWithComplete);
        if (!why.isEmpty()) {
            stay[why] += 1;
            continue;
        }
        const TorrentFile &f = sn.files.at(i);
        QString path = QDir::cleanPath(QDir(save).filePath(f.path));
        // [frag-611] set aside by a drop while it ran and its name taken meanwhile: decided where it is (the file at its
        // name is somebody else's, never touched)
        for (const TorrentFileContent &c : sn.dropContent)
            if (c.index == i && !c.at.isEmpty() && QFileInfo(c.at).absolutePath() == QFileInfo(path).absolutePath()) path = QDir::cleanPath(c.at);
        if (m_dropFresh) {
            const QFileInfo fi(path);
            m_leftovers.insert(QDir::fromNativeSeparators(f.path), Leftover{fi.size(), fi.lastModified(QTimeZone::UTC).toMSecsSinceEpoch()});
        }
        // [after2] what libtorrent holds of it; its identity now; nothing known: it stays
        engine::ContentRule rule;
        rule.maxSize = f.size;
        rule.emptyOk = f.size > 0;
        bool known = false;
        for (const TorrentFileContent &c : sn.dropContent)
            if (c.index == i && c.known) {
                known = true;
                for (const TorrentContentPart &cp : c.parts)
                    rule.parts << engine::ContentPart{cp.offset, cp.length, cp.sha1, cp.bytes, cp.written};
                // [frag-611] the identity libtorrent's file had when it was first seen (none: the blocks count for nothing)
                rule.origin = mx::FileIdentity::fromVariant(c.origin);
            }
        if (!known || !engine::takeIdentity(path, &rule)) {
            stay[QStringLiteral("what libtorrent holds of it is not known")] += 1;
            continue;
        }
        paths << path;
        stamps.insert(path, engine::stampOf(path));
        contents.insert(path, rule);
    }
    for (auto it = stay.cbegin(); it != stay.cend(); ++it)
        qCInfo(lcEngine) << m_rec.id << "unwanted files stay:" << it.value() << "(" << it.key() << ")";
    if (paths.isEmpty() || m_host->tuning().dropHold) {
        if (!paths.isEmpty()) persist(true);
        be->dropFilesDone(m_torrentId, false);
        return;
    }
    persist(true);   // the record first: a stop before the delete finds them at the next start as written
    // the folders of the torrent that hold nothing then (strictly below the save folder; the top folder only when this
    // download made it), longest first
    QSet<QString> dirs;
    for (const QString &p : std::as_const(paths))
        for (QString d = QFileInfo(p).absolutePath(); d.startsWith(save + QLatin1Char('/')); d = QFileInfo(d).absolutePath())
            if (!(m_topExisted && QFileInfo(d).absolutePath() == save)) dirs.insert(d);
    QStringList prune(dirs.cbegin(), dirs.cend());
    std::sort(prune.begin(), prune.end(), [](const QString &a, const QString &b) { return a.size() != b.size() ? a.size() > b.size() : a < b; });
    engine::DisposeJob job;
    job.id = m_rec.id;
    job.name = m_rec.name;
    job.paths = paths;
    job.pruneDirs = prune;
    job.content = contents;   // [after2] each goes only by what it holds, deleted through the descriptors
    job.stamps = stamps;   // looked at once more right before: only what is still as it was, below the save folder, no
    job.save = save;       // link on the way and not another download's (the engine adds the claims)
    m_disposing = paths;
    QPointer<Download> self(this);
    m_host->disposeFiles(job, [self, save, n = int(paths.size())](const engine::DisposeDone &d) {
        if (!self) return;
        int gone = 0;
        for (const QString &p : self->m_disposing)
            if (!QFileInfo::exists(p)) {
                ++gone;
                self->m_leftovers.remove(QDir(save).relativeFilePath(p));
            }
        qCInfo(lcEngine) << self->m_rec.id << "unwanted files removed for good:" << gone << "of" << n << "empty folders removed:" << d.pruned.size();
        for (const QString &e : d.result.errors) qCWarning(lcEngine) << self->m_rec.id << "unwanted file not removed:" << userText(e);
        QMap<QString, int> why;   // [after2] what stayed by the content rule, and why
        for (const QString &w : d.keptWhy) why[w] += 1;
        for (auto it = why.cbegin(); it != why.cend(); ++it)
            qCInfo(lcEngine) << self->m_rec.id << "unwanted files stay (content):" << it.value() << "(" << it.key() << ")";
        self->m_disposing.clear();
        self->persist(true);
        if (TorrentBackend *b = self->m_host->backend()) b->dropFilesDone(self->m_torrentId, gone > 0);
    });
}

// [hash-1]
bool Download::checksDisk() const
{
    if (m_verify.running) return true;
    if (isFinished()) return false;
    if (m_active && m_torrent && m_torrent->snap().state == TransferState::Verifying) return true;
    return finishing() == Finishing::FinalCheck || finishing() == Finishing::Moving;
}

// ============================================================================ [ver-1] Verify File

namespace {
QString quotedName(const QString &n) { return QStringLiteral("'%1'").arg(n); }
bool anyChecksum(const FileHashes &h)
{
    return !h.ed2k.isEmpty() || !h.sha1.isEmpty() || !h.sha256.isEmpty() || !h.md5.isEmpty() || !h.tth.isEmpty() || !h.aich.isEmpty()
           || !h.blake3.isEmpty();
}
} // namespace

// A download whose data is a torrent's (not a part file): the backend checks it
static bool torrentData(bool hasTorrentStore, bool hasPart, const QString &partPath, const QString &torrentId)
{
    return hasTorrentStore || (!hasPart && partPath.isEmpty() && !torrentId.isEmpty());
}

bool Download::canVerify(QString *why) const
{
    auto no = [why](const QString &t) {
        if (why) *why = t;
        return false;
    };
    const TransferState st = TransferState(m_rec.state);
    if (streamRestricts())   // [str-1]
        return no(MX_TR("It is a stream: its blocks are checked as they arrive, and its cache is deleted when the stream ends."));
    if (m_verify.running) return no(MX_TR("It is being verified now."));
    if (m_verifyWanted) return no(MX_TR("It waits to be verified: a few files are checked at a time."));   // [iss-11]
    if (m_restartPending) return no(MX_TR("It is starting again from zero now."));
    if (isRenaming()) return no(MX_TR("It is being renamed now; verify it in a moment."));   // [iss-12]
    if (st == TransferState::Cancelled) return no(MX_TR("It was cancelled."));
    if (m_completing) return no(MX_TR("It is being finished now; try again in a moment."));
    if (m_promoting) return no(MX_TR("A torrent is taking it over now; try again in a moment."));
    if (!m_movingTo.isEmpty()) return no(MX_TR("Its files are being moved now; try again in a moment."));
    if (m_repairWhole && m_awaitSetsUntil) return no(MX_TR("It is damaged and waits for block hashes from the networks to find the damage."));
    if (torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId)) {
        TorrentBackend *be = m_host->backend();
        if (!be || !be->torrents().contains(m_torrentId)) {
            // [iss-5] the data is on disk: checked without the session, or with the torrent taken back paused
            if (be && isFinished()) {
                if (wholeFileCheckable() || !keptTorrentFile().isEmpty()) return true;
                return no(MX_TR("The torrent is no longer in the BitTorrent session, its .torrent file is not on this computer and no "
                                         "checksum of the whole file is known; Restart Download fetches it again."));
            }
            return no(MX_TR("The torrent is no longer in the BitTorrent session; Restart Download fetches it again."));
        }
        const TorrentSnapshot sn = m_torrent ? m_torrent->snap() : be->snapshot(m_torrentId);
        if (!sn.hasMetadata) return no(MX_TR("Its file list (with the piece hashes) has not arrived yet."));
        if (sn.state == TransferState::Verifying) return no(MX_TR("BitTorrent is checking it now."));
        return true;
    }
    if (isFinished()) {
        if (m_rec.savePath.isEmpty()) return no(MX_TR("Where its file is, is not known."));
        return true;
    }
    if (!m_pendingTorrentUrl.isEmpty()) return no(MX_TR("Nothing of it has been received yet."));
    const qint64 held = m_part ? m_part->heldBytes() : m_restoreHeld.total();
    if (held <= 0) return no(MX_TR("Nothing of it has been received yet."));
    return true;
}

void Download::setVerifyNote(const TypedText &text, bool sticky)
{
    m_verifyNote = text;
    m_verifyNoteUntilMs = sticky ? 0 : nowMs() + 20000;
}

TypedText Download::verifyStatusText() const
{
    if (m_verify.total <= 0) return MX_TT("Verifying...");
    const int pct = int(qBound<qint64>(0, m_verify.done * 100 / m_verify.total, qint64(100)));
    if (m_verify.badUnits > 0)   // [lang-1] review 2: one text
        return MX_TT("Verifying %1%... (%2)").num(pct)   // [plural-1] the participle follows the count
            .arg(m_verify.unitWord == MX_TR("block") ? MX_TN("%n block damaged so far", "%n blocks damaged so far", m_verify.badUnits)
                                                     : MX_TN("%n part damaged so far", "%n parts damaged so far", m_verify.badUnits));
    return MX_TT("Verifying %1%...").num(pct);
}

bool Download::requestVerify()
{
    QString why;
    if (!canVerify(&why)) return false;
    m_verifyWanted = true;
    qCInfo(lcEngine) << m_rec.id << "Verify File: waits for its turn";
    persist(true);
    markDirty(true);
    return true;
}

bool Download::startVerify()
{
    QString why;
    const bool wanted = m_verifyWanted;
    if (wanted && (m_completing || m_promoting || !m_movingTo.isEmpty())) return false;   // busy for a moment: it keeps its place
    m_verifyWanted = false;   // [iss-11] its turn: canVerify() answers as for a direct request
    if (!canVerify(&why)) {
        if (wanted) {
            // its turn came, but it cannot be checked now (finishing, gone, ...): the user is told why
            qCInfo(lcEngine).noquote() << m_rec.id << "Verify File: not now:" << why;
            persist(true);
            m_host->notice(this, QStringLiteral("%1 was not verified: %2").arg(quotedName(m_rec.name), why));
            markDirty(true);
        }
        return false;
    }
    m_verify = VerifyRun();
    m_verify.startedMs = nowMs();
    m_verifyNote.clear();
    m_verifyNoteUntilMs = 0;
    const QString n = quotedName(m_rec.name);
    auto answer = [this](const QString &notice, const QString &status) {
        // nothing is changed: the answer only; [safe-1] the check after an unclean stop ends here too
        const bool firstRun = m_checkFirstRun;
        m_checkFirstRun = false;
        if (firstRun) {
            setCheckFirst(false);
            qCInfo(lcEngine).noquote() << m_rec.id << checkFirstWhy() << valuesMarked(m_rec, m_partPath, notice);
            persist(true);
            m_host->finished(this);
            markDirty(true);
            return true;
        }
        if (isFinished() && !status.isEmpty()) setState(TransferState(m_rec.state), TypedText::untyped(status));
        else if (!isFinished()) {
            setVerifyNote(TypedText::untyped(status), m_userPaused);
            updateStatus();
        }
        persist(true);
        m_host->notice(this, notice);
        markDirty(true);
        return true;
    };
    if (torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId)) {
        TorrentBackend *be = m_host->backend();
        if (be && be->torrents().contains(m_torrentId)) return startTorrentVerify();
        // [iss-5] it left the session: the checksums of the whole file judge it, else the torrent comes back paused
        if (!wholeFileCheckable()) return startReaddedVerify();
        qCInfo(lcEngine) << m_rec.id << "Verify File: the torrent is no longer in the BitTorrent session; the whole file is checked";
    }
    if (isFinished()) {
        const QString path = m_rec.savePath;
        const QFileInfo fi(path);
        if (m_noChecksum || (!anyChecksum(m_rec.hashes) && m_ed2kParts.isEmpty() && m_tthLeaves.isEmpty()))
            return answer(MX_TR("%1 cannot be verified: no checksum is known for this file.").arg(n),
                          MX_TR("%1, cannot be verified: no checksum known").arg(transferStateText(TransferState::Completed)));
        if (!fi.exists() || !fi.isFile())
            return answer(MX_TR("Cannot verify %1: the finished file is no longer at %2 (moved, renamed or deleted). Nothing was "
                                         "changed; Restart Download fetches it again.").arg(n, QDir::toNativeSeparators(path)),
                          MX_TR("%1, but the file is gone: Restart Download fetches it again").arg(transferStateText(TransferState::Completed)));
        if (m_rec.size > 0 && fi.size() != m_rec.size)
            return answer(MX_TR("Cannot verify %1: the file at %2 was changed (it has %3, the download %4). Nothing was changed; "
                                         "Restart Download fetches it again.")
                              .arg(n, QDir::toNativeSeparators(path), humanBytes(fi.size()), humanBytes(m_rec.size)),
                          MX_TR("%1, but the file was changed: Restart Download fetches it again").arg(transferStateText(TransferState::Completed)));
        m_verify.running = true;
        m_verify.finishedFile = true;
        qCInfo(lcEngine) << m_rec.id << "Verify File: the finished file" << userText(path);
        beginFileCheck();
        markDirty(true);
        return true;
    }
    if (!anyChecksum(m_rec.hashes) && m_ed2kParts.isEmpty() && m_tthLeaves.isEmpty())
        return answer(MX_TR("%1 cannot be verified: no checksum is known for this file.").arg(n),
                      MX_TR("cannot be verified: no checksum known"));
    m_verify.running = true;
    m_verify.resumeAfter = m_active;
    qCInfo(lcEngine) << m_rec.id << "Verify File: the partial file" << (m_active ? "(running: stops fetching for the check)" : "");
    if (m_active) deactivate();
    if (!m_part) createPartStore();
    m_part->afterWrites([this] {
        if (m_verify.running && !m_verifyJob) beginPartCheck();
    });
    markDirty(true);
    return true;
}

// the block hashes of a finished file, the finest trusted ones
QList<VerifyJob::Block> Download::verifyBlocks(QString *unitWord) const
{
    QList<VerifyJob::Block> out;
    const qint64 size = m_rec.size;
    if (size <= 0) return out;
    bool ed2kOk = !m_ed2kParts.isEmpty() && m_ed2kParts.size() == hash::Ed2kHasher::dataPartCount(size);
    if (ed2kOk && !m_rec.hashes.ed2k.isEmpty()) {
        QList<QByteArray> full = m_ed2kParts;
        if (full.size() != hash::Ed2kHasher::partCount(size)) full << hash::Ed2kHasher::fileHashFromParts({});
        ed2kOk = hash::Ed2kHasher::fileHashFromParts(full) == m_rec.hashes.ed2k
                 || hash::Ed2kHasher::fileHashFromParts(m_ed2kParts) == m_rec.hashes.ed2k;
    } else if (ed2kOk && m_ed2kProvisional) {
        ed2kOk = false;   // a set nobody vouches for does not judge the user's file
    }
    const bool tthOk = !m_tthLeaves.isEmpty() && m_tthUnit > 0 && !m_rec.hashes.tth.isEmpty()
                       && m_tthLeaves.size() == qMax<qint64>(1, (size + m_tthUnit - 1) / m_tthUnit)
                       && hash::TigerTree::rootFromLevel(m_tthLeaves) == m_rec.hashes.tth;
    const bool single = !m_rec.hashes.ed2k.isEmpty() && size < PartStore::Ed2kPart;
    if (tthOk && (!ed2kOk || m_tthUnit < PartStore::Ed2kPart)) {
        *unitWord = MX_TR("block");
        for (int i = 0; i < m_tthLeaves.size(); ++i) {
            VerifyJob::Block b;
            b.start = qint64(i) * m_tthUnit;
            b.end = qMin(size, b.start + m_tthUnit);
            b.expect = m_tthLeaves.at(i);
            b.kind = VerifyJob::Tiger;
            out << b;
        }
    } else if (ed2kOk) {
        *unitWord = MX_TR("part");
        for (int i = 0; i < m_ed2kParts.size(); ++i) {
            VerifyJob::Block b;
            b.start = qint64(i) * PartStore::Ed2kPart;
            b.end = qMin(size, b.start + PartStore::Ed2kPart);
            b.expect = m_ed2kParts.at(i);
            b.kind = VerifyJob::Md4;
            if (b.end > b.start) out << b;
        }
    } else if (single) {
        *unitWord = MX_TR("part");
        VerifyJob::Block b;
        b.start = 0;
        b.end = size;
        b.expect = m_rec.hashes.ed2k;
        b.kind = VerifyJob::Md4;
        out << b;
    }
    return out;
}

void Download::beginFileCheck()
{
    QString word;
    const QList<VerifyJob::Block> blocks = verifyBlocks(&word);
    m_verifyJob = std::make_unique<VerifyJob>(m_host->pool(), m_rec.savePath);
    if (Library *lib = m_host->library()) m_verifyJob->setGate(lib->hashGate());   // [hash-612] what the disk allows
    connect(m_verifyJob.get(), &VerifyJob::blockChecked, this, &Download::onVerifyBlock);
    connect(m_verifyJob.get(), &VerifyJob::wholeChecked, this, &Download::onVerifyWhole);
    connect(m_verifyJob.get(), &VerifyJob::finished, this, &Download::onVerifyFinished);
    connect(m_verifyJob.get(), &VerifyJob::progress, this, [this](qint64 done, qint64) {
        m_verify.done = done;
        markDirty();
    });
    if (!blocks.isEmpty()) {
        m_verify.unitWord = word;
        for (const VerifyJob::Block &b : blocks) m_verify.total += b.end - b.start;
        m_verifyJob->checkBlocks(blocks, m_host->tuning().verifyBlockPauseMs);
    } else {
        m_verify.whole = true;
        m_verify.total = m_rec.size;
        m_verifyJob->checkWhole(m_rec.hashes, PartStore::keptBlockUnit(m_rec.size));
    }
}

void Download::beginPartCheck()
{
    if (!m_part) return;
    const QString n = quotedName(m_rec.name);
    if (m_part->scheme() == PartStore::NoUnits || (m_part->scheme() == PartStore::Ed2kParts && m_ed2kProvisional)) {
        const QString what = m_part->scheme() == PartStore::NoUnits ? MX_TR("only a checksum of the whole file is known")
                                                                    : MX_TR("only a block hash set nobody vouches for is known");
        endVerify(MX_TR("%1 cannot be verified yet: %2, and the whole file is checked when it is complete.").arg(n, programText(what)),
                  MX_TR("cannot be verified before it is complete"));
        return;
    }
    QList<VerifyJob::Block> blocks;
    const QList<Range> units = m_part->completeUnits();
    const VerifyJob::Kind kind = m_part->scheme() == PartStore::Ed2kParts ? VerifyJob::Md4 : VerifyJob::Tiger;
    for (const Range &u : units) {
        VerifyJob::Block b;
        b.start = u.first;
        b.end = u.second;
        b.expect = m_part->unitHash(u.first);
        b.kind = kind;
        blocks << b;
    }
    // units with some bytes but not all: they cannot be checked (they keep their bytes)
    const RangeSet held = m_part->held();
    for (qint64 pos = 0; pos < m_part->size(); pos += m_part->unitSize()) {
        const Range u = m_part->unitAt(pos);
        if (u.second <= u.first) break;
        if (held.intersects(u.first, u.second) && !held.contains(u.first, u.second)) ++m_verify.partialUnits;
    }
    m_verify.unitWord = m_part->scheme() == PartStore::Ed2kParts ? MX_TR("part") : MX_TR("block");
    if (blocks.isEmpty()) {
        endVerify(MX_TR("Nothing of %1 can be checked yet: no %2 has arrived completely (a %2 is checked once all of it is there).")
                      .arg(n, programText(m_verify.unitWord)),
                  MX_TR("nothing complete to check yet"));
        return;
    }
    for (const VerifyJob::Block &b : std::as_const(blocks)) m_verify.total += b.end - b.start;
    m_verifyJob = std::make_unique<VerifyJob>(m_host->pool(), m_part->path());
    connect(m_verifyJob.get(), &VerifyJob::blockChecked, this, &Download::onVerifyBlock);
    connect(m_verifyJob.get(), &VerifyJob::finished, this, &Download::onVerifyFinished);
    connect(m_verifyJob.get(), &VerifyJob::progress, this, [this](qint64 done, qint64) {
        m_verify.done = done;
        markDirty();
    });
    m_verifyJob->checkBlocks(blocks, m_host->tuning().verifyBlockPauseMs);
    markDirty(true);
}

void Download::onVerifyBlock(qint64 s, qint64 e, bool ok, bool readable)
{
    if (!m_verify.running) return;
    const bool good = ok && readable;
    if (!good) {
        ++m_verify.badUnits;
        m_verify.badBytes += e - s;
        qCInfo(lcEngine) << m_rec.id << "Verify File:" << m_verify.unitWord << s << "-" << e << (readable ? "is damaged" : "cannot be read");
    }
    if (m_verify.finishedFile) {
        if (!readable && !QFileInfo::exists(m_rec.savePath)) {   // the file went away during the check
            m_verify.bad = m_verify.good = RangeSet();
            m_verify.badUnits = 0;
            if (m_verifyJob) m_verifyJob->stop();
            // [lang-1] review 3: not the classic "...no longer at %2. Nothing...": as a string it would read the
            // text above ("...at %2 (moved, renamed or deleted). Nothing...") with "(moved, renamed or deleted)" as a path
            endVerify(MX_TR("Cannot verify %1: the finished file is no longer at %2, it went away during the check. Nothing was "
                            "changed; Restart Download fetches it again.").arg(quotedName(m_rec.name), QDir::toNativeSeparators(m_rec.savePath)),
                      MX_TR("%1, but the file is gone: Restart Download fetches it again").arg(transferStateText(TransferState::Completed)));
            return;
        }
        (good ? m_verify.good : m_verify.bad).add(s, e);
        if (!good && m_verify.badUnits == 1) m_host->sharingChanged();   // not shared as a complete file from now on
    } else if (m_part) {
        // what was read has its new status at once (a Pause or a crash keeps it): a damaged block is
        // no longer held, so it is fetched again; nobody is blamed, the damage is the disk's
        m_part->recheckResult(s, e, good);
        m_suspect.remove(s, e);   // [safe-1] checked: proven good, or fetched again
        if (!good) {
            for (auto &sp : m_slots) sp->contributed.remove(s, e);
            persist(false);
        }
    }
    markDirty();
}

void Download::onVerifyFinished(bool stopped)
{
    Q_UNUSED(stopped)
    if (!m_verify.running || m_verify.whole || m_verify.torrent) return;
    const QString n = quotedName(m_rec.name);
    // [lang-1] review 2: the counted word as a literal at each countNoun, so "3 blocks" is a counted noun of ours
    const bool inBlocks = m_verify.unitWord == MX_TR("block");
    const QString damage = MX_TR("%1 of %2 (%3)").arg((inBlocks ? countNoun(m_verify.badUnits, MX_TR("block")) : countNoun(m_verify.badUnits, MX_TR("part"))), n, humanBytes(m_verify.badBytes));
    const bool stop = m_verify.stopped;
    const qint64 checked = m_verify.done;
    if (m_verify.finishedFile) {
        if (m_verify.badUnits == 0) {
            if (stop) {
                endVerify(MX_TR("Verification of %1 stopped: the %2 checked so far are intact; nothing was changed.").arg(n, humanBytes(checked)),
                          transferStateText(TransferState::Completed));
            } else {
                m_damaged = false;
                endVerify(MX_TR("Verified: %1 is intact.").arg(n),
                          MX_TR("%1, verified intact").arg(transferStateText(TransferState::Completed)));
            }
            return;
        }
        const RangeSet bad = m_verify.bad, good = m_verify.good;
        const QString found = MX_TR("%1 (%2)").arg((inBlocks ? countNoun(m_verify.badUnits, MX_TR("block")) : countNoun(m_verify.badUnits, MX_TR("part"))), humanBytes(m_verify.badBytes));
        // [plural-1] one text whatever the count (only the counted noun follows it: Russian has three forms)
        const QString text = stop ? MX_TR("Verification of %1 stopped: damage found in %2; the damaged data will be downloaded again when you resume it.").arg(n, programText(found))
                                  : MX_TR("Verified: damage found in %1; the damaged data is being downloaded again.").arg(programText(damage));
        enterRepair(bad, good, stop, false);
        endVerify(text, QString());
        return;
    }
    // a partial file
    if (m_verify.badUnits == 0) {
        QString text;
        if (stop) text = MX_TR("Verification of %1 stopped: the %2 checked so far are intact.").arg(n, humanBytes(checked));
        else if (m_part && m_part->fullyHeld()) text = MX_TR("Verified: %1 is intact.").arg(n);
        else text = MX_TR("Verified: the %1 of %2 received so far are intact.").arg(humanBytes(checked), n);
        if (m_verify.partialUnits > 0)
            text = MX_TR("%1 Not checked yet because not complete: %2.").arg(programText(text), (inBlocks ? countNoun(m_verify.partialUnits, MX_TR("block")) : countNoun(m_verify.partialUnits, MX_TR("part"))));
        endVerify(text, MX_TR("intact"));
        return;
    }
    const bool paused = m_userPaused;
    const QString text = paused ? MX_TR("Verified: damage found in %1; the damaged data will be downloaded again when you resume it.").arg(programText(damage))
                                : MX_TR("Verified: damage found in %1; the damaged data is being downloaded again.").arg(programText(damage));
    endVerify(text, damagedNote(m_verify.badUnits, inBlocks ? 0 : 1, paused));
}

void Download::onVerifyWhole(const VerifyJob::Whole &w)
{
    if (!m_verify.running || !m_verify.whole) return;
    const QString n = quotedName(m_rec.name);
    if (!w.readable) {
        endVerify(MX_TR("Cannot verify %1: the file cannot be read (%2). Nothing was changed.").arg(n, maybeProgramText(w.error)),
                  MX_TR("%1, but its file cannot be read").arg(transferStateText(TransferState::Completed)));
        return;
    }
    if (w.mismatch.isEmpty()) {
        // an old record without block hashes: the checked file gives them, from now on
        if (!m_rec.hashes.conflicts(w.hashes)) {
            keepBlockHashes(PartStore::keptBlockUnit(m_rec.size), w.tthLevel, w.ed2kParts, w.hashes);
            FileHashes h = w.hashes;
            h.btih.clear();
            h.btFileIndex = -1;
            m_rec.hashes.mergeFrom(h);
        }
        m_damaged = false;
        endVerify(MX_TR("Verified: %1 is intact.").arg(n), MX_TR("%1, verified intact").arg(transferStateText(TransferState::Completed)));
        return;
    }
    qCWarning(lcEngine) << m_rec.id << "Verify File: the whole file is damaged (" << w.mismatch << "), no block hashes: asking the networks";
    m_verify.badUnits = 1;
    enterRepair(RangeSet(), RangeSet(), false, true);
    endVerify(MX_TR("Verified: %1 is damaged (its %2 checksum differs), and only checksums of the whole file are known, so the damage "
                             "cannot be located yet. OctoMX asks the networks for block hashes (an eD2k part hash set, a tiger tree) to "
                             "download only the damaged parts again; if none can be had, Restart Download fetches it again.")
                  .arg(n, outsideText(w.mismatch.join(QStringLiteral(", ")))),
              QString());
}

void Download::endVerify(const QString &text, const QString &status)
{
    endVerify(text, status.isEmpty() ? TypedText() : TypedText::untyped(status));
}

// [plural-1] "3 parts damaged, downloading again": the participle follows the count (unit: 0 block, 1 part, 2 piece)
static TypedText damagedNote(qint64 n, int unit, bool onResume)
{
    if (onResume) {
        if (unit == 0) return MX_TN("%n block damaged, downloaded again on resume", "%n blocks damaged, downloaded again on resume", n);
        if (unit == 1) return MX_TN("%n part damaged, downloaded again on resume", "%n parts damaged, downloaded again on resume", n);
        return MX_TN("%n piece damaged, downloaded again on resume", "%n pieces damaged, downloaded again on resume", n);
    }
    if (unit == 0) return MX_TN("%n block damaged, downloading again", "%n blocks damaged, downloading again", n);
    if (unit == 1) return MX_TN("%n part damaged, downloading again", "%n parts damaged, downloading again", n);
    return MX_TN("%n piece damaged, downloading again", "%n pieces damaged, downloading again", n);
}

void Download::endVerify(const QString &text, const TypedText &status)
{
    m_verify.running = false;
    // [safe-1] the check after an unclean stop: the flag goes only when it ran to its end; no notice of
    // its own (the program says once that the downloads are checked), the status text tells the outcome
    const bool firstRun = m_checkFirstRun;
    m_checkFirstRun = false;
    if (firstRun && !m_verify.stopped) setCheckFirst(false);
    if (m_verifyJob) {
        disconnect(m_verifyJob.get(), nullptr, this, nullptr);
        m_verifyJob->stop();
        m_verifyJob.release()->deleteLater();   // may be inside one of its signals
    }
    if (isFinished()) {
        if (!status.isEmpty()) setState(TransferState(m_rec.state), status);
    } else {
        if (!status.isEmpty()) setVerifyNote(status, m_userPaused);
        updateStatus();
    }
    qCInfo(lcEngine).noquote() << m_rec.id << (firstRun ? checkFirstWhy() : "Verify File:") << valuesMarked(m_rec, m_partPath, text);   // [iss-10]
    persist(true);
    if (!firstRun) m_host->notice(this, text);
    m_host->sharingChanged();
    m_host->finished(this);   // a download that was running goes on (rebalance)
    markDirty(true);
}

bool Download::wholeFileCheckable() const
{
    return isFinished() && !m_rec.isBundle && !m_noChecksum && (anyChecksum(m_rec.hashes) || !m_ed2kParts.isEmpty() || !m_tthLeaves.isEmpty());
}

QString Download::keptTorrentFile() const
{
    QString uri = m_rec.uri.trimmed();
    if (uri.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) uri = QUrl(uri).toLocalFile();
    if (uri.contains(QLatin1String("://")) || !uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive)) return QString();
    return QFileInfo(uri).isFile() ? uri : QString();
}

bool Download::startReaddedVerify()
{
    TorrentBackend *be = m_host->backend();
    const QString file = keptTorrentFile();
    if (!be || file.isEmpty()) return false;
    const QString n = quotedName(m_rec.name);
    QString err;
    const QString saveDir = m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir;
    giveTorrentNames(m_torrentId);   // [iss-12]
    noteEverWanted(m_rec.wantedFiles);   // [after2]
    const QString id = be->addTorrent(file, QByteArray(), saveDir, true, m_rec.wantedFiles, &err);
    if (id != m_torrentId) {
        if (!id.isEmpty()) be->removeTorrent(id, false);   // another torrent: not ours to keep
        qCWarning(lcEngine) << m_rec.id << "Verify File: the .torrent file" << userText(file) << "did not give the torrent back:" << (id.isEmpty() ? err : id);
        m_host->notice(this, MX_TR("Cannot verify %1: the torrent is no longer in the BitTorrent session and its .torrent file (%2) "
                                            "does not give it back. Nothing was changed.").arg(n, QDir::toNativeSeparators(file)));
        return true;
    }
    qCInfo(lcEngine) << m_rec.id << "Verify File: the torrent is no longer in the BitTorrent session; taken back paused from" << userText(file);
    m_verify.running = true;
    m_verify.readded = true;
    m_verify.finishedFile = true;
    // the check starts when the backend has the torrent (its file list comes from the .torrent at once)
    auto tries = std::make_shared<int>(0);
    auto poll = std::make_shared<std::function<void()>>();
    *poll = [this, tries, poll] {
        if (!m_verify.running || !m_verify.readded || m_verify.torrent) return;
        TorrentBackend *b = m_host->backend();
        const TorrentSnapshot sn = b ? b->snapshot(m_torrentId) : TorrentSnapshot();
        if (!sn.id.isEmpty() && sn.hasMetadata && sn.numPieces > 0) {
            m_verify.running = false;
            startTorrentVerify();
            if (m_verify.running && m_verify.torrent) {
                m_verify.readded = true;
                // the pieces were all there when the torrent left: a piece the check does not find is damage
                m_verify.haveBefore = QBitArray(sn.numPieces, true);
            } else {
                dropReadded();   // its file is gone or changed: answered already
            }
            return;
        }
        if (sn.id.isEmpty() && b && *tries % 5 == 4) {   // an earlier removal of the same torrent ended after the add: again
            QString e;
            giveTorrentNames(m_torrentId);   // [iss-12]
            noteEverWanted(m_rec.wantedFiles);   // [after2]
            b->addTorrent(keptTorrentFile(), QByteArray(), m_rec.saveDir.isEmpty() ? m_host->incomingDir() : m_rec.saveDir, true, m_rec.wantedFiles, &e);
        }
        if (++*tries > 150) {   // 30 s
            dropReadded();
            endVerify(MX_TR("Cannot verify %1: BitTorrent did not take it back. Nothing was changed.").arg(quotedName(m_rec.name)),
                      transferStateText(TransferState::Completed));
            return;
        }
        QTimer::singleShot(200, this, *poll);
    };
    QTimer::singleShot(0, this, *poll);
    markDirty(true);
    return true;
}

// the torrent taken back for a check leaves the session again (it was not there before)
void Download::dropReadded()
{
    m_verify.readded = false;
    if (m_torrent) {
        disconnect(m_torrent.get(), nullptr, this, nullptr);
        m_torrent->releaseAll();
        m_torrent.reset();
    }
    if (TorrentBackend *be = m_host->backend()) be->removeTorrent(m_torrentId, false);
    qCInfo(lcEngine) << m_rec.id << "Verify File: the torrent taken back for the check leaves the session again";
}

void Download::stopVerify()
{
    if (!m_verify.running) return;
    m_verify.stopped = true;
    if (m_verify.readded && !m_verify.torrent) {   // [iss-5] still waiting for the torrent to come back
        dropReadded();
        endVerify(MX_TR("Verification of %1 stopped; nothing was changed.").arg(quotedName(m_rec.name)), transferStateText(TransferState::Completed));
        return;
    }
    if (m_verify.torrent) {
        finishTorrentVerify(true);
        return;
    }
    if (m_verifyJob) m_verifyJob->stop();
    if (m_verify.whole || !m_verifyJob) {
        endVerify(MX_TR("Verification of %1 stopped; nothing was changed.").arg(quotedName(m_rec.name)),
                  isFinished() ? transferStateText(TransferState::Completed) : QString());
        return;
    }
    onVerifyFinished(true);
}

void Download::keepBlockHashes(qint64 tthUnit, const QList<QByteArray> &tthLevel, const QList<QByteArray> &ed2kParts, const FileHashes &file)
{
    if (!m_ed2kParts.isEmpty() || !m_tthLeaves.isEmpty() || m_rec.size <= 0) return;
    const qint64 expect = qMax<qint64>(1, (m_rec.size + qMax<qint64>(1, tthUnit) - 1) / qMax<qint64>(1, tthUnit));
    if (tthUnit > 0 && tthLevel.size() == expect && !file.tth.isEmpty() && hash::TigerTree::rootFromLevel(tthLevel) == file.tth) {
        m_tthUnit = tthUnit;
        m_tthLeaves = tthLevel;
        qCInfo(lcEngine) << m_rec.id << "kept the block hashes of the checked file:" << tthLevel.size() << "x" << tthUnit;
        return;
    }
    const int full = hash::Ed2kHasher::partCount(m_rec.size), data = hash::Ed2kHasher::dataPartCount(m_rec.size);
    if (data > 1 && (ed2kParts.size() == full || ed2kParts.size() == data) && !file.ed2k.isEmpty()
        && hash::Ed2kHasher::fileHashFromParts(ed2kParts) == file.ed2k) {
        m_ed2kParts = ed2kParts.mid(0, data);
        m_ed2kProvisional = false;
        qCInfo(lcEngine) << m_rec.id << "kept the eD2k part hashes of the checked file:" << data;
    }
}

// A finished file with damage becomes an unfinished download again, repaired where it is: the damaged
// blocks are missing (fetched again from the sources and a source search), the good ones verified.
// awaitSets: damage only the whole-file checksum shows: everything held, nothing verified, block hashes
// are asked for first (giveUpRepair when none come).
void Download::enterRepair(const RangeSet &bad, const RangeSet &good, bool paused, bool awaitSets)
{
    const qint64 size = m_rec.size;
    m_repairPath = m_rec.savePath;
    m_partPath = m_repairPath;
    m_restoreHeld = RangeSet(0, size);
    m_restoreHeld.remove(bad);
    m_restoreVerified = good;
    m_repairWhole = awaitSets;
    m_awaitSetsUntil = 0;
    if (m_part) {
        disconnect(m_part.get(), nullptr, this, nullptr);
        m_part->abandon();
        m_part.reset();
    }
    m_rec.completed = QDateTime();
    m_rec.done = good.total();
    m_completionNote.clear();
    m_damaged = false;
    m_rec.errorText.clear();
    m_errorState = false;
    m_userPaused = paused;
    m_active = false;
    for (auto &sp : m_slots) sp->contributed.clear();
    m_isolated.clear();
    m_unitOwner.clear();
    m_failedBy.clear();
    m_struck.clear();   // [aich-616] r4
    m_failsNoVerdict.clear();
    m_blackBox.clear();
    m_aichCorruptBytes.clear();   // [aich-616]
    m_aichReclaimed.clear();
    m_aichWrote.clear();   // [aich-616] r3
    m_aichBadBlocks.clear();
    m_aichAvoid.clear();
    m_aichAgain.clear();
    m_deadEnd = m_deadEndBanned = false;
    m_wholeFileFailures = 0;
    m_awaitHashSetUntil = 0;
    m_lastFindMs = 0;
    m_rec.state = int(paused ? TransferState::Paused : TransferState::Queued);
    m_rec.statusText = transferStateTyped(TransferState(m_rec.state));
    if (!awaitSets)
        setVerifyNote(damagedNote(m_verify.badUnits, m_verify.unitWord == MX_TR("block") ? 0 : m_verify.unitWord == MX_TR("piece") ? 2 : 1, paused),
                      paused);
    qCInfo(lcEngine) << m_rec.id << "repair in place:" << userText(m_repairPath) << "missing" << bad.total() << "bytes," << (awaitSets ? "waiting for block hashes" : "");
    persist(true);
}

void Download::giveUpRepair(const QString &why)
{
    qCWarning(lcEngine) << m_rec.id << "repair given up:" << why;
    closeAllSources(QStringLiteral("done"));
    stopFindSources();
    m_active = false;
    if (m_part) {
        disconnect(m_part.get(), nullptr, this, nullptr);
        m_part->close();
        m_part.reset();
    }
    m_repairPath.clear();
    m_repairWhole = false;
    m_awaitSetsUntil = 0;
    m_partPath.clear();
    m_restoreHeld = m_restoreVerified = RangeSet();
    m_damaged = true;
    m_userPaused = false;
    m_rec.completed = QDateTime::currentDateTime();
    m_rec.done = m_rec.size;
    setState(TransferState::Completed, MX_TT("%1, but damaged: Restart Download fetches it again").arg(transferStateTyped(TransferState::Completed)));
    persist(true);
    m_host->notice(this, MX_TR("%1 is damaged, and %2, so nothing can be repaired; the file is not shared. Restart Download fetches it again.")
                             .arg(outsideText(quotedName(m_rec.name)), programText(why)));
    m_host->sharingChanged();
    m_host->finished(this);
    markDirty(true);
}

// ---- torrents: the backend checks every piece; the engine compares what it had before

bool Download::startTorrentVerify()
{
    TorrentBackend *be = m_host->backend();
    if (!be) return false;
    if (!m_torrent) {
        m_torrent = std::make_unique<TorrentStore>(be, m_torrentId, m_host->pool(), &m_host->tuning());
        attachStore(m_torrent.get());
    }
    m_torrent->refresh();
    const TorrentSnapshot sn = m_torrent->snap();
    const QString n = quotedName(m_rec.name);
    if (isFinished()) {
        QStringList gone, changed;
        for (int i = 0; i < sn.files.size(); ++i) {
            const TorrentFile &f = sn.files.at(i);
            if (m_torrent->isPadFile(i) || f.priority <= 0) continue;
            const QFileInfo fi(QDir(sn.savePath).filePath(f.path));
            if (!fi.isFile()) gone << QDir::toNativeSeparators(fi.filePath());
            else if (fi.size() != f.size) changed << QDir::toNativeSeparators(fi.filePath());
        }
        if (!gone.isEmpty() || !changed.isEmpty()) {
            // [lang-1] review 2: whole texts, the path is the only value
            const QString text = !gone.isEmpty()
                ? (gone.size() == 1 ? MX_TR("Cannot verify %1: its file is no longer there (%2). Nothing was changed; Restart Download fetches it again.")
                                    : MX_TR("Cannot verify %1: files of it are no longer there (%2). Nothing was changed; Restart Download fetches it again."))
                      .arg(n, outsideText(gone.first()))
                : (changed.size() == 1 ? MX_TR("Cannot verify %1: its file was changed (%2). Nothing was changed; Restart Download fetches it again.")
                                       : MX_TR("Cannot verify %1: files of it were changed (%2). Nothing was changed; Restart Download fetches it again."))
                      .arg(n, outsideText(changed.first()));
            setState(TransferState(m_rec.state), MX_TT("%1, but %2: Restart Download fetches it again").arg(transferStateTyped(TransferState::Completed)).arg(gone.isEmpty() ? MX_TT("a file was changed") : MX_TT("a file is gone")));
            persist(true);
            m_host->notice(this, text);
            markDirty(true);
            return true;
        }
    }
    m_verify.running = true;
    m_verify.torrent = true;
    m_verify.finishedFile = isFinished();
    m_verify.unitWord = MX_TR("piece");
    m_verify.haveBefore = sn.have;
    m_verify.checksBefore = sn.checksDone;
    m_verify.total = sn.totalSize;
    m_verify.resumeAfter = m_active;
    qCInfo(lcEngine) << m_rec.id << "Verify File: torrent" << m_torrentId.left(8) << "rechecked by the backend;" << sn.have.count(true)
                     << "of" << sn.numPieces << "pieces," << sn.totalDone << "bytes before";
    if (m_active) deactivate();
    else m_torrent->releaseAll();
    be->recheck(m_torrentId);
    QTimer::singleShot(0, this, [this] {
        if (m_verify.running && m_verify.torrent) pollTorrentVerify();
    });
    markDirty(true);
    return true;
}

void Download::pollTorrentVerify()
{
    if (!m_torrent || !m_verify.running) return;
    m_torrent->refresh();
    const TorrentSnapshot &sn = m_torrent->snap();
    if (sn.checkPpm >= 0) m_verify.done = m_verify.total * qint64(sn.checkPpm) / 1000000;
    if (sn.checksDone > m_verify.checksBefore && sn.state != TransferState::Verifying) {
        finishTorrentVerify(false);
        return;
    }
    markDirty();
}

void Download::finishTorrentVerify(bool stopped)
{
    TorrentBackend *be = m_host->backend();
    const QString n = quotedName(m_rec.name);
    if (stopped) {
        // libtorrent forgot what it had when the check began and checks the rest when it runs again
        if (be) be->pauseTorrent(m_torrentId);
        if (isFinished()) {
            m_rec.completed = QDateTime();
            m_rec.state = int(TransferState::Paused);
            m_userPaused = true;
        }
        m_verify.running = false;
        endVerify(MX_TR("Verification of %1 stopped: BitTorrent checks the rest when you resume it (it does not keep the earlier result "
                                 "of the pieces it has not read again yet).").arg(n),
                  MX_TR("check goes on when resumed"));
        return;
    }
    const TorrentSnapshot &sn = m_torrent->snap();
    const qint64 pl = sn.pieceLength;
    const qint64 payload = m_torrent->payloadSize();
    auto wanted = [&sn, pl, this](int p) {
        const qint64 s = qint64(p) * pl, e = s + pl;
        for (int i = 0; i < sn.files.size(); ++i) {
            const TorrentFile &f = sn.files.at(i);
            if (f.priority <= 0 || m_torrent->isPadFile(i)) continue;
            if (f.offset < e && f.offset + f.size > s) return true;
        }
        return false;
    };
    int lost = 0;
    qint64 lostBytes = 0;
    for (int p = 0; p < m_verify.haveBefore.size() && p < sn.have.size(); ++p) {
        if (!m_verify.haveBefore.testBit(p) || sn.have.testBit(p) || !wanted(p)) continue;
        ++lost;
        lostBytes += qMin(pl, payload - qint64(p) * pl);
    }
    m_verify.badUnits = lost;
    m_verify.badBytes = lostBytes;
    qCInfo(lcEngine) << m_rec.id << "Verify File: torrent check done," << lost << "pieces lost," << lostBytes << "bytes;" << sn.have.count(true)
                     << "pieces," << sn.totalDone << "bytes now";
    if (lost == 0) {
        const bool all = sn.finished || m_verify.finishedFile;
        const bool readded = m_verify.readded;
        endVerify(all ? MX_TR("Verified: %1 is intact.").arg(n)
                      : MX_TR("Verified: the %1 of %2 received so far are intact.").arg(humanBytes(sn.totalDone), n),
                  m_verify.finishedFile ? MX_TR("%1, verified intact").arg(transferStateText(TransferState::Completed)) : MX_TR("intact"));
        if (readded) dropReadded();   // [iss-5] intact: as it was, out of the session
        return;
    }
    const QString damage = MX_TR("%1 of %2 (%3)").arg(countNoun(lost, MX_TR("piece")), n, humanBytes(lostBytes));
    if (m_verify.finishedFile) {
        // unfinished again: the swarm (and the other networks, through the engine) fetch the pieces
        m_rec.completed = QDateTime();
        m_rec.state = int(TransferState::Queued);
        m_rec.statusText = transferStateTyped(TransferState::Queued);
        m_userPaused = false;
        m_damaged = false;
        setVerifyNote(damagedNote(lost, 2, false), false);
        endVerify(MX_TR("Verified: damage found in %1; the damaged data is being downloaded again.").arg(programText(damage)), QString());
        return;
    }
    const bool paused = m_userPaused;
    endVerify(paused ? MX_TR("Verified: damage found in %1; the damaged data will be downloaded again when you resume it.").arg(programText(damage))
                     : MX_TR("Verified: damage found in %1; the damaged data is being downloaded again.").arg(programText(damage)),
              damagedNote(lost, 2, paused));
}

// ============================================================================ [ver-1] Restart Download

bool Download::canRestart(QString *why) const
{
    auto no = [why](const QString &t) {
        if (why) *why = t;
        return false;
    };
    if (streamRestricts())   // [str-1]
        return no(MX_TR("It is a stream: it fetches only what the player reads. Stop it and select the result again."));
    if (m_restartPending) return no(MX_TR("It is starting again from zero now."));
    if (isRenaming()) return no(MX_TR("It is being renamed now; restart it in a moment."));   // [iss-12]
    if (TransferState(m_rec.state) == TransferState::Cancelled) return no(MX_TR("It was cancelled."));
    if (m_completing) return no(MX_TR("It is being finished now; try again in a moment."));
    if (!m_movingTo.isEmpty()) return no(MX_TR("Its files are being moved now; try again in a moment."));
    return true;
}

DownloadRecord Download::restartRecord() const
{
    DownloadRecord r;
    r.id = m_rec.id;
    r.name = m_rec.name;
    r.size = linkSize();   // [ed3k-1] the link's size again, whatever size was tried
    // the hashes of a file that had no checksum came from that data: not trusted
    r.hashes = m_noChecksum ? FileHashes() : linkHashes();
    r.uri = m_rec.uri;
    r.saveDir = m_rec.saveDir;
    r.wantedFiles = m_rec.wantedFiles;
    r.priority = m_rec.priority;
    r.isBundle = m_rec.isBundle;
    r.files = m_rec.files;
    for (BundleFile &b : r.files) b.done = 0;
    r.uploaded = m_rec.uploaded;
    r.added = m_rec.added;
    r.sortOrder = m_rec.sortOrder;
    r.state = int(TransferState::Queued);
    r.statusText = transferStateTyped(TransferState::Queued);
    // a torrent's place comes from its metadata again; a part file's when it completes
    if (torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId)) r.savePath = m_rec.savePath;
    return r;
}

// ---- [trk-1] Edit Trackers
QString Download::trackerTorrent() const
{
    if (!m_torrent && !m_promoteTorrent.isEmpty()) return m_promoteTorrent;
    if (!m_torrentId.isEmpty()) return m_torrentId;
    return m_rec.hashes.btih.isEmpty() ? QString() : hexId(m_rec.hashes.btih);
}

bool Download::canEditTrackers(QString *why) const
{
    auto no = [why](const QString &t) {
        if (why) *why = t;
        return false;
    };
    const TorrentBackend *be = m_host->backend();
    const QString id = trackerTorrent();
    const bool link = m_rec.uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) || m_rec.uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive);
    if (!be || (id.isEmpty() && !link && m_pendingTorrentUrl.isEmpty())) return no(MX_TR("It does not come from BitTorrent."));
    if (m_restartPending) return no(MX_TR("It is starting again from zero now."));
    if (isFinished() && !be->torrents().contains(id)) return no(MX_TR("Its torrent is not shared any more."));
    return true;
}

bool Download::editTrackers(const TrackerEdit &edit)
{
    if (!canEditTrackers(nullptr)) return false;
    m_trackerEdit = edit;
    m_trackerTorrent = trackerTorrent();
    TorrentBackend *be = m_host->backend();
    m_trackerPending = !be->torrents().contains(m_trackerTorrent) || !be->editTrackers(m_trackerTorrent, edit);
    persist(true);
    return true;
}

void Download::giveTrackerEdit(const QString &torrentId)
{
    TorrentBackend *be = m_host->backend();
    if (!be || torrentId.isEmpty() || m_trackerEdit.isEmpty()) return;
    if (m_trackerTorrent.isEmpty()) m_trackerTorrent = torrentId;
    if (m_trackerTorrent != torrentId || (!m_trackerPending && be->torrents().contains(torrentId))) return;
    be->editTrackers(torrentId, m_trackerEdit);
    m_trackerPending = false;
}

QVariantMap Download::trackerEditState(bool pending) const
{
    QVariantMap m = m_trackerEdit.toVariant();
    if (!m_trackerTorrent.isEmpty()) m.insert(QStringLiteral("torrent"), m_trackerTorrent);
    if (pending) m.insert(QStringLiteral("pending"), true);
    return m;
}

TorrentTrackers Download::plannedTrackers() const
{
    TorrentBackend *be = m_host->backend();
    if (!be) return {};
    QString uri = m_rec.uri;
    if (!uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) && !uri.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive)) {
        hash::ParsedLink l;
        l.kind = hash::ParsedLink::Magnet;
        l.hashes.btih = hash::fromHex(trackerTorrent());
        l.trackers = m_trackers;
        uri = hash::formatMagnet(l);
    }
    TorrentTrackers r = be->trackersIn(uri);
    if (m_trackerTorrent == trackerTorrent()) {
        r.list = trackersSorted(m_trackerEdit.apply(r.list));
        r.removed = m_trackerEdit.removed;
    }
    return r;
}

QByteArray Download::restartBlob(bool keepTorrent, bool newSize) const
{
    QVariantMap m;
    m.insert(QStringLiteral("v"), 1);
    const bool torrent = torrentData(m_torrent != nullptr, m_part != nullptr, m_partPath, m_torrentId);
    m.insert(QStringLiteral("store"), torrent ? QStringLiteral("torrent") : QStringLiteral("part"));
    if (torrent && keepTorrent && !m_torrentId.isEmpty()) m.insert(QStringLiteral("torrentId"), m_torrentId);
    // [ed3k-1] another size (noteSize): the link's size and hashes go with it, the other size counts as tried and
    // a source that had the link's size stays a fact. The user's Restart Download is a fresh start: none of it
    if (newSize) {
        m.insert(QStringLiteral("linkSize"), linkSize());
        m.insert(QStringLiteral("linkHashes"), linkHashes().toVariant());
        m.insert(QStringLiteral("sizeTried"), true);
        m.insert(QStringLiteral("trialAt"), QDateTime::currentMSecsSinceEpoch());   // the trial starts now
        if (m_linkConfirmed) m.insert(QStringLiteral("linkConfirmed"), true);
    }
    // what is known about the file (not about the data): the trusted block hashes, proven-wrong claims; none of
    // a file of another size than the one started with
    if (!m_noChecksum && !newSize && m_rec.size == linkSize()) {
        QVariantList parts, leaves;
        if (!m_ed2kProvisional)
            for (const QByteArray &b : m_ed2kParts) parts << b;
        for (const QByteArray &b : m_tthLeaves) leaves << b;
        if (!parts.isEmpty()) m.insert(QStringLiteral("ed2kParts"), parts);
        if (!leaves.isEmpty()) {
            m.insert(QStringLiteral("tthUnit"), m_tthUnit);
            m.insert(QStringLiteral("tthLeaves"), leaves);
        }
    }
    QVariantList rej;
    for (const FileHashes &h : m_rejected) rej << h.toVariant();
    if (!rej.isEmpty()) m.insert(QStringLiteral("rejected"), rej);
    if (!m_trackers.isEmpty()) m.insert(QStringLiteral("trackers"), m_trackers);
    if (!m_trackerEdit.isEmpty()) m.insert(QStringLiteral("trackerEdit"), trackerEditState(true));   // [trk-1]
    saveRenameState(m);   // [iss-12] a restarted download keeps the names the user gave
    // the user's choices: per-source priorities, removed sources, AFS / AEQ, the download order
    QVariantMap prio;
    for (auto it = m_srcPriority.constBegin(); it != m_srcPriority.constEnd(); ++it) prio.insert(it.key(), it.value());
    if (!prio.isEmpty()) m.insert(QStringLiteral("srcPrio"), prio);
    QVariantList removed;
    for (const QString &k : m_userRemoved) removed << k;
    if (!removed.isEmpty()) m.insert(QStringLiteral("removed"), removed);
    if (m_view->mode != I2pMode::Off) m.insert(QStringLiteral("i2p"), int(m_view->mode));   // [i2p-1]
    if (m_view->mode == I2pMode::Only && !m_view->hidden) m.insert(QStringLiteral("i2pFile"), true);
    if (m_afs >= 0) m.insert(QStringLiteral("afs"), m_afs);
    if (m_aeq >= 0) m.insert(QStringLiteral("aeq"), m_aeq);
    if (m_seq) m.insert(QStringLiteral("seq"), true);
    if (m_firstLast) m.insert(QStringLiteral("fl"), true);
    // files that were on the disk before the download stay "not its own" (never deleted with it)
    if (m_ownKnown) {
        QVariantMap own;
        own.insert(QStringLiteral("pre"), m_preexisting);
        own.insert(QStringLiteral("topExisted"), m_topExisted);
        if (!m_made.isEmpty()) own.insert(QStringLiteral("made"), m_made);   // [own2-612]
        m.insert(QStringLiteral("own"), own);
    }
    return QCborValue::fromVariant(m).toCbor();
}

void Download::stopForRestart(bool keepTorrent)
{
    m_active = false;
    if (m_verifyJob) {
        disconnect(m_verifyJob.get(), nullptr, this, nullptr);
        m_verifyJob->stop();
    }
    m_verify.running = false;
    m_verifyWanted = false;   // [iss-11] a wish to verify goes with the old data
    dropPreview();
    closeAllSources(QStringLiteral("cancelled"));
    stopFindSources();
    TorrentBackend *be = m_host->backend();
    if (m_torrent) m_torrent->releaseAll();
    if (be && !m_torrentId.isEmpty() && be->torrents().contains(m_torrentId)) {
        if (keepTorrent) be->pauseTorrent(m_torrentId);
        else be->removeTorrent(m_torrentId, false);
    }
    if (be && !m_promoteTorrent.isEmpty()) be->removeTorrent(m_promoteTorrent, false);
    if (m_part) m_part->close();
    QFile::remove(PartStore::moveMarkerPath(partPath()));   // [safe-1] a move of the old data is history now
    dropPreview();
}

// [ed3k-1] the authors' answer 3, Protocol.md 12.3: a size that is not proven "retries with another size
// (preferring the link or record size if not yet tried)". The ed3k plugin's sources say what size they have the
// file at (descriptor().extra "fileSize", every FileStatus answer, the download's size or another). Each is a
// vote. The download tries another size Y once, from zero, when at least two sources have Y, more than half of
// all that answered, no source ever had the link's size, nothing is held and no source is ready, transferring
// or queued. It goes back to the link's size, for good, as soon as a source has the link's size or when no final
// block proved Y within Tuning::sizeTrialMs. Only the download's own part file, of one file, by a root
QString Download::sizeSwitchRefused(qint64 size) const
{
    if (size <= 0 || size == m_rec.size) return QStringLiteral("that is the size in use");
    if (isFinished()) return QStringLiteral("it is finished");
    if (!m_part || m_torrent || streamRestricts() || m_rec.isBundle || m_rec.hashes.blake3.isEmpty())
        return QStringLiteral("not one file by its root in a part file");
    if (!m_repairPath.isEmpty() || m_notOwned || !ownPartFile(m_part->path())) return QStringLiteral("its file is not its own part file");
    if (m_restartPending || m_completing || m_verify.running || !m_movingTo.isEmpty() || m_userPaused)
        return QStringLiteral("not now");
    const qint64 link = linkSize();
    if (m_rec.size != link) {                        // another size on trial: only back, until it is proven
        if (size != link) return QStringLiteral("only back to the link's size");
        if (sizeProven()) return QStringLiteral("a final block proved the size in use");
        bool had = false;
        for (const qint64 v : m_sizeVotes) had = had || v == link;
        if (!had && !m_trialOver) return QStringLiteral("no source has the link's size");
        return QString();
    }
    if (m_sizeTried) return QStringLiteral("another size was tried");
    if (m_linkConfirmed) return QStringLiteral("a source had the link's size");
    if (!m_active) return QStringLiteral("not running");
    if (m_part->heldBytes() > 0) return QStringLiteral("it holds data");
    int votes = 0;
    for (const qint64 v : m_sizeVotes) votes += v == size;
    if (votes < 2 || 2 * votes <= int(m_sizeVotes.size())) return QStringLiteral("not two sources and more than half");
    for (const auto &o : m_slots)
        if (o->rs) {
            const RangeSource::State st = o->rs->state();
            if (st == RangeSource::Ready || st == RangeSource::Busy || st == RangeSource::Queued) return QStringLiteral("a source is in use");
        }
    return QString();
}

static TypedText minutesText(qint64 ms)
{
    return ms >= 120000 ? MX_TT("%1 min").num((ms + 59999) / 60000) : MX_TT("%1 s").num((ms + 999) / 1000);
}

void Download::noteSize(SourceSlot *s, qint64 size)
{
    if (size <= 0 || isFinished()) return;
    m_sizeVotes.insert(s->key, size);
    const qint64 link = linkSize();
    if (size == link && !m_linkConfirmed) {
        m_linkConfirmed = true;
        m_dirtyBlob = true;
        persist(true);
    }
    if (m_sizeSwitching) return;
    qint64 to = -1;
    Sentence text;
    if (m_rec.size != link) {
        to = link;
        text = Sentence(MX_TR("'%1': a source has the file at the link's size, %2 bytes. It starts again with that size and keeps it."))
                   .user(m_rec.name)
                   .arg(link);
    } else {
        QHash<qint64, int> n;
        for (const qint64 v : std::as_const(m_sizeVotes)) ++n[v];
        int most = 0;
        for (auto it = n.constBegin(); it != n.constEnd(); ++it)
            if (it.key() != link && (it.value() > most || (it.value() == most && it.key() < to))) {
                most = it.value();
                to = it.key();
            }
        const TypedText trial = minutesText(m_host->tuning().sizeTrialMs);
        text = Sentence(MX_TR("'%1': the link says %2 bytes, the sources that answered have %3 bytes (%4 of %5). It starts again with that "
                              "size; what it gets is checked against the file's hash. It goes back to the link's size if a source has "
                              "that size or nothing proves the other one within %6."))
                   .user(m_rec.name)
                   .arg(qint64(link))
                   .arg(qint64(to))
                   .arg(qint64(most))
                   .arg(qint64(m_sizeVotes.size()))
                   .arg(trial);
    }
    if (to <= 0 || !sizeSwitchRefused(to).isEmpty()) return;
    m_sizeSwitching = true;
    qCInfo(lcEngine).noquote() << m_rec.id << "size" << m_rec.size << "->" << to;
    QTimer::singleShot(0, this, [this, to, text] {
        m_sizeSwitching = false;
        m_host->restartWithSize(this, to, text);
    });
}

qint64 Download::trialLeft() const
{
    const qint64 spent = QDateTime::currentMSecsSinceEpoch() - m_trialAt - m_trialQueuedMs;
    return qMax<qint64>(0, m_host->tuning().sizeTrialMs - spent);
}

void Download::sizeTrialOver()
{
    if (isFinished() || m_rec.size == linkSize() || sizeProven()) return;
    if (const qint64 left = trialLeft(); left > 0) {         // [ed3k-avail] queued time did not count: not over yet
        QTimer::singleShot(qMax<qint64>(1000, left), this, &Download::sizeTrialOver);
        return;
    }
    m_trialOver = true;
    if (!sizeSwitchRefused(linkSize()).isEmpty() || m_sizeSwitching) {   // paused, busy: when that is over
        QTimer::singleShot(qMax(1000, m_host->tuning().sizeTrialMs / 4), this, &Download::sizeTrialOver);
        return;
    }
    const qint64 to = linkSize();
    const TypedText trial = minutesText(m_host->tuning().sizeTrialMs);
    const Sentence text = Sentence(MX_TR("'%1': nothing proved %2 bytes within %3. It starts again with the link's size, %4 bytes, and keeps it."))
                              .user(m_rec.name)
                              .arg(qint64(m_rec.size))
                              .arg(trial)
                              .arg(to);
    m_sizeSwitching = true;
    QTimer::singleShot(0, this, [this, to, text] {
        m_sizeSwitching = false;
        m_host->restartWithSize(this, to, text);
    });
}

void Download::setRestartPending(bool on)
{
    m_restartPending = on;
    m_restartFrom610 = false;   // [del-611]
    if (!on) m_restartNote.clear();
    persist(true);
    markDirty(true);
}

} // namespace mx::engine
