// SPDX-License-Identifier: GPL-3.0-or-later
// [pubview] the local API's calls for where the shared files are published (docs/API.md, "Shared files: where they
// are published"): the totals of every shared file and of a shared folder, one file by its path and by its ed2k
// hash, with the stable names of mx/publish_info.h; what is not shared is "not_shared" (never looked up on the
// disk); wrong queries and methods; and the core going while a count runs.
#include <QtTest/QTest>

#include "core/library.h"
#include "core/publish_view.h"
#include "stream_support.h"

using namespace mx;
using namespace mx::stest;

namespace {

void write(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
}

QByteArray enc(const QString &s) { return QUrl::toPercentEncoding(s); }

QJsonObject network(const QJsonArray &a, const QString &name)
{
    for (const QJsonValue &v : a)
        if (v.toObject().value(QStringLiteral("network")).toString() == name)
            return v.toObject();
    return {};
}

} // namespace

class TstApiPublished : public QObject {
    Q_OBJECT
private slots:
    void calls();
    void freshAfterAQuietWhile();   // [small-612]
    void coreGoesDuringCount();
};

void TstApiPublished::calls()
{
    StreamEnv env(QStringLiteral("published"));
    TestPlugin *gnut = env.addPlugin(Net::Gnutella, NetworkPlugin::CanServe);
    gnut->offered = [](const SharedFile &f) { return f.name.startsWith(QLatin1Char('a')); };
    env.addPlugin(Net::Kad, NetworkPlugin::CanServe);
    env.configure = [](Settings *s) {
        s->setValue(keys::enabledKey(Net::Gnutella), true);
        s->setValue(keys::enabledKey(Net::Kad), true);
        s->setValue(keys::library::WatchFolders, false);
        s->setValue(keys::library::ShareUnlistedTypes, true);   // the .bin files of the test
    };
    const QString share = QDir::cleanPath(env.root + QStringLiteral("/share"));
    write(share + QStringLiteral("/a1.bin"), randomBytes(3000, 1));
    write(share + QStringLiteral("/a2.bin"), randomBytes(4000, 2));
    write(share + QStringLiteral("/sub/b.bin"), randomBytes(5000, 3));
    env.up();
    Library *lib = env.core->libraryImpl();
    lib->addFolder(share, true);
    QTRY_VERIFY_WITH_TIMEOUT(lib->fileCount() == 3 && !lib->isScanning(), 30000);

    // every shared file: the first answer may still be counting, then the totals
    QJsonObject all;
    QTRY_VERIFY_WITH_TIMEOUT((all = env.api("GET", "/api/v1/shared/published").json()).value(QStringLiteral("ready")).toBool(), 10000);
    QVERIFY(all.value(QStringLiteral("folder")).isNull());
    QVERIFY(!all.value(QStringLiteral("countedAt")).toString().isEmpty());
    const QJsonArray nets = all.value(QStringLiteral("networks")).toArray();
    QCOMPARE(nets.size(), 2);   // the networks that serve files, in the order of Net
    const QJsonObject g = network(nets, QStringLiteral("Gnutella"));
    QCOMPARE(g.value(QStringLiteral("files")).toInt(), 3);
    const QJsonObject gs = g.value(QStringLiteral("states")).toObject();
    QCOMPARE(gs.size(), kPublishStates);   // every state named, also at 0
    QCOMPARE(gs.value(QStringLiteral("inOurList")).toInt(), 2);
    QCOMPARE(gs.value(QStringLiteral("notKnown")).toInt(), 1);
    QCOMPARE(gs.value(QStringLiteral("confirmed")).toInt(), 0);
    QCOMPARE(network(nets, QStringLiteral("Kad")).value(QStringLiteral("states")).toObject().value(QStringLiteral("inOurList")).toInt(), 3);

    // a folder below a shared one
    QJsonObject sub;
    QTRY_VERIFY_WITH_TIMEOUT((sub = env.api("GET", "/api/v1/shared/published?folder=" + enc(share + QStringLiteral("/sub"))).json())
                                 .value(QStringLiteral("ready")).toBool(), 10000);
    QCOMPARE(sub.value(QStringLiteral("folder")).toString(), share + QStringLiteral("/sub"));
    QCOMPARE(network(sub.value(QStringLiteral("networks")).toArray(), QStringLiteral("Gnutella")).value(QStringLiteral("files")).toInt(), 1);
    // folders that are not shared: 404, whether they exist or not; never a relative one
    for (const QString &f : {env.root, QStringLiteral("/nonexistent/folder"), QStringLiteral("share"), QString()}) {
        const Reply r = env.api("GET", "/api/v1/shared/published?folder=" + enc(f));
        QCOMPARE(r.status, 404);
        QCOMPARE(r.json().value(QStringLiteral("error")).toString(), QStringLiteral("not_shared"));
    }

    // one file by its path
    const QString a1 = share + QStringLiteral("/a1.bin");
    const Reply one = env.api("GET", "/api/v1/shared/published/file?path=" + enc(a1));
    QCOMPARE(one.status, 200);
    const QJsonObject o = one.json();
    QCOMPARE(o.value(QStringLiteral("path")).toString(), a1);
    QCOMPARE(o.value(QStringLiteral("name")).toString(), QStringLiteral("a1.bin"));
    QCOMPARE(o.value(QStringLiteral("size")).toInt(), 3000);
    QVERIFY(o.value(QStringLiteral("hashed")).toBool());
    const QJsonObject gi = network(o.value(QStringLiteral("networks")).toArray(), QStringLiteral("Gnutella"));
    QCOMPARE(gi.value(QStringLiteral("state")).toString(), QStringLiteral("inOurList"));
    QVERIFY(gi.value(QStringLiteral("reason")).isNull());
    QVERIFY(gi.value(QStringLiteral("since")).isNull());
    QVERIFY(gi.value(QStringLiteral("confirmedBy")).isNull());
    QVERIFY(gi.value(QStringLiteral("evidence")).toObject().value(QStringLiteral("requests")).isNull());
    for (const char *k : {"network", "state", "reason", "args", "since", "due", "expires", "confirmedBy", "outOf", "where", "evidence"})
        QVERIFY2(gi.contains(QLatin1String(k)), k);
    // ... and by its ed2k hash
    SharedFile f;
    QVERIFY(lib->sharedFileAt(a1, &f));
    const Reply byHash = env.api("GET", "/api/v1/shared/published/file?ed2k=" + f.hashes.ed2k.toHex());
    QCOMPARE(byHash.status, 200);
    QCOMPARE(byHash.json().value(QStringLiteral("path")).toString(), a1);
    // the file Gnutella does not offer: not known there, never more
    const Reply b = env.api("GET", "/api/v1/shared/published/file?path=" + enc(share + QStringLiteral("/sub/b.bin")));
    QCOMPARE(network(b.json().value(QStringLiteral("networks")).toArray(), QStringLiteral("Gnutella")).value(QStringLiteral("state")).toString(),
             QStringLiteral("notKnown"));
    // [net-611] Gnutella switched off for the sub folder, then eD2k and Kad (one switch, both named): the folder's and the
    // file's networksOff, the file's reason and the folder it was chosen for; the other folder unchanged
    QVERIFY(o.value(QStringLiteral("networksOff")).toArray().isEmpty());
    lib->setFolderNet({share + QStringLiteral("/sub")}, Net::Gnutella, false);
    const QJsonObject bOff = env.api("GET", "/api/v1/shared/published/file?path=" + enc(share + QStringLiteral("/sub/b.bin"))).json();
    QCOMPARE(bOff.value(QStringLiteral("networksOff")).toArray(), QJsonArray{QStringLiteral("Gnutella")});
    const QJsonObject bg = network(bOff.value(QStringLiteral("networks")).toArray(), QStringLiteral("Gnutella"));
    QCOMPARE(bg.value(QStringLiteral("state")).toString(), QStringLiteral("off"));
    QCOMPARE(bg.value(QStringLiteral("reason")).toString(), QStringLiteral("folderNetworkOff"));
    QCOMPARE(bg.value(QStringLiteral("args")).toArray(), QJsonArray{share + QStringLiteral("/sub")});
    lib->setFolderNet({share + QStringLiteral("/sub")}, Net::ED2K, false);
    const QJsonObject subOff = env.api("GET", "/api/v1/shared/published?folder=" + enc(share + QStringLiteral("/sub"))).json();
    QCOMPARE(subOff.value(QStringLiteral("networksOff")).toArray(),
             (QJsonArray{QStringLiteral("eD2k"), QStringLiteral("Kad"), QStringLiteral("Gnutella")}));
    const QJsonObject topNow = env.api("GET", "/api/v1/shared/published?folder=" + enc(share)).json();
    QVERIFY(topNow.value(QStringLiteral("networksOff")).toArray().isEmpty());
    QCOMPARE(env.api("GET", "/api/v1/shared/published/file?path=" + enc(a1)).json().value(QStringLiteral("networksOff")).toArray(), QJsonArray());
    // not a shared file (it exists, or it does not, or it is relative): 404 not_shared
    for (const QString &p : {env.root + QStringLiteral("/profile/octomx.db"), QStringLiteral("/nonexistent/x.bin"), QStringLiteral("a1.bin")}) {
        const Reply r = env.api("GET", "/api/v1/shared/published/file?path=" + enc(p));
        QCOMPARE(r.status, 404);
        QCOMPARE(r.json().value(QStringLiteral("error")).toString(), QStringLiteral("not_shared"));
    }
    QCOMPARE(env.api("GET", "/api/v1/shared/published/file?ed2k=" + QByteArray(32, '0')).status, 404);
    // wrong queries, methods and calls
    QCOMPARE(env.api("GET", "/api/v1/shared/published/file").status, 400);
    QCOMPARE(env.api("GET", "/api/v1/shared/published/file?path=" + enc(a1) + "&ed2k=" + f.hashes.ed2k.toHex()).status, 400);
    QCOMPARE(env.api("GET", "/api/v1/shared/published/file?ed2k=1234").status, 400);
    QCOMPARE(env.api("GET", "/api/v1/shared/published/file?ed2k=" + QByteArray(32, 'z')).status, 400);
    const Reply post = env.api("POST", "/api/v1/shared/published", QJsonObject{{QStringLiteral("x"), 1}});
    QCOMPARE(post.status, 405);
    QCOMPARE(post.header("allow"), QByteArray("GET"));
    QCOMPARE(env.api("DELETE", "/api/v1/shared/published").status, 405);
    QCOMPARE(env.api("GET", "/api/v1/shared").status, 404);
    QCOMPARE(env.api("GET", "/api/v1/shared/files").status, 404);
    QCOMPARE(env.api("GET", "/api/v1/shared/published/file/x").status, 404);
    // the token is needed as for every call
    QCOMPARE(rawExchange(env.port, "GET /api/v1/shared/published HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(env.port)
                                       + "\r\nConnection: close\r\n\r\n").status, 401);
}

// [small-612] the first request after a quiet while answers a count made for it, not the one before the while (which
// only started a new count: the next request had it). Every file changes its state in between; the request waits
// for the new count (a few steps, then a few seconds at most) and gives it
void TstApiPublished::freshAfterAQuietWhile()
{
    StreamEnv env(QStringLiteral("published-fresh"));
    TestPlugin *gnut = env.addPlugin(Net::Gnutella, NetworkPlugin::CanServe);
    bool offerAll = false;
    gnut->offered = [&offerAll](const SharedFile &) { return offerAll; };
    env.configure = [](Settings *s) {
        s->setValue(keys::enabledKey(Net::Gnutella), true);
        s->setValue(keys::library::WatchFolders, false);
        s->setValue(keys::library::ShareUnlistedTypes, true);
    };
    const QString share = QDir::cleanPath(env.root + QStringLiteral("/share"));
    for (int i = 0; i < 3; ++i)
        write(share + QStringLiteral("/c%1.bin").arg(i), randomBytes(2000 + i, 10 + i));
    env.up();
    Library *lib = env.core->libraryImpl();
    lib->addFolder(share, true);
    QTRY_VERIFY_WITH_TIMEOUT(lib->fileCount() == 3 && !lib->isScanning(), 30000);
    auto inList = [](const QJsonObject &o) {
        return network(o.value(QStringLiteral("networks")).toArray(), QStringLiteral("Gnutella")).value(QStringLiteral("states")).toObject()
            .value(QStringLiteral("inOurList")).toInt(-1);
    };
    // the first request ever: counted for it
    const QJsonObject first = env.api("GET", "/api/v1/shared/published").json();
    QVERIFY(first.value(QStringLiteral("ready")).toBool());
    QCOMPARE(inList(first), 0);
    // a quiet while, in which every file comes into the list
    offerAll = true;
    QTest::qWait(PublishView::kFreshMs + 300);
    QElapsedTimer t;
    t.start();
    const QJsonObject after = env.api("GET", "/api/v1/shared/published").json();
    qInfo("the request after the quiet while took %lld ms", t.elapsed());
    QCOMPARE(inList(after), 3);
    QVERIFY(QDateTime::fromString(after.value(QStringLiteral("countedAt")).toString(), Qt::ISODate)
            > QDateTime::fromString(first.value(QStringLiteral("countedAt")).toString(), Qt::ISODate));
    // within the fresh time: the same count, at once
    t.restart();
    const QJsonObject again = env.api("GET", "/api/v1/shared/published").json();
    QCOMPARE(again.value(QStringLiteral("countedAt")), after.value(QStringLiteral("countedAt")));
    QVERIFY2(t.elapsed() < 1000, qPrintable(QString::number(t.elapsed())));
    // a folder below the shared one: the same
    offerAll = false;
    QTest::qWait(PublishView::kFreshMs + 300);
    QCOMPARE(inList(env.api("GET", "/api/v1/shared/published?folder=" + enc(share)).json()), 0);
}

// the count of every shared file runs (its list read on a worker thread, then steps) when the core goes
void TstApiPublished::coreGoesDuringCount()
{
    StreamEnv env(QStringLiteral("published-down"));
    env.configure = [](Settings *s) {
        s->setValue(keys::library::WatchFolders, false);
        s->setValue(keys::library::ShareUnlistedTypes, true);
    };
    const QString share = QDir::cleanPath(env.root + QStringLiteral("/share"));
    for (int i = 0; i < 300; ++i)
        write(share + QStringLiteral("/f%1.bin").arg(i), randomBytes(100 + i, i));
    for (int round = 0; round < 6; ++round) {
        env.addPlugin(Net::Gnutella, NetworkPlugin::CanServe);
        env.up();
        Library *lib = env.core->libraryImpl();
        if (round == 0)
            lib->addFolder(share, true);
        QTRY_VERIFY_WITH_TIMEOUT(lib->fileCount() == 300 && !lib->isScanning(), 60000);
        (void)lib->folderPublishInfo(QString());   // a count starts
        for (int k = 0; k < round; ++k)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
        env.down();   // RealCore: shutdown, then the library goes before the view
    }
}

QTEST_GUILESS_MAIN(TstApiPublished)
#include "tst_api_published.moc"
