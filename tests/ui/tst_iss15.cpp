// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-15] Browse, Send Message and Whois are offered only for users of a network that has them (UserService::
// userActions; the demo core answers as the real plugins: the OctoMX network and Soulseek have all three, Gnutella
// browsing only, eD2k none): greyed otherwise, in the Transfers menus (a source row, an upload row), the Search
// results menu, the Hotlist menu, and the buttons of the Browse and Whois windows.
#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>
#include <QtGui/QContextMenuEvent>
#include <QtTest/QtTest>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>

#include "uib_helpers.h"
#include "ui/dialogs/browse_window.h"
#include "ui/dialogs/user_windows.h"
#include "ui/hotlist_pane.h"
#include "ui/kit/list_view.h"
#include "ui/models/hotlist_model.h"
#include "ui/models/search_model.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/search_page.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

namespace {
struct Expect {
    bool browse, message, whois;
};

// the three entries of a menu, as the user's network offers them; `chat` also checks Chat (it opens a message
// when no room is shared)
void checkMenu(QMenu *m, const Expect &e, const QString &what, bool chat = false)
{
    QVERIFY2(m, qPrintable(what));
    QAction *b = uib::menuAction(m, QStringLiteral("Browse"));
    QAction *s = uib::menuAction(m, QStringLiteral("Send Message"));
    QAction *w = uib::menuAction(m, QStringLiteral("Whois"));
    QVERIFY2(b && s && w, qPrintable(what));
    QVERIFY2(b->isEnabled() == e.browse, qPrintable(what + QStringLiteral(": Browse")));
    QVERIFY2(s->isEnabled() == e.message, qPrintable(what + QStringLiteral(": Send Message")));
    QVERIFY2(w->isEnabled() == e.whois, qPrintable(what + QStringLiteral(": Whois")));
    if (chat) {
        QAction *c = uib::menuAction(m, QStringLiteral("Chat"));
        QVERIFY2(c && c->isEnabled() == e.message, qPrintable(what + QStringLiteral(": Chat")));
    }
}

UserRef userOf(Net n, const QString &name)
{
    return uib::user(name, n);
}

const Expect kAll{true, true, true}, kBrowseOnly{true, false, false}, kNone{false, false, false};

// [mac-1] every menu is read right after it was popped up, before the event loop runs (as tst_uib_windows reads the
// Hotlist menu): on macOS the window activation that follows a closed popup comes later and closed the next popup during
// a wait (ui_tst_iss15 hotlistMenu on Cocoa: no menu after 20 ms). The previous one is gone first.
void closeAll()
{
    uib::closeMenus();
    QTRY_VERIFY(!QApplication::activePopupWidget());
}
} // namespace

class TstIss15 : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    TransfersPage *page() const { return m_app.mw->findChild<TransfersPage *>(); }

    QMenu *rightClick(MxListView *l, const QModelIndex &v)
    {
        closeAll();
        l->scrollTo(v);
        const QPoint p = l->visualRect(v.sibling(v.row(), 0)).center() + QPoint(20, 0);
        QTest::mouseClick(l->viewport(), Qt::LeftButton, Qt::NoModifier, p);
        QContextMenuEvent ce(QContextMenuEvent::Mouse, p, l->viewport()->mapToGlobal(p));
        QApplication::sendEvent(l->viewport(), &ce);
        return uib::openMenu();
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.path() + QStringLiteral("/p"));
    }
    void cleanupTestCase() { m_app.stop(); }
    void cleanup() { uib::closeMenus(); }

    // the core's answer for each network
    void userActionsPerNetwork()
    {
        UserService *us = m_app.core->users();
        QCOMPARE(us->userActions(userOf(Net::Overlay, QStringLiteral("quillfeather_1234"))), 7);
        QCOMPARE(us->userActions(userOf(Net::Soulseek, QStringLiteral("brambleton"))), 7);
        QCOMPARE(us->userActions(userOf(Net::Gnutella, QStringLiteral("198.51.100.8:6346"))), int(UserService::CanBrowseUser));
        QCOMPARE(us->userActions(userOf(Net::ED2K, QStringLiteral("eMuleVisitor"))), 0);
        QCOMPARE(us->userActions(UserRef()), 0);
    }

    // Transfers: a source row and an upload row of each kind of user
    void transfersMenus()
    {
        m_app.mw->showPage(QStringLiteral("transfers"));
        TransfersPage *tp = page();
        QVERIFY(tp);
        MxListView *downs = tp->downloadList();
        MxListView *ups = tp->uploadList();
        auto *down = qobject_cast<TransferModel *>(downs->model());
        auto *up = qobject_cast<TransferModel *>(ups->model());
        QVERIFY(down && up);
        const QList<QPair<UserRef, Expect>> cases{{userOf(Net::Overlay, QStringLiteral("quillfeather_1234")), kAll},
                                                  {userOf(Net::Gnutella, QStringLiteral("198.51.100.8:6346")), kBrowseOnly},
                                                  {userOf(Net::ED2K, QStringLiteral("eMuleVisitor")), kNone}};
        TransferInfo d;
        d.id = QStringLiteral("iss15-download");
        d.name = QStringLiteral("big_buck_bunny_720p.mkv");
        d.size = 1000;
        d.done = 10;
        d.state = TransferState::Transferring;
        for (int i = 0; i < cases.size(); ++i) {
            TransferSource s;
            s.net = cases[i].first.net;
            s.user = cases[i].first;
            s.id = QStringLiteral("src%1").arg(i);
            d.sources << s;
        }
        down->addTransfer(d);
        for (int i = 0; i < cases.size(); ++i) {
            TransferInfo u;
            u.id = QStringLiteral("iss15-upload-%1").arg(i);
            u.name = QStringLiteral("big_buck_bunny_480p.mkv");
            u.size = 1000;
            u.done = 10;
            u.isUpload = true;
            u.state = TransferState::Transferring;
            u.peer = cases[i].first;
            up->addTransfer(u);
        }
        QTest::qWait(50);
        // the source rows
        QModelIndex parent;
        for (int r = 0; r < down->rowCount(); ++r)
            if (down->transferAt(r).id == d.id) parent = down->index(r, 0);
        QVERIFY(parent.isValid());
        downs->expand(downs->mapFromSource(parent));
        QTest::qWait(20);
        QCOMPARE(down->rowCount(parent), int(cases.size()));
        for (int i = 0; i < cases.size(); ++i) {
            const QModelIndex src = down->index(i, 0, parent);
            const UserRef who = down->sourceFor(src).user;
            Expect e = kNone;
            for (const auto &c : cases)
                if (c.first.key() == who.key()) e = c.second;
            checkMenu(rightClick(downs, downs->mapFromSource(src)), e, QStringLiteral("source row ") + netName(who.net));
            uib::closeMenus();
        }
        // the upload rows
        int seen = 0;
        for (int r = 0; r < up->rowCount(); ++r) {
            const TransferInfo t = up->transferAt(r);
            if (!t.id.startsWith(QLatin1String("iss15-upload-"))) continue;
            const Expect e = cases[t.id.section(QLatin1Char('-'), -1).toInt()].second;
            checkMenu(rightClick(ups, ups->mapFromSource(up->index(r, 0))), e, QStringLiteral("upload row ") + netName(t.peer.net));
            uib::closeMenus();
            ++seen;
        }
        QCOMPARE(seen, int(cases.size()));
    }

    // Search results: a hit with one source of each kind of user
    void searchMenu()
    {
        m_app.mw->showPage(QStringLiteral("search"));
        auto *sp = qobject_cast<SearchPage *>(m_app.mw->page(QStringLiteral("search")));
        QVERIFY(sp);
        SearchTab *tab = sp->newTab(true);
        QVERIFY(tab);
        QList<SearchHit> hits;
        const QList<QPair<UserRef, Expect>> cases{{userOf(Net::Overlay, QStringLiteral("quillfeather_1234")), kAll},
                                                  {userOf(Net::Gnutella, QStringLiteral("198.51.100.8:6346")), kBrowseOnly},
                                                  {userOf(Net::ED2K, QStringLiteral("eMuleVisitor")), kNone}};
        for (int i = 0; i < cases.size(); ++i) {
            SearchHit h;
            h.fileName = QStringLiteral("big_buck_bunny_%1.mkv").arg(i);
            h.size = 1000 + i;
            h.key = QStringLiteral("iss15:%1").arg(i);
            h.networks = {cases[i].first.net};
            SearchSource s;
            s.net = cases[i].first.net;
            s.user = cases[i].first;
            h.sources << s;
            hits << h;
        }
        tab->model()->applyHits(hits);
        QTest::qWait(50);
        MxListView *list = tab->list();
        int seen = 0;
        for (int r = 0; r < list->model()->rowCount(); ++r) {
            const QModelIndex vi = list->model()->index(r, 0);
            const SearchHit h = tab->model()->hitFor(list->mapToSource(vi));
            if (!h.key.startsWith(QLatin1String("iss15:"))) continue;
            list->setCurrentIndex(vi);
            list->selectionModel()->select(vi, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            closeAll();
            tab->showContextMenu(vi, list->viewport()->mapToGlobal(list->visualRect(vi).center()));
            checkMenu(uib::openMenu(), cases[h.key.section(QLatin1Char(':'), 1).toInt()].second,
                      QStringLiteral("search result ") + netName(h.sources.first().net), true);
            uib::closeMenus();
            ++seen;
        }
        QCOMPARE(seen, int(cases.size()));
        sp->closeTab(tab);
    }

    // Hotlist: the demo's users of the OctoMX network, eD2k and Gnutella
    void hotlistMenu()
    {
        m_app.mw->setHotlistVisible(true);
        HotlistPane *hp = m_app.mw->hotlistPane();
        HotlistModel *hm = hp->model();
        QSet<int> nets;
        for (int r = 0; r < hm->rowCount(); ++r) {
            if (hm->kind(r) != HotlistModel::OnlineRow && hm->kind(r) != HotlistModel::OfflineRow) continue;
            const UserRef u = hm->user(r);
            if (!u.isValid()) continue;
            const Expect e = u.net == Net::Overlay ? kAll : u.net == Net::Gnutella ? kBrowseOnly : kNone;
            closeAll();
            hp->showContextMenu(r, hp->mapToGlobal(QPoint(10, 40)));
            checkMenu(uib::openMenu(), e, QStringLiteral("hotlist ") + u.name, true);
            uib::closeMenus();
            nets.insert(int(u.net));
        }
        QVERIFY(nets.contains(int(Net::Overlay)) && nets.contains(int(Net::ED2K)) && nets.contains(int(Net::Gnutella)));
    }

    // the Browse window of a Gnutella user: no Send Message, no Whois; of an OctoMX user: both. The Whois window of an
    // OctoMX user: Browse and Send Message; of an eD2k user (from a link or an old window): neither.
    void userWindows()
    {
        const UserRef gnut = userOf(Net::Gnutella, QStringLiteral("198.51.100.8:6346"));
        const UserRef ovl = userOf(Net::Overlay, QStringLiteral("quillfeather_1234"));
        const UserRef ed2k = userOf(Net::ED2K, QStringLiteral("eMuleVisitor"));
        for (const auto &c : {qMakePair(gnut, false), qMakePair(ovl, true)}) {
            auto *w = new BrowseWindow(m_app.core, m_app.mw, c.first, m_app.mw);
            auto *msg = w->findChild<QPushButton *>(QStringLiteral("browseSendMessage"));
            auto *who = w->findChild<QPushButton *>(QStringLiteral("browseWhois"));
            QVERIFY(msg && who);
            QCOMPARE(msg->isEnabled(), c.second);
            QCOMPARE(who->isEnabled(), c.second);
            w->close();
            delete w;
        }
        for (const auto &c : {qMakePair(ovl, true), qMakePair(ed2k, false)}) {
            auto *w = new WhoisWindow(m_app.core, m_app.mw, c.first, m_app.mw);
            auto *br = w->findChild<QPushButton *>(QStringLiteral("whoisBrowse"));
            auto *msg = w->findChild<QPushButton *>(QStringLiteral("whoisSendMessage"));
            QVERIFY(br && msg);
            QCOMPARE(br->isEnabled(), c.second);
            QCOMPARE(msg->isEnabled(), c.second);
            w->close();
            delete w;
        }
    }
};

QTEST_MAIN(TstIss15)
#include "tst_iss15.moc"
