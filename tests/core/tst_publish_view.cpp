// SPDX-License-Identifier: GPL-3.0-or-later
// [pubview] where a shared file is really published (src/core/publish_view.h, mx/publish_info.h): the default of the
// plugin base, the core's gates before a plugin is asked, a plugin's own answer, and a folder's totals counted in
// steps (20,000 files: no step takes more than its share, counted by calls, not by time).
#include <QtCore/QCryptographicHash>
#include <QtCore/QThread>
#include <QtTest/QSignalSpy>
#include <QtTest/QtTest>

#include "core/dao.h"
#include "core/database.h"
#include "core/library.h"
#include "core/network_manager.h"
#include "core/publish_view.h"
#include "fake_plugin.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

using namespace mx;

namespace {

// a plugin with a record of its own: every file whose name starts with "c" is confirmed by 4 nodes
class RecordPlugin : public test::FakePlugin {
public:
    using FakePlugin::FakePlugin;
    mutable int asked = 0;
    PublishInfo publishInfo(const SharedFile &f) const override
    {
        ++asked;
        if (!f.name.startsWith(QLatin1Char('c')))
            return PublishInfo::make(net(), PublishState::Waiting, PublishReason::KadPublishQueue);
        PublishInfo i = PublishInfo::make(Net::Unknown, PublishState::Confirmed);   // the view sets net
        i.confirmedBy = 4;
        return i;
    }
};

// a plugin with only fileOffered (the default publishInfo)
class OfferPlugin : public test::FakePlugin {
public:
    using FakePlugin::FakePlugin;
    QSet<QString> offered;
    bool fileOffered(const SharedFile &f) const override { return offered.contains(f.path); }
};

// [pubview] a shared file's path as the library spells it on this system: "/s/a.bin", on Windows "C:/s/a.bin" (a path without
// a drive is on the current drive there)
QString sp(const QString &name)
{
    const QString root = QDir::cleanPath(QFileInfo(QStringLiteral("/s")).absoluteFilePath());
    return name.isEmpty() ? root : root + QLatin1Char('/') + name;
}

SharedFile file(const QString &path, bool hashed = true, qint64 size = 1000)
{
    SharedFile f;
    f.path = path;
    f.name = QFileInfo(path).fileName();
    f.size = size;
    f.hashed = hashed;
    if (hashed)
        f.hashes.ed2k = QByteArray(16, 'e');
    return f;
}

struct Rig {
    SimpleSettings settings;
    NetworkManager *nm = nullptr;
    RecordPlugin *kad = nullptr;
    OfferPlugin *gnut = nullptr;
    test::FakePlugin *search = nullptr;   // a network that serves nothing
    PublishView *view = nullptr;
    Rig()
    {
        kad = new RecordPlugin(Net::Kad, NetworkPlugin::CanServe | NetworkPlugin::CanSearch);
        gnut = new OfferPlugin(Net::Gnutella, NetworkPlugin::CanServe);
        search = new test::FakePlugin(Net::Web, NetworkPlugin::CanSearch);
        for (Net n : {Net::Kad, Net::Gnutella, Net::Web})
            settings.setValue(keys::enabledKey(n), true);
        nm = new NetworkManager(&settings, {gnut, kad, search});
        nm->initPlugins(QString(), nullptr, nullptr);
        nm->startNetworks(true);
        view = new PublishView(nm, nullptr);
    }
    ~Rig()
    {
        delete view;
        delete nm;
    }
};

} // namespace

class TstPublishView : public QObject {
    Q_OBJECT
private slots:
    void shutdownDuringCount();
    void names()
    {
        for (int i = 0; i < kPublishStates; ++i) {
            PublishState back = PublishState::NotKnown;
            QVERIFY(publishStateFromName(publishStateName(PublishState(i)), &back));
            QCOMPARE(int(back), i);
        }
        QCOMPARE(publishReasonName(PublishReason::KadFirewalledNoBuddy), QStringLiteral("kad.firewalledNoBuddy"));
        QVERIFY(publishReasonName(PublishReason::None).isEmpty());
        // every code has a name of its own, of its group ("reason<n>" is the fallback of a code without one)
        QSet<QString> seen;
        for (int g : {0, 100, 200, 300, 400, 500, 600, 700})
            for (int c = qMax(1, g); c < g + 100; ++c) {
                const QString n = publishReasonName(PublishReason(c));
                if (n.startsWith(QLatin1String("reason")))
                    continue;   // not a code
                QVERIFY2(!seen.contains(n), qPrintable(n));
                seen.insert(n);
                const char *prefix[] = {"", "ed2k.", "kad.", "bt.", "gnutella.", "soulseek.", "overlay.", "ed3k."};
                if (g > 0)
                    QVERIFY2(n.startsWith(QLatin1String(prefix[g / 100])), qPrintable(n));
                else
                    QVERIFY2(!n.contains(QLatin1Char('.')), qPrintable(n));
            }
        QCOMPARE(seen.size(), 46);   // a new code: its name here and its words in src/ui/publish_texts.cpp ([net-611] bt.otherFileFolderOff, [net-612] ed3k.storeFailed)
        QCOMPARE(publishReasonName(PublishReason::FolderNotAvailable), QStringLiteral("folderNotAvailable"));
        QCOMPARE(publishReasonName(PublishReason::FolderNetOff), QStringLiteral("folderNetworkOff"));   // [net-611]
    }

    // the plugin base: what fileOffered says, and nothing stronger
    void defaultMapsFileOffered()
    {
        OfferPlugin p(Net::Soulseek, NetworkPlugin::CanServe);
        p.offered << sp(QStringLiteral("a.bin"));
        const PublishInfo a = p.NetworkPlugin::publishInfo(file(sp(QStringLiteral("a.bin"))));
        QCOMPARE(int(a.net), int(Net::Soulseek));
        QCOMPARE(int(a.state), int(PublishState::InOurList));
        QCOMPARE(int(a.reason), int(PublishReason::None));
        QCOMPARE(a.confirmedBy, -1);
        QCOMPARE(a.evidence.requests, qint64(-1));   // not counted
        QVERIFY(!a.since.isValid());
        const PublishInfo b = p.NetworkPlugin::publishInfo(file(sp(QStringLiteral("b.bin"))));
        QCOMPARE(int(b.state), int(PublishState::NotKnown));
    }

    // one entry per serving network, in the order of Net; the core's gates before the plugin is asked
    void oneFile()
    {
        Rig r;
        r.gnut->offered << sp(QStringLiteral("c1.bin"));
        QList<PublishInfo> l = r.view->forFile(file(sp(QStringLiteral("c1.bin"))));
        QCOMPARE(l.size(), 2);   // Web does not serve
        QCOMPARE(int(l.at(0).net), int(Net::Kad));
        QCOMPARE(int(l.at(1).net), int(Net::Gnutella));
        QCOMPARE(int(l.at(0).state), int(PublishState::Confirmed));
        QCOMPARE(l.at(0).confirmedBy, 4);
        QCOMPARE(int(l.at(1).state), int(PublishState::InOurList));

        // not hashed: the plugins are not asked
        const int asked = r.kad->asked;
        l = r.view->forFile(file(sp(QStringLiteral("c2.bin")), false));
        QCOMPARE(int(l.at(0).state), int(PublishState::Waiting));
        QCOMPARE(int(l.at(0).reason), int(PublishReason::NotHashed));
        QCOMPARE(r.kad->asked, asked);
        // no ed2k hash: Kad cannot, Gnutella can
        SharedFile f = file(sp(QStringLiteral("c3.bin")));
        f.hashes.ed2k.clear();
        r.gnut->offered << f.path;
        l = r.view->forFile(f);
        QCOMPARE(int(l.at(0).reason), int(PublishReason::NoEd2kHash));
        QCOMPARE(int(l.at(0).state), int(PublishState::NotPossible));
        QCOMPARE(int(l.at(1).state), int(PublishState::InOurList));
        // empty
        l = r.view->forFile(file(sp(QStringLiteral("c4.bin")), true, 0));
        QCOMPARE(int(l.at(1).reason), int(PublishReason::EmptyFile));
        // not connected, then off in Settings
        r.kad->setConnState(ConnState::Connecting);
        l = r.view->forFile(file(sp(QStringLiteral("c1.bin"))));
        QCOMPARE(int(l.at(0).state), int(PublishState::Off));
        QCOMPARE(int(l.at(0).reason), int(PublishReason::NotConnected));
        r.settings.setValue(keys::enabledKey(Net::Kad), false);
        l = r.view->forFile(file(sp(QStringLiteral("c1.bin"))));
        QCOMPARE(int(l.at(0).reason), int(PublishReason::NetworkOff));
        QCOMPARE(r.kad->asked, asked + 0);   // never asked while off
    }

    // [net-611] a network switched off for the file's folder: Off with its reason, the network never asked; the others
    // as before. eD2k and Kad: one switch
    void folderNetOff()
    {
        Rig r;
        r.gnut->offered << sp(QStringLiteral("c1.bin"));
        SharedFile f = file(sp(QStringLiteral("c1.bin")));
        f.netsOff = FolderNets::bit(Net::Gnutella);
        QList<PublishInfo> l = r.view->forFile(f);
        QCOMPARE(int(l.at(0).state), int(PublishState::Confirmed));
        QCOMPARE(int(l.at(1).state), int(PublishState::Off));
        QCOMPARE(int(l.at(1).reason), int(PublishReason::FolderNetOff));
        const int asked = r.kad->asked;
        f.netsOff = FolderNets::bit(Net::ED2K);
        l = r.view->forFile(f);
        QCOMPARE(int(l.at(0).reason), int(PublishReason::FolderNetOff));
        QCOMPARE(int(l.at(1).state), int(PublishState::InOurList));
        QCOMPARE(r.kad->asked, asked);
    }

    void pathNotShared()
    {
        Rig r;
        r.view->setFileSource([](const QString &) { return QList<SharedFile>(); },
                              [](const QString &p, SharedFile *out) {
                                  if (p != sp(QStringLiteral("c1.bin")))
                                      return false;
                                  *out = file(p);
                                  return true;
                              });
        QCOMPARE(r.view->forPath(sp(QStringLiteral("c1.bin"))).size(), 2);
        QVERIFY(r.view->forPath(sp(QStringLiteral("other.bin"))).isEmpty());
    }

    // [load-604] a measurement (MX_LOAD_MEASURE=1): one count of 10,000 files in the program's steps (250 files), its
    // time on the window's thread per step and in all, here with two serving networks (the program has up to nine)
    void measureFolderCount()
    {
        if (qEnvironmentVariableIntValue("MX_LOAD_MEASURE") != 1) QSKIP("a measurement: MX_LOAD_MEASURE=1");
        Rig r;
        QList<SharedFile> all;
        for (int i = 0; i < 10000; ++i) all << file(sp(QStringLiteral("Sample Show %1.mkv").arg(i)), true);
        r.view->setFileSource([all](const QString &) { return all; }, [](const QString &, SharedFile *) { return false; });
        for (int round = 0; round < 3; ++round) {
            QSignalSpy ready(r.view, &PublishView::totalsReady);
            if (round > 0) QTest::qWait(PublishView::kFreshMs + 50);   // older than kFreshMs: a new count
            QElapsedTimer t;
            t.start();
            r.view->totals(sp(QString()));
            QVERIFY(ready.wait(60000));
            const qint64 ns = t.nsecsElapsed();
            const int steps = (10000 + r.view->stepFiles() - 1) / r.view->stepFiles();
            qInfo("count %d: %d files, %d steps, %.2f ms from the ask to the result (the list read on a worker thread and "
                  "the turns of the event loop included), %.3f ms a step at most on average, "
                  "%lld plugin calls", round, 10000, steps, double(ns) / 1e6, double(ns) / 1e6 / steps,
                  static_cast<long long>(r.view->pluginCalls()));
        }
    }

    // 20,000 files: the totals per network and state, counted in steps of at most stepFiles() files, the list taken
    // off the window's thread; a second ask within kFreshMs gives the result without a new count
    void folderTotalsInSteps()
    {
        Rig r;
        QList<SharedFile> all;
        for (int i = 0; i < 20000; ++i) {
            SharedFile f = file(sp(QStringLiteral("%1%2.bin").arg(i % 4 == 0 ? QStringLiteral("c") : QStringLiteral("w")).arg(i)),
                                i % 10 != 0);
            all << f;
            if (i % 2 == 0)
                r.gnut->offered << f.path;
        }
        QThread *listedOn = nullptr;
        r.view->setFileSource([all, &listedOn](const QString &) { listedOn = QThread::currentThread(); return all; },
                              [](const QString &, SharedFile *) { return false; });
        r.view->setStepFiles(500);
        QSignalSpy ready(r.view, &PublishView::totalsReady);
        QVERIFY(r.view->totals(sp(QString())).isEmpty());   // nothing counted yet: not known
        QCOMPARE(r.kad->asked, 0);                                  // and nothing asked in the call itself
        QVERIFY(ready.wait(20000));
        QVERIFY(listedOn && listedOn != QThread::currentThread());
        QCOMPARE(r.view->largestStep(), 500);
        const QList<PublishTotals> t = r.view->totals(sp(QString()));
        QCOMPARE(r.view->countsStarted(), 1);   // fresh: no second count
        QCOMPARE(t.size(), 2);
        const PublishTotals &kad = t.at(0), &gnut = t.at(1);
        QCOMPARE(int(kad.net), int(Net::Kad));
        QCOMPARE(kad.files, 20000);
        QCOMPARE(kad.count(PublishState::Waiting), 2000 + 14000);   // not hashed (every 10th), and Kad's own queue
        QCOMPARE(kad.count(PublishState::Confirmed), 4000);         // "c" names (every 4th) that are hashed
        QCOMPARE(gnut.count(PublishState::InOurList), 8000);        // offered (every 2nd) and hashed
        QCOMPARE(gnut.count(PublishState::NotKnown), 10000);
        QCOMPARE(gnut.count(PublishState::Waiting), 2000);
        QCOMPARE(r.kad->asked, 18000);                              // once per hashed file
    }
};

// [pubview] part 2, item 4: the core going while a count reads the library's list on a worker thread. The library
// holds 20,000 shared files (real files, their records in the database as the library keeps them); every round
// starts a library and a view as RealCore does, asks for the totals and deletes the library at a different
// moment: at once (the list is being read), after a few turns (the count steps), with the view deleted first,
// and once in four rounds after the count completed (it must be whole); in one round of eight the read is made
// slow, so it surely runs when the library goes. Rounds: MX_PUBVIEW_ROUNDS (60, about 40 s;
// 300 for the hand-back: MX_PUBVIEW_ROUNDS=300 bin/tst_publish_view shutdownDuringCount).
void TstPublishView::shutdownDuringCount()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString share = QDir::cleanPath(dir.filePath(QStringLiteral("share")));
    const int kFiles = 20000;
    Database db;
    QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
    {
        LibraryDao dao(&db);
        QVERIFY(dao.addFolder(share, true));
        for (int i = 0; i < kFiles; ++i) {
            const QString sub = share + QStringLiteral("/d%1").arg(i / 1000);
            if (i % 1000 == 0)
                QVERIFY(QDir().mkpath(sub));
            const QString p = sub + QStringLiteral("/f%1.bin").arg(i);
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("x");
            f.close();
            LibraryRecord r;
            r.path = QFileInfo(p).absoluteFilePath();
            r.size = 1;
            r.mtimeMs = QFileInfo(p).lastModified().toMSecsSinceEpoch();
            r.hashes.ed2k = QCryptographicHash::hash(p.toUtf8(), QCryptographicHash::Md5);
            r.hashedAt = QDateTime::currentDateTimeUtc();
            dao.store(r);
        }
        db.flush();
    }
    SimpleSettings settings;
    settings.setValue(keys::library::WatchFolders, false);
    settings.setValue(keys::library::ShareUnlistedTypes, true);
    Rig rig;
    const int rounds = qEnvironmentVariableIsSet("MX_PUBVIEW_ROUNDS") ? qEnvironmentVariableIntValue("MX_PUBVIEW_ROUNDS") : 60;
    int whole = 0, cut = 0;
    for (int round = 0; round < rounds; ++round) {
        auto *owner = new QObject;   // RealCore: the view is its child and outlives the library
        auto *lib = new Library(&settings, &db);
        lib->start();
        auto *view = new PublishView(rig.nm, lib, owner);
        lib->setPublishView(view);
        if (round % 8 == 4)   // a slow disk: the read is surely still running when the library goes
            view->setFileSource(
                [lib](const QString &folder) {
                    QThread::msleep(400);
                    return lib->files(folder);
                },
                [lib](const QString &path, SharedFile *out) { return lib->sharedFileAt(path, out); });
        QSignalSpy ready(view, &PublishView::totalsReady);
        (void)lib->folderPublishInfo(QString());
        QCOMPARE(view->countsStarted(), 1);
        switch (round % 4) {
        case 0:   // at once: the list is being read on the worker thread
            delete lib;
            break;
        case 1:   // a few turns later: the list read, the steps running (or still reading on a slow machine)
            for (int k = 0; k < 1 + round % 7; ++k)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            delete lib;
            break;
        case 2:   // the view first, then the library
            delete owner;
            owner = nullptr;
            delete lib;
            break;
        default:  // the count completes: every file, then the library goes
            QVERIFY(ready.wait(60000));
            {
                const QList<PublishTotals> t = lib->folderPublishInfo(QString());
                QCOMPARE(t.size(), 2);
                QCOMPARE(t.at(0).files, kFiles);
            }
            ++whole;
            delete lib;
            break;
        }
        if (owner) {
            QVERIFY(view->stopped());   // ~Library stopped it
            QCOMPARE(view->readsRunning(), 0);   // and waited for the read of its list before it went
            const QList<PublishTotals> after = view->totals(QString());   // no count starts on a library that is gone
            Q_UNUSED(after)
            QCOMPARE(view->countsStarted(), 1);
            for (int k = 0; k < 3; ++k)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);   // a step or a finished read still queued
            if (round % 4 != 3)
                cut += ready.isEmpty() ? 1 : 0;
            delete owner;
        }
        QCoreApplication::processEvents();
    }
    qInfo("rounds %d: %d counts completed and checked, %d cut by the library going", rounds, whole, cut);
}

QTEST_GUILESS_MAIN(TstPublishView)
#include "tst_publish_view.moc"
