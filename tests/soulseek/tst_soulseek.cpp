// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: two or three users (plugins) and a server on 127.0.0.1.
#include "soulseek_node.h"
#include "slsk_source.h"
#include "slsk_upload.h"

#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

using namespace slsktest;
namespace k = mx::keys;

namespace {
const QString kName = QStringLiteral("Big Buck Bunny 720p.mkv");

// The answers to one search
struct Hits {
    QList<mx::SearchHit> hits;
    bool done = false;
    quint32 id;
    Hits(Node &n, const QString &text, quint32 i = 1, bool background = false) : id(i)
    {
        c1 = QObject::connect(&n.plugin, &mx::NetworkPlugin::searchHits, [this](quint32 q, const QList<mx::SearchHit> &h) { if (q == id) hits << h; });
        c2 = QObject::connect(&n.plugin, &mx::NetworkPlugin::searchDone, [this](quint32 q) { if (q == id) done = true; });
        mx::SearchQuery q;
        q.id = id;
        q.text = text;
        q.background = background;
        n.plugin.search(q);
    }
    ~Hits() { QObject::disconnect(c1); QObject::disconnect(c2); }
    QMetaObject::Connection c1, c2;
};

mx::SearchSource source(const QString &user, const QString &path)
{
    mx::SearchSource s;
    s.net = s.user.net = mx::Net::Soulseek;
    s.user.id = s.user.name = user;
    s.extra.insert(QStringLiteral("path"), path);
    return s;
}
}

class TestSoulseek : public QObject {
    Q_OBJECT
private slots:
    void offUntilTheAccountIsEntered()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        a.settings.setValue(k::soulseek::UserName, QString());
        a.settings.setValue(k::soulseek::Password, QString());
        a.plugin.start();
        QTest::qWait(300);
        QCOMPARE(srv.logins.size(), 0);
        QCOMPARE(a.plugin.status().state, mx::ConnState::Disabled);
        QVERIFY(a.plugin.status().statusText.contains(QLatin1String("user name")));
        QCOMPARE(int(a.plugin.port()), 0);       // nothing listens either
        // typing the account logs nobody in (a half typed name would become an account)
        a.settings.setValue(k::soulseek::UserName, QStringLiteral("ali"));
        a.settings.setValue(k::soulseek::Password, QStringLiteral("pw"));
        a.settings.setValue(k::soulseek::UserName, QStringLiteral("alice"));
        QTest::qWait(500);
        QCOMPARE(srv.logins.size(), 0);
        QVERIFY(a.plugin.status().statusText.contains(QLatin1String("Log In")));
        // the Log In button: the account is confirmed, stop and start
        a.confirm();
        a.plugin.stop();
        a.plugin.start();
        QVERIFY(QTest::qWaitFor([&] { return a.plugin.loggedIn(); }, 5000));
        QCOMPARE(srv.accounts.value(QStringLiteral("alice")), QByteArray("pw"));
        QCOMPARE(srv.versions.last(), 177u);
        QCOMPARE(a.plugin.localUser().id, QStringLiteral("alice"));
        // a change while logged in logs out and waits
        a.settings.setValue(k::soulseek::Password, QStringLiteral("pw2"));
        QTest::qWait(500);
        QVERIFY(!a.plugin.loggedIn());
        QCOMPARE(srv.logins.size(), 1);
    }

    void refusedLoginIsNotRepeated()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        srv.accounts.insert(QStringLiteral("alice"), "other");
        Node a(QStringLiteral("alice"), srv);
        a.plugin.start();
        QVERIFY(QTest::qWaitFor([&] { return a.plugin.status().state == mx::ConnState::Error; }, 5000));
        QVERIFY2(a.plugin.status().statusText.contains(QLatin1String("Wrong password")), qPrintable(a.plugin.status().statusText));
        QVERIFY(!a.plugin.status().statusText.contains(QLatin1String("pass-one")));
        QTest::qWait(1500);
        QCOMPARE(srv.logins.size(), 1);
        // a full server is asked again, later and later
        Node b(QStringLiteral("bob"), srv);
        srv.refuse = "SVRFULL";
        b.plugin.start();
        QVERIFY(QTest::qWaitFor([&] { return srv.logins.count(QStringLiteral("bob")) == 1; }, 5000));
        QTRY_COMPARE_WITH_TIMEOUT(b.plugin.status().state, mx::ConnState::Connecting, 3000);
        srv.refuse.clear();
        QTest::qWait(1000);
        QCOMPARE(srv.logins.count(QStringLiteral("bob")), 1);   // not at once
        QVERIFY(QTest::qWaitFor([&] { return b.plugin.loggedIn(); }, 20000));
    }

    // the same name elsewhere wins; we do not log in again by ourselves
    void noFightOverTheName()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), a2(QStringLiteral("alice"), srv);
        QVERIFY(a.up());
        QVERIFY(a2.up());
        QVERIFY(QTest::qWaitFor([&] { return !a.plugin.loggedIn(); }, 5000));
        QTest::qWait(2000);
        QCOMPARE(srv.logins.size(), 2);
        QVERIFY(a2.plugin.loggedIn());
        QVERIFY(a.plugin.status().statusText.contains(QLatin1String("somewhere else")));
        a.plugin.connectServer(QString());      // the user wants it here
        QVERIFY(QTest::qWaitFor([&] { return a.plugin.loggedIn() && !a2.plugin.loggedIn(); }, 5000));
    }

    // two programs with one name that push each other out, and the message about it gets lost: every login
    // works and ends at once. The pauses must grow, or it goes on for ever
    void noFightWithoutTheMessageEither()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        srv.kickSilently = true;
        Node a(QStringLiteral("alice"), srv);
        a.plugin.timing.reconnectBaseMs = 200;
        a.plugin.start();
        QTest::qWait(6000);
        QVERIFY2(srv.logins.size() >= 2 && srv.logins.size() <= 6, qPrintable(QStringLiteral("%1 logins in 6 s").arg(srv.logins.size())));
    }

    void reconnectsAfterALoss()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        QVERIFY(a.up());
        srv.users[QStringLiteral("alice")].sock->abort();
        QVERIFY(QTest::qWaitFor([&] { return !a.plugin.loggedIn(); }, 5000));
        QVERIFY(QTest::qWaitFor([&] { return a.plugin.loggedIn(); }, 10000));
        QCOMPARE(srv.logins.size(), 2);
    }

    void serverSetting()
    {
        FakeServer one, two;
        QVERIFY(one.start() && two.start());
        Node a(QStringLiteral("alice"), one);
        QVERIFY(a.up());
        a.settings.setValue(k::soulseek::Server, two.address());
        QTest::qWait(1500);
        QVERIFY(!a.plugin.loggedIn());
        QCOMPARE(two.logins.size(), 0);   // another server does not get the password by itself
        a.confirm();
        a.plugin.stop();
        a.plugin.start();
        QVERIFY(QTest::qWaitFor([&] { return two.users.contains(QStringLiteral("alice")); }, 8000));
        QCOMPARE(one.logins.size(), 1);
    }

    void portAndObfuscationSettings()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        QTcpServer probe;   // a free pair of ports
        int port = 0;
        for (int i = 0; i < 50 && !port; ++i) {
            QTcpServer p1, p2;
            if (p1.listen(QHostAddress::AnyIPv4, 0) && p1.serverPort() < 65000 && p2.listen(QHostAddress::AnyIPv4, quint16(p1.serverPort() + 1))) port = p1.serverPort();
        }
        QVERIFY(port);
        Node a(QStringLiteral("alice"), srv);
        a.settings.setValue(k::soulseek::Port, port);
        QVERIFY(a.up());
        QTRY_COMPARE(int(srv.users[QStringLiteral("alice")].port), port);
        QCOMPARE(int(srv.users[QStringLiteral("alice")].obfPort), 0);
        a.settings.setValue(k::soulseek::Obfuscation, true);
        QTRY_COMPARE(int(srv.users[QStringLiteral("alice")].obfPort), port + 1);
        QCOMPARE(int(srv.users[QStringLiteral("alice")].obfType), 1);
        // the port the router opened is the one others are told
        mx::PortMapping m;
        m.net = mx::Net::Soulseek;
        m.proto = QStringLiteral("TCP");
        m.internalPort = port;
        m.externalPort = 40123;
        m.result = mx::PortMapping::Mapped;
        a.plugin.portMappingChanged(m);
        QTRY_COMPARE(int(srv.users[QStringLiteral("alice")].port), 40123);
        QCOMPARE(a.plugin.diagnostics().bindings.size(), 2);
    }

    void searchAndDownload_data()
    {
        QTest::addColumn<bool>("bobHidden");
        QTest::addColumn<bool>("aliceHidden");
        QTest::addColumn<bool>("obfuscated");
        QTest::newRow("direct") << false << false << false;
        QTest::newRow("the uploader cannot be reached") << true << false << false;
        QTest::newRow("the downloader cannot be reached") << false << true << false;
        QTest::newRow("obfuscated") << false << false << true;
    }
    void searchAndDownload()
    {
        QFETCH(bool, bobHidden);
        QFETCH(bool, aliceHidden);
        QFETCH(bool, obfuscated);
        FakeServer srv;
        QVERIFY(srv.start());
        srv.onlyObfuscatedPorts = obfuscated;
        if (bobHidden) srv.unreachable << QStringLiteral("bob");
        if (aliceHidden) srv.unreachable << QStringLiteral("alice");
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        for (Node *n : {&a, &b}) n->settings.setValue(k::soulseek::Obfuscation, obfuscated);
        const QByteArray data = gnuttest::makeTestData(3000000, 7);
        QVERIFY(!b.addFile(QStringLiteral("Films/") + kName, data).isEmpty());
        b.share();
        QVERIFY(a.up() && b.up());
        QTRY_COMPARE(srv.users[QStringLiteral("bob")].files, 1u);   // honest counts
        QCOMPARE(srv.users[QStringLiteral("bob")].folders, 1u);

        Hits s(a, QStringLiteral("big buck bunny"));
        QVERIFY(QTest::qWaitFor([&] { return !s.hits.isEmpty(); }, 8000));
        const mx::SearchHit h = s.hits.first();
        QCOMPARE(h.fileName, kName);
        QCOMPARE(h.size, qint64(data.size()));
        QCOMPARE(h.path, QStringLiteral("OctoMX\\Films\\") + kName);
        QVERIFY(h.hashes.isEmpty());
        QCOMPARE(h.sources.size(), 1);
        QCOMPARE(h.sources.first().user.id, QStringLiteral("bob"));
        QCOMPARE(h.sources.first().freeSlots, 1);
        QVERIFY(QTest::qWaitFor([&] { return s.done; }, 8000));

        QSignalSpy ended(&b.plugin, &mx::NetworkPlugin::uploadFinished);
        QList<mx::TransferInfo> rows;
        connect(&b.plugin, &mx::NetworkPlugin::uploadChanged, this, [&](const mx::TransferInfo &t) { rows << t; });
        gnuttest::MemDownloader d(data.size());
        mx::RangeSource *src = a.plugin.openSource(QStringLiteral("d1"), h.hashes, h.size, h.sources.first());
        QVERIFY(src);
        QVERIFY(src->forwardOnly());
        d.addSource(src);   // opens it
        QVERIFY(QTest::qWaitFor([&] { return d.done(); }, 20000));
        QCOMPARE(d.bytes(), data);
        QVERIFY(QTest::qWaitFor([&] { return ended.size() == 1; }, 8000));   // the downloader closed: finished
        QCOMPARE(rows.last().state, mx::TransferState::Completed);
        QCOMPARE(rows.last().done, qint64(data.size()));
        QCOMPARE(rows.last().peer.id, QStringLiteral("alice"));
        QCOMPARE(rows.last().name, kName);
        QTRY_COMPARE(srv.count(QStringLiteral("bob"), srv::SendUploadSpeed), 1);
        src->close();
        delete src;
        QCOMPARE(a.plugin.diagnostics().tcpIn == mx::Reach::Yes, !aliceHidden);
    }

    void resumesFromAnOffset()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const QByteArray data = gnuttest::makeTestData(2000000, 8);
        b.addFile(QStringLiteral("Films/") + kName, data);
        b.share();
        QVERIFY(a.up() && b.up());
        gnuttest::MemDownloader d(data.size(), 1500000);
        mx::RangeSource *src = a.plugin.openSource(QStringLiteral("d1"), {}, data.size(), source(QStringLiteral("bob"), QStringLiteral("OctoMX\\Films\\") + kName));
        d.addSource(src);   // opens it
        QVERIFY(QTest::qWaitFor([&] { return d.done(); }, 20000));
        QCOMPARE(d.bytes(), data.mid(1500000));
        QCOMPARE(d.received(), qint64(500000));
        QVERIFY(b.library.bytesRead() <= 500000);   // nothing before the offset was sent
        delete src;
    }

    // one slot: the second file waits and its place is told
    void queuePositions()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv), c(QStringLiteral("carol"), srv);
        b.settings.setValue(k::transfers::MaxUploads, 0);   // nobody is served yet
        const QByteArray data = gnuttest::makeTestData(400000, 9);
        b.addFile(QStringLiteral("x/one.iso"), data);
        b.addFile(QStringLiteral("x/two.iso"), gnuttest::makeTestData(400000, 10));
        b.share();
        QVERIFY(a.up() && b.up() && c.up());
        QStringList ids;
        connect(&b.plugin, &mx::NetworkPlugin::uploadChanged, this, [&](const mx::TransferInfo &t) { if (!ids.contains(t.id)) ids << t.id; });
        mx::RangeSource *first = c.plugin.openSource(QStringLiteral("d1"), {}, 400000, source(QStringLiteral("bob"), QStringLiteral("OctoMX\\x\\one.iso")));
        first->open();
        QTRY_VERIFY(b.plugin.uploads()->queued() == 1);
        mx::RangeSource *second = a.plugin.openSource(QStringLiteral("d2"), {}, 400000, source(QStringLiteral("bob"), QStringLiteral("OctoMX\\x\\one.iso")));
        second->open();
        QTRY_COMPARE_WITH_TIMEOUT(second->stateText(), QStringLiteral("Remotely Queued (2)"), 8000);
        QCOMPARE(second->state(), mx::RangeSource::Queued);
        QCOMPARE(second->descriptor().extra.value(QStringLiteral("queueRank")).toInt(), 2);
        QTRY_COMPARE(ids.size(), 2);
        // a higher priority comes first; "Start Transfer" needs no free slot
        QVERIFY(b.plugin.setUploadPriority(ids.at(1), 1));
        QTRY_COMPARE_WITH_TIMEOUT(second->stateText(), QStringLiteral("Remotely Queued (1)"), 8000);
        gnuttest::MemDownloader d(400000);
        d.addSource(second);
        QVERIFY(b.plugin.startUploadNow(ids.at(1)));
        QVERIFY(QTest::qWaitFor([&] { return d.done(); }, 15000));
        QCOMPARE(d.bytes(), data);
        // a cancelled one is told
        b.plugin.cancelUpload(ids.at(0));
        QTRY_COMPARE_WITH_TIMEOUT(first->state(), mx::RangeSource::Failed, 5000);
        QVERIFY(first->stateText().contains(QLatin1String("Cancelled")));
        delete first;
        delete second;
    }

    // two connections are made at the same time, the direct one and the one back, and one of them ends: the
    // other one is still the user's
    void oneOfTwoConnectionsEnds()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node b(QStringLiteral("bob"), srv);
        b.settings.setValue(k::transfers::MaxUploads, 0);
        b.addFile(QStringLiteral("x/one.iso"), gnuttest::makeTestData(1000, 9));
        b.share();
        QVERIFY(b.up());
        QTcpServer his;
        QVERIFY(his.listen(QHostAddress::LocalHost, 0));
        FakeServer::User eve;
        eve.port = his.serverPort();
        srv.users.insert(QStringLiteral("eve"), eve);
        QTcpSocket one, two;
        for (QTcpSocket *s : {&one, &two}) {
            s->connectToHost(QHostAddress::LocalHost, b.plugin.port());
            QVERIFY(s->waitForConnected(3000));
            s->write(frame8(1, Writer().str(QStringLiteral("eve")).str(QStringLiteral("P")).u32(0).d)
                     + frame32(peer::QueueUpload, Writer().str(QStringLiteral("OctoMX\\x\\one.iso")).d));
            QTest::qWait(400);
        }
        QTRY_COMPARE(b.plugin.uploads()->queued(), 1);
        QVERIFY(b.plugin.existingPeer(QStringLiteral("eve")));
        two.disconnectFromHost();
        QTest::qWait(400);
        QVERIFY2(b.plugin.existingPeer(QStringLiteral("eve")), "the connection that is left was forgotten");
        // and cancelling tells him also when no connection is left
        one.disconnectFromHost();
        QTRY_VERIFY(!b.plugin.existingPeer(QStringLiteral("eve")));
        QString id;
        for (const mx::TransferInfo &t : b.plugin.uploads()->rows()) id = t.id;
        b.plugin.cancelUpload(id);
        QVERIFY(QTest::qWaitFor([&] { return his.hasPendingConnections(); }, 5000));
        QTcpSocket *in = his.nextPendingConnection();
        QByteArray all;
        QVERIFY(QTest::qWaitFor([&] { all += in->readAll(); return all.contains("Cancelled"); }, 3000));
    }

    void onlySharedFiles()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const QString real = b.addFile(QStringLiteral("x/one.iso"), gnuttest::makeTestData(1000, 9));
        b.share();
        QVERIFY(a.up() && b.up());
        for (const QString &p : {real, QStringLiteral("OctoMX\\x\\..\\x\\one.iso"), QStringLiteral("OctoMX\\x\\two.iso")}) {
            mx::RangeSource *s = a.plugin.openSource(QStringLiteral("d1"), {}, 1000, source(QStringLiteral("bob"), p));
            s->open();
            QTRY_COMPARE_WITH_TIMEOUT(s->state(), mx::RangeSource::Failed, 8000);
            delete s;
        }
        QCOMPARE(b.library.bytesRead(), qint64(0));
        // an ignored user gets nothing, not even an answer to a search
        mx::UserRef u;
        u.net = mx::Net::Soulseek;
        u.id = u.name = QStringLiteral("alice");
        b.plugin.setIgnored({u});
        Hits h(a, QStringLiteral("one iso"));
        QVERIFY(QTest::qWaitFor([&] { return h.done; }, 8000));
        QVERIFY(h.hits.isEmpty());
    }

    void browseWhoisAndMessages()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        for (int i = 0; i < 40; ++i) b.addFile(QStringLiteral("f%1/file %2.txt").arg(i % 4).arg(i), QByteArray(i + 1, 'x'));
        b.share();
        QVERIFY(a.up() && b.up());
        mx::UserRef bob;
        bob.net = mx::Net::Soulseek;
        bob.id = bob.name = QStringLiteral("bob");
        QList<mx::BrowseEntry> got;
        bool end = false;
        connect(&a.plugin, &mx::NetworkPlugin::browseResults, this, [&](quint32 id, const mx::UserRef &, const QList<mx::BrowseEntry> &l, bool fin) {
            if (id == 5) { got << l; end = fin; }
        });
        a.plugin.browse(5, bob);
        QVERIFY(QTest::qWaitFor([&] { return end; }, 8000));
        QCOMPARE(got.size(), 40);
        for (const mx::BrowseEntry &e : std::as_const(got)) QVERIFY2(e.path.startsWith(QLatin1String("OctoMX\\f")), qPrintable(e.path));
        // what the browse window downloads
        mx::SearchSource s;
        s.net = mx::Net::Soulseek;
        s.user = bob;
        s.extra.insert(QStringLiteral("path"), got.last().path);
        gnuttest::MemDownloader d(got.last().size);
        mx::RangeSource *src = a.plugin.openSource(QStringLiteral("d"), {}, got.last().size, s);
        d.addSource(src);   // opens it
        QVERIFY(QTest::qWaitFor([&] { return d.done(); }, 15000));
        delete src;
        // "nobody may browse": an empty list
        b.settings.setValue(k::messages::AllowBrowse, QStringLiteral("nobody"));
        got.clear();
        end = false;
        a.plugin.browse(5, bob);
        QVERIFY(QTest::qWaitFor([&] { return end; }, 8000));
        QCOMPARE(got.size(), 0);

        QVariantMap info;
        connect(&a.plugin, &mx::NetworkPlugin::whoisResult, this, [&](const mx::UserRef &, const QVariantMap &m) { info = m; });
        a.plugin.whois(bob);
        QVERIFY(QTest::qWaitFor([&] { return !info.isEmpty(); }, 8000));
        QCOMPARE(info.value(QStringLiteral("files")).toInt(), 40);
        QVERIFY(info.value(QStringLiteral("online")).toBool() && !info.contains(QStringLiteral("error")));
        info.clear();
        bob.id = bob.name = QStringLiteral("nobody");
        a.plugin.whois(bob);
        QVERIFY(QTest::qWaitFor([&] { return !info.isEmpty(); }, 8000));
        QVERIFY(info.value(QStringLiteral("error")).toString().contains(QLatin1String("offline")));

        QList<mx::ChatMessage> msgs;
        connect(qobject_cast<mx::ChatEvents *>(b.plugin.chatEvents()), &mx::ChatEvents::messageReceived, this, [&](const mx::ChatMessage &m) { msgs << m; });
        bob.id = QStringLiteral("bob");
        a.plugin.sendPrivateMessage(bob, QStringLiteral("hello böb"));
        QVERIFY(QTest::qWaitFor([&] { return !msgs.isEmpty(); }, 5000));
        QCOMPARE(msgs.first().text, QStringLiteral("hello böb"));
        QCOMPARE(msgs.first().from.id, QStringLiteral("alice"));
        QTRY_COMPARE(srv.acked.size(), 1);
    }

    void searchesArePaced()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        a.plugin.pace.burst = 3;
        a.plugin.pace.everyMs = 2000;
        QVERIFY(a.up());
        std::vector<std::unique_ptr<Hits>> h;
        for (quint32 i = 1; i <= 5; ++i) h.push_back(std::make_unique<Hits>(a, QStringLiteral("ubuntu %1").arg(i), i));
        QTest::qWait(500);
        QCOMPARE(srv.searches.size(), 3);
        QVERIFY(QTest::qWaitFor([&] { return srv.searches.size() == 5; }, 9000));
        QCOMPARE(srv.searches.last(), QStringLiteral("ubuntu 5"));   // in order
        // the program's own searches: one per interval of the server, as a wish, the others end at once
        Hits w1(a, QStringLiteral("debian netinst"), 21, true), w2(a, QStringLiteral("debian live"), 22, true);
        QVERIFY(QTest::qWaitFor([&] { return w2.done; }, 1000));
        QVERIFY(!w1.done);
        QTRY_COMPARE(srv.wishes.size(), 1);
        QCOMPARE(srv.searches.size(), 5);
        // not logged in: done at once
        a.plugin.stop();
        Hits off(a, QStringLiteral("ubuntu"), 30);
        QVERIFY(QTest::qWaitFor([&] { return off.done; }, 1000));
    }

    // as a leaf of the distributed network: a parent is chosen among those the server names, its
    // searches are answered; no children
    void distributedSearch()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        b.addFile(QStringLiteral("iso/ubuntu desktop.iso"), gnuttest::makeTestData(5000, 1));
        QVERIFY(a.up() && b.up());
        QTRY_COMPARE(srv.users[QStringLiteral("bob")].acceptChildren, 0);
        QCOMPARE(srv.users[QStringLiteral("bob")].noParent, -1);    // nothing shared: no searches wanted
        b.share();
        QTRY_COMPARE(srv.users[QStringLiteral("bob")].noParent, 1);
        QTcpServer parent;
        QVERIFY(parent.listen(QHostAddress::LocalHost, 0));
        srv.send(QStringLiteral("bob"), srv::PossibleParents, Writer().u32(1).str(QStringLiteral("carol")).u32(0x7f000001).u32(parent.serverPort()).d);
        QVERIFY(QTest::qWaitFor([&] { return parent.hasPendingConnections(); }, 5000));
        QTcpSocket *s = parent.nextPendingConnection();
        QTRY_VERIFY(s->bytesAvailable() > 8);
        // the answer goes to the user who searched, with the token of that search
        srv.relaySearches = false;
        Hits h(a, QStringLiteral("ubuntu iso"));
        QTRY_COMPARE(srv.searches.size(), 1);
        // [res-1] the "spm" figure: the searches bob answered with his files, not the ones the parent passed on
        int answered = 0;
        connect(&b.plugin, &mx::NetworkPlugin::incomingSearches, this, [&answered](int n) { answered += n; });
        s->write(frame8(dist::BranchLevel, Writer().u32(0).d));
        for (quint32 i = 0; i < 30; ++i)
            s->write(frame8(dist::Search, Writer().u32(49).str(QStringLiteral("dave")).u32(1000 + i)
                                              .str(QStringLiteral("nothing like this %1").arg(i)).d));
        s->write(frame8(dist::Search, Writer().u32(49).str(QStringLiteral("alice")).u32(srv.lastToken).str(QStringLiteral("ubuntu iso")).d));
        QVERIFY(QTest::qWaitFor([&] { return !h.hits.isEmpty(); }, 5000));
        QVERIFY(!h.hits.isEmpty());
        QCOMPARE(h.hits.first().fileName, QStringLiteral("ubuntu desktop.iso"));
        QTest::qWait(1200);   // the plugin reports its count once a second
        QCOMPARE(answered, 1);
        QCOMPARE(srv.users[QStringLiteral("bob")].noParent, 0);
        s->disconnectFromHost();
        QTRY_COMPARE(srv.users[QStringLiteral("bob")].noParent, 1);   // looks for another one
        delete s;
    }

    // strangers on our port: nothing they send stays, nothing is answered
    void strangersOnThePort()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv);
        a.settings.setValue(k::soulseek::Obfuscation, true);
        QVERIFY(a.up());
        QRandomGenerator g(99);
        for (int i = 0; i < 60; ++i) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, i % 2 ? a.plugin.port() : a.plugin.obfuscatedPort());
            QVERIFY(s.waitForConnected(3000));
            QByteArray d;
            if (i % 3 == 0) d = "GET / HTTP/1.0\r\n\r\n";
            else if (i % 3 == 1) d = frame8(1, Writer().str(QStringLiteral("eve")).str(QStringLiteral("P")).u32(0).d) + frame32(peer::SharesResponse, QByteArray(2000, 'x'));
            else for (int n = 0; n < 300; ++n) d += char(g.generate());
            s.write(d);
            s.flush();
            QTest::qWait(5);
        }
        QVERIFY(QTest::qWaitFor([&] { return a.plugin.linkCount() <= 1; }, 15000));
        QVERIFY(a.plugin.loggedIn());
        // our own name, and a file connection nobody waits for
        for (const char *type : {"P", "F"}) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, a.plugin.port());
            QVERIFY(s.waitForConnected(3000));
            s.write(frame8(1, Writer().str(QString::fromLatin1(*type == 'P' ? "alice" : "eve")).str(QByteArray(type)).u32(0).d) + Writer().u32(5).d);
            QVERIFY(QTest::qWaitFor([&] { return s.state() == QAbstractSocket::UnconnectedState; }, 5000));
        }
    }
};

QTEST_GUILESS_MAIN(TestSoulseek)
#include "tst_soulseek.moc"
