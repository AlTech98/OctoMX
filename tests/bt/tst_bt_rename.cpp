// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] BitTorrent plugin: Rename... of a torrent's files (TorrentBackend::renameTorrentFiles) with a
// real libtorrent session on 127.0.0.1. Generated content, invented names.
//   * renamed while downloading and while seeding: the info-hash stays, the download goes on into the
//     new names, another instance still gets the torrent under its own names, a recheck finds 100%,
//     and after a restart everything is the same (nothing is fetched again);
//   * a crash between the files of a rename (MX_TEST_RENAME_CRASH_AFTER in a child process): the next
//     start finds every file and finishes the rename;
//   * a file that cannot be renamed (a read-only folder): nothing changes (the files renamed before it
//     go back), the torrent goes on;
//   * a library seed (seedLocalFile) follows its renamed file without a new torrent.
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QProcess>

#include <algorithm>
#include <cstdio>
#include <cstring>
#ifndef Q_OS_WIN
#include <unistd.h>
#endif

#include "bt_test_util.h"
#include "bt_common.h"
#include "bt_rename.h"

#include <libtorrent/load_torrent.hpp>

using namespace bttest;

namespace {
constexpr int kPiece = 64 * 1024;

struct Renamed {
    bool got = false, ok = false;
    QString error;
};

// waits for torrentRenamed of id
Renamed waitRenamed(Node &n, const QString &id, int ms = 30000)
{
    auto r = std::make_shared<Renamed>();
    QMetaObject::Connection c = QObject::connect(n.ev, &mx::TorrentEvents::torrentRenamed, n.ev, [r, id](const QString &rid, bool ok, const QString &e) {
        if (rid != id)
            return;
        r->got = true;
        r->ok = ok;
        r->error = e;
    });
    (void)QTest::qWaitFor([r] { return r->got; }, ms);
    QObject::disconnect(c);
    return *r;
}

// the source of a torrent of three files: Pack/alpha.bin, Pack/sub/beta.bin, Pack/gamma.bin
QString makePack(const QString &root, QByteArray *torrent)
{
    const QString top = root + QStringLiteral("/share/Pack");
    makeFile(top + QStringLiteral("/alpha.bin"), 900 * 1024 + 17, 1);
    makeFile(top + QStringLiteral("/sub/beta.bin"), 700 * 1024 + 3, 2);
    makeFile(top + QStringLiteral("/gamma.bin"), 500 * 1024 + 99, 3);
    *torrent = makeTorrent(top, kPiece);
    return top;
}

int indexOf(const mx::TorrentSnapshot &s, const QString &path)
{
    for (int i = 0; i < s.files.size(); ++i)
        if (QDir::fromNativeSeparators(s.files.at(i).path) == path)
            return i;
    return -1;
}

// every file of the top folder renamed: Pack/x -> <to>/x
QMap<int, QString> topRename(const mx::TorrentSnapshot &s, const QString &to)
{
    QMap<int, QString> m;
    for (int i = 0; i < s.files.size(); ++i) {
        const QString p = QDir::fromNativeSeparators(s.files.at(i).path);
        m.insert(i, to + p.mid(p.indexOf(QLatin1Char('/'))));
    }
    return m;
}

bool sameContent(const QString &a, const QString &b)
{
    const QByteArray x = sha1File(a);
    return !x.isEmpty() && x == sha1File(b);
}

bool waitChecked(Node &n, const QString &id, int pieces)
{
    n.be->recheck(id);
    QTest::qWait(300);
    return QTest::qWaitFor([&] {
        const mx::TorrentSnapshot s = n.snap(id);
        return s.state != mx::TransferState::Verifying && s.have.count(true) == pieces && s.finished;
    }, 60000);
}

// child mode: seed the finished pack and rename it; MX_TEST_RENAME_CRASH_AFTER ends the process
int runChild(const QString &profile, const QString &torrentFile, const QString &save, const QString &to)
{
    Node n(profile);
    n.create();
    if (!n.start())
        return 2;
    QString err;
    const QString id = n.be->addTorrent(torrentFile, {}, save, false, {}, &err);
    if (id.isEmpty() || !QTest::qWaitFor([&] { return n.snap(id).finished; }, 30000))
        return 4;
    if (!n.be->renameTorrentFiles(id, topRename(n.snap(id), to), &err))
        return 5;
    QTest::qWait(30000);   // the seam ends the process long before
    return 6;
}

// [eng-1] child mode: start on the profile (the restore finishes a cut rename); MX_TEST_RENAME_CRASH_AT_END ends it
int runStartChild(const QString &profile)
{
    Node n(profile);
    n.create();
    if (!n.start())
        return 2;
    QTest::qWait(30000);
    return 6;
}
} // namespace

class TstBtRename : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }
    void renameWhileDownloadingAndSeeding();
    void crashBetweenFiles_data();
    void crashBetweenFiles();
    void refusedLeavesEverything();
    void librarySeedFollows();
    void sizeDecides();
    void moreSubfoldersPruned();
};

void TstBtRename::renameWhileDownloadingAndSeeding()
{
    const QString root = freshDir(QStringLiteral("rename1"));
    QByteArray tor;
    const QString src = makePack(root, &tor);
    const QString id = infoHashOf(tor);
    QVERIFY(!id.isEmpty());

    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
    const int pieces = a.snap(id).numPieces;

    const QString bProfile = root + QStringLiteral("/b"), dl = root + QStringLiteral("/b-dl");
    {
        Node b(bProfile, /*limitLan*/ true);
        b.create();
        QVERIFY(b.start());
        b.ctl->setRateLimits(400 * 1024, 0);
        QCOMPARE(b.be->addTorrent(QString(), tor, dl, false, {}, &err), id);
        b.ctl->addPeer(id, a.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return b.done[id].size() >= pieces / 4; }, 60000));
        QVERIFY(!b.snap(id).finished);
        // while downloading: the top folder gets another name. [seed-611] libtorrent makes a file at its first write:
        // a quarter of the pieces need not touch sub/beta.bin (the last file of the torrent; the picker takes pieces
        // near each other, piece_extent_affinity), and then there is no sub folder yet to move (it was asserted here,
        // and failed in about one run of five). What was there moves; what was not is made under the new name later
        const mx::TorrentSnapshot before = b.snap(id);
        const QStringList rel{QStringLiteral("alpha.bin"), QStringLiteral("sub/beta.bin"), QStringLiteral("gamma.bin")};
        QStringList wereThere;
        for (const QString &f : rel)
            if (QFileInfo::exists(dl + QStringLiteral("/Pack/") + f))
                wereThere << f;
        QList<int> piecesIn = b.done.value(id);
        std::sort(piecesIn.begin(), piecesIn.end());
        QStringList pieceList;
        for (int p : std::as_const(piecesIn))
            pieceList << QString::number(p);
        QVERIFY(b.be->renameTorrentFiles(id, topRename(before, QStringLiteral("Holiday Clips 2026")), &err));
        const Renamed r = waitRenamed(b, id);
        QVERIFY2(r.got && r.ok, qPrintable(r.error));
        const bool subNow = QFileInfo(dl + QStringLiteral("/Holiday Clips 2026/sub")).isDir();
        qInfo("rename while downloading: pieces in %s of %d; files there before: %s; sub folder after: %s",
              qPrintable(pieceList.join(QLatin1Char(','))), pieces, qPrintable(wereThere.join(QLatin1Char(' '))), subNow ? "yes" : "no");
        for (const QString &f : std::as_const(wereThere))
            QVERIFY2(QFileInfo::exists(dl + QStringLiteral("/Holiday Clips 2026/") + f), qPrintable(f + QStringLiteral(" did not move")));
        const mx::TorrentSnapshot after = b.snap(id);
        QCOMPARE(after.id, id);   // the info-hash
        QCOMPARE(after.name, QStringLiteral("Holiday Clips 2026"));
        QCOMPARE(after.origName, QStringLiteral("Pack"));
        QCOMPARE(after.origPaths.size(), before.files.size());
        QVERIFY(!QFileInfo::exists(dl + QStringLiteral("/Pack")));   // the old folder went with its last file
        b.ctl->setRateLimits(0, 0);
        QVERIFY(QTest::qWaitFor([&] { return b.snap(id).finished; }, 60000));
        b.destroy();   // everything written
    }
    QVERIFY(sameContent(src + QStringLiteral("/alpha.bin"), dl + QStringLiteral("/Holiday Clips 2026/alpha.bin")));
    QVERIFY(sameContent(src + QStringLiteral("/sub/beta.bin"), dl + QStringLiteral("/Holiday Clips 2026/sub/beta.bin")));
    QVERIFY(sameContent(src + QStringLiteral("/gamma.bin"), dl + QStringLiteral("/Holiday Clips 2026/gamma.bin")));
    QVERIFY(!QFileInfo::exists(dl + QStringLiteral("/Pack")));

    // after a restart: the names hold, every piece is there, nothing is fetched again; a recheck finds 100%
    Node b2(bProfile);
    b2.create();
    QVERIFY(b2.start());
    QVERIFY(QTest::qWaitFor([&] { return b2.snap(id).finished; }, 30000));
    QCOMPARE(b2.snap(id).name, QStringLiteral("Holiday Clips 2026"));
    QCOMPARE(b2.snap(id).origName, QStringLiteral("Pack"));
    QVERIFY(waitChecked(b2, id, pieces));
    QVERIFY(b2.done.value(id).size() <= pieces);   // the check's own pieces, nothing downloaded
    QVERIFY(!QFileInfo::exists(dl + QStringLiteral("/Pack")));

    // the seeder renames one file inside while seeding
    {
        const mx::TorrentSnapshot s = a.snap(id);
        const int g = indexOf(s, QStringLiteral("Pack/gamma.bin"));
        QVERIFY(g >= 0);
        QVERIFY(a.be->renameTorrentFiles(id, {{g, QStringLiteral("Pack/gamma (my copy).bin")}}, &err));
        const Renamed r = waitRenamed(a, id);
        QVERIFY2(r.got && r.ok, qPrintable(r.error));
        QVERIFY(QFileInfo::exists(src + QStringLiteral("/gamma (my copy).bin")));
        QVERIFY(!QFileInfo::exists(src + QStringLiteral("/gamma.bin")));
        QCOMPARE(a.snap(id).name, QStringLiteral("Pack"));   // the top folder did not change
    }

    // another instance still gets the torrent under its own names, from the two renamed seeds
    const QString dlC = root + QStringLiteral("/c-dl");
    Node c(root + QStringLiteral("/c"));
    c.create();
    QVERIFY(c.start());
    QCOMPARE(c.be->addTorrent(QString(), tor, dlC, false, {}, &err), id);
    c.ctl->addPeer(id, a.endpoint());
    c.ctl->addPeer(id, b2.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return c.snap(id).finished; }, 60000));
    QCOMPARE(c.snap(id).name, QStringLiteral("Pack"));
    QVERIFY(c.snap(id).origName.isEmpty());
    c.destroy();
    QVERIFY(sameContent(src + QStringLiteral("/alpha.bin"), dlC + QStringLiteral("/Pack/alpha.bin")));
    QVERIFY(sameContent(src + QStringLiteral("/gamma (my copy).bin"), dlC + QStringLiteral("/Pack/gamma.bin")));
    QVERIFY(sameContent(src + QStringLiteral("/sub/beta.bin"), dlC + QStringLiteral("/Pack/sub/beta.bin")));

    // the seeder's recheck finds its renamed file
    QVERIFY(waitChecked(a, id, pieces));
    // renamed back to the torrent's own name: nothing is left of the rename
    {
        const mx::TorrentSnapshot s = a.snap(id);
        const int g = indexOf(s, QStringLiteral("Pack/gamma (my copy).bin"));
        QVERIFY(g >= 0);
        QVERIFY(a.be->renameTorrentFiles(id, {{g, QStringLiteral("Pack/gamma.bin")}}, &err));
        const Renamed r = waitRenamed(a, id);
        QVERIFY2(r.got && r.ok, qPrintable(r.error));
        QVERIFY(a.snap(id).origName.isEmpty());
        QVERIFY(a.snap(id).origPaths.isEmpty());
        QVERIFY(QFileInfo::exists(src + QStringLiteral("/gamma.bin")));
    }
}

void TstBtRename::crashBetweenFiles_data()
{
    QTest::addColumn<int>("after");
    // [eng-1] 1: the process ends right after the record that ends the rename is written; 2: after the last file,
    // then the start that finishes the rename ends right after its record
    QTest::addColumn<int>("atEnd");
    QTest::newRow("before the first file") << 0 << 0;
    QTest::newRow("after one file") << 1 << 0;
    QTest::newRow("after the last file") << 3 << 0;
    QTest::newRow("after the record of the rename's end") << -1 << 1;
    QTest::newRow("after the record of the start that ends it") << 3 << 2;
    // 3: after the last file, with a record written in the middle of the rename (a pause, a priority...): its names
    // are the new ones already, only namesFrom still says where the files were
    QTest::newRow("after the last file, the record written again") << 3 << 3;
}

void TstBtRename::crashBetweenFiles()
{
    QFETCH(int, after);
    QFETCH(int, atEnd);
    const QString root = freshDir(QStringLiteral("rename-crash-%1-%2").arg(after + 1).arg(atEnd));
    QByteArray tor;
    makePack(root, &tor);
    const QString id = infoHashOf(tor);
    const QString tfile = root + QStringLiteral("/pack.torrent");
    {
        QFile f(tfile);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(tor);
    }
    const QString profile = root + QStringLiteral("/p");
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MX_TEST_RENAME_CRASH_AFTER"), QString::number(after));
    if (atEnd == 1)
        env.insert(QStringLiteral("MX_TEST_RENAME_CRASH_AT_END"), QStringLiteral("1"));
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--child"), profile, tfile, root + QStringLiteral("/share"), QStringLiteral("Crash Test Folder")});
    QVERIFY(child.waitForFinished(60000));
    QCOMPARE(child.exitCode(), 3);   // the seam: the process ended in the middle
    const QString share = root + QStringLiteral("/share");
    int moved = 0;
    for (const QString &f : {QStringLiteral("alpha.bin"), QStringLiteral("sub/beta.bin"), QStringLiteral("gamma.bin")})
        moved += QFileInfo::exists(share + QStringLiteral("/Crash Test Folder/") + f) ? 1 : 0;
    qInfo("after the crash: %d of 3 files under the new name; old folder there: %d", moved, int(QFileInfo::exists(share + QStringLiteral("/Pack"))));
    if (atEnd == 3) {   // what a write of the record after the last file leaves: names as namesTo
        QFile f(profile + QStringLiteral("/bt/torrents/") + id + QStringLiteral(".json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        QVERIFY(o.contains(QStringLiteral("namesTo")));
        QVERIFY(o.contains(QStringLiteral("namesFrom")));
        o.insert(QStringLiteral("names"), o.value(QStringLiteral("namesTo")));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(o).toJson());
        f.close();
    }
    if (atEnd == 2) {   // the start finishes the rename and ends right after its record
        QProcess start;
        start.setProcessChannelMode(QProcess::ForwardedChannels);
        QProcessEnvironment e2 = QProcessEnvironment::systemEnvironment();
        e2.insert(QStringLiteral("MX_TEST_RENAME_CRASH_AT_END"), QStringLiteral("1"));
        start.setProcessEnvironment(e2);
        start.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--start-child"), profile});
        QVERIFY(start.waitForFinished(60000));
        QCOMPARE(start.exitCode(), 3);
        qInfo("after the second crash: old folder there: %d", int(QFileInfo::exists(share + QStringLiteral("/Pack"))));
    }
    if (atEnd == 1 || atEnd == 2)   // [eng-1] the record says the rename ended: its old folder must be gone already
        QVERIFY2(!QFileInfo::exists(share + QStringLiteral("/Pack")), "the record of the rename's end is on the disk, its emptied folder is not removed");

    // the next start: every file is found, the rename is finished, nothing is fetched or lost
    Node n(profile);
    n.create();
    QVERIFY(n.start());
    QVERIFY(QTest::qWaitFor([&] {
        const mx::TorrentSnapshot s = n.snap(id);
        return s.finished && !s.renaming && s.name == QLatin1String("Crash Test Folder");
    }, 30000));
    for (const QString &f : {QStringLiteral("alpha.bin"), QStringLiteral("sub/beta.bin"), QStringLiteral("gamma.bin")})
        QVERIFY2(QFileInfo::exists(share + QStringLiteral("/Crash Test Folder/") + f), qPrintable(f));
    QVERIFY(!QFileInfo::exists(share + QStringLiteral("/Pack/alpha.bin")));
    QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(share + QStringLiteral("/Pack")); }, 5000));   // its old folder went
    QVERIFY(waitChecked(n, id, n.snap(id).numPieces));
}

void TstBtRename::refusedLeavesEverything()
{
#ifndef Q_OS_WIN
    if (::geteuid() == 0)
        QSKIP("root may write in a read-only folder");
#endif
    const QString root = freshDir(QStringLiteral("rename-refused"));
    QByteArray tor;
    const QString src = makePack(root, &tor);
    const QString id = infoHashOf(tor);
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
    // a file of the new name is there already: refused, nothing overwritten
    makeFile(src + QStringLiteral("/taken.bin"), 1000, 9);
    const int alpha = indexOf(a.snap(id), QStringLiteral("Pack/alpha.bin"));
    QVERIFY(a.be->renameTorrentFiles(id, {{alpha, QStringLiteral("Pack/taken.bin")}}, &err));
    Renamed r = waitRenamed(a, id);
    QVERIFY(r.got && !r.ok);
    qInfo("refused: %s", qPrintable(r.error));
    QCOMPARE(QFileInfo(src + QStringLiteral("/taken.bin")).size(), qint64(1000));
#ifdef Q_OS_WIN
    {
        // the last file is open in another program (a player that does not share delete): the first one goes back
        const mx::TorrentSnapshot before = a.snap(id);
        const int first = 0, last = int(before.files.size()) - 1;
        const QString firstPath = QDir::fromNativeSeparators(before.files.at(first).path);
        const QString lastPath = QDir::fromNativeSeparators(before.files.at(last).path);
        const QString firstNew = firstPath.section(QLatin1Char('/'), 0, -2) + QStringLiteral("/first renamed.bin");
        const QString lastNew = lastPath.section(QLatin1Char('/'), 0, -2) + QStringLiteral("/last renamed.bin");
        QFile open(root + QStringLiteral("/share/") + lastPath);
        QVERIFY(open.open(QIODevice::ReadOnly));
        QVERIFY(a.be->renameTorrentFiles(id, {{first, firstNew}, {last, lastNew}}, &err));
        r = waitRenamed(a, id);
        open.close();
        QVERIFY(r.got && !r.ok);
        qInfo("open file: %s", qPrintable(r.error));
        QVERIFY(r.error.contains(QLatin1String("access denied")));
        QVERIFY(QFileInfo::exists(root + QStringLiteral("/share/") + firstPath));   // went back
        QVERIFY(QFileInfo::exists(root + QStringLiteral("/share/") + lastPath));
        QVERIFY(a.snap(id).origPaths.isEmpty());
    }
#else
    // the second file goes into a read-only folder: the first one goes back, the torrent stays as it was
    const QString blocked = root + QStringLiteral("/share/Blocked");
    QDir().mkpath(blocked);
    QFile::setPermissions(blocked, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    const mx::TorrentSnapshot before = a.snap(id);
    const int first = 0, last = int(before.files.size()) - 1;
    const QString firstPath = QDir::fromNativeSeparators(before.files.at(first).path);
    // [iss-12] review 2, point 8: the first file goes into a folder made for it; that folder goes again
    const QString firstNew = QStringLiteral("Fresh/first renamed.bin");
    QVERIFY(a.be->renameTorrentFiles(id, {{first, firstNew}, {last, QStringLiteral("Blocked/last.bin")}}, &err));
    r = waitRenamed(a, id);
    QFile::setPermissions(blocked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QVERIFY(r.got && !r.ok);
    qInfo("not renamed: %s", qPrintable(r.error));
    QVERIFY(r.error.contains(QLatin1String("access denied")) || r.error.contains(QLatin1String("read-only")));
    QCOMPARE(a.snap(id).name, QStringLiteral("Pack"));
    QVERIFY(a.snap(id).origPaths.isEmpty());
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/share/") + firstPath));   // went back
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/share/") + firstNew));
    QVERIFY(QDir(blocked).isEmpty());
    QVERIFY2(!QFileInfo::exists(root + QStringLiteral("/share/Fresh")), "an empty folder made for the rename stays");
    QVERIFY(QFileInfo::exists(src + QStringLiteral("/alpha.bin")));
    QVERIFY(QFileInfo::exists(src + QStringLiteral("/sub/beta.bin")));
#endif
    QVERIFY(waitChecked(a, id, a.snap(id).numPieces));
}

void TstBtRename::librarySeedFollows()
{
    const QString root = freshDir(QStringLiteral("rename-seed"));
    const QString file = root + QStringLiteral("/lib/Sample Talk.ogg");
    makeFile(file, 1500 * 1024 + 7, 11);
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QString err;
    QVERIFY(a.be->seedLocalFile(file, &err));
    QVERIFY(QTest::qWaitFor([&] { return a.seeded.contains(file) || a.seeded.contains(QDir::cleanPath(file)); }, 30000));
    const QString id = a.seeded.value(file, a.seeded.value(QDir::cleanPath(file)));
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
    const int pieces = a.snap(id).numPieces;
    // renamed on the disk (the engine does it, then tells the backend)
    const QString to = root + QStringLiteral("/lib/Sample Talk (edited).ogg");
    QVERIFY(QFile::rename(file, to));
    QVERIFY(a.be->followRenamedFile(file, to));
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).seededPath == to; }, 10000));
    QCOMPARE(a.snap(id).id, id);
    QVERIFY(waitChecked(a, id, pieces));
    // another instance downloads it from the seed (under the torrent's own name)
    const QString dl = root + QStringLiteral("/b-dl");
    Node b(root + QStringLiteral("/b"));
    b.create();
    QVERIFY(b.start());
    const QString magnet = QStringLiteral("magnet:?xt=urn:btih:%1").arg(id);
    QCOMPARE(b.be->addTorrent(magnet, {}, dl, false, {}, &err), id);
    b.ctl->addPeer(id, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return b.snap(id).finished; }, 60000));
    b.destroy();
    QVERIFY(sameContent(to, dl + QStringLiteral("/Sample Talk.ogg")));
    QVERIFY(!a.be->followRenamedFile(root + QStringLiteral("/lib/none.ogg"), root + QStringLiteral("/lib/none2.ogg")));
}

// [iss-12] review M5: a copy a full disk cut under the new name and the whole file under the old one (a stop
// before the undo was recorded): the start takes the complete file, never the shorter one
void TstBtRename::sizeDecides()
{
    const QString root = freshDir(QStringLiteral("rename-size"));
    QByteArray tor;
    makePack(root, &tor);
    lt::error_code ec;
    lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(tor.constData(), tor.size()), ec, lt::load_torrent_limits{});
    QVERIFY(!ec && atp.ti);
    atp.save_path = QDir::toNativeSeparators(root + QStringLiteral("/share")).toStdString();
    const lt::file_storage &fs = atp.ti->layout();
    int alpha = -1;
    for (int i = 0; i < fs.num_files(); ++i)
        if (QString::fromStdString(fs.file_path(lt::file_index_t(i))).endsWith(QLatin1String("alpha.bin")))
            alpha = i;
    QVERIFY(alpha >= 0);
    // a third of alpha.bin under the new name, the whole of it under the old
    const QString full = root + QStringLiteral("/share/Pack/alpha.bin"), part = root + QStringLiteral("/share/Pack/alpha (new).bin");
    QFile in(full);
    QVERIFY(in.open(QIODevice::ReadOnly));
    QFile out(part);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(in.read(in.size() / 3));
    out.close();
    in.close();   // Windows: an open file cannot be renamed
    mx::bt::Record rec;
    rec.id = infoHashOf(tor);
    rec.namesTo.insert(alpha, QStringLiteral("Pack/alpha (new).bin"));
    QMap<int, QString> rest;
    mx::bt::applyNames(atp, rec, &rest);
    QVERIFY2(!rec.names.contains(alpha), qPrintable(rec.names.value(alpha)));   // the torrent's own name: the complete file
    QVERIFY(atp.renamed_files.find(lt::file_index_t(alpha)) == atp.renamed_files.end());
    // the other way round: the complete one under the new name wins
    QVERIFY(QFile::remove(part));
    QVERIFY(QFile::rename(full, part));
    QVERIFY(QFile::copy(part, full) && QFile::resize(full, 1000));
    mx::bt::Record rec2;
    rec2.id = rec.id;
    rec2.namesTo.insert(alpha, QStringLiteral("Pack/alpha (new).bin"));
    lt::add_torrent_params atp2 = lt::load_torrent_buffer(lt::span<char const>(tor.constData(), tor.size()), ec, lt::load_torrent_limits{});
    atp2.save_path = atp.save_path;
    mx::bt::applyNames(atp2, rec2, &rest);
    QCOMPARE(rec2.names.value(alpha), QStringLiteral("Pack/alpha (new).bin"));
}

// [iss-12] review L1: the old top folder of a torrent of two or more sub folders goes too
void TstBtRename::moreSubfoldersPruned()
{
    const QString root = freshDir(QStringLiteral("rename-prune"));
    QDir().mkpath(root + QStringLiteral("/s/Disc/cd1"));
    QDir().mkpath(root + QStringLiteral("/s/Disc/cd2/deep"));
    QDir().mkpath(root + QStringLiteral("/s/Keep/x"));
    makeFile(root + QStringLiteral("/s/Keep/x/file.bin"), 10, 1);
    mx::bt::pruneEmptyDirs(root + QStringLiteral("/s"), {QStringLiteral("Disc/cd1/a.bin"), QStringLiteral("Disc/cd2/deep/b.bin"), QStringLiteral("Keep/x/c.bin")});
    QVERIFY(!QFileInfo::exists(root + QStringLiteral("/s/Disc")));
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/s/Keep/x/file.bin")));   // a folder that holds anything stays
    QVERIFY(QFileInfo::exists(root + QStringLiteral("/s")));
}

int main(int argc, char **argv)
{
    if (argc >= 3 && std::strcmp(argv[1], "--start-child") == 0) {
        QCoreApplication app(argc, argv);
        mx::registerMetaTypes();
        return runStartChild(QString::fromLocal8Bit(argv[2]));
    }
    if (argc >= 6 && std::strcmp(argv[1], "--child") == 0) {
        QCoreApplication app(argc, argv);
        mx::registerMetaTypes();
        return runChild(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]),
                        QString::fromLocal8Bit(argv[5]));
    }
    QCoreApplication app(argc, argv);
    TstBtRename tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_bt_rename.moc"
