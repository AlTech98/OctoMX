// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The shared parts of the networks' maps: the canvas (what is where, when it draws, clicks), the drawing helpers
// and the panes. Each network's view has a test of its own.
#include <QtGui/QPainter>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>

#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"

using namespace mx;
using namespace mx::ui;

class TstMapCanvas : public QObject {
    Q_OBJECT
private slots:
    void drawsOnlyWhenSomethingChanged()
    {
        MapCanvas c;
        c.resize(S(300), S(200));
        c.setPainter([](QPainter &p, const QRect &r, QList<MapHit> &hits) {
            const QRectF big = mapdraw::dot(&p, r.center(), S(60), Qt::green);
            const QRectF small = mapdraw::dot(&p, r.center(), S(10), Qt::red);
            hits << MapHit{QStringLiteral("big"), big, QStringLiteral("a big one")} << MapHit{QStringLiteral("small"), small, QString()};
        });
        c.show();
        QVERIFY(QTest::qWaitForWindowExposed(&c));
        QTRY_VERIFY(c.draws() > 0);
        const int before = c.draws();
        c.setSelected(QStringLiteral("small"));
        c.grab();
        QCOMPARE(c.draws(), before);              // the ring is drawn over the kept picture
        c.refresh();
        c.grab();
        QCOMPARE(c.draws(), before + 1);
        // clicks: the smallest one under the mouse, nothing beside them
        QSignalSpy picked(&c, &MapCanvas::picked), menu(&c, &MapCanvas::menuAt), opened(&c, &MapCanvas::activated);
        const QPoint mid = c.contentsRect().center();
        QTest::mouseClick(&c, Qt::LeftButton, {}, mid);
        QTest::mouseClick(&c, Qt::LeftButton, {}, mid + QPoint(S(22), 0));
        QTest::mouseClick(&c, Qt::LeftButton, {}, QPoint(S(6), S(6)));
        QCOMPARE(picked.count(), 3);
        QCOMPARE(picked.at(0).at(0).toString(), QStringLiteral("small"));
        QCOMPARE(picked.at(1).at(0).toString(), QStringLiteral("big"));
        QCOMPARE(picked.at(2).at(0).toString(), QString());
        QTest::mouseDClick(&c, Qt::LeftButton, {}, mid);
        QCOMPARE(opened.count(), 1);
        QContextMenuEvent e(QContextMenuEvent::Mouse, mid, c.mapToGlobal(mid));
        QCoreApplication::sendEvent(&c, &e);
        QCOMPARE(menu.at(0).at(0).toString(), QStringLiteral("small"));
        // a sentence instead of the picture: nothing is there to click
        c.setMessage(QStringLiteral("Kad is switched off."));
        QVERIFY(c.hits().isEmpty());
        c.setMessage(QString());
        QCOMPARE(c.hits().size(), 2);
    }

    void placesStayTheSame()
    {
        const QByteArray place = QByteArray::fromHex("0fffffffffffffff");
        QCOMPARE(mapdraw::sharedBits(place), 4);
        QCOMPARE(mapdraw::sharedBits(QByteArray(8, '\0')), 64);
        QCOMPARE(mapdraw::sharedBits(QByteArray::fromHex("80")), 0);
        const double a = mapdraw::angleOf({}, QStringLiteral("192.0.2.1:4672"));
        QCOMPARE(a, mapdraw::angleOf({}, QStringLiteral("192.0.2.1:4672")));
        QVERIFY(a >= 0 && a < 6.2832);
        QVERIFY(a != mapdraw::angleOf({}, QStringLiteral("192.0.2.2:4672")));
        // by id: spread over the whole circle
        QList<int> quarter(4);
        for (int i = 0; i < 400; ++i) ++quarter[int(mapdraw::angleOf({}, QStringLiteral("192.0.2.%1:4672").arg(i)) / 6.2832 * 4)];
        for (int q : std::as_const(quarter)) QVERIFY2(q > 60 && q < 140, qPrintable(QString::number(q)));
        QCOMPARE(mapdraw::angleOf(QByteArray::fromHex("8000000000000000"), QString()), M_PI);
        QCOMPARE(mapdraw::angleOf(QByteArray::fromHex("0800000000000000"), QString(), 4), M_PI);
    }

    void aWildClaimIsNoLargerThanTheLargestDot()
    {
        QCOMPARE(mapdraw::sizeOf(-1, 100, 4, 20), 4.0);
        QCOMPARE(mapdraw::sizeOf(Q_INT64_C(9000000000000000000), 1000, 4, 20), 20.0);
        QVERIFY(mapdraw::sizeOf(10, 1000, 4, 20) < mapdraw::sizeOf(100, 1000, 4, 20));
        QCOMPARE(mapdraw::niceMax(1), 1);
        QCOMPARE(mapdraw::niceMax(21), 50);
        QCOMPARE(mapdraw::niceMax(500), 500);
    }

    void labelsDoNotMeet()
    {
        QPixmap pm(S(200), S(60));
        QPainter p(&pm);
        mapdraw::Labels l(&p, pm.rect());
        const QRectF d(S(90), S(20), S(8), S(8));
        l.block(d);
        int put = 0;
        for (int i = 0; i < 30; ++i) put += l.put(d, QStringLiteral("a node's name"), Qt::white) ? 1 : 0;
        QVERIFY2(put >= 1 && put <= 4, qPrintable(QString::number(put)));
        QVERIFY(!l.put(d, QString(200, QLatin1Char('w')), Qt::white));   // would leave the picture
    }

    void chartsStayInTheirPane()
    {
        for (const QSize s : {SS(320, 160), SS(90, 40), SS(8, 8), QSize(0, 0)}) {
            QImage im(s.expandedTo(QSize(1, 1)) + QSize(20, 20), QImage::Format_RGB32);
            im.fill(Qt::blue);
            QPainter p(&im);
            const QRect r(QPoint(10, 10), s);
            QList<MapHit> hits;
            QList<mapdraw::Bar> rows;
            for (int i = 0; i < 40; ++i)
                rows << mapdraw::Bar{QStringLiteral("server %1").arg(i), QString::number(i), QString(), {i * 100, 40}, {QString(keys::colors::Available), QString(keys::colors::ServerConnecting)}, i == 0};
            p.setClipRect(im.rect());
            mapdraw::bars(&p, r, rows, false, &hits);
            mapdraw::bars(&p, r, rows, true, nullptr);
            mapdraw::bars(&p, r, {}, true, nullptr);
            MapHistory h;
            h.values.insert(QStringLiteral("a"), {1, 5, -1, 7, 3});
            mapdraw::history(&p, r, h, {{QStringLiteral("a"), QString(keys::colors::Available), 6}, {QStringLiteral("none"), QString(keys::colors::Available), 0}});
            mapdraw::history(&p, r, MapHistory(), {});
            p.end();
            QVERIFY(!hits.isEmpty());
            if (s.height() < S(100)) continue;
            for (int x = 0; x < im.width(); ++x)       // the margin around it is untouched
                for (int y : {2, im.height() - 3}) QCOMPARE(im.pixelColor(x, y), QColor(Qt::blue));
            for (const MapHit &hit : std::as_const(hits)) QVERIFY(QRectF(r).contains(hit.area));
        }
    }

    void theLegendGoesToASecondLine()
    {
        MapPane pane(QStringLiteral("Contacts by distance"), new MapCanvas);
        pane.setLegend({{QString(keys::colors::Available), QStringLiteral("answered"), mapdraw::Shape::Full},
                        {QString(keys::colors::ServerConnecting), QStringLiteral("not asked yet"), mapdraw::Shape::Ring}});
        pane.show();
        pane.resize(S(600), S(200));
        QCOMPARE(pane.headHeight(), S(17));
        pane.resize(S(200), S(200));
        QCOMPARE(pane.headHeight(), S(32));
        QCOMPARE(pane.content()->geometry(), QRect(0, S(32), S(200), S(168)));
        QVERIFY(!pane.grab().isNull());
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapCanvas t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_canvas.moc"
