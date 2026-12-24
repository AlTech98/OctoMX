// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtTest/QtTest>
#include <thread>
#include <atomic>
#include <QtCore/QScopeGuard>
#include <QtTest/QSignalSpy>

#include "core/dao.h"
#include "core/database.h"
#include "core/library.h"
#include "core/media_info.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "mxhash/multi_hasher.h"
#include "mx/background.h"
#include "mx/hash_gate.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QElapsedTimer>
#include <QtCore/QMutex>
#include <QtCore/QRandomGenerator>
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryDir>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace mx;

namespace {
    struct RevLib {
        QTemporaryDir dir;
        Database db;
        SimpleSettings settings;
        std::unique_ptr<Library> lib;
        // waitMs: how long the first hashing may take (5,000 small files: 26 s on Linux, more than 60 s on a macOS runner)
        bool up(const QStringList &shares, int waitMs = 60000)
        {
            if (!dir.isValid() || !db.open(dir.filePath(QStringLiteral("octomx.db")))) return false;
            settings.setValue(keys::library::WatchFolders, false);
            lib = std::make_unique<Library>(&settings, &db);
            for (const QString &s : shares) lib->addFolder(s, true);
            lib->start();
            return lib->waitIdle(waitMs);
        }
    };
    // [mine-614j] a file nobody else can read: no permissions (POSIX), or open here sharing nothing (Windows, where a
    // file cannot be made unreadable by its permissions). undo(): readable again
    struct Unreadable {
#ifdef Q_OS_WIN
        HANDLE h = INVALID_HANDLE_VALUE;
        bool make(const QString &path)
        {
            h = CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), GENERIC_READ, 0, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            return h != INVALID_HANDLE_VALUE;
        }
        bool undo()
        {
            if (h != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(h, INVALID_HANDLE_VALUE));
            return true;
        }
#else
        QString p;
        bool make(const QString &path)
        {
            p = path;
            return QFile::setPermissions(p, QFileDevice::Permissions());
        }
        bool undo() { return p.isEmpty() || QFile::setPermissions(std::exchange(p, QString()), QFileDevice::ReadOwner | QFileDevice::WriteOwner); }
#endif
        ~Unreadable() { undo(); }
    };
    void ageFile(const QString &p, int secs)
    {
        QFile f(p);
        if (f.open(QIODevice::ReadWrite)) f.setFileTime(QDateTime::currentDateTimeUtc().addSecs(secs), QFileDevice::FileModificationTime);
    }


QByteArray mp3Frames(int frames, bool xing = false)
{
    // MPEG-1 layer III, 128 kbps, 44100 Hz, stereo: FF FB 90 00, frame length 417 bytes
    QByteArray frame(417, '\0');
    frame[0] = char(0xFF);
    frame[1] = char(0xFB);
    frame[2] = char(0x90);
    frame[3] = char(0x00);
    QByteArray out;
    out.reserve(frames * 417);
    for (int i = 0; i < frames; ++i) {
        QByteArray f = frame;
        if (xing && i == 0) {
            f.replace(4 + 32, 4, "Xing");
            const quint32 flags = 3, nframes = 2000, bytes = 2000 * 300;
            for (int k = 0; k < 4; ++k) {
                f[4 + 32 + 4 + k] = char((flags >> (24 - 8 * k)) & 0xFF);
                f[4 + 32 + 8 + k] = char((nframes >> (24 - 8 * k)) & 0xFF);
                f[4 + 32 + 12 + k] = char((bytes >> (24 - 8 * k)) & 0xFF);
            }
        }
        out += f;
    }
    return out;
}

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(data), qint64(data.size()));
}

QByteArray randomBytes(qint64 n, quint32 seed)
{
    QByteArray b(n, Qt::Uninitialized);
    QRandomGenerator g(seed);
    g.fillRange(reinterpret_cast<quint32 *>(b.data()), int(n / 4));
    return b;
}


// One Ogg page (no CRC: the parser does not check it) carrying `body` as a single packet.
QByteArray oggPage(quint32 serial, quint64 granule, const QByteArray &body, bool bos = false)
{
    QByteArray p("OggS", 4);
    p += char(0);
    p += char(bos ? 2 : 0);
    for (int i = 0; i < 8; ++i) p += char((granule >> (8 * i)) & 0xFF);
    for (int i = 0; i < 4; ++i) p += char((serial >> (8 * i)) & 0xFF);
    p += QByteArray(8, '\0');   // sequence number, CRC
    p += char(1);
    p += char(qMin(255, int(body.size())));
    return p + body.left(255);
}

QByteArray vorbisIdHeader(quint32 rate, quint32 nominal)
{
    QByteArray b("\x01vorbis", 7);
    b += QByteArray(4, '\0');   // version
    b += char(2);                // channels
    for (int i = 0; i < 4; ++i) b += char((rate >> (8 * i)) & 0xFF);
    b += QByteArray(4, '\0');   // bitrate maximum
    for (int i = 0; i < 4; ++i) b += char((nominal >> (8 * i)) & 0xFF);
    b += QByteArray(4, '\0');   // bitrate minimum
    b += char(0xB8);
    b += char(1);
    return b;
}

} // namespace

// [iss-64] a library on a folder of its own, started again on the same database; the hashing status it reports
struct Iss64 {
    QTemporaryDir dir;
    Database db;
    SimpleSettings settings;
    std::unique_ptr<Library> lib;
    QList<QPair<int, int>> seen;   // (done, total) of every update while it reads, then the last one
    QString atListed;              // the status when the scan has listed the files (before the first one is read)
    QString share() const { return dir.filePath(QStringLiteral("share")); }
    bool open()
    {
        settings.setValue(keys::library::WatchFolders, false);
        return dir.isValid() && db.open(dir.filePath(QStringLiteral("octomx.db")));
    }
    void make(const QString &prefix, int from, int n)
    {
        for (int i = from; i < from + n; ++i)
            writeFile(QStringLiteral("%1/%2%3.bin").arg(share(), prefix).arg(i, 5, 10, QLatin1Char('0')), randomBytes(800 + i % 300, 64000 + i));
    }
    void up(bool firstTime)
    {
        lib = std::make_unique<Library>(&settings, &db);
        QObject::connect(lib.get(), &Library::scanProgress, lib.get(), [this](int done, int total, const QString &) {
            if (total > 0) seen << qMakePair(done, total);
        });
        QObject::connect(lib.get(), &Library::scanListed, lib.get(), [this] {
            if (atListed.isEmpty()) atListed = lib->scanStatus();
        });
        if (firstTime) lib->addFolder(share(), true);
        lib->start();
    }
    void down()
    {
        lib->stop();
        lib.reset();
    }
    void reset()
    {
        seen.clear();
        atListed.clear();
    }
    // every update while it read: done below total, never back, total the same; the last one: N of N
    QString checkRound(int firstDone, int n) const
    {
        if (seen.isEmpty()) return QStringLiteral("no update");
        if (seen.first().first < firstDone) return QStringLiteral("first update %1 of %2").arg(seen.first().first).arg(seen.first().second);
        for (int i = 0; i + 1 < seen.size(); ++i) {
            if (seen.at(i).second != n || seen.at(i).first >= n || seen.at(i).first < 0)
                return QStringLiteral("update %1: %2 of %3").arg(i).arg(seen.at(i).first).arg(seen.at(i).second);
            if (i > 0 && seen.at(i).first < seen.at(i - 1).first) return QStringLiteral("went back at %1").arg(i);
        }
        if (seen.last() != qMakePair(n, n)) return QStringLiteral("last %1 of %2").arg(seen.last().first).arg(seen.last().second);
        return QString();
    }
};

class TestLibrary : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    QString m_share, m_incoming, m_outside;
    SimpleSettings m_settings;
    Database m_db;

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_share = m_dir.filePath(QStringLiteral("share"));
        m_incoming = m_dir.filePath(QStringLiteral("incoming"));
        m_outside = m_dir.filePath(QStringLiteral("outside"));
        writeFile(m_share + QStringLiteral("/a.mp3"), mp3Frames(1000));
        writeFile(m_share + QStringLiteral("/b.bin"), randomBytes(10000000, 7));
        writeFile(m_share + QStringLiteral("/sub/c.txt"), "hello world");
        writeFile(m_share + QStringLiteral("/skip.tmp"), "temporary");
        writeFile(m_share + QStringLiteral("/.hidden"), "hidden");
        writeFile(m_outside + QStringLiteral("/x.dat"), "outside the shares");
        m_settings.setValue(keys::transfers::IncomingDir, m_incoming);
        m_settings.setValue(keys::transfers::ShareCompleted, true);
        m_settings.setValue(keys::library::WatchFolders, true);
        QVERIFY(m_db.open(m_dir.filePath(QStringLiteral("octomx.db"))));
    }

    void mp3Parsing()
    {
        MediaInfo cbr = parseMp3(mp3Frames(1000), 417000);
        QCOMPARE(cbr.sampleRateHz, 44100);
        QCOMPARE(cbr.bitrateKbps, 128);
        QCOMPARE(cbr.durationSec, 26);
        // ID3v2 tag in front
        QByteArray tagged("ID3\x03\x00\x00\x00\x00\x00\x0a", 10);
        tagged += QByteArray(10, 'x') + mp3Frames(100);
        MediaInfo t = parseMp3(tagged, tagged.size());
        QCOMPARE(t.sampleRateHz, 44100);
        QCOMPARE(t.bitrateKbps, 128);
        // Xing VBR header: 2000 frames * 1152 / 44100 = 52.2 s; 600000 bytes → 92 kbps
        MediaInfo v = parseMp3(mp3Frames(50, true), 50 * 417);
        QCOMPARE(v.durationSec, 52);
        QCOMPARE(v.bitrateKbps, 92);
        // garbage
        QVERIFY(!parseMp3(randomBytes(4096, 3).replace(char(0xFF), char(0x00)), 4096).isValid());
    }

    // [core-5] Ogg: the length comes from the AUDIO stream's last granule (a video stream's
    // granules are keyframe numbers); an Ogg with a video stream gets no bitrate (the file size
    // is mostly video, so size per second is not the audio bitrate).
    void oggLengthAndBitrate()
    {
        const quint64 tenMin = 600ull * 44100;
        QByteArray audio = oggPage(7, 0, vorbisIdHeader(44100, 160000), true);
        QByteArray audioTail = oggPage(7, tenMin / 2, QByteArray(200, 'a')) + oggPage(7, tenMin, QByteArray(200, 'a'));
        MediaInfo a = parseOggForTest(audio, audioTail, 12000000);
        QCOMPARE(a.durationSec, 600);
        QCOMPARE(a.sampleRateHz, 44100);
        QCOMPARE(a.bitrateKbps, 160);   // 12 MB in 600 s
        // Theora + Vorbis: the last page belongs to the video stream with a huge granule
        QByteArray theoraBos = QByteArray("\x80theora", 7) + QByteArray(40, '\x01');
        QByteArray av = oggPage(3, 0, theoraBos, true) + oggPage(7, 0, vorbisIdHeader(44100, 128000), true);
        const quint64 theoraGranule = (quint64(14399) << 22) | 5;   // keyframe number in the high bits
        QByteArray avTail = oggPage(7, tenMin, QByteArray(200, 'a')) + oggPage(3, theoraGranule, QByteArray(200, 'v'));
        MediaInfo v = parseOggForTest(av, avTail, 1500000000);
        QCOMPARE(v.durationSec, 600);
        QCOMPARE(v.bitrateKbps, -1);
        // only a video stream's granule at the end and no audio page in the tail: no length at all
        MediaInfo n = parseOggForTest(av, oggPage(3, theoraGranule, QByteArray(200, 'v')), 1500000000);
        QCOMPARE(n.durationSec, -1);
        QCOMPARE(n.bitrateKbps, -1);
    }

    // [core-5] A cached length / bitrate of a non-audio file (written by an older version) is not
    // shown: the scanner only reads audio files, a video's bitrate cell stays empty.
    void staleVideoMediaDropped()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString share = dir.filePath(QStringLiteral("share"));
        writeFile(share + QStringLiteral("/Big_Buck_Bunny_1080p.mkv"), randomBytes(300000, 11));
        writeFile(share + QStringLiteral("/song.mp3"), mp3Frames(1000));
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        {
            Library lib(&settings, &db);
            lib.addFolder(share, true);
            lib.start();
            QVERIFY(lib.waitIdle(60000));
            QCOMPARE(lib.fileCount(), 2);
            lib.stop();
        }
        {
            LibraryDao dao(&db);
            const QString path = QFileInfo(share + QStringLiteral("/Big_Buck_Bunny_1080p.mkv")).absoluteFilePath();
            LibraryRecord rec;
            bool found = false;
            for (const LibraryRecord &r : dao.all())
                if (r.path.endsWith(QLatin1String("Big_Buck_Bunny_1080p.mkv"))) { rec = r; found = true; }
            QVERIFY2(found, qPrintable(path));
            rec.bitrateKbps = 14;
            rec.durationSec = 1714286;
            dao.store(rec);
            db.flush();
        }
        Library lib(&settings, &db);
        lib.start();
        QVERIFY(lib.waitIdle(60000));
        int seen = 0;
        for (const SharedFile &f : lib.files()) {
            if (f.name.endsWith(QLatin1String(".mkv"))) {
                ++seen;
                QCOMPARE(f.bitrateKbps, -1);
                QCOMPARE(f.durationSec, -1);
            } else {
                ++seen;
                QCOMPARE(f.bitrateKbps, 128);
                QCOMPARE(f.durationSec, 26);
            }
        }
        QCOMPARE(seen, 2);
        lib.stop();
    }

    // [del-611] a file a delete is to take while it is read is not read on: the read stops and closes the file (on
    // Windows it is open without FILE_SHARE_DELETE: a delete of it would fail). A file a download holds (a torrent added
    // for the file being read) is read to its end as before (tst_hashing busyWhileRead: its hashes are kept)
    void busyStopsRunningHash_data()
    {
        QTest::addColumn<bool>("deleting");
        QTest::newRow("a delete is to take it") << true;
        QTest::newRow("a download holds it") << false;
    }
    void busyStopsRunningHash()
    {
        QFETCH(bool, deleting);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString share = dir.filePath(QStringLiteral("share"));
        const QString big = share + QStringLiteral("/Sample Lecture 03.bin");
        writeFile(big, randomBytes(64LL * 1024 * 1024, 21));
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        settings.setValue(keys::library::HashLimit, 1);   // 1 MB/s: the whole file would take a minute
        Library lib(&settings, &db);
        lib.addFolder(share, true);
        lib.start();
        QVERIFY2(QTest::qWaitFor([&] { return lib.hashingNow() == 1; }, 20000), "the file was not read");
        QTest::qWait(300);   // a block or two into it
        QElapsedTimer t;
        t.start();
        const QString p = QFileInfo(big).absoluteFilePath();
        lib.setBusyPaths({p}, deleting ? QSet<QString>{p} : QSet<QString>{});
        const bool stopped = QTest::qWaitFor([&] { return lib.hashingNow() == 0; }, deleting ? 10000 : 3000);
        qInfo("the read stopped %lld ms after the file became busy (%s)", t.elapsed(), stopped ? "stopped" : "still reading");
        if (!deleting) {
            QVERIFY2(!stopped, "the read of a file a download holds stopped");
            lib.stop();
            return;
        }
        QVERIFY2(stopped, "the read went on after a delete wanted the file");
        QVERIFY(QFile::remove(big));   // nothing of the library holds it (Windows: a handle without FILE_SHARE_DELETE)
        QCOMPARE(lib.fileCount(), 0);
        lib.stop();
    }

    // [mine-614h] a shared file a download held (busy) and let go of: what the library offers of it from then on is
    // true of the bytes on the disk, at once (no list, no lookup by hash with what it knew from before). 0 the same:
    // offered again at once and not read; 1 cut (a longer file of the user's used by a torrent, cut to the torrent's
    // size); 2 grown (a partial file a download completed). Before the fix the old entry came back at the release, until
    // a reading of the file (the engine asks for one at the completion) or a scan replaced it
    void afterBusy_data()
    {
        QTest::addColumn<int>("change");
        QTest::newRow("unchanged") << 0;
        QTest::newRow("cut") << 1;
        QTest::newRow("grown") << 2;
    }
    void afterBusy()
    {
        QFETCH(int, change);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString share = dir.filePath(QStringLiteral("share"));
        const QString file = share + QStringLiteral("/Sample Clip 07.bin");
        const QByteArray full = randomBytes(300012, 31);
        const QByteArray before = change == 1 ? full + randomBytes(5000, 32) : change == 2 ? full.left(150000) : full;
        writeFile(file, before);
        {   // an hour old: a write afterwards changes its time surely
            QFile f(file);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        Library lib(&settings, &db);
        lib.addFolder(share, true);
        lib.start();
        QVERIFY(lib.waitIdle(60000));
        const QString p = QFileInfo(file).absoluteFilePath();
        SharedFile old;
        QVERIFY(lib.sharedFileAt(p, &old));
        QCOMPARE(old.size, qint64(before.size()));
        lib.setBusyPaths({p});
        QVERIFY(!lib.sharedFileAt(p, nullptr));
        if (change == 1) {
            QFile f(p);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.resize(full.size()));
        } else if (change == 2) {
            QFile f(p);
            QVERIFY(f.open(QIODevice::Append));
            QCOMPARE(f.write(full.mid(150000)), qint64(full.size() - 150000));
        }
        hash::MultiHasher mh;
        QVERIFY(hash::MultiHasher::hashFile(p, mh));
        const FileHashes disk = mh.hashes();
        QStringList bad;
        auto untrue = [&](const SharedFile &sf) {
            return sf.hashed && (sf.size != QFileInfo(p).size() || sf.hashes.ed2k != disk.ed2k || sf.hashes.sha1 != disk.sha1);
        };
        QObject watch;
        connect(&lib, &Library::sharedFilesUpdated, &watch, [&](const QList<SharedFile> &l) {
            for (const SharedFile &sf : l)
                if (QFileInfo(sf.path).absoluteFilePath() == p && untrue(sf)) bad << QStringLiteral("pushed with %1 bytes").arg(sf.size);
        });
        const int runs = lib.hashRuns();
        lib.setBusyPaths({});   // the download lets go of it
        SharedFile now;
        if (lib.sharedFileAt(p, &now) && untrue(now)) bad << QStringLiteral("listed at the release with %1 bytes, %2 on the disk").arg(now.size).arg(QFileInfo(p).size());
        if (change != 0 && lib.findByHash(old.hashes, nullptr)) bad << QStringLiteral("found by its old hashes at the release");
        if (change == 0) {
            // [mine-614i] as soon as its look (off the main thread) has answered: a few ms
            QElapsedTimer t;
            t.start();
            while (!(lib.sharedFileAt(p, &now) && now.hashes.ed2k == disk.ed2k) && t.elapsed() < 5000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            qInfo("the same file offered again %lld ms after the release", t.elapsed());
            QVERIFY2(lib.sharedFileAt(p, &now) && now.hashes.ed2k == disk.ed2k, "the same file not offered again");
            QVERIFY2(t.elapsed() < 1000, "the same file offered again only after a second or more");
            QVERIFY(lib.waitIdle(10000));
            QTest::qWait(500);
            QCOMPARE(lib.hashRuns(), runs);   // not read again
        } else {
            QVERIFY2(QTest::qWaitFor([&] { return lib.sharedFileAt(p, &now) && now.hashed && now.hashes.ed2k == disk.ed2k; }, 30000),
                     "not offered again with what is on the disk");
            QCOMPARE(now.size, QFileInfo(p).size());
            QVERIFY(!lib.findByHash(old.hashes, nullptr));
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1String("; "))));
        lib.stop();
    }

    // [mine-614i] how soon files a download let go of, unchanged, are offered again (the look runs off the main thread):
    // a release of 1, 100 and 5,000 files of a folder. Also what the release costs the main thread. Nothing is read
    void afterBusyTiming_data()
    {
        QTest::addColumn<int>("n");
        QTest::newRow("1") << 1;
        QTest::newRow("100") << 100;
        QTest::newRow("5000") << 5000;
    }
    void afterBusyTiming()
    {
        QFETCH(int, n);
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString folder = share + QStringLiteral("/Sample Pack");
        for (int i = 0; i < n; ++i) {
            const QString f = folder + QStringLiteral("/Part %1.bin").arg(i, 5, 10, QLatin1Char('0'));
            writeFile(f, randomBytes(64 + i % 61, quint32(500 + i)));
            ageFile(f, -3600);
        }
        QVERIFY(r.up({share}, 300000));
        Library &lib = *r.lib;
        QCOMPARE(lib.fileCount(), n);
        const QString dir = QFileInfo(folder).absoluteFilePath();
        lib.setBusyPaths({dir});
        QCOMPARE(lib.fileCount(), 0);
        const int runs = lib.hashRuns();
        QElapsedTimer t;
        t.start();
        lib.setBusyPaths({});
        const qint64 callMs = t.elapsed();
        while (lib.fileCount() < n && t.elapsed() < 30000) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        qInfo("%d file(s): the release took %lld ms on the main thread, all offered again after %lld ms", n, callMs, t.elapsed());
        QCOMPARE(lib.fileCount(), n);
        QVERIFY(lib.waitIdle(10000));
        QCOMPARE(lib.hashRuns(), runs);
        lib.stop();
    }

    // [mine-614i] a look that does not answer (a network drive that hangs): the main thread goes on, the file stays
    // hidden (and held) until the look answers, another file let go of meanwhile is looked at beside it, and the library
    // stops without waiting for it
    void afterBusyBlockedLook()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString slow = share + QStringLiteral("/Remote/Episode 04.bin"), quick = share + QStringLiteral("/Local/Episode 05.bin");
        writeFile(slow, randomBytes(90000, 51));
        writeFile(quick, randomBytes(80000, 52));
        ageFile(slow, -3600);
        ageFile(quick, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString ps = QFileInfo(slow).absoluteFilePath(), pq = QFileInfo(quick).absoluteFilePath();
        auto blocked = std::make_shared<std::atomic<bool>>(true);
        auto inLook = std::make_shared<std::atomic<int>>(0);
        lib.setLookHookForTest([blocked, inLook, ps](const QString &path) {
            if (path != ps) return;
            ++*inLook;
            QElapsedTimer w;   // at most 8 s (a look on the main thread would hold the row that long, not for ever)
            w.start();
            while (blocked->load() && w.elapsed() < 8000) QThread::msleep(5);
        });
        auto unblock = qScopeGuard([blocked] { *blocked = false; });
        lib.setBusyPaths({ps});
        QElapsedTimer t;
        t.start();
        lib.setBusyPaths({});
        QVERIFY2(t.elapsed() < 200, "the release waited for the look");
        QVERIFY(QTest::qWaitFor([&] { return inLook->load() == 1; }, 5000));
        // the main thread goes on: a timer of the event loop fires while the look hangs
        int ticks = 0;
        QTimer tick;
        connect(&tick, &QTimer::timeout, [&] { ++ticks; });
        tick.start(50);
        QTest::qWait(1500);
        tick.stop();
        QVERIFY2(ticks >= 20, qPrintable(QStringLiteral("the main thread stood: %1 ticks").arg(ticks)));
        QVERIFY2(!lib.sharedFileAt(ps, nullptr), "listed before its look answered");
        QVERIFY2(lib.heldForDownload(ps), "not held while its look hangs");
        // another download ends: its file is looked at beside the one that hangs
        lib.setBusyPaths({pq});
        lib.setBusyPaths({});
        QVERIFY2(QTest::qWaitFor([&] { return lib.sharedFileAt(pq, nullptr); }, 5000), "the other file waits for the look that hangs");
        QVERIFY(!lib.sharedFileAt(ps, nullptr));
        *blocked = false;   // the drive answers
        QVERIFY2(QTest::qWaitFor([&] { return lib.sharedFileAt(ps, nullptr); }, 5000), "not listed once its look answered");
        // a look that hangs at the quit: not waited for
        *blocked = true;
        lib.setBusyPaths({ps});
        lib.setBusyPaths({});
        QVERIFY(QTest::qWaitFor([&] { return inLook->load() == 2; }, 5000));
        t.restart();
        lib.stop();
        qInfo("stopped in %lld ms with a look that hangs", t.elapsed());
        QVERIFY2(t.elapsed() < 2000, "the stop waited for the look");
    }

    // [mine-614i] a file let go of while its folder is away: never looked at again for later downloads (the scan that
    // takes the folder back compares it), and offered again when the folder is back
    void afterBusyAwayNotLooked()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("nas"));
        const QString file = share + QStringLiteral("/Archive 07.bin");
        writeFile(file, randomBytes(70000, 53));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath();
        auto looks = std::make_shared<std::atomic<int>>(0);
        lib.setLookHookForTest([looks, p](const QString &path) { if (path == p) ++*looks; });
        lib.setBusyPaths({p});
        QVERIFY(QDir().rename(share, share + QStringLiteral(".away")));   // the drive goes
        lib.setBusyPaths({});
        QVERIFY2(QTest::qWaitFor([&] { return lib.offlineFiles().contains(p); }, 20000), "not offline");
        QVERIFY(lib.waitIdle(20000));
        const int before = looks->load();
        for (int i = 0; i < 10; ++i) {   // other downloads start and end
            lib.setBusyPaths({r.dir.filePath(QStringLiteral("elsewhere/Other %1.bin").arg(i))});
            lib.setBusyPaths({});
            QTest::qWait(20);
        }
        QTest::qWait(1500);
        qInfo("looks at the away file: %d at its release, %d for 10 other downloads", before, looks->load() - before);
        QCOMPARE(looks->load(), before);
        QVERIFY(!lib.heldForDownload(p));   // away, not held for the download
        QVERIFY(QDir().rename(share + QStringLiteral(".away"), share));   // the drive is back
        QVERIFY2(QTest::qWaitFor([&] { return lib.sharedFileAt(p, nullptr); }, 40000), "not offered again when back");
        lib.stop();
    }

    // [mine-614i] a file a download changed and let go of is held (heldForDownload: a torrent that shares it is not
    // stopped for it) for exactly as long as it is hidden: through a scan that started after the release (which ended
    // the hold of mine-614b) and a slow reading, until it is offered again with what is on the disk
    void afterBusyHeldUntilRead()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString file = share + QStringLiteral("/Sample Show 1x02.bin");
        writeFile(file, randomBytes(1200000, 54));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath();
        QVERIFY(lib.sharedFileAt(p, nullptr));
        lib.setBusyPaths({p});
        QVERIFY(lib.heldForDownload(p));
        {   // a repair writes into it
            QFile f(p);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.seek(500000));
            QCOMPARE(f.write(randomBytes(16384, 55)), qint64(16384));
        }
        lib.hashGate()->setLimit(64 * 1024);   // about 19 s for the file
        auto unlimit = qScopeGuard([&] { lib.hashGate()->setLimit(0); });
        // in the list the networks get: shared, not hidden, and hashed (an entry a scan made new is not, until read)
        auto inList = [&] {
            SharedFile sf;
            return lib.sharedFileAt(p, &sf) && sf.hashed;
        };
        QStringList bad;
        QTimer watch;
        connect(&watch, &QTimer::timeout, [&] {
            if (!inList() && !lib.heldForDownload(p)) bad << QStringLiteral("neither listed nor held");
        });
        watch.start(20);
        QElapsedTimer t;
        t.start();
        lib.setBusyPaths({});
        QVERIFY(QTest::qWaitFor([&] { return lib.hashingNow() > 0; }, 10000));
        qInfo("read from %lld ms after the release", t.elapsed());
        QSignalSpy listed(&lib, &Library::scanListed);
        lib.rescan();   // a scan that starts after the release (and the one the release asks for, 3 s after it)
        QVERIFY(QTest::qWaitFor([&] { return listed.count() >= 2; }, 15000));
        QTest::qWait(300);
        qInfo("%lld scan(s) listed the folder by %lld ms after the release; listed %d", qint64(listed.count()), t.elapsed(),
              int(inList()));
        QVERIFY2(!inList(), "the reading ended before the scans: the row tests nothing");
        QVERIFY2(lib.heldForDownload(p), "not held after the scan, while hidden");
        hash::MultiHasher mh;
        QVERIFY(hash::MultiHasher::hashFile(p, mh));
        SharedFile now;
        QVERIFY2(QTest::qWaitFor([&] { return lib.sharedFileAt(p, &now) && now.hashes.ed2k == mh.hashes().ed2k; }, 60000),
                 "not offered again with what is on the disk");
        watch.stop();
        QVERIFY2(bad.isEmpty(), qPrintable(QStringLiteral("%1 times, first: %2").arg(bad.size()).arg(bad.value(0))));
        lib.stop();
    }

    // [mine-614i] a file let go of that another program goes on writing: every reading of it fails ("changed while it
    // was read"); it is read again with growing pauses (not at once, over and over), stays hidden meanwhile, and is
    // listed with what is on the disk once it is still. [hash-614d] Its readings are told by hashRuns() (each reading
    // counts once when it starts), not by the edges of hashingNow() seen by the timer: a failed reading and the one a
    // scan asked for while it ran (m_again) follow each other within about 10 ms, one edge for a timer that misses the
    // gap, and the second reading was never written into ("not read again while it changed", 2 of 3 with a 30 ms timer)
    void afterBusyKeepsChanging_data()
    {
        QTest::addColumn<int>("pollMs");
        QTest::newRow("10 ms") << 10;
        QTest::newRow("30 ms") << 30;
    }
    void afterBusyKeepsChanging()
    {
        QFETCH(int, pollMs);
        qputenv("MX_TEST_MINUTE_MS", "2000");   // pauses of 1, 2, 4 s...; "still" after a third of a second
        auto unenv = qScopeGuard([] { qunsetenv("MX_TEST_MINUTE_MS"); });
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString file = share + QStringLiteral("/Sample Log 09.bin");
        writeFile(file, randomBytes(600000, 56));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath();
        lib.setBusyPaths({p});
        auto append = [&](int n, quint32 seed) {
            QFile f(p);
            if (f.open(QIODevice::Append)) f.write(randomBytes(n, seed));
        };
        append(50000, 57);   // the download wrote it
        lib.hashGate()->setLimit(400 * 1024);   // a reading takes about 1.5 s
        auto unlimit = qScopeGuard([&] { lib.hashGate()->setLimit(0); });
        QElapsedTimer c;
        QList<qint64> starts, ends;
        int touched = 0, lastRuns = lib.hashRuns();
        const int runs0 = lastRuns;
        bool reading = false, touchedThis = false;
        QStringList bad;
        QTimer watch;
        connect(&watch, &QTimer::timeout, [&] {
            const bool now = lib.hashingNow() > 0;
            const int runs = lib.hashRuns();
            if (runs != lastRuns) {   // [hash-614d] a reading (or more) started since the last look
                const qint64 at = c.elapsed();
                if (starts.size() > ends.size()) ends << at;   // the one before ended in between (a gap not seen)
                starts << at;
                if (!now) ends << at;   // and this one ended too
                lastRuns = runs;
                touchedThis = false;
            } else if (!now && reading && starts.size() > ends.size()) {
                ends << c.elapsed();
            }
            reading = now;
            if (now && !touchedThis && touched < 4 && !starts.isEmpty() && c.elapsed() - starts.last() > 300) {   // the other program writes
                append(1000, quint32(60 + touched));
                ++touched;
                touchedThis = true;
            }
            SharedFile sf;
            if (lib.sharedFileAt(p, &sf) && sf.hashed && sf.size != QFileInfo(p).size())
                bad << QStringLiteral("%1 ms: listed with %2 bytes, %3 on the disk").arg(c.elapsed()).arg(sf.size).arg(QFileInfo(p).size());
        });
        c.start();
        watch.start(pollMs);
        lib.setBusyPaths({});
        QVERIFY2(QTest::qWaitFor([&] { return touched >= 4; }, 60000), "not read again while it changed");
        hash::MultiHasher mh;
        SharedFile now;
        const bool listed = QTest::qWaitFor([&] {
            if (!(lib.sharedFileAt(p, &now) && now.hashed)) return false;
            return QFileInfo(p).size() == now.size;
        }, 90000);
        watch.stop();
        QVERIFY(hash::MultiHasher::hashFile(p, mh));
        QStringList gaps;
        qint64 most = 0;
        for (int i = 0; i + 1 < starts.size() && i < ends.size(); ++i) {
            gaps << QString::number(starts.at(i + 1) - ends.at(i));
            most = qMax(most, starts.at(i + 1) - ends.at(i));
        }
        qInfo("%lld readings (%d by hashRuns), pauses between them (ms): %s; listed %d after %lld ms", qint64(starts.size()), lib.hashRuns() - runs0,
              qPrintable(gaps.join(QLatin1String(", "))), int(listed), c.elapsed());
        QVERIFY2(listed, "not listed once it was still");
        QCOMPARE(now.hashes.ed2k, mh.hashes().ed2k);
        QVERIFY2(lib.hashRuns() - runs0 <= 10, "read again over and over");
        QVERIFY2(most >= 3000, "the pauses did not grow");
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1String("; "))));
        lib.stop();
    }
    // [rev2 mine-614h] a file let go of, changed, and unreadable (its read fails): never offered with the old entry, and
    // not hidden for good (the scan after the release, then a read once it is readable again)
    void rev2AfterBusyUnreadable()
    {
        qputenv("MX_TEST_MINUTE_MS", "3000");
        auto unenv = qScopeGuard([] { qunsetenv("MX_TEST_MINUTE_MS"); });   // [mine-614i] not for the rows after it
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString share = dir.filePath(QStringLiteral("share"));
        const QString file = share + QStringLiteral("/Sample Clip 08.bin");
        writeFile(file, randomBytes(200003, 41));
        {
            QFile f(file);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        Library lib(&settings, &db);
        lib.addFolder(share, true);
        lib.start();
        QVERIFY(lib.waitIdle(60000));
        const QString p = QFileInfo(file).absoluteFilePath();
        SharedFile old;
        QVERIFY(lib.sharedFileAt(p, &old) && old.hashed);
        lib.setBusyPaths({p});
        {
            QFile f(p);
            QVERIFY(f.open(QIODevice::Append));
            f.write(randomBytes(50000, 42));
        }
        Unreadable lock;   // [mine-614j] (on Windows a handle that shares nothing)
        QVERIFY(lock.make(p));
        QFile probe(p);
        const bool locked = !probe.open(QIODevice::ReadOnly);
        QStringList bad;
        QObject watch;
        connect(&lib, &Library::sharedFilesUpdated, &watch, [&](const QList<SharedFile> &l) {
            for (const SharedFile &sf : l)
                if (QFileInfo(sf.path).absoluteFilePath() == p && sf.hashed && sf.hashes.ed2k == old.hashes.ed2k) bad << QStringLiteral("pushed with the old hashes");
        });
        lib.setBusyPaths({});
        QElapsedTimer c;
        c.start();
        qint64 listedAt = -1;
        bool readable = false;
        while (c.elapsed() < 20000) {
            // its read failed (a second is enough here); readable again before the scan after the release (3 s) sees it
            if (!readable && c.elapsed() > 1000) readable = lock.undo();
            SharedFile sf;
            if (lib.findByHash(old.hashes, nullptr)) bad << QStringLiteral("%1 ms: found by its old hashes").arg(c.elapsed());
            if (lib.sharedFileAt(p, &sf)) {
                if (sf.hashed && sf.hashes.ed2k == old.hashes.ed2k) bad << QStringLiteral("%1 ms: listed with the old entry").arg(c.elapsed());
                if (listedAt < 0) listedAt = c.elapsed();
            }
            QTest::qWait(50);
        }
        SharedFile mid;
        const bool listedMid = lib.sharedFileAt(p, &mid);
        qInfo("rev2: read refused %d; listed again after %lld ms (size %lld, hashed %d)", int(locked), listedAt, listedMid ? mid.size : -1, int(listedMid && mid.hashed));
        const bool hashedNew = QTest::qWaitFor([&] { SharedFile sf; return lib.sharedFileAt(p, &sf) && sf.hashed && sf.size == 250003; }, 120000);
        qInfo("rev2: readable again: hashed with the new size %d", int(hashedNew));
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1String("; "))));
        QVERIFY2(listedAt >= 0 || hashedNew, "hidden for good");
        QVERIFY(hashedNew);
        lib.stop();
    }

    // [rev2 mine-614h] a download holds a folder of many files and lets go of it: the time setBusyPaths takes on the
    // calling (main) thread, unchanged files (a stat each) and every file touched (a stat each, then read again)
    void rev2AfterBusyMany_data()
    {
        QTest::addColumn<bool>("touch");
        QTest::newRow("unchanged") << false;
        QTest::newRow("touched") << true;
    }
    void rev2AfterBusyMany()
    {
        QFETCH(bool, touch);
        const int n = 2000;   // [mine-614i] 20,000 in the review: past the suite's time limit
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString share = dir.filePath(QStringLiteral("share"));
        const QString pack = share + QStringLiteral("/Sample Pack");
        QDir().mkpath(pack);
        const QDateTime oldTime = QDateTime::currentDateTimeUtc().addSecs(-3600);
        for (int i = 0; i < n; ++i) {
            const QString f = pack + QStringLiteral("/item %1.bin").arg(i, 5, 10, QLatin1Char('0'));
            writeFile(f, QByteArray::number(i) + QByteArray(64, 'x'));
            QFile h(f);
            if (h.open(QIODevice::ReadWrite)) h.setFileTime(oldTime, QFileDevice::FileModificationTime);
        }
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        Library lib(&settings, &db);
        lib.addFolder(share, true);
        lib.start();
        QVERIFY(lib.waitIdle(600000));
        QCOMPARE(int(lib.files().size()), n);
        const QString folder = QFileInfo(pack).absoluteFilePath();
        lib.setBusyPaths({folder});
        QCOMPARE(int(lib.files().size()), 0);
        if (touch)
            for (int i = 0; i < n; ++i) {
                QFile h(pack + QStringLiteral("/item %1.bin").arg(i, 5, 10, QLatin1Char('0')));
                if (h.open(QIODevice::ReadWrite)) h.setFileTime(QDateTime::currentDateTimeUtc(), QFileDevice::FileModificationTime);
            }
        const int runs = lib.hashRuns();
        QElapsedTimer c;
        c.start();
        lib.setBusyPaths({});
        const qint64 ms = c.elapsed();
        // [mine-614i] "at once": as soon as the look (off this thread) has answered
        while (int(lib.files().size()) < n && c.elapsed() < 2000) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        const int listedNow = int(lib.files().size());
        qInfo("rev2 %s: listed %d after %lld ms", QTest::currentDataTag(), listedNow, c.elapsed());
        QVERIFY(lib.waitIdle(600000));
        QTest::qWait(4000);
        QVERIFY(lib.waitIdle(600000));
        qInfo("rev2 %s: setBusyPaths released %d files in %lld ms on this thread; listed at once %d; after the reads %d; read again %d",
              QTest::currentDataTag(), n, ms, listedNow, int(lib.files().size()), lib.hashRuns() - runs);
        QCOMPARE(int(lib.files().size()), n);
        if (!touch) QCOMPARE(listedNow, n);
        lib.stop();
    }

    // ---- [rev-h] review rows (delete side and the hash-614 hold) ----
    // Q2: a delete that took one file of a folder and failed on the other (the user's): at the release the one left is
    // offered again at once, not read again; the one taken is not offered and the scan drops it
    void revDeleteFailedShownAgain()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString taken = share + QStringLiteral("/Pack/Lecture 01.bin");
        const QString left = share + QStringLiteral("/Pack/My Notes.bin");
        writeFile(taken, randomBytes(200000, 41));
        writeFile(left, randomBytes(150000, 42));
        ageFile(taken, -3600);
        ageFile(left, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString pt = QFileInfo(taken).absoluteFilePath(), pl = QFileInfo(left).absoluteFilePath();
        QVERIFY(lib.sharedFileAt(pt, nullptr) && lib.sharedFileAt(pl, nullptr));
        const QString folder = QFileInfo(share + QStringLiteral("/Pack")).absoluteFilePath();
        lib.setBusyPaths({folder}, {folder});   // the delete's plan: the folder
        QVERIFY(!lib.sharedFileAt(pl, nullptr));
        QVERIFY(QFile::remove(taken));
        const int runs = lib.hashRuns();
        lib.setBusyPaths({}, {});   // the delete ends (failed on the user's file)
        // [mine-614i] at once: as soon as its look (off the main thread) has answered, within a second
        QElapsedTimer seen;
        seen.start();
        while (!lib.sharedFileAt(pl, nullptr) && seen.elapsed() < 1000) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        const bool leftAtOnce = lib.sharedFileAt(pl, nullptr);
        qInfo("the file the delete left offered again after %lld ms", seen.elapsed());
        const bool takenAtOnce = lib.sharedFileAt(pt, nullptr);
        qInfo("at the release: left listed %d, taken listed %d", int(leftAtOnce), int(takenAtOnce));
        QVERIFY2(leftAtOnce, "the user's file the delete left is not offered again at once");
        QVERIFY(QTest::qWaitFor([&] { return !lib.sharedFileAt(pt, nullptr) && !lib.isScanning(); }, 15000));
        QTest::qWait(4500);   // the scan the release asks for (3 s)
        QVERIFY(lib.waitIdle(30000));
        QVERIFY2(lib.sharedFileAt(pl, nullptr), "the user's file is hidden after the scan");
        QVERIFY2(!lib.sharedFileAt(pt, nullptr), "the taken file is listed after the scan");
        QCOMPARE(lib.hashRuns(), runs);
        lib.stop();
    }

    // Q1 (a dead drive): a file let go of while its shared folder is away stays marked; the scan keeps the folder's
    // entries (offline, B6) and so the mark; every later change of the busy paths looks at it on the main thread.
    // When the folder is back, the file is offered again. Run under strace to count the looks (markers below)
    void revOfflineMarkLooks()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("nas"));
        const QString file = share + QStringLiteral("/Archive 03.bin");
        writeFile(file, randomBytes(120000, 43));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath();
        QVERIFY(lib.sharedFileAt(p, nullptr));
        lib.setBusyPaths({p});
        QVERIFY(QDir().rename(share, share + QStringLiteral(".away")));   // the drive goes
        lib.setBusyPaths({});
        QVERIFY2(QTest::qWaitFor([&] { return lib.offlineFiles().contains(p); }, 20000), "not offline");
        QVERIFY(lib.waitIdle(20000));
        QFileInfo::exists(r.dir.filePath(QStringLiteral("REV-MARK-BEGIN")));
        for (int i = 0; i < 5; ++i) {   // other downloads start and end
            lib.setBusyPaths({r.dir.filePath(QStringLiteral("elsewhere/Other %1.bin").arg(i))});
            lib.setBusyPaths({});
        }
        QFileInfo::exists(r.dir.filePath(QStringLiteral("REV-MARK-END")));
        QVERIFY(QDir().rename(share + QStringLiteral(".away"), share));   // the drive is back
        QElapsedTimer t;
        t.start();
        const bool back = QTest::qWaitFor([&] { return lib.sharedFileAt(p, nullptr); }, 40000);
        qInfo("offered again %d after %lld ms", int(back), t.elapsed());
        QVERIFY2(back, "the file of a drive that is back is not offered again");
        lib.stop();
    }

    // Q3 rename: a file deleted under a delete (missing, marked) and before the scan another folder renamed onto its
    // name (Library::renamePaths): the moved entry is offered at once, as before
    void revRenameOntoMissingMark()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString x = share + QStringLiteral("/Set X"), y = share + QStringLiteral("/Set Y");
        writeFile(x + QStringLiteral("/Track.bin"), randomBytes(100000, 44));
        writeFile(y + QStringLiteral("/Track.bin"), randomBytes(110000, 45));
        ageFile(x + QStringLiteral("/Track.bin"), -3600);
        ageFile(y + QStringLiteral("/Track.bin"), -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString ax = QFileInfo(x).absoluteFilePath(), ay = QFileInfo(y).absoluteFilePath();
        SharedFile ys;
        QVERIFY(lib.sharedFileAt(ay + QStringLiteral("/Track.bin"), &ys));
        lib.setBusyPaths({ax}, {ax});
        QVERIFY(QDir(ax).removeRecursively());   // the delete took the folder
        lib.setBusyPaths({}, {});
        QVERIFY(QDir().rename(ay, ax));
        lib.renamePaths(ay, ax);
        SharedFile now;
        const bool atOnce = lib.sharedFileAt(ax + QStringLiteral("/Track.bin"), &now) && now.hashes.ed2k == ys.hashes.ed2k;
        QElapsedTimer t;
        t.start();
        const bool later = QTest::qWaitFor([&] { return lib.sharedFileAt(ax + QStringLiteral("/Track.bin"), &now) && now.hashes.ed2k == ys.hashes.ed2k; }, 20000);
        qInfo("renamed onto the deleted file's name: listed at once %d, later %d after %lld ms", int(atOnce), int(later), t.elapsed());
        QVERIFY(later);
        QVERIFY2(atOnce, "the renamed file is hidden under the deleted file's mark");
        lib.stop();
    }

    // Q3 hold: a file changed under a download, let go of, read again; a rename holds and moves it while it is read:
    // offered under its new name with what is on the disk, read once, never with the old hashes, not under the old name
    void revChangedReadUnderRenameHold()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString d = share + QStringLiteral("/Dir D"), e = share + QStringLiteral("/Dir E");
        const QString file = d + QStringLiteral("/Talk.bin"), moved = e + QStringLiteral("/Talk.bin");
        writeFile(file, randomBytes(1500000, 46));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath(), np = QFileInfo(moved).absoluteFilePath();
        SharedFile old;
        QVERIFY(lib.sharedFileAt(p, &old));
        lib.setBusyPaths({p});
        {
            QFile f(p);
            QVERIFY(f.open(QIODevice::Append));
            f.write(randomBytes(600000, 47));
        }
        QStringList bad;
        QObject watch;
        connect(&lib, &Library::sharedFilesUpdated, &watch, [&](const QList<SharedFile> &l) {
            for (const SharedFile &sf : l)
                if (sf.hashes.ed2k == old.hashes.ed2k) bad << QStringLiteral("pushed with the old hashes as %1").arg(sf.path);
        });
        lib.hashGate()->setLimit(1024 * 1024);
        const int runs = lib.hashRuns();
        lib.setBusyPaths({});
        QVERIFY2(!lib.sharedFileAt(p, nullptr), "changed file listed at the release");
        QVERIFY2(QTest::qWaitFor([&] { return background::openUnder(p) > 0; }, 10000), "not read again");
        QTest::qWait(200);
        const quint64 tok = lib.hashGate()->hold(QFileInfo(d).absoluteFilePath());
        QVERIFY(QTest::qWaitFor([&] { return background::openUnder(QFileInfo(d).absoluteFilePath()) == 0; }, 10000));
        QVERIFY(QDir().rename(d, e));
        lib.renamePaths(QFileInfo(d).absoluteFilePath(), QFileInfo(e).absoluteFilePath());
        if (lib.sharedFileAt(np, nullptr)) bad << QStringLiteral("listed under the new name before it was read");
        lib.hashGate()->release(tok);
        lib.hashGate()->setLimit(0);
        hash::MultiHasher mh;
        QVERIFY(hash::MultiHasher::hashFile(np, mh));
        const FileHashes disk = mh.hashes();
        SharedFile now;
        QElapsedTimer t;
        t.start();
        const bool ok = QTest::qWaitFor([&] { return lib.sharedFileAt(np, &now) && now.hashes.ed2k == disk.ed2k; }, 30000);
        qInfo("offered under the new name %d after %lld ms, reads %d", int(ok), t.elapsed(), lib.hashRuns() - runs);
        QVERIFY2(ok, "hidden under the new name");
        QVERIFY(!lib.sharedFileAt(p, nullptr));
        QVERIFY(!lib.findByHash(old.hashes, nullptr));
        QVERIFY(lib.waitIdle(20000));
        QTest::qWait(4000);
        QVERIFY(lib.waitIdle(20000));
        QVERIFY2(lib.sharedFileAt(np, &now) && now.hashes.ed2k == disk.ed2k, "gone after the scan");
        qInfo("reads in all %d", lib.hashRuns() - runs);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1String("; "))));
        lib.stop();
    }

    // [rev-i] a mark whose entry was forgotten (a delete from the Shared page while the file was hidden after a
    // download let go of it) is not left behind: a folder renamed later onto the same name is offered at once
    void revRenameOntoForgottenMark()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString x = share + QStringLiteral("/Set X"), y = share + QStringLiteral("/Set Y");
        writeFile(x + QStringLiteral("/Track.bin"), randomBytes(100000, 54));
        writeFile(y + QStringLiteral("/Track.bin"), randomBytes(110000, 55));
        ageFile(x + QStringLiteral("/Track.bin"), -3600);
        ageFile(y + QStringLiteral("/Track.bin"), -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString ax = QFileInfo(x).absoluteFilePath(), ay = QFileInfo(y).absoluteFilePath();
        const QString px = ax + QStringLiteral("/Track.bin");
        SharedFile ys;
        QVERIFY(lib.sharedFileAt(ay + QStringLiteral("/Track.bin"), &ys));
        lib.setBusyPaths({px});   // a download holds it
        QVERIFY(QFile::remove(px));   // and takes it away (the user deleted it meanwhile)
        lib.setBusyPaths({});   // let go of: marked, the look finds it not there
        QTest::qWait(300);
        lib.forgetPaths({px});   // deleted from the Shared page: the entry goes
        QTest::qWait(4500);   // the scan the release asks for
        QVERIFY(lib.waitIdle(20000));
        QVERIFY(QDir(ax).removeRecursively());
        QVERIFY(QDir().rename(ay, ax));
        lib.renamePaths(ay, ax);
        SharedFile now;
        const bool atOnce = lib.sharedFileAt(px, &now) && now.hashes.ed2k == ys.hashes.ed2k;
        QTest::qWait(3000);
        const bool later = lib.sharedFileAt(px, &now) && now.hashes.ed2k == ys.hashes.ed2k;
        qInfo("renamed onto a forgotten mark: listed at once %d, after 3 s %d", int(atOnce), int(later));
        QVERIFY2(atOnce && later, "the renamed file is hidden under a mark left by a forgotten entry");
        lib.stop();
    }

    // [rev-i] a delete that starts while the look of a file a download let go of has not answered (it hangs), and
    // ends: taken, the file is not listed and not held for a download; left (the delete failed), it is listed again
    void revDeleteDuringHangingLook_data()
    {
        QTest::addColumn<bool>("taken");
        QTest::newRow("taken") << true;
        QTest::newRow("failed") << false;
    }
    void revDeleteDuringHangingLook()
    {
        QFETCH(bool, taken);
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString file = share + QStringLiteral("/Pack/Lecture 02.bin");
        writeFile(file, randomBytes(150000, 56));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath();
        QVERIFY(lib.sharedFileAt(p, nullptr));
        auto gate = std::make_shared<std::atomic<int>>(0);   // 0 hang, 1 go
        auto looked = std::make_shared<std::atomic<int>>(0);
        lib.setLookHookForTest([gate, looked, p](const QString &path) {
            if (path != p) return;
            looked->fetch_add(1);
            while (gate->load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        });
        lib.setBusyPaths({p});   // a download holds it
        lib.setBusyPaths({});    // and lets go of it: the look hangs
        QVERIFY(QTest::qWaitFor([&] { return looked->load() >= 1; }, 5000));
        const bool heldBefore = lib.heldForDownload(p);
        const QString folder = QFileInfo(share + QStringLiteral("/Pack")).absoluteFilePath();
        lib.setBusyPaths({folder}, {folder});   // a delete starts
        if (taken) QVERIFY(QFile::remove(p));
        const bool heldInDelete = lib.heldForDownload(p);
        gate->store(1);   // the look answers while the delete runs
        QTest::qWait(300);
        QVERIFY2(!lib.sharedFileAt(p, nullptr), "listed while a delete runs");
        lib.setBusyPaths({}, {});   // the delete ends
        QElapsedTimer t;
        t.start();
        if (taken) {
            QTest::qWait(1000);
            qInfo("held before the delete %d, in the delete %d (file %s), after %d", int(heldBefore), int(heldInDelete),
                  QFileInfo::exists(p) ? "there" : "gone", int(lib.heldForDownload(p)));
            QVERIFY2(!lib.sharedFileAt(p, nullptr), "the deleted file is listed");
            QTest::qWait(4000);   // the scan the release asks for ends mine-614b's hold (m_released)
            QVERIFY(lib.waitIdle(20000));
            QVERIFY(!lib.sharedFileAt(p, nullptr));
            QVERIFY2(!lib.heldForDownload(p), "the deleted file is held for a download after the scan");
        } else {
            const bool back = QTest::qWaitFor([&] { return lib.sharedFileAt(p, nullptr); }, 5000);
            qInfo("held before the delete %d, in the delete %d, after %d; the left file listed %d after %lld ms", int(heldBefore),
                  int(heldInDelete), int(lib.heldForDownload(p)), int(back), t.elapsed());
            QVERIFY2(back, "the file the failed delete left is not listed again");
            QTest::qWait(4000);
            QVERIFY(lib.waitIdle(20000));
            QVERIFY2(lib.sharedFileAt(p, nullptr), "the left file is hidden after the scan");
            QVERIFY2(!lib.heldForDownload(p), "the file a delete let go of is held for a download after the scan");
        }
        lib.stop();
    }

    // [rev2 mine-614i] A: the quit with a look that hangs, or that answers while the program ends. Run alone (REV2_QUIT=1),
    // the process ends right after the row: the thread is left running into the exit
    void rev2QuitLook_data()
    {
        QTest::addColumn<int>("sleepMs");
        QTest::newRow("hangs") << 600000;
        for (int d : {0, 1, 2, 3, 5, 8, 12, 20, 40}) QTest::newRow(qPrintable(QStringLiteral("answers%1").arg(d))) << d;
    }
    void rev2QuitLook()
    {
        if (qEnvironmentVariableIsEmpty("REV2_QUIT")) QSKIP("run alone with REV2_QUIT=1");
        QFETCH(int, sleepMs);
        auto r = std::make_unique<RevLib>();
        const QString share = r->dir.filePath(QStringLiteral("share"));
        const QString file = share + QStringLiteral("/Sample Quit 01.bin");
        writeFile(file, randomBytes(30000, 81));
        ageFile(file, -3600);
        QVERIFY(r->up({share}));
        const QString p = QFileInfo(file).absoluteFilePath();
        auto entered = std::make_shared<std::atomic<int>>(0);
        r->lib->setLookHookForTest([entered, sleepMs](const QString &) {
            ++*entered;
            if (sleepMs >= 600000) { for (;;) QThread::sleep(1); }   // a drive that never answers
            QThread::msleep(sleepMs);
        });
        r->lib->setBusyPaths({p});
        r->lib->setBusyPaths({});
        QVERIFY(QTest::qWaitFor([&] { return entered->load() == 1; }, 5000));
        r.reset();   // ~Library: stop, then the database and the folder go; the process ends after the row
    }

    // [rev2 mine-614i] A: five drives hang. Four looks hang (the limit), a fifth and a sixth file let go of are never looked
    // at: shown by the scan that each release asks for (3 s), while the looks still hang. Threads counted
    void rev2FiveHanging()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        QStringList ps;
        for (int i = 0; i < 6; ++i) {
            const QString f = share + QStringLiteral("/Drive %1/Sample %1.bin").arg(i);
            writeFile(f, randomBytes(20000 + i, 90 + i));
            ageFile(f, -3600);
            ps << QFileInfo(f).absoluteFilePath();
        }
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        auto blocked = std::make_shared<std::atomic<bool>>(true);
        auto looked = std::make_shared<QSet<QString>>();
        auto mx = std::make_shared<QMutex>();
        const QStringList hung = ps.mid(0, 5);
        lib.setLookHookForTest([blocked, looked, mx, hung](const QString &path) {
            { QMutexLocker l(mx.get()); looked->insert(path); }
            if (!hung.contains(path)) return;
            QElapsedTimer w;
            w.start();
            while (blocked->load() && w.elapsed() < 60000) QThread::msleep(5);
        });
        auto unblock = qScopeGuard([blocked] { *blocked = false; });
        auto tasks = [] { return QDir(QStringLiteral("/proc/self/task")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(); };
        const int t0 = tasks();
        QElapsedTimer t;
        t.start();
        QList<qint64> shownAt(6, -1);
        for (int i = 0; i < 6; ++i) {
            lib.setBusyPaths({ps[i]});
            lib.setBusyPaths({});
            QTest::qWait(1200);
            qInfo("rev2: after release %d (%lld ms): looks running %d, threads +%d", i, t.elapsed(), lib.looksRunningForTest(), int(tasks() - t0));
        }
        QVERIFY2(lib.looksRunningForTest() <= 4, "more than four looks");
        {
            QMutexLocker l(mx.get());
            qInfo("rev2: looked at: 0:%d 1:%d 2:%d 3:%d 4:%d 5:%d", int(looked->contains(ps[0])), int(looked->contains(ps[1])),
                  int(looked->contains(ps[2])), int(looked->contains(ps[3])), int(looked->contains(ps[4])), int(looked->contains(ps[5])));
        }
        const qint64 lastRelease = t.elapsed() - 1200;
        while (t.elapsed() < lastRelease + 20000) {
            for (int i = 0; i < 6; ++i)
                if (shownAt[i] < 0 && lib.sharedFileAt(ps[i], nullptr)) shownAt[i] = t.elapsed();
            if (!shownAt.contains(-1)) break;
            QTest::qWait(50);
        }
        qInfo("rev2: shown at (ms from start, last release at %lld): %lld %lld %lld %lld %lld %lld; held now %d %d", lastRelease,
              shownAt[0], shownAt[1], shownAt[2], shownAt[3], shownAt[4], shownAt[5], int(lib.heldForDownload(ps[4])), int(lib.heldForDownload(ps[5])));
        QVERIFY2(!shownAt.contains(-1), "a file stays hidden while four looks hang");
        QVERIFY(lib.looksRunningForTest() == 4);   // the looks still hang
        *blocked = false;
        QVERIFY(QTest::qWaitFor([&] { return lib.looksRunningForTest() == 0; }, 10000));
        for (int i = 0; i < 6; ++i) QVERIFY(lib.sharedFileAt(ps[i], nullptr));
        lib.stop();
    }

    // [rev2 mine-614i] C: a file a download changed and let go of, hidden and held until read (slow read), which the user
    // then unshares: not held at once (a torrent that shares it is stopped), not listed
    void rev2UnshareWhileMarked_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("excludeSubfolder") << 0;
        QTest::newRow("removeFolder") << 1;
    }
    void rev2UnshareWhileMarked()
    {
        QFETCH(int, how);
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString sub = share + QStringLiteral("/Season 2");
        const QString file = sub + QStringLiteral("/Sample Show 2x03.bin");
        writeFile(file, randomBytes(1200000, 61));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath();
        lib.setBusyPaths({p});
        {
            QFile f(p);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.seek(400000));
            QCOMPARE(f.write(randomBytes(16384, 62)), qint64(16384));
        }
        lib.hashGate()->setLimit(64 * 1024);
        auto unlimit = qScopeGuard([&] { lib.hashGate()->setLimit(0); });
        lib.setBusyPaths({});
        QVERIFY(QTest::qWaitFor([&] { return lib.hashingNow() > 0; }, 10000));
        QVERIFY2(lib.heldForDownload(p), "not held while it is read");
        QVERIFY(!lib.sharedFileAt(p, nullptr));
        if (how == 0) lib.excludeFolder(QFileInfo(sub).absoluteFilePath(), true);
        else lib.removeFolder(share);
        const bool heldAfter = lib.heldForDownload(p);
        qInfo("rev2: held right after the unshare: %d", int(heldAfter));
        QVERIFY2(!heldAfter, "held after the user unshared it");
        QElapsedTimer t;
        t.start();
        QStringList bad;
        while (t.elapsed() < 25000) {
            if (lib.heldForDownload(p)) bad << QStringLiteral("%1 ms: held").arg(t.elapsed());
            if (lib.sharedFileAt(p, nullptr)) bad << QStringLiteral("%1 ms: listed").arg(t.elapsed());
            for (const SharedFile &sf : lib.files())
                if (QFileInfo(sf.path).absoluteFilePath() == p) bad << QStringLiteral("%1 ms: in files()").arg(t.elapsed());
            QTest::qWait(100);
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.mid(0, 5).join(QLatin1String("; "))));
        lib.stop();
    }

    // [rev2 mine-614i] C: a file a download changed and let go of that cannot be read: how long it is held, and that the
    // scan that drops it ends the hold
    void rev2UnreadableHeld()
    {
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString file = share + QStringLiteral("/Sample Clip 09.bin");
        writeFile(file, randomBytes(100000, 63));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath();
        lib.setBusyPaths({p});
        {
            QFile f(p);
            QVERIFY(f.open(QIODevice::Append));
            f.write(randomBytes(5000, 64));
        }
        Unreadable lock;   // [mine-614j] (on Windows a handle that shares nothing; undone when the row ends)
        QVERIFY(lock.make(p));
#ifdef Q_OS_WIN
        // [mine-614k] a file kept open without sharing is listed by the scan (its rights allow reading) and may be a
        // virus scanner's for a moment: held while refused for five minutes, here five seconds
        qputenv("MX_TEST_MINUTE_MS", "1000");
        auto minute = qScopeGuard([] { qunsetenv("MX_TEST_MINUTE_MS"); });
#endif
        QFile probe(p);
        QVERIFY2(!probe.open(QIODevice::ReadOnly), "the file can be read here: the row tests nothing");
        QElapsedTimer t;
        t.start();
        lib.setBusyPaths({});
        qint64 heldEnd = -1;
        bool listed = false;
        while (t.elapsed() < 15000) {
            if (heldEnd < 0 && !lib.heldForDownload(p)) heldEnd = t.elapsed();
            if (lib.sharedFileAt(p, nullptr)) listed = true;
            QTest::qWait(50);
        }
        qInfo("rev2: unreadable after the release: held until %lld ms, listed %d, entry kept %d", heldEnd, int(listed),
              int(lib.sharedFileAt(p, nullptr)));
        QVERIFY(!listed);
        QVERIFY2(heldEnd >= 0, "held for good");
        lib.stop();
    }

    // [rev2 mine-614j] a file a download changed and let go of, read slowly; after the scans that end mine-614b's hold,
    // the reading is refused for about a second: by the file system (a virus scanner on Windows; here: no read right
    // for a second), or by a rename of OctoMX (holdFiles). Neither listed nor held is a torrent stopped "no longer shared"
    void rev2ReadRefusedHold_data()
    {
        QTest::addColumn<bool>("renameHold");
        QTest::newRow("refusedForASecond") << false;
        QTest::newRow("renameHold") << true;
    }
    void rev2ReadRefusedHold()
    {
        QFETCH(bool, renameHold);
        RevLib r;
        const QString share = r.dir.filePath(QStringLiteral("share"));
        const QString file = share + QStringLiteral("/Sample Show 3x04.bin");
        writeFile(file, randomBytes(1200000, 71));
        ageFile(file, -3600);
        QVERIFY(r.up({share}));
        Library &lib = *r.lib;
        const QString p = QFileInfo(file).absoluteFilePath();
        lib.setBusyPaths({p});
        {
            QFile f(p);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.seek(300000));
            QCOMPARE(f.write(randomBytes(16384, 72)), qint64(16384));
        }
        lib.hashGate()->setLimit(64 * 1024);
        auto unlimit = qScopeGuard([&] { lib.hashGate()->setLimit(0); lib.hashGate()->setPaused(false); });
        auto inList = [&] { SharedFile sf; return lib.sharedFileAt(p, &sf) && sf.hashed; };
        QStringList bad;
        QElapsedTimer t;
        QTimer watch;
        connect(&watch, &QTimer::timeout, [&] {
            if (!inList() && !lib.heldForDownload(p)) bad << QStringLiteral("%1 ms").arg(t.elapsed());
        });
        t.start();
        watch.start(20);
        lib.setBusyPaths({});
        QVERIFY(QTest::qWaitFor([&] { return lib.hashingNow() > 0; }, 10000));
        QSignalSpy listed(&lib, &Library::scanListed);
        lib.rescan();
        QVERIFY(QTest::qWaitFor([&] { return listed.count() >= 2; }, 15000));
        QTest::qWait(300);
        QVERIFY2(!inList(), "read before the scans: the row tests nothing");
        QVERIFY(lib.heldForDownload(p));
        lib.hashGate()->setPaused(true);   // the reading closes the file at its next block
        QTest::qWait(500);
        quint64 token = 0;
        Unreadable lock;   // [mine-614k] (on Windows a handle that shares nothing, as a virus scanner may hold it)
        if (renameHold) token = mx::background::holdFiles(p);
        else QVERIFY(lock.make(p));
        const qint64 refusedAt = t.elapsed();
        lib.hashGate()->setPaused(false);   // it opens the file again: refused
        QTest::qWait(1000);
        if (renameHold) mx::background::releaseFiles(token);
        else QVERIFY(lock.undo());
        lib.hashGate()->setLimit(0);
        const bool shown = QTest::qWaitFor([&] { return inList(); }, 20000);
        watch.stop();
        qInfo("rev2: refused at %lld ms for 1 s; listed again: %d (at %lld ms); neither listed nor held: %d times, first %s, last %s",
              refusedAt, int(shown), t.elapsed(), int(bad.size()), qPrintable(bad.value(0)), qPrintable(bad.value(bad.size() - 1)));
        QVERIFY2(bad.isEmpty(), "neither listed nor held: its torrent is stopped as no longer shared");
        QVERIFY(shown);
        lib.stop();
    }

    void scanAndHash()
    {
        Library lib(&m_settings, &m_db);
        QSignalSpy pushed(&lib, &Library::sharedFilesUpdated);
        QSignalSpy hashed(&lib, &Library::fileHashed);
        lib.addFolder(m_share, true);
        lib.start();
        QVERIFY(lib.waitIdle(60000));
        QCOMPARE(hashed.count(), 3);
        QCOMPARE(lib.fileCount(), 3);  // a.mp3, b.bin, sub/c.txt (skip.tmp excluded, .hidden hidden)
        QVERIFY(lib.isScanning() == false);
        QVERIFY(lib.scanStatus().startsWith(QStringLiteral("Sharing 3 files")));

        const QList<SharedFile> files = lib.files();
        QCOMPARE(files.size(), 3);
        SharedFile b;
        for (const SharedFile &f : files)
            if (f.name == QLatin1String("b.bin")) b = f;
        QVERIFY(b.hashed);
        hash::MultiHasher mh;
        QVERIFY(hash::MultiHasher::hashFile(m_share + QStringLiteral("/b.bin"), mh));
        QCOMPARE(b.hashes.ed2k, mh.hashes().ed2k);
        QCOMPARE(b.hashes.sha1, mh.hashes().sha1);
        QCOMPARE(b.hashes.tth, mh.hashes().tth);
        QCOMPARE(b.hashes.aich, mh.hashes().aich);
        QCOMPARE(b.hashes.sha256, mh.hashes().sha256);
        QCOMPARE(lib.ed2kPartHashes(b.hashes).size(), 2);
        QCOMPARE(lib.ed2kPartHashes(b.hashes), mh.ed2kPartHashes());

        for (const SharedFile &f : files) {
            if (f.name == QLatin1String("a.mp3")) {
                QCOMPARE(f.type, MediaType::Audio);
                QCOMPARE(f.durationSec, 26);
                QCOMPARE(f.bitrateKbps, 128);
                QCOMPARE(f.sampleRateHz, 44100);
            }
        }
        QCOMPARE(lib.files(m_share + QStringLiteral("/sub")).size(), 1);
        const QList<SharedFolder> folders = lib.folders();
        QCOMPARE(folders.size(), 2);   // share + implicit incoming dir
        QCOMPARE(folders.at(0).fileCount, 3);

        // LibraryAccess: find by a single hash kind, positional reads
        FileHashes q;
        q.sha1 = b.hashes.sha1;
        SharedFile found;
        QVERIFY(lib.findByHash(q, &found));
        QCOMPARE(found.name, QStringLiteral("b.bin"));
        QFile raw(m_share + QStringLiteral("/b.bin"));
        QVERIFY(raw.open(QIODevice::ReadOnly));
        raw.seek(9727990);
        QCOMPARE(lib.read(q, 9727990, 100), raw.read(100));
        QCOMPARE(lib.read(q, 9999990, 100).size(), 10);   // short read at EOF
        QVERIFY(lib.read(q, 20000000, 10).isEmpty());
        FileHashes wrong;
        wrong.sha1 = QByteArray(20, 'x');
        QVERIFY(!lib.findByHash(wrong, nullptr));
        // conflicting hash (right sha1, wrong ed2k) is not served
        FileHashes conflict = q;
        conflict.ed2k = QByteArray(16, 'y');
        QVERIFY(!lib.findByHash(conflict, nullptr));

        QTRY_VERIFY_WITH_TIMEOUT(pushed.count() >= 1, 5000);
        QCOMPARE(pushed.last().at(0).value<QList<SharedFile>>().size(), 3);
        lib.stop();
    }

    // [share-ed2k] B4 a cache row with the eD2k file hash but without its part hashes (an older version, a broken
    // write) was taken as hashed: the file was offered and shared, and every eMule that asked for its hashset before
    // asking for a slot got no answer. Such a row is hashed again.
    void missingPartHashesRehashed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString share = dir.filePath(QStringLiteral("share"));
        writeFile(share + QStringLiteral("/ubuntu-24.04-parts.iso"), randomBytes(10000000, 21));   // two eD2k parts
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        FileHashes hashes;
        QList<QByteArray> parts;
        {
            Library lib(&settings, &db);
            lib.addFolder(share, true);
            lib.start();
            QVERIFY(lib.waitIdle(60000));
            QCOMPARE(lib.fileCount(), 1);
            hashes = lib.files().first().hashes;
            parts = lib.ed2kPartHashes(hashes);
            QCOMPARE(parts.size(), 2);
            lib.stop();
        }
        {
            LibraryDao dao(&db);
            bool found = false;
            for (LibraryRecord r : dao.all())
                if (r.path.endsWith(QLatin1String("ubuntu-24.04-parts.iso"))) { r.ed2kParts.clear(); dao.store(r); found = true; }
            QVERIFY(found);
            db.flush();
        }
        Library lib(&settings, &db);
        QSignalSpy hashed(&lib, &Library::fileHashed);
        lib.start();
        QVERIFY(lib.waitIdle(60000));
        QCOMPARE(hashed.count(), 1);
        QCOMPARE(lib.ed2kPartHashes(hashes), parts);
        lib.stop();
    }

    void cacheAvoidsRehash()
    {
        Library lib(&m_settings, &m_db);
        QSignalSpy hashed(&lib, &Library::fileHashed);
        lib.start();
        // the cached list is available immediately, before the scan finishes
        QCOMPARE(lib.sharedFiles().size(), 3);
        QVERIFY(lib.waitIdle(30000));
        QCOMPARE(hashed.count(), 0);
        QCOMPARE(lib.fileCount(), 3);

        // a changed file is re-hashed, the others are not
        QTest::qWait(20);
        {
            QFile f(m_share + QStringLiteral("/sub/c.txt"));
            QVERIFY(f.open(QIODevice::Append));
            f.write(" and more");
        }
        lib.rescan();
        QVERIFY(lib.waitIdle(30000));
        QCOMPARE(hashed.count(), 1);
        QCOMPARE(hashed.at(0).at(0).value<SharedFile>().name, QStringLiteral("c.txt"));
        lib.stop();
    }

    void unshareAndIncoming()
    {
        {
            Library lib(&m_settings, &m_db);
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            lib.unshareFile(m_share + QStringLiteral("/a.mp3"));
            QCOMPARE(lib.fileCount(), 2);
            lib.rescan();
            QVERIFY(lib.waitIdle(30000));
            QCOMPARE(lib.fileCount(), 2);
            lib.stop();
        }
        {
            Library lib(&m_settings, &m_db);   // exclusion persisted
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            QCOMPARE(lib.fileCount(), 2);
            QCOMPARE(lib.excludedPaths().size(), 1);
            lib.reshareFile(m_share + QStringLiteral("/a.mp3"));
            QVERIFY(lib.waitIdle(30000));
            QCOMPARE(lib.fileCount(), 3);

            // completed downloads in the incoming dir are shared while transfers/shareCompleted is on
            writeFile(m_incoming + QStringLiteral("/done.txt"), "a completed download");
            lib.rescan();
            QVERIFY(lib.waitIdle(30000));
            QCOMPARE(lib.fileCount(), 4);
            m_settings.setValue(keys::transfers::ShareCompleted, false);
            QVERIFY(lib.waitIdle(30000));
            QCOMPARE(lib.fileCount(), 3);
            m_settings.setValue(keys::transfers::ShareCompleted, true);
            QVERIFY(lib.waitIdle(30000));
            QCOMPARE(lib.fileCount(), 4);
            lib.stop();
        }
    }

    // [netcol-604] a file unshared while a scan runs stays unshared: the scan had read the shares before, and its
    // result put the file back (shared and offered again until some later scan; tst_engine_netcol found it)
    void unshareDuringScan()
    {
        Library lib(&m_settings, &m_db);
        lib.start();
        QVERIFY(lib.waitIdle(30000));
        const QString a = QFileInfo(m_share + QStringLiteral("/a.mp3")).absoluteFilePath();
        const auto back = qScopeGuard([&] {   // also when it fails: the next tests share both again
            lib.reshareFile(a);
            lib.reshareFile(m_share);
            (void)lib.waitIdle(30000);
            lib.stop();
        });
        const int before = lib.fileCount();
        QVERIFY(lib.sharedFileAt(a, nullptr));
        QSignalSpy done(&lib, &Library::scanFinished);
        lib.rescan();          // a scan on its thread, with the shares as they are now
        lib.unshareFile(a);    // unshared before its result came: gone at once
        QVERIFY(!lib.sharedFileAt(a, nullptr));
        QVERIFY(done.wait(30000));   // the scan's result is taken
        QVERIFY(lib.waitIdle(30000));
        QVERIFY2(!lib.sharedFileAt(a, nullptr), "the scan that ran shared the file again");
        QCOMPARE(lib.fileCount(), before - 1);
        // a folder the same way
        lib.reshareFile(a);
        QVERIFY(lib.waitIdle(30000));
        QCOMPARE(lib.fileCount(), before);
        done.clear();
        lib.rescan();
        lib.unshareFile(m_share);
        QVERIFY(done.wait(30000));
        QVERIFY(lib.waitIdle(30000));
        QVERIFY(!lib.sharedFileAt(a, nullptr));
        const QString shareDir = QFileInfo(m_share).absoluteFilePath() + QLatin1Char('/');
        for (const SharedFile &f : lib.files()) QVERIFY2(!f.path.startsWith(shareDir), qPrintable(f.path));
        lib.reshareFile(m_share);
        QVERIFY(lib.waitIdle(30000));
        QCOMPARE(lib.fileCount(), before);
    }

    void requestHashOutsideShares()
    {
        Library lib(&m_settings, &m_db);
        lib.start();
        QVERIFY(lib.waitIdle(30000));
        QSignalSpy hashed(&lib, &Library::fileHashed);
        const int before = lib.fileCount();
        lib.requestHash(m_outside + QStringLiteral("/x.dat"));
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 1, 10000);
        const SharedFile f = hashed.at(0).at(0).value<SharedFile>();
        QVERIFY(f.hashed);
        QVERIFY(!f.hashes.ed2k.isEmpty());
        QCOMPARE(lib.fileCount(), before);             // hashed, but not shared
        QVERIFY(!lib.findByHash(f.hashes, nullptr));
        // a second request is answered from memory
        lib.requestHash(m_outside + QStringLiteral("/x.dat"));
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 2, 5000);
        lib.stop();
    }

    // [hash-612c] library/hashByDisk: off by default (no controller is made, nothing asked of the system: the
    // hashing of 6.11), switched on and off again while the library runs
    void hashByDiskSwitch()
    {
        writeFile(m_outside + QStringLiteral("/d1.bin"), randomBytes(3000000, 21));
        writeFile(m_outside + QStringLiteral("/d2.bin"), randomBytes(3000000, 22));
        writeFile(m_outside + QStringLiteral("/d3.bin"), randomBytes(3000000, 23));
        QVERIFY(!m_settings.b(keys::library::HashByDisk));   // the default
        Library lib(&m_settings, &m_db);
        lib.start();
        QVERIFY(lib.waitIdle(30000));
        QSignalSpy hashed(&lib, &Library::fileHashed);
        lib.requestHash(m_outside + QStringLiteral("/d1.bin"));
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 1, 10000);
        QVERIFY(!lib.hashGate()->byDisk());
        QCOMPARE(lib.hashGate()->diskCount(), 0);
        m_settings.setValue(keys::library::HashByDisk, true);
        QVERIFY(lib.hashGate()->byDisk());
        lib.requestHash(m_outside + QStringLiteral("/d2.bin"));
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 2, 10000);
        QCOMPARE(lib.hashGate()->diskCount(), 1);
        m_settings.setValue(keys::library::HashByDisk, false);
        QVERIFY(!lib.hashGate()->byDisk());
        lib.requestHash(m_outside + QStringLiteral("/d3.bin"));
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 3, 10000);
        QVERIFY(hashed.at(2).at(0).value<SharedFile>().hashed);
        lib.stop();
        m_settings.setValue(keys::library::HashByDisk, QVariant());
    }

    void watcherPicksUpNewFiles()
    {
        Library lib(&m_settings, &m_db);
        lib.start();
        QVERIFY(lib.waitIdle(30000));
        const int before = lib.fileCount();
        writeFile(m_share + QStringLiteral("/sub/new.txt"), "dropped in while running");
        QTRY_COMPARE_WITH_TIMEOUT(lib.fileCount(), before + 1, 15000);
        QVERIFY(lib.waitIdle(30000));
        lib.stop();
    }

    void removeFolder()
    {
        Library lib(&m_settings, &m_db);
        lib.start();
        QVERIFY(lib.waitIdle(30000));
        lib.removeFolder(m_share);
        QVERIFY(lib.waitIdle(30000));
        QCOMPARE(lib.fileCount(), 1);   // only the incoming dir's file is left
        QCOMPARE(lib.folders().size(), 1);
        lib.stop();
    }

    // [iss-47] round 2, audit B6: a shared folder that is missing for a while (a disk that is not connected) is offline:
    // its files are not offered, but nothing of them is thrown away. They are offered again as soon as it is back,
    // without being read again, also after a start while it was missing. A folder the user removes goes for good.
    void offlineFolderKept()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString disk = dir.filePath(QStringLiteral("disk")), away = dir.filePath(QStringLiteral("disk-away"));
        const QString home = dir.filePath(QStringLiteral("home"));
        const QString f1 = disk + QStringLiteral("/Sample Show 01.mkv");
        writeFile(f1, randomBytes(300000, 11));
        writeFile(disk + QStringLiteral("/sub/Sample Show 02.mkv"), randomBytes(200000, 12));
        writeFile(home + QStringLiteral("/Big Buck Bunny.mkv"), randomBytes(100000, 13));
        SimpleSettings s;
        s.setValue(keys::transfers::IncomingDir, dir.filePath(QStringLiteral("incoming")));
        s.setValue(keys::transfers::ShareCompleted, false);
        s.setValue(keys::library::WatchFolders, true);
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        auto offered = [&f1](const QList<SharedFile> &files) {
            for (const SharedFile &f : files)
                if (f.path == f1) return true;
            return false;
        };
        auto folder = [&disk](const Library &lib, SharedFolder *out) {
            for (const SharedFolder &f : lib.folders())
                if (f.path == disk) {
                    *out = f;
                    return true;
                }
            return false;
        };
        SharedFolder sf;
        {
            Library lib(&s, &db);
            lib.start();
            lib.addFolder(disk, true);
            lib.addFolder(home, true);
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(offered(lib.sharedFiles()));
            QCOMPARE(lib.fileCount(), 3);
            const int runs = lib.hashRuns();
            QSignalSpy pushes(&lib, &Library::sharedFilesUpdated);

            QVERIFY(QDir().rename(disk, away));
            lib.rescan();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(!offered(lib.sharedFiles()));
            QVERIFY(!lib.sharedFileAt(f1, nullptr));
            QCOMPARE(lib.fileCount(), 1);
            QVERIFY(folder(lib, &sf));
            QVERIFY(sf.offline);
            QTRY_VERIFY_WITH_TIMEOUT(!pushes.isEmpty() && !offered(pushes.last().at(0).value<QList<SharedFile>>()), 5000);

            s.setValue(keys::library::HashPaused, true);   // nothing can be read again: what comes back was kept
            QVERIFY(QDir().rename(away, disk));
            QElapsedTimer back;
            back.start();
            QTRY_VERIFY_WITH_TIMEOUT(offered(lib.sharedFiles()), 30000);   // nobody asked for a scan
            qInfo("offered again %lld ms after the folder came back", back.elapsed());
            QCOMPARE(lib.fileCount(), 3);
            QCOMPARE(lib.hashRuns(), runs);
            QVERIFY(folder(lib, &sf));
            QVERIFY(!sf.offline);
            QCOMPARE(sf.fileCount, 2);

            QVERIFY(QDir().rename(disk, away));
            lib.rescan();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(!offered(lib.sharedFiles()));
            lib.stop();
        }
        {   // started while it is missing: not offered from the hash cache, but kept
            Library lib(&s, &db);
            lib.start();
            QVERIFY(!offered(lib.sharedFiles()));
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(!offered(lib.sharedFiles()));
            QVERIFY(folder(lib, &sf));
            QVERIFY(sf.offline);
            QVERIFY(QDir().rename(away, disk));
            QTRY_VERIFY_WITH_TIMEOUT(offered(lib.sharedFiles()), 30000);
            QCOMPARE(lib.fileCount(), 3);
            QCOMPARE(lib.hashRuns(), 0);

            // removed by the user while it is missing: removed for good
            QVERIFY(QDir().rename(disk, away));
            lib.rescan();
            QVERIFY(lib.waitIdle(30000));
            lib.removeFolder(disk);
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(!folder(lib, &sf));
            QVERIFY(QDir().rename(away, disk));
            lib.rescan();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(!offered(lib.sharedFiles()));
            QCOMPARE(lib.fileCount(), 1);
            lib.stop();
        }
    }
    // [net-611] the same content in two shared folders: when one copy leaves the shares (unshared, deleted, its folder
    // unshared), the other is still found by its hashes and read. The index held one path per hash and dropped the hash
    // with the copy it named, so the other copy could not be read by hash until a restart (an eD2k or OctoMX request
    // for it failed)
    void twoCopiesOneLeaves_data()
    {
        QTest::addColumn<int>("leaving");   // 0 / 1: which copy goes
        QTest::addColumn<int>("how");       // 0 unshareFile, 1 forgetPaths (deleted), 2 its folder unshared
        for (int leaving = 0; leaving < 2; ++leaving)
            for (int how = 0; how < 3; ++how)
                QTest::addRow("copy %d, way %d", leaving, how) << leaving << how;
    }
    void twoCopiesOneLeaves()
    {
        QFETCH(int, leaving);
        QFETCH(int, how);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray content = randomBytes(300000, 23);
        const QString one = dir.filePath(QStringLiteral("one")), two = dir.filePath(QStringLiteral("two"));
        writeFile(one + QStringLiteral("/copy-of-lark.bin"), content);
        writeFile(two + QStringLiteral("/copy-of-lark.bin"), content);
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        Library lib(&settings, &db);
        lib.addFolder(one, true);
        lib.addFolder(two, true);
        lib.start();
        QVERIFY(lib.waitIdle(60000));
        QCOMPARE(lib.fileCount(), 2);
        const SharedFile f = lib.files().first();
        QVERIFY(f.hashed);
        const QString goes = QFileInfo((leaving ? two : one) + QStringLiteral("/copy-of-lark.bin")).absoluteFilePath();
        const QString stays = QFileInfo((leaving ? one : two) + QStringLiteral("/copy-of-lark.bin")).absoluteFilePath();
        if (how == 0) {
            lib.unshareFile(goes);
        } else if (how == 1) {
            QVERIFY(QFile::remove(goes));
            lib.forgetPaths({goes});
        } else {
            lib.removeFolder(leaving ? two : one);
            QVERIFY(lib.waitIdle(30000));
        }
        QCOMPARE(lib.fileCount(), 1);
        SharedFile found;
        QVERIFY(lib.findByHash(f.hashes, &found));
        QCOMPARE(found.path, stays);
        FileHashes bySha1;
        bySha1.sha1 = f.hashes.sha1;
        QVERIFY(lib.findByHash(bySha1, &found));
        QCOMPARE(lib.read(f.hashes, 1000, 64), content.mid(1000, 64));
        lib.stop();
    }

    // [rev2 hash-614c] at every update of the hashing status, while files are added, hidden, unshared, deleted, renamed
    // and folders come and go: the total is "N files shared" (fileCount) at that moment, the place is 1..total, it does
    // not go back while the total does not shrink, and the round ends with N of N
    void rev2CountInvariant()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString a = dir.filePath(QStringLiteral("a")), b = dir.filePath(QStringLiteral("b")), c = dir.filePath(QStringLiteral("c"));
        for (int i = 0; i < 100; ++i) {
            writeFile(a + QStringLiteral("/sub1/Track %1.bin").arg(i), randomBytes(4000 + i, 200 + i));
            writeFile(a + QStringLiteral("/sub2/Track %1.bin").arg(i), randomBytes(4100 + i, 400 + i));
        }
        for (int i = 0; i < 60; ++i) writeFile(b + QStringLiteral("/x/Clip %1.bin").arg(i), randomBytes(4200 + i, 600 + i));
        for (int i = 0; i < 30; ++i) writeFile(c + QStringLiteral("/Item %1.bin").arg(i), randomBytes(4300 + i, 700 + i));
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        Library lib(&settings, &db);
        lib.addFolder(a, true);
        lib.addFolder(b, true);
        lib.hashGate()->setLimit(50 * 1024);
        QStringList bad;
        int lastDone = 0, lastTotal = 0, emissions = 0, readingEmissions = 0;
        QPair<int, int> lastEmit{-1, -1};
        QObject ctx;
        connect(&lib, &Library::scanProgress, &ctx, [&](int done, int total, const QString &) {
            ++emissions;
            lastEmit = {done, total};
            if (done == 0 && total == 0) {
                lastDone = lastTotal = 0;
                return;
            }
            const int n = lib.fileCount();
            if (total != n) bad << QStringLiteral("%1 of %2 but %3 files shared").arg(done).arg(total).arg(n);
            if (done < total) {
                ++readingEmissions;
                if (done < 0 || done > total - 1) bad << QStringLiteral("done %1 of %2").arg(done).arg(total);
                if (total >= lastTotal && done < lastDone) bad << QStringLiteral("back: %1 of %2 after %3 of %4").arg(done).arg(total).arg(lastDone).arg(lastTotal);
                const QString s = lib.scanStatus();
                static const QRegularExpression rx(QStringLiteral("^Hashing (paused at )?(\\d+) of (\\d+)"));
                const auto m = rx.match(s);
                if (!m.hasMatch()) bad << QStringLiteral("status '%1'").arg(s);
                else if (m.captured(2).toInt() < 1 || m.captured(2).toInt() > m.captured(3).toInt() || m.captured(3).toInt() != total)
                    bad << QStringLiteral("status '%1' at %2 of %3").arg(s).arg(done).arg(total);
                lastDone = done;
                lastTotal = total;
            } else {
                lastDone = lastTotal = 0;
            }
        });
        int polls = 0;
        QTimer poll;   // the status bar's own question, between two updates
        connect(&poll, &QTimer::timeout, &ctx, [&] {
            const QString s = lib.scanStatus();
            static const QRegularExpression rx(QStringLiteral("^Hashing (paused at )?(\\d+) of (\\d+)"));
            const auto m = rx.match(s);
            if (!m.hasMatch()) return;
            ++polls;
            const int x = m.captured(2).toInt(), y = m.captured(3).toInt(), n = lib.fileCount();
            if (x < 1 || x > y || y != n) bad << QStringLiteral("poll: '%1' with %2 files shared").arg(s.section(QLatin1Char(':'), 0, 0)).arg(n);
        });
        poll.start(30);
        lib.start();
        QVERIFY(QTest::qWaitFor([&] { return lib.hashRuns() >= 20; }, 30000));
        const QString sub1 = QFileInfo(a + QStringLiteral("/sub1")).absoluteFilePath();
        const QString sub2 = QFileInfo(a + QStringLiteral("/sub2")).absoluteFilePath();
        lib.setBusyPaths({sub1});
        QTest::qWait(400);
        lib.setBusyPaths({});
        QTest::qWait(400);
        lib.unshareFile(QFileInfo(sub2 + QStringLiteral("/Track 7.bin")).absoluteFilePath());
        QTest::qWait(300);
        const QString gone = QFileInfo(sub2 + QStringLiteral("/Track 8.bin")).absoluteFilePath();
        QVERIFY(QFile::remove(gone));
        lib.forgetPaths({gone});
        QTest::qWait(300);
        const QString bx = QFileInfo(b + QStringLiteral("/x")).absoluteFilePath(), by = QFileInfo(b).absoluteFilePath() + QStringLiteral("/y");
        QVERIFY(QDir().rename(bx, by));
        lib.renamePaths(bx, by);
        QTest::qWait(300);
        lib.excludeFolder(sub2, true);
        QTest::qWait(600);
        lib.addFolder(c, true);
        QTest::qWait(600);
        lib.removeFolder(b);
        QTest::qWait(600);
        lib.hashGate()->setLimit(0);
        QVERIFY(lib.waitIdle(120000));
        QTest::qWait(500);
        qInfo("rev2: %d updates (%d while reading), %d polls; last %d of %d; %d files shared; %d bad", emissions, readingEmissions, polls,
              lastEmit.first, lastEmit.second, lib.fileCount(), int(bad.size()));
        QVERIFY2(bad.isEmpty(), qPrintable(bad.mid(0, 6).join(QLatin1String("; "))));
        QVERIFY(readingEmissions > 10);
        // [hash-614d] the round ends with N of N, or with (0, 0) when the reading ended while a scan ran (the reading's
        // end says nothing then) and the scan's end says nothing reads, as in 6.13 (seen under wine, the scan after
        // removeFolder). The page shows the same for both: no hashing, the files shared
        const QPair<int, int> all{lib.fileCount(), lib.fileCount()};
        QVERIFY2(lastEmit == all || lastEmit == qMakePair(0, 0), qPrintable(QStringLiteral("last %1 of %2, %3 files shared")
                                                                             .arg(lastEmit.first).arg(lastEmit.second).arg(lib.fileCount())));
        QVERIFY2(lib.scanStatus().startsWith(QStringLiteral("Sharing %1 files").arg(lib.fileCount())), qPrintable(lib.scanStatus()));
        lib.stop();
    }

    // [iss-64] The hashing status counts the whole library: "Hashing 111 of 1001" after a restart that finds 110 files
    // hashed in an earlier session and 891 not (a quit before the first hashing ended). It said "Hashing 1 of 891" (the
    // files of this round only), and a user took it for every file read again
    void iss64RestartCountsTheLibrary()
    {
        Iss64 t;
        QVERIFY(t.open());
        t.make(QStringLiteral("a"), 0, 110);
        t.up(true);
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->fileCount(), 110);
        t.down();
        t.make(QStringLiteral("b"), 0, 891);   // as if the quit came when 110 were hashed
        t.reset();
        t.up(false);
        const int runs0 = t.lib->hashRuns();
        QVERIFY(t.lib->waitIdle(120000));
        qInfo("after the restart: '%s'; %d updates, first %d of %d, last %d of %d", qPrintable(t.atListed), int(t.seen.size()),
              t.seen.value(0).first, t.seen.value(0).second, t.seen.value(t.seen.size() - 1).first, t.seen.value(t.seen.size() - 1).second);
        QVERIFY2(t.atListed.startsWith(QStringLiteral("Hashing 111 of 1001")), qPrintable(t.atListed));
        const QString round = t.checkRound(110, 1001);
        QVERIFY2(round.isEmpty(), qPrintable(round));
        QCOMPARE(t.lib->hashRuns() - runs0, 891);   // the 110 are not read again
        QCOMPARE(t.lib->fileCount(), 1001);
        t.down();
    }

    // [iss-64] files added to a hashed library: "Hashing 1991 of 2000" ... "2000 of 2000" (it said "1 of 10")
    void iss64AddedFiles()
    {
        Iss64 t;
        QVERIFY(t.open());
        t.make(QStringLiteral("a"), 0, 1990);
        t.up(true);
        QVERIFY(t.lib->waitIdle(120000));
        QCOMPARE(t.lib->fileCount(), 1990);
        t.make(QStringLiteral("n"), 0, 10);
        t.reset();
        const int runs0 = t.lib->hashRuns();
        t.lib->rescan();
        QVERIFY(t.lib->waitIdle(60000));
        qInfo("10 added: '%s'; %d updates", qPrintable(t.atListed), int(t.seen.size()));
        QVERIFY2(t.atListed.startsWith(QStringLiteral("Hashing 1991 of 2000")), qPrintable(t.atListed));
        const QString round = t.checkRound(1990, 2000);
        QVERIFY2(round.isEmpty(), qPrintable(round));
        QCOMPARE(t.lib->hashRuns() - runs0, 10);
        t.down();
    }

    // [iss-64] a file changed by another program is read again: "Hashing 200 of 200" (it is not hashed until then; the
    // other 199 are), not "1 of 1"
    void iss64ChangedFile()
    {
        Iss64 t;
        QVERIFY(t.open());
        t.make(QStringLiteral("a"), 0, 200);
        t.up(true);
        QVERIFY(t.lib->waitIdle(60000));
        const QString changed = QStringLiteral("%1/a00007.bin").arg(t.share());
        writeFile(changed, randomBytes(5000, 99));
        ageFile(changed, 60);
        t.reset();
        const int runs0 = t.lib->hashRuns();
        t.lib->rescan();
        QVERIFY(t.lib->waitIdle(60000));
        qInfo("one changed: '%s'; %d updates", qPrintable(t.atListed), int(t.seen.size()));
        QVERIFY2(t.atListed.startsWith(QStringLiteral("Hashing 200 of 200")), qPrintable(t.atListed));
        const QString round = t.checkRound(199, 200);
        QVERIFY2(round.isEmpty(), qPrintable(round));
        QCOMPARE(t.lib->hashRuns() - runs0, 1);
        QCOMPARE(t.lib->fileCount(), 200);
        t.down();
    }

    // [iss-64] what the counting costs on a library of 50,000 files (stored from an earlier session, nothing read
    // again): counted once after a change of the list, then nothing per update
    void iss64CountCost()
    {
        Iss64 t;
        QVERIFY(t.open());
        const int n = 50000;
        {
            LibraryDao dao(&t.db);
            for (int i = 0; i < n; ++i) {
                const QString p = QStringLiteral("%1/s%2/f%3.bin").arg(t.share()).arg(i / 1000).arg(i, 5, 10, QLatin1Char('0'));
                QDir().mkpath(QFileInfo(p).absolutePath());
                QFile f(p);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("x");
                f.close();
                LibraryRecord r;
                r.path = p;
                r.size = 1;
                r.mtimeMs = QFileInfo(p).lastModified().toMSecsSinceEpoch();
                r.hashes.ed2k = QCryptographicHash::hash(p.toUtf8(), QCryptographicHash::Md4);
                dao.store(r);
            }
            t.db.flush();
            QVERIFY(dao.addFolder(QDir::cleanPath(t.share()), true));
        }
        // one large file read slowly: the status is asked while it reads
        writeFile(QStringLiteral("%1/large.bin").arg(t.share()), randomBytes(8 * 1024 * 1024, 7));
        t.settings.setValue(keys::library::HashLimit, 2);   // MB/s
        const int runs0 = 0;
        t.up(false);
        QVERIFY(QTest::qWaitFor([&] { return t.lib->hashingNow() > 0; }, 60000));
        QElapsedTimer clock;
        clock.start();
        const QString first = t.lib->scanStatus();   // counts once (the scan changed the list)
        const qint64 firstNs = clock.nsecsElapsed();
        clock.restart();
        QString last;
        for (int i = 0; i < 1000; ++i) last = t.lib->scanStatus();
        const qint64 eachNs = clock.nsecsElapsed() / 1000;
        clock.restart();
        const int count = t.lib->fileCount();   // one pass over the list, for comparison
        const qint64 passNs = clock.nsecsElapsed();
        qInfo("50,000 files: '%s'; first status %lld us (one count), then %lld us each; a pass (fileCount) %lld us",
              qPrintable(first), firstNs / 1000, eachNs / 1000, passNs / 1000);
        QVERIFY2(first.startsWith(QStringLiteral("Hashing 50001 of 50001")), qPrintable(first));
        QCOMPARE(count, n + 1);
        QVERIFY2(eachNs < passNs / 10, qPrintable(QStringLiteral("%1 ns each, a pass %2 ns").arg(eachNs).arg(passNs)));
        t.settings.setValue(keys::library::HashLimit, 0);
        QVERIFY(t.lib->waitIdle(120000));
        QCOMPARE(t.lib->hashRuns() - runs0, 1);   // only the large file
        t.down();
    }
};

QTEST_GUILESS_MAIN(TestLibrary)
#include "tst_library.moc"
