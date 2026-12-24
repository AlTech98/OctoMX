// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Http" of the Networks page (ui/pages/maps/view_http.cpp) with the demo core: its columns, sorting by
// number, colours, Hide Addresses, and that it has a list and no picture.
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QPushButton>

#include "mx/maps/http_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/list_view.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"
#include "uib_helpers.h"

using namespace mx;
using namespace mx::ui;

class TstMapHttp : public QObject {
    Q_OBJECT
    enum Column { Server, Connections, Errors, State };
    QTemporaryDir m_dir;
    uib::App m_app;
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::Http); }
    QString cell(const QString &id, int column) const { return tab()->model()->indexOf(id).siblingAtColumn(column).data().toString(); }

private slots:
    void initTestCase()
    {
        m_app.start(m_dir.path());
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("http")));
    }
    void cleanupTestCase() { m_app.stop(); }

    void theList()
    {
        QVERIFY(httpTabReady());
        const ServerModel *m = tab()->model();
        QCOMPARE(m->rowCount(), int(m_app.core->network()->servers(Net::Http).size()));
        QVERIFY(m->rowCount() >= 8);
        QStringList titles;
        for (int c = 0; c < m->columnCount(); ++c) titles << m->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
        QCOMPARE(titles, (QStringList{QStringLiteral("Server"), QStringLiteral("Connections"), QStringLiteral("Errors"), QStringLiteral("State")}));
        const QString full = QStringLiteral("mirror.example.net:443");
        QCOMPARE(cell(full, Server), QStringLiteral("mirror.example.net"));
        QCOMPARE(cell(full, Connections), QStringLiteral("4 of 4"));
        QCOMPARE(cell(full, Errors), QString());
        QCOMPARE(cell(full, State), QStringLiteral("Transferring, 3 requests wait for your own limit"));
        QCOMPARE(cell(QStringLiteral("films.example.org:443"), Errors), QStringLiteral("2"));
        QCOMPARE(cell(QStringLiteral("films.example.org:443"), State), QStringLiteral("Transferring, the server allows no more connections"));
        QCOMPARE(cell(QStringLiteral("192.0.2.80:8080"), Server), QStringLiteral("192.0.2.80:8080"));
        for (int r = 0; r < m->rowCount(); ++r)
            for (int c : {int(Server), int(Connections), int(State)}) QVERIFY(!m->index(r, c).data().toString().isEmpty());
    }

    void noPicture()
    {
        QVERIFY(!m_app.core->network()->maps().contains(Net::Http));
        QVERIFY(tab()->findChild<QPushButton *>(QStringLiteral("btnMapPause_http"))->isHidden());
        QVERIFY(tab()->findChild<QPushButton *>(QStringLiteral("btnNetSettings_http"))->isVisible());
    }

    void sortedByNumber()
    {
        MxListView *l = tab()->findChild<MxListView *>(QStringLiteral("serverList_http"));
        l->model()->sort(Connections, Qt::DescendingOrder);
        int last = 99;
        for (int r = 0; r < l->model()->rowCount(); ++r) {
            const int n = httpmap::useOf(tab()->model()->rowAt(l->mapToSource(l->model()->index(r, 0))).server).used;
            QVERIFY(n <= last);
            last = n;
        }
        QCOMPARE(l->model()->index(0, Server).data().toString(), QStringLiteral("mirror.example.net"));
        l->model()->sort(-1);
    }

    void colours()
    {
        auto of = [this](const char *id) {
            return tab()->model()->indexOf(QString::fromLatin1(id)).data(Qt::ForegroundRole).value<QColor>();
        };
        QCOMPARE(of("mirror.example.net:443"), color(keys::colors::ServerConnected));
        QCOMPARE(of("files.example.com:443"), color(keys::colors::ServerConnecting));
        QCOMPARE(of("archive.example.org:443"), color(keys::colors::ServerDisconnected));   // it failed
        QCOMPARE(of("music.example.org:443"), color(ckeys::ListInactive));                  // it is only not used
    }

    void hiddenAddresses()
    {
        page()->setAddressesHidden(true);
        const ServerModel *m = tab()->model();
        for (const ServerEntry &e : m_app.core->network()->servers(Net::Http)) {
            const QString host = e.id.section(QLatin1Char(':'), 0, 0);
            for (int r = 0; r < m->rowCount(); ++r)
                for (int c = 0; c < m->columnCount(); ++c)
                    QVERIFY2(!m->index(r, c).data().toString().contains(host), qPrintable(m->index(r, c).data().toString()));
        }
        page()->setAddressesHidden(false);
        QCOMPARE(cell(QStringLiteral("mirror.example.net:443"), Server), QStringLiteral("mirror.example.net"));
    }

    void theStripWithOneTabMore()
    {
        auto *strip = page()->findChild<TabStrip *>(QStringLiteral("networksTabs"));
        for (const QSize &s : {QSize(1024, 689), QSize(800, 600)}) {
            m_app.mw->resize(s);
            QTest::qWait(30);
            for (int i = 0; i < strip->count(); ++i)
                QVERIFY2(strip->rect().contains(strip->tabButton(i)->geometry()), qPrintable(strip->tabText(i)));
        }
        m_app.mw->resize(1024, 689);
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapHttp t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_http.moc"
