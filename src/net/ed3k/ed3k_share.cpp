// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_share.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>

#include <QtCore/QCoreApplication>
#include <QtCore/QDataStream>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSaveFile>
#include <algorithm>
#include <cctype>

#include "ed3k_words.h"
#include "mx/background.h"
#include "mx/upload_slots.h"
#include "mxhash/blake3.h"

namespace mx::ed3k {

namespace {
constexpr qint64 kSec = 1000, kMin = 60 * kSec, kHour = 60 * kMin;

// FileRequest.have: LSB first, missing bits 0; the complete file has every piece's bit
bool complete(const QByteArray &have, qint64 size)
{
    const qint64 pieces = (size + kPiece - 1) / kPiece;
    if (pieces <= 0 || have.size() * 8 < pieces) return false;
    for (qint64 p = 0; p < pieces; ++p)
        if (!(quint8(have[p / 8]) & (1 << (p % 8)))) return false;
    return true;
}

constexpr int kMaxOutstanding = 16;
} // namespace

// ---------------------------------------------------------------- the trees of shared files
ShareIndex::ShareIndex(LibraryAccess *lib, const QString &dir, const ProfileClock *clock, QObject *parent)
    : QObject(parent), m_lib(lib), m_dir(dir), m_stop(std::make_shared<std::atomic_bool>(false)), m_clock(clock)
{
    m_pool.setMaxThreadCount(2);
    m_hashPool.setMaxThreadCount(1);
    m_changeSoon.setSingleShot(true);
    m_changeSoon.setInterval(1000);
    connect(&m_changeSoon, &QTimer::timeout, this, &ShareIndex::changed);
    if (m_lib) m_gate = m_lib->hashGate();
    QDir().mkpath(QDir(m_dir).filePath(QStringLiteral("trees")));
    m_runClock.start();   // [audit-611]
    m_sweepTimer.setInterval(s_sweepEveryMs);
    connect(&m_sweepTimer, &QTimer::timeout, this, &ShareIndex::sweep);
    m_sweepTimer.start();
    QFile f(QDir(m_dir).filePath(QStringLiteral("roots.txt")));
    if (!f.open(QIODevice::ReadOnly)) return;
    // review 2, Low 6: a root is 64 hex digits, nothing else (QByteArray::fromHex would skip what is not one); a torn
    // or damaged line is skipped, and the file read again in full at the next start
    const auto hex = [](const QByteArray &h) {
        for (const char c : h)
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        return h.size() == 64;
    };
    int skipped = 0;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine(512).trimmed();
        const QList<QByteArray> w = line.split(' ');
        if (w.size() == 2 && !w[0].isEmpty() && hex(w[1])) {
            if (m_roots.contains(w[0])) m_rewriteRoots = true;   // [audit-611] a line twice (forget() of 6.10)
            m_roots.insert(w[0], QByteArray::fromHex(w[1]));
        } else if (!line.isEmpty()) {
            ++skipped;
        }
    }
    if (skipped) qDebug("ed3k: %d lines of roots.txt skipped (not a size, a hash and a root)", skipped);
    if (skipped) m_rewriteRoots = true;
    f.close();
    // [audit-611] when each root was listed; a root of 6.10 (no line here) counts as listed now
    QFile sf(QDir(m_dir).filePath(QStringLiteral("roots-seen.txt")));
    if (sf.open(QIODevice::ReadOnly))
        while (!sf.atEnd()) {
            const QList<QByteArray> w = sf.readLine(512).trimmed().split(' ');
            if (w.size() == 3 && m_roots.contains(w[0])) m_seen.insert(w[0], {w[1].toLongLong(), w[2].toLongLong()});
        }
    const qint64 now = sweepNow();
    // a time more than a day ahead was made by another clock (the wall clock of 6.11 before its review, a copied
    // profile): its days start again
    for (Seen &s : m_seen)
        if (s.listedMs > now + ProfileClock::kFutureSlackMs) s.listedMs = now;
    for (auto it = m_roots.cbegin(); it != m_roots.cend(); ++it)
        if (!m_seen.contains(it.key())) m_seen.insert(it.key(), {now, 0});
}

qint64 ShareIndex::sweepNow() const { return (m_clock ? m_clock->now() : ProfileClock::wallMs()) + s_sweepClockShift; }

qint64 ShareIndex::ageOf(qint64 stamp) const
{
    const qint64 now = sweepNow();
    qint64 from = qMax(stamp, m_clock ? m_clock->floor() : 0);
    if (from > now + ProfileClock::kFutureSlackMs) from = now;
    return qMax<qint64>(0, now - from);
}

void ShareIndex::saveSeen() const
{
    QSaveFile f(QDir(m_dir).filePath(QStringLiteral("roots-seen.txt")));
    if (!f.open(QIODevice::WriteOnly)) return;
    for (auto it = m_seen.cbegin(); it != m_seen.cend(); ++it)
        f.write(it.key() + ' ' + QByteArray::number(it->listedMs) + ' ' + QByteArray::number(it->unlistedRunMs) + '\n');
    f.commit();
}

void ShareIndex::rewriteRoots() const
{
    QSaveFile f(QDir(m_dir).filePath(QStringLiteral("roots.txt")));
    if (!f.open(QIODevice::WriteOnly)) return;
    for (auto it = m_roots.cbegin(); it != m_roots.cend(); ++it) f.write(it.key() + ' ' + it.value().toHex() + '\n');
    f.commit();
}

// [audit-611] see the header
void ShareIndex::sweep()
{
    const qint64 ran = m_runClock.restart() + s_sweepRunExtraMs;
    if (!m_lib || !m_lib->scanComplete()) {   // nothing is known to be gone: nothing goes, no time counts
        if (m_rewriteRoots) {
            rewriteRoots();
            m_rewriteRoots = false;
        }
        saveSeen();
        return;
    }
    QSet<QByteArray> away;
    for (const SharedFile &f : m_lib->awayFiles())
        if (const QByteArray k = keyOf(f); !k.isEmpty()) away.insert(k);
    QSet<QByteArray> gone;
    for (auto it = m_roots.cbegin(); it != m_roots.cend(); ++it) {
        const QByteArray &k = it.key();
        if (m_listedKeys.contains(k) || (m_busy && keyOf(m_reading) == k)) continue;
        Seen &s = m_seen[k];
        if (away.contains(k)) {
            if (ageOf(s.listedMs) >= kAwayMs) gone.insert(k);
            continue;
        }
        s.unlistedRunMs += ran;
        if (s.unlistedRunMs >= kUnlistedRunMs) gone.insert(k);
    }
    qint64 bytes = 0;
    if (!gone.isEmpty()) {
        QSet<QByteArray> kept;   // roots another key still has (the same content under another hash)
        for (auto it = m_roots.cbegin(); it != m_roots.cend(); ++it)
            if (!gone.contains(it.key())) kept.insert(it.value());
        for (const QByteArray &k : gone) {
            const QByteArray root = m_roots.take(k);
            m_seen.remove(k);
            if (kept.contains(root) || m_files.contains(root)) continue;
            m_trees.remove(root);
            const QFileInfo tf(treeFile(root));
            if (tf.exists()) {
                bytes += tf.size();
                QFile::remove(tf.absoluteFilePath());
            }
        }
        m_forgotten += int(gone.size());
        m_rewriteRoots = true;
    }
    // trees no line names (a stop between the tree and its line): once a run
    int orphans = 0;
    if (!m_orphansDone) {
        m_orphansDone = true;
        QSet<QString> named;
        for (const QByteArray &r : std::as_const(m_roots)) named.insert(QString::fromLatin1(r.toHex()));
        static const QRegularExpression hex64(QStringLiteral("^[0-9a-f]{64}$"));
        const QDir td(QDir(m_dir).filePath(QStringLiteral("trees")));
        for (const QFileInfo &fi : td.entryInfoList(QDir::Files)) {
            if (!hex64.match(fi.fileName()).hasMatch() || named.contains(fi.fileName())) continue;
            if (m_busy && fi.lastModified().msecsTo(QDateTime::currentDateTime()) < 60 * 1000) continue;   // being written
            bytes += fi.size();
            if (QFile::remove(fi.absoluteFilePath())) ++orphans;
        }
    }
    if (m_rewriteRoots) {
        rewriteRoots();
        m_rewriteRoots = false;
    }
    saveSeen();
    if (!gone.isEmpty() || orphans)
        qInfo("ed3k: trees of files no longer shared removed: %d (and %d without a line), %lld KB freed", int(gone.size()), orphans,
              bytes / 1024);
}

ShareIndex::~ShareIndex()
{
    saveSeen();   // [audit-611]
    *m_stop = true;
    if (m_gate) m_gate->cancel(*m_job);
    m_pool.clear();
    m_hashPool.clear();
    m_pool.waitForDone();
    m_hashPool.waitForDone();
}

// the same content has the same key, wherever the file is
QByteArray ShareIndex::keyOf(const SharedFile &f)
{
    const QByteArray h = !f.hashes.sha1.isEmpty() ? f.hashes.sha1 : f.hashes.ed2k;
    return h.isEmpty() ? QByteArray() : QByteArray::number(f.size) + '-' + h.toHex();
}

QString ShareIndex::treeFile(const QByteArray &root) const
{
    return QDir(m_dir).filePath(QStringLiteral("trees/") + QString::fromLatin1(root.toHex()));
}

void ShareIndex::setFiles(const QList<SharedFile> &files)
{
    m_files.clear();
    m_queue.clear();
    m_queuedPaths.clear();
    m_listedKeys.clear();   // [audit-611]
    const qint64 now = sweepNow();
    for (const SharedFile &f : files)
        if (const QByteArray k = keyOf(f); !k.isEmpty() && f.size > 0) {
            m_listedKeys.insert(k);
            if (m_roots.contains(k)) m_seen[k] = {now, 0};
        }
    bool reading = false;                                      // the file read now is still in the list
    for (const SharedFile &f : files) {
        const QByteArray key = keyOf(f);
        if (key.isEmpty() || f.size <= 0) continue;            // not hashed by the library yet
        const QByteArray root = m_roots.value(key);
        if (m_busy && !keyOf(m_reading).isEmpty() && key == keyOf(m_reading) && f.path == m_reading.path) reading = true;   // not read twice
        else if (root.isEmpty() || (f.size > kBlock && !QFile::exists(treeFile(root)))) {
            m_queue << f;
            m_queuedPaths.insert(f.path);
        }
        else m_files.insert(root, {root, f});
    }
    // review 2, Medium 1: a file no longer shared (unshared, or its torrent now only over I2P) is not read to its
    // end, and what was read of it is not taken
    if (m_busy && !reading && !keyOf(m_reading).isEmpty()) {
        ++*m_readGen;
        m_reading = {};                                        // shared again later: read again from the start
    }
    next();
    emit changed();
}

// review 2, Medium 1: as the library shares it now, at the same path, size and modification time as it was read from
// the disk; a file read through the library (no file at its path: mtime not valid) as long as the library still
// gives its bytes (as each block's read did)
bool ShareIndex::stillShared(const SharedFile &f, const QDateTime &mtime) const
{
    if (!m_lib) return false;
    SharedFile now;
    if (m_lib->findByHash(f.hashes, &now))
        return now.path == f.path && now.size == f.size && (!mtime.isValid() || QFileInfo(f.path).lastModified() == mtime);
    return !mtime.isValid() && m_lib->read(f.hashes, 0, 1).size() == 1;
}

QByteArray ShareIndex::rootOf(const SharedFile &f) const
{
    const QByteArray root = m_roots.value(keyOf(f));
    return !root.isEmpty() && m_files.contains(root) ? root : QByteArray();
}

bool ShareIndex::waitsForTree(const SharedFile &f) const
{
    // [net-612] by key: the Shared Files page asks for every file (a pass over 10,000 went through the queue each time)
    return (m_busy && m_reading.path == f.path) || m_queuedPaths.contains(f.path);
}

const SharedRoot *ShareIndex::find(const QByteArray &root) const
{
    const auto it = m_files.constFind(root);
    return it == m_files.constEnd() ? nullptr : &*it;
}

void ShareIndex::next()
{
    if (m_busy || m_queue.isEmpty() || !m_lib) return;
    m_busy = true;
    const SharedFile f = m_reading = m_queue.takeFirst();
    m_queuedPaths.remove(f.path);
    const QPointer<ShareIndex> self(this);
    const quint64 mine = *m_readGen;
    m_hashPool.start([self, f, lib = m_lib, stop = m_stop, gate = m_gate, job = m_job, gen = m_readGen, mine] {
        const auto over = [&] { return *stop || *gen != mine; };   // the program ends, or the file is not shared
        // [ed3k-12] as the library reads the shares: the thread at idle priority for the CPU and the disk, the
        // library's gate between two blocks, the disk cache left to other programs (background::Reader)
        background::lowerThread(background::Level::Idle);
        QByteArray root, values;
        if (gate) gate->onFile(*job, f.path);   // [hash-614b] its job is this file's now: a rename's hold on the last one does not stop it
        bool ok = !gate || !gate->mustWait(*job) || gate->wait(*job);
        // the file the library shares under these hashes, read straight with the reader that leaves the disk
        // cache alone; without a file on the disk (tests) through the library
        SharedFile now;
        const QString path = ok && lib->findByHash(f.hashes, &now) && now.path == f.path ? f.path : QString();
        const QFileInfo before(path);
        QDateTime mtime;                                         // of the file read from the disk
        if (ok && !path.isEmpty() && before.size() == f.size) {
            mtime = before.lastModified();
            background::Reader in(kBlock);
            QByteArray buf(kBlock, Qt::Uninitialized), pending;
            QElapsedTimer clock;
            ok = in.open(path);
            if (ok && gate) gate->onFile(*job, path);   // [hash-612] the disk below it decides how fast too
            clock.start();
            qint64 at = 0;
            hash::Blake3 one;
            while (ok && !over()) {
                if (gate && gate->mustWait(*job)) {             // paused: the file is not held open meanwhile
                    const qint64 from = in.offset();
                    in.close();
                    ok = gate->wait(*job) && in.open(path, from);
                    clock.start();
                    if (!ok) break;
                }
                const qint64 got = in.read(buf.data());
                const qint64 readUs = clock.nsecsElapsed() / 1000;
                if (got < 0) { ok = false; break; }
                if (got) pending.append(buf.constData(), got);
                // whole blocks, the last one shorter
                while (pending.size() >= kBlock || (got == 0 && !pending.isEmpty())) {
                    const QByteArrayView d = QByteArrayView(pending).first(qMin<qsizetype>(kBlock, pending.size()));
                    ++ShareIndex::s_reads;
                    if (f.size > kBlock) values += hash::Blake3::subtreeCv(d, quint64(at / 1024));
                    else one.add(d);
                    at += d.size();
                    pending.remove(0, d.size());
                }
                if (got == 0) break;
                if (gate && !gate->pace(*job, got, clock.nsecsElapsed() / 1000, readUs)) { ok = false; break; }
                clock.start();
            }
            in.close();
            const QFileInfo after(path);
            ok = ok && !over() && at == f.size && after.size() == f.size && after.lastModified() == before.lastModified();
            // a file of two blocks and more: the root is the tree's (one pass over the data, not two)
            if (ok) root = f.size > kBlock ? HashTree(values).root() : one.finish();
        } else if (ok) {
            hash::Blake3 all;
            for (qint64 at = 0; at < f.size && ok; at += kBlock) {
                const qint64 n = qMin(kBlock, f.size - at);
                const QByteArray d = over() ? QByteArray() : lib->read(f.hashes, at, n);
                ok = d.size() == n;
                ++ShareIndex::s_reads;
                all.add(d);
                if (ok && f.size > kBlock) values += hash::Blake3::subtreeCv(d, quint64(at / 1024));
            }
            if (ok) root = all.finish();
        }
        if (!ok) values.clear();
        if (*stop) return;
        QMetaObject::invokeMethod(qApp, [self, f, root, values, gen, mine, mtime] {
            if (!self) return;
            self->m_busy = false;
            self->m_reading = {};
            if (!root.isEmpty() && *gen == mine && self->stillShared(f, mtime)) {
                bool saved = values.isEmpty();
                if (!saved) {
                    QSaveFile t(self->treeFile(root));
                    saved = t.open(QIODevice::WriteOnly) && t.write(values) == values.size() && t.commit();
                }
                if (saved) {
                    self->m_roots.insert(keyOf(f), root);
                    self->m_seen[keyOf(f)] = {self->sweepNow(), 0};   // [audit-611]
                    QFile r(QDir(self->m_dir).filePath(QStringLiteral("roots.txt")));
                    if (r.open(QIODevice::Append)) r.write(keyOf(f) + ' ' + root.toHex() + '\n');
                    self->m_files.insert(root, {root, f});
                    ++self->m_hashedNow;
                    // the last one of the queue at once (tests, a single new file), else at most once a second
                    if (self->m_queue.isEmpty()) {
                        self->m_changeSoon.stop();
                        emit self->changed();
                    } else if (!self->m_changeSoon.isActive()) {
                        self->m_changeSoon.start();
                    }
                }
            }
            self->next();
        });
    });
}

std::shared_ptr<HashTree> ShareIndex::tree(const QByteArray &root)
{
    if (const auto t = m_trees.value(root)) return t;
    const SharedRoot *s = find(root);
    if (!s || s->file.size <= kBlock) return {};
    QFile f(treeFile(root));
    if (!f.open(QIODevice::ReadOnly)) return {};
    auto t = std::make_shared<HashTree>(f.readAll());
    if (t->blocks() != blockCount(s->file.size) || t->root() != root) return {};
    if (m_trees.size() >= 16) m_trees.clear();
    m_trees.insert(root, t);
    return t;
}

void ShareIndex::forget(const QByteArray &root)
{
    m_files.remove(root);
    m_trees.remove(root);
    QFile::remove(treeFile(root));                             // hashed again when the library lists it again
    emit changed();
}

// ---------------------------------------------------------------- publishing
Publisher::Publisher(Node *n, ShareIndex *s, QObject *parent) : QObject(parent), m_node(n), m_share(s)
{
    m_start = Node::now();
    m_nodeId = n->id();
    m_addr = addrKey();
    connect(&m_timer, &QTimer::timeout, this, &Publisher::tick);
    connect(s, &ShareIndex::changed, this, &Publisher::filesChanged);
    connect(n, &Node::addressChanged, this, &Publisher::addressChanged);
}

Publisher::~Publisher() { save(); }   // [small-611] at the end

// [small-611] publish.dat, big-endian: "MXEP" u32 version=1, node ID, i64 written (Unix s);
//   u32 n; n x { target, i64 storedAt, addr }; u32 k; k x { target, u8 part, i64 storedAt, i64 expires, u32 files }
// then the BLAKE3 hash of all before it (a damaged or cut file is not there). Only what the storing nodes still hold
static constexpr quint32 kPubMagic = 0x4D584550, kPubVersion = 1;

void Publisher::setStateFile(const QString &path)
{
    m_stateFile = path;
    load();
}

void Publisher::load()
{
    m_savedSources.clear();
    m_savedWords.clear();
    QFile f(m_stateFile);
    if (m_stateFile.isEmpty() || !f.open(QIODevice::ReadOnly) || f.size() > 64 * 1024 * 1024) return;
    const QByteArray all = f.readAll();
    if (all.size() < 32) return;
    const QByteArray body = all.left(all.size() - 32);
    if (mx::hash::Blake3::hash(body) != all.right(32)) return;  // damaged or cut
    QDataStream ds(body);
    ds.setVersion(QDataStream::Qt_5_15);
    quint32 magic = 0, version = 0, n = 0;
    QByteArray node;
    qint64 written = 0;
    ds >> magic >> version >> node >> written;
    const qint64 now = unixNow();
    if (ds.status() != QDataStream::Ok || magic != kPubMagic || version != kPubVersion || node != m_nodeId || written > now + 600)
        return;                                                // another node's, or from the future: not there
    QHash<QByteArray, Saved> src, words;
    ds >> n;
    for (quint32 i = 0; i < n && ds.status() == QDataStream::Ok; ++i) {
        QByteArray target, addr;
        qint64 at = 0;
        ds >> target >> at >> addr;
        if (target.size() == 16 && at > 0 && at <= now + 600 && at + kSourceLifeSec > now) src.insert(target, {at, 0, addr, 0});
    }
    ds >> n;
    for (quint32 i = 0; i < n && ds.status() == QDataStream::Ok; ++i) {
        QByteArray target;
        quint8 part = 0;
        qint64 at = 0, expires = 0;
        quint32 count = 0;
        ds >> target >> part >> at >> expires >> count;
        if (target.size() == 16 && at > 0 && at <= now + 600 && expires > now && expires <= now + kKeywordMaxLife + 3600)
            words.insert(target + char(part), {at, expires, {}, int(count)});
    }
    if (ds.status() != QDataStream::Ok || !ds.atEnd()) return;
    m_savedSources = src;
    m_savedWords = words;
    for (auto it = words.cbegin(); it != words.cend(); ++it) {   // 10.7: a replacing record signs a later `expires`
        qint64 &e = m_targetFloor[it.key().left(16)];
        e = qMax(e, it->expires);
    }
}

void Publisher::save()
{
    if (m_stateFile.isEmpty() || !m_dirty) return;
    const qint64 now = unixNow();
    QByteArray body;
    {
        QDataStream ds(&body, QIODevice::WriteOnly);
        ds.setVersion(QDataStream::Qt_5_15);
        ds << kPubMagic << kPubVersion << m_nodeId << now;
        QList<std::pair<QByteArray, Saved>> src, words;
        for (const Item &i : std::as_const(m_sources))
            if (i.storedAt > 0 && i.storedAt + kSourceLifeSec > now) src.append({i.target, {i.storedAt, 0, i.addr, 0}});
        for (auto it = m_savedSources.cbegin(); it != m_savedSources.cend(); ++it)
            if (it->storedAt + kSourceLifeSec > now) src.append({it.key(), *it});
        for (const Item &i : std::as_const(m_words))
            if (i.storedAt > 0 && i.expires > now) words.append({i.target + char(i.part), {i.storedAt, i.expires, {}, i.count}});
        for (auto it = m_savedWords.cbegin(); it != m_savedWords.cend(); ++it)
            if (it->expires > now) words.append({it.key(), *it});
        ds << quint32(src.size());
        for (const auto &[t, v] : std::as_const(src)) ds << t << v.storedAt << v.addr;
        ds << quint32(words.size());
        for (const auto &[t, v] : std::as_const(words))
            ds << t.left(16) << quint8(t.size() > 16 ? quint8(t.at(16)) : 0) << v.storedAt << v.expires << quint32(v.count);
    }
    QDir().mkpath(QFileInfo(m_stateFile).absolutePath());
    QSaveFile f(m_stateFile);
    const QByteArray all = body + mx::hash::Blake3::hash(body);
    if (!f.open(QIODevice::WriteOnly) || f.write(all) != all.size() || !f.commit()) return;
    m_dirty = false;
    m_lastSave = Node::now();
}

// [ed3k-614c] issue 63: the relays the records name stand while one of them still holds a reservation of ours (spec
// 10.4 "Own address changed": the Peer changes when every relay in a published list is gone, or a relay comes where
// there was none). Before, any change of the list (a second relay taken, one of two replaced) was another address,
// and every source record was stored again
PeerAddr Publisher::namedAddr() const
{
    PeerAddr a = m_node->ownAddr();
    bool held = false;
    for (const Contact &c : std::as_const(a.relays))
        for (const Contact &n : m_namedRelays) held = held || c.id == n.id;
    if (held) a.relays = m_namedRelays;
    return a;
}

QByteArray Publisher::addrKey() const { return mx::hash::Blake3::hash(namedAddr().rec().encode()).left(16); }

void Publisher::filesChanged()
{
    if (addrKey() != m_addr) addressChanged();                 // [small-611] the address the kept ones are held against
    // [small-611] what we signed and that has ended is held nowhere: forgotten
    for (QHash<QByteArray, qint64> *h : {&m_lastExpires, &m_targetExpires, &m_targetFloor})
        for (auto it = h->begin(); it != h->end();) it = it.value() < unixNow() ? h->erase(it) : std::next(it);
    QHash<QByteArray, Item> had;
    for (const Item &i : std::as_const(m_sources)) had.insert(i.target, i);
    for (const Item &i : std::as_const(m_words)) had.insert(i.target + char(i.part), i);
    int storedBefore = 0, takenNow = 0;                        // [small-611] items stored; taken from publish.dat now
    for (const Item &i : std::as_const(had)) storedBefore += i.storedAt > 0;
    m_sources.clear();
    m_sourceAt.clear();
    m_words.clear();
    QHash<QString, int> words;
    QHash<QByteArray, QStringList> wordsOf;
    // [small-611] a file whose store was kept (publish.dat) keeps its deadline; the others of a start are spread, 20 s
    // a file and 4 h at most (10.4 "Storing many source records" is about many files; "A new file is stored at once")
    const qint64 nowMs = Node::now(), wall = unixNow();
    const bool spreading = s_startSpread > 0 && nowMs < m_start + s_startSpread;
    qint64 unsaved = 0;
    if (spreading)
        for (const SharedRoot &f : m_share->files()) {
            const QByteArray target = fileTarget(f.root);
            const auto h = had.constFind(target);
            unsaved += h == had.cend() ? !m_savedSources.contains(target) : (h->spread && !h->storedAt);
        }
    // [net-612] issue 61: within the start's 4 h, also for files whose trees are read late in it (a large library): before,
    // the window began at each change, so that such a file could wait up to 4 h after its tree was read
    const qint64 window = spreading ? qMin(m_start + s_startSpread - nowMs, unsaved * s_spreadEach) : 0;
    for (const SharedRoot &f : m_share->files()) {
        const QByteArray target = fileTarget(f.root);
        Item i = had.value(target);
        if (!had.contains(target)) {
            if (const auto kept = m_savedSources.constFind(target); kept != m_savedSources.cend()) {
                i.storedAt = kept->storedAt;                   // stored again 4 h after, less 10 min, as after a store
                i.addr = kept->addr;
                i.out = true;
                i.due = nowMs + qMax<qint64>(0, kept->storedAt + 4 * 3600 - 600 - wall) * kSec;
                if (m_node->ownEndpoint().isValid() && kept->addr != m_addr) i.due = nowMs;   // it names another address
                m_savedSources.erase(kept);
                ++takenNow;
            } else if (spreading && window > 0) {
                i.due = nowMs + qint64(QRandomGenerator::global()->bounded(quint64(window)));   // no burst
                i.spread = true;
            }
        }
        i.target = target;
        i.root = f.root;
        m_sources << i;
        const auto known = m_wordsOf.constFind(wordsKey(f));
        const QStringList l = known != m_wordsOf.constEnd() ? *known : publishKeywords(f.file.name);
        wordsOf.insert(wordsKey(f), l);
        for (const QString &w : l) ++words[w];
    }
    m_wordsOf = wordsOf;
    for (auto it = words.cbegin(); it != words.cend(); ++it) {   // (keyword parts: below)
        const QByteArray target = keywordTarget(it.key());
        for (int part = 0; part * 256 < it.value() && part < 64; ++part) {
            const bool fresh = !had.contains(target + char(part));
            Item i = had.value(target + char(part));
            if (const auto kept = m_savedWords.constFind(target + char(part)); fresh && kept != m_savedWords.cend()) {
                i.storedAt = kept->storedAt;                   // [small-611] stored again 2 h before its end (10.3)
                i.expires = kept->expires;
                i.count = kept->count;
                i.due = nowMs + qMax<qint64>(0, kept->expires - kRestoreBeforeEnd - wall) * kSec;
                if (kept->count != it.value()) i.due = qMin(i.due, nowMs + kMin);   // files came or went meanwhile
                m_savedWords.erase(kept);
                ++takenNow;
            }
            const bool grown = !i.word.isEmpty() && i.root != QByteArray::number(it.value());
            i.target = target;
            i.part = part;
            i.word = it.key();
            i.root = QByteArray::number(it.value());           // the number of files under this word
            if (grown) i.due = qMin(i.due, Node::now() + kMin);
            m_words << i;
        }
    }
    std::sort(m_sources.begin(), m_sources.end(), [](const Item &a, const Item &b) { return a.target < b.target; });
    for (qsizetype k = 0; k < m_sources.size(); ++k) m_sourceAt.insert(m_sources.at(k).root, k);   // [net-612] after the sort
    // [small-611] what was kept for a file or word that is not shared now goes (a folder switched off for ed3k, a
    // file unshared while the program was off); not while the list is empty (before the library gave its files)
    const bool dropped = !m_share->files().isEmpty() && (!m_savedSources.isEmpty() || !m_savedWords.isEmpty());
    if (dropped) {
        m_savedSources.clear();
        m_savedWords.clear();
    }
    int storedNow = 0;
    for (const QList<Item> *l : {&m_sources, &m_words})
        for (const Item &x : *l) storedNow += x.storedAt > 0;
    if (storedNow - takenNow < storedBefore || dropped) m_dirty = true;   // publish.dat holds less now
    m_published = 0;
    for (const Item &x : std::as_const(m_sources)) m_published += x.out;
    RecordStore *own = m_node->options().indexNode ? m_node->kad()->records() : nullptr;
    if (own) {                                                 // an index node finds its own files too
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const Endpoint self = m_node->ownEndpoint();
        if (self.isValid()) {
            PeerRec p = m_node->ownAddr().rec();
            for (const Item &i : std::as_const(m_sources)) own->putSource(i.target, m_node->id(), p, {}, self, t);
            for (const Item &i : std::as_const(m_words)) {
                const auto l = signedFor(i.word, i.target, i.part);
                for (const SignedMsg &s : l) own->putKeyword(i.target, 0, s, m_node->quic()->identity().publicKey(), self, t);
            }
        }
    }
}

void Publisher::addressChanged()
{
    // every source record names our address: store them again (spec 10.4 "Own address changed")
    const qint64 t = Node::now();
    // [small-611] only the records that name another address than ours now (also those of the last run); not while
    // we know no address of ours (the first moments of a start)
    m_namedRelays = namedAddr().relays;                        // [ed3k-614c] kept while one of them holds
    m_addr = addrKey();
    // [ed3k-614c] a node behind a router with no endpoint of its own but relays has an address too: its records name
    // the relays (before, a change of them never brought a pass: the records named the old ones for 3 h 50 min)
    if (!m_node->ownEndpoint().isValid() && m_namedRelays.isEmpty()) return;
    // [ed3k-614c] issue 63: the records that name another address are due from m_restoreAt on (dueOf), not moved:
    // back at the address they name they stand, untouched. The first pass of a run at once; a further one once the
    // address has held 10 min (the wait starts again at each change), never more than 1 h after the first change
    // since the last pass made. An address that comes and goes costs nothing while it does, then one pass; the pace
    // of one lookup a second bounds it as all stores. Before, each change set the next pass a doubling wait (up to
    // 4 h) after the last one SET, also while one was waiting: changes in a row parked every file for hours, and a
    // flap of a moment (A, B, A) stored again records good for A. A store on its way names the address it began
    // with: counted as naming another one
    if (m_restoreAt && m_restoreAt <= t) {                     // the last pass was made
        m_restoreMade = true;
        m_unsettledFrom = 0;
    }
    bool other = false;
    for (const Item &i : std::as_const(m_sources)) other = other || i.running || (i.storedAt > 0 && i.addr != m_addr);
    if (!other) {
        m_restoreAt = m_unsettledFrom = 0;
        return;
    }
    if (!m_unsettledFrom) m_unsettledFrom = t;
    m_restoreAt = m_restoreMade ? qMin(t + 10 * kMin, m_unsettledFrom + kHour) : t;
}

// [ed3k-614c] a source record that names another address than ours: due at the pass at the latest (a keyword record
// names none). The first deadlines of a start stay spread
qint64 Publisher::dueOf(const Item &i) const
{
    // [ed3k-614d] a store of the pass that failed waits its 10 min, as any failed store (before, it was due again at the
    // pass's time, every second: 1 lookup a second without end, each with the other records of the pass along)
    if (m_restoreAt && i.word.isEmpty() && !i.spread && i.storedAt > 0 && i.addr != m_addr && !(i.failed && i.due > Node::now()))
        return qMin(i.due, m_restoreAt);
    return i.due;
}

qint64 Publisher::unixNow() { return QDateTime::currentSecsSinceEpoch() + s_clockShift; }

qint64 Publisher::keywordDueIn(const QString &word) const
{
    for (const Item &i : m_words)
        if (i.word == word) return i.due - Node::now();
    return -1;
}

Publisher::SourceRecord Publisher::sourceRecord(const QByteArray &root) const
{
    // [net-612] by key: asked for every file by the Shared Files page (before, a pass over 10,000 files took 349 ms)
    if (const auto at = m_sourceAt.constFind(root); at != m_sourceAt.cend()) {
        const Item &i = m_sources.at(*at);
        SourceRecord r;
        r.known = true;
        // [small-611] our address. [ed3k-614c] its life at the holders counted on the clock that counts sleep and no
        // setting of the wall clock (a store of the last run: by the wall clock, the one there is)
        const bool alive = i.storedAwake ? Kad::awakeNow() - i.storedAwake < kSourceLifeSec * kSec
                                         : unixNow() < i.storedAt + kSourceLifeSec;
        r.stored = i.storedAt > 0 && i.addr == m_addr && alive;
        r.storedAt = i.storedAt;
        r.due = dueOf(i);
        r.spread = i.spread;
        r.failed = i.failed;
        return r;
    }
    return {};
}

qint64 Publisher::sourceDueIn(const QByteArray &root) const
{
    const auto at = m_sourceAt.constFind(root);
    return at == m_sourceAt.cend() ? -1 : dueOf(m_sources.at(*at)) - Node::now();
}

QList<QByteArray> Publisher::rootsFor(const QString &word, int part) const
{
    QList<QByteArray> roots;                                   // in the order of their roots, so parts stay apart
    for (const SharedRoot &f : m_share->files())
        if (m_wordsOf.value(wordsKey(f)).contains(word)) roots << f.root;
    std::sort(roots.begin(), roots.end());
    return roots.mid(qsizetype(part) * 256, 256);
}

QList<SignedMsg> Publisher::signedFor(const QString &word, const QByteArray &target, int part) const
{
    QList<SignedMsg> l;
    const auto roots = rootsFor(word, part);
    for (const QByteArray &root : roots) {
        const SignedMsg s = recordFor(root, target);
        if (!s.body.isEmpty()) l << s;
    }
    return l;
}

SignedMsg Publisher::recordFor(const QByteArray &root, const QByteArray &target) const
{
    {
        const SharedRoot *found = m_share->find(root);
        if (!found) return {};
        const SharedRoot &f = *found;
        RecordMsg r;
        const qint64 now = unixNow();
        qint64 expires = now + signedLifeAt(now);              // 24 h, from 2026-12-20 7 days (10.3)
        // [small-611] 10.7 (spec 4e0a596): a record that replaces our own one is newer only with a later `expires`:
        // two signings in one second, or the clock set back, sign the last one + 1 s; not further than an hour past
        // the lifetime (a storing node's bound): a clock set back by more, or 7 days back to 24 h, signs as now (the
        // later record held stays valid until its own end)
        qint64 &last = m_lastExpires[target + f.root];
        last = qMax(last, m_targetFloor.value(target));        // also what the last run signed there (publish.dat)
        if (last >= expires && last + 1 <= expires + 3600) expires = last + 1;
        last = expires;
        qint64 &mostThere = m_targetExpires[target];
        mostThere = qMax(mostThere, expires);
        r.expires = quint64(expires);
        r.file.emplace();
        r.file->root = f.root;
        r.file->size = quint64(f.file.size);
        r.file->name = f.file.name;
        r.file->ed2k = f.file.hashes.ed2k;                     // computed by the library over the complete file
        r.file->sources = 1;
        r.file->duration = f.file.durationSec > 0 ? quint32(f.file.durationSec) : 0;
        r.file->bitrate = f.file.bitrateKbps > 0 ? quint32(f.file.bitrateKbps) : 0;
        SignedMsg s;
        s.body = r.encode();
        s.sigs = {{1, m_node->quic()->identity().sign(signedInput(Kind::Keyword, target, s.body))}};
        if (r.file->name.toUtf8().size() <= 255 && signedSize(s) <= 1024) return s;
    }
    return {};
}

// [small-611] at most kMaxLookups at a time and one new a second; a keyword never before a source that is due
void Publisher::tick()
{
    // [ed3k-614c] issue 63: the computer slept. Node::now() stops then on Linux and macOS, the holders' clocks do not;
    // Kad::awakeNow() counts sleep everywhere (CLOCK_BOOTTIME, GetTickCount64, macOS CLOCK_MONOTONIC). What the gap
    // between the two grew by since the most it was is a sleep: every deadline comes that much sooner. No threshold,
    // so short sleeps add up; the wall clock plays no part, so setting it moves nothing. Where Node::now() runs on
    // in a sleep the gap does not grow, and nothing needs to move
    const qint64 nowMs = Node::now(), gap = Kad::awakeNow() - nowMs;
    if (m_awakeGapKnown && gap > m_awakeGap) slept(gap - m_awakeGap, nowMs);
    if (!m_awakeGapKnown || gap > m_awakeGap) m_awakeGap = gap;   // (either may be the larger: no sign assumed)
    m_awakeGapKnown = true;
    if (addrKey() != m_addr) addressChanged();                 // [small-611] also a change the node does not signal
    if (m_restoreAt && nowMs >= m_restoreAt) {                 // [ed3k-614c] the pass is made: a new wait from here
        m_restoreMade = true;
        m_unsettledFrom = 0;
    }
    if (m_dirty && Node::now() - m_lastSave >= kMin) save();
    if (m_running >= kMaxLookups || !m_node->kad()->canStore()) return;
    const qint64 t = Node::now();
    const auto first = [this, t](const QList<Item> &l) {
        int best = -1;
        for (int i = 0; i < l.size(); ++i)
            if (!l[i].running && dueOf(l[i]) <= t && (best < 0 || dueOf(l[i]) < dueOf(l[best]))) best = i;
        return best;
    };
    const int s = m_node->sourceReachable() ? first(m_sources) : -1;
    if (s >= 0) return storeSource(s);
    if (const int w = first(m_words); w >= 0) storeKeyword(w);
}

// [ed3k-614c] issue 63: the computer slept `ms`: the holders' clocks ran on, ours (Node::now()) did not. Every deadline
// to come is that much sooner, none before now (before, a file whose record had ended in the sleep showed "waiting for
// its turn" for up to 3 h 50 min and was on no node)
void Publisher::slept(qint64 ms, qint64 nowMs)
{
    for (QList<Item> *l : {&m_sources, &m_words})
        for (Item &i : *l)
            if (i.due > nowMs) i.due = qMax(nowMs, i.due - ms);
}

void Publisher::storeSource(int i)
{
    m_mostRunning = qMax(m_mostRunning, ++m_running);
    ++m_lookups;
    ++m_sourceLookups;
    m_sources[i].spread = false;
    m_sources[i].running = true;
    const QByteArray target = m_sources[i].target;
    const QByteArray addr = addrKey();                         // [small-611] the address this record names
    KadRequestMsg op;
    op.target = target;
    op.kind = int(Kind::Source);
    op.store.emplace();
    op.store->source = m_node->ownAddr().rec();
    const SharedRoot *f = m_share->find(m_sources[i].root);
    if (f && f->file.name.toUtf8().size() <= 255) op.store->fileNames << f->file.name;
    const auto done = [this, addr](const QByteArray &t, bool ok) {
        // [ed3k-614c] issue 63: our address may have changed while the store ran (the first seconds of a start, before
        // the node knows its outside address): the record names the old one and is due at the pass (dueOf;
        // addressChanged() counted the store on its way). Before, it was parked 3 h 50 min with the old address
        for (Item &x : m_sources) {
            if (x.target != t) continue;
            x.due = Node::now() + (ok ? 4 * kHour - 10 * kMin : 10 * kMin);
            x.out = x.out || ok;
            x.failed = !ok;
            if (ok) {
                x.storedAt = unixNow();
                x.storedAwake = Kad::awakeNow();
                x.addr = addr;
                m_dirty = true;
            }
        }
        m_published = 0;
        for (const Item &x : std::as_const(m_sources)) m_published += x.out;
    };
    // [hot-603] the callbacks check the publisher's own life too (the node's shutdown calls none of them)
    const QPointer<Publisher> self(this);
    m_node->kad()->lookup(op, {}, [this, self, op, target, done](const Kad::Result &r) {
        if (!self) return;
        --m_running;
        for (Item &x : m_sources)
            if (x.target == target) x.running = false;
        // stored once a responsible node answered other than BUSY or DECLINED, REJECTED and OLDER included, or
        // 4 distinct nodes declined it (10.4 "Deadline"); else (no answer, BUSY only, fewer declining) again in 10 min
        done(target, r.settled());
        // the files whose place is close to this one go along with it, in one request to every node, and to the
        // one index node logged in to (11: one, not every one connected; second audit, 10)
        QList<Contact> to = r.closest;
        const auto index = m_node->kad()->indexNodes().mid(0, 1);
        QByteArray furthest;
        for (const Contact &c : r.closest)
            furthest = qMax(furthest, distance(routingId(c.id, c.ep, m_node->named()), target));
        KadRequestMsg more = op;
        more.want = 0;
        more.store->also.clear();
        for (const Contact &c : index)
            if (!to.contains(c)) to << c;
        const bool onlyIndex = r.closest.isEmpty();
        const qint64 soon = Node::now() + 2 * kHour;
        while (more.store->fileNames.size() < 1) more.store->fileNames << QString();
        QList<QByteArray> due;                                 // [ed3k-614d] the records along that were due
        for (const Item &x : std::as_const(m_sources)) {
            if (x.target == target || x.running || dueOf(x) > soon || more.store->also.size() >= 256 * 16) continue;
            if (!onlyIndex && !(distance(x.target, target) < furthest)) continue;
            if (dueOf(x) <= Node::now()) due << x.target;
            more.store->also += x.target;
            const SharedRoot *g = m_share->find(x.root);
            more.store->fileNames << (g && g->file.name.toUtf8().size() <= 255 ? g->file.name : QString());
        }
        if (more.store->also.isEmpty()) return;
        const auto counts = std::make_shared<QHash<QByteArray, int>>();
        const int need = qMin<int>(4, int(to.size()));
        // [ed3k-614d] a record that was due and went along is a try of its own: not stored by the end of the batch, it
        // waits 10 min as a failed store. Before, it went along again in every batch and was due at every tick
        const auto left = std::make_shared<int>(0);
        // [rev2 ed3k-614d] only a record that still waits: one a lookup of its own stored meanwhile (due later), or
        // whose own lookup runs now (that one decides), is not marked failed by the end of the batch
        const auto over = [this, self, counts, need, done, due] {
            if (!self) return;
            for (const QByteArray &t : due) {
                if (counts->value(t) >= need) continue;
                for (const Item &x : std::as_const(m_sources))
                    if (x.target == t) {
                        if (!x.running && dueOf(x) <= Node::now()) done(t, false);
                        break;
                    }
            }
        };
        for (const Contact &c : std::as_const(to)) {
            QuicConn *conn = m_node->connectionTo(c.id);
            if (!conn) continue;
            ++*left;
            m_node->request(conn, Msg::KadRequest, more.encode(), 10000,
                            [self, counts, need, done, left, over, also = more.store->also](int type, const QByteArray &b) {
                KadAnswerMsg a;
                if (self && type == int(Msg::KadAnswer) && a.parse(b) && a.responsible) {
                    for (qsizetype k = 0; k < also.size() / 16; ++k) {
                        const QByteArray t = also.mid(k * 16, 16);
                        const quint64 v = a.results.value(k + 1, 0);    // missing entries read STORED
                        const bool told = v == quint64(Stored) || v == quint64(Rejected) || v == quint64(Older);
                        if (told && ++(*counts)[t] == need) done(t, true);   // REJECTED, OLDER: any node would answer so
                    }
                }
                if (--*left == 0) over();
            });
        }
        if (*left == 0) over();
    });
}

void Publisher::storeKeyword(int i)
{
    const QByteArray target = m_words[i].target;
    KadRequestMsg op;
    op.target = target;
    op.kind = int(Kind::Keyword);
    op.store.emplace();
    const int part = m_words[i].part;
    op.store->files = signedFor(m_words[i].word, target, part);
    if (op.store->files.isEmpty()) {
        m_words[i].due = Node::now() + 20 * kHour;
        return;
    }
    m_mostRunning = qMax(m_mostRunning, ++m_running);
    ++m_lookups;
    m_words[i].running = true;
    const QString word = m_words[i].word;
    // on Kad at level 0 only (10.8); at the index node by each file's level there (11, keyword-load.md 3)
    const QPointer<Publisher> self(this);                     // [hot-603] as in storeSource()
    m_node->kad()->lookup(op, {}, [this, self, target, part, word](const Kad::Result &r) {
        if (!self) return;
        const auto finish = [this, target, part](bool counted, bool full) {
            --m_running;
            for (Item &x : m_words) {
                if (x.target != target || x.part != part) continue;
                x.running = false;
                x.failed = !counted;                           // [maps-1]
                if (counted) x.full = full;                    // else what the last store came to still holds
                // judged over the nodes not answering BUSY, DECLINED or REJECTED; none: again in 10 min (10.3
                // "Publisher")
                // again 2 h before the records end (10.3 "7-day switch": 22 h, from 2026-12-20 7 days less 2 h)
                x.due = Node::now() + (counted ? (signedLifeAt(unixNow()) - kRestoreBeforeEnd) * 1000 : 10 * kMin);
                if (counted) {                                 // [small-611] kept in publish.dat
                    x.storedAt = unixNow();
                    x.expires = m_targetExpires.value(target, unixNow() + signedLifeAt(unixNow()));
                    x.count = x.root.toInt();
                    m_dirty = true;
                }
            }
        };
        // keyword-load.md 3: counted are STORED, OLDER and FULL; 4 distinct nodes answering DECLINED or REJECTED
        // settle it too (next refresh); otherwise again in 10 min. REJECTED counts no more than that here, unlike
        // for a SOURCE (10.8)
        if (m_node->kad()->indexNodes().isEmpty()) return finish(r.settled(), !r.stored && r.full);
        storeAtIndex(word, rootsFor(word, part), [finish, r](bool counted, bool placed) {
            finish(r.settled() || counted, !r.stored && !placed && (r.full || counted));   // counted, none placed: FULL
        });
    }, false);
}

void Publisher::useIndexNode(const QByteArray &id)
{
    if (id == m_levelsAt) return;
    m_levels.clear();
    m_levelsAt = id;
}

void Publisher::storeAtIndex(const QString &word, const QList<QByteArray> &roots, const std::function<void(bool, bool)> &done)
{
    if (const QList<Contact> index = m_node->kad()->indexNodes(); !index.isEmpty()) useIndexNode(index[0].id);
    struct Job { int level; QList<QByteArray> roots; bool up; };
    struct State { QList<Job> jobs; QSet<QByteArray> placed; bool counted = false; };
    auto st = std::make_shared<State>();
    QHash<int, QList<QByteArray>> up, here;
    for (const QByteArray &r : roots) {
        const int l = levelOf(word, r);
        (l > 0 ? up[l - 1] : here[0]) << r;
    }
    for (auto it = up.cbegin(); it != up.cend(); ++it) st->jobs << Job{it.key(), it.value(), true};   // step 1
    for (auto it = here.cbegin(); it != here.cend(); ++it) st->jobs << Job{it.key(), it.value(), false};
    const QPointer<Publisher> self(this);
    // the request on its way holds the next step; the step itself only a weak pointer, so nothing is left over
    auto next = std::make_shared<std::function<void()>>();
    *next = [self, st, word, done, weak = std::weak_ptr<std::function<void()>>(next)] {
        const auto next = weak.lock();
        if (!self || !next) return;
        if (st->jobs.isEmpty()) return done(st->counted, !st->placed.isEmpty());
        const Job job = st->jobs.takeFirst();
        const QList<Contact> index = self->m_node->kad()->indexNodes();
        QuicConn *conn = index.isEmpty() ? nullptr : self->m_node->connectionTo(index[0].id);
        KadRequestMsg op;
        op.kind = int(Kind::Keyword);
        op.level = quint32(job.level);
        op.target = keywordTarget(word, job.level);
        op.store.emplace();
        QList<QByteArray> sent;
        for (const QByteArray &r : job.roots) {
            const SignedMsg s = self->recordFor(r, op.target);
            if (s.body.isEmpty()) continue;
            op.store->files << s;
            sent << r;
        }
        if (!conn || sent.isEmpty()) return (*next)();
        self->m_node->request(conn, Msg::KadRequest, op.encode(), 10000, [self, st, word, job, sent, next](int type, const QByteArray &b) {
            if (!self) return;
            KadAnswerMsg a;
            QList<QByteArray> full;
            if (type == int(Msg::KadAnswer) && a.parse(b) && a.responsible) {
                for (int k = 0; k < sent.size(); ++k) {
                    const quint64 v = a.results.value(k, quint64(Stored));         // missing entries read STORED
                    const QString key = word + '\n' + sent[k].toHex();
                    if (v == quint64(Stored) || v == quint64(Older)) {             // placed: one node, so all of them
                        st->counted = true;
                        st->placed.insert(sent[k]);
                        self->m_levels.insert(key, job.level);
                        if (!job.level) self->m_levels.remove(key);
                    } else if (v == quint64(Full)) {
                        st->counted = true;
                        full << sent[k];
                    }
                    // BUSY, REJECTED, DECLINED: the level stays, again at the next refresh
                }
            }
            if (job.up) {                                      // not placed one level up: at its own level, step 2
                QList<QByteArray> stay;
                for (const QByteArray &r : job.roots)
                    if (!st->placed.contains(r)) stay << r;
                if (!stay.isEmpty()) st->jobs << Job{job.level + 1, stay, false};
            } else if (!full.isEmpty() && job.level < 15) {    // step 3: a full level, one down
                for (const QByteArray &r : std::as_const(full)) self->m_levels.insert(word + '\n' + r.toHex(), job.level + 1);
                st->jobs << Job{job.level + 1, full, false};
            }
            (*next)();
        });
    };
    (*next)();
}

// ---------------------------------------------------------------- uploads
Uploads::Uploads(Node *n, ShareIndex *s, const PluginContext &ctx, QObject *parent) : QObject(parent), m_node(n), m_share(s), m_ctx(ctx)
{
    connect(&m_timer, &QTimer::timeout, this, &Uploads::tick);
    m_timer.start(1000);
    m_retry.setSingleShot(true);
    m_retry.setTimerType(Qt::PreciseTimer);
    connect(&m_retry, &QTimer::timeout, this, &Uploads::retry);
    if (ctx.uploadSlots) connect(ctx.uploadSlots, &UploadSlots::slotsFreed, this, &Uploads::promote);
    if (s) connect(s, &ShareIndex::changed, this, &Uploads::sharesChanged);   // [net-611]
}

// [net-611] a file that left the list (unshared, or its folder switched off for ed3k): its uploads, running or queued,
// end now with the reason, as on the other networks (before, at the downloader's next request: "Protocol error"). The
// downloader is told DENIED: while one of its HashRequests is unanswered a bare NOT_FOUND would not close (12.1)
void Uploads::sharesChanged()
{
    QList<QByteArray> gone;
    for (auto it = m_ups.cbegin(); it != m_ups.cend(); ++it)
        if (!it->root.isEmpty() && !m_share->find(it->root)) gone << it.key();
    for (const QByteArray &peer : std::as_const(gone)) {
        Up *u = of(peer);
        if (!u) continue;
        const TypedText why = goneText(*u);
        if (u->x && u->x->stream()) u->x->error(Err::Denied);
        drop(peer, why, true);
    }
}

TypedText Uploads::goneText(const Up &u) const
{
    return m_ctx.library && m_ctx.library->offHere(u.hashes) ? MX_TT("Stopped: its folder is switched off for this network")
                                                              : MX_TT("No longer shared");
}

Uploads::~Uploads() { stopAll(); }

Uploads::Up *Uploads::of(const QByteArray &peer)
{
    const auto it = m_ups.find(peer);
    return it == m_ups.end() ? nullptr : &*it;
}

int Uploads::active() const
{
    int n = 0;
    for (const Up &u : m_ups) n += u.slot;
    return n;
}

int Uploads::waiting() const { return int(m_ups.size()) - active(); }

int Uploads::rank(const Up &u) const
{
    int r = 1;
    for (const Up &o : m_ups) r += !o.slot && (o.queued < u.queued || (o.queued == u.queued && o.id < u.id));
    return u.slot ? 0 : r;
}

void Uploads::accept(Exchange *x, QuicConn *c, const QByteArray &body)
{
    FileRequestMsg m;
    if (!m.parse(body) || m.root.size() != 32) return x->error(Err::Malformed);
    // 12.1 (spec 334c62b): "While a HashRequest is unanswered on the stream, an uploader closing the stream with a
    // file-level error MUST answer the pending HashRequest first or close with DENIED/MALFORMED (never bare
    // NOT_FOUND/BUSY)". A HashRequest that came behind the FileRequest is unanswered: then DENIED (fifth fix round:
    // only then, other frames behind it change nothing)
    const auto hashPending = [x] {
        if (x->stream()) x->reader.feed(x->stream()->readAll());
        int type = 0;
        QByteArray b;
        while (x->reader.next(&type, &b) == FrameReader::Frame)
            if (type == int(Msg::HashRequest)) return true;
        return false;
    };
    const auto closing = [&](Err e, quint32 retryAfter = 0) { return hashPending() ? x->error(Err::Denied) : x->error(e, retryAfter); };
    if (!m_share->find(m.root)) return closing(Err::NotFound);
    const QByteArray peer = c->peerId();
    Up *u = of(peer);
    const bool known = u;
    QPointer<Exchange> old;
    if (!u) {
        if (m_ups.size() >= maxQueue) return closing(Err::Busy, 1800);
        Up n;
        n.host = groupKey(c->remote(), Group::Host);
        n.site = groupKey(c->remote(), Group::Site);
        n.exempt = privateExempt && m_node->named() && isPrivate(c->remote());
        // 12.5 (spec 334c62b): at most 16 entries per host and 64 per site, BUSY beyond
        if (!n.exempt) {
            int host = 0, site = 0;
            for (const Up &o : std::as_const(m_ups)) {
                host += o.host == n.host;
                site += o.site == n.site;
            }
            // the queue's size is the uploader's (12.5 sets only the 16 and 64): one site stays under half of it,
            // so two sites never fill it (fourth fix round, 9)
            if (host >= entriesPerHost || site >= qMin(entriesPerSite, qMax(1, (maxQueue - 1) / 2))) return closing(Err::Busy, 60);
        }
        n.id = QStringLiteral("ed3k-%1").arg(m_next++);
        n.peer = peer;
        const Place pl = m_places.take(peer);
        n.queued = pl.until > Node::now() ? pl.queued : Node::now();   // back within 30 min: the old place
        u = &*m_ups.insert(peer, n);
    } else if (u->x && u->x->stream()) {
        old = u->x;                                            // another file: the new stream replaces the old one
        QObject::disconnect(old->stream(), nullptr, this, nullptr);
    }
    const QByteArray unsent = u->block.mid(u->at);             // the block being sent is finished on the old stream
    u->x = x;
    u->c = c;
    u->root = m.root;
    if (const SharedRoot *sr = m_share->find(m.root)) u->hashes = sr->file.hashes;
    u->want.clear();
    u->block.clear();
    u->sentAt.clear();
    u->at = 0;
    u->reading = false;
    u->readToken = 0;
    const qint64 held = u->holdUntil ? Node::now() - u->holdSince : 0;
    u->holdUntil = 0;                                          // a held slot goes on (12.5)
    u->mustAnswer = u->pinged = u->lateAnswer = false;
    u->barrierMark = 0;
    u->have = m.have.value_or(QByteArray());
    // a slot holder that changes files (one stream per uploader: its downloads take turns) is not asking for
    // anything by that: the slot goes when the peer as a whole asked nothing for 30 s. During a hold that rule
    // does not run (12.5): the time held is not counted (second audit, 10: a new stream late in the hold)
    if (!known || !u->slot) u->lastWant = Node::now();
    else u->lastWant = qMin(Node::now(), u->lastWant + held);
    u->lastPing = Node::now();
    connect(x->stream(), &QuicStream::readyRead, this, [this, peer] { message(peer); });
    connect(x->stream(), &QuicStream::drained, this, [this, peer] { pump(peer); });
    connect(x->stream(), &QuicStream::failed, this, [this, peer, c = QPointer<QuicConn>(c)] {
        streamEnded(peer, !c || c->isClosed());
    });
    noteAsker(peer, m.root, c, m);                             // [ed3k-avail]
    status(u, true, m.brief, m.wantSources);
    if (old && old->stream()) {                                // closed only after the new one is answered
        if (!unsent.isEmpty()) {                               // counted as finishBlock does (second fix round, N5)
            old->stream()->write(unsent);
            countWritten(*u, unsent.size());
        }
        old->holdFrames(false);
        old->stream()->leave();
    }
    promote();
    if ((u = of(peer))) message(peer);
}

// [ed3k-avail] 12.1, source exchange: "Sources in FileStatus MUST be peers uploader itself had a verified connection
// with for this file in the last hour", each with its observed endpoint and at most 2 relays. Of those, the ones
// that said in their FileRequest that they hold a piece (a downloader that holds nothing is no source), newest
// first, never the asker; at most what it asked for and 50
void Uploads::noteAsker(const QByteArray &peer, const QByteArray &root, QuicConn *c, const FileRequestMsg &m)
{
    if (!c || root.size() != 32) return;
    QHash<QByteArray, Seen> &seen = m_seen[root];
    if (!seen.contains(peer) && seen.size() >= 256) {          // bounded: the one seen longest ago goes
        auto oldest = seen.begin();
        for (auto it = seen.begin(); it != seen.end(); ++it) if (it->at < oldest->at) oldest = it;
        seen.erase(oldest);
    }
    Seen &x = seen[peer];
    x.at = Node::now();
    x.rec.id = peer;
    x.rec.ep4 = c->remote().v4() ? c->remote().wire() : QByteArray();
    if (m.relays4) x.rec.relays4 = m.relays4->left(2 * 22);
    if (m.have) x.holds = std::any_of(m.have->cbegin(), m.have->cend(), [](char b) { return b != 0; });
}

QList<PeerRec> Uploads::sourcesFor(const QByteArray &root, const QByteArray &asker, quint32 want)
{
    m_sourcesSent.insert(asker + root, Node::now());
    QList<const Seen *> l;
    const auto it = m_seen.find(root);
    if (it == m_seen.end()) return {};
    it->removeIf([](const auto &e) { return Node::now() - e.value().at > 3600 * Node::second(); });
    for (const Seen &x : std::as_const(*it))
        if (x.holds && x.rec.id != asker && !m_node->banned(x.rec.id)) l << &x;
    std::sort(l.begin(), l.end(), [](const Seen *a, const Seen *b) { return a->at > b->at; });
    QList<PeerRec> out;
    for (const Seen *x : std::as_const(l)) {
        if (out.size() >= qsizetype(qMin<quint32>(want, 50))) break;
        out << x->rec;
    }
    return out;
}

void Uploads::status(Up *u, bool full, bool brief, quint32 wantSources)
{
    const SharedRoot *f = m_share->find(u->root);
    if (!u->x || !f) return;
    FileStatusMsg s;
    if (wantSources) s.sources = sourcesFor(u->root, u->peer, wantSources);   // [ed3k-avail]
    if (full) {
        s.size = quint64(f->file.size);
        s.have = QByteArray();                                 // missing bits are 1: the complete file
        if (!brief) {
            s.name = f->file.name.left(200);
            s.ed2k = f->file.hashes.ed2k;
        }
    }
    if (const auto h = haveOf(u->root, f->file.size)) s.have = h;
    s.rank = quint32(rank(*u));
    s.recheck = 0;                                             // who waits here stays connected
    u->x->send(Msg::FileStatus, s.encode());
    if (s.have && !s.have->isEmpty()) u->havePending = false;  // told now (L3)
    report(*u);
}

void Uploads::message(const QByteArray &peer)
{
    Up *u = of(peer);
    while (u && u->x && u->x->stream()) {
        QuicStream *q = u->x->stream();
        u->x->reader.feed(q->readAll());
        int type = 0;
        QByteArray body;
        const auto r = u->x->reader.next(&type, &body);
        if (r == FrameReader::NeedMore) {
            if (q->atEnd()) streamEnded(peer, false);
            return;
        }
        const auto refuse = [&](Err e) {                       // the place is kept 30 min (12.2)
            u->x->error(e);
            drop(peer, MX_TT("Protocol error"), true);
        };
        if (r == FrameReader::Unsupported) return refuse(Err::Unsupported);
        if (r != FrameReader::Frame) return refuse(Err::Malformed);
        const SharedRoot *f = m_share->find(u->root);
        // no longer shared: DENIED, not NOT_FOUND, which answering a HashRequest would not close the stream (12.1,
        // spec 334c62b: while one is unanswered, never a bare NOT_FOUND or BUSY that closes)
        if (!f) {   // [net-611] with its reason, not "Protocol error"
            u->x->error(Err::Denied);
            return drop(peer, goneText(*u), true);
        }
        const qint64 size = f->file.size;
        switch (Msg(type)) {
        case Msg::FileRequest: {
            FileRequestMsg m;
            if (!m.parse(body)) return refuse(Err::Malformed);
            u->pinged = false;
            // 12.2 (spec 334c62b): only a FileRequest after the FileStatus taking the slot was acknowledged ends the
            // barrier; one before may have crossed it (asked again by a ping, tick())
            if (u->mustAnswer && !barrierAcked(*u)) u->lateAnswer = true;
            else u->mustAnswer = u->lateAnswer = false;
            if (m.have) u->have = *m.have;
            // 12.5: the slot and the entry go when it arrives, no hold (fourth fix round, 10: not at the stream's end)
            if (m.done) return drop(peer, MX_TT("Finished"), false);
            // [ed3k-avail] 12.1: a later FileRequest is answered when it asks for sources, at most once per 10 min
            noteAsker(peer, u->root, u->c, m);
            const auto sent = m_sourcesSent.constFind(peer + u->root);
            if (m.wantSources && (sent == m_sourcesSent.cend() || Node::now() - *sent >= 600 * Node::second())) {
                FileStatusMsg s;
                s.sources = sourcesFor(u->root, peer, m.wantSources);
                u->x->send(Msg::FileStatus, s.encode());
            }
            break;
        }
        case Msg::BlockRequest: {
            BlockRequestMsg m;
            if (u->mustAnswer) break;                          // crossed the message that took the slot
            if (!m.parse(body)) return refuse(Err::Malformed);
            // the block being read or sent is outstanding too (12.2)
            const int busy = u->reading || !u->block.isEmpty() ? 1 : 0;
            if (!u->slot || u->want.size() + busy + m.offset.size() > kMaxOutstanding) return refuse(Err::Denied);
            bool notHeld = false;
            // third audit, L5 (12.2): a block named twice in the request, or the block being read or sent (outstanding
            // too), is MALFORMED as well
            qint64 current = -1;
            if (u->reading && m_reads.contains(u->readToken)) current = m_reads.value(u->readToken).offset;
            else if (!u->block.isEmpty()) current = qint64(u->blockOffset);
            QSet<quint64> named;
            for (int i = 0; i < m.offset.size(); ++i) {
                const quint64 off = m.offset[i];
                const QPair<quint64, quint32> w(off, quint32(m.length[i]));
                if (off % quint64(kBlock) || off >= quint64(size) || m.length[i] != quint64(blockLength(size, qint64(off) / kBlock))
                    || u->want.contains(w) || named.contains(off) || qint64(off) == current)
                    return refuse(Err::Malformed);
                named.insert(off);
                if (held(u->root, off)) u->want << w;
                else notHeld = true;                           // not sent, not outstanding; told by `have` at once
            }
            if (notHeld) {
                FileStatusMsg s;
                s.have = haveOf(u->root, size).value_or(QByteArray());
                u->x->send(Msg::FileStatus, s.encode());
            }
            u->lastWant = Node::now();
            pump(peer);
            break;
        }
        case Msg::HashRequest: {
            HashRequestMsg m;
            const qint64 n = blockCount(size);
            if (!m.parse(body) || n <= 1 || m.count == 0 || m.count > 32000 || m.first > quint64(n) || m.count > quint64(n) - m.first)
                return refuse(Err::Malformed);
            const qint64 sent = lastDay(m_valuesSent, peer + u->root);
            const auto t = m_share->tree(u->root);
            // third audit, H1 (spec d674522): a BUSY says when the request would fit (retry_after)
            qint64 wait = 0;
            if (t && sent + m.count > 2 * n) wait = dayWait(m_valuesSent, peer + u->root, sent + qint64(m.count) - 2 * n);
            else if (t && !u->exempt) wait = valuesWait(u->host, u->site, qint64(m.count));
            if (!t || wait) {
                ErrorMsg e;
                e.code = t ? Err::Busy : Err::NotFound;
                e.retryAfter = quint32(qMin<qint64>(wait, 24 * 3600));
                u->x->send(Msg::Error, e.encode());            // does not close the stream
                break;
            }
            addNow(m_valuesSent, peer + u->root, m.count);
            HashAnswerMsg a;
            a.cvs = t->values(qint64(m.first), m.count);
            a.proof = t->proof(qint64(m.first), m.count);
            u->x->send(Msg::HashAnswer, a.encode());
            break;
        }
        case Msg::BadBlock: {
            BlockMsg m;                                        // the same first field: the offset; never answered
            if (m.parse(body)) badBlock(peer, m.offset);
            break;
        }
        case Msg::Error:
            return drop(peer, MX_TT("Finished"));
        default:
            return refuse(Err::Unsupported);
        }
        u = of(peer);
    }
}

void Uploads::pump(const QByteArray &peer)
{
    Up *u = of(peer);
    if (!u || !u->x || !u->x->stream()) return;
    QuicStream *q = u->x->stream();
    while (q->pending() < 128 * 1024) {
        if (u->block.isEmpty()) {
            if (u->want.isEmpty() || u->reading) return;
            const SharedRoot *f = m_share->find(u->root);
            if (!f) return drop(peer, goneText(*u));   // [net-611] (or its folder is switched off for ed3k)
            // the disk is read away from the main thread; the block comes back as it is sent
            const auto w = u->want.takeFirst();
            if (!held(u->root, w.first)) {                      // its piece became unreadable meanwhile: told now
                tellHave(u, w.first);
                if (!(u = of(peer)) || !u->x || !u->x->stream()) return;
                continue;
            }
            u->reading = true;
            const int token = ++m_nextRead;
            u->readToken = token;
            m_reads.insert(token, Read{u->root, qint64(w.first), peer});
            const QPointer<Uploads> self(this);
            const QPointer<Exchange> x = u->x;
            // a hung disk: not read within 45 s of the read starting (not of its queueing behind hashing) counts
            // as unreadable (12.2), also when the slot is held without a stream meanwhile (second audit, 7)
            m_share->pool()->start([self, x, peer, w, token, root = u->root, lib = m_share->library(), h = f->file.hashes] {
                QMetaObject::invokeMethod(qApp, [self, token] { if (self) self->readStarted(token); });
                const QByteArray d = lib->read(h, qint64(w.first), w.second);
                QMetaObject::invokeMethod(qApp, [self, x, peer, w, d, token, root] {
                    if (!self || !self->m_reads.remove(token)) return;   // gone, or counted unreadable already
                    Up *u = self->of(peer);
                    if (u && u->readToken == token) u->reading = false;
                    if (d.size() != qsizetype(w.second)) return self->unreadable(root, w.first, peer);
                    if (!u || !x || u->x != x || u->readToken != token) return;
                    BlockMsg b;
                    b.offset = w.first;
                    b.size = w.second;
                    x->send(Msg::Block, b.encode());
                    x->holdFrames(true);                       // its payload follows; other frames wait (5.1, 12.3)
                    u->sentAt.insert(w.first, Node::now());
                    u->block = d;
                    u->blockOffset = w.first;
                    u->at = 0;
                    self->pump(peer);
                });
            });
            return;
        }
        const qint64 n = qMin<qint64>(32 * 1024, u->block.size() - u->at);
        RateLimiter *l = m_ctx.limiter;
        const bool free = l && u->c && l->exempt(u->c->remote().address());
        // [rev-timers-615] while the limit holds it back, only its one retry asks the limiter: a pump from outside (the
        // stream took the last bytes, a message came) asked again at once, got the few bytes of the microseconds since,
        // and wrote them as a packet of their own (tens of thousands a second, the wire many times the limit)
        if (l && !free && u->throttled) return;
        if (!u->flow) u->flow = ++m_nextFlow;   // [limit-616] per upload, a key that stays when the hash moves it
        const qint64 may = !l || free ? n : l->acquireFlow(RateLimiter::Up, Net::Ed3k, reinterpret_cast<const void *>(u->flow), n);
        if (may <= 0) return throttle(u);
        if (l && free) l->accountExempt(RateLimiter::Up, Net::Ed3k, may, may);
        else if (l) l->accountTraffic(RateLimiter::Up, Net::Ed3k, may, may);
        emit fileBytes(may);
        q->write(u->block.mid(u->at, may));
        u->at += may;
        u->slotBytes += may;
        u->total += may;
        u->lastWant = Node::now();
        if (u->at == u->block.size()) {
            u->block.clear();
            u->x->holdFrames(false);                           // what waited goes out now, before the next Block
            if (!u->x || !u->x->stream()) return;
        }
        if (l && !free && may < n) return throttle(u);         // [rev-timers-615] less than asked: the rest at the retry
    }
}

// [timers-615] One retry for all the uploads the limit holds back, precise (one timer, whatever their number), after the
// time 256 KiB take at the limit, 2 to 50 ms (twice what a stream holds: a fixed 50 ms let a stream run dry at a high
// limit). They are pumped in turns, the first a different one each time: with a timer each, at the same period, the one
// whose timer came just before the others' took every token each time (four uploads at 64 KiB/s: 55, 7, 3, 0 KiB/s)
void Uploads::throttle(Up *u)
{
    u->throttled = true;
    if (m_retry.isActive()) return;
    const int bps = m_ctx.limiter ? m_ctx.limiter->limitBps(RateLimiter::Up) : 0;
    m_retry.start(bps > 0 ? int(qBound(qint64(2), qint64(256 * 1024) * 1000 / bps, qint64(50))) : 50);
}

void Uploads::retry()
{
    QList<QByteArray> held;
    for (auto it = m_ups.begin(); it != m_ups.end(); ++it) {
        if (!it->throttled) continue;
        it->throttled = false;
        held << it.key();
    }
    if (held.isEmpty()) return;
    std::sort(held.begin(), held.end());
    const qsizetype first = qsizetype(m_turn++ % quint64(held.size()));
    for (qsizetype i = 0; i < held.size(); ++i) pump(held[(first + i) % held.size()]);   // each one looks itself up
}

void Uploads::promote()
{
    for (;;) {
        Up *best = nullptr;
        int waitingNow = 0;
        for (Up &u : m_ups) {
            if (u.slot || u.mustAnswer || !u.x) continue;
            ++waitingNow;
            if (!best || u.queued < best->queued) best = &u;
        }
        UploadSlots *s = m_ctx.uploadSlots;
        if (s) s->setWaiting(Net::Ed3k, waitingNow, 5000);
        if (!best || (s ? !s->acquire(Net::Ed3k, best->id) : active() >= 4)) return;
        best->slot = true;
        best->slotSince = best->lastWant = Node::now();
        best->slotBytes = 0;
        status(best, false, true);
    }
}

void Uploads::takeSlot(Up *u, const QByteArray &)
{
    u->slot = false;
    u->mustAnswer = true;
    u->want.clear();
    u->queued = Node::now();                                   // to the end of the queue
    if (m_ctx.uploadSlots) m_ctx.uploadSlots->release(u->id);
    status(u, false, true);
    u->lateAnswer = false;
    // fourth fix round, 1: a FileStatus that waits behind the rest of a Block ends where holdFrames(false) writes it
    u->barrierMark = u->x ? u->x->markLast() : 0;
    u->barrierAt = !u->barrierMark && u->x && u->x->stream() ? u->x->stream()->written() : 0;
}

// A Block being written is finished first (at most 256 KiB), so the frames that waited for it, an Error among them,
// arrive as frames and not inside its payload (5.1). It goes at once, past the limiter's turn, but is counted as
// upload like every other byte: traffic, file bytes and the slot's turn (fix round, 7b)
void Uploads::finishBlock(Up &u)
{
    if (!u.x || !u.x->stream() || !u.x->holding() || u.block.isEmpty() || u.at >= u.block.size()) return;
    const qint64 n = u.block.size() - u.at;
    u.x->stream()->write(u.block.mid(u.at));
    countWritten(u, n);
    u.at += n;
}

void Uploads::countWritten(Up &u, qint64 n)
{
    RateLimiter *l = m_ctx.limiter;
    if (l && u.c && l->exempt(u.c->remote().address())) l->accountExempt(RateLimiter::Up, Net::Ed3k, n, n);
    else if (l) l->accountTraffic(RateLimiter::Up, Net::Ed3k, n, n);
    emit fileBytes(n);
    u.slotBytes += n;
    u.total += n;
}

void Uploads::detach(Up *u)
{
    if (u->x && u->x->stream()) {
        QObject::disconnect(u->x->stream(), nullptr, this, nullptr);
        finishBlock(*u);
        u->x->holdFrames(false);
        u->x->stream()->leave();
    }
    u->x = nullptr;
    u->want.clear();
    u->block.clear();
    u->at = 0;
    u->reading = false;
}

// The downloader closed or reset its stream, or the connection is gone (12.5). A slot holder whose
// connection lives keeps the slot 30 s for a new file stream; every other entry keeps its place 30 min.
void Uploads::streamEnded(const QByteArray &peer, bool connectionLost)
{
    Up *u = of(peer);
    if (!u) return;
    // 12.5 (spec 334c62b): after a `have` showing the complete file, no hold and no entry kept (FileRequest{done} went
    // at once)
    const SharedRoot *f = m_share->find(u->root);
    if (f && complete(u->have, f->file.size)) return drop(peer, MX_TT("Finished"), false);
    if (u->slot && !connectionLost && u->c && u->c->isReady()) {
        detach(u);
        u->holdSince = Node::now();
        u->holdUntil = u->holdSince + 30 * Node::second();
        report(*u);
        return;
    }
    drop(peer, connectionLost ? MX_TT("Connection closed") : MX_TT("Finished"), true);
}

bool Uploads::barrierAcked(Up &u)
{
    if (unackedForTests > 0) return !(unackedForTests-- > 0);
    if (!u.x || !u.x->stream()) return true;
    u.x->pruneMarks();
    if (u.barrierMark) {
        const qint64 end = u.x->markEnd(u.barrierMark);
        if (end < 0) return false;                             // not even written: still behind the Block
        u.barrierAt = end;
        u.barrierMark = 0;
    }
    return u.x->stream()->acked() >= u.barrierAt;
}

qint64 Uploads::valuesOverall() const
{
    const int up = m_ctx.limiter ? m_ctx.limiter->limitBps(RateLimiter::Up) : 0;
    if (up <= 0) return valuesAll;
    return qBound<qint64>(qMin<qint64>(32000, valuesAll), qint64(up) * 60 / 4 / 32, valuesAll);
}

int Uploads::markEndsForTests(const QByteArray &peer) const
{
    const auto it = m_ups.constFind(peer);
    return it == m_ups.constEnd() || !it->x ? -1 : it->x->markEndsForTests();
}

qint64 Uploads::valuesWaitForTests(const QByteArray &host, const QByteArray &site, qint64 n) { return valuesWait(host, site, n); }

qint64 Uploads::valuesWait(const QByteArray &host, const QByteArray &site, qint64 n)
{
    const qint64 minuteLen = 60 * Node::second(), t = Node::now(), minute = t / minuteLen;
    const QByteArray keys[3] = {"h" + host, "s" + site, "*"};
    // fifth fix round: below the overall cap a host takes at most a quarter and a site half of it, so with a low
    // upload limit one downloader cannot take the whole minute. Third audit, H1: never below 32,000, one full
    // HashRequest, at any upload limit (the overall cap too, spec d674522), so a downloader that asks 32,000 at
    // once is answered within the minute whenever the others left room
    const qint64 all = valuesOverall();
    const qint64 caps[3] = {qMin(valuesPerHost, qMax(valuesShareFloor, all / 4)), qMin(valuesPerSite, qMax(valuesShareFloor, all / 2)), all};
    for (int i = 0; i < 3; ++i) {
        auto &e = m_valuesMinute[keys[i]];
        if (e.first != minute) e = {minute, 0};
        if (e.second + n > caps[i]) return qMax<qint64>(1, ((minute + 1) * minuteLen - t + Node::second() - 1) / Node::second());
    }
    for (const QByteArray &k : keys) m_valuesMinute[k].second += n;
    return 0;
}

bool Uploads::held(const QByteArray &root, quint64 offset) const
{
    const auto it = m_unreadable.constFind(root);
    return it == m_unreadable.constEnd() || it->value(qint64(offset / quint64(kPiece)), 0) <= Node::now();
}

std::optional<QByteArray> Uploads::haveOf(const QByteArray &root, qint64 size) const
{
    const auto it = m_unreadable.constFind(root);
    if (it == m_unreadable.constEnd()) return std::nullopt;
    const qint64 pieces = (size + kPiece - 1) / kPiece;
    QByteArray b;
    for (auto p = it->constBegin(); p != it->constEnd(); ++p) {
        if (p.value() <= Node::now() || p.key() >= pieces) continue;
        if (b.size() <= p.key() / 8) b.append(QByteArray(int(p.key() / 8 + 1 - b.size()), char(0xff)));
        b[p.key() / 8] = char(quint8(b[p.key() / 8]) & ~(1 << (p.key() % 8)));   // LSB first; missing bits are 1
    }
    if (b.isEmpty()) return std::nullopt;
    return b;
}

// The piece is cleared from `have` for 10 min; every peer of that file is told at once and its ranges there are
// dropped, not only the one whose read failed (second audit, 7)
void Uploads::unreadable(const QByteArray &root, quint64 offset, const QByteArray &reader)
{
    const qint64 piece = qint64(offset / quint64(kPiece));
    m_unreadable[root].insert(piece, Node::now() + 10 * 60 * Node::second());   // read again after 10 min
    const auto peers = m_ups.keys();
    for (const QByteArray &p : peers) {
        Up *u = of(p);
        if (!u || u->root != root || !u->x) continue;
        // a peer with ranges of that piece outstanding is told at once (12.2: outside the limit), they are dropped;
        // the others as 12.5 allows (third audit, L3)
        bool asked = p == reader;                              // its block was being read
        for (const auto &w : std::as_const(u->want)) asked = asked || qint64(w.first / quint64(kPiece)) == piece;
        if (asked) tellHave(u, offset);
        else haveChanged(u);
        if (of(p)) pump(p);
    }
}

void Uploads::haveChanged(Up *u)
{
    const qint64 t = Node::now();
    if (!u->slot || (u->haveSentAt && t - u->haveSentAt < 5 * 60 * Node::second())) {
        u->havePending = true;
        return;
    }
    tellHave(u, -1);
}

void Uploads::readStarted(int token)
{
    if (!m_reads.contains(token)) return;
    QTimer::singleShot(45 * Node::second(), this, [this, token] {
        const auto it = m_reads.find(token);
        if (it == m_reads.end()) return;                       // it came in time
        const Read r = *it;
        m_reads.erase(it);
        if (Up *u = of(r.peer); u && u->readToken == token) u->reading = false;
        unreadable(r.root, quint64(r.offset), r.peer);
    });
}

// a FileStatus with what we hold now; the ranges of the piece of `offset` (-1: none) are dropped
void Uploads::tellHave(Up *u, qint64 offset)
{
    if (offset >= 0) {
        const qint64 piece = offset / kPiece;
        u->want.removeIf([&](const QPair<quint64, quint32> &w) { return qint64(w.first / quint64(kPiece)) == piece; });
    }
    if (!u->x) return;
    const SharedRoot *f = m_share->find(u->root);
    FileStatusMsg s;
    s.have = haveOf(u->root, f ? f->file.size : 0).value_or(QByteArray());
    u->x->send(Msg::FileStatus, s.encode());
    u->haveSentAt = Node::now();
    u->havePending = false;
}

// 12.3: a downloader says a block we sent failed. Checked only for a block sent to it on this stream in the last
// 10 min, once per block and hour, 16 per peer and day; read and hashed away from the main thread; not answered.
void Uploads::badBlock(const QByteArray &peer, quint64 offset)
{
    Up *u = of(peer);
    const SharedRoot *f = u ? m_share->find(u->root) : nullptr;
    if (!f) return;
    const qint64 size = f->file.size;
    const qint64 sent = u->sentAt.value(offset, 0);
    if (offset % quint64(kBlock) || offset >= quint64(size) || !sent || Node::now() - sent > 600 * Node::second()) return;
    const QByteArray key = u->root + QByteArray::number(offset);
    if (m_badChecked.contains(key) && Node::now() - m_badChecked.value(key) < 3600 * Node::second()) return;
    if (lastDay(m_badReports, peer) >= 16) return;
    addNow(m_badReports, peer, 1);
    m_badChecked.insert(key, Node::now());
    if (m_badChecked.size() > 10000) m_badChecked.clear();
    ++m_badChecks;
    const qint64 i = qint64(offset) / kBlock;
    const auto t = m_share->tree(u->root);
    const QPointer<Uploads> self(this);
    m_share->pool()->start([self, root = u->root, size, i, lib = m_share->library(), h = f->file.hashes,
                            cv = t ? t->values(i, 1) : QByteArray()] {
        const QByteArray d = lib->read(h, i * kBlock, blockLength(size, i));
        const bool ok = verifyBlock(root, size, i, d, cv);
        QMetaObject::invokeMethod(qApp, [self, root, ok] {
            if (self && !ok) self->m_share->forget(root);       // our copy changed: no longer shared
        });
    });
}

void Uploads::drop(const QByteArray &peer, const TypedText &text, bool keepPlace)
{
    Up *p = of(peer);
    if (!p) return;
    Up u = *p;
    m_ups.remove(peer);
    // a slot holder had its turn: back within 30 min it waits behind those who waited meanwhile (12.5)
    if (keepPlace) m_places.insert(peer, Place{u.slot || u.holdUntil ? Node::now() : u.queued, Node::now() + 1800 * Node::second()});
    if (u.x && u.x->stream()) {
        QObject::disconnect(u.x->stream(), nullptr, this, nullptr);
        finishBlock(u);                                        // as detach()
        u.x->holdFrames(false);
        u.x->stream()->leave();
    }
    if (u.slot && m_ctx.uploadSlots) m_ctx.uploadSlots->release(u.id);
    report(u, text);
    emit finished(u.id);
    promote();
}

void Uploads::cancel(const QString &id)
{
    for (const Up &u : std::as_const(m_ups)) {
        if (u.id != id) continue;
        const QByteArray peer = u.peer;
        if (u.x) u.x->error(Err::Denied);
        drop(peer, MX_TT("Cancelled"));
        return;
    }
}

void Uploads::stopAll()
{
    const auto peers = m_ups.keys();
    for (const QByteArray &p : peers) drop(p, MX_TT("Stopped"));
}

qint64 Uploads::lastDay(Hourly &h, const QByteArray &key)
{
    const auto it = h.find(key);
    if (it == h.end()) return 0;
    const qint64 hour = Node::now() / kHour;
    it->removeIf([hour](const auto &e) { return e.key() <= hour - 24; });
    qint64 n = 0;
    for (qint64 v : std::as_const(*it)) n += v;
    if (it->isEmpty()) h.erase(it);
    return n;
}

void Uploads::addNow(Hourly &h, const QByteArray &key, qint64 n) { h[key][Node::now() / kHour] += n; }

qint64 Uploads::dayWait(const Hourly &h, const QByteArray &key, qint64 over)
{
    // the seconds until `over` of what counts now has left the 24 h (an hour leaves 24 h after it began)
    const qint64 t = Node::now();
    const auto hours = h.value(key);
    for (auto it = hours.constBegin(), end = hours.constEnd(); it != end; ++it) {
        over -= it.value();
        if (over <= 0) return qMax<qint64>(1, ((it.key() + 24) * kHour - t + kSec - 1) / kSec);
    }
    return 24 * 3600;
}

void Uploads::tick()
{
    const qint64 t = Node::now();
    if (t - m_day > kHour) {                                   // counts of the last 24 h: nothing older kept
        m_day = t;
        for (Hourly *h : {&m_valuesSent, &m_badReports}) {
            const auto keys = h->keys();
            for (const QByteArray &k : keys) lastDay(*h, k);
        }
    }
    m_places.removeIf([t](const auto &it) { return it.value().until <= t; });
    // [ed3k-avail] what source exchange keeps lasts an hour
    for (auto &seen : m_seen) seen.removeIf([t](const auto &e) { return t - e.value().at > 3600 * Node::second(); });
    m_seen.removeIf([](const auto &it) { return it.value().isEmpty(); });
    m_sourcesSent.removeIf([t](const auto &it) { return t - it.value() >= 600 * Node::second(); });
    const qint64 minute = t / (60 * Node::second());
    m_valuesMinute.removeIf([minute](const auto &it) { return it.value().first != minute; });
    QList<QByteArray> readable;                                // files with a piece readable again: told (bug 7)
    for (auto it = m_unreadable.begin(); it != m_unreadable.end();) {
        const qsizetype before = it->size();
        it->removeIf([t](const auto &p) { return p.value() <= t; });
        if (it->size() != before) readable << it.key();
        it = it->isEmpty() ? m_unreadable.erase(it) : std::next(it);
    }
    for (Up &u : m_ups) {
        if (readable.contains(u.root)) haveChanged(&u);
        else if (u.havePending && u.slot && t - u.haveSentAt >= 5 * 60 * Node::second()) tellHave(&u, -1);
        // only blocks of the last 10 min are checked when reported bad (12.3)
        u.sentAt.removeIf([t](const auto &e) { return t - e.value() > 600 * Node::second(); });
    }
    const int queue = waiting();
    const auto peers = m_ups.keys();
    for (const QByteArray &p : peers) {
        Up *u = of(p);
        if (!u) continue;
        if (u->markAt) u->rate = int((u->total - u->mark) * 1000 / qMax<qint64>(1, t - u->markAt));
        u->mark = u->total;
        u->markAt = t;
        if (!u->x || !u->x->stream()) {
            if (u->holdUntil > t && u->c && u->c->isReady()) continue;      // the slot waits for a new stream
            drop(p, u->holdUntil ? MX_TT("Finished") : MX_TT("Connection closed"), true);
            continue;
        }
        if (u->pinged && t - u->lastPing > 30 * kSec) {
            drop(p, MX_TT("Timed out"), true);
            continue;
        }
        if (u->mustAnswer && u->lateAnswer && !u->pinged && barrierAcked(*u)) {
            FileStatusMsg s;                                   // 12.2: a FileRequest sent after the ack ends it
            s.ping = true;
            u->x->send(Msg::FileStatus, s.encode());
            u->pinged = true;
            u->lateAnswer = false;
            u->lastPing = t;
        }
        const bool idle = u->want.isEmpty() && u->block.isEmpty() && !u->reading;
        if (u->slot) {
            const qint64 held = t - u->slotSince;
            const bool turnOver = queue > 0 && ((u->slotBytes >= 16 * 1024 * 1024 && held >= kMin) || held >= kHour);
            if (turnOver || (idle && t - u->lastWant > 30 * kSec)) takeSlot(u, {});
        } else if (t - u->lastPing > 30 * kMin) {
            FileStatusMsg s;
            s.ping = true;
            s.rank = quint32(rank(*u));
            if (u->havePending) {                              // and its `have` if changed (L3)
                const SharedRoot *f = m_share->find(u->root);
                s.have = haveOf(u->root, f ? f->file.size : 0).value_or(QByteArray());
                u->havePending = false;
            }
            u->x->send(Msg::FileStatus, s.encode());
            u->pinged = true;
            u->lastPing = t;
        }
        report(*u);
    }
    promote();
}

void Uploads::report(const Up &u, const TypedText &endText)
{
    const SharedRoot *f = m_share->find(u.root);
    TransferInfo t;
    t.id = u.id;
    t.isUpload = true;
    if (f) {
        t.name = f->file.name;
        t.savePath = f->file.path;
        t.size = f->file.size;
        t.hashes = f->file.hashes;
    }
    t.done = u.total;
    t.rateUpBps = u.slot ? u.rate : 0;
    const int r = rank(u);
    t.state = !endText.isEmpty() ? TransferState::Completed : u.slot ? TransferState::Transferring : TransferState::Queued;
    t.statusText = !endText.isEmpty() ? endText : u.slot ? MX_TT("Uploading") : MX_TT("Queued (position %1 of %2)").num(r).num(waiting());
    t.queuePosition = u.slot || !endText.isEmpty() ? 0 : r;
    t.networks = {Net::Ed3k};
    t.peer.net = Net::Ed3k;
    t.peer.id = QString::fromLatin1(u.peer.toHex());
    const Node::Session *s = u.c ? m_node->session(u.c) : nullptr;
    t.peer.name = s && !s->hello.nick.isEmpty() ? s->hello.nick : t.peer.id.left(12);
    if (u.c) t.peer.address = u.c->remote().toString();
    TransferSource src;
    src.net = Net::Ed3k;
    src.user = t.peer;
    src.statusText = t.statusText;
    src.bytes = u.total;
    src.rateBps = t.rateUpBps;
    src.connection = QStringLiteral("ed3k");
    src.client = s ? s->hello.agent : QString();
    t.sources = {src};
    t.sourcesTotal = 1;
    t.sourcesActive = u.slot ? 1 : 0;
    t.added = QDateTime::currentDateTime().addMSecs(-(Node::now() - u.queued));
    emit changed(t);
}

} // namespace mx::ed3k
