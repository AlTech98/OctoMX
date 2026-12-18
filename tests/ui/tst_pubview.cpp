// SPDX-License-Identifier: GPL-3.0-or-later
// [pubview] the interface of "where is a shared file published": the marks and the words of every state and reason
// (src/ui/publish_texts.cpp), the Published column of Shared Files asked lazily (20,000 files: the rows on the screen
// only; sorting fetches in steps; counted by calls), the folder rows and their counts, and the "Where Is This
// Shared?" window for a file and for a folder on the demo core.
#include <QtCore/QDir>
#include <QtCore/QSet>
#include <QtTest/QSignalSpy>
#include <QtTest/QtTest>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMenu>

#include "mx/settings_keys.h"
#include "uib_helpers.h"
#include "ui/dialogs/publish_dialog.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/translation.h"
#include "ui/models/roles.h"
#include "ui/models/shared_model.h"
#include "ui/pages/shared_page.h"
#include "ui/publish_texts.h"

using namespace mx;
using namespace mx::ui;

namespace {

QList<PublishReason> allReasons()
{
    QList<PublishReason> l;
    for (int g : {0, 100, 200, 300, 400, 500, 600, 700})
        for (int c = qMax(1, g); c < g + 100; ++c)
            if (!publishReasonName(PublishReason(c)).startsWith(QLatin1String("reason")))
                l << PublishReason(c);
    return l;
}

PublishInfo info(Net n, PublishState s, PublishReason r = PublishReason::None)
{
    return PublishInfo::make(n, s, r);
}

// "published", "stored on", "confirmed by" only for what a network confirmed; elsewhere at most "not published",
// "not confirmed by anyone" or "to be stored"
bool honest(const QString &text, PublishState s)
{
    if (s == PublishState::Confirmed)
        return true;
    QString t = text.toLower();
    t.remove(QStringLiteral("not published"));
    t.remove(QStringLiteral("publishing is off"));   // the setting's name
    t.remove(QStringLiteral("not confirmed by"));
    for (const char *w : {"publish", "stored on", "stored as", "source stored", "confirmed"})
        if (t.contains(QLatin1String(w)))
            return false;
    return true;
}

} // namespace

class TstPubview : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    SharedPage *page() const { return qobject_cast<SharedPage *>(m_app.mw->page(QStringLiteral("shared"))); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.filePath(QStringLiteral("profile")));
        QVERIFY(translation::setLanguage(QStringLiteral("en")));   // the English plural forms ("9 nodes")
        m_app.mw->showPage(QStringLiteral("shared"));
        QTest::qWait(50);
    }
    void cleanupTestCase() { m_app.stop(); }

    // the form tells the state: four forms for the four kinds, and "?"; each state has a word and a colour
    void marks()
    {
        QSet<QString> forms;
        for (PublishState s : {PublishState::Confirmed, PublishState::Sent, PublishState::Waiting, PublishState::NotPossible,
                               PublishState::NotKnown})
            forms.insert(PublishTexts::mark(s));
        forms.insert(PublishTexts::partlyMark());
        QCOMPARE(forms.size(), 6);
        QCOMPARE(PublishTexts::mark(PublishState::InOurList), PublishTexts::mark(PublishState::Sent));
        QCOMPARE(PublishTexts::mark(PublishState::Off), PublishTexts::mark(PublishState::NotPossible));
        QSet<QString> words;
        for (int s = 0; s < kPublishStates; ++s) {
            words.insert(PublishTexts::stateWord(PublishState(s)));
            QVERIFY(PublishTexts::markColor(PublishState(s)).isValid());
        }
        QCOMPARE(words.size(), kPublishStates);
        QVERIFY(PublishTexts::weight(PublishState::Confirmed) > PublishTexts::weight(PublishState::Sent));
        QCOMPARE(PublishTexts::weight(PublishState::Sent), PublishTexts::weight(PublishState::InOurList));
        QVERIFY(PublishTexts::weight(PublishState::InOurList) > PublishTexts::weight(PublishState::Waiting));
        QVERIFY(PublishTexts::weight(PublishState::Waiting) > PublishTexts::weight(PublishState::NotKnown));
        // [pubview] part 4: the header names the marks the column draws now, not the ones it no longer draws
        const QString tip = PublishTexts::columnTip();
        for (const QString &m : {PublishTexts::mark(PublishState::Waiting), PublishTexts::mark(PublishState::NotPossible),
                                 PublishTexts::partlyMark(), QStringLiteral("?")})
            QVERIFY2(tip.contains(m), qPrintable(m));
        QVERIFY(!tip.contains(PublishTexts::mark(PublishState::Confirmed)));
        QVERIFY(!tip.contains(PublishTexts::mark(PublishState::Sent)));
        // the State column: "Not connected" for a network that is on without its connection, "Off" for one off
        QCOMPARE(PublishTexts::stateWord(info(Net::ED2K, PublishState::Off, PublishReason::NotConnected)), QStringLiteral("Not connected"));
        QCOMPARE(PublishTexts::stateWord(info(Net::Gnutella, PublishState::Off, PublishReason::GnutNoUltrapeer)), QStringLiteral("Not connected"));
        QCOMPARE(PublishTexts::stateWord(info(Net::Soulseek, PublishState::Off, PublishReason::SlskNotLoggedIn)), QStringLiteral("Not connected"));
        for (PublishReason r : {PublishReason::NetworkOff, PublishReason::NetworkBlocked, PublishReason::KadPublishingOff,
                                PublishReason::BtLibrarySeedingOff})
            QCOMPARE(PublishTexts::stateWord(info(Net::Kad, PublishState::Off, r)), QStringLiteral("Off"));
        QCOMPARE(PublishTexts::stateWord(info(Net::Kad, PublishState::Waiting, PublishReason::NotConnected)), QStringLiteral("Waiting"));
    }

    // [pubview] part 4, the column's one drawing: a network where others can find the file is its name alone; a mark
    // (and the name in its colour) only where it waits, is kept out or is not known; waiting for the hashes: the
    // name in grey without a mark. A folder: the name alone where every file is published, the partly mark where
    // some are, else the state most files are in, the ones waiting for their hashes left out
    void oneQuietDrawing()
    {
        SharedFolder root;
        root.path = QStringLiteral("/data/q");
        QList<SharedFile> files;
        for (const char *n : {"all.bin", "wait.bin", "hash.bin", "unknown.bin"}) {
            SharedFile f;
            f.path = root.path + QLatin1Char('/') + QLatin1String(n);
            f.name = QLatin1String(n);
            f.size = 1000;
            f.hashed = f.name != QLatin1String("hash.bin");
            files << f;
        }
        auto infos = [](const QString &path) {
            const QString n = QFileInfo(path).fileName();
            if (n == QLatin1String("wait.bin"))
                return QList<PublishInfo>{info(Net::ED2K, PublishState::Sent), info(Net::Kad, PublishState::Waiting, PublishReason::KadPublishQueue),
                                          info(Net::Soulseek, PublishState::NotPossible, PublishReason::SlskSameVirtualPath)};
            if (n == QLatin1String("hash.bin"))
                return QList<PublishInfo>{info(Net::ED2K, PublishState::Waiting, PublishReason::NotHashed),
                                          info(Net::Kad, PublishState::Waiting, PublishReason::NotHashed)};
            if (n == QLatin1String("unknown.bin"))
                return QList<PublishInfo>{info(Net::Overlay, PublishState::NotKnown)};
            return QList<PublishInfo>{info(Net::ED2K, PublishState::Sent), info(Net::Kad, PublishState::Confirmed),
                                      info(Net::Gnutella, PublishState::InOurList)};
        };
        PublishTotals ed, kad, hashing, kept;
        ed.net = Net::ED2K;   // every file published but one that waits for its hashes
        ed.files = 4;
        ed.byState[int(PublishState::Waiting)] = 1;
        ed.notHashed = 1;
        ed.byState[int(PublishState::Sent)] = 2;
        ed.byState[int(PublishState::Confirmed)] = 1;
        kad.net = Net::Kad;   // some
        kad.files = 3;
        kad.byState[int(PublishState::Confirmed)] = 1;
        kad.byState[int(PublishState::Waiting)] = 2;
        hashing.net = Net::Gnutella;   // nothing but hashing
        hashing.files = 3;
        hashing.byState[int(PublishState::Waiting)] = 3;
        hashing.notHashed = 3;
        kept.net = Net::Soulseek;   // none published: mostly kept out, the hashing left out of the choice
        kept.files = 4;
        kept.byState[int(PublishState::Waiting)] = 3;
        kept.notHashed = 3;
        kept.byState[int(PublishState::NotPossible)] = 1;
        SharedFilesModel model;
        model.setContent({root}, files);
        model.setPublishSource(infos, [&](const QString &) { return QList<PublishTotals>{ed, kad, hashing, kept}; });
        SharedProxy proxy;
        proxy.setSourceModel(&model);
        MxListView view;
        view.setTreeMode(true);
        view.setModel(&proxy);
        view.resize(900, 300);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const QModelIndex top = proxy.mapFromSource(model.folderIndex(root.path));
        view.expand(top);
        QTest::qWait(50);
        auto cellOf = [&](const QString &name) {
            for (int r = 0; r < proxy.rowCount(top); ++r)
                if (proxy.index(r, 0, top).data(Qt::DisplayRole).toString().contains(name))
                    return proxy.index(r, shared::Published, top);
            return QModelIndex();
        };
        auto texts = [](const QModelIndex &i) {
            QStringList l;
            for (const Segment &g : segmentsFrom(i.data(SegmentsRole)))
                l << g.text;
            return l;
        };
        QTRY_COMPARE(texts(cellOf(QStringLiteral("all.bin"))), (QStringList{QStringLiteral("eD2k"), QStringLiteral(" Kad"), QStringLiteral(" Gnut")}));
        for (const Segment &g : segmentsFrom(cellOf(QStringLiteral("all.bin")).data(SegmentsRole)))
            QVERIFY(!g.color.isValid());   // the list's colour
        QCOMPARE(cellOf(QStringLiteral("all.bin")).data(Qt::DisplayRole).toString(), QStringLiteral("eD2k Kad Gnut"));
        const QList<Segment> w = segmentsFrom(cellOf(QStringLiteral("wait.bin")).data(SegmentsRole));
        QCOMPARE(texts(cellOf(QStringLiteral("wait.bin"))),
                 (QStringList{QStringLiteral("eD2k"), QStringLiteral(" Kad"), PublishTexts::mark(PublishState::Waiting), QStringLiteral(" Slsk"),
                              PublishTexts::mark(PublishState::NotPossible)}));
        QCOMPARE(w.at(1).color, PublishTexts::markColor(PublishState::Waiting));
        QCOMPARE(w.at(3).color, PublishTexts::markColor(PublishState::NotPossible));
        const QList<Segment> h = segmentsFrom(cellOf(QStringLiteral("hash.bin")).data(SegmentsRole));
        QCOMPARE(texts(cellOf(QStringLiteral("hash.bin"))), (QStringList{QStringLiteral("eD2k"), QStringLiteral(" Kad")}));
        QCOMPARE(h.at(0).color, PublishTexts::markColor(PublishState::NotKnown));   // grey
        QCOMPARE(texts(cellOf(QStringLiteral("unknown.bin"))), (QStringList{QStringLiteral("MX"), QStringLiteral("?")}));
        const QModelIndex folder = top.sibling(top.row(), shared::Published);
        QTRY_COMPARE(texts(folder), (QStringList{QStringLiteral("eD2k"), QStringLiteral(" Kad"), PublishTexts::partlyMark(), QStringLiteral(" Gnut"),
                                                 QStringLiteral(" Slsk"), PublishTexts::mark(PublishState::NotPossible)}));
        const QList<Segment> f = segmentsFrom(folder.data(SegmentsRole));
        QVERIFY(!f.at(0).color.isValid());
        QCOMPARE(f.at(3).color, PublishTexts::markColor(PublishState::NotKnown));
        QCOMPARE(f.at(4).color, PublishTexts::markColor(PublishState::NotPossible));
    }

    // every reason has words of its own in the states it is used with, every placeholder filled, and nothing
    // that no other node confirmed is called published or stored
    void everyReasonHasWords()
    {
        const QList<PublishReason> reasons = allReasons();
        QCOMPARE(reasons.size(), 46);   // [seed-611] bt.keptTorrent, bt.otherFileUnshared, bt.endedWithRow; [net-611] folderNetworkOff, bt.otherFileFolderOff; [net-612] ed3k.storeFailed
        QHash<QString, QString> textOf;
        for (PublishReason r : reasons)
            for (PublishState s : {PublishState::Waiting, PublishState::Off, PublishState::NotPossible}) {
                PublishInfo i = info(Net::Kad, s, r);
                i.args << 7 << QStringLiteral("x");
                const QString d = PublishTexts::detail(i);
                QVERIFY2(!d.isEmpty(), qPrintable(publishReasonName(r)));
                QVERIFY2(!d.contains(QLatin1Char('%')), qPrintable(d));
                QVERIFY2(honest(d, s), qPrintable(d));
                if (s == PublishState::NotPossible)
                    textOf.insert(publishReasonName(r), d);
            }
        // a reason that says why a file waits or is kept out has words no other reason has (the kinds that only
        // qualify a state share the fallback)
        QSet<QString> distinct;
        for (auto it = textOf.cbegin(); it != textOf.cend(); ++it)
            if (it.key() != QLatin1String("bt.librarySeed") && it.key() != QLatin1String("bt.ownTorrent")
                && it.key() != QLatin1String("bt.keptTorrent")
                && it.key() != QLatin1String("kad.viaBuddy") && it.key() != QLatin1String("ed3k.storeQueue")
                && it.key() != QLatin1String("kad.publishQueue")) {
                QVERIFY2(!distinct.contains(it.value()), qPrintable(it.key() + QStringLiteral(": ") + it.value()));
                distinct.insert(it.value());
            }
        for (int s = 0; s < kPublishStates; ++s)
            for (Net n : {Net::ED2K, Net::Kad, Net::BitTorrent, Net::Gnutella, Net::Overlay, Net::Soulseek, Net::Ed3k}) {
                const QString d = PublishTexts::detail(info(n, PublishState(s)));
                QVERIFY(!d.isEmpty());
                QVERIFY2(honest(d, PublishState(s)), qPrintable(d));
            }
    }

    // the brief's examples, word for word (the times as the locale writes them)
    void examplesOfTheBrief()
    {
        const QDateTime at = QDateTime::currentDateTime();
        PublishInfo k = info(Net::Kad, PublishState::Confirmed);
        k.confirmedBy = 9;
        k.since = at;
        k.expires = at.addSecs(5 * 3600);
        QString until = PublishTexts::when(k.expires);
        QCOMPARE(PublishTexts::line(k), QStringLiteral("Kad: stored on 9 nodes at %1, until %2").arg(PublishTexts::when(at), until));
        PublishInfo e = info(Net::ED2K, PublishState::Sent);
        e.where = QStringLiteral("eDonkey Server No1");
        e.since = at;
        QCOMPARE(PublishTexts::line(e), QStringLiteral("eD2k: in the list sent to eDonkey Server No1 at %1").arg(PublishTexts::when(at)));
        PublishInfo g = info(Net::Gnutella, PublishState::InOurList);
        g.confirmedBy = 3;
        g.outOf = 3;
        QCOMPARE(PublishTexts::line(g), QStringLiteral("Gnutella: in the search table sent to 3 of 3 ultrapeers"));
        PublishInfo b = info(Net::BitTorrent, PublishState::Sent, PublishReason::BtOwnTorrent);
        b.args << 4;
        QCOMPARE(PublishTexts::line(b), QStringLiteral("BitTorrent: seeding, announced to the DHT; 4 peers connected"));
        PublishInfo bc = info(Net::BitTorrent, PublishState::Confirmed, PublishReason::BtOwnTorrent);
        bc.confirmedBy = 2;
        bc.outOf = 3;
        bc.args << 0;
        QCOMPARE(PublishTexts::line(bc), QStringLiteral("BitTorrent: seeding, announced to 2 of 3 trackers"));
        // [seed-611] seeded with the torrent it came from, its row removed; another file of its torrent unshared
        PublishInfo kc = info(Net::BitTorrent, PublishState::Confirmed, PublishReason::BtKeptTorrent);
        kc.confirmedBy = 1;
        kc.outOf = 2;
        kc.args << 3;
        QCOMPARE(PublishTexts::line(kc), QStringLiteral("BitTorrent: seeding with the torrent it came from (its row was removed from "
                                                        "Transfers), announced to 1 of 2 trackers; 3 peers connected"));
        PublishInfo ks = info(Net::BitTorrent, PublishState::Sent, PublishReason::BtKeptTorrent);
        ks.args << 0;
        QCOMPARE(PublishTexts::line(ks), QStringLiteral("BitTorrent: seeding with the torrent it came from (its row was removed from "
                                                        "Transfers), announced to the DHT"));
        PublishInfo ki = info(Net::BitTorrent, PublishState::InOurList, PublishReason::BtKeptTorrent);
        ki.args << 0;
        QCOMPARE(PublishTexts::line(ki), QStringLiteral("BitTorrent: seeding with the torrent it came from (its row was removed from "
                                                        "Transfers), no announce answered yet"));
        PublishInfo ko = info(Net::BitTorrent, PublishState::NotPossible, PublishReason::BtOtherFileUnshared);
        ko.args << QStringLiteral("part-two.bin");
        QCOMPARE(PublishTexts::line(ko), QStringLiteral("BitTorrent: not seeding: its torrent also holds \"part-two.bin\", which is no "
                                                        "longer shared, and a torrent is seeded with all of its shared files or not at "
                                                        "all. Share \"part-two.bin\" again and this file is seeded too."));
        QCOMPARE(PublishTexts::line(info(Net::Soulseek, PublishState::InOurList)), QStringLiteral("Soulseek: in your share list"));
        // the Gnutella worker: firewalled without a push proxy is still in the list (a PUSH along a hit's path reaches us)
        const QString push = PublishTexts::line(info(Net::Gnutella, PublishState::InOurList, PublishReason::GnutNoPushProxy));
        QCOMPARE(push, QStringLiteral("Gnutella: in your share list; your port is closed and no push proxy is known: others reach "
                                      "you only along the path of a search answer"));
        for (PublishState st : {PublishState::InOurList, PublishState::Waiting, PublishState::NotPossible})
            QVERIFY(!PublishTexts::detail(info(Net::Gnutella, st, PublishReason::GnutNoPushProxy)).contains(QLatin1String("not offered")));
        QCOMPARE(PublishTexts::line(info(Net::Kad, PublishState::NotPossible, PublishReason::KadFirewalledNoBuddy)),
                 QStringLiteral("Kad: not published: your port is closed and no buddy was found yet"));
        QCOMPARE(PublishTexts::line(info(Net::Kad, PublishState::Confirmed)), QStringLiteral("Kad: stored as a source by other nodes"));
        QCOMPARE(PublishTexts::line(info(Net::Overlay, PublishState::NotKnown)), QStringLiteral("OctoMX: not known"));
        PublishEvidence ev;
        ev.lastRequest = QDateTime::currentDateTimeUtc().addSecs(-12 * 60);
        ev.uploadsStarted = 3;
        ev.bytesUploaded = qint64(1288490188);
        const QString evText = PublishTexts::evidence(ev);   // the clock may pass a second
        QVERIFY2(evText == QStringLiteral("last asked for %1 ago; 3 uploads; %2 uploaded").arg(fmt::etaText(720), fmt::size(ev.bytesUploaded))
                     || evText == QStringLiteral("last asked for %1 ago; 3 uploads; %2 uploaded").arg(fmt::etaText(721), fmt::size(ev.bytesUploaded)),
                 qPrintable(evText));
        PublishInfo w = info(Net::Ed3k, PublishState::Waiting, PublishReason::Ed3kFirstStores);
        w.due = at.addSecs(600);
        QCOMPARE(PublishTexts::detail(w), QStringLiteral("waiting: the first stores after a start are spread over 4 hours (due at %1)").arg(PublishTexts::when(w.due)));
        PublishTotals t;
        t.net = Net::Kad;
        t.files = 40;
        t.byState[int(PublishState::Confirmed)] = 3;
        t.byState[int(PublishState::Waiting)] = 37;
        QCOMPARE(PublishTexts::counts(t), QStringLiteral("3 confirmed, 37 waiting (of 40 files)"));
    }

    // the model asks the rows on the screen only; sorting fetches every file in steps of kPublishStep and then sorts
    // what is cached; a folder row redraws when its count is ready
    void lazyWith20000Files()
    {
        SharedFolder root;
        root.path = QStringLiteral("/data/share");
        root.recursive = true;
        const QList<SharedFolder> roots{root};
        QList<SharedFile> files;
        for (int i = 0; i < 20000; ++i) {
            SharedFile f;
            f.path = QStringLiteral("/data/share/d%1/f%2.bin").arg(i / 500).arg(i, 5, 10, QLatin1Char('0'));
            f.name = QFileInfo(f.path).fileName();
            f.size = 1000 + i;
            f.hashed = true;
            files << f;
        }
        SharedFilesModel model;
        model.setContent(roots, files);
        qint64 calls = 0, perTurn = 0, largestTurn = 0, folderAsks = 0;
        model.setPublishSource(
            [&](const QString &path) {
                ++calls;
                ++perTurn;
                const int n = QFileInfo(path).baseName().mid(1).toInt();
                PublishInfo k = info(Net::Kad, n % 2 ? PublishState::Confirmed : PublishState::Waiting, PublishReason::KadPublishQueue);
                return QList<PublishInfo>{k, info(Net::ED2K, PublishState::Off, PublishReason::NotConnected)};
            },
            [&](const QString &) {
                ++folderAsks;
                PublishTotals t;
                t.net = Net::Kad;
                t.files = 500;
                t.byState[int(PublishState::Confirmed)] = 250;
                t.byState[int(PublishState::Waiting)] = 250;
                return QList<PublishTotals>{t};
            });
        QTimer turns;   // the most a turn of the event loop asked
        connect(&turns, &QTimer::timeout, this, [&] {
            largestTurn = qMax(largestTurn, perTurn);
            perTurn = 0;
        });
        turns.start(0);
        SharedProxy proxy;
        proxy.setSourceModel(&model);
        MxListView view;
        view.setTreeMode(true);
        view.setModel(&proxy);
        view.resize(900, 500);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const QModelIndex d0 = proxy.mapFromSource(model.folderIndex(QStringLiteral("/data/share/d0")));
        QVERIFY(d0.isValid());
        view.expand(d0);
        QTest::qWait(100);
        const qint64 shown = calls;
        QVERIFY2(shown > 0 && shown <= 100, qPrintable(QString::number(shown)));   // about the rows on the screen
        QVERIFY(folderAsks > 0 && folderAsks <= 40);
        // the cell: the networks that are not off everywhere, a mark where the file waits; the tip: every network in
        // words
        const QModelIndex row = proxy.index(1, shared::Published, d0);
        QVERIFY(row.isValid());
        const QList<Segment> segs = segmentsFrom(row.data(SegmentsRole));
        const bool odd = QFileInfo(row.sibling(row.row(), 0).data(IdRole).toString()).baseName().mid(1).toInt() % 2;
        QCOMPARE(segs.size(), odd ? 1 : 2);
        QCOMPARE(segs.at(0).text, QStringLiteral("Kad"));
        if (!odd)
            QCOMPARE(segs.at(1).text, PublishTexts::mark(PublishState::Waiting));
        QCOMPARE(row.data(Qt::ToolTipRole).toString(),
                 odd ? QStringLiteral("Kad: stored as a source by other nodes\neD2k: not connected")
                     : QStringLiteral("Kad: waiting for its turn to be stored\neD2k: not connected"));
        // a folder row: partly published on Kad, its counts in the tip
        const QModelIndex folder = d0.sibling(d0.row(), shared::Published);
        QCOMPARE(segmentsFrom(folder.data(SegmentsRole)).value(1).text, PublishTexts::partlyMark());
        QVERIFY(folder.data(Qt::ToolTipRole).toString().contains(QStringLiteral("Kad: 250 confirmed, 250 waiting (of 500 files)")));
        QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
        model.folderTotalsReady(QStringLiteral("/data/share/d0"));
        QCOMPARE(changed.size(), 1);
        QCOMPARE(changed.at(0).at(0).value<QModelIndex>().column(), int(shared::Published));
        // a sort by the column before the answers are fetched asks nobody
        const qint64 before = calls;
        proxy.sort(shared::Published, Qt::DescendingOrder);
        QCOMPARE(calls, before);
        // then in steps: never more than kPublishStep files in one turn, and every file once
        bool done = false;
        model.prepareSort([&] { done = true; });
        QVERIFY(model.sortPending());
        QTRY_VERIFY_WITH_TIMEOUT(done, 30000);
        QVERIFY2(model.largestPublishStep() <= SharedFilesModel::kPublishStep, qPrintable(QString::number(model.largestPublishStep())));
        QVERIFY2(largestTurn <= SharedFilesModel::kPublishStep + 100, qPrintable(QString::number(largestTurn)));
        QVERIFY(calls >= 20000 - shown && calls <= 20000 + shown);
        proxy.sort(shared::Published, Qt::DescendingOrder);
        const QModelIndex d0now = proxy.mapFromSource(model.folderIndex(QStringLiteral("/data/share/d0")));
        const QModelIndex top = proxy.index(0, 0, d0now);
        QVERIFY(top.isValid());
        QCOMPARE(QFileInfo(top.data(IdRole).toString()).baseName().mid(1).toInt() % 2, 1);   // a confirmed file first
        QCOMPARE(model.publishCalls(), calls);
        qInfo("20,000 files: %lld asked when shown, %lld folder counts asked, %lld in all after the sort, at most %d per step, "
              "%lld in one turn of the event loop", shown, folderAsks, calls, model.largestPublishStep(), largestTurn);
    }

    // the column on the page, the menu entry on a file and on a folder, and the window for each
    void pageMenuAndWindows()
    {
        SharedPage *p = page();
        QVERIFY(p);
        QCOMPARE(p->list()->model()->headerData(shared::Published, Qt::Horizontal).toString(), QStringLiteral("Published"));
        QVERIFY(!p->list()->model()->headerData(shared::Published, Qt::Horizontal, Qt::ToolTipRole).toString().isEmpty());
        const QModelIndex folder = p->list()->model()->index(0, 0);
        p->list()->expand(folder);
        QTRY_VERIFY(p->list()->model()->rowCount(folder) > 0);
        const QModelIndex fileRow = p->list()->model()->index(0, 0, folder);
        const QString path = fileRow.data(IdRole).toString();
        QVERIFY(!fileRow.sibling(fileRow.row(), shared::Published).data(Qt::ToolTipRole).toString().isEmpty());
        p->list()->selectRow(fileRow);
        p->showContextMenu(fileRow, p->list()->viewport()->mapToGlobal(QPoint(40, 40)));
        QMenu *m = uib::openMenu();
        QVERIFY(m);
        QAction *where = uib::menuAction(m, QStringLiteral("Where Is This Shared?"));
        QVERIFY(where && where->isEnabled() && !where->toolTip().isEmpty());
        where->trigger();
        uib::closeMenus();
        auto *dlg = m_app.mw->findChild<PublishDialog *>();
        QTRY_VERIFY((dlg = m_app.mw->findChild<PublishDialog *>()) != nullptr);
        QVERIFY(dlg->isVisible());
        const QAbstractItemModel *t = dlg->table()->model();
        QCOMPARE(t->rowCount(), m_app.core->library()->publishInfo(path).size());
        QVERIFY(t->rowCount() >= 7);
        QSet<QString> nets;
        for (int r = 0; r < t->rowCount(); ++r) {
            nets.insert(t->index(r, 0).data().toString());
            QVERIFY(!t->index(r, 1).data().toString().isEmpty());
            QVERIFY(!t->index(r, 3).data().toString().isEmpty());
        }
        QVERIFY(nets.contains(QStringLiteral("Kad")) && nets.contains(QStringLiteral("eD2k")));
        for (QWidget *w : dlg->findChildren<QWidget *>())
            if (qobject_cast<QAbstractButton *>(w))
                QVERIFY2(!w->toolTip().isEmpty(), qPrintable(w->objectName()));
        dlg->close();
        QTRY_VERIFY(!m_app.mw->findChild<PublishDialog *>());
        // a folder: the counts per network and the files not published, asked in steps
        p->showContextMenu(folder, p->list()->viewport()->mapToGlobal(QPoint(40, 8)));
        m = uib::openMenu();
        QVERIFY(m);
        where = uib::menuAction(m, QStringLiteral("Where Is This Shared?"));
        QVERIFY(where && where->isEnabled());
        where->trigger();
        uib::closeMenus();
        QTRY_VERIFY((dlg = m_app.mw->findChild<PublishDialog *>()) != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!dlg->checking(), 20000);
        QVERIFY(dlg->largestStep() <= PublishDialog::kStep);
        QVERIFY(dlg->table()->model()->rowCount() >= 7);
        QVERIFY(dlg->missing()->model()->rowCount() > 0);   // the demo has waiting and refused files in every folder
        int files = 0;
        for (int r = 0; r < dlg->table()->model()->rowCount(); ++r)
            files = qMax(files, dlg->table()->model()->index(r, 1).data().toString().remove(QLatin1Char(' ')).toInt());
        QVERIFY(files > 0);
        dlg->close();
        QTRY_VERIFY(!m_app.mw->findChild<PublishDialog *>());
    }

    // a big folder: its files asked kStep per turn of the event loop, at most kMaxRows rows of files not published
    void folderWindowInSteps()
    {
        SharedPage *p = page();
        const QString key = p->model()->folderKey(p->model()->index(0, 0));
        const QStringList some = p->model()->filesInFolder(key);
        QVERIFY(!some.isEmpty());
        QStringList files;
        while (files.size() < 1500)
            files << some;
        PublishDialog d(m_app.core->library(), key, true, files, m_app.mw);
        d.setAttribute(Qt::WA_DeleteOnClose, false);
        d.show();
        QTRY_VERIFY_WITH_TIMEOUT(!d.checking(), 20000);
        QVERIFY2(d.largestStep() <= PublishDialog::kStep, qPrintable(QString::number(d.largestStep())));
        QVERIFY(d.missing()->model()->rowCount() <= PublishDialog::kMaxRows);
        QVERIFY(d.missing()->model()->rowCount() > 0);
    }
};

QTEST_MAIN(TstPubview)
#include "tst_pubview.moc"
