// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtTest/QtTest>
#include <QtCore/QScopeGuard>
#include <QtTest/QSignalSpy>

#include "core/dao.h"
#include "core/database.h"
#include "core/library.h"
#include "core/media_info.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "mxhash/multi_hasher.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QRandomGenerator>
#include <QtCore/QTemporaryDir>

using namespace mx;

namespace {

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
};

QTEST_GUILESS_MAIN(TestLibrary)
#include "tst_library.moc"
