// SPDX-License-Identifier: GPL-3.0-or-later
// [lang-1] The fit detector: opens every window, dialog, settings page, wizard page and menu of OctoMX
// (frozen demo data) in one language at one interface scale and reports every control whose text is
// cut off, elided or drawn over a neighbour, and (pseudo-language) every text that was not translated.
//
//   mx_langfit --lang <code> [--scale <percent>] [--shots <dir>] [--report <file>] [--strict]
//              [--only <regex>]
//
// --lang     en, it, pseudo ... (the same codes as --language of octomx)
// --scale    100, 125, 150 (MX_UI_SCALE)
// --shots    a picture of every window to <dir>/<lang>-<scale>/<name>.png
// --report   the findings, one per line (default: stdout)
// --strict   exit code 1 when anything is cut, overlaps or has an '&' letter twice in one window (the
//            completeness check of a shipped language)
// --strict-untranslated  exit code 1 when a text does not go through tr() (pseudo-language only)
// --known <file>  findings that do not fail a strict run (tests/ui/langfit-known.txt: the places cut in English
//            too, names, settings keys, Qt's own buttons)
// --only     only the windows whose name matches
// --wider <percent>  [mac-fit] every glyph of the interface font that much wider (110 = 10 % wider): finds on
//            Linux the texts that fit only by a few pixels and are cut with another system's font (macOS)
// --screen <width>x<height>  [lang-3] the size of the offscreen screen (default 2560x1600): the main window then
//            takes the room the program gives it on such a screen at first (1024x689 design px, never more than
//            the screen's work area less a title bar and borders), and the scale is never more than the screen
//            allows (applyUiScale), as in the program. "1280x800 at 150 %" is a laptop the fit run under wine found
// --taller-boxes <px>  [lang-5] every check box and radio button that many pixels taller: macOS measures their rows
//            20 px where Linux has 18, so 2 finds on Linux the windows whose height holds only by a few pixels
// --narrower-combos <px>  [small-613] every combo box's text field that many pixels narrower: macOS gives it 7 px less
//            than Linux and Windows (the same combo box, the same text width), so 7 finds on Linux the combo boxes whose
//            items fit only by a few pixels
// --theme <id>  [net-611] the theme of the run (classic, classic-light, modern-dark, modern-light; default: the
//            profile's, classic)
// --outline  [mac-fit] the font drawn as macOS draws it: its outlines without hinting at 100 % too (Linux and
//            Windows use its 11-px bitmaps there)
// --markup   [lang-1, iss-13] every translation of the run is replaced by markup ("<img src=...>", "<a href=...>",
//            a style sheet) before its text: a translation file is data too. Fails (exit code 1) when a label shows
//            such a text as rich text, or when Qt touches a source named in it (counted at Qt's file engine)
//
// What counts (kit/fit_check.h has the rules): a control's text needs more room than the control
// gives it (buttons, check boxes, radio buttons, labels, the classic StaticText / WrapLabel, group box
// titles, tabs, the items of a drop-down list), or the text of a control is drawn into a neighbour's
// rectangle. Not counted: the cells of lists (they elide on purpose, the tool tip shows the whole text)
// and texts made to fit on purpose (MenuButton's fitter, property "mxFitted").
#include <QtCore/QCommandLineParser>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTranslator>
#include <atomic>
#include <QtCore/private/qabstractfileengine_p.h>
#include <QtCore/QTimer>
#include <QtGui/QContextMenuEvent>
#include <QtGui/QPainter>
#include <QtGui/QScreen>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QApplication>
#include <QtWidgets/QDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QToolTip>
#include <QtWidgets/QWizard>

#include "mock/mock_core.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/about_dialog.h"
#include "ui/dialogs/auto_responders.h"
#include "ui/dialogs/browse_window.h"
#include "ui/dialogs/chat_warning_dialog.h"
#include "ui/dialogs/close_prompt.h"
#include "ui/dialogs/closing_window.h"
#include "ui/dialogs/connection_test.h"
#include "ui/dialogs/file_download_dialog.h"
#include "ui/dialogs/legal_notice.h"
#include "ui/dialogs/preview_dialog.h"
#include "ui/dialogs/problem_report_dialog.h"
#include "ui/dialogs/publish_dialog.h"
#include "ui/dialogs/remove_dialogs.h"
#include "ui/dialogs/exist_dialogs.h"   // [ask-612]
#include "ui/dialogs/rename_dialog.h"
#include "ui/dialogs/server_messages.h"
#include "ui/dialogs/settings_binding.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/dialogs/setup_wizard.h"
#include "ui/dialogs/share_dialogs.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/dialogs/torrent_files_window.h"   // [parent-files]
#include "ui/dialogs/trackers_dialog.h"
#include "ui/dialogs/user_windows.h"
#include "ui/kit/classic_style.h"
#include "ui/kit/colors.h"
#include "ui/kit/fit_check.h"
#include "ui/kit/list_view.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/session.h"
#include "ui/kit/theme.h"
#include "ui/kit/translation.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/pages/page.h"
#include "ui/pages/search_page.h"
#include "ui/pages/shared_nets.h"
#include "ui/pages/shared_page.h"
#include "ui/models/roles.h"
#include "ui/models/shared_model.h"
#include "ui/pages/transfers_page.h"
#include "ui/models/search_model.h"
#include "ui/models/transfer_model.h"
#include "ui/hotlist_pane.h"
#include "ui/os_integration.h"
#include "ui/tray.h"
#include "ui/update_ui.h"
#include "mx/update_install.h"

using namespace mx;
using namespace mx::ui;

namespace {

struct Run {
    QString lang;
    int scale = 100;
    QString shotsDir;
    QRegularExpression only;
    QStringList lines;      // findings
    QStringList windows;    // inspected
    int cut = 0, overlap = 0, untranslated = 0, header = 0, accel = 0;
    bool markup = false;
    int interpreted = 0, markupLabels = 0;
    QSet<QString> seen;     // one line per finding (a page is inspected several times)
};
Run g;

// [lang-1] --markup: every translation is markup that names a source, then the text (a translation is data from
// outside in one sense: it must never be interpreted)
const char kMarkupMark[] = "zorblat-lang";
QString markupOf(const QString &text)
{
    return QStringLiteral("<img src=\"/dev/zero/zorblat-lang.png\"><a href=\"https://192.0.2.7/zorblat-lang\">"
                          "<link rel=\"stylesheet\" href=\"//192.0.2.7/share/zorblat-lang.css\">&amp;</a> ") + text;
}
class MarkupTranslator : public QTranslator {
public:
    QString translate(const char *context, const char *source, const char *disambiguation, int n) const override
    {
        Q_UNUSED(context) Q_UNUSED(disambiguation) Q_UNUSED(n)
        return source && *source ? markupOf(QString::fromUtf8(source)) : QString();
    }
    bool isEmpty() const override { return false; }
};
// every access of the process to a source named in the markup (a look-up, an open, a size): an engine that fails
std::atomic<int> g_markupAccesses{0};
class MarkupWatch : public QAbstractFileEngineHandler {
    class Failing : public QAbstractFileEngine {
    public:
        bool open(QIODevice::OpenMode, std::optional<QFile::Permissions>) override { ++g_markupAccesses; return false; }
        FileFlags fileFlags(FileFlags) const override { ++g_markupAccesses; return {}; }
        qint64 size() const override { ++g_markupAccesses; return 0; }
    };
public:
    std::unique_ptr<QAbstractFileEngine> create(const QString &name) const override
    {
        return name.contains(QLatin1String(kMarkupMark)) ? std::make_unique<Failing>() : nullptr;
    }
};
// a label that shows a text with the markup: it must show it as written (plain), or be OctoMX's own rich text made
// of escaped pieces (RichLabel: no tag of the markup in it)
void checkMarkup(QWidget *top, const QString &name)
{
    QList<QLabel *> labels = top->findChildren<QLabel *>();
    if (auto *l = qobject_cast<QLabel *>(top))
        labels << l;
    for (QLabel *l : std::as_const(labels)) {
        const QString t = l->text();
        if (!t.contains(QLatin1String(kMarkupMark)))
            continue;
        ++g.markupLabels;
        const bool plain = l->textFormat() == Qt::PlainText || (l->textFormat() == Qt::AutoText && !Qt::mightBeRichText(t));
        const bool escaped = !t.contains(QLatin1String("<img")) && !t.contains(QLatin1String("<a href=\"https://192.0.2.7"));
        if (plain || escaped)
            continue;
        ++g.interpreted;
        const QString line = QStringLiteral("%1\tINTERPRETED\t%2 %3").arg(name, QString::fromLatin1(l->metaObject()->className()), l->objectName());
        if (!g.seen.contains(line)) {
            g.seen.insert(line);
            g.lines << line;
        }
    }
}

void settle(int ms = 30)
{
    QElapsedTimer t;
    t.start();
    do {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    } while (t.elapsed() < ms);
}

QString safeName(QString n)
{
    n.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]+")), QStringLiteral("_"));
    return n;
}

void inspect(QWidget *top, const QString &name)
{
    if (!top)
        return;
    if (g.only.isValid() && !g.only.pattern().isEmpty() && !g.only.match(name).hasMatch())
        return;
    settle();
    g.windows << name;
    if (g.markup) {
        checkMarkup(top, name);
        // the window in which Qt touched a source named in a translation (since the window before)
        static int before = 0;
        if (g_markupAccesses.load() > before) {
            g.lines << QStringLiteral("%1\tSOURCE\t%2 file accesses to the sources named in the markup").arg(name, QString::number(g_markupAccesses.load() - before));
            before = g_markupAccesses.load();
        }
        return;
    }
    const QList<fit::Finding> fs = fit::check(top, g.lang == QLatin1String("pseudo"));
    for (const fit::Finding &f : fs) {
        const QString line = QStringLiteral("%1\t%2\t%3").arg(name, fit::kindName(f.kind), f.describe());
        const QString key = QStringLiteral("%1\t%2\t%3").arg(fit::kindName(f.kind), f.path, f.text);
        if (g.seen.contains(key))
            continue;
        g.seen.insert(key);
        g.lines << line;
        switch (f.kind) {
        case fit::Kind::Cut: ++g.cut; break;
        case fit::Kind::Overlap: ++g.overlap; break;
        case fit::Kind::Untranslated: ++g.untranslated; break;
        case fit::Kind::Header: ++g.header; break;
        case fit::Kind::Accel: ++g.accel; break;
        }
    }
    if (!g.shotsDir.isEmpty()) {
        QPixmap pm = top->grab();
        // open popup menus are separate windows: composite them like the script driver does
        for (QWidget *w : QApplication::topLevelWidgets())
            if (auto *m = qobject_cast<QMenu *>(w); m && m->isVisible()) {
                if (top != m) {
                    QPainter p(&pm);
                    p.drawPixmap(m->mapToGlobal(QPoint(0, 0)) - top->mapToGlobal(QPoint(0, 0)), m->grab());
                }
            }
        pm.save(QDir(g.shotsDir).filePath(safeName(name) + QStringLiteral(".png")));
    }
}

// a menu: its entries (fit: wider than the screen; pseudo: untranslated) and its submenus
void inspectMenu(QMenu *m, const QString &name)
{
    if (!m)
        return;
    QPointer<QMenu> pm(m);
    if (!m->isVisible())
        m->popup(QPoint(10, 10));
    settle(60);
    if (!pm)
        return;
    inspect(m, name);
    for (QAction *a : m->actions())
        if (a->menu() && !a->menu()->actions().isEmpty())
            inspectMenu(a->menu(), name + QLatin1Char('>') + fit::plain(a->text()));
    if (pm)
        pm->hide();
}

// the menus a list opens: on its first row and on the empty area
void inspectListMenus(QWidget *root, const QString &name)
{
    for (MxListView *l : root->findChildren<MxListView *>()) {
        if (!l->isVisible())
            continue;
        for (int pass = 0; pass < 2; ++pass) {
            const QModelIndex idx = pass == 0 && l->visibleRowCount() > 0 ? l->visibleRow(0) : QModelIndex();
            if (pass == 1 && !idx.isValid() && l->visibleRowCount() == 0)
                continue;
            // a handler may exec() the menu: a timer inspects and closes it from inside that loop
            bool done = false;
            const QString mname = QStringLiteral("%1.menu-%2-%3").arg(name, l->objectName(), pass == 0 ? QStringLiteral("row") : QStringLiteral("empty"));
            QTimer::singleShot(80, qApp, [&done, mname] {
                if (auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                    inspectMenu(m, mname);
                    m->close();
                }
                done = true;
            });
            if (idx.isValid())
                l->selectRow(idx);
            const QPoint at = idx.isValid() ? l->viewport()->mapToGlobal(l->visualRect(idx).center())
                                            : l->viewport()->mapToGlobal(QPoint(10, l->viewport()->height() - 5));
            emit l->contextMenuAt(idx, at);
            QElapsedTimer t;
            t.start();
            while (!done && t.elapsed() < 2000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            if (auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget()))
                m->close();
            settle(20);
        }
    }
}

// close every top-level that is not the main window (a dialog opened by an action)
void closeOthers(QWidget *keep)
{
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w != keep && w->isVisible() && !qobject_cast<QMenu *>(w)) {
            if (auto *d = qobject_cast<QDialog *>(w))
                d->reject();
            else
                w->close();
        }
    settle(20);
}

template <class D> void dialog(D *d, const QString &name)
{
    d->setAttribute(Qt::WA_DeleteOnClose, false);
    d->show();
    settle(80);
    inspect(d, name);
    d->hide();
    delete d;
    settle(10);
}

// the menu a list opens on one row (a handler may exec() it: a timer inspects and closes it from inside that loop)
void inspectRowMenu(MxListView *l, const QModelIndex &idx, const QString &name)
{
    bool done = false;
    QTimer::singleShot(80, qApp, [&done, name] {
        if (auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
            inspectMenu(m, name);
            m->close();
        }
        done = true;
    });
    l->selectRow(idx);
    emit l->contextMenuAt(idx, l->viewport()->mapToGlobal(l->visualRect(idx).center()));
    QElapsedTimer t;
    t.start();
    while (!done && t.elapsed() < 2000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    if (auto *m = qobject_cast<QMenu *>(QApplication::activePopupWidget()))
        m->close();
    settle(20);
}

// [bundle-1] a file inside a torrent of several files: its menu in Search and in Transfers has "Other Files Of This
// Torrent..." (the demo data has no such file: one is made here, with invented names)
void inspectInsideMenus(Core *core, MainWindow *mw)
{
    const QString torrent = QStringLiteral("Sample Show Season 1");
    const QByteArray btih = QByteArray::fromHex("8b91b9b79006d8df9cf5a7b396cbffc96f41c13e");
    QList<BundleFile> files;
    for (int i = 0; i < 3; ++i) {
        BundleFile f;
        f.path = torrent + QStringLiteral("/Sample Show 1x0%1.bin").arg(i + 1);
        f.size = 1000000 + i;
        f.index = i;
        f.wanted = i == 0;
        files << f;
    }
    SearchHit b;
    b.key = QStringLiteral("btih:langfit");
    b.fileName = torrent;
    b.size = 3000003;
    b.isBundle = true;
    b.hashes.btih = btih;
    b.files = files;
    b.networks = {Net::BitTorrent};
    SearchHit h;
    h.key = QStringLiteral("ed2k:langfit-inside");
    h.fileName = QStringLiteral("Sample Show 1x01.bin");
    h.size = 1000000;
    h.hashes.ed2k = QByteArray(16, char(0x41));
    h.networks = {Net::ED2K, Net::BitTorrent};
    SearchSource e;
    e.net = Net::ED2K;
    h.sources << e;
    SearchSource in;
    in.net = Net::BitTorrent;
    in.extra.insert(QStringLiteral("candidate"), true);
    in.extra.insert(QStringLiteral("innerOf"), b.key);
    in.extra.insert(QStringLiteral("insideBundle"), torrent);
    in.extra.insert(QStringLiteral("btFileIndex"), 0);
    in.extra.insert(QStringLiteral("bundleFiles"), 3);
    in.extra.insert(QStringLiteral("bundleSize"), b.size);
    h.sources << in;
    mw->showPage(QStringLiteral("search"));
    if (auto *sp = qobject_cast<SearchPage *>(mw->page(QStringLiteral("search")))) {
        if (SearchTab *tab = sp->newTab(true)) {
            tab->model()->applyHits({h, b});
            settle(100);
            MxListView *l = tab->list();
            for (int r = 0; r < l->model()->rowCount(); ++r) {
                const QModelIndex vi = l->model()->index(r, 0);
                if (tab->model()->hitFor(l->mapToSource(vi)).key == h.key)
                    inspectRowMenu(l, vi, QStringLiteral("main-search-inside.menu-row"));
            }
        }
    }
    TransferInfo t;
    t.id = QStringLiteral("langfit-inside");
    t.name = QStringLiteral("Sample Show 1x01.bin");
    t.size = 1000000;
    t.done = 1000000;
    t.state = TransferState::Completed;
    t.hashes.btih = btih;
    t.hashes.btFileIndex = 0;
    t.networks = {Net::BitTorrent};
    t.torrentName = torrent;
    t.torrentFiles = files;
    mockInsertDownload(core, t);
    mw->showPage(QStringLiteral("transfers"));
    settle(100);
    if (auto *tp = mw->findChild<TransfersPage *>()) {
        MxListView *l = tp->downloadList();
        auto *m = qobject_cast<TransferModel *>(l->model());
        for (int r = 0; m && r < m->rowCount(); ++r)
            if (m->transferAt(r).id == t.id)
                inspectRowMenu(l, l->mapFromSource(m->index(r, 0)), QStringLiteral("main-transfers-inside.menu-row"));
    }
    closeOthers(mw);
}

// [lang-4] the ed3k surfaces the walk does not meet otherwise: the Search networks menu (its ed3k entry is there
// while ed3k is on) and a download with ed3k sources in the plugin's longest states (the demo core has no ed3k)
void inspectEd3k(Core *core, MainWindow *mw)
{
    mw->showPage(QStringLiteral("search"));
    settle(60);
    if (auto *b = mw->findChild<MenuButton *>(QStringLiteral("searchNetworks")))
        inspectMenu(b->menu(), QStringLiteral("menu-search-networks"));
    closeOthers(mw);
    TransferInfo t;
    t.id = QStringLiteral("langfit-ed3k");
    t.name = QStringLiteral("ubuntu-24.04-desktop-amd64.iso");
    t.size = Q_INT64_C(6114656256);
    t.done = Q_INT64_C(1500000000);
    t.state = TransferState::Transferring;
    t.networks = {Net::Ed3k};
    const QList<TypedText> states = {
        MX_TT("Different size: this download is %1 bytes, this user has %2 bytes").num(t.size).num(Q_INT64_C(6114656000)),
        MX_TT("Waiting: another download asks this user first"),
        MX_TT("Waiting: another download of this user has the turn"),
        MX_TT("Ready (another download of this user has the turn)"),
        MX_TT("This user is busy sending hash values, asks again in %1").arg(MX_TT("%1 min").num(3)),
        MX_TT("Not used: its hash values were for another size"),
        MX_TT("Remotely Queued (%1)").num(12),
        MX_TT("Transferring"),
    };
    for (int i = 0; i < states.size(); ++i) {
        TransferSource src;
        src.net = Net::Ed3k;
        src.user.net = Net::Ed3k;
        src.user.id = QStringLiteral("198.51.100.%1:4662").arg(20 + i);
        src.user.name = src.user.id;
        src.statusText = states.at(i);
        src.id = src.user.id;
        src.client = QStringLiteral("OctoMX 6.02");
        src.connection = QStringLiteral("QUIC");
        t.sources << src;
    }
    t.sourcesTotal = t.sources.size();
    t.sourcesActive = 1;
    mockInsertDownload(core, t);
    mw->showPage(QStringLiteral("transfers"));
    settle(100);
    if (auto *tp = mw->findChild<TransfersPage *>()) {
        MxListView *l = tp->downloadList();
        auto *m = qobject_cast<TransferModel *>(l->model());
        for (int r = 0; m && r < m->rowCount(); ++r)
            if (m->transferAt(r).id == t.id) {
                const QModelIndex vi = l->mapFromSource(m->index(r, 0));
                l->expand(vi);
                l->scrollTo(vi, QAbstractItemView::PositionAtTop);
            }
        settle(100);
        inspect(mw, QStringLiteral("main-transfers-ed3k"));
    }
    closeOthers(mw);
}

// [pubview] pictures for the owner (MX_PUBVIEW_PICTURES=1 with --shots): the Published column on chosen rows: a file
// published everywhere, files with one network waiting or kept out, one not hashed yet, and their folder
void picturesOfTheColumn()
{
    if (!qEnvironmentVariableIsSet("MX_PUBVIEW_PICTURES"))
        return;
    const QString dir = QStringLiteral("/home/demo/MX Shared/Big Buck Bunny");
    SharedFolder root;
    root.path = dir;
    QList<SharedFile> files;
    for (const char *n : {"big_buck_bunny_1080p.mp4", "big_buck_bunny_720p.mp4", "big_buck_bunny_480p.mp4",
                          "big_buck_bunny_poster.jpg", "big_buck_bunny_sources.zip"}) {
        SharedFile f;
        f.path = dir + QLatin1Char('/') + QLatin1String(n);
        f.name = QLatin1String(n);
        f.size = 276134947;
        f.hashed = !f.name.endsWith(QLatin1String(".zip"));
        files << f;
    }
    auto infos = [](const QString &path) {
        auto make = [](Net n, PublishState s, PublishReason r = PublishReason::None) { return PublishInfo::make(n, s, r); };
        QList<PublishInfo> l{make(Net::ED2K, PublishState::Sent), make(Net::Kad, PublishState::Confirmed),
                             make(Net::BitTorrent, PublishState::InOurList, PublishReason::BtLibrarySeed),
                             make(Net::Gnutella, PublishState::InOurList), make(Net::Overlay, PublishState::InOurList),
                             make(Net::Soulseek, PublishState::InOurList), make(Net::Ed3k, PublishState::Confirmed)};
        if (path.contains(QLatin1String("720p")))
            l[1] = make(Net::Kad, PublishState::Waiting, PublishReason::KadPublishQueue);
        if (path.contains(QLatin1String("480p"))) {
            l[0] = make(Net::ED2K, PublishState::NotPossible, PublishReason::Ed2kNoLargeFiles);
            l[6] = make(Net::Ed3k, PublishState::Waiting, PublishReason::Ed3kFirstStores);
        }
        if (path.contains(QLatin1String("poster")))
            l[5] = make(Net::Soulseek, PublishState::NotKnown);
        if (path.endsWith(QLatin1String(".zip")))
            for (PublishInfo &i : l)
                i = make(i.net, PublishState::Waiting, PublishReason::NotHashed);
        return l;
    };
    {
        SharedFilesModel model;
        model.setContent({root}, files);
        model.setPublishSource(infos, [files, infos](const QString &) {
            QHash<int, PublishTotals> sums;
            QList<Net> order;
            for (const SharedFile &f : files)
                for (const PublishInfo &i : infos(f.path)) {
                    if (!sums.contains(int(i.net)))
                        order << i.net;
                    PublishTotals &t = sums[int(i.net)];
                    t.net = i.net;
                    ++t.files;
                    ++t.byState[int(i.state)];
                    if (i.state == PublishState::Waiting && i.reason == PublishReason::NotHashed)
                        ++t.notHashed;
                }
            QList<PublishTotals> out;
            for (Net n : std::as_const(order))
                out << sums.value(int(n));
            return out;
        });
        SharedProxy proxy;
        proxy.setSourceModel(&model);
        MxListView view;
        view.setTreeMode(true);
        view.setTreeGeometry(5, 20, false, 2);
        view.setRowHeight(17);
        view.setModel(&proxy);
        view.setDefaultColumnWidths({260, 122, 44, 48, 43, 230});
        for (int c : {int(shared::Size), int(shared::Bitrate), int(shared::Time), int(shared::Freq)})
            view.setColumnHidden(c, true);
        view.resize(S(500), S(140));
        view.expandAll();
        view.show();
        settle(80);
        inspect(&view, QStringLiteral("pic-published-column"));
    }
}

// [pubview] Shared Files: the Published column's header (the page is inspected with the column on the screen), its
// longest tool tip as it shows (the demo core gives every network's longest words), and the Where Is This Shared?
// window for a file and for a folder
void inspectPublished(Core *core, MainWindow *mw)
{
    mw->showPage(QStringLiteral("shared"));
    settle(60);
    auto *sp = qobject_cast<SharedPage *>(mw->page(QStringLiteral("shared")));
    if (!sp)
        return;
    MxListView *l = sp->list();
    QAbstractItemModel *m = l->model();
    QModelIndex folder, longest;
    int longestSize = 0;
    for (int r = 0; r < m->rowCount() && r < 20; ++r) {
        const QModelIndex f = m->index(r, 0);
        l->expand(f);
        for (int c = 0; c < m->rowCount(f) && c < 12; ++c) {
            const QModelIndex i = m->index(c, shared::Published, f);
            const int n = int(i.data(Qt::ToolTipRole).toString().size());
            if (n > longestSize) {
                longestSize = n;
                longest = i;
                folder = f;
            }
        }
    }
    if (!longest.isValid())
        return;
    l->scrollTo(longest);
    settle(60);
    inspect(mw, QStringLiteral("main-shared-published"));
    QToolTip::showText(l->viewport()->mapToGlobal(l->visualRect(longest).center()), longest.data(Qt::ToolTipRole).toString(),
                       l->viewport());
    settle(80);
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w->isVisible() && w->inherits("QTipLabel"))
            inspect(w, QStringLiteral("tip-shared-published"));
    QToolTip::hideText();
    const QString path = longest.sibling(longest.row(), 0).data(IdRole).toString();
    dialog(new PublishDialog(core->library(), path, false, {}, mw), QStringLiteral("dlg-published-file"));
    const QString key = sp->model()->folderKey(l->mapToSource(folder));
    auto *d = new PublishDialog(core->library(), key, true, sp->model()->filesInFolder(key), mw);
    d->setAttribute(Qt::WA_DeleteOnClose, false);
    d->show();
    QElapsedTimer t;
    t.start();
    while (d->checking() && t.elapsed() < 10000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    settle(80);
    inspect(d, QStringLiteral("dlg-published-folder"));
    delete d;
    l->collapseAll();
    settle(10);
}

TransferInfo firstDownload(Core *core)
{
    const QList<TransferInfo> l = core->transfers()->downloads();
    return l.isEmpty() ? TransferInfo() : l.first();
}

// [net-611] networks switched off for a folder: the folder's menu with its Networks sub menu (a network ticked and
// one not), the Path column's mark, and the question before the folder leaves Shared Files
void inspectFolderNets(Core *core, MainWindow *mw)
{
    mw->showPage(QStringLiteral("shared"));
    settle(60);
    auto *sp = qobject_cast<SharedPage *>(mw->page(QStringLiteral("shared")));
    if (!sp)
        return;
    MxListView *l = sp->list();
    if (l->visibleRowCount() == 0)
        return;
    const QModelIndex row = l->visibleRow(l->visibleRowCount() > 1 ? 1 : 0);   // (row 0: the downloads folder)
    const QString key = sp->model()->folderKey(l->mapToSource(row));
    if (key.isEmpty())
        return;
    inspect(mw, QStringLiteral("main-shared-netsoff"));
    inspectRowMenu(l, row, QStringLiteral("main-shared-netsoff.menu-row"));
    SharedNets::s_askHook = [](QMessageBox &b) {
        b.show();
        settle(80);
        inspect(&b, QStringLiteral("dlg-shared-leave"));
        return false;
    };
    QStringList roots;
    for (const SharedFolder &f : core->library()->folders())
        roots << f.path;
    SharedNets::confirmLeaving(mw, core->library(), roots);
    SharedNets::s_askHook = nullptr;
}

void runAll(Core *core, MainWindow *mw)
{
    // ---- main window: every page and its sub-tabs, the Hotlist pane, the lists' menus
    for (const QString &id : MainWindow::pageIds()) {
        mw->showPage(id);
        settle(100);
        inspect(mw, QStringLiteral("main-") + id);
        if (Page *p = mw->page(id)) {
            if (id == QLatin1String("networks")) {
                for (const char *t : {"overview", "octomx", "bittorrent", "ed2k", "kad", "gnutella", "soulseek", "ed3k", "rats", "web", "http", "i2p"}) {   // [maps-1]
                    if (!p->selectSubTab(QString::fromLatin1(t)))
                        continue;   // HTTP and I2P: no tab yet
                    settle(60);
                    inspect(mw, QStringLiteral("main-networks-%1").arg(QString::fromLatin1(t)));
                    inspectListMenus(p, QStringLiteral("main-networks-%1").arg(QString::fromLatin1(t)));
                }
            } else {
                inspectListMenus(p, QStringLiteral("main-") + id);
            }
        }
    }
    // [search-1] the longest status line of the Search page: a full list ("Showing the first 9 of 23,412 results ...")
    mw->startSearch(QStringLiteral("ubuntu linux"));
    settle(600);
    inspect(mw, QStringLiteral("main-search-full"));
    mw->startSearch(QStringLiteral("ubuntu"));
    settle(600);
    inspect(mw, QStringLiteral("main-search-results"));
    if (Page *p = mw->page(QStringLiteral("search")))
        inspectListMenus(p, QStringLiteral("main-search-results"));
    if (Page *p = mw->page(QStringLiteral("chat"))) {
        mw->showPage(QStringLiteral("chat"));
        QString err;
        p->scriptCommand(QStringLiteral("join"), {QStringLiteral("OctoMX Lobby")}, &err);
        settle(300);
        inspect(mw, QStringLiteral("main-chat-room"));
        inspectListMenus(p, QStringLiteral("main-chat-room"));
    }
    mw->showPage(QStringLiteral("transfers"));
    mw->setHotlistVisible(true);
    settle(100);
    inspect(mw, QStringLiteral("main-hotlist"));
    if (mw->hotlistPane())
        inspectListMenus(mw->hotlistPane(), QStringLiteral("main-hotlist"));
    mw->setHotlistVisible(false);
    closeOthers(mw);
    inspectInsideMenus(core, mw);   // [bundle-1]
    inspectEd3k(core, mw);          // [lang-4]
    inspectPublished(core, mw);     // [pubview]
    inspectFolderNets(core, mw);    // [net-611]
    picturesOfTheColumn();          // [pubview] part 3, only with MX_PUBVIEW_PICTURES

    // ---- the menus of the window
    inspectMenu(mw->helpMenu(), QStringLiteral("menu-help"));
    inspectMenu(mw->settingsButtonMenu(), QStringLiteral("menu-settings"));
    if (TrayController *t = TrayController::of(mw))
        inspectMenu(t->trayMenu(), QStringLiteral("menu-tray"));
    closeOthers(mw);

    // ---- Settings: every page
    mw->openSettings();
    settle(200);
    if (auto *d = mw->findChild<SettingsDialog *>()) {
        for (const QString &id : d->pageIds()) {
            d->showPage(id);
            settle(40);
            inspect(d, QStringLiteral("settings-") + QString(id).replace(QLatin1Char('/'), QLatin1Char('-')));
        }
        d->close();
        settle(100);
    }
    closeOthers(mw);
    // [pkg-1c] installed by a system package (the .deb): the Updates choices disabled with the note, and the Links page
    // with the note of the registration for all users
    {
        mx::upd::Layout lay;
        lay.systemPackage.installed = true;
        lay.systemPackage.manager = QStringLiteral("apt");
        lay.systemPackage.package = QStringLiteral("octomx");
        lay.systemPackage.upgrade = QStringLiteral("sudo apt update && sudo apt upgrade");
        UpdateController::setLayoutForTests(lay);
        auto *os = static_cast<FakeOsIntegration *>(OsIntegration::createFake());
        os->attach(core->settings());
        for (bool &w : os->systemWide)
            w = true;
        mw->openSettings();
        settle(200);
        if (auto *d = mw->findChild<SettingsDialog *>()) {
            for (const QString &id : {QStringLiteral("misc/system"), QStringLiteral("misc/links")}) {
                d->showPage(id);
                settle(40);
                inspect(d, QStringLiteral("settings-") + QString(id).replace(QLatin1Char('/'), QLatin1Char('-')) + QStringLiteral("-package"));
            }
            d->close();
            settle(100);
        }
        closeOthers(mw);
        delete os;
        UpdateController::resetLayout();
    }
    // [links-1] Windows: another program holds magnet: and .torrent by the user's choice (UserChoice): the rows'
    // notes (check the box...), then after a click on each box the notes of the opened Windows Settings, in
    // the wording of Windows 10 and of Windows 11 (each row's state has room for three lines)
    for (int release : {10, 11}) {
        static QTemporaryDir regDir;
        OsIntegration::Options o;
        o.exePath = QStringLiteral("C:/Users/demo/OctoMX/octomx.exe");
        o.registryIni = regDir.filePath(QStringLiteral("registry-%1.ini").arg(release));
        o.windowsRelease = release;
        {
            QSettings u(o.registryIni, QSettings::IniFormat);
            u.setValue(QStringLiteral("Classes/qBittorrent.Url.Magnet/shell/open/command/."), QStringLiteral("\"C:\\qBittorrent\\qbittorrent.exe\" \"%1\""));
            u.setValue(QStringLiteral("Classes/qBittorrent.File.Torrent/shell/open/command/."), QStringLiteral("\"C:\\qBittorrent\\qbittorrent.exe\" \"%1\""));
            u.setValue(QStringLiteral("Microsoft/Windows/Shell/Associations/UrlAssociations/magnet/UserChoice/ProgId"), QStringLiteral("qBittorrent.Url.Magnet"));
            u.setValue(QStringLiteral("Microsoft/Windows/CurrentVersion/Explorer/FileExts/.torrent/UserChoice/ProgId"), QStringLiteral("qBittorrent.File.Torrent"));
        }
        OsIntegration *os = OsIntegration::createRegistry(o);
        os->attach(core->settings());
        OsIntegration::setOpenUrlHook([](const QString &) { return true; });
        mw->openSettings(QStringLiteral("misc/links"));
        settle(200);
        if (auto *d = mw->findChild<SettingsDialog *>()) {
            const QString base = QStringLiteral("settings-misc-links-windows%1").arg(release);
            inspect(d, base + QStringLiteral("-choice"));
            for (const char *box : {"set_misc_associateMagnet", "set_misc_associateTorrent"})
                if (auto *b = d->findChild<QAbstractButton *>(QLatin1String(box)))
                    b->click();
            settle(40);
            inspect(d, base + QStringLiteral("-opened"));
            d->close();
            settle(100);
        }
        closeOthers(mw);
        OsIntegration::setOpenUrlHook(nullptr);
        delete os;
    }

    // ---- Setup Wizard: every page (the custom path)
    {
        auto *wz = new SetupWizard(core);
        wz->show();
        settle(150);
        inspect(wz, QStringLiteral("wizard-welcome"));
        if (auto *c = wz->findChild<QAbstractButton *>(QStringLiteral("wizCustom")))
            c->click();
        for (int i = 0; i < 10; ++i) {
            const int before = wz->currentId();
            wz->next();
            settle(150);
            if (wz->currentId() == before)
                break;
            inspect(wz, QStringLiteral("wizard-%1").arg(wz->currentPage() && !wz->currentPage()->objectName().isEmpty()
                                                             ? wz->currentPage()->objectName()
                                                             : QString::number(wz->currentId())));
        }
        wz->hide();
        delete wz;
    }

    // ---- the dialogs and windows
    const TransferInfo t = firstDownload(core);
    dialog(new AboutDialog(core, mw), QStringLiteral("dlg-about"));
    // [lang-1] rebase round: Rename (iss-12), with its hints: a file of the new name is there, a name repaired
    {
        static QTemporaryDir folder;
        QFile taken1080(folder.filePath(QStringLiteral("Big Buck Bunny 1080p.mkv")));
        if (!taken1080.open(QIODevice::WriteOnly)) qWarning("lang_fit: cannot make the file of a taken name");
        taken1080.close();
        const QList<RenameDialog::Choice> one = {RenameDialog::Choice{QStringLiteral("Big Buck Bunny.mkv"), QString(), QStringLiteral("Big Buck Bunny.mkv"), folder.path()}};
        const QList<RenameDialog::Choice> inner = {
            RenameDialog::Choice{RenameDialog::tr("The file \"%1\"").arg(QStringLiteral("Big Buck Bunny.mkv")), QStringLiteral("Big Buck Bunny/Big Buck Bunny.mkv"), QStringLiteral("Big Buck Bunny.mkv"), QString()},
            RenameDialog::Choice{RenameDialog::tr("The folder \"%1\" (the whole download)").arg(QStringLiteral("Big Buck Bunny")), QString(), QStringLiteral("Big Buck Bunny"), QString()}};
        dialog(new RenameDialog(one, QStringLiteral("Big Buck Bunny.mkv"), QString(), mw), QStringLiteral("dlg-rename"));
        auto *taken = new RenameDialog(one, QStringLiteral("Big Buck Bunny.mkv"), QString(), mw);
        taken->edit()->setText(QStringLiteral("Big Buck Bunny 1080p.mkv"));
        dialog(taken, QStringLiteral("dlg-rename-taken"));
        auto *repaired = new RenameDialog(inner, QStringLiteral("Big Buck Bunny"), QString(), mw);
        repaired->edit()->setText(QStringLiteral("Big Buck Bunny: 1080p?.mkv"));
        dialog(repaired, QStringLiteral("dlg-rename-repaired"));
    }
    dialog(new LegalNotice(true, mw), QStringLiteral("dlg-legal-readonly"));
    dialog(new LegalNotice(false, mw), QStringLiteral("dlg-legal"));
    dialog(new ClosePrompt(true, mw), QStringLiteral("dlg-close-prompt"));
    dialog(new ClosingWindow(mw), QStringLiteral("dlg-closing"));
    dialog(new ChangeNameDialog(QStringLiteral("DemoUser"), mw), QStringLiteral("dlg-change-name"));
    dialog(new CustomExtensionsDialog(QStringLiteral("mkv,iso"), mw), QStringLiteral("dlg-custom-extensions"));
    dialog(new ServerDialog(QCoreApplication::translate("mx::ui::NetworksPage", "Add Server"), mw), QStringLiteral("dlg-server"));
    dialog(new AddLinkDialog(mw, core->settings()), QStringLiteral("dlg-add-link"));
    dialog(new ChatWarningDialog(mw), QStringLiteral("dlg-chat-warning"));
    dialog(new AddIgnoreDialog(mw), QStringLiteral("dlg-add-ignore"));
    dialog(new NewAutoResponderDialog(mw), QStringLiteral("dlg-new-auto-responder"));
    dialog(new AutoRespondersWindow(core->settings(), mw), QStringLiteral("dlg-auto-responders"));
    dialog(new ShareFolderDialog(QDir::tempPath(), mw), QStringLiteral("dlg-share-folder"));
    dialog(new SharedFileTypesDialog(core->library(), core->settings(), mw), QStringLiteral("dlg-shared-file-types"));
    dialog(new PreviewWithDialog(QStringLiteral("big_buck_bunny_720p.mkv"), QStringLiteral("player"), QStringLiteral("vlc"), mw),
           QStringLiteral("dlg-preview-with"));
    {
        QList<PreviewFile> pf;
        PreviewFile a;
        a.index = 0;
        a.name = QStringLiteral("big_buck_bunny_720p.mkv");
        a.size = 158008374;
        a.done = 52000000;
        a.media = true;
        a.ready = true;
        pf << a;
        a.index = 1;
        a.name = QStringLiteral("big_buck_bunny_1080p.mkv");
        a.ready = false;
        a.reason = QStringLiteral("Preview: needs the beginning of the file");
        pf << a;
        dialog(new PreviewFileDialog(QStringLiteral("Big Buck Bunny"), pf, mw), QStringLiteral("dlg-preview-file"));
    }
    {
        QList<RemoveItem> items;
        RemoveItem it;
        it.t = t;
        it.disk.known = true;
        it.disk.bytes = 52000000;
        it.disk.total = 158008374;
        it.disk.paths << QDir::temp().filePath(QStringLiteral("big_buck_bunny_720p.mkv.part"));
        it.disk.folder = QDir::tempPath();
        items << it;
        dialog(new RemoveDownloadDialog(items, mw), QStringLiteral("dlg-remove-download"));
        items << it;
        dialog(new RemoveDownloadDialog(items, mw), QStringLiteral("dlg-remove-downloads"));
        // [seed-611] a finished torrent: the keep line says that it keeps seeding
        it.disk.finished = true;
        it.disk.torrent = true;
        it.disk.bytes = it.disk.total;
        it.disk.paths = {QDir::temp().filePath(QStringLiteral("big_buck_bunny_720p.mkv"))};
        items = {it};
        dialog(new RemoveDownloadDialog(items, mw), QStringLiteral("dlg-remove-download-torrent"));
        items << it;
        dialog(new RemoveDownloadDialog(items, mw), QStringLiteral("dlg-remove-downloads-torrent"));
    }
    {
        DeleteTexts dt;
        dt.title = QObject::tr("Delete File");
        dt.question = QObject::tr("Delete the file \"%1\" from your disk?").arg(QStringLiteral("big_buck_bunny_720p.mkv"));
        dt.target = QDir::temp().filePath(QStringLiteral("big_buck_bunny_720p.mkv"));
        dt.button = QObject::tr("Delete File");
        dialog(new DeleteFilesDialog(dt, mw), QStringLiteral("dlg-delete-files"));
    }
    {   // [ask-612] a new torrent meets files in its folder; a file that is here already
        TransferInfo x;
        x.id = QStringLiteral("exist-fit");
        x.name = QStringLiteral("Sample Show Season 2");
        x.existWait = 2;
        x.existFolder = QDir::temp().filePath(QStringLiteral("Downloads/Incoming"));
        x.existFiles = {QStringLiteral("Sample Show Season 2/2x01 Opening Night.mkv")};
        x.existSameSize = 0;
        dialog(new ExistingFilesDialog(x, mw), QStringLiteral("dlg-exist-one"));
        for (int i = 2; i <= 8; ++i)
            x.existFiles << QStringLiteral("Sample Show Season 2/2x0%1 Another Long Episode Title.mkv").arg(i);
        x.existSameSize = 3;
        dialog(new ExistingFilesDialog(x, mw), QStringLiteral("dlg-exist-many"));
        HereFile h;
        h.path = QDir::temp().filePath(QStringLiteral("Downloads/Incoming/Sample Single Clip.bin"));
        h.name = QStringLiteral("Sample Single Clip.bin");
        dialog(new AlreadyHereDialog({h}, mw), QStringLiteral("dlg-already-here"));
        HereFile h2 = h;
        h2.path = QDir::temp().filePath(QStringLiteral("Downloads/Incoming/Sample Show Season 2"));
        h2.torrentRow = true;
        dialog(new AlreadyHereDialog({h, h2}, mw), QStringLiteral("dlg-already-here-many"));
    }
    // [clear-612] Transfers ▸ Clear Complete asks first: one download, one torrent, many with one torrent, many torrents;
    // [mine-612] torrents that have stopped seeding: one, one of many, many beside seeding ones
    dialog(new ClearCompleteDialog(1, 0, 0, mw), QStringLiteral("dlg-clear-complete-one"));
    dialog(new ClearCompleteDialog(1, 1, 0, mw), QStringLiteral("dlg-clear-complete-torrent"));
    dialog(new ClearCompleteDialog(150, 1, 0, mw), QStringLiteral("dlg-clear-complete-many-one-torrent"));
    dialog(new ClearCompleteDialog(150, 148, 0, mw), QStringLiteral("dlg-clear-complete-many"));
    dialog(new ClearCompleteDialog(1, 0, 1, mw), QStringLiteral("dlg-clear-complete-stopped"));
    dialog(new ClearCompleteDialog(150, 1, 1, mw), QStringLiteral("dlg-clear-complete-many-one-stopped"));
    dialog(new ClearCompleteDialog(150, 100, 48, mw), QStringLiteral("dlg-clear-complete-many-stopped"));
    if (!t.id.isEmpty()) {
        dialog(new EditTrackersDialog(core->transfers(), t, mw), QStringLiteral("dlg-edit-trackers"));
        dialog(new EditManyTrackersDialog(core->transfers(), {t, t}, mw), QStringLiteral("dlg-edit-many-trackers"));
    }
    {
        SearchHit h;
        h.fileName = QStringLiteral("ubuntu-24.04.3-desktop-amd64.iso");
        h.size = 6110000000LL;
        dialog(new FileDownloadDialog(h, core->transfers()->partialFiles(), QDir::tempPath(), mw, core->settings()),
               QStringLiteral("dlg-file-download"));
        dialog(new LoadIncompleteDialog(core->transfers()->partialFiles(), QDir::tempPath(), mw), QStringLiteral("dlg-load-incomplete"));
    }
    {
        QList<BundleFile> files;
        for (int i = 0; i < 3; ++i) {
            BundleFile f;
            f.path = QStringLiteral("Big Buck Bunny/part%1.mkv").arg(i + 1);
            f.size = 50000000 + i;
            f.index = i;
            files << f;
        }
        dialog(new BundleFilesDialog(QStringLiteral("Big Buck Bunny"), files, {0, 1}, mw), QStringLiteral("dlg-bundle-files"));
        {   // [mine-614] opened again while its row is in the list: the line that says so
            auto *d = new BundleFilesDialog(QStringLiteral("Big Buck Bunny"), files, {0}, mw);
            d->showAskSetting(core->settings());
            d->setFilesHere({0});
            d->showInList();
            dialog(d, QStringLiteral("dlg-bundle-files-in-list"));
        }
        // [parent-files] the same window while it fetches the list, and when the fetch failed (Try Again)
        TorrentFilesAsk ask;
        ask.hashes.btih = QByteArray(20, 'b');
        ask.name = QStringLiteral("Big Buck Bunny");
        ask.torrentUrls << QStringLiteral("https://index.example/big-buck-bunny.torrent");
        if (MockTorrentFiles *m = mockTorrentFiles(core)) *m->manual = true;   // the demo core does not answer
        for (const bool failed : {false, true}) {
            auto *d = new BundleFilesDialog(ask.name, {}, {}, mw);
            auto *w = new TorrentFilesWindow(d, core->search(), ask, TorrentPick());
            w->setParent(d);
            w->start({});
            if (failed)
                emit core->search()->torrentFilesFailed(w->ticket(), QStringLiteral("No peer of the swarm sent the file list within 120 s."));
            dialog(d, failed ? QStringLiteral("dlg-torrent-files-failed") : QStringLiteral("dlg-torrent-files-fetching"));
        }
    }
    {
        UserRef u;
        u.name = QStringLiteral("DemoFriend");
        u.net = Net::Overlay;
        dialog(new BrowseWindow(core, mw, u), QStringLiteral("win-browse"));
        dialog(new WhoisWindow(core, mw, u), QStringLiteral("win-whois"));
        dialog(new PrivateMessageWindow(core, mw, u), QStringLiteral("win-private-message"));
        dialog(new IgnoredWindow(core, mw), QStringLiteral("win-ignored"));
    }
    dialog(new ServerMessagesWindow(core, Net::ED2K, QString(), mw), QStringLiteral("win-server-messages"));
    dialog(new ConnectionTestDialog(core, mw), QStringLiteral("dlg-connection-test"));
    dialog(new ProblemReportDialog(core, false, QDateTime::currentDateTime(), mw), QStringLiteral("dlg-problem-report"));
    // [lang-4] the question an ed3k:nodes link asks (a message box the main window exec()s): a timer inspects and
    // cancels it from inside that loop
    {
        bool done = false, seen = false;
        QTimer::singleShot(80, qApp, [&done, &seen] {
            if (auto *b = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                seen = true;
                inspect(b, QStringLiteral("box-ed3k-node-lists"));
                b->reject();
            }
            done = true;
        });
        mw->askEd3kNodeSource(QStringLiteral("ed3k:nodes?url=https%3A%2F%2Fnodes.example%2Flist&key=") + QString(51, QLatin1Char('b')) +
                              QLatin1Char('a'));
        QElapsedTimer t;
        t.start();
        while (!done && t.elapsed() < 2000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (!seen)
            fprintf(stderr, "box-ed3k-node-lists: the question did not show\n");
    }
    closeOthers(mw);
}

} // namespace

int main(int argc, char **argv)
{
    QCommandLineParser cl;
    QStringList rawArgs;
    for (int i = 0; i < argc; ++i)
        rawArgs << QString::fromLocal8Bit(argv[i]);
    const QCommandLineOption oLang(QStringLiteral("lang"), QStringLiteral("language"), QStringLiteral("code"), QStringLiteral("en"));
    const QCommandLineOption oScale(QStringLiteral("scale"), QStringLiteral("percent"), QStringLiteral("pct"), QStringLiteral("100"));
    const QCommandLineOption oShots(QStringLiteral("shots"), QStringLiteral("pictures"), QStringLiteral("dir"));
    const QCommandLineOption oReport(QStringLiteral("report"), QStringLiteral("report file"), QStringLiteral("file"));
    const QCommandLineOption oStrict(QStringLiteral("strict"), QStringLiteral("fail on a cut text"));
    const QCommandLineOption oOnly(QStringLiteral("only"), QStringLiteral("window name regex"), QStringLiteral("re"));
    const QCommandLineOption oStrictU(QStringLiteral("strict-untranslated"), QStringLiteral("fail on an untranslated text"));
    const QCommandLineOption oKnown(QStringLiteral("known"), QStringLiteral("accepted findings"), QStringLiteral("file"));
    const QCommandLineOption oMarkup(QStringLiteral("markup"), QStringLiteral("every translation is markup before its text"));
    const QCommandLineOption oOutline(QStringLiteral("outline"), QStringLiteral("outlines without hinting, as macOS"));
    const QCommandLineOption oTaller(QStringLiteral("taller-boxes"), QStringLiteral("check box and radio button rows that many px taller"),
                                     QStringLiteral("px"), QStringLiteral("0"));
    const QCommandLineOption oNarrower(QStringLiteral("narrower-combos"), QStringLiteral("combo box text fields that many px narrower"),
                                       QStringLiteral("px"), QStringLiteral("0"));
    const QCommandLineOption oWider(QStringLiteral("wider"), QStringLiteral("glyph width in percent"), QStringLiteral("pct"), QStringLiteral("100"));
    const QCommandLineOption oScreen(QStringLiteral("screen"), QStringLiteral("screen size"), QStringLiteral("WxH"), QStringLiteral("2560x1600"));
    const QCommandLineOption oTheme(QStringLiteral("theme"), QStringLiteral("theme id"), QStringLiteral("id"));
    cl.addOptions({oLang, oScale, oShots, oReport, oStrict, oOnly, oStrictU, oKnown, oMarkup, oWider, oOutline, oScreen, oTaller, oNarrower, oTheme});
    cl.parse(rawArgs);
    g.lang = cl.value(oLang);
    g.scale = cl.value(oScale).toInt();
    g.only = QRegularExpression(cl.value(oOnly));
    g.markup = cl.isSet(oMarkup);
    const QStringList screenWH = cl.value(oScreen).split(QLatin1Char('x'));
    const int screenW = screenWH.value(0).toInt(), screenH = screenWH.value(1).toInt();
    if (screenW < 640 || screenH < 480) {
        fprintf(stderr, "--screen: <width>x<height>, at least 640x480\n");
        return 2;
    }
    setGlyphWidthForTests(cl.value(oWider).toInt());   // [mac-fit] before the first font is made
    setOutlineGlyphsForTests(cl.isSet(oOutline));
    setTallerIndicatorRowsForTests(cl.value(oTaller).toInt());   // [lang-5]
    setNarrowerComboFieldsForTests(cl.value(oNarrower).toInt());   // [small-613]
    MarkupWatch watch;   // counts only in a --markup run (no other name holds its mark)
    qputenv("MX_UI_SCALE", QByteArray::number(g.scale));
    qputenv("MX_DEMO_FROZEN", "1");
    qputenv("MX_PORT_MAPPING", "0");
    // an offscreen screen large enough for 150 % (the default 800x600 one limits the scale to 100 %)
    QTemporaryDir screenDir;
    QString startDir;
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") || qgetenv("QT_QPA_PLATFORM") == "offscreen") {
        const QString cfg = screenDir.filePath(QStringLiteral("screen.json"));
        QFile f(cfg);
        if (f.open(QIODevice::WriteOnly))
            f.write(QStringLiteral("{ \"synchronousWindowSystemEvents\": false, \"windowFrameMargins\": false, \"screens\": [ { \"name\": \"fit\", "
                                   "\"x\": 0, \"y\": 0, \"width\": %1, \"height\": %2, \"logicalDpi\": 96, \"logicalBaseDpi\": 96, \"dpr\": 1 } ] }")
                        .arg(screenW).arg(screenH).toUtf8());
        f.close();
#ifdef Q_OS_WIN
        // [wine-fit] Qt cuts the platform's arguments at every ':', so "C:\...\screen.json" was the file "C": a
        // fatal error before the first line (exit 2 under wine, nothing on stderr). The file is named from its own
        // folder, the current one while the application starts (the temporary folder can be on another drive)
        const QString arg = QStringLiteral("screen.json");
        startDir = QDir::currentPath();
        QDir::setCurrent(screenDir.path());
#else
        const QString arg = cfg;
#endif
        qputenv("QT_QPA_PLATFORM", QByteArray("offscreen:configfile=") + arg.toUtf8());
    }

    preApplicationSetup();
    QApplication app(argc, argv);
    if (!startDir.isEmpty())
        QDir::setCurrent(startDir);   // relative --report, --known and --shots paths
    // the same profile folder and free space in every run: pictures of two runs can be compared pixel by pixel
    qputenv("MX_FREE_SPACE_BYTES", "149250000000");
    const QString profile = QDir(QDir::tempPath()).filePath(QStringLiteral("mx_langfit-%1-%2/profile").arg(g.lang).arg(g.scale));
    QDir(profile).removeRecursively();
    QDir().mkpath(profile);
    MockOptions o;
    o.frozen = true;
    Core *core = createMockCoreWithOptions(profile, o);
    if (cl.isSet(oTheme))   // [net-611] before the colours are attached
        core->settings()->setValue(QString(keys::ui::Theme), cl.value(oTheme));
    Colors::instance()->attach(core->settings());
    migrateLegacySettings(core->settings());
    translation::setForcedLanguage(g.lang);
    translation::follow(core->settings());
    if (translation::currentLanguage() != g.lang) {
        fprintf(stderr, "language %s is not available (now: %s)\n", qPrintable(g.lang), qPrintable(translation::currentLanguage()));
        return 2;
    }
    MarkupTranslator markup;
    if (g.markup)
        QCoreApplication::installTranslator(&markup);   // the last one installed is asked first
    applyUiScale(core->settings());
    installClassicLook(&app);
    // [wine-fit] what the texts were measured with (a run on another system can be compared)
    fprintf(stderr, "font %s from %s, platform %s\n", qPrintable(uiFontFamily()), qPrintable(uiFontSource()),
            qPrintable(QGuiApplication::platformName()));
    core->start();
    // [net-611] a folder with networks switched off (its Path column, its menu, the Published column's words)
    if (!core->library()->folders().isEmpty()) {
        const QString first = core->library()->folders().first().path;
        core->library()->setFolderNet({first}, Net::Gnutella, false);
        core->library()->setFolderNet({first}, Net::ED2K, false);
    }
    SettingsBinder::setMessageHook([](QWidget *, const QString &, const QString &) {});
    SettingsBinder::setAskHook([](QWidget *, const QString &, const QString &, int, int def) { return def; });
    if (cl.isSet(oShots)) {
        g.shotsDir = QDir(cl.value(oShots)).filePath(QStringLiteral("%1-%2").arg(g.lang).arg(g.scale));
        QDir().mkpath(g.shotsDir);
    }
    auto *mw = new MainWindow(core);
    QSize mwSize = SS(1024, 689);
    if (cl.isSet(oScreen))   // [lang-3] as MainWindow's first-run size: never beyond the work area
        mwSize = mwSize.boundedTo(QGuiApplication::primaryScreen()->availableGeometry().size() - SS(8, 31)).expandedTo(mw->minimumSize());
    mw->resize(mwSize);
    mw->move(0, 0);
    fprintf(stderr, "scale %d %%, screen %s, main window %dx%d\n", qRound(uiScale() * 100), qPrintable(cl.value(oScreen)),
            mwSize.width(), mwSize.height());
    mw->show();
    settle(400);
    runAll(core, mw);

    QStringList out;
    out << QStringLiteral("# lang %1 scale %2: %3 windows, %4 cut, %5 overlap, %6 untranslated, %7 list headers cut, %8 accelerators twice")
               .arg(g.lang).arg(g.scale).arg(g.windows.size()).arg(g.cut).arg(g.overlap).arg(g.untranslated).arg(g.header).arg(g.accel);
    if (g.markup)
        out << QStringLiteral("# markup: %1 labels showed a translated text with markup, %2 interpreted it; %3 file accesses to its sources")
                   .arg(QString::number(g.markupLabels), QString::number(g.interpreted), QString::number(g_markupAccesses.load()));
    out << g.lines;
    const QByteArray text = out.join(QLatin1Char('\n')).toUtf8() + '\n';
    if (cl.isSet(oReport)) {
        QFile f(cl.value(oReport));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write(text);
        fprintf(stdout, "%s\n", qPrintable(out.first()));
    } else {
        fwrite(text.constData(), 1, size_t(text.size()), stdout);
    }
    fflush(stdout);
    // [lang-1] --known: findings that are accepted (the same place is cut in English too, a name, a key, Qt's own
    // button): "window<TAB>KIND<TAB>part of the line" per line; only the others fail a strict run
    QList<QStringList> known;
    if (cl.isSet(oKnown)) {
        QFile kf(cl.value(oKnown));
        if (kf.open(QIODevice::ReadOnly | QIODevice::Text))
            for (const QString &l : QString::fromUtf8(kf.readAll()).split(QLatin1Char('\n'))) {
                const QStringList k = l.split(QLatin1Char('\t'));
                if (l.startsWith(QLatin1Char('#')) || k.size() < 3)
                    continue;
#ifndef Q_OS_MACOS
                if (k.size() >= 4 && k.at(3) == QLatin1String("macos"))   // a fourth field "macos": accepted only there
                    continue;
#endif
                known << k;
            }
    }
    int newCut = 0, newUntranslated = 0;
    for (const QString &l : std::as_const(g.lines)) {
        const QStringList f = l.split(QLatin1Char('\t'));
        if (f.size() < 3)
            continue;
        bool isKnown = false;
        for (const QStringList &k : std::as_const(known))
            isKnown = isKnown || (f.at(0) == k.at(0) && f.at(1) == k.at(1) && f.at(2).contains(k.at(2)));
        if (isKnown)
            continue;
        const bool cut = f.at(1) == QLatin1String("CUT") || f.at(1) == QLatin1String("OVERLAP") || f.at(1) == QLatin1String("ACCEL");
        const bool untr = f.at(1) == QLatin1String("UNTRANSLATED");
        newCut += cut ? 1 : 0;
        newUntranslated += untr ? 1 : 0;
        if ((cut && cl.isSet(oStrict)) || (untr && cl.isSet(oStrictU)))
            fprintf(stdout, "NOT KNOWN: %s\n", qPrintable(l));
    }
    const bool fail = (cl.isSet(oStrict) && newCut > 0) || (cl.isSet(oStrictU) && newUntranslated > 0) ||
                      (g.markup && (g.interpreted > 0 || g_markupAccesses.load() > 0 || g.markupLabels == 0));
    if (g.markup)
        fprintf(stdout, "%s\n", qPrintable(out.at(1)));
    delete mw;
    core->shutdown();
    QTimer::singleShot(3000, &app, &QCoreApplication::quit);
    QObject::connect(core, &Core::shutdownFinished, &app, &QCoreApplication::quit);
    app.exec();
    delete core;
    QDir(profile).removeRecursively();
    return fail ? 1 : 0;
}
