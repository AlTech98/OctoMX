// SPDX-License-Identifier: GPL-3.0-or-later
// [del-611] What the clean-ups at a start delete in the incomplete folder, which can be any folder of the user's
// (Downloads, Videos): the stream caches (<incomplete>/Streams), the torrents of earlier streams, the previews
// (<incomplete>/Preview). Only what is provably OctoMX's own goes; a folder or file of the user's stays, and so does
// whatever a link, a junction or a mount inside leads to. The first function is the reviewer's proof (rev2-611,
// tst_rev2streams.cpp), taken over with the outcome 6.11 must have.
#include "stream_support.h"

#include "core/engine/own_note.h"
#include "core/library.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QProcess>
#include <QtTest/QtTest>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace mx;
using namespace mx::stest;

constexpr qint64 MiB = 1024 * 1024;

namespace {
bool file(const QString &p, const QByteArray &bytes = QByteArrayLiteral("x"))
{
    QDir().mkpath(QFileInfo(p).absolutePath());
    QFile f(p);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
}

bool note(const QString &dir, const QString &kind, const QString &id, const QString &torrent = QString(), const QStringList &files = {})
{
    engine::ownnote::Note n;
    n.ok = true;
    n.kind = kind;
    n.id = id;
    n.torrent = torrent;
    for (const QString &f : files) n.files.insert(f, FileIdentity{});
    QDir().mkpath(dir);
    return engine::ownnote::write(dir, n);
}

bool isLink(const QString &p)
{
    const QFileInfo fi(p);
    return fi.isSymbolicLink() || fi.isJunction();
}

bool there(const QString &p) { return QFileInfo::exists(p) || isLink(p); }

// a link to a folder: a symbolic link; on Windows a junction (what removeRecursively() followed)
bool dirLink(const QString &target, const QString &at)
{
#ifdef Q_OS_WIN
    QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), QDir::toNativeSeparators(at),
                                             QDir::toNativeSeparators(target)});
    return QFileInfo(at).isJunction() || QFileInfo(at).isSymbolicLink();
#else
    return ::symlink(QFile::encodeName(target).constData(), QFile::encodeName(at).constData()) == 0;
#endif
}

// Windows: a junction where the system makes one (wine cannot: then the rows with links are left out, said in the log;
// the real Windows check covers them)
bool g_noLinks = false;
bool linkOrNot(const QString &target, const QString &at)
{
    if (dirLink(target, at)) return true;
#ifdef Q_OS_WIN
    if (!g_noLinks) qInfo("no junction can be made here (wine): the rows with links are left out");
    g_noLinks = true;
    return true;
#else
    return false;
#endif
}

bool hardLink(const QString &from, const QString &to)
{
#ifdef Q_OS_WIN
    return CreateHardLinkW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(to).utf16()),
                           reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(from).utf16()), nullptr);
#else
    return ::link(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
#endif
}

// A BitTorrent backend with the torrents a test gives it (as the real one restores them at a start); removeTorrent is
// noted (and says torrentRemoved, as libtorrent's alert does)
class CleanBt : public etest::TestPlugin, public TorrentBackend {
    Q_OBJECT
public:
    explicit CleanBt(QObject *parent = nullptr) : TestPlugin(Net::BitTorrent, NetworkPlugin::CanFetchRanges, parent), events(new TorrentEvents(this)) {}
    TorrentEvents *events;
    QHash<QString, TorrentSnapshot> held;
    QList<QPair<QString, bool>> removed;   // (id, with its files)

    void hold(const QString &id, const QString &savePath, const QStringList &files, bool noRow = false, const QString &seeded = QString())
    {
        TorrentSnapshot s;
        s.id = id;
        s.savePath = savePath;
        s.noRow = noRow;
        s.seededPath = seeded;
        for (const QString &f : files) {
            TorrentFile tf;
            tf.path = f;
            tf.size = 1;
            s.files << tf;
        }
        held.insert(id, s);
    }
    QString addTorrent(const QString &, const QByteArray &, const QString &, bool, const QList<int> &, QString *error) override
    {
        if (error) *error = QStringLiteral("not here");
        return QString();
    }
    void removeTorrent(const QString &id, bool deleteFiles) override
    {
        if (!held.contains(id)) return;
        removed << qMakePair(id, deleteFiles);
        held.remove(id);
        QTimer::singleShot(0, this, [this, id] { emit events->torrentRemoved(id); });
    }
    void pauseTorrent(const QString &) override {}
    void resumeTorrent(const QString &) override {}
    void setWantedFiles(const QString &, const QList<int> &) override {}
    void setTorrentPriority(const QString &, int) override {}
    void recheck(const QString &) override {}
    void reannounce(const QString &) override {}
    QStringList torrents() const override { return held.keys(); }
    TorrentSnapshot snapshot(const QString &id) const override { return held.value(id); }
    QByteArray pieceHash(const QString &, int) const override { return QByteArray(); }
    void reservePieces(const QString &, const QList<int> &, bool) override {}
    void injectPiece(const QString &, int, const QByteArray &) override {}
    bool seedLocalFile(const QString &, QString *) override { return false; }
    QObject *torrentEvents() override { return events; }
};
} // namespace

class TstStreamClean : public QObject {
    Q_OBJECT
private slots:
    void whatGoesAtTheStart();
    void torrentsInTheCaches();
    void sharedTorrentStays();
    void previewsOnlyOwn();
    void ownCacheOfThisRun();
    void sharedAroundTheCaches();
};

// the reviewer's proof: a folder and a file of the user's, a link at the top and a link inside a folder named like a
// cache; and next to them caches that are provably OctoMX's (with its note, or of 6.10 with only a part file)
void TstStreamClean::whatGoesAtTheStart()
{
    StreamEnv env(QStringLiteral("clean-start"));
    const QString streams = env.root + QStringLiteral("/incomplete/Streams"), outside = env.root + QStringLiteral("/outside");
    QVERIFY(file(streams + QStringLiteral("/Holiday Videos/clip one.mkv")));
    QVERIFY(file(streams + QStringLiteral("/notes.txt")));
    QVERIFY(file(outside + QStringLiteral("/a/keep.txt")));
    QVERIFY(file(outside + QStringLiteral("/b/keep.txt")));
    QVERIFY(file(outside + QStringLiteral("/c/keep.txt")));
    QVERIFY(linkOrNot(outside + QStringLiteral("/a"), streams + QStringLiteral("/linked")));
    // named like a cache, no note, a file no stream writes and a link: it stays whole
    QVERIFY(file(streams + QStringLiteral("/d00000000000000aa/x.part")));
    QVERIFY(linkOrNot(outside + QStringLiteral("/b"), streams + QStringLiteral("/d00000000000000aa/inner")));
    // a cache of 6.10: only its part file and libtorrent's part file
    QVERIFY(file(streams + QStringLiteral("/d00000000000000bb/d00000000000000bb.part")));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000bb/.0123456789abcdef0123456789abcdef01234567.parts")));
    // a cache with OctoMX's note: what is in it goes, a link in it stays (and what it leads to), so does the folder
    QVERIFY(note(streams + QStringLiteral("/d00000000000000cc"), engine::ownnote::kindStream(), QStringLiteral("d00000000000000cc"),
                 QStringLiteral("c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0"), {QStringLiteral("Some Show/episode.mkv")}));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000cc/Some Show/episode.mkv")));
    QVERIFY(linkOrNot(outside + QStringLiteral("/c"), streams + QStringLiteral("/d00000000000000cc/Some Show/inner")));
    QVERIFY(note(streams + QStringLiteral("/d00000000000000dd"), engine::ownnote::kindStream(), QStringLiteral("d00000000000000dd"),
                 QStringLiteral("d0d0d0d0d0d0d0d0d0d0d0d0d0d0d0d0d0d0d0d0"), {QStringLiteral("a/b/c.bin")}));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000dd/a/b/c.bin")));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000dd/d00000000000000dd.part")));
    // with the note, a file the user put there: only what the stream wrote goes, the user's file stays (and the folder)
    QVERIFY(note(streams + QStringLiteral("/d00000000000000ab"), engine::ownnote::kindStream(), QStringLiteral("d00000000000000ab")));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000ab/d00000000000000ab.part")));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000ab/my notes.txt")));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000ab/Album/track.flac")));
    // a note of another folder (copied by hand): it stays
    QVERIFY(note(streams + QStringLiteral("/d00000000000000ee"), engine::ownnote::kindStream(), QStringLiteral("d00000000000000ff")));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000ee/film.mkv")));
    // a cache name of another form
    QVERIFY(file(streams + QStringLiteral("/D00000000000000AA/D00000000000000AA.part")));
    QVERIFY(file(streams + QStringLiteral("/d00000000000000a/d00000000000000a.part")));
    env.up();
    QVERIFY(QTest::qWaitFor([&] { return !there(streams + QStringLiteral("/d00000000000000bb")) && !there(streams + QStringLiteral("/d00000000000000dd")); }, 10000));
    QTest::qWait(1000);
    qInfo() << "left in Streams:" << QDir(streams).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden);
    for (const char *k : {"/a/keep.txt", "/b/keep.txt", "/c/keep.txt"}) QVERIFY2(QFileInfo::exists(outside + QLatin1String(k)), k);
    QVERIFY2(QFileInfo::exists(streams + QStringLiteral("/Holiday Videos/clip one.mkv")), "a folder of the user's in Streams went");
    QVERIFY2(QFileInfo::exists(streams + QStringLiteral("/notes.txt")), "a file of the user's in Streams went");
    QVERIFY(g_noLinks || isLink(streams + QStringLiteral("/linked")));
    QVERIFY(QFileInfo::exists(streams + QStringLiteral("/d00000000000000aa/x.part")));
    QVERIFY(g_noLinks || isLink(streams + QStringLiteral("/d00000000000000aa/inner")));
    QVERIFY(!there(streams + QStringLiteral("/d00000000000000cc/Some Show/episode.mkv")));
    QVERIFY(g_noLinks || isLink(streams + QStringLiteral("/d00000000000000cc/Some Show/inner")));
    QVERIFY(QFileInfo::exists(streams + QStringLiteral("/d00000000000000ee/film.mkv")));
    QVERIFY(!there(streams + QStringLiteral("/d00000000000000ab/d00000000000000ab.part")));
    QVERIFY(QFileInfo::exists(streams + QStringLiteral("/d00000000000000ab/my notes.txt")));
    QVERIFY(QFileInfo::exists(streams + QStringLiteral("/d00000000000000ab/Album/track.flac")));
    QVERIFY(QFileInfo::exists(streams + QStringLiteral("/D00000000000000AA/D00000000000000AA.part")));
    QVERIFY(QFileInfo::exists(streams + QStringLiteral("/d00000000000000a/d00000000000000a.part")));
}

// the torrents of the session whose folder is in Streams: only a stream's leaves, never with its files by libtorrent
void TstStreamClean::torrentsInTheCaches()
{
    StreamEnv env(QStringLiteral("clean-torrents"));
    const QString streams = env.root + QStringLiteral("/incomplete/Streams");
    auto *bt = new CleanBt;
    const QString tA = QStringLiteral("a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1"), tB = QStringLiteral("b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1"),
                  tC = QStringLiteral("c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1"), tD = QStringLiteral("d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1"),
                  tE = QStringLiteral("e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1"), tF = QStringLiteral("f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1"),
                  tG = QStringLiteral("a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2");
    const QString dA = streams + QStringLiteral("/d0000000000000a01"), dB = streams + QStringLiteral("/d0000000000000b01"),
                  dC = streams + QStringLiteral("/d0000000000000c01"), dD = streams + QStringLiteral("/d0000000000000d01"),
                  dE = streams + QStringLiteral("/d0000000000000e01"), dF = streams + QStringLiteral("/Holiday Videos"),
                  dG = streams + QStringLiteral("/d0000000000000a02");
    const QStringList movie{QStringLiteral("Movie/part one.mkv"), QStringLiteral("Movie/part two.mkv")};
    // A: a stream torrent of 6.10 (no note): its files and libtorrent's part file. It leaves, its cache goes
    for (const QString &f : movie) QVERIFY(file(dA + QLatin1Char('/') + f));
    QVERIFY(file(dA + QStringLiteral("/.") + tA + QStringLiteral(".parts")));
    bt->hold(tA, dA, movie);
    // B: a stream torrent noted in its cache's note: it leaves, its files go; a file it does not have stays, and the folder
    QVERIFY(note(dB, engine::ownnote::kindStream(), QFileInfo(dB).fileName(), tB));
    for (const QString &f : movie) QVERIFY(file(dB + QLatin1Char('/') + f));
    QVERIFY(file(dB + QStringLiteral("/extra.bin")));
    bt->hold(tB, dB, movie);
    // C: the note names another torrent: it stays, and its files
    QVERIFY(note(dC, engine::ownnote::kindStream(), QFileInfo(dC).fileName(), tA));
    for (const QString &f : movie) QVERIFY(file(dC + QLatin1Char('/') + f));
    bt->hold(tC, dC, movie);
    // D: seeded without its row (seed-611): it stays, and its files
    for (const QString &f : movie) QVERIFY(file(dD + QLatin1Char('/') + f));
    bt->hold(tD, dD, movie, true);
    // E: a library seed: it stays, and its files
    for (const QString &f : movie) QVERIFY(file(dE + QLatin1Char('/') + f));
    bt->hold(tE, dE, movie, false, dE + QLatin1Char('/') + movie.first());
    // F: a torrent of the user's whose folder is a folder of the user's in Streams: it stays, and its files
    for (const QString &f : movie) QVERIFY(file(dF + QLatin1Char('/') + f));
    bt->hold(tF, dF, movie);
    // G: a stream torrent of 6.10 whose folder holds a file of the user's too: it leaves the session, its folder stays whole
    for (const QString &f : movie) QVERIFY(file(dG + QLatin1Char('/') + f));
    QVERIFY(file(dG + QStringLiteral("/my notes.txt")));
    bt->hold(tG, dG, movie);
    env.up({bt});
    QVERIFY(QTest::qWaitFor([&] { return !there(dA) && !there(dB + QStringLiteral("/Movie")); }, 10000));
    QVERIFY(QFileInfo::exists(dB + QStringLiteral("/extra.bin")));
    QTest::qWait(1000);
    QStringList removed;
    for (const auto &r : std::as_const(bt->removed)) {
        removed << r.first.left(2);
        QVERIFY2(!r.second, "a torrent left with its files deleted by the backend");
    }
    removed.sort();
    QCOMPARE(removed, (QStringList{QStringLiteral("a1"), QStringLiteral("a2"), QStringLiteral("b1")}));
    for (const QString &d : {dC, dD, dE, dF, dG})
        for (const QString &f : movie) QVERIFY2(QFileInfo::exists(d + QLatin1Char('/') + f), qPrintable(d + QLatin1Char('/') + f));
    QVERIFY(QFileInfo::exists(dG + QStringLiteral("/my notes.txt")));
    for (const QString &t : {tC, tD, tE, tF}) QVERIFY2(bt->torrents().contains(t), qPrintable(t));
}

// a torrent with a file that the library shares stays, in the session and on the disk
void TstStreamClean::sharedTorrentStays()
{
    // hashed before the stop, or never (hashing paused: the list of the start does not hold it, the library's first scan
    // lists it; the clean-up waits for that scan and asks by the shared folder too)
    for (const bool hashed : {true, false}) {
        StreamEnv env(QStringLiteral("clean-shared%1").arg(hashed ? 1 : 0));
        if (!hashed) env.configure = [](Settings *s) { s->setValue(QString(keys::library::HashPaused), true); };
        const QString streams = env.root + QStringLiteral("/incomplete/Streams");
        const QString tS = QStringLiteral("5151515151515151515151515151515151515151"), dS = streams + QStringLiteral("/d0000000000000501");
        const QStringList movie{QStringLiteral("Movie/part one.mkv")};
        const QString path = QDir::cleanPath(dS + QLatin1Char('/') + movie.first());
        QVERIFY(file(path, QByteArray(4096, 's')));
        env.up();
        auto *lib = qobject_cast<Library *>(env.core->library());
        QVERIFY(lib);
        lib->addFolder(dS);
        SharedFile sf;
        if (hashed) QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path, &sf); }, 20000));
        else QTest::qWait(500);
        env.down();
        auto *bt = new CleanBt;
        bt->hold(tS, dS, movie);
        env.up({bt});
        QVERIFY(lib = qobject_cast<Library *>(env.core->library()));
        QVERIFY(lib->inSharedFolder(path));
        if (!hashed) QVERIFY(!lib->sharedFileAt(path, &sf));   // (not in the list of the start)
        QTest::qWait(2000);
        QVERIFY2(bt->removed.isEmpty(), hashed ? "hashed" : "not hashed");
        QVERIFY(QFileInfo::exists(path));
        env.down();
    }
}

// the previews of an earlier session: only the files OctoMX made there (noted, or a hard link to the part file)
void TstStreamClean::previewsOnlyOwn()
{
    StreamEnv env(QStringLiteral("clean-previews"));
    const QString inc = env.root + QStringLiteral("/incomplete"), pv = inc + QStringLiteral("/Preview"), outside = env.root + QStringLiteral("/outside");
    QVERIFY(file(pv + QStringLiteral("/Holiday/clip.mkv")));
    QVERIFY(file(pv + QStringLiteral("/notes.txt")));
    // noted (without the identity: OctoMX stopped before it noted it; a file not larger than the part file and made after
    // the note): its file goes, a file it does not name stays (and the folder)
    QVERIFY(file(inc + QStringLiteral("/d0000000000000a01.part"), QByteArray(1000, 'p')));
    QVERIFY(file(inc + QStringLiteral("/d0000000000000a02.part"), QByteArray(1000, 'p')));
    QVERIFY(note(pv + QStringLiteral("/d0000000000000a01"), engine::ownnote::kindPreview(),
                 QStringLiteral("d0000000000000a01"), QString(), {QStringLiteral("movie.mkv")}));
    QVERIFY(file(pv + QStringLiteral("/d0000000000000a01/movie.mkv")));
    QVERIFY(file(pv + QStringLiteral("/d0000000000000a01/mine.txt")));
    // noted, only its file: everything goes
    QVERIFY(note(pv + QStringLiteral("/d0000000000000a02"), engine::ownnote::kindPreview(), QStringLiteral("d0000000000000a02"), QString(),
                 {QStringLiteral("song.mp3")}));
    QVERIFY(file(pv + QStringLiteral("/d0000000000000a02/song.mp3")));
    // 6.10: a hard link to the part file goes; a copy stays
    QVERIFY(file(inc + QStringLiteral("/d0000000000000a03.part"), QByteArray(1000, 'p')));
    QVERIFY(QDir().mkpath(pv + QStringLiteral("/d0000000000000a03")));
    QVERIFY(hardLink(inc + QStringLiteral("/d0000000000000a03.part"), pv + QStringLiteral("/d0000000000000a03/film.mkv")));
    QVERIFY(file(pv + QStringLiteral("/d0000000000000a04/film.mkv"), QByteArray(1000, 'p')));
    // a link in a noted folder: it stays with what it leads to
    QVERIFY(file(outside + QStringLiteral("/keep.txt")));
    QVERIFY(note(pv + QStringLiteral("/d0000000000000a05"), engine::ownnote::kindPreview(), QStringLiteral("d0000000000000a05"), QString(),
                 {QStringLiteral("inner")}));
    QVERIFY(linkOrNot(outside, pv + QStringLiteral("/d0000000000000a05/inner")));
    // noted without the identity, and not what OctoMX can have made after the note: larger than the part file, without a
    // part file, older than the note
    const QStringList unnoted{QStringLiteral("d0000000000000a07"), QStringLiteral("d0000000000000a08"), QStringLiteral("d0000000000000a09")};
    for (const QString &id : unnoted)
        QVERIFY(note(pv + QLatin1Char('/') + id, engine::ownnote::kindPreview(), id, QString(), {QStringLiteral("clip.mkv")}));
    QVERIFY(file(inc + QStringLiteral("/d0000000000000a07.part"), QByteArray(1000, 'p')));
    QVERIFY(file(pv + QStringLiteral("/d0000000000000a07/clip.mkv"), QByteArray(1001, 'u')));
    QVERIFY(file(pv + QStringLiteral("/d0000000000000a08/clip.mkv"), QByteArray(10, 'u')));
    QVERIFY(file(inc + QStringLiteral("/d0000000000000a09.part"), QByteArray(1000, 'p')));
    QVERIFY(file(pv + QStringLiteral("/d0000000000000a09/clip.mkv"), QByteArray(10, 'u')));
    {
        QFile old(pv + QStringLiteral("/d0000000000000a09/clip.mkv"));
        QVERIFY(old.open(QIODevice::ReadWrite));
        QVERIFY(old.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
    }
    env.up();
    for (const QString &id : unnoted) QVERIFY2(QFileInfo::exists(pv + QLatin1Char('/') + id + QStringLiteral("/clip.mkv")), qPrintable(id));
    QVERIFY(QFileInfo::exists(pv + QStringLiteral("/Holiday/clip.mkv")));
    QVERIFY(QFileInfo::exists(pv + QStringLiteral("/notes.txt")));
    QVERIFY(!there(pv + QStringLiteral("/d0000000000000a01/movie.mkv")));
    QVERIFY(QFileInfo::exists(pv + QStringLiteral("/d0000000000000a01/mine.txt")));
    QVERIFY(!there(pv + QStringLiteral("/d0000000000000a02")));
    QVERIFY(!there(pv + QStringLiteral("/d0000000000000a03")));
    QVERIFY(QFileInfo::exists(inc + QStringLiteral("/d0000000000000a03.part")));
    QVERIFY(QFileInfo::exists(pv + QStringLiteral("/d0000000000000a04/film.mkv")));
    QVERIFY(g_noLinks || isLink(pv + QStringLiteral("/d0000000000000a05/inner")));
    QVERIFY(QFileInfo::exists(outside + QStringLiteral("/keep.txt")));
    env.down();
    // with nothing of the user's left, Preview goes too
    QVERIFY(QDir(pv).removeRecursively());   // (the test's own folder)
    QVERIFY(note(pv + QStringLiteral("/d0000000000000a06"), engine::ownnote::kindPreview(), QStringLiteral("d0000000000000a06"), QString(),
                 {QStringLiteral("clip.mkv")}));
    QVERIFY(file(inc + QStringLiteral("/d0000000000000a06.part"), QByteArray(1000, 'p')));
    QVERIFY(file(pv + QStringLiteral("/d0000000000000a06/clip.mkv")));
    env.up();
    QVERIFY(!there(pv));
}

// the cache of a stream of this run, ended: its files go, a link put into it stays with what it leads to
void TstStreamClean::ownCacheOfThisRun()
{
    StreamEnv env(QStringLiteral("clean-own"));
    TestPlugin *e = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges);
    const QByteArray data = randomBytes(6 * MiB + 17, 611);
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 1 << 20;
    c.hashSet = ed2kParts(data);
    e->cannedHits << hitOf(QStringLiteral("Clean Test clip.mkv"), data, hashesOf(data, 2),
                           {e->addSource(QStringLiteral("test-ed2k://clean"), c, QStringLiteral("198.51.100.7:4662"))});
    env.up();
    const QJsonObject so = env.streamOf(QStringLiteral("clean"), QStringLiteral("Clean Test clip.mkv"));
    QVERIFY2(so.contains(QStringLiteral("url")), QJsonDocument(so).toJson().constData());
    const QString id = so.value(QStringLiteral("download")).toString();
    const QString cache = env.root + QStringLiteral("/incomplete/Streams/") + id;
    QVERIFY(QFileInfo(cache).isDir());
    const engine::ownnote::Note n = engine::ownnote::read(cache);
    QVERIFY(n.ok);
    QCOMPARE(n.kind, engine::ownnote::kindStream());
    QCOMPARE(n.id, id);
    {
        Player p(env.port, StreamEnv::pathOf(so), 0, 256 * 1024);
        QVERIFY(p.waitDone(30000));
        QCOMPARE(p.data(), data.left(256 * 1024));
    }
    QVERIFY(QFileInfo::exists(cache + QLatin1Char('/') + id + QStringLiteral(".part")));
    const QString outside = env.root + QStringLiteral("/outside");
    QVERIFY(file(outside + QStringLiteral("/keep.txt")));
    QVERIFY(linkOrNot(outside, cache + QStringLiteral("/inner")));
    QVERIFY(file(cache + QStringLiteral("/user.txt"), "put there by the user"));   // not the stream's: it stays
    QCOMPARE(env.api("DELETE", "/api/v1/streams/" + so.value(QStringLiteral("id")).toString().toLatin1()).status, 200);
    QStringList left{engine::ownnote::fileName(), QStringLiteral("user.txt")};
    if (!g_noLinks) left.insert(1, QStringLiteral("inner"));
    QVERIFY(QTest::qWaitFor([&] { return QDir(cache).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot) == left; }, 10000));
    QVERIFY(g_noLinks || isLink(cache + QStringLiteral("/inner")));
    QVERIFY(QFileInfo::exists(outside + QStringLiteral("/keep.txt")));
    // without the link and the user's file it goes whole at the next start
    if (!g_noLinks) QVERIFY(QFile::remove(cache + QStringLiteral("/inner")));
    QVERIFY(QFile::remove(cache + QStringLiteral("/user.txt")));
    env.down();
    env.up();
    QVERIFY(QTest::qWaitFor([&] { return !there(cache); }, 10000));
}

// [del-611] a shared folder around the incomplete folder (Downloads shared, the incomplete folder inside it): the caches
// of OctoMX still go, also once the library listed their files; only a folder the user shared inside a cache keeps it.
// A cache without a note is asked by the folder (it stays). The files of a running stream are never listed
void TstStreamClean::sharedAroundTheCaches()
{
    StreamEnv env(QStringLiteral("clean-around"));
    TestPlugin *e = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges);
    const QByteArray data = randomBytes(6 * MiB + 17, 612);
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 1 << 20;
    c.hashSet = ed2kParts(data);
    e->cannedHits << hitOf(QStringLiteral("Around Test clip.mkv"), data, hashesOf(data, 2),
                           {e->addSource(QStringLiteral("test-ed2k://around"), c, QStringLiteral("198.51.100.8:4662"))});
    const QString streams = env.root + QStringLiteral("/incomplete/Streams");
    const QString dA = streams + QStringLiteral("/d00000000000000a1"), dB = streams + QStringLiteral("/d00000000000000b1"),
                  dC = streams + QStringLiteral("/d00000000000000c1");
    const QString film = QStringLiteral("Movie/film.mkv");
    env.up();
    auto *lib = qobject_cast<Library *>(env.core->library());
    QVERIFY(lib);
    lib->addFolder(env.root);   // everything, the incomplete folder too
    // a running stream: its files are not listed, also after a scan while it runs
    const QJsonObject so = env.streamOf(QStringLiteral("around"), QStringLiteral("Around Test clip.mkv"));
    QVERIFY2(so.contains(QStringLiteral("url")), QJsonDocument(so).toJson().constData());
    const QString id = so.value(QStringLiteral("download")).toString();
    const QString cache = streams + QLatin1Char('/') + id;
    {
        Player p(env.port, StreamEnv::pathOf(so), 0, 256 * 1024);
        QVERIFY(p.waitDone(30000));
    }
    lib->rescan();
    QTest::qWait(300);
    QVERIFY(QTest::qWaitFor([&] { return !lib->isScanning(); }, 20000));
    for (const SharedFile &f : lib->files()) QVERIFY2(!f.path.startsWith(streams + QLatin1Char('/')), qPrintable(f.path));
    // ended: its cache goes, the shared folder around it does not keep it
    QCOMPARE(env.api("DELETE", "/api/v1/streams/" + so.value(QStringLiteral("id")).toString().toLatin1()).status, 200);
    QVERIFY(QTest::qWaitFor([&] { return !there(cache); }, 10000));
    // caches of an earlier run, their files listed by the library: A (noted), B (noted, the user shared it), C (no note,
    // its torrent in the session)
    for (const QString &d : {dA, dB})
        QVERIFY(note(d, engine::ownnote::kindStream(), QFileInfo(d).fileName(), QString(), {film}));
    for (const QString &d : {dA, dB, dC}) QVERIFY(file(d + QLatin1Char('/') + film, randomBytes(4096, 613)));
    QVERIFY(file(dA + QStringLiteral("/d00000000000000a1.part"), QByteArray(1000, 'p')));
    lib->addFolder(dB);   // on purpose
    SharedFile sf;
    QVERIFY(QTest::qWaitFor([&] {
        return lib->sharedFileAt(dA + QLatin1Char('/') + film, &sf) && lib->sharedFileAt(dB + QLatin1Char('/') + film, &sf)
               && lib->sharedFileAt(dC + QLatin1Char('/') + film, &sf);
    }, 12000));   // (before the second pass of this run's clean-up, 15 s after the start)
    env.down();
    auto *bt = new CleanBt;
    bt->hold(QStringLiteral("c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1"), dC, {film});
    env.up({bt});
    QVERIFY(QTest::qWaitFor([&] { return !there(dA); }, 10000));
    QTest::qWait(2000);
    QVERIFY(QFileInfo::exists(dB + QLatin1Char('/') + film));
    QVERIFY(QFileInfo::exists(dC + QLatin1Char('/') + film));
    QVERIFY(bt->removed.isEmpty());
}

QTEST_MAIN(TstStreamClean)
#include "tst_stream_clean.moc"
