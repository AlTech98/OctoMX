// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of I2P from a router's own lines (this program plays the router, --router): the figures, the
// counters, the contacts, what an old, broken or very long line gives, the user's own router. And that reading the map
// sends nothing: not to the router, not to the bridge, not to anybody.
#include "fake_sam.h"
#include "net_record.h"

#include "mx/i2p.h"
#include "mx/maps/i2p_map.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtTest/QtTest>

#include <cstdio>
#include <iostream>
#include <string>

namespace k = mx::keys;
namespace f = mx::i2pmap::figure;
namespace c = mx::i2pmap::counter;
using mx::i2pmap::Figures;

static const char kLine[] = "state routers=812 in=6 out=7 transit=14 online=1 clock=ok net=firewalled down=9000 up=8000 passed=123456";

static void append(const std::string &line)
{
    QFile seen(QStringLiteral("seen.txt"));
    if (seen.open(QIODevice::Append)) seen.write(QByteArray::fromStdString(line) + '\n');
}

// writes down everything it is told; "bandwidth 99": it ends
static int router()
{
    std::string line;
    while (std::getline(std::cin, line) && !line.empty() && line != "\r") append(line);
    std::printf("sam 4321\n%s\n", kLine);
    std::fflush(stdout);
    while (std::getline(std::cin, line)) {
        append(line);
        if (line.rfind("bandwidth 99", 0) == 0) return 7;
    }
    return 0;
}

class TstI2pMap : public QObject {
    Q_OBJECT
    QString m_dir;
    QByteArray seen() const
    {
        QFile s(m_dir + QStringLiteral("/i2p/seen.txt"));
        return s.open(QIODevice::ReadOnly) ? s.readAll() : QByteArray();
    }
    static mx::MapNode contact(const QString &id, const QString &address)
    {
        mx::MapNode n;
        n.id = id;
        n.address = address;
        return n;
    }

private slots:
    void init()
    {
        m_dir = QCoreApplication::applicationDirPath() + QStringLiteral("/i2p-map-test");
        QDir(m_dir).removeRecursively();
        QDir().mkpath(m_dir + QStringLiteral("/i2p"));
    }
    void cleanupTestCase() { QDir(m_dir).removeRecursively(); }

    void lines()
    {
        const Figures now = Figures::fromLine(QString::fromLatin1(kLine));
        QCOMPARE(now.routers, 812);
        QCOMPARE(now.in, 6);
        QCOMPARE(now.out, 7);
        QCOMPARE(now.transit, 14);
        QCOMPARE(now.down, 9000);
        QCOMPARE(now.up, 8000);
        QCOMPARE(now.passed, 123456);
        QCOMPARE(int(now.reach), int(mx::i2pmap::Firewalled));
        // an older router says less
        const Figures old = Figures::fromLine(QStringLiteral("state in=3 out=3 clock=ok"));
        QCOMPARE(old.in, 3);
        QCOMPARE(old.routers, -1);
        QCOMPARE(old.passed, -1);
        QCOMPARE(int(old.reach), int(mx::i2pmap::NotKnown));
        // broken ones: what is no number is not known
        const Figures bad = Figures::fromLine(QStringLiteral("state routers= in=-4 out=x transit=99999999999999999999 =5 net down==3 up=7"));
        for (const qint64 v : {bad.routers, bad.in, bad.out, bad.transit, bad.down}) QCOMPARE(v, -1);
        QCOMPARE(bad.up, 7);
        for (const QString &none : {QString(), QStringLiteral("sam 4321"), QStringLiteral("stated in=3"),
                                    QStringLiteral("state in=3 ") + QString(5000, QLatin1Char('x'))})
            QCOMPARE(Figures::fromLine(none).in, -1);
    }

    void fromTheRouter()
    {
        mx::SimpleSettings s;
        s.setValue(QString(k::i2p::Enabled), true);
        s.setValue(QString(k::i2p::Trackers), QStringList{QStringLiteral("http://tracker.example.i2p/a"), QStringLiteral("http://tracker.example.i2p/a"),
                                                          QStringLiteral("http://192.0.2.7/announce"), QString()});
        mx::I2p i(&s, m_dir);
        QVERIFY(i.hasMap());
        QVERIFY(i.mapCounters().isEmpty());      // no router: a gap
        i.setProgram(QCoreApplication::applicationFilePath(), {QStringLiteral("--router")});
        i.setActive(true);
        QTRY_VERIFY(i.ready());
        mx::NetworkMap m = i.networkMap();
        QCOMPARE(m.figures.value(f::Routers).toLongLong(), 812);
        QCOMPARE(m.figures.value(f::In).toLongLong(), 6);
        QCOMPARE(m.figures.value(f::Out).toLongLong(), 7);
        QCOMPARE(m.figures.value(f::Transit).toLongLong(), 14);
        QCOMPARE(m.figures.value(f::Reach).toInt(), int(mx::i2pmap::Firewalled));
        QCOMPARE(m.figures.value(f::Passed).toLongLong(), 123456);
        QCOMPARE(m.figures.value(f::OwnRouter).toBool(), false);
        QHash<QString, qint64> levels;
        for (const mx::MapCounter &x : i.mapCounters()) {
            QVERIFY(x.level);
            levels.insert(x.name, x.value);
        }
        QCOMPARE(levels, (QHash<QString, qint64>{{c::Routers, 812}, {c::In, 6}, {c::Out, 7}, {c::Transit, 14}}));
        // the trackers inside I2P, each once; the open one is none of them
        QCOMPARE(m.nodes.size(), 1);
        QCOMPARE(m.nodes.first().address, QStringLiteral("tracker.example.i2p"));
        QCOMPARE(m.nodes.first().kind, int(mx::i2pmap::Tracker));

        // the contacts of the OctoMX network: an open address is never taken over
        const QString inside = QString(52, QLatin1Char('a')) + QStringLiteral(".b32.i2p");
        auto *owner = new QObject(this);
        i.setMapContacts(owner, [&] {
            return QList<mx::MapNode>{contact(QStringLiteral("a"), inside), contact(QStringLiteral("b"), QStringLiteral("192.0.2.1:6699")),
                                      contact(QStringLiteral("c"), QString())};
        });
        m = i.networkMap();
        QCOMPARE(m.nodes.size(), 2);
        QCOMPARE(m.nodes.first().address, inside);
        QCOMPARE(m.nodes.first().kind, int(mx::i2pmap::Contact));
        delete owner;
        QCOMPARE(i.networkMap().nodes.size(), 1);

        // the router ends: its figures go with it
        s.setValue(QString(k::i2p::PassKBps), 99);
        QTRY_COMPARE(i.status().state, mx::I2pStatus::Error);
        QVERIFY(!i.networkMap().figures.contains(f::In));
        QVERIFY(i.mapCounters().isEmpty());
        i.setActive(false);
    }

    void readingSendsNothing()
    {
        mx::SimpleSettings s;
        s.setValue(QString(k::i2p::Enabled), true);
        s.setValue(QString(k::i2p::Trackers), QStringList{QStringLiteral("http://tracker.example.i2p/a")});
        mx::I2p i(&s, m_dir);
        i.setProgram(QCoreApplication::applicationFilePath(), {QStringLiteral("--router")});
        i.setActive(true);
        QTRY_VERIFY(i.ready());
        const QByteArray told = seen();
        QVERIFY(!told.isEmpty());
        netrecord::clear();
        for (int n = 0; n < 500; ++n) {
            QVERIFY(!i.networkMap().figures.isEmpty());
            QVERIFY(!i.mapCounters().isEmpty());
        }
        QTest::qWait(500);
        QCOMPARE(seen(), told);                  // the router was told nothing
        QCOMPARE(netrecord::all(), QStringList());
        i.setActive(false);
    }

    void ownRouter()
    {
        i2ptest::FakeSam sam;
        mx::SimpleSettings s;
        s.setValue(QString(k::i2p::Enabled), true);
        s.setValue(QString(k::i2p::OwnRouter), sam.address());
        mx::I2p i(&s, m_dir);
        i.setActive(true);
        QTRY_VERIFY(i.ready());
        netrecord::clear();
        const mx::NetworkMap m = i.networkMap();
        QCOMPARE(m.figures.value(f::OwnRouter).toBool(), true);
        QCOMPARE(m.figures.size(), 1);           // it tells none of the others
        QVERIFY(i.mapCounters().isEmpty());
        QTest::qWait(200);
        QCOMPARE(netrecord::all(), QStringList());
        i.setActive(false);
    }

    // the source of the router still writes every name we read
    void theRealLine()
    {
        QFile src(QStringLiteral(MX_ROUTER_SOURCE));
        QVERIFY(src.open(QIODevice::ReadOnly));
        const QByteArray text = src.readAll();
        for (const char *name : {"routers=", "in=", "out=", "transit=", "net=", "down=", "up=", "passed="})
            QVERIFY2(text.contains(QByteArray("state ") + name) || text.contains(QByteArray(" ") + name), name);
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--router"))) return router();
    TstI2pMap t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_i2p_map.moc"
