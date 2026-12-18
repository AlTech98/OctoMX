// SPDX-License-Identifier: GPL-3.0-or-later
// [diag-1] Connection Test: address masking and classification, the per-download sentence rules,
// NAT / summary verdicts, the plain-text report, the shared PortMapper against a fake UPnP router
// (conflict re-claim, foreign conflict, permanent-only leases, clean removal) and a fake NAT-PMP
// gateway, and the DiagnosticsManager report of a real core with a fake plugin.
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QSysInfo>
#include <QtCore/QTemporaryDir>
#include <QtNetwork/QNetworkInterface>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "core/diag/diag_rules.h"
#include "mx/net_policy.h"
#include "core/diag/diagnostics_manager.h"
#include "core/diag/port_mapper.h"
#include "core/network_manager.h"
#include "core/real_core.h"
#include "fake_plugin.h"
#include "mx/diagnostics.h"
#include "mx/settings_keys.h"

using namespace mx;
using namespace mx::diag;

namespace {

// ------------------------------------------------------------------ a fake UPnP internet gateway
class FakeIgd : public QObject {
public:
    struct Entry { QString client; int internal = 0; int lease = 0; };
    QHash<QString, Entry> table;          // "TCP/6881" -> mapping
    QStringList calls;                    // "AddPortMapping TCP 6881", ...
    bool permanentOnly = false;
    QString wan = QStringLiteral("203.0.113.9");
    // [res-1] these requests ("DeletePortMapping UDP 4672") are not answered the first time: the router closes the
    // connection ("Connection closed"), as routers did with the first request after a pause
    QSet<QString> closeOnce;
    QStringList closed;
    QList<QByteArray> heads;   // every request head

    FakeIgd()
    {
        m_srv.listen(QHostAddress::LocalHost, 0);
        connect(&m_srv, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = m_srv.nextPendingConnection()) {
                auto *buf = new QByteArray;
                connect(s, &QTcpSocket::readyRead, s, [this, s, buf] {
                    *buf += s->readAll();
                    const int he = int(buf->indexOf("\r\n\r\n"));
                    if (he < 0) return;
                    const QByteArray head = buf->left(he);
                    int len = 0;
                    for (const QByteArray &l : head.split('\n'))
                        if (l.toLower().startsWith("content-length:")) len = l.mid(15).trimmed().toInt();
                    if (buf->size() < he + 4 + len) return;
                    const QByteArray body = buf->mid(he + 4, len);
                    answer(s, head, body);
                    delete buf;
                });
            }
        });
    }
    QUrl descriptionUrl() const { return QUrl(QStringLiteral("http://127.0.0.1:%1/desc.xml").arg(m_srv.serverPort())); }

private:
    static QString arg(const QByteArray &body, const char *name)
    {
        const QByteArray open = QByteArray("<") + name + ">", close = QByteArray("</") + name + ">";
        const int a = int(body.indexOf(open)), b = int(body.indexOf(close));
        return a >= 0 && b > a ? QString::fromUtf8(body.mid(a + open.size(), b - a - open.size())) : QString();
    }
    void reply(QTcpSocket *s, int status, const QByteArray &body)
    {
        const QByteArray reason = status == 200 ? "OK" : "Internal Server Error";
        s->write("HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\nContent-Type: text/xml\r\nContent-Length: "
                 + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        s->disconnectFromHost();
    }
    void fault(QTcpSocket *s, int code, const char *desc)
    {
        reply(s, 500, QByteArray("<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><s:Fault>"
                                 "<faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail><UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\">"
                                 "<errorCode>") + QByteArray::number(code) + "</errorCode><errorDescription>" + desc
                         + "</errorDescription></UPnPError></detail></s:Fault></s:Body></s:Envelope>");
    }
    void ok(QTcpSocket *s, const QString &action, const QString &inner = QString())
    {
        reply(s, 200, QStringLiteral("<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body>"
                                     "<u:%1Response xmlns:u=\"urn:schemas-upnp-org:service:WANIPConnection:1\">%2</u:%1Response></s:Body></s:Envelope>")
                          .arg(action, inner).toUtf8());
    }
    void answer(QTcpSocket *s, const QByteArray &head, const QByteArray &body)
    {
        if (head.startsWith("GET")) {
            reply(s, 200, "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\"><device>"
                          "<deviceType>urn:schemas-upnp-org:device:InternetGatewayDevice:1</deviceType><friendlyName>Fake Router</friendlyName>"
                          "<manufacturer>Example</manufacturer><modelName>FR-1</modelName><deviceList><device><deviceList><device>"
                          "<serviceList><service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
                          "<controlURL>/ctl</controlURL></service></serviceList></device></deviceList></device></deviceList></device></root>");
            return;
        }
        QString action;
        for (const QByteArray &l : head.split('\n'))
            if (l.toLower().startsWith("soapaction:")) action = QString::fromLatin1(l.mid(l.indexOf('#') + 1)).remove(QLatin1Char('"')).trimmed();
        const QString proto = arg(body, "NewProtocol");
        const QString ext = arg(body, "NewExternalPort");
        const QString key = proto + QLatin1Char('/') + ext;
        heads << head;
        if (closeOnce.remove(QStringLiteral("%1 %2 %3").arg(action, proto, ext).trimmed())) {
            closed << QStringLiteral("%1 %2 %3").arg(action, proto, ext).trimmed();
            s->disconnectFromHost();
            return;
        }
        calls << QStringLiteral("%1 %2 %3").arg(action, proto, ext).trimmed();
        if (action == QLatin1String("GetExternalIPAddress")) return ok(s, action, QStringLiteral("<NewExternalIPAddress>%1</NewExternalIPAddress>").arg(wan));
        if (action == QLatin1String("AddPortMapping")) {
            const int lease = arg(body, "NewLeaseDuration").toInt();
            if (permanentOnly && lease != 0) return fault(s, 725, "OnlyPermanentLeasesSupported");
            if (table.contains(key)) return fault(s, 718, "ConflictInMappingEntry");
            table.insert(key, Entry{arg(body, "NewInternalClient"), arg(body, "NewInternalPort").toInt(), lease});
            return ok(s, action);
        }
        if (action == QLatin1String("GetSpecificPortMappingEntry")) {
            if (!table.contains(key)) return fault(s, 714, "NoSuchEntryInArray");
            const Entry e = table.value(key);
            return ok(s, action, QStringLiteral("<NewInternalPort>%1</NewInternalPort><NewInternalClient>%2</NewInternalClient><NewEnabled>1</NewEnabled>"
                                                "<NewLeaseDuration>%3</NewLeaseDuration>").arg(e.internal).arg(e.client).arg(e.lease));
        }
        if (action == QLatin1String("DeletePortMapping")) {
            if (!table.remove(key)) return fault(s, 714, "NoSuchEntryInArray");
            return ok(s, action);
        }
        fault(s, 401, "Invalid Action");
    }
    QTcpServer m_srv;
};

PortMapping mappingOf(const PortMapper &m, const QString &proto, int port)
{
    for (const PortMapping &x : m.mappings())
        if (x.proto == proto && x.internalPort == port) return x;
    return {};
}

DiagnosticsManager *diagOf(Core *c) { return static_cast<RealCore *>(c)->diagnosticsImpl(); }

// an eD2k-like plugin that reports a LowID and two listening ports
class DiagPlugin : public mx::test::FakePlugin {
public:
    DiagPlugin() : FakePlugin(Net::ED2K, NetworkPlugin::CanSearch) {}
    int rechecks = 0;
    QList<PortMapping> told;
    PluginDiagnostics diagnostics() const override
    {
        PluginDiagnostics d;
        d.valid = true;
        PortBinding t;
        t.proto = QStringLiteral("TCP");
        t.port = 4662;
        t.ok = true;
        t.purpose = QStringLiteral("eD2k peers");
        PortBinding u;
        u.proto = QStringLiteral("UDP");
        u.port = 4672;
        u.ok = false;
        u.error = mx::ShownText::untyped(QStringLiteral("The bound address is already in use"));
        d.bindings << t << u;
        d.tcpIn = Reach::No;
        d.tcpEvidence = mx::ShownText::untyped(QStringLiteral("server assigned a LowID"));
        d.externalAddress = QStringLiteral("203.0.113.77");
        d.externalSeenBy = mx::ShownText::untyped(QStringLiteral("eD2k server Test"));
        return d;
    }
    void recheckConnectivity() override { ++rechecks; }
    void portMappingChanged(const PortMapping &m) override { told << m; }
};

// [small-612] an ed3k-like plugin that no node answers yet: its routing table is empty, and it says so in its own row
class Ed3kDiagPlugin : public mx::test::FakePlugin {
public:
    Ed3kDiagPlugin() : FakePlugin(Net::Ed3k, NetworkPlugin::CanSearch) {}
    PluginDiagnostics diagnostics() const override
    {
        PluginDiagnostics d;
        d.valid = true;
        PortBinding u;
        u.proto = QStringLiteral("UDP");
        u.port = 4662;
        u.ok = true;
        u.purpose = QStringLiteral("ed3k (QUIC)");
        d.bindings << u;
        d.dhtNodes = 0;
        d.items << DiagItem{QStringLiteral("ed3k.nodes"), mx::ShownText::untyped(QStringLiteral("Nodes")), DiagLevel::Limited,
                            mx::ShownText::untyped(QStringLiteral("None yet")), mx::ShownText::untyped(QStringLiteral("3 nodes tried")),
                            mx::ShownText::untyped(QStringLiteral("None of them has answered yet."))};
        return d;
    }
};

} // namespace

class TstDiag : public QObject {
    Q_OBJECT
private slots:
    void addressClassification();
    void masking();
    void reportText();
    void hiddenReportNamesNothing();   // [res-1]
    void privateValuesOfTheState();    // [res-1]
    void torrentSentences_data();
    void torrentSentences();
    void rangeSentences();
    void failureBuckets();
    void natVerdicts();
    void summaryVerdicts();
    void virtualAdapters();
    void mapperReclaimsOwnStaleMapping();
    void mapperForeignConflictPicksOtherPort();
    void mapperPermanentLeaseAndRemoval();
    void mapperNatPmp();
    void shutdownAsksAgainAfterAClosedConnection();   // [res-1]
    void mapperOff();
    void managerReport();
    void ed3kGroupWithoutNodes();   // [small-612]
    // [diag-1 follow-up] discovery
    void searchAnswerOnSecondAdapter();
    void passiveAnnouncement();
    void unicastAnswerInSecondRound();   // [iss-11]
    void unicastFromTheGatewaysAdapterOnly_data();   // [iss-11] U-1
    void unicastFromTheGatewaysAdapterOnly();
    void quietWhenNoPortIsWanted();
    void quietAtOnceWhenNothingIsWanted();
    void cacheShortcut();
    void nothingAnsweredText();
    void summaryReasons();
    void closedToOthersRules();   // [fw-ui]
    void shutdownDuringSearchRemovesMappings();
};

void TstDiag::addressClassification()
{
    QCOMPARE(classifyAddress(QStringLiteral("192.168.1.23")), AddressKind::Private);
    QCOMPARE(classifyAddress(QStringLiteral("10.8.0.2")), AddressKind::Private);
    QCOMPARE(classifyAddress(QStringLiteral("172.20.1.1:6881")), AddressKind::Private);
    QCOMPARE(classifyAddress(QStringLiteral("100.70.1.2")), AddressKind::CarrierNat);
    QCOMPARE(classifyAddress(QStringLiteral("127.0.0.1")), AddressKind::Loopback);
    QCOMPARE(classifyAddress(QStringLiteral("169.254.3.4")), AddressKind::LinkLocal);
    QCOMPARE(classifyAddress(QStringLiteral("203.0.113.77")), AddressKind::Public);
    QCOMPARE(classifyAddress(QStringLiteral("[2001:db8::1]:51413")), AddressKind::Public);
    QCOMPARE(classifyAddress(QStringLiteral("fd00::5")), AddressKind::Private);
    QCOMPARE(classifyAddress(QStringLiteral("fe80::1%eth0")), AddressKind::LinkLocal);
    QCOMPARE(classifyAddress(QStringLiteral("1.2")), AddressKind::Invalid);
    QCOMPARE(classifyAddress(QStringLiteral("router.bittorrent.com")), AddressKind::Invalid);
}

void TstDiag::masking()
{
    AddressMasker m;
    const QString in = QStringLiteral("seen as 203.0.113.77 by DHT, 203.0.113.77:4662 by eD2k, peer 198.51.100.148:34682, "
                                      "LAN 192.168.1.70, CGNAT 100.64.0.9, v6 2001:db8:1::7 and fe80::1, version 4.0.1.2x, 1.2.3, "
                                      "file ubuntu-24.04.5.1-desktop-amd64.iso");
    const QString out = m.mask(in);
    QVERIFY2(!out.contains(QLatin1String("203.0.113.77")), qPrintable(out));
    QVERIFY(!out.contains(QLatin1String("198.51.100.148")));
    QVERIFY(!out.contains(QLatin1String("2001:db8")));
    QVERIFY(out.contains(QLatin1String("seen as ext-1 by DHT, ext-1:4662 by eD2k, peer ext-2:34682")));
    QVERIFY(out.contains(QLatin1String("LAN 192.168.1.70")));
    QVERIFY(out.contains(QLatin1String("CGNAT 100.64.0.9")));
    QVERIFY(out.contains(QLatin1String("v6 ext-3 and fe80::1")));
    QVERIFY(out.contains(QLatin1String("1.2.3")));
    QVERIFY(out.contains(QLatin1String("ubuntu-24.04.5.1-desktop-amd64.iso")));   // a version in a name is no address
    QCOMPARE(m.count(), 3);
    // consistent across calls of the same masker
    QCOMPARE(m.mask(QStringLiteral("198.51.100.148")), QStringLiteral("ext-2"));
}

void TstDiag::reportText()
{
    DiagReport r;
    r.version = QStringLiteral("4.0");
    r.os = QStringLiteral("Test OS");
    r.generated = QDateTime(QDate(2026, 11, 21), QTime(12, 0));
    r.level = DiagLevel::Limited;
    r.summary = mx::ShownText::untyped(QStringLiteral("Works, but you cannot be reached from the internet on eD2k (slower, fewer sources)."));
    DiagGroup g;
    g.id = QStringLiteral("net.eD2k");
    g.title = QStringLiteral("eD2k");
    g.net = Net::ED2K;
    g.level = DiagLevel::Limited;
    g.result = mx::ShownText::untyped(QStringLiteral("Works, not reachable from the internet"));
    DiagItem i;
    i.id = QStringLiteral("ed2k.reach.tcp");
    i.check = mx::ShownText::untyped(QStringLiteral("Reachable from the internet (TCP)"));
    i.level = DiagLevel::Limited;
    i.result = mx::ShownText::untyped(QStringLiteral("No"));
    i.details = mx::ShownText::untyped(QStringLiteral("server assigned a LowID, seen as 203.0.113.77"));
    i.explain = mx::ShownText::untyped(QStringLiteral("In your router, forward TCP port 4662 to 192.168.1.70."));
    g.items << i;
    r.groups << g;
    DiagGroup d;
    d.id = diagGroupIdForDownload(QStringLiteral("abc"));
    d.downloadId = QStringLiteral("abc");
    d.title = QStringLiteral("ubuntu.iso");
    d.level = DiagLevel::Broken;
    d.result = mx::ShownText::untyped(QStringLiteral("No peer answered: 43 addresses tried, all timed out."));
    r.groups << d;
    r.logLines << QStringLiteral("2026-11-21 12:00:00.000 W mx.diag: port mapping failed for 203.0.113.77");
    const QString hidden = diagReportText(r, true);
    QVERIFY(hidden.contains(QLatin1String("Summary: [LIMITED] Works, but you cannot be reached")));
    QVERIFY(hidden.contains(QLatin1String("== eD2k: [LIMITED] Works, not reachable from the internet")));
    QVERIFY(hidden.contains(QLatin1String("[LIMITED] Reachable from the internet (TCP): No (server assigned a LowID, seen as ext-1)")));
    QVERIFY(hidden.contains(QLatin1String("forward TCP port 4662 to lan-1.")));   // [res-1] private addresses are hidden too
    QVERIFY(hidden.contains(QLatin1String("==== Downloads ====")));
    QVERIFY(hidden.contains(QLatin1String("== ubuntu.iso: [BROKEN] No peer answered")));
    QVERIFY(hidden.contains(QLatin1String("port mapping failed for ext-1")));
    QVERIFY(!hidden.contains(QLatin1String("203.0.113.77")));
    QVERIFY(!hidden.contains(QChar(0x2014)));   // no em dash anywhere
    QVERIFY(diagReportText(r, false).contains(QLatin1String("203.0.113.77")));
}

// [res-1] "Hide my IP addresses": the copied / saved report names nothing of the network or the computer. A report
// with every kind of private value where the real rows put them (adapters, route, router, other routers, the search,
// the advice of eD2k, Soulseek and BitTorrent, log lines); none of them may appear, the advice keeps its meaning.
void TstDiag::hiddenReportNamesNothing()
{
    DiagReport r;
    r.version = QStringLiteral("6.02");
    r.os = QStringLiteral("Test OS");
    r.generated = QDateTime(QDate(2026, 12, 14), QTime(7, 0));
    r.level = DiagLevel::Limited;
    r.summary = mx::ShownText::untyped(QStringLiteral("Works, but you cannot be reached from the internet on eD2k."));
    auto item = [](const char *id, const QString &check, const QString &result, const QString &details = QString(),
                   const QString &explain = QString()) {
        DiagItem i;
        i.id = QLatin1String(id);
        i.check = mx::ShownText::untyped(check);
        i.level = DiagLevel::Limited;   // the explanation is written for every level but OK and Off
        i.result = mx::ShownText::untyped(result);
        i.details = mx::ShownText::untyped(details);
        i.explain = mx::ShownText::untyped(explain);
        return i;
    };
    const QString home = QDir::homePath();
    const QString host = QSysInfo::machineHostName();
    QStringList ownReal;   // this machine's addresses, not given to the report: known all the same
    for (const QHostAddress &a : QNetworkInterface::allAddresses())
        if (!a.isLoopback() && !a.isNull()) ownReal << QHostAddress(a.toString().section(QLatin1Char('%'), 0, 0)).toString();
    DiagGroup g;
    g.id = QStringLiteral("general");
    g.title = QStringLiteral("General");
    g.level = DiagLevel::Limited;
    g.result = mx::ShownText::untyped(QStringLiteral("Router found"));
    g.items << item("general.adapter.a", QStringLiteral("Adapter Marco's Wi-Fi"), QStringLiteral("192.168.1.70, fd12:3456:789a::70, 2001:db8:5::70"),
                    QStringLiteral("default route, MAC a4:b1:c2:d3:e4:f5"))
            << item("general.adapter.b", QStringLiteral("Adapter Ethernet 2"), QStringLiteral("10.0.0.5, fe80::a4b1:c2ff:fed3:e4f5%wlp3s0"))
            << item("general.adapter.c", QStringLiteral("Adapter wlp3s0"), ownReal.join(QStringLiteral(", ")))
            << item("general.route", QStringLiteral("Internet route"), QStringLiteral("Through Marco's Wi-Fi (192.168.1.70)"),
                    QStringLiteral("gateway 192.168.1.1"))
            << item("general.router", QStringLiteral("Router (UPnP)"), QStringLiteral("Rossi Family Box (AVM Berlin FRITZ!Box 7590)"),
                    QStringLiteral("at 192.168.1.1, the default gateway"),
                    QStringLiteral("The UPnP router that answered (192.168.1.1) is not your default gateway (192.168.1.2)."))
            << item("general.router.other0", QStringLiteral("Other UPnP router"), QStringLiteral("Not used"),
                    QStringLiteral("Kitchen Repeater at 192.168.1.2, internet address unknown"))
            << item("general.wan", QStringLiteral("Router internet address"), QStringLiteral("100.64.0.9"), QStringLiteral("UPnP"))
            << item("general.search", QStringLiteral("Router search"), QStringLiteral("Nothing answered"),
                    QStringLiteral("searched for a UPnP router on 2 adapters (Marco's Wi-Fi 192.168.1.70, wlp3s0), asked the gateway "
                                   "192.168.1.1 directly, 239.255.255.250:1900, 127.0.0.1"))
            << item("general.host", QStringLiteral("This computer"), QStringLiteral("MARCO-LAPTOP"), host)
            << item("general.lan", QStringLiteral("LAN peer"), QStringLiteral("10.20.30.40:4662"), QStringLiteral("MAC A4-B1-C2-D3-E4-F6"))
            << item("general.firewall", QStringLiteral("Firewall"), QStringLiteral("rule OctoMX (C:\\Users\\Marco\\OctoMX\\octomx.exe)"),
                    home + QStringLiteral("/OctoMX/octomx"));
    r.groups << g;
    DiagGroup e;
    e.id = QStringLiteral("net.eD2k");
    e.title = QStringLiteral("eD2k");
    e.net = Net::ED2K;
    e.level = DiagLevel::Limited;
    e.result = mx::ShownText::untyped(QStringLiteral("Works, not reachable from the internet"));
    e.items << item("ed2k.reach.tcp", QStringLiteral("Reachable from the internet (TCP)"), QStringLiteral("No"),
                    QStringLiteral("server assigned a LowID, seen as 203.0.113.77"),
                    QStringLiteral("In your router, forward TCP port 4662 to 192.168.1.70."))
            << item("ed2k.map.tcp.4662", QStringLiteral("Port mapping TCP 4662"), QStringLiteral("Mapped by UPnP on 192.168.1.2"),
                    QString(), QStringLiteral("The port is mapped on 192.168.1.2, which is not the router connected to the internet (see General). "
                                              "In your router, forward TCP port 4662 to 192.168.1.70."));
    r.groups << e;
    DiagGroup s;
    s.id = QStringLiteral("net.Soulseek");
    s.title = QStringLiteral("Soulseek");
    s.net = Net::Soulseek;
    s.level = DiagLevel::Limited;
    s.result = mx::ShownText::untyped(QStringLiteral("Works, not reachable"));
    s.items << item("slsk.reach.tcp", QStringLiteral("Reachable from the internet (TCP)"), QStringLiteral("No"), QString(),
                    QStringLiteral("In your internet router (192.168.1.1), forward TCP port 2234 to 192.168.1.70."));
    r.groups << s;
    DiagGroup b;
    b.id = QStringLiteral("net.BitTorrent");
    b.title = QStringLiteral("BitTorrent");
    b.net = Net::BitTorrent;
    b.level = DiagLevel::Limited;
    b.result = mx::ShownText::untyped(QStringLiteral("Works, not reachable"));
    b.items << item("bt.reach.tcp", QStringLiteral("Reachable from the internet (TCP)"), QStringLiteral("No"), QString(),
                    QStringLiteral("In your router, forward TCP port 6881 and UDP port 6881 to 192.168.1.70 (UPnP device "
                                   "http://192.168.1.1:49000/igddesc.xml)."));
    r.groups << b;
    r.logLines << QStringLiteral("2026-12-14 07:00:00.000 W mx.diag: UPnP router: Rossi Family Box (AVM Berlin FRITZ!Box 7590) at 192.168.1.1 "
                                 "(default gateway), this computer 192.168.1.70, control http://192.168.1.1:49000/igdupnp/control/WANIPConn1")
               << QStringLiteral("2026-12-14 07:00:01.000 W mx.core: could not write C:\\Users\\Marco\\Downloads\\a.part or /home/marco/b.part "
                                 "or /Users/rossi/c.part on MARCO-LAPTOP");
    r.privateValues.ownAddresses << QStringLiteral("192.168.1.70") << QStringLiteral("fd12:3456:789a::70") << QStringLiteral("2001:db8:5::70")
                                 << QStringLiteral("10.0.0.5") << QStringLiteral("fe80::a4b1:c2ff:fed3:e4f5");
    r.privateValues.routerAddresses << QStringLiteral("192.168.1.1") << QStringLiteral("192.168.1.2");
    r.privateValues.routerNames << QStringLiteral("Rossi Family Box") << QStringLiteral("AVM Berlin") << QStringLiteral("FRITZ!Box 7590")
                                << QStringLiteral("Kitchen Repeater");
    r.privateValues.routerUrls << QStringLiteral("http://192.168.1.1:49000/igddesc.xml")
                               << QStringLiteral("http://192.168.1.1:49000/igdupnp/control/WANIPConn1");
    r.privateValues.adapterNames << QStringLiteral("Marco's Wi-Fi");
    r.privateValues.hostNames << QStringLiteral("MARCO-LAPTOP");

    const QString open = diagReportText(r, false);
    const QString hidden = diagReportText(r, true);
    QStringList secret = {QStringLiteral("192.168.1.70"), QStringLiteral("fd12:3456:789a::70"), QStringLiteral("2001:db8:5::70"),
                          QStringLiteral("10.0.0.5"), QStringLiteral("fe80::a4b1"), QStringLiteral("192.168.1.1"), QStringLiteral("192.168.1.2"),
                          QStringLiteral("10.20.30.40"), QStringLiteral("100.64.0.9"), QStringLiteral("203.0.113.77"),
                          QStringLiteral("a4:b1:c2:d3:e4:f5"), QStringLiteral("A4-B1-C2-D3-E4-F6"), QStringLiteral("Marco"),
                          QStringLiteral("marco"), QStringLiteral("rossi"), QStringLiteral("Rossi"), QStringLiteral("AVM"),
                          QStringLiteral("FRITZ"), QStringLiteral("Kitchen"), QStringLiteral("MARCO-LAPTOP"), QStringLiteral("igddesc"),
                          QStringLiteral("WANIPConn1"), QStringLiteral("49000"), home};
    if (host.size() >= 3) secret << host;
    secret << ownReal;
    for (const QString &v : std::as_const(secret)) {
        QVERIFY2(open.contains(v, Qt::CaseInsensitive), qPrintable(QStringLiteral("the test report has no %1").arg(v)));
        QVERIFY2(!hidden.contains(v, Qt::CaseInsensitive), qPrintable(QStringLiteral("%1 in the hidden report:\n%2").arg(v, hidden)));
    }
    // the advice keeps its meaning: the same place for the same address, said what it is
    QVERIFY2(hidden.contains(QLatin1String("forward TCP port 4662 to pc-1.")), qPrintable(hidden));
    QVERIFY(hidden.contains(QLatin1String("In your internet router (router-1), forward TCP port 2234 to pc-1.")));
    QVERIFY(hidden.contains(QLatin1String("forward TCP port 6881 and UDP port 6881 to pc-1 (UPnP device router-url-1)")));
    QVERIFY(hidden.contains(QLatin1String("Mapped by UPnP on router-2")));
    QVERIFY(hidden.contains(QLatin1String("Adapter adapter-1: pc-1, pc-2, pc-3")));
    QVERIFY(hidden.contains(QLatin1String("Through adapter-1 (pc-1) (gateway router-1)")));
    QVERIFY(hidden.contains(QLatin1String("Adapter Ethernet 2: pc-4, pc-5%wlp3s0")));   // the system's own adapter names stay
    QVERIFY(hidden.contains(QLatin1String("router-name-1 (router-name-2 router-name-3)")));
    QVERIFY(hidden.contains(QLatin1String("seen as ext-1")));
    QVERIFY(hidden.contains(QLatin1String("Router internet address: lan-1")));
    QVERIFY(hidden.contains(QLatin1String("(default route, MAC mac-1)")));
    QVERIFY(hidden.contains(QLatin1String("LAN peer: lan-2:4662 (MAC mac-2)")));
    QVERIFY(hidden.contains(QLatin1String("239.255.255.250:1900, 127.0.0.1")));   // they name no one
    QVERIFY(hidden.contains(QLatin1String("could not write ~\\Downloads\\a.part or ~/b.part or ~/c.part on host-1")));
    QVERIFY(hidden.contains(QLatin1String("Network details hidden: yes")));
    QVERIFY(!hidden.contains(QChar(0xE000)) && !hidden.contains(QChar(0xE001)));
    QVERIFY(open.contains(QLatin1String("Network details hidden: no")));
    // the same rule in pieces (the window): the same value keeps its place
    NetworkRedactor red(r.privateValues);
    QCOMPARE(red.redact(QStringLiteral("forward to 192.168.1.70")), QStringLiteral("forward to pc-1"));
    QCOMPARE(red.redact(QStringLiteral("at 192.168.1.1 then 192.168.1.70")), QStringLiteral("at router-1 then pc-1"));
    QVERIFY(genericAdapterName(QStringLiteral("Ethernet 2")) && genericAdapterName(QStringLiteral("Wi-Fi"))
            && genericAdapterName(QStringLiteral("eth0")) && genericAdapterName(QStringLiteral("wlp3s0"))
            && genericAdapterName(QStringLiteral("vEthernet (WSL)")) && genericAdapterName(QStringLiteral("en0")));
    QVERIFY(!genericAdapterName(QStringLiteral("Marco's Wi-Fi")) && !genericAdapterName(QStringLiteral("Casa Rossi")));
}

// [res-1] the core gives the report what names the network: the adapters, the router and the other routers, the
// computer's name
void TstDiag::privateValuesOfTheState()
{
    NetEnv env;
    AdapterInfo a;
    a.name = QStringLiteral("{4D36E972-E325-11CE-BFC1-08002BE10318}");
    a.humanName = QStringLiteral("Marco's Wi-Fi");
    a.ipv4 << QStringLiteral("192.168.1.70");
    a.ipv6 << QStringLiteral("2001:db8:5::70");
    AdapterInfo b;
    b.name = QStringLiteral("eth0");
    b.humanName = QStringLiteral("eth0");
    b.ipv4 << QStringLiteral("10.0.0.5");
    env.adapters << a << b;
    env.defaultSource = QStringLiteral("192.168.1.70");
    env.defaultAdapter = QStringLiteral("Marco's Wi-Fi");
    env.gateway = QHostAddress(QStringLiteral("192.168.1.254"));
    RouterInfo ri;
    ri.upnpFound = true;
    ri.friendlyName = QStringLiteral("Rossi Family Box");
    ri.manufacturer = QStringLiteral("AVM Berlin");
    ri.model = QStringLiteral("FRITZ!Box 7590");
    ri.location = QStringLiteral("http://192.168.1.1:49000/igddesc.xml");
    ri.controlUrl = QStringLiteral("http://192.168.1.1:49000/ctl");
    ri.address = QStringLiteral("192.168.1.1");
    ri.localAddress = QStringLiteral("192.168.1.71");
    ri.gateway = QStringLiteral("192.168.1.254");
    ri.otherNames << QStringLiteral("Kitchen Repeater");
    ri.otherAddresses << QStringLiteral("192.168.1.2");
    const DiagPrivateValues p = DiagnosticsManager::privateValuesOf(env, ri);
    for (const char *v : {"192.168.1.70", "2001:db8:5::70", "10.0.0.5", "192.168.1.71"})
        QVERIFY2(p.ownAddresses.contains(QLatin1String(v)), v);
    for (const char *v : {"192.168.1.254", "192.168.1.1", "192.168.1.2"})
        QVERIFY2(p.routerAddresses.contains(QLatin1String(v)), v);
    for (const char *v : {"Rossi Family Box", "AVM Berlin", "FRITZ!Box 7590", "Kitchen Repeater"})
        QVERIFY2(p.routerNames.contains(QLatin1String(v)), v);
    QVERIFY(p.routerUrls.contains(ri.location) && p.routerUrls.contains(ri.controlUrl));
    QCOMPARE(p.adapterNames, QStringList({QStringLiteral("{4D36E972-E325-11CE-BFC1-08002BE10318}"), QStringLiteral("Marco's Wi-Fi")}));
    QVERIFY(p.hostNames.contains(QSysInfo::machineHostName()));
}

void TstDiag::torrentSentences_data()
{
    QTest::addColumn<int>("scenario");
    QTest::addColumn<int>("level");
    QTest::addColumn<QString>("expect");
    QTest::newRow("all timed out") << 0 << int(DiagLevel::Broken) << QStringLiteral("No peer answered: 43 addresses tried, all timed out. Outgoing connections may be blocked");
    QTest::newRow("stale index") << 1 << int(DiagLevel::Limited) << QStringLiteral("The index (BitSearch) reports 192 seeds but neither the trackers nor the DHT know this torrent: the index numbers are probably out of date.");
    QTest::newRow("dht dead") << 2 << int(DiagLevel::Broken) << QStringLiteral("DHT is not answering (0 nodes)");
    QTest::newRow("few accept") << 3 << int(DiagLevel::Limited) << QStringLiteral("Only 2 of 80 peers accept connections, both slow.");
    QTest::newRow("bt queue") << 4 << int(DiagLevel::Limited) << QStringLiteral("Queued by BitTorrent: 5 torrent downloads may run at once");
    QTest::newRow("slot") << 5 << int(DiagLevel::Limited) << QStringLiteral("Waiting for a free download slot: 40 downloads are active and the limit is 40");
    QTest::newRow("healthy") << 6 << int(DiagLevel::Ok) << QString();
    QTest::newRow("dns") << 7 << int(DiagLevel::Broken) << QStringLiteral("None of the 3 tracker host names resolve");
    QTest::newRow("choked") << 8 << int(DiagLevel::Limited) << QStringLiteral("Connected to 4 peers, but all of them keep us waiting (choked)");
    QTest::newRow("throttle") << 9 << int(DiagLevel::Limited) << QStringLiteral("Your download limit of 100 KB/s is in force");
    QTest::newRow("handshake") << 10 << int(DiagLevel::Broken) << QStringLiteral("Peers close the connection during the handshake (20 of 30 tried)");
    QTest::newRow("paused") << 11 << int(DiagLevel::Unknown) << QString();
}

void TstDiag::torrentSentences()
{
    QFETCH(int, scenario);
    QFETCH(int, level);
    QFETCH(QString, expect);
    DownloadFacts f;
    f.id = QStringLiteral("t1");
    f.active = true;
    f.isTorrent = true;
    f.torrentId = QStringLiteral("aa");
    TorrentDiag t;
    t.valid = true;
    t.hasMetadata = true;
    t.activeSec = 300;
    t.dhtNodes = 300;
    t.knownPeers = 0;
    DownloadContext c;
    c.maxDownloads = 40;
    c.activeDownloads = 3;
    c.btActiveLimit = 5;
    TrackerDiag tr;
    tr.host = QStringLiteral("tracker.example");
    tr.contacted = true;
    switch (scenario) {
    case 0:
        t.knownPeers = 60;
        t.connectAttempts = 43;
        t.failedTimeout = 43;
        break;
    case 1:
        f.indexSeeds = 192;
        f.indexPeers = 295;
        f.indexName = QStringLiteral("BitSearch");
        t.hasMetadata = false;
        t.dhtLookups = 3;
        tr.working = true;
        tr.peersReturned = 0;
        t.trackers << tr << tr << tr;
        break;
    case 2:
        t.dhtNodes = 0;
        t.hasMetadata = false;
        tr.fails = 2;
        tr.error = QStringLiteral("timed out");
        t.trackers << tr;
        break;
    case 3:
        t.knownPeers = 80;
        t.connectAttempts = 75;
        t.connectedNow = 2;
        t.interesting = 2;
        t.slowPeers = 2;
        t.downBps = 3000;
        t.failedTimeout = 60;
        break;
    case 4:
        t.queued = true;
        break;
    case 5:
        f.active = false;
        c.activeDownloads = 40;
        break;
    case 6:
        t.knownPeers = 74;
        t.connectedNow = 56;
        t.downBps = 12 * 1024 * 1024;
        break;
    case 7: {
        TrackerDiag d = tr;
        d.dnsFailed = true;
        d.error = QStringLiteral("name does not resolve");
        t.trackers << d << d << d;
        t.dhtNodes = 200;
        t.dhtLookups = 0;
        break;
    }
    case 8:
        t.knownPeers = 10;
        t.connectAttempts = 4;
        t.connectedNow = 4;
        t.interesting = 4;
        t.chokingUs = 4;
        t.downBps = 0;
        break;
    case 9:
        c.downLimitKBs = 100;
        t.knownPeers = 50;
        t.connectedNow = 20;
        t.downBps = 99 * 1024;
        break;
    case 10:
        t.knownPeers = 40;
        t.connectAttempts = 30;
        t.failedHandshake = 20;
        t.failedRefused = 5;
        break;
    case 11:
        f.paused = true;
        t.paused = true;
        break;
    }
    const Verdict v = downloadVerdict(f, t, c);
    QCOMPARE(int(v.level), level);
    if (expect.isEmpty()) QVERIFY2(v.sentence.isEmpty(), qPrintable(v.sentence));
    else QVERIFY2(v.sentence.contains(expect), qPrintable(v.sentence));
    QVERIFY(!v.sentence.contains(QChar(0x2014)));
}

void TstDiag::rangeSentences()
{
    DownloadFacts f;
    f.active = true;
    f.activeSec = 120;
    f.sourcesKnown = 6;
    f.sourcesQueued = 5;
    f.bestQueueRank = 12;
    DownloadContext c;
    Verdict v = downloadVerdict(f, TorrentDiag(), c);
    QCOMPARE(v.level, DiagLevel::Limited);
    QVERIFY2(v.sentence.contains(QLatin1String("5 of 6 sources have us in their upload queue (best place 12)")), qPrintable(v.sentence));
    f.sourcesQueued = 0;
    f.sourcesFailed = 5;
    f.failReasons.insert(QStringLiteral("Timed Out (Waiting for Network Reply)"), 5);
    c.weFirewalledEd2k = true;
    v = downloadVerdict(f, TorrentDiag(), c);
    QVERIFY2(v.sentence.contains(QLatin1String("5 of 6 sources could not be reached: they did not answer, and many may be firewalled like you")), qPrintable(v.sentence));
    f.sourcesTransferring = 1;
    QCOMPARE(downloadVerdict(f, TorrentDiag(), c).level, DiagLevel::Ok);
}

void TstDiag::failureBuckets()
{
    QCOMPARE(failureBucket(QStringLiteral("Connection timed out")), QStringLiteral("timed out"));
    QCOMPARE(failureBucket(QStringLiteral("Connection refused")), QStringLiteral("refused"));
    QCOMPARE(failureBucket(QStringLiteral("encryption handshake failed")), QStringLiteral("handshake"));
    QCOMPARE(failureBucket(QStringLiteral("peer banned")), QStringLiteral("banned"));
    QCOMPARE(failureBucket(QStringLiteral("whatever")), QStringLiteral("other"));
}

void TstDiag::natVerdicts()
{
    NatVerdict v = natVerdict(QStringLiteral("100.72.1.9"), {QStringLiteral("81.1.2.3")});
    QCOMPARE(v.kind, QStringLiteral("carrier-grade NAT"));
    QVERIFY(v.text.contains(QLatin1String("Port forwarding cannot work there")));
    v = natVerdict(QStringLiteral("192.168.0.2"), {});
    QCOMPARE(v.kind, QStringLiteral("double NAT"));
    v = natVerdict(QStringLiteral("203.0.113.77"), {QStringLiteral("203.0.113.77")});
    QCOMPARE(v.level, DiagLevel::Ok);
    v = natVerdict(QStringLiteral("203.0.113.77"), {QStringLiteral("81.1.2.3")});
    QCOMPARE(v.kind, QStringLiteral("address mismatch"));
    v = natVerdict(QStringLiteral("0.0.0.0"), {QStringLiteral("81.1.2.3")});
    QCOMPARE(v.kind, QStringLiteral("router without internet address"));
    v = natVerdict(QString(), {});
    QCOMPARE(v.level, DiagLevel::Unknown);
}

void TstDiag::summaryVerdicts()
{
    auto group = [](const QString &id, Net n, DiagLevel lv, const QList<DiagItem> &items) {
        DiagGroup g;
        g.id = id;
        g.title = n == Net::Unknown ? QStringLiteral("General") : netName(n);
        g.net = n;
        g.level = lv;
        g.items = items;
        return g;
    };
    auto item = [](const QString &id, DiagLevel lv, const QString &result) {
        DiagItem i;
        i.id = id;
        i.level = lv;
        i.result = mx::ShownText::untyped(result);
        return i;
    };
    QList<DiagGroup> gs;
    gs << group(QStringLiteral("general"), Net::Unknown, DiagLevel::Ok, {item(QStringLiteral("general.router"), DiagLevel::Ok, QStringLiteral("Found"))});
    gs << group(QStringLiteral("net.BitTorrent"), Net::BitTorrent, DiagLevel::Ok, {item(QStringLiteral("bittorrent.reach.tcp"), DiagLevel::Ok, QStringLiteral("Yes"))});
    QCOMPARE(reportSummary(gs).sentence, QStringLiteral("Everything works."));
    gs << group(QStringLiteral("net.eD2k"), Net::ED2K, DiagLevel::Limited, {item(QStringLiteral("ed2k.reach.tcp"), DiagLevel::Limited, QStringLiteral("No"))});
    QVERIFY(reportSummary(gs).sentence.contains(QLatin1String("cannot be reached from the internet on eD2k")));
    gs[0].items[0].level = DiagLevel::Limited;   // the UPnP router is not the gateway
    gs[0].level = DiagLevel::Limited;
    QVERIFY(reportSummary(gs).sentence.contains(QLatin1String("not your internet router")));
    gs << group(QStringLiteral("net.BitTorrent2"), Net::BitTorrent, DiagLevel::Broken, {item(QStringLiteral("bittorrent.dht"), DiagLevel::Broken, QStringLiteral("0 nodes"))});
    QVERIFY(reportSummary(gs).sentence.startsWith(QLatin1String("BitTorrent cannot reach the DHT")));
    QList<DiagGroup> off;
    off << group(QStringLiteral("net.BitTorrent"), Net::BitTorrent, DiagLevel::Off, {});
    QCOMPARE(reportSummary(off).level, DiagLevel::Off);
}

void TstDiag::virtualAdapters()
{
    QVERIFY(looksVirtualAdapter(QStringLiteral("wg0"), QStringLiteral("wg0")));
    QVERIFY(looksVirtualAdapter(QStringLiteral("tun0"), QString()));
    QVERIFY(looksVirtualAdapter(QStringLiteral("{1234}"), QStringLiteral("TAP-Windows Adapter V9")));
    QVERIFY(looksVirtualAdapter(QStringLiteral("{1234}"), QStringLiteral("WireGuard Tunnel")));
    QVERIFY(looksVirtualAdapter(QStringLiteral("{1234}"), QStringLiteral("vEthernet (WSL)")));
    QVERIFY(looksVirtualAdapter(QStringLiteral("docker0"), QString()));
    QVERIFY(!looksVirtualAdapter(QStringLiteral("eth0"), QStringLiteral("eth0")));
    QVERIFY(!looksVirtualAdapter(QStringLiteral("{1234}"), QStringLiteral("Wi-Fi")));
    QVERIFY(!looksVirtualAdapter(QStringLiteral("br0"), QStringLiteral("br0")));
    QVERIFY(!looksVirtualAdapter(QStringLiteral("{1234}"), QStringLiteral("Ethernet 2")));
}

// a stale mapping of this computer (an earlier run whose delete failed) is re-claimed: same external port
void TstDiag::mapperReclaimsOwnStaleMapping()
{
    FakeIgd igd;
    igd.table.insert(QStringLiteral("TCP/6881"), FakeIgd::Entry{QStringLiteral("192.168.1.70"), 6881, 3600});
    PortMapper m;
    m.setTestDescriptionUrl(igd.descriptionUrl());
    m.setTestInternalClient(QStringLiteral("192.168.1.70"));
    m.setTestRetryScale(0.01);
    QSignalSpy changed(&m, &PortMapper::mappingChanged);
    m.setEnabled(true, false);
    PortMapper::Want w;
    w.net = Net::BitTorrent;
    w.proto = QStringLiteral("TCP");
    w.port = 6881;
    m.setWanted({w});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("TCP"), 6881).result), int(PortMapping::Mapped), 8000);
    QCOMPARE(mappingOf(m, QStringLiteral("TCP"), 6881).externalPort, 6881);
    QCOMPARE(m.router().friendlyName, QStringLiteral("Fake Router"));
    QCOMPARE(m.router().upnpWan, QStringLiteral("203.0.113.9"));
    QVERIFY2(igd.calls.contains(QStringLiteral("GetSpecificPortMappingEntry TCP 6881")), qPrintable(igd.calls.join(QLatin1Char(','))));
    QVERIFY(igd.calls.contains(QStringLiteral("DeletePortMapping TCP 6881")));
    QCOMPARE(igd.calls.count(QStringLiteral("AddPortMapping TCP 6881")), 2);
    QCOMPARE(igd.table.value(QStringLiteral("TCP/6881")).lease, 3600);
}

// another computer holds the port: another external port is used and reported
void TstDiag::mapperForeignConflictPicksOtherPort()
{
    FakeIgd igd;
    igd.table.insert(QStringLiteral("TCP/4662"), FakeIgd::Entry{QStringLiteral("192.168.1.50"), 4662, 0});
    PortMapper m;
    m.setTestDescriptionUrl(igd.descriptionUrl());
    m.setTestInternalClient(QStringLiteral("192.168.1.70"));
    m.setTestRetryScale(0.01);
    m.setEnabled(true, false);
    PortMapper::Want w;
    w.net = Net::ED2K;
    w.proto = QStringLiteral("TCP");
    w.port = 4662;
    m.setWanted({w});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("TCP"), 4662).result), int(PortMapping::Mapped), 8000);
    const PortMapping pm = mappingOf(m, QStringLiteral("TCP"), 4662);
    QVERIFY(pm.externalPort != 4662);
    QVERIFY(pm.externalPort >= 20000);
    QCOMPARE(igd.table.value(QStringLiteral("TCP/4662")).client, QStringLiteral("192.168.1.50"));   // untouched
    QCOMPARE(igd.table.value(QStringLiteral("TCP/%1").arg(pm.externalPort)).internal, 4662);
}

void TstDiag::mapperPermanentLeaseAndRemoval()
{
    FakeIgd igd;
    igd.permanentOnly = true;
    PortMapper m;
    m.setTestDescriptionUrl(igd.descriptionUrl());
    m.setTestInternalClient(QStringLiteral("192.168.1.70"));
    m.setTestRetryScale(0.01);
    m.setEnabled(true, false);
    QList<PortMapper::Want> wants;
    for (const auto &p : {qMakePair(QStringLiteral("TCP"), 6346), qMakePair(QStringLiteral("UDP"), 6346), qMakePair(QStringLiteral("UDP"), 4672)}) {
        PortMapper::Want w;
        w.net = Net::Gnutella;
        w.proto = p.first;
        w.port = p.second;
        wants << w;
    }
    m.setWanted(wants);
    QTRY_COMPARE_WITH_TIMEOUT(int(igd.table.size()), 3, 8000);
    QTRY_COMPARE(int(mappingOf(m, QStringLiteral("UDP"), 4672).result), int(PortMapping::Mapped));
    QCOMPARE(igd.table.value(QStringLiteral("UDP/6346")).lease, 0);
    QVERIFY(!mappingOf(m, QStringLiteral("UDP"), 6346).expires.isValid());
    // a port no longer wanted is deleted on the router
    wants.removeLast();
    m.setWanted(wants);
    QTRY_COMPARE_WITH_TIMEOUT(int(igd.table.size()), 2, 8000);
    QCOMPARE(int(m.mappings().size()), 2);
    // shutdown removes the rest; one already gone (714) still counts as removed
    igd.table.remove(QStringLiteral("UDP/6346"));
    m.shutdown(3000);
    QCOMPARE(int(igd.table.size()), 0);
    QVERIFY(igd.calls.contains(QStringLiteral("DeletePortMapping UDP 6346")));
}

// [res-1] the router closes the connection on the first removal requests without an answer ("Connection closed"):
// at shutdown each is asked once more, over a new connection, within the time given; every control request says
// "Connection: close" (a kept connection that the router dropped in the meantime is not used again)
void TstDiag::shutdownAsksAgainAfterAClosedConnection()
{
    FakeIgd igd;
    PortMapper m;
    m.setTestDescriptionUrl(igd.descriptionUrl());
    m.setTestInternalClient(QStringLiteral("192.168.1.70"));
    m.setTestRetryScale(0.01);
    m.setEnabled(true, false);
    QList<PortMapper::Want> wants;
    for (const auto &p : {qMakePair(QStringLiteral("TCP"), 4662), qMakePair(QStringLiteral("UDP"), 4672), qMakePair(QStringLiteral("TCP"), 6346),
                          qMakePair(QStringLiteral("UDP"), 6346)}) {
        PortMapper::Want w;
        w.net = Net::Gnutella;
        w.proto = p.first;
        w.port = p.second;
        wants << w;
    }
    m.setWanted(wants);
    QTRY_COMPARE_WITH_TIMEOUT(int(igd.table.size()), 4, 8000);
    for (const PortMapper::Want &w : std::as_const(wants))
        QTRY_COMPARE(int(mappingOf(m, w.proto, w.port).result), int(PortMapping::Mapped));
    igd.closeOnce << QStringLiteral("DeletePortMapping UDP 4672") << QStringLiteral("DeletePortMapping TCP 6346");
    QElapsedTimer t;
    t.start();
    m.shutdown(2000);
    QCOMPARE(igd.closed, QStringList({QStringLiteral("DeletePortMapping UDP 4672"), QStringLiteral("DeletePortMapping TCP 6346")}));
    QVERIFY2(igd.table.isEmpty(), qPrintable(QStringList(igd.table.keys()).join(QLatin1Char(' '))));
    QVERIFY2(t.elapsed() < 2000, qPrintable(QString::number(t.elapsed())));
    for (const QByteArray &h : std::as_const(igd.heads))
        QVERIFY2(h.toLower().contains("\r\nconnection: close"), h.constData());
}

void TstDiag::mapperNatPmp()
{
    QUdpSocket gw;
    QVERIFY(gw.bind(QHostAddress::LocalHost, 0));
    int maps = 0;
    connect(&gw, &QUdpSocket::readyRead, &gw, [&] {
        while (gw.hasPendingDatagrams()) {
            QByteArray d(int(gw.pendingDatagramSize()), 0);
            QHostAddress from;
            quint16 port = 0;
            gw.readDatagram(d.data(), d.size(), &from, &port);
            if (d.size() == 2) {   // external address: 198.51.100.7
                gw.writeDatagram(QByteArray::fromHex("0080000000000001c6336407"), from, port);
            } else if (d.size() == 12) {
                ++maps;
                QByteArray r = QByteArray::fromHex("00000000000000020000000000000e10");
                r[1] = char(128 + d[1]);
                r[8] = d[4];
                r[9] = d[5];
                r[10] = d[4];   // external = internal
                r[11] = d[5];
                gw.writeDatagram(r, from, port);
            }
        }
    });
    PortMapper m;
    m.setTestNatPmp(QHostAddress::LocalHost, gw.localPort());
    m.setTestRetryScale(0.05);
    m.setEnabled(false, true);
    PortMapper::Want w;
    w.net = Net::Kad;
    w.proto = QStringLiteral("UDP");
    w.port = 4672;
    m.setWanted({w});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("UDP"), 4672).result), int(PortMapping::Mapped), 8000);
    QCOMPARE(mappingOf(m, QStringLiteral("UDP"), 4672).method, QStringLiteral("NAT-PMP"));
    QCOMPARE(mappingOf(m, QStringLiteral("UDP"), 4672).externalPort, 4672);
    QCOMPARE(m.router().natPmpWan, QStringLiteral("198.51.100.7"));
    QCOMPARE(m.router().method(), QStringLiteral("NAT-PMP"));
    QVERIFY(maps >= 1);
}

void TstDiag::mapperOff()
{
    PortMapper m;
    m.setEnabled(false, false);
    PortMapper::Want w;
    w.proto = QStringLiteral("TCP");
    w.port = 6699;
    m.setWanted({w});
    QCOMPARE(int(mappingOf(m, QStringLiteral("TCP"), 6699).result), int(PortMapping::Off));
    QVERIFY(!m.busy());
}

// a real core with a fake plugin: the plugin's facts end up in the report and in the text
void TstDiag::managerReport()
{
    QTemporaryDir dir;
    auto *fp = new DiagPlugin;
    Core *c = createRealCore(dir.path(), QList<NetworkPlugin *>{fp});
    c->settings()->setValue(QString(keys::connection::Upnp), false);
    c->settings()->setValue(QString(keys::connection::NatPmp), false);
    // [iss-11] the Connection Test looks up and fetches the server list and nodes.dat: on this computer only
    // (the defaults are a real host; found by the guard under wine)
    c->settings()->setValue(QString(keys::ed2k::ServerListUrl), QStringLiteral("http://127.0.0.1:9/server.met"));
    c->settings()->setValue(QString(keys::kad::NodesDatUrl), QStringLiteral("http://127.0.0.1:9/nodes.dat"));
    // [iss-11] G-2 the test setting is said at the start (ctest sets MX_LOOPBACK_ONLY=1 for every test)
    const bool lo = mx::netpolicy::loopbackOnly();
    if (lo) QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("restricted to this computer by MX_LOOPBACK_ONLY=1")));
    c->start();
    QVERIFY(c->diagnostics());
    DiagReport r = c->diagnostics()->report();
    QVERIFY(!r.groups.isEmpty());
    QCOMPARE(r.groups.first().id, QStringLiteral("general"));
    bool loItem = false;   // and the Connection Test has a line for it
    for (const DiagItem &i : r.groups.first().items)
        if (i.id == QLatin1String("general.loopbackOnly")) loItem = i.level == DiagLevel::Broken && i.explain.contains(QLatin1String("MX_LOOPBACK_ONLY"));
    QCOMPARE(loItem, lo);
    const DiagGroup *ed = nullptr;
    for (const DiagGroup &g : r.groups)
        if (g.net == Net::ED2K) ed = &g;
    QVERIFY(ed);
    auto find = [ed](const QString &id) -> DiagItem {
        for (const DiagItem &i : ed->items)
            if (i.id == id) return i;
        return {};
    };
    QCOMPARE(find(QStringLiteral("ed2k.port.tcp.4662")).level, DiagLevel::Ok);
    QCOMPARE(find(QStringLiteral("ed2k.port.udp.4672")).level, DiagLevel::Broken);
    QVERIFY(find(QStringLiteral("ed2k.port.udp.4672")).explain.contains(QLatin1String("already in use")));
    QCOMPARE(find(QStringLiteral("ed2k.reach.tcp")).result, QStringLiteral("No"));
    QVERIFY(find(QStringLiteral("ed2k.reach.tcp")).explain.contains(QLatin1String("forward TCP port 4662")));
    QCOMPARE(find(QStringLiteral("ed2k.map.tcp.4662")).level, DiagLevel::Off);   // mapping switched off
    QCOMPARE(ed->level, DiagLevel::Broken);
    QVERIFY(r.summary.startsWith(QLatin1String("Problem with eD2k")));
    const QString text = diagReportText(r, true);
    QVERIFY(text.contains(QLatin1String("OctoMX connection report")));
    QVERIFY(text.contains(QLatin1String("== General")));
    // the test runs to the end (nothing to look up, no router) and reports progress
    QSignalSpy prog(c->diagnostics(), &DiagnosticsService::testProgress);
    QSignalSpy fin(c->diagnostics(), &DiagnosticsService::testFinished);
    diagOf(c)->setTestTimings(500, 1500);
    c->diagnostics()->startTest();
    QVERIFY(c->diagnostics()->isTesting());
    QVERIFY(fin.wait(30000));
    QCOMPARE(fin.first().first().toBool(), false);
    QVERIFY(prog.size() >= 3);
    QCOMPARE(prog.last().first().toInt(), 100);
    QVERIFY(c->diagnostics()->report().lastTest.isValid());
    QCOMPARE(fp->rechecks, 1);
    // cancel works
    c->diagnostics()->startTest();
    c->diagnostics()->cancelTest();
    QVERIFY(!c->diagnostics()->isTesting());
    c->shutdown();
    delete c;
}

// [small-612] ed3k with no node answering: its group is headed by its own row ("Nodes: None yet", the ed3k words), not
// by the BitTorrent DHT row and advice ("DHT: 0 nodes", "No DHT node answers ... Magnet links ...") that the routing
// table's size made before
void TstDiag::ed3kGroupWithoutNodes()
{
    QTemporaryDir dir;
    auto *fp = new Ed3kDiagPlugin;
    Core *c = createRealCore(dir.path(), QList<NetworkPlugin *>{fp});
    c->settings()->setValue(QString(keys::connection::Upnp), false);
    c->settings()->setValue(QString(keys::connection::NatPmp), false);
    c->settings()->setValue(keys::enabledKey(Net::Ed3k), true);
    if (mx::netpolicy::loopbackOnly())
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("restricted to this computer by MX_LOOPBACK_ONLY=1")));
    c->start();
    QTRY_COMPARE(fp->st.state, ConnState::Connected);
    const DiagReport r = c->diagnostics()->report();
    const DiagGroup *g = nullptr;
    for (const DiagGroup &x : r.groups)
        if (x.net == Net::Ed3k) g = &x;
    QVERIFY(g);
    QStringList rows;
    for (const DiagItem &i : g->items) {
        rows << i.id + QStringLiteral(": ") + QString(i.check) + QStringLiteral(" = ") + QString(i.result);
        QVERIFY2(!i.id.endsWith(QLatin1String(".dht")), qPrintable(rows.join(QLatin1String(" | "))));
        QVERIFY2(!QString(i.explain).contains(QLatin1String("Magnet")), qPrintable(QString(i.explain)));
    }
    QVERIFY2(QString(g->result).startsWith(QLatin1String("Nodes: None yet")), qPrintable(QString(g->result) + QStringLiteral(" / ") + rows.join(QLatin1String(" | "))));
    QVERIFY(!QString(g->result).contains(QLatin1String("DHT")));
    QCOMPARE(g->level, DiagLevel::Limited);
    QVERIFY(!QString(r.summary).contains(QLatin1String("DHT")));
    c->shutdown();
    delete c;
}

// ------------------------------------------------------------------ [diag-1 follow-up] discovery
namespace {
// answers M-SEARCHes, but only those that come from `onlyFrom`
struct FakeSsdp {
    QUdpSocket sock;
    QHostAddress onlyFrom;
    QUrl location;
    int seen = 0, answered = 0;
    explicit FakeSsdp(const QUrl &loc, const QHostAddress &from) : onlyFrom(from), location(loc)
    {
        sock.bind(QHostAddress::LocalHost, 0);
        QObject::connect(&sock, &QUdpSocket::readyRead, &sock, [this] {
            while (sock.hasPendingDatagrams()) {
                QByteArray d(int(sock.pendingDatagramSize()), 0);
                QHostAddress src;
                quint16 port = 0;
                sock.readDatagram(d.data(), d.size(), &src, &port);
                ++seen;
                if (!d.startsWith("M-SEARCH") || QHostAddress(src.toIPv4Address()) != onlyFrom) continue;
                if (!d.contains("ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1")) continue;
                ++answered;
                sock.writeDatagram("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n"
                                   "USN: uuid:fake::urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\nLOCATION: "
                                   + location.toString().toLatin1() + "\r\n\r\n", src, port);
            }
        });
    }
    quint16 port() const { return sock.localPort(); }
};

quint16 deadUdpPort()
{
    QUdpSocket s;
    s.bind(QHostAddress::LocalHost, 0);
    return s.localPort();
}

PortMapper::Want want(const QString &proto, int port)
{
    PortMapper::Want w;
    w.net = Net::Gnutella;
    w.proto = proto;
    w.port = port;
    return w;
}
} // namespace

// the router answers only the search sent from the second adapter (on Windows the first adapters
// are often virtual ones): it is still found, and the report knows on which adapter
void TstDiag::searchAnswerOnSecondAdapter()
{
    FakeIgd igd;
    FakeSsdp ssdp(igd.descriptionUrl(), QHostAddress(QStringLiteral("127.0.0.2")));
    PortMapper m;
    m.setTestSsdp({{QStringLiteral("VMnet1"), QHostAddress::LocalHost}, {QStringLiteral("WiFi"), QHostAddress(QStringLiteral("127.0.0.2"))}},
                  QHostAddress::LocalHost, ssdp.port());
    m.setTestNatPmp(QHostAddress::LocalHost, deadUdpPort());   // gateway = 127.0.0.1 (the fake IGD), NAT-PMP off below
    m.setTestInternalClient(QStringLiteral("192.168.1.20"));
    m.setTestRetryScale(0.1);
    QSignalSpy cached(&m, &PortMapper::cacheUpdated);
    m.setEnabled(true, false);
    m.setWanted({want(QStringLiteral("TCP"), 6346)});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("TCP"), 6346).result), int(PortMapping::Mapped), 8000);
    const RouterInfo r = m.router();
    QVERIFY(r.upnpFound);
    QCOMPARE(r.answeredOn, QStringLiteral("WiFi 127.0.0.2"));
    QCOMPARE(r.foundBy, QStringLiteral("search"));
    QCOMPARE(r.adapters, QStringList({QStringLiteral("VMnet1 127.0.0.1"), QStringLiteral("WiFi 127.0.0.2")}));
    QCOMPARE(r.adapterRouter, QList<bool>({false, true}));
    QCOMPARE(r.adapterAnswers.value(0), 0);
    QVERIFY(r.adapterAnswers.value(1) >= 1);
    QVERIFY(ssdp.seen >= 12);   // 6 targets x 2 adapters, repeated
    QVERIFY(cached.size() >= 1);
    QCOMPARE(m.cache().value(QStringLiteral("127.0.0.1")).toMap().value(QStringLiteral("location")).toString(), igd.descriptionUrl().toString());
}

// [iss-11] a router that answers only a search sent to it directly (a firewall here drops the answers to a
// multicast search), and only the second time: every round asks it for every target
void TstDiag::unicastAnswerInSecondRound()
{
    FakeIgd igd;
    QUdpSocket router;
    QVERIFY(router.bind(QHostAddress::LocalHost, 0));
    int unicast = 0, multicast = 0, answered = 0;
    QSet<QByteArray> targets;
    QObject::connect(&router, &QUdpSocket::readyRead, &router, [&] {
        while (router.hasPendingDatagrams()) {
            QByteArray d(int(router.pendingDatagramSize()), 0);
            QHostAddress src;
            quint16 port = 0;
            router.readDatagram(d.data(), d.size(), &src, &port);
            if (!d.startsWith("M-SEARCH")) continue;
            if (d.contains("HOST: 239.255.255.250:1900")) { ++multicast; continue; }   // never answered
            const int n = unicast++;
            const int st = d.indexOf("\r\nST: ") + 2;
            targets.insert(d.mid(st + 4, d.indexOf('\r', st) - st - 4));
            if (n < 6 || n >= 12) continue;   // round 1 (the first 6) and round 3 stay unanswered
            if (!d.contains("ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1")) continue;
            ++answered;
            router.writeDatagram("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n"
                                 "USN: uuid:fake::urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\nLOCATION: "
                                 + igd.descriptionUrl().toString().toLatin1() + "\r\n\r\n", src, port);
        }
    });
    PortMapper m;
    // the multicast searches reach a port where nobody answers; the gateway (127.0.0.1) is asked on the router's port
    m.setTestSsdp({{QStringLiteral("WiFi"), QHostAddress::LocalHost}}, QHostAddress::LocalHost, deadUdpPort());
    m.setTestUnicastPort(router.localPort());
    m.setTestNatPmp(QHostAddress::LocalHost, deadUdpPort());
    m.setTestInternalClient(QStringLiteral("192.168.1.20"));
    m.setTestRetryScale(0.5);
    m.setEnabled(true, false);
    m.setWanted({want(QStringLiteral("TCP"), 6346)});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("TCP"), 6346).result), int(PortMapping::Mapped), 10000);
    QCOMPARE(answered, 1);
    QVERIFY2(unicast >= 12, qPrintable(QString::number(unicast)));
    QCOMPARE(targets.size(), 6);   // every target asked directly
    QCOMPARE(multicast, 0);        // those went to the dead port
    QVERIFY(m.router().upnpFound);
    QVERIFY(m.router().unicastTried);
    QCOMPARE(m.router().foundBy, QStringLiteral("search"));

    // nobody answers at all: the error says a firewall here can hide the answer
    PortMapper quiet;
    quiet.setTestSsdp({{QStringLiteral("WiFi"), QHostAddress::LocalHost}}, QHostAddress::LocalHost, deadUdpPort());
    quiet.setTestUnicastPort(deadUdpPort());
    quiet.setTestNatPmp(QHostAddress::LocalHost, deadUdpPort());
    quiet.setTestInternalClient(QStringLiteral("192.168.1.20"));
    quiet.setTestRetryScale(0.1);
    quiet.setEnabled(true, false);
    quiet.setWanted({want(QStringLiteral("TCP"), 6346)});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(quiet, QStringLiteral("TCP"), 6346).result), int(PortMapping::Failed), 10000);
    const QString err = mappingOf(quiet, QStringLiteral("TCP"), 6346).error;
    QVERIFY2(err.contains(QLatin1String("no UPnP router answered, also not when asked directly (a firewall on this computer can hide the router's answer)")),
             qPrintable(err));
    DiscoveryFacts f;
    f.adapters = quiet.router().adapters;
    f.answers = quiet.router().adapterAnswers;
    f.gateway = QStringLiteral("192.168.1.1");
    f.unicastTried = true;
    const QString t = discoveryFailureText(f);
    QVERIFY2(t.contains(QLatin1String("or a firewall on this computer hides the router's answer")), qPrintable(t));
}

// [iss-11] U-1 the gateway is asked directly from one adapter only (the one whose subnet holds it; a test
// adapter's subnet is its own address), only when it is a private (here: loopback) address, and not at all
// when the adapters searched on (OctoMX bound to a VPN adapter: that one only) do not reach it
void TstDiag::unicastFromTheGatewaysAdapterOnly_data()
{
    QTest::addColumn<QStringList>("adapters");   // addresses; names "a0", "a1", ...
    QTest::addColumn<QString>("gateway");
    QTest::addColumn<int>("perRound");          // unicast searches per round
    // [iss-14] 127.0.0.2 as main's searchAnswerOnSecondAdapter: the macOS workflow adds it to lo0 in every part
    QTest::newRow("several-adapters") << QStringList{QStringLiteral("127.0.0.2"), QStringLiteral("127.0.0.1")}
                                      << QStringLiteral("127.0.0.1") << 6;
    QTest::newRow("public-gateway") << QStringList{QStringLiteral("127.0.0.1")} << QStringLiteral("203.0.113.1") << 0;
    QTest::newRow("bound-to-another-adapter") << QStringList{QStringLiteral("127.0.0.2")} << QStringLiteral("127.0.0.1") << 0;
}

void TstDiag::unicastFromTheGatewaysAdapterOnly()
{
    QFETCH(QStringList, adapters);
    QFETCH(QString, gateway);
    QFETCH(int, perRound);
    QUdpSocket router;   // the gateway's search port: counts the unicast searches and from where
    QVERIFY(router.bind(QHostAddress::AnyIPv4, 0));
    int unicast = 0;
    QSet<QString> from;
    QObject::connect(&router, &QUdpSocket::readyRead, &router, [&] {
        while (router.hasPendingDatagrams()) {
            QByteArray d(int(router.pendingDatagramSize()), 0);
            QHostAddress src;
            router.readDatagram(d.data(), d.size(), &src);
            if (d.startsWith("M-SEARCH") && !d.contains("HOST: 239.255.255.250:1900")) {
                ++unicast;
                from.insert(QHostAddress(src.toIPv4Address()).toString());
            }
        }
    });
    QList<QPair<QString, QHostAddress>> list;
    for (int i = 0; i < adapters.size(); ++i) list << qMakePair(QStringLiteral("a%1").arg(i), QHostAddress(adapters[i]));
    PortMapper m;
    m.setTestSsdp(list, QHostAddress::LocalHost, deadUdpPort());
    m.setTestUnicastPort(router.localPort());
    m.setTestNatPmp(QHostAddress(gateway), deadUdpPort());   // the gateway; NAT-PMP is off below
    m.setTestInternalClient(QStringLiteral("192.168.1.20"));
    m.setTestRetryScale(0.1);
    m.setEnabled(true, false);
    m.setWanted({want(QStringLiteral("TCP"), 6346)});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("TCP"), 6346).result), int(PortMapping::Failed), 10000);
    QTest::qWait(200);
    QCOMPARE(m.router().unicastSent, 3 * perRound);   // three rounds
    QCOMPARE(unicast, gateway.startsWith(QLatin1String("127.")) ? 3 * perRound : 0);
    if (perRound) QCOMPARE(from, QSet<QString>{QStringLiteral("127.0.0.1")});
    QCOMPARE(m.router().unicastTried, perRound > 0);
}

// nobody answers the search; the router's own announcement (NOTIFY ssdp:alive) heals it
void TstDiag::passiveAnnouncement()
{
    FakeIgd igd;
    const quint16 notifyPort = deadUdpPort();
    PortMapper m;
    m.setTestSsdp({{QStringLiteral("WiFi"), QHostAddress::LocalHost}}, QHostAddress::LocalHost, deadUdpPort());
    m.setTestNotifyPort(notifyPort);
    m.setTestNatPmp(QHostAddress::LocalHost, deadUdpPort());
    m.setTestInternalClient(QStringLiteral("192.168.1.20"));
    m.setTestRetryScale(0.1);
    m.setEnabled(true, false);
    m.setWanted({want(QStringLiteral("UDP"), 6346)});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("UDP"), 6346).result), int(PortMapping::Failed), 8000);
    QVERIFY(mappingOf(m, QStringLiteral("UDP"), 6346).error.startsWith(QLatin1String("No router answered;")));
    QVERIFY(m.router().notifyListening);
    QUdpSocket tx;
    tx.writeDatagram("NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nNT: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n"
                     "NTS: ssdp:alive\r\nUSN: uuid:fake::urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\nLOCATION: "
                     + igd.descriptionUrl().toString().toLatin1() + "\r\n\r\n", QHostAddress::LocalHost, notifyPort);
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("UDP"), 6346).result), int(PortMapping::Mapped), 8000);
    QCOMPARE(m.router().foundBy, QStringLiteral("announcement"));
}

// [i2p-1] the last port goes at runtime (a network changed to "only over I2P"): the socket on the announcement port
// closes and an announcement then starts no search
void TstDiag::quietWhenNoPortIsWanted()
{
    FakeIgd igd;
    const quint16 notifyPort = deadUdpPort();
    PortMapper m;
    m.setTestSsdp({{QStringLiteral("WiFi"), QHostAddress::LocalHost}}, QHostAddress::LocalHost, deadUdpPort());
    m.setTestNotifyPort(notifyPort);
    m.setTestNatPmp(QHostAddress::LocalHost, deadUdpPort());
    m.setTestInternalClient(QStringLiteral("192.168.1.20"));
    m.setTestRetryScale(0.1);
    m.setEnabled(true, true);
    m.setWanted({want(QStringLiteral("UDP"), 6346)});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("UDP"), 6346).result), int(PortMapping::Failed), 8000);
    QVERIFY(m.router().notifyListening);
    m.setWanted({});
    QTest::qWait(300);
    QUdpSocket probe;
    QVERIFY2(probe.bind(QHostAddress::LocalHost, notifyPort, QUdpSocket::DontShareAddress), "the announcement port is still open");
    probe.close();
    QUdpSocket tx;
    tx.writeDatagram("NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nNT: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n"
                     "NTS: ssdp:alive\r\nUSN: uuid:fake::urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\nLOCATION: "
                     + igd.descriptionUrl().toString().toLatin1() + "\r\n\r\n", QHostAddress::LocalHost, notifyPort);
    QTest::qWait(1500);
    QVERIFY(!m.router().searching);
    QVERIFY(m.router().foundBy != QLatin1String("announcement"));
}

// [i2p-2] the last port let go (switched to "only over I2P") while the search for the router runs and nobody answers:
// from that moment on not one more packet goes to the router (the NAT-PMP repeats went on for 3.75 s, the UPnP ones
// for 1 s, and a test of the switch saw one NAT-PMP packet afterwards)
void TstDiag::quietAtOnceWhenNothingIsWanted()
{
    QUdpSocket gw, ssdp;   // a router that hears everything and answers nothing
    QVERIFY(gw.bind(QHostAddress::LocalHost, 0));
    QVERIFY(ssdp.bind(QHostAddress::LocalHost, 0));
    int pmp = 0, searches = 0;
    // loopback datagrams are in the socket when writeDatagram() returns: read at once, the count is exact
    const auto drain = [&] {
        for (auto [sock, n] : {std::pair<QUdpSocket *, int *>{&gw, &pmp}, std::pair<QUdpSocket *, int *>{&ssdp, &searches}})
            while (sock->hasPendingDatagrams()) {
                QByteArray d(int(sock->pendingDatagramSize()), 0);
                sock->readDatagram(d.data(), d.size());
                ++*n;
            }
    };
    PortMapper m;
    m.setTestSsdp({{QStringLiteral("WiFi"), QHostAddress::LocalHost}}, QHostAddress::LocalHost, ssdp.localPort());
    m.setTestNotifyPort(deadUdpPort());
    m.setTestNatPmp(QHostAddress::LocalHost, gw.localPort());
    m.setTestInternalClient(QStringLiteral("192.168.1.20"));
    m.setEnabled(true, true);   // the real repeat times
    m.setWanted({want(QStringLiteral("UDP"), 6346)});
    QVERIFY(QTest::qWaitFor([&] { drain(); return pmp >= 1 && searches >= 1; }, 5000));
    QVERIFY(m.router().searching);
    m.setWanted({});
    drain();
    const int pmpAt = pmp, searchesAt = searches;
    QTest::qWait(5000);   // longer than every repeat (NAT-PMP: 0.25 + 0.5 + 1 + 2 s)
    drain();
    QVERIFY2(pmp == pmpAt && searches == searchesAt, qPrintable(QStringLiteral("after nothing was wanted: %1 NAT-PMP, %2 UPnP searches")
                                                                   .arg(pmp - pmpAt).arg(searches - searchesAt)));
    QVERIFY(!m.router().searching);
    QVERIFY(m.mappings().isEmpty());
}

// the description remembered from the last start is tried first and ends the search early
void TstDiag::cacheShortcut()
{
    FakeIgd igd;
    PortMapper m;
    m.setTestSsdp({{QStringLiteral("WiFi"), QHostAddress::LocalHost}}, QHostAddress::LocalHost, deadUdpPort());
    m.setTestNatPmp(QHostAddress::LocalHost, deadUdpPort());
    m.setTestInternalClient(QStringLiteral("192.168.1.20"));
    m.setTestRetryScale(1.0);   // a 3 s search: the shortcut must be faster
    QVariantMap entry;
    entry.insert(QStringLiteral("location"), igd.descriptionUrl().toString());
    QVariantMap cache;
    cache.insert(QStringLiteral("127.0.0.1"), entry);
    m.setCache(cache);
    QElapsedTimer t;
    t.start();
    m.setEnabled(true, false);
    m.setWanted({want(QStringLiteral("TCP"), 6699)});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("TCP"), 6699).result), int(PortMapping::Mapped), 8000);
    QVERIFY2(t.elapsed() < 2500, qPrintable(QString::number(t.elapsed())));
    QVERIFY(m.router().cacheTried);
    QVERIFY(m.router().cacheWorked);
    QCOMPARE(m.router().foundBy, QStringLiteral("cache"));
}

void TstDiag::nothingAnsweredText()
{
    PortMapper m;
    m.setTestSsdp({{QStringLiteral("WiFi"), QHostAddress::LocalHost}}, QHostAddress::LocalHost, deadUdpPort());
    m.setTestNatPmp(QHostAddress::LocalHost, deadUdpPort());
    m.setTestRetryScale(0.1);
    m.setTestWindowsFallback(false);   // as on Windows when the system knows no router either
    m.setEnabled(true, true);
    m.setWanted({want(QStringLiteral("TCP"), 6346), want(QStringLiteral("UDP"), 6346)});
    QTRY_COMPARE_WITH_TIMEOUT(int(mappingOf(m, QStringLiteral("TCP"), 6346).result), int(PortMapping::Failed), 8000);
    const RouterInfo r = m.router();
    QVERIFY(r.winTried);
    QCOMPARE(r.winResult, QStringLiteral("Windows found no UPnP router either"));
    const QString err = mappingOf(m, QStringLiteral("TCP"), 6346).error;
    QVERIFY2(err.startsWith(QLatin1String("No router answered; UPnP: no UPnP router answered (a firewall on this computer can hide the router's answer); NAT-PMP: no answer")), qPrintable(err));
    QVERIFY(!err.contains(QLatin1String("((")));
    DiscoveryFacts f;
    f.adapters = r.adapters;
    f.answers = r.adapterAnswers;
    f.gateway = QStringLiteral("192.168.1.1");
    f.unicastTried = true;
    f.notifyListening = true;
    f.natPmpResult = QStringLiteral("no answer from 192.168.1.1");
    f.winTried = true;
    f.winFoundNone = true;
    f.winResult = r.winResult;
    QString t = discoveryFailureText(f);
    QVERIFY2(t.startsWith(QLatin1String("OctoMX searched for a UPnP router on 1 adapter (WiFi 127.0.0.1), asked the gateway 192.168.1.1 directly, "
                                        "listened for router announcements, asked Windows (Windows found no UPnP router either), asked NAT-PMP")), qPrintable(t));
    QVERIFY(t.contains(QLatin1String("Likely reason: Windows itself found no UPnP router either")));
    QVERIFY(t.contains(QLatin1String("What to do: enable UPnP in your router (192.168.1.1)")));
    // a Public network without an OctoMX rule: that is named
    f.firewallChecked = f.firewallOn = true;
    f.firewallProfiles = QStringLiteral("Public");
    t = discoveryFailureText(f);
    QVERIFY(t.contains(QLatin1String("Windows treats this network as Public")));
    // with an allow rule the firewall is not blamed
    f.firewallAllowRules = 1;
    t = discoveryFailureText(f);
    QVERIFY(!t.contains(QLatin1String("firewall"), Qt::CaseInsensitive));
    // other devices answered: the search works, UPnP is off in the router
    f.answers = {3};
    f.winFoundNone = false;
    QVERIFY(discoveryFailureText(f).contains(QLatin1String("Other devices answered")));
    QVERIFY(!discoveryFailureText(f).contains(QChar(0x2014)));
}

void TstDiag::summaryReasons()
{
    auto item = [](const QString &id, DiagLevel lv, const QString &result) {
        DiagItem i;
        i.id = id;
        i.level = lv;
        i.result = mx::ShownText::untyped(result);
        return i;
    };
    DiagGroup gen;
    gen.id = QStringLiteral("general");
    gen.title = QStringLiteral("General");
    gen.level = DiagLevel::Limited;
    gen.items << item(QStringLiteral("general.router"), DiagLevel::Limited, QStringLiteral("Not found"));
    DiagGroup ed;
    ed.id = QStringLiteral("net.eD2k");
    ed.title = QStringLiteral("eD2k");
    ed.net = Net::ED2K;
    ed.level = DiagLevel::Limited;
    ed.items << item(QStringLiteral("ed2k.reach.tcp"), DiagLevel::Limited, QStringLiteral("No"));
    QString s = reportSummary({gen, ed}).sentence;
    QVERIFY2(s.contains(QLatin1String("on eD2k (slower, fewer sources): no router answered the port mapping requests, see General.")), qPrintable(s));
    QVERIFY(!s.contains(QLatin1String("not your internet router")));
    gen.items[0].result = mx::ShownText::untyped(QStringLiteral("Home Router (at 192.168.1.1)"));
    gen.items[0].level = DiagLevel::Ok;
    gen.level = DiagLevel::Ok;
    ed.items << item(QStringLiteral("ed2k.blocked"), DiagLevel::Limited, QStringLiteral("Blocked before the router"));
    s = reportSummary({gen, ed}).sentence;
    QVERIFY2(s.contains(QLatin1String("the router forwards the ports, but something before it blocks them")), qPrintable(s));
    QVERIFY(looksVirtualAdapter(QStringLiteral("{x}"), QStringLiteral("Office Wintun Userspace Tunnel")));
    QVERIFY(looksVirtualAdapter(QStringLiteral("{x}"), QStringLiteral("VMware Network Adapter VMnet8")));
    QVERIFY(!looksVirtualAdapter(QStringLiteral("{x}"), QStringLiteral("HOME_PC")));   // unknown: not guessed
}

// [fw-ui] what is said of a network others cannot reach: the summary's second sentence (only with files to share),
// the rows that are good news only while others can reach us, and nothing of it while the ports are open
void TstDiag::closedToOthersRules()
{
    auto item = [](const QString &id, DiagLevel lv, const QString &result) {
        DiagItem i;
        i.id = id;
        i.level = lv;
        i.result = mx::ShownText::untyped(result);
        return i;
    };
    auto group = [](Net n, const QList<DiagItem> &items) {
        DiagGroup g;
        g.id = QStringLiteral("net.") + netName(n);
        g.title = netName(n);
        g.net = n;
        g.level = DiagLevel::Ok;
        for (const DiagItem &i : items) g.level = diagWorse(g.level, i.level);
        g.items = items;
        return g;
    };
    DiagGroup gen;
    gen.id = QStringLiteral("general");
    gen.title = QStringLiteral("General");
    gen.level = DiagLevel::Ok;
    gen.items << item(QStringLiteral("general.router"), DiagLevel::Ok, QStringLiteral("Home Router (at 192.168.1.1)"));
    QList<DiagGroup> gs{gen,
                        group(Net::Kad, {item(QStringLiteral("kad.reach.tcp"), DiagLevel::Limited, QStringLiteral("No")),
                                         item(QStringLiteral("kad.buddy"), DiagLevel::Ok, QStringLiteral("Yes"))}),
                        group(Net::Soulseek, {item(QStringLiteral("soulseek.reach.tcp"), DiagLevel::Limited, QStringLiteral("No"))}),
                        group(Net::Rats, {item(QStringLiteral("rats.reach.tcp"), DiagLevel::Limited, QStringLiteral("No"))})};
    const QString first = QStringLiteral("Works, but you cannot be reached from the internet on Kad, Soulseek, Rats (slower, fewer sources).");
    QCOMPARE(QString(reportSummary(gs, 3).sentence),
             first.chopped(1) + QStringLiteral(". Others can hardly get your shared files: Kad through your buddy, Soulseek only to users whose "
                                               "port is open. Forward the ports named under each network below."));   // not the index network
    QCOMPARE(QString(reportSummary(gs, 0).sentence), first);   // nothing shared: as before
    // the rows: a buddy is good news, the Published row needs its time, the eD2k offer with a LowID is a limit
    ReachFacts kad;
    kad.net = Net::Kad;
    kad.tcp = Reach::No;
    kad.hasTcp = true;
    QList<DiagItem> rows{item(QStringLiteral("kad.buddy"), DiagLevel::Ok, QStringLiteral("No")),
                         item(QStringLiteral("kad.publish"), DiagLevel::Ok, QStringLiteral("0 of 13 files"))};
    QList<DiagItem> r = rows;
    markReachLimits(r, kad, 300);
    QCOMPARE(r[0].level, DiagLevel::Limited);
    QVERIFY(!r[0].explain.isEmpty());
    QCOMPARE(r[1].level, DiagLevel::Ok);   // 5 minutes: the buddy search has just begun
    r = rows;
    markReachLimits(r, kad, 600);
    QCOMPARE(r[1].level, DiagLevel::Limited);
    r = rows;
    kad.kadBuddy = true;
    r[0].result = mx::ShownText::untyped(QStringLiteral("Yes"));
    markReachLimits(r, kad, 3600);
    QCOMPARE(r[0].level, DiagLevel::Ok);
    QCOMPARE(r[1].level, DiagLevel::Ok);
    r = rows;
    kad.kadBuddy = false;
    kad.tcp = Reach::Yes;   // open: nothing changes
    markReachLimits(r, kad, 3600);
    QCOMPARE(r[0].level, DiagLevel::Ok);
    QCOMPARE(r[1].level, DiagLevel::Ok);
    ReachFacts ed;
    ed.net = Net::ED2K;
    ed.tcp = Reach::No;
    ed.hasTcp = true;
    QList<DiagItem> er{item(QStringLiteral("ed2k.id"), DiagLevel::Limited, QStringLiteral("LowID")),
                       item(QStringLiteral("ed2k.offer"), DiagLevel::Ok, QStringLiteral("13 of 13 files offered"))};
    markReachLimits(er, ed, 0);
    QCOMPARE(er[0].level, DiagLevel::Limited);
    QCOMPARE(er[1].level, DiagLevel::Limited);
    // the words of the rows: none where the row says it already, "(UDP open)" when UDP comes in
    QVERIFY(reachRowWords(ed).isNull());
    ReachFacts bt;
    bt.net = Net::BitTorrent;
    bt.tcp = Reach::No;
    bt.udp = Reach::Yes;
    bt.hasTcp = true;
    QCOMPARE(reachRowWords(bt).english(), QStringLiteral("firewalled (UDP open)"));
    bt.udp = Reach::Unknown;
    QCOMPARE(reachRowWords(bt).english(), QStringLiteral("firewalled"));
    bt.tcp = Reach::Unknown;
    QVERIFY(!closedToOthers(bt));   // not known is not closed
}

// a new search clears the router info; mappings made before must still be removed at shutdown
void TstDiag::shutdownDuringSearchRemovesMappings()
{
    FakeIgd igd;
    PortMapper m;
    m.setTestDescriptionUrl(igd.descriptionUrl());
    m.setTestInternalClient(QStringLiteral("192.168.1.20"));
    m.setTestRetryScale(0.01);
    m.setEnabled(true, false);
    m.setWanted({want(QStringLiteral("TCP"), 51000), want(QStringLiteral("UDP"), 51000)});
    QTRY_COMPARE_WITH_TIMEOUT(int(igd.table.size()), 2, 8000);
    QTRY_COMPARE(int(mappingOf(m, QStringLiteral("UDP"), 51000).result), int(PortMapping::Mapped));
    m.refresh();               // searching again (as every 30 s on a network change, or Test Now)
    QVERIFY(m.router().searching);
    m.shutdown(3000);
    QCOMPARE(int(igd.table.size()), 0);
}

QTEST_MAIN(TstDiag)
#include "tst_diag.moc"
