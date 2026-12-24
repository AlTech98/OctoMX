// SPDX-License-Identifier: GPL-3.0-or-later
// [fw-ui] What OctoMX tells a user whose ports are closed: a real core with fake networks (eD2k with a LowID, Kad
// without a buddy, Gnutella, BitTorrent with TCP closed and UDP open, the OctoMX network open), the real main window.
//   closed: the Connection Test's summary says what others can still get of the shared files and where the ports to
//           forward are; the rows that are good news only while others can reach us are a limit (yellow); the
//           Networks pages add "firewalled" to the rows that do not say it, with a tool tip, and the status box says
//           that others can hardly reach you
//   open:   every one of these reads as before
//   the status bar's count of the peers of transfers says what it counts
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QLabel>

#include "core/diag/diag_rules.h"
#include "core/real_core.h"
#include "fake_plugin.h"
#include "mx/diagnostics.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/list_view.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/models/network_list_model.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks/overview_tab.h"
#include "ui/pages/networks_page.h"

using namespace mx;
using namespace mx::ui;

namespace {

// a network that says how others reach it (as the real ones do in diagnostics()), with the rows it adds
class ReachPlugin : public mx::test::FakePlugin {
public:
    ReachPlugin(Net n, const QString &text, int port)
        : FakePlugin(n, NetworkPlugin::CanSearch | NetworkPlugin::CanServe), m_text(text), m_port(port) {}
    Reach tcp = Reach::No, udp = Reach::Unknown;
    QList<DiagItem> items;
    void start() override
    {
        FakePlugin::start();
        setConnState(ConnState::Connected, m_text);
    }
    PluginDiagnostics diagnostics() const override
    {
        PluginDiagnostics d;
        d.valid = true;
        for (const char *proto : {"TCP", "UDP"}) {
            PortBinding b;
            b.proto = QLatin1String(proto);
            b.port = m_port;
            b.ok = true;
            b.purpose = QStringLiteral("peers");
            d.bindings << b;
        }
        d.tcpIn = tcp;
        d.udpIn = udp;
        d.tcpEvidence = ShownText::untyped(QStringLiteral("test"));
        d.items = items;
        return d;
    }

private:
    QString m_text;
    int m_port;
};

DiagItem row(const char *id, const char *check, DiagLevel lv, const char *result, const char *details = "", const char *explain = "")
{
    DiagItem i;
    i.id = QLatin1String(id);
    i.check = ShownText::untyped(QLatin1String(check));
    i.level = lv;
    i.result = ShownText::untyped(QLatin1String(result));
    i.details = ShownText::untyped(QLatin1String(details));
    i.explain = ShownText::untyped(QLatin1String(explain));
    return i;
}

} // namespace

class TstFwUi : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void cleanupTestCase();
    void closedReport();
    void closedNetworksPages();
    void transferPeersField();
    void openReadsAsBefore();   // last: it opens the ports

private:
    DiagItem item(const QString &group, const QString &id) const;
    QString rowText(Net n) const;
    QString rowTip(Net n) const;
    QString closedText(Net n) const;
    QString summaryOf(const DiagReport &r) const;
    void setOpen(bool open);

    QTemporaryDir m_dir;
    RealCore *m_core = nullptr;
    MainWindow *m_mw = nullptr;
    ReachPlugin *m_ed2k = nullptr, *m_kad = nullptr, *m_gnut = nullptr, *m_bt = nullptr, *m_ovl = nullptr;
};

void TstFwUi::initTestCase()
{
    m_ed2k = new ReachPlugin(Net::ED2K, QStringLiteral("Connected to Test Server (LowID)"), 24662);
    m_ed2k->items << row("ed2k.id", "Client ID", DiagLevel::Limited, "LowID", "123 on Test Server",
                         "A LowID means the server could not open a connection to your TCP port 24662.")
                  << row("ed2k.offer", "Shared files on the server", DiagLevel::Ok, "1 of 1 file offered", "0 callback requests this session",
                         "The server lists your shared files for those who search. With a LowID others reach you only through the server.");
    m_kad = new ReachPlugin(Net::Kad, QStringLiteral("Connected: 40 contacts, firewalled"), 24672);
    m_kad->items << row("kad.buddy", "Buddy", DiagLevel::Ok, "No", "firewalled users need one to be reached")
                 << row("kad.publish", "Published", DiagLevel::Ok, "0 of 1 file, 0 of 2 keywords", "lookups: none",
                        "Files and keywords a Kad node stored for this session. Firewalled, nothing is published while there is no buddy.");
    m_gnut = new ReachPlugin(Net::Gnutella, QStringLiteral("Connected to 3 ultrapeers"), 26346);
    m_bt = new ReachPlugin(Net::BitTorrent, QStringLiteral("DHT: 300 nodes, 1 torrent"), 26881);
    m_bt->udp = Reach::Yes;
    m_ovl = new ReachPlugin(Net::Overlay, QStringLiteral("Connected: 6 peers, 7 users online"), 30852);
    m_ovl->tcp = Reach::Yes;
    m_core = static_cast<RealCore *>(createRealCore(m_dir.filePath(QStringLiteral("profile")),
                                                    QList<NetworkPlugin *>{m_ed2k, m_kad, m_gnut, m_bt, m_ovl}));
    Settings *s = m_core->settings();
    for (Net n : {Net::ED2K, Net::Kad, Net::Gnutella, Net::BitTorrent, Net::Overlay}) s->setValue(keys::enabledKey(n), true);
    s->setValue(QString(keys::connection::Upnp), false);   // the reporter's state: automatic port mapping off
    s->setValue(QString(keys::connection::NatPmp), false);
    s->setValue(keys::transfers::IncomingDir, m_dir.filePath(QStringLiteral("incoming")));
    s->setValue(keys::transfers::IncompleteDir, m_dir.filePath(QStringLiteral("incomplete")));
    s->setValue(keys::identity::PrimaryConnection, true);
    Colors::instance()->attach(s);
    // one shared file
    const QString share = m_dir.filePath(QStringLiteral("share"));
    QVERIFY(QDir().mkpath(share));
    QFile f(QDir(share).filePath(QStringLiteral("song.mp3")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(QByteArray(200000, 'x'));
    f.close();
    m_core->start();
    m_core->library()->addFolder(share, true);
    m_mw = new MainWindow(m_core);
    m_mw->resize(1024, 689);
    m_mw->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_mw));
    m_core->network()->connectAll();
    QVERIFY(QTest::qWaitFor([this] { return !m_ed2k->sharedLists.isEmpty() && !m_ed2k->sharedLists.last().isEmpty(); }, 30000));
    QVERIFY(QTest::qWaitFor([this] { return m_core->network()->overallState() == ConnState::Connected; }, 10000));
}

void TstFwUi::cleanupTestCase()
{
    delete m_mw;
    m_core->shutdown();
    delete m_core;
    Colors::instance()->attach(nullptr);
}

DiagItem TstFwUi::item(const QString &group, const QString &id) const
{
    for (const DiagGroup &g : m_core->diagnostics()->report().groups)
        if (g.title == group)
            for (const DiagItem &i : g.items)
                if (i.id == id) return i;
    return {};
}

// [maps-1] the header of the network's tab: its state with the words about reachability
QString TstFwUi::rowText(Net n) const
{
    const NetworkTab *t = m_mw->findChild<NetworksPage *>()->tab(n);
    return t ? t->stateText() : QString();
}

// the tool tip of the network's row on Overview
QString TstFwUi::rowTip(Net n) const
{
    const NetworkListModel *m = m_mw->findChild<NetworksPage *>()->overview()->model();
    return m->indexOf(n).siblingAtColumn(NetworkListModel::Closed).data(Qt::ToolTipRole).toString();
}

QString TstFwUi::closedText(Net n) const
{
    const NetworkListModel *m = m_mw->findChild<NetworksPage *>()->overview()->model();
    return m->indexOf(n).siblingAtColumn(NetworkListModel::Closed).data().toString();
}

// the summary of the report's groups; the General group without its broken rows: in a test namespace without an
// internet route ("unshare -rn") General is broken, and its sentence would stand in front of everything
QString TstFwUi::summaryOf(const DiagReport &r) const
{
    QList<DiagGroup> gs = r.groups;
    for (DiagGroup &g : gs) {
        if (g.id != QLatin1String("general")) continue;
        QList<DiagItem> kept;
        DiagLevel lv = DiagLevel::Unknown;
        for (const DiagItem &i : std::as_const(g.items))
            if (i.level != DiagLevel::Broken) {
                kept << i;
                lv = diagWorse(lv, i.level);
            }
        g.items = kept;
        g.level = lv;
    }
    return diag::reportSummary(gs).sentence;
}

void TstFwUi::setOpen(bool open)
{
    for (ReachPlugin *p : {m_ed2k, m_kad, m_gnut, m_bt}) {
        p->tcp = open ? Reach::Yes : Reach::No;
        p->setConnState(ConnState::Connected, open && p == m_ed2k ? QStringLiteral("Connected to Test Server (HighID)")
                                                                  : p->st.statusText);
    }
    m_ed2k->items[0].result = ShownText::untyped(open ? QStringLiteral("HighID") : QStringLiteral("LowID"));
    m_ed2k->items[0].level = open ? DiagLevel::Ok : DiagLevel::Limited;
    m_kad->items[0].result = ShownText::untyped(open ? QStringLiteral("No") : QStringLiteral("No"));
    m_kad->items[0].details = ShownText::untyped(open ? QStringLiteral("not needed") : QStringLiteral("firewalled users need one to be reached"));
}

void TstFwUi::closedReport()
{
    const DiagReport r = m_core->diagnostics()->report();
    const QString summary = summaryOf(r);
    QCOMPARE(summary,
             QStringLiteral("Works, but you cannot be reached from the internet on BitTorrent, eD2k, Kad, Gnutella (slower, fewer sources): "
                            "automatic port mapping is off. Others can hardly get your shared files: BitTorrent to peers you connect to, and "
                            "over uTP, eD2k only through the server, not to LowID users, Kad not at all (no buddy yet), Gnutella only through "
                            "push proxies. Forward the ports named under each network below, or switch on automatic port mapping (Settings, "
                            "Internet Connection, Incoming TCP Connections)."));
    // the rows that were [OK] in the reporter's report
    QCOMPARE(item(QStringLiteral("Kad"), QStringLiteral("kad.buddy")).level, DiagLevel::Limited);
    QVERIFY(!item(QStringLiteral("Kad"), QStringLiteral("kad.buddy")).explain.isEmpty());
    QCOMPARE(item(QStringLiteral("eD2k"), QStringLiteral("ed2k.offer")).level, DiagLevel::Limited);
    QCOMPARE(item(QStringLiteral("eD2k"), QStringLiteral("ed2k.id")).level, DiagLevel::Limited);   // a note, as before
    QCOMPARE(item(QStringLiteral("Kad"), QStringLiteral("kad.publish")).level, DiagLevel::Ok);   // publishing had no time yet
    const DiagItem btTcp = item(QStringLiteral("BitTorrent"), QStringLiteral("bittorrent.reach.tcp"));
    QCOMPARE(btTcp.level, DiagLevel::Limited);
    QVERIFY2(btTcp.explain.contains(QLatin1String("peers that use uTP still can")), qPrintable(btTcp.explain));
    // the copied report carries it, the explanations of the yellow rows too, and the ports to forward under each network
    const QString text = diagReportText(r, false);
    QVERIFY(text.contains(QStringLiteral("Summary: [")));
    QVERIFY(text.contains(QLatin1String("[LIMITED] Buddy: No")));
    QVERIFY(text.contains(QLatin1String("[LIMITED] Shared files on the server: 1 of 1 file offered")));
    QVERIFY(text.contains(QLatin1String("forward TCP port 24662 and UDP port 24662 to")));
}

void TstFwUi::closedNetworksPages()
{
    m_mw->showPage(QStringLiteral("networks"));
    auto *page = m_mw->findChild<NetworksPage *>();
    QVERIFY(page);
    page->selectSubTab(QStringLiteral("gnutella"));
    QVERIFY(QTest::qWaitFor([&] { return rowText(Net::Gnutella).endsWith(QLatin1String("firewalled")); }, 5000));
    // the rows that do not say it get the words; eD2k ("LowID") and Kad ("firewalled") keep theirs
    QCOMPARE(rowText(Net::Gnutella), QStringLiteral("Connected to 3 ultrapeers, firewalled"));
    QCOMPARE(rowText(Net::BitTorrent), QStringLiteral("DHT: 300 nodes, 1 torrent, firewalled (UDP open)"));
    QCOMPARE(rowText(Net::ED2K), QStringLiteral("Connected to Test Server (LowID)"));
    QCOMPARE(rowText(Net::Kad), QStringLiteral("Connected: 40 contacts, firewalled"));
    QCOMPARE(rowText(Net::Overlay), QStringLiteral("Connected: 6 peers, 7 users online"));
    QVERIFY2(rowTip(Net::Kad).startsWith(QLatin1String("Your Kad port is closed and no buddy was found yet: nobody gets your files through Kad.")), qPrintable(rowTip(Net::Kad)));
    QVERIFY(rowTip(Net::Kad).contains(QLatin1String("the Connection Test names the ports")));
    QVERIFY(rowTip(Net::ED2K).startsWith(QLatin1String("LowID: your eD2k port is closed.")));
    QVERIFY(rowTip(Net::BitTorrent).contains(QLatin1String("over uTP, which still comes in")));
    QVERIFY(rowTip(Net::Overlay).isEmpty());
    // [maps-1] the column of Overview: only the networks whose state does not say it already
    QCOMPARE(closedText(Net::Gnutella), QStringLiteral("firewalled"));
    QCOMPARE(closedText(Net::BitTorrent), QStringLiteral("firewalled (UDP open)"));
    QCOMPARE(closedText(Net::ED2K), QString());
    QCOMPARE(closedText(Net::Overlay), QString());
    // the OctoMX Peer Network page: Ready, and that others can hardly reach you
    page->selectSubTab(QStringLiteral("overview"));
    auto *detail = page->findChild<StaticText *>(QStringLiteral("statusDetail"));
    QVERIFY(detail);
    QVERIFY(QTest::qWaitFor([&] { return detail->text().contains(QLatin1String("hardly")); }, 5000));
    QCOMPARE(detail->text(), QStringLiteral("You can search and download now; others can hardly reach you."));
    QVERIFY2(detail->toolTip().startsWith(QLatin1String("Others can hardly get your shared files: ")), qPrintable(detail->toolTip()));
    QVERIFY(detail->toolTip().contains(QLatin1String("Kad not at all (no buddy yet)")));
}

void TstFwUi::transferPeersField()
{
    m_mw->showPage(QStringLiteral("networks"));
    auto *page = m_mw->findChild<NetworksPage *>();
    const QStringList f = page->statusFields();
    QCOMPARE(f.size(), 4);
    QCOMPARE(f.value(2), QStringLiteral("0 Incoming Secondary Connections"));
    QVERIFY(page->statusFieldTips().value(2).contains(QLatin1String("does not show that others can reach you")));
}

void TstFwUi::openReadsAsBefore()
{
    setOpen(true);
    auto *page = m_mw->findChild<NetworksPage *>();
    m_mw->showPage(QStringLiteral("networks"));
    page->selectSubTab(QStringLiteral("gnutella"));
    QVERIFY(QTest::qWaitFor([&] { return !rowText(Net::Gnutella).contains(QLatin1String("firewalled")); }, 5000));
    const DiagReport r = m_core->diagnostics()->report();
    QCOMPARE(summaryOf(r), QStringLiteral("Everything works."));
    QCOMPARE(item(QStringLiteral("Kad"), QStringLiteral("kad.buddy")).level, DiagLevel::Ok);
    QCOMPARE(item(QStringLiteral("Kad"), QStringLiteral("kad.publish")).level, DiagLevel::Ok);
    QCOMPARE(item(QStringLiteral("eD2k"), QStringLiteral("ed2k.offer")).level, DiagLevel::Ok);
    QVERIFY(item(QStringLiteral("BitTorrent"), QStringLiteral("bittorrent.reach.tcp")).explain.isEmpty());
    QCOMPARE(rowText(Net::Gnutella), QStringLiteral("Connected to 3 ultrapeers"));
    QCOMPARE(rowText(Net::BitTorrent), QStringLiteral("DHT: 300 nodes, 1 torrent"));
    QVERIFY(rowTip(Net::Kad).isEmpty());
    page->selectSubTab(QStringLiteral("overview"));
    auto *detail = page->findChild<StaticText *>(QStringLiteral("statusDetail"));
    QVERIFY(QTest::qWaitFor([&] { return detail->text() == QLatin1String("You can search and download now."); }, 5000));
    QVERIFY(detail->toolTip().isEmpty());
    // [fw-ui] the whole report of the open state, for a comparison with the version before (MX_FWUI_DUMP=<file>)
    if (qEnvironmentVariableIsSet("MX_FWUI_DUMP")) {
        QFile out(qEnvironmentVariable("MX_FWUI_DUMP"));
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(diagReportText(r, true).toUtf8());
    }
}

QTEST_MAIN(TstFwUi)
#include "tst_fwui.moc"
