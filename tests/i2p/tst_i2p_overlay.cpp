// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] The OctoMX network over I2P: real plugins on a fake SAM bridge, and a record of every address
// the process connects or sends to.
#include "ovl_test_support.h"
#include "fake_sam.h"
#include "net_record.h"

#include "i2p_node.h"
#include "mx/i2p.h"

#include <QtNetwork/QTcpSocket>

using namespace mx::ovl;
using namespace ovltest;
using i2ptest::FakeSam;

namespace {
struct I2pUser {
    std::unique_ptr<mx::I2p> i2p;
    std::unique_ptr<Instance> i;
    I2pUser(const QString &name, FakeSam *sam, const QString &mode, bool trackers = false)
    {
        i = std::make_unique<Instance>(name, QString(), 0, [&](mx::PluginContext &ctx, mx::SimpleSettings &s) {
            s.setValue(QString(mx::keys::i2p::Enabled), sam != nullptr);
            if (sam) s.setValue(QString(mx::keys::i2p::OwnRouter), sam->address());
            s.setValue(QString(mx::keys::i2p::Trackers), sam && trackers ? QStringList{sam->tracker()} : QStringList());
            s.setValue(QString(mx::keys::i2p::OverlayMode), mode);
            s.setValue(QString(mx::keys::i2p::OverlayTrackers), trackers);
            i2p = std::make_unique<mx::I2p>(&s, ctx.profileDir);
            i2p->setActive(true);
            ctx.i2p = i2p.get();
        });
        OverlayPlugin::TestOptions o;
        o.dht = trackers;   // over I2P: the trackers
        o.mdns = o.pex = o.reconnect = false;
        o.listenPort = 0;
        i->plugin->setTestOptions(o);
        OverlayTimings t;
        t.identityGapMaxMs = 0;
        i->plugin->setTimings(t);
    }
    ~I2pUser() { i.reset(); }
    Instance *operator->() const { return i.get(); }
    OverlayPlugin *p() const { return i->plugin; }
};
bool got(const QSignalSpy &spy, const QString &text)
{
    for (const auto &a : spy)
        if (a.first().value<mx::ChatMessage>().text == text) return true;
    return false;
}
} // namespace

class TstI2pOverlay : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }

    // [iss-10] issue #38: the tunnels of Settings, I2P reach the SAM session of the OctoMX network. By default what it
    // always asked for (3 tunnels each way, and 3 hops: i2pd's default, now said); a change opens the session again
    // with the new values; what is out of range is taken as the nearest value i2pd and libtorrent accept
    void tunnelOptions()
    {
        FakeSam sam;
        I2pUser a(QStringLiteral("Alice"), &sam, QStringLiteral("only"));
        a.i2p->setTunnelDelay(10);
        a.p()->start();
        QVERIFY2(waitFor([&] { return !sam.creates().isEmpty(); }, 20000), "no session");
        using Opts = QMap<QByteArray, QByteArray>;
        const Opts defaults{{"inbound.length", "3"}, {"outbound.length", "3"}, {"inbound.quantity", "3"}, {"outbound.quantity", "3"}};
        QCOMPARE(FakeSam::tunnelOptions(sam.creates().first()), defaults);
        QVERIFY(waitFor([&] { return sam.sessionCount() == 1; }, 10000));

        a->settings.setValue(QString(mx::keys::i2p::InboundLength), 1);
        a->settings.setValue(QString(mx::keys::i2p::OutboundLength), 0);
        a->settings.setValue(QString(mx::keys::i2p::InboundQuantity), 5);
        a->settings.setValue(QString(mx::keys::i2p::OutboundQuantity), 16);
        QVERIFY2(waitFor([&] { return sam.creates().size() == 2; }, 20000), "the session did not open again");
        QCOMPARE(FakeSam::tunnelOptions(sam.creates().at(1)),
                 Opts({{"inbound.length", "1"}, {"outbound.length", "0"}, {"inbound.quantity", "5"}, {"outbound.quantity", "16"}}));
        QVERIFY(waitFor([&] { return sam.sessionCount() == 1; }, 10000));   // the old one is closed
        QTest::qWait(300);
        QCOMPARE(sam.creates().size(), 2);   // the four changes: one new session

        a->settings.setValue(QString(mx::keys::i2p::InboundLength), 12);
        a->settings.setValue(QString(mx::keys::i2p::OutboundQuantity), 0);
        QVERIFY(waitFor([&] { return sam.creates().size() == 3; }, 20000));
        const Opts clamped = FakeSam::tunnelOptions(sam.creates().at(2));
        QCOMPARE(clamped.value("inbound.length"), QByteArray("7"));
        QCOMPARE(clamped.value("outbound.quantity"), QByteArray("1"));
    }

    // two users who are only there over I2P find each other through a tracker inside it, talk in a room
    // and privately, search and browse; the process talks to the bridge and to nothing else
    void onlyOverI2p()
    {
        FakeSam sam;
        netrecord::clear();
        I2pUser a(QStringLiteral("Alice"), &sam, QStringLiteral("only"), true), b(QStringLiteral("Bob"), &sam, QStringLiteral("only"), true);
        b->library.addGenerated(b->profile, QStringLiteral("big buck bunny.avi"), 200000, 5);
        b->settings.setValue(QString(mx::keys::i2p::HiddenName), QStringLiteral("Shadow"));
        a.p()->start();
        b.p()->start();
        a.p()->setSharedFiles(a->library.files);
        b.p()->setSharedFiles(b->library.files);
        QVERIFY(qobject_cast<I2pNode *>(a.p()->node()));
        // the tracker is asked every 10 minutes while alone: the second one to ask hears of the first
        QVERIFY2(waitFor([&] { return a.p()->connectedUsers() == 1 && b.p()->connectedUsers() == 1; }, 40000), "did not find each other");
        QVERIFY2(a->me().name.startsWith(QLatin1String("Guest_")), qPrintable(a->me().name));
        QVERIFY2(b->me().name.startsWith(QLatin1String("Shadow_")), qPrintable(b->me().name));
        QVERIFY(a.p()->openUser().name.startsWith(QLatin1String("Alice_")));
        QVERIFY(a.p()->openUser().id != a->me().id);

        QSignalSpy rx(b->events, &mx::ChatEvents::messageReceived);
        a->chat->joinRoom(QStringLiteral("Lobby"));
        b->chat->joinRoom(QStringLiteral("Lobby"));
        QVERIFY(waitFor([&] { return a->chat->roomUsers(QStringLiteral("lobby")).size() == 2; }, 15000));
        a->chat->sendRoomMessage(QStringLiteral("lobby"), QStringLiteral("hello room"), mx::ChatKind::Message);
        a->chat->sendPrivateMessage(b->me(), QStringLiteral("hello you"));
        QVERIFY(waitFor([&] { return got(rx, QStringLiteral("hello room")) && got(rx, QStringLiteral("hello you")); }, 15000));

        // [maps-1] the I2P tab lists the other one as a contact, by an address inside I2P
        QList<mx::MapNode> contacts;
        for (const mx::MapNode &n : a.i2p->networkMap().nodes)
            if (n.kind == mx::i2pmap::Contact) contacts << n;
        QCOMPARE(contacts.size(), 1);
        QCOMPARE(contacts.first().address, b.p()->node()->i2pAddress());
        QVERIFY(contacts.first().since > 0);

        // chat only: no files, and nobody is asked for any
        QCOMPARE(a.p()->capabilities(), int(mx::NetworkPlugin::CanChat));
        QSignalSpy no(a.p(), &mx::NetworkPlugin::browseFailed);
        a.p()->browse(1, b->me());
        QVERIFY(waitFor([&] { return !no.isEmpty(); }, 5000));

        // addresses somebody tells are not followed unless they are I2P ones
        a.p()->connectPeer(QStringLiteral("198.51.100.7:6699"));
        a.p()->addServer(QStringLiteral("198.51.100.8:6699"), QString());
        QTest::qWait(1500);
#ifdef MX_NET_RECORD
        const QStringList other = netrecord::except({sam.port()});
        QVERIFY2(other.isEmpty(), qPrintable(QStringLiteral("also talked to: ") + other.join(QStringLiteral(", "))));
        QVERIFY(netrecord::all().contains(sam.address()));
#endif
        QCOMPARE(a.p()->status().listenPort, 0);
        QVERIFY(a.p()->diagnostics().bindings.isEmpty());
    }

    // the trackers are asked only when the user allows it (i2p/overlayTrackers, off by default)
    void trackersOnlyWhenAllowed()
    {
        QVERIFY(!mx::findSetting(QString(mx::keys::i2p::OverlayTrackers))->defaultValue.toBool());
        FakeSam sam;
        I2pUser a(QStringLiteral("Alice"), &sam, QStringLiteral("only"), true);
        a->settings.setValue(QString(mx::keys::i2p::OverlayTrackers), false);
        a.p()->start();
        QVERIFY(waitFor([&] { return !a.p()->node()->i2pAddress().isEmpty(); }, 15000));
        QTest::qWait(3000);
        QCOMPARE(sam.announces().size(), 0);
    }

    // no I2P: the network waits and says so
    void onlyWaits()
    {
        netrecord::clear();
        I2pUser a(QStringLiteral("Alice"), nullptr, QStringLiteral("only"), true);
        a.p()->start();
        QTest::qWait(2500);
        QVERIFY2(a.p()->status().statusText.startsWith(QLatin1String("Waiting for I2P")), qPrintable(a.p()->status().statusText));
#ifdef MX_NET_RECORD
        QVERIFY2(netrecord::all().isEmpty(), qPrintable(netrecord::all().join(QStringLiteral(", "))));
#endif
    }

    // a hidden user and an open one meet through somebody who is "also over I2P"
    void alsoConnectsBothSides()
    {
        FakeSam sam;
        I2pUser hidden(QStringLiteral("Hidden"), &sam, QStringLiteral("only")), both(QStringLiteral("Both"), &sam, QStringLiteral("also")),
            open(QStringLiteral("Open"), nullptr, QStringLiteral("off"));
        hidden.p()->start();
        both.p()->start();
        open.p()->start();
        QVERIFY(link(*open.i, *both.i));
        QVERIFY(waitFor([&] { return !both.p()->node()->i2pAddress().isEmpty() && !hidden.p()->node()->i2pAddress().isEmpty(); }, 15000));
        // [i2p-3] the hidden user comes after the others announced themselves (their first presence goes 1 s after the
        // first link, the next one a minute later): it sees them at once all the same, from the presences "both" holds
        QVERIFY(waitFor([&] { return both.p()->isUserOnline(open->me()) && open.p()->isUserOnline(both->me()); }, 15000));
        QTest::qWait(2500);
        hidden.p()->connectPeer(both.p()->node()->i2pAddress());
        QVERIFY(waitFor([&] { return hidden.p()->connectedUsers() == 1; }, 15000));
        QVERIFY2(waitFor([&] { return hidden.p()->isUserOnline(open->me()); }, 10000), "the open user's presence did not reach the hidden one");
        QVERIFY2(waitFor([&] { return open.p()->isUserOnline(hidden->me()); }, 10000), "the hidden user's presence did not reach the open one");
        QSignalSpy rx(open->events, &mx::ChatEvents::messageReceived), back(hidden->events, &mx::ChatEvents::messageReceived);
        hidden->chat->joinRoom(QStringLiteral("Lobby"));
        open->chat->joinRoom(QStringLiteral("Lobby"));
        QVERIFY(waitFor([&] { return open->chat->roomUsers(QStringLiteral("lobby")).size() == 2; }, 20000));
        hidden->chat->sendRoomMessage(QStringLiteral("lobby"), QStringLiteral("from inside"), mx::ChatKind::Message);
        open->chat->sendPrivateMessage(hidden->me(), QStringLiteral("to inside"));
        QVERIFY(waitFor([&] { return got(rx, QStringLiteral("from inside")) && got(back, QStringLiteral("to inside")); }, 20000));
    }

    // by hand, over the real I2P (MX_I2P_LIVE = a SAM bridge): two users, linked by address
    void live()
    {
        const QString sam = qEnvironmentVariable("MX_I2P_LIVE");
        if (sam.isEmpty()) QSKIP("MX_I2P_LIVE is not set");
        I2pUser a(QStringLiteral("Alice"), nullptr, QStringLiteral("only")), b(QStringLiteral("Bob"), nullptr, QStringLiteral("only"));
        QElapsedTimer t;
        t.start();
        for (I2pUser *u : {&a, &b}) {
            (*u)->settings.setValue(QString(mx::keys::i2p::OwnRouter), sam);
            (*u)->settings.setValue(QString(mx::keys::i2p::Enabled), true);
            u->p()->start();
        }
        QVERIFY(waitFor([&] { return !a.p()->node()->i2pAddress().isEmpty() && !b.p()->node()->i2pAddress().isEmpty(); }, 240000));
        a.p()->connectPeer(b.p()->node()->i2pAddress());
        QVERIFY(waitFor([&] { return a.p()->connectedUsers() == 1 && b.p()->connectedUsers() == 1; }, 400000));
        qInfo("linked after %lld s", t.elapsed() / 1000);
        QSignalSpy rx(b->events, &mx::ChatEvents::messageReceived);
        a->chat->sendPrivateMessage(b->me(), QStringLiteral("hello over I2P"));
        QVERIFY(waitFor([&] { return got(rx, QStringLiteral("hello over I2P")); }, 120000));
        qInfo("message delivered after %lld s", t.elapsed() / 1000);
        QTest::qWait(60000);   // quiet links stay
        QCOMPARE(a.p()->connectedUsers(), 1);
    }

    // the choice applies at once; each identity stays what it was
    // [i2p-4] a link this node opened is not dialled again while the other side's first frame is on its way. On a slow
    // computer the node's tick (each second) came in between: a second link, the first one replaced, a second hello,
    // and what was on its way on the first one lost (seen as TstI2pPrivacy::hiddenIdentityAnswersAlike on macOS)
    void dialsOnceWhileTheLinkOpens()
    {
        FakeSam sam;
        // the other side: a SAM session that takes a stream and says nothing on it
        QTcpSocket ctl, acc;
        auto ask = [](QTcpSocket &s, const QByteArray &line) {
            if (!line.isEmpty()) s.write(line);
            while (!s.canReadLine())
                if (!s.waitForReadyRead(5000)) return QByteArray();
            return s.readLine().trimmed();
        };
        for (QTcpSocket *s : {&ctl, &acc}) {
            s->connectToHost(QHostAddress::LocalHost, sam.port());
            QVERIFY(s->waitForConnected(5000));
            QVERIFY(ask(*s, "HELLO VERSION MIN=3.1 MAX=3.3\n").startsWith("HELLO REPLY RESULT=OK"));
        }
        const QByteArray created = ask(ctl, "SESSION CREATE STYLE=STREAM ID=quiet DESTINATION=TRANSIENT\n");
        const QByteArray dest = created.mid(created.indexOf("DESTINATION=") + 12);
        QVERIFY2(created.contains("RESULT=OK") && !dest.isEmpty(), created.constData());
        QVERIFY(ask(acc, "STREAM ACCEPT ID=quiet\n").contains("RESULT=OK"));
        const QString quiet = QString::fromLatin1(i2ptest::b32Of(dest));
        // the side that dials
        const QString dir = freshDir(QStringLiteral("i2p-dial-once"));
        mx::SimpleSettings s;
        s.setValue(QString(mx::keys::i2p::Enabled), true);
        s.setValue(QString(mx::keys::i2p::OwnRouter), sam.address());
        mx::I2p i2p(&s, dir);
        i2p.setActive(true);
        I2pNode node(&i2p);
        RatsNodeConfig c;
        c.protocol = QString::fromLatin1(kOverlayProtocol);
        c.dht = c.mdns = c.reconnect = c.pex = false;
        c.channels = {QStringLiteral("mx")};
        c.dataDir = dir;
        node.start(c);
        QVERIFY(waitFor([&] { return !node.i2pAddress().isEmpty(); }, 15000));
        QVERIFY(node.connectTo(quiet));
        QTest::qWait(4500);   // ticks of the node
        QCOMPARE(sam.connects().count(quiet), 1);
        node.stop();
    }

    // [i2p-3] the presences held for later links go with the identity (here with no gap between the two): the hidden
    // one never passes on what the open one heard. stop() forgets them too
    void heldPresenceGoesWithTheIdentity()
    {
        FakeSam sam;
        I2pUser a(QStringLiteral("Alice"), &sam, QStringLiteral("off")), b(QStringLiteral("Bob"), nullptr, QStringLiteral("off"));
        a.p()->start();
        b.p()->start();
        QVERIFY(link(*a.i, *b.i));
        QVERIFY(waitFor([&] { return a.p()->heldPresenceCount() == 1 && b.p()->heldPresenceCount() == 1; }, 10000));
        const mx::UserRef open = a->me();
        a->settings.setValue(QString(mx::keys::i2p::OverlayMode), QStringLiteral("only"));
        QVERIFY(waitFor([&] { return a->me().id != open.id; }, 10000));
        QCOMPARE(a.p()->heldPresenceCount(), 0);
        b.p()->stop();
        QCOMPARE(b.p()->heldPresenceCount(), 0);
    }

    void changingTheMode()
    {
        FakeSam sam;
        I2pUser a(QStringLiteral("Alice"), &sam, QStringLiteral("off"));
        a.p()->start();
        const mx::UserRef open = a->me();
        a->settings.setValue(QString(mx::keys::i2p::OverlayMode), QStringLiteral("only"));
        QVERIFY(waitFor([&] { return a->me().id != open.id; }, 10000));
        const mx::UserRef hidden = a->me();
        QCOMPARE(a.p()->openUser().id, open.id);
        QVERIFY(!hidden.name.contains(QLatin1String("Alice")));
        QVERIFY(waitFor([&] { return !a.p()->node()->i2pAddress().isEmpty(); }, 10000));
        const QString address = a.p()->node()->i2pAddress();
        a->settings.setValue(QString(mx::keys::i2p::OverlayMode), QStringLiteral("also"));
        QVERIFY(waitFor([&] { return a->me().id == open.id; }, 10000));
        QVERIFY(waitFor([&] { return a.p()->node() && !a.p()->node()->i2pAddress().isEmpty(); }, 10000));
        QVERIFY(a.p()->node()->i2pAddress() != address);   // another I2P address too
        a->settings.setValue(QString(mx::keys::i2p::OverlayMode), QStringLiteral("only"));
        QVERIFY(waitFor([&] { return a->me().id == hidden.id; }, 10000));
    }
};

QTEST_GUILESS_MAIN(TstI2pOverlay)
#include "tst_i2p_overlay.moc"
