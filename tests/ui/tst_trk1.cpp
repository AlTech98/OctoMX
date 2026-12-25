// SPDX-License-Identifier: GPL-3.0-or-later
// [trk-1] Transfers, "Edit Trackers...": the menu entry, the window for one torrent and the one for
// several with its preview, the warning for private torrents. The demo core. MX_SHOTS=<folder>
// keeps pictures of the windows.
#include <QtTest/QtTest>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QLineEdit>

#include "uib_helpers.h"
#include "ui/dialogs/trackers_dialog.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"

using namespace mx;
using namespace mx::ui;

class TstTrk1 : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;

    QAction *entry(const QStringList &names)
    {
        auto *l = m_app.mw->findChild<MxListView *>(QStringLiteral("downloadList"));
        l->clearSelection();
        QModelIndex first;
        for (int i = 0; i < l->visibleRowCount(); ++i) {
            const QModelIndex v = l->visibleRow(i);
            for (const QString &n : names)
                if (!v.parent().isValid() && v.data().toString().contains(n)) {
                    if (!first.isValid()) first = v;
                    l->selectionModel()->select(v, QItemSelectionModel::Select | QItemSelectionModel::Rows);
                }
        }
        emit l->contextMenuAt(first, l->viewport()->mapToGlobal(QPoint(30, 30)));
        QMenu *m = uib::openMenu();
        return m ? m->findChild<QAction *>(QStringLiteral("actEditTrackers")) : nullptr;
    }
    QDialog *open(const QStringList &names, const char *dialog)
    {
        QAction *a = entry(names);
        if (!a || !a->isEnabled()) return nullptr;
        a->trigger();
        uib::closeMenus();
        // the trackers arrive later (queued, and the window of several torrents gathers the answers for 30 ms):
        // a fixed wait is too short on a busy computer, so wait until the list of every torrent asked for is there
        const bool many = qstrcmp(dialog, "editManyTrackers") == 0;
        QDialog *d = nullptr;
        const bool arrived = QTest::qWaitFor([&] {
            d = m_app.mw->findChild<QDialog *>(QLatin1String(dialog));
            const auto *list = d ? d->findChild<MxListView *>(QLatin1String(many ? "trackersPreview" : "trackerList")) : nullptr;
            const int rows = list ? list->model()->rowCount() : 0;
            return many ? rows == int(names.size()) : rows > 0;
        }, 10000);
        if (!arrived) qWarning("the trackers of %s did not arrive in 10 s", qPrintable(names.join(QStringLiteral(", "))));
        return d;
    }
    template <typename T> T *part(QWidget *w, const char *name) { return w->findChild<T *>(QLatin1String(name)); }
    void click(QWidget *w, const char *name) { part<QAbstractButton>(w, name)->click(); }
    void shot(QWidget *w, const char *name)
    {
        const QString dir = qEnvironmentVariable("MX_SHOTS");
        if (!dir.isEmpty()) w->grab().save(dir + QLatin1Char('/') + QLatin1String(name) + QStringLiteral(".png"));
    }
    static QString cell(MxListView *v, int row, int col) { return v->model()->index(row, col).data().toString(); }
    static void pick(MxListView *v, int row)
    {
        v->selectionModel()->select(v->model()->index(row, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }
    static int rowOf(MxListView *v, const QString &text)
    {
        for (int i = 0; i < v->model()->rowCount(); ++i)
            if (cell(v, i, 0) == text) return i;
        return -1;
    }
    // the list of a download as the core has it
    QStringList trackers(const QString &id)
    {
        QSignalSpy spy(m_app.core->transfers(), &TransferService::downloadTrackers);
        m_app.core->transfers()->requestTrackers(id);
        if (!spy.wait(1000)) return {};
        QStringList out;
        for (const Tracker &t : spy.last().at(1).value<TorrentTrackers>().list) out << t.url;
        return out;
    }
    static void everythingHasATip(QWidget *d)
    {
        for (QWidget *w : d->findChildren<QWidget *>())
            if (w->isVisible() && !w->objectName().isEmpty() && !w->objectName().startsWith(QLatin1String("qt_"))
                && (qobject_cast<QAbstractButton *>(w) || qobject_cast<QPlainTextEdit *>(w) || qobject_cast<QLineEdit *>(w) || qobject_cast<MxListView *>(w) || qobject_cast<QComboBox *>(w)))
                QVERIFY2(!w->toolTip().isEmpty(), qPrintable(w->objectName()));
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.filePath(QStringLiteral("p")));
        m_app.mw->showPage(QStringLiteral("transfers"));
        QTest::qWait(30);
    }
    void cleanupTestCase()
    {
        s_privateTrackersHook = {};
        m_app.stop();
    }

    void menuEntry()
    {
        QAction *a = entry({QStringLiteral("debian-13")});
        QVERIFY(a && a->isEnabled() && !a->toolTip().isEmpty());
        uib::closeMenus();
        a = entry({QStringLiteral("Tears of Steel")});   // from a web server only
        QVERIFY(a && !a->isEnabled());
        QVERIFY2(a->toolTip().contains(QStringLiteral("does not come from BitTorrent")), qPrintable(a->toolTip()));
        uib::closeMenus();
    }

    // MX_SHOTS=<folder>: every window at 100 % with dark lists and at 150 % with light ones
    void pictures()
    {
        if (qEnvironmentVariable("MX_SHOTS").isEmpty()) QSKIP("only with MX_SHOTS");
        TransferService *ts = m_app.core->transfers();
        TransferInfo a = ts->transfer(QStringLiteral("d3")), b = ts->transfer(QStringLiteral("d11")), c = ts->transfer(QStringLiteral("d8"));
        b.name = QStringLiteral("ubuntu-24.04-desktop-amd64.iso");
        c.name = QStringLiteral("Big Buck Bunny");
        const double was = uiScale();
        for (const bool light : {false, true}) {
            setUiScale(light ? 1.5 : 1.0);
            installClassicLook(qApp);   // the fonts of this scale
            m_app.core->settings()->setValue(QString(keys::ui::ColorTheme), light ? QStringLiteral("light") : QStringLiteral("dark"));
            const QString tag = light ? QStringLiteral("-150-light") : QStringLiteral("-100-dark");
            auto take = [&](QWidget *w, const char *name) {
                QTest::qWait(80);
                shot(w, qPrintable(QLatin1String(name) + tag));
            };
            QDialog *d = new EditTrackersDialog(ts, a, m_app.mw);
            d->open();
            QTest::qWait(80);
            pick(part<MxListView>(d, "trackerList"), 1);
            take(d, "one-torrent");
            click(d, "trackerAdd");
            part<QPlainTextEdit>(d, "trackerText")->setPlainText(QStringLiteral("udp://new.example.org:1337\nftp://wrong.example.org"));
            take(part<QDialog>(d, "trackerInput"), "add");
            delete d;
            d = new EditTrackersDialog(ts, c, m_app.mw);
            d->open();
            QTest::qWait(80);
            pick(part<MxListView>(d, "trackerList"), 0);
            click(d, "trackerChange");
            take(d, "private-torrent");
            take(part<QDialog>(d, "trackerInput"), "change");
            delete d;
            d = new EditManyTrackersDialog(ts, {a, b, c}, m_app.mw);
            d->open();
            QTest::qWait(80);
            part<QPlainTextEdit>(d, "trackerText")->setPlainText(QStringLiteral("udp://new.example.org:1337\nudp://open.example.com:6969/announce"));
            take(d, "several-add");
            click(d, "trackersRemove");
            pick(part<MxListView>(d, "knownTrackers"), 0);
            take(d, "several-remove");
            click(d, "trackersReplace");
            part<QLineEdit>(d, "trackerAddress")->setText(QStringLiteral("https://moved.example.net/announce"));
            take(d, "several-replace");
            delete d;
        }
        setUiScale(was);
        installClassicLook(qApp);
        m_app.core->settings()->setValue(QString(keys::ui::ColorTheme), QStringLiteral("dark"));
    }

    void oneTorrent()
    {
        QDialog *d = open({QStringLiteral("debian-13")}, "editTrackers");
        QVERIFY(d);
        everythingHasATip(d);
        auto *list = part<MxListView>(d, "trackerList");
        QCOMPARE(list->model()->rowCount(), 4);
        QCOMPARE((QStringList{cell(list, 0, 1), cell(list, 1, 1), cell(list, 2, 1), cell(list, 3, 1)}), (QStringList{QStringLiteral("1"), QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3")}));
        QCOMPARE(cell(list, 0, 2), QStringLiteral("Working"));
        QCOMPARE(cell(list, 0, 3), QStringLiteral("192"));
        QVERIFY(cell(list, 3, 5).startsWith(QStringLiteral("Host not found")));
        // [i2p-616] a tracker asked again after it failed: not "Asking..." with an error beside it
        QCOMPARE(cell(list, 2, 2), QStringLiteral("Asking again..."));
        QCOMPARE(cell(list, 2, 5), QStringLiteral("Last time: Connection timed out"));
        QCOMPARE(list->model()->index(2, 5).data(Qt::ToolTipRole).toString(), QStringLiteral("Connection timed out"));
        QVERIFY(!part<QWidget>(d, "trackersPrivate")->isVisible());
        pick(list, 3);
        click(d, "trackerRemove");
        QCOMPARE(list->model()->rowCount(), 3);

        click(d, "trackerAdd");
        auto *in = part<QDialog>(d, "trackerInput");
        QVERIFY(in && in->isVisible());
        everythingHasATip(in);
        auto *text = part<QPlainTextEdit>(in, "trackerText");
        auto *ok = part<QAbstractButton>(in, "dlgOk");
        QVERIFY(!ok->isEnabled());
        text->setPlainText(QStringLiteral("udp://new.example.org:1337\nftp://wrong.example.org\n"));
        QVERIFY(!ok->isEnabled());   // checked as typed
        QVERIFY(part<WrapLabel>(in, "trackerNote")->text().startsWith(QStringLiteral("Line 2:")));
        text->setPlainText(QStringLiteral("udp://new.example.org:1337\n\nhttps://second.example.org/announce\n"));
        QVERIFY(ok->isEnabled());
        ok->click();
        QCOMPARE(list->model()->rowCount(), 5);
        QCOMPARE(cell(list, 4, 1), QStringLiteral("4"));
        QTest::qWait(20);

        pick(list, 2);
        click(d, "trackerChange");
        in = part<QDialog>(d, "trackerInput");
        QVERIFY(in);
        QCOMPARE(part<QLineEdit>(in, "trackerAddress")->text(), QStringLiteral("udp://open.example.com:6969/announce"));
        part<QLineEdit>(in, "trackerAddress")->setText(QStringLiteral("udp://open.example.com:7000/announce"));
        click(in, "dlgOk");
        pick(list, 4);
        click(d, "trackerUp");   // joins the tier above
        QCOMPARE(cell(list, 4, 1), QStringLiteral("3"));
        click(d, "dlgOk");
        QCOMPARE(trackers(QStringLiteral("d3")),
                 (QStringList{QStringLiteral("udp://tracker.example.org:1337/announce"), QStringLiteral("https://tracker.example.net/announce"),
                              QStringLiteral("udp://open.example.com:7000/announce"), QStringLiteral("udp://new.example.org:1337"),
                              QStringLiteral("https://second.example.org/announce")}));
        QTRY_VERIFY(!m_app.mw->findChild<QDialog *>(QStringLiteral("editTrackers")));

        // Reset: what it came with; Cancel changes nothing
        d = open({QStringLiteral("debian-13")}, "editTrackers");
        click(d, "trackerReset");
        QCOMPARE(part<MxListView>(d, "trackerList")->model()->rowCount(), 2);
        click(d, "dlgCancel");
        QCOMPARE(trackers(QStringLiteral("d3")).size(), 5);
        QTRY_VERIFY(!m_app.mw->findChild<QDialog *>(QStringLiteral("editTrackers")));
    }

    void privateTorrent()
    {
        QString asked;
        int answer = QMessageBox::Cancel;
        s_privateTrackersHook = [&](const QString &text) {
            asked = text;
            return answer;
        };
        QDialog *d = open({QStringLiteral("Elephants Dream")}, "editTrackers");
        QVERIFY(d);
        QVERIFY(part<QWidget>(d, "trackersPrivate")->isVisible());
        click(d, "trackerAdd");
        QDialog *in = part<QDialog>(d, "trackerInput");
        part<QPlainTextEdit>(in, "trackerText")->setPlainText(QStringLiteral("udp://open.example.com:6969/announce"));
        click(in, "dlgOk");
        click(d, "dlgOk");
        QVERIFY(asked.contains(QStringLiteral("Elephants Dream")) && asked.contains(QStringLiteral("open.example.com")) && asked.contains(QStringLiteral("ban you")));
        QVERIFY(d->isVisible());   // Cancel: back in the window, nothing changed
        QCOMPARE(trackers(QStringLiteral("d8")).size(), 1);
        answer = QMessageBox::Yes;
        click(d, "dlgOk");
        QCOMPARE(trackers(QStringLiteral("d8")).size(), 2);
        QTRY_VERIFY(!m_app.mw->findChild<QDialog *>(QStringLiteral("editTrackers")));
        // the box itself
        s_privateTrackersHook = {};
        QTimer::singleShot(50, this, [this] {
            for (QWidget *w : QApplication::topLevelWidgets())
                if (auto *b = qobject_cast<QMessageBox *>(w)) {
                    shot(b, "private-warning");
                    b->button(QMessageBox::Cancel)->click();
                }
        });
        QCOMPARE(askPrivateTrackers(m_app.mw, {QStringLiteral("Big Buck Bunny")}, {QStringLiteral("open.example.com")}, true), int(QMessageBox::Cancel));
    }

    void severalTorrents()
    {
        QString asked;
        s_privateTrackersHook = [&](const QString &text) {
            asked = text;
            return int(QMessageBox::No);   // not the private ones
        };
        const QStringList names{QStringLiteral("debian-13"), QStringLiteral("Cosmos Laundromat"), QStringLiteral("Elephants Dream")};
        const QStringList before = trackers(QStringLiteral("d8"));
        QDialog *d = open(names, "editManyTrackers");
        QVERIFY(d);
        everythingHasATip(d);
        auto *summary = part<WrapLabel>(d, "trackersSummary");
        auto *preview = part<MxListView>(d, "trackersPreview");
        auto *ok = part<QAbstractButton>(d, "dlgOk");
        QCOMPARE(preview->model()->rowCount(), 3);
        QVERIFY(!ok->isEnabled());
        const QString fresh = QStringLiteral("udp://fresh.example.org:1337");
        part<QPlainTextEdit>(d, "trackerText")->setPlainText(fresh + QStringLiteral("\nudp://new.example.org:1337"));   // debian-13 has the second one
        QCOMPARE(summary->text(), QStringLiteral("Changes 3 of 3 torrents: 5 trackers added, 0 removed."));
        QVERIFY(ok->isEnabled());
        ok->click();
        QVERIFY(asked.contains(QStringLiteral("Elephants Dream")) && !asked.contains(QStringLiteral("debian")));
        QCOMPARE(trackers(QStringLiteral("d8")), before);   // left out
        QVERIFY(trackers(QStringLiteral("d3")).contains(fresh) && trackers(QStringLiteral("d11")).contains(fresh));
        QTRY_VERIFY(!m_app.mw->findChild<QDialog *>(QStringLiteral("editManyTrackers")));

        // remove from all
        d = open(names, "editManyTrackers");
        click(d, "trackersRemove");
        everythingHasATip(d);
        auto *known = part<MxListView>(d, "knownTrackers");
        const int row = rowOf(known, fresh);
        QVERIFY(row >= 0);
        QCOMPARE(cell(known, row, 1), QStringLiteral("2 of 3"));   // [iss-3] "in 2 of 3"
        pick(known, row);
        QCOMPARE(part<WrapLabel>(d, "trackersSummary")->text(), QStringLiteral("Changes 2 of 3 torrents: 0 trackers added, 2 removed."));
        click(d, "dlgOk");
        QVERIFY(!trackers(QStringLiteral("d3")).contains(fresh) && !trackers(QStringLiteral("d11")).contains(fresh));
        QTRY_VERIFY(!m_app.mw->findChild<QDialog *>(QStringLiteral("editManyTrackers")));

        // replace one address
        d = open(names, "editManyTrackers");
        click(d, "trackersReplace");
        everythingHasATip(d);
        auto *old = part<QComboBox>(d, "oldTracker");
        old->setCurrentIndex(old->findText(QStringLiteral("https://tracker.example.net/announce")));
        part<QLineEdit>(d, "trackerAddress")->setText(QStringLiteral("https://moved.example.net/announce"));
        click(d, "dlgOk");
        QVERIFY(trackers(QStringLiteral("d3")).contains(QStringLiteral("https://moved.example.net/announce")));
        QVERIFY(!trackers(QStringLiteral("d11")).contains(QStringLiteral("https://tracker.example.net/announce")));
        QTRY_VERIFY(!m_app.mw->findChild<QDialog *>(QStringLiteral("editManyTrackers")));

        // the whole list
        d = open({names.at(0), names.at(1)}, "editManyTrackers");
        click(d, "trackersWhole");
        part<QPlainTextEdit>(d, "trackerText")->setPlainText(fresh);
        click(d, "dlgOk");
        QCOMPARE(trackers(QStringLiteral("d3")), QStringList{fresh});
        QCOMPARE(trackers(QStringLiteral("d11")), QStringList{fresh});
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstTrk1 t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_trk1.moc"
