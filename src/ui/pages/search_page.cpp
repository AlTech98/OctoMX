// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/exist_ask.h"   // [ask-612]
#include "ui/pages/search_page.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtGui/QClipboard>
#include <QtCore/QRegularExpression>
#include <QtGui/QShortcut>
#include <QtGui/QGuiApplication>
#include <QtCore/QStringListModel>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QKeyEvent>
#include <QtWidgets/QCompleter>
#include <QtGui/QPainter>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLabel>
#include <QtWidgets/QStyle>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QStackedWidget>

#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/save_folder.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/dialogs/torrent_files_window.h"
#include "ui/kit/format.h"   // [parent-files]
#include <QtCore/QUrlQuery>   // [parent-files]
#include "ui/dialogs/file_download_dialog.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/tips.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/file_types.h"
#include "ui/kit/fit_layout.h"
#include "ui/kit/fit_need.h"
#include "ui/kit/list_view.h"
#include "ui/kit/session.h"
#include "ui/kit/widgets.h"
#include "ui/kit/launcher.h"
#include "ui/kit/links.h"
#include "ui/kit/scale.h"
#include "ui/kit/text_filter.h"
#include "ui/main_window.h"
#include "ui/models/search_model.h"

namespace mx::ui {

namespace {
// file-type buttons: caption key (a UI-side setting, editable in Settings), type key, default caption
const struct { const char *labelKey; const char *typeKey; const char *def; } kTypeButtons[] = {
    {"search/typeButtonAudioLabel", "search/typeButtonAudio", QT_TRANSLATE_NOOP("QObject", "Audio")},
    {"search/typeButtonVideoLabel", "search/typeButtonVideo", QT_TRANSLATE_NOOP("QObject", "Video")},
    {"search/typeButtonPicturesLabel", "search/typeButtonPictures", QT_TRANSLATE_NOOP("QObject", "Pictures")},
};

// links that download directly (no hash to look up): http(s) URLs and .torrent files
bool looksLikeDirectLink(const QString &s)
{
    return ((s.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
             s.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) && !s.contains(QLatin1Char(' '))) ||
           (s.endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive) && QFileInfo(s).isFile());
}

// [set-1] one list for every warning (download from Search or Browse, opening a file)
bool dangerous(const QString &name)
{
    return launcher::isDangerousFile(name);
}

// Keyword edit: Enter starts the search (the completer must not swallow it).
class KeywordEdit : public QLineEdit {
public:
    using QLineEdit::QLineEdit;
    std::function<void()> onEnter;
    std::function<void()> onHistory;   // [ui-e] Alt+Down / F4: the recent searches menu

protected:
    void keyPressEvent(QKeyEvent *e) override
    {
        if (onHistory && (e->key() == Qt::Key_F4 || (e->key() == Qt::Key_Down && (e->modifiers() & Qt::AltModifier)))) {
            onHistory();
            return;
        }
        if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && onEnter) {
            if (completer() && completer()->popup() && completer()->popup()->isVisible())
                completer()->popup()->hide();
            onEnter();
            return;
        }
        QLineEdit::keyPressEvent(e);
    }
};
} // namespace

// ------------------------------------------------------------------------------------ SearchTab

SearchTab::SearchTab(mx::Core *core, MainWindow *mw, QWidget *parent) : QWidget(parent), m_core(core), m_main(mw)
{
    setObjectName(QStringLiteral("searchTab"));
    buildControls();

    m_model = new SearchModel(this);
    // [set-1] a new tab shows the paths when the setting is on (the button was latched, the list
    // showed names only)
    m_model->setShowFullPaths(m_fullPaths->isChecked());
    m_proxy = new SearchProxy(this);
    m_proxy->setSourceModel(m_model);
    m_list = new MxListView(this);
    m_list->setObjectName(QStringLiteral("searchResults"));
    m_list->setTreeMode(true);
    m_list->setModel(m_proxy);
    // [ui-g] the always visible results filter (was the hidden Ctrl+F bar): name, network, status, user
    m_filterRow = new FilterRow(tr("Filter results:"), QStringLiteral("searchFilter"), this);
    m_list->setFilterColumns({search::File, search::User, search::Network, search::Status});
    m_filterRow->attach(m_list);
    connect(m_list, &MxListView::filterApplied, this, &SearchTab::statusChanged);
    // [qa-1] UI_SPEC 3.4: File = "rest, >= 358", Status / Server 87 (search_idle_354b4: at 1024 px File is
    // 486 px and the columns end ~30 px before the frame, room kept for the scroll bar)
    // [ui-e] File | Size | Time | Bitrate | Freq | Network | Peers | Status (+ the classic User / Speed /
    // Ping, hidden until chosen from the header menu); File takes the slack of a wider window
    m_list->setDefaultColumnWidths({358, 80, 49, 46, 41, 112, 52, 150, 80, 47, 47});
    m_list->setDefaultHiddenColumns({search::User, search::Speed, search::Ping});
    m_list->setFillColumns({search::File, search::Status});
    m_list->setFillWeights({4, 1});
    // [ui-g] no reserved strip for the scroll bar any more: the columns always end at the list's edge
    m_list->setStateKey(core->settings(), QStringLiteral("search"));
    m_model->setFlagSuspects(core->settings()->b(keys::search::FlagSuspects));
    m_proxy->setHideSuspects(core->settings()->b(keys::search::HideSuspects));
    m_proxy->setMinConnectionRank(m_connection->currentData().toInt());   // search/defaultConnection
    connect(m_list, &MxListView::rowActivated, this, &SearchTab::downloadIndex);
    connect(m_list->selectionModel(), &QItemSelectionModel::currentRowChanged, this, &SearchTab::statusChanged);
    connect(m_list, &MxListView::contextMenuAt, this, &SearchTab::showContextMenu);
    // [ui-e] Ctrl+V anywhere on the page outside the text boxes: a pasted magnet: / ed2k:// / http link or
    // .torrent path starts downloading (in the keyword box a link still searches by hash)
    auto *paste = new QShortcut(QKeySequence::Paste, this, nullptr, nullptr, Qt::WidgetWithChildrenShortcut);
    connect(paste, &QShortcut::activated, this, [this] {
        const QString text = QGuiApplication::clipboard()->text().trimmed();
        QStringList links;
        for (const QString &l : text.split(QRegularExpression(QStringLiteral("[\\r\\n]+")), Qt::SkipEmptyParts))
            links << l.trimmed();
        if (links.isEmpty()) {
            m_main->showNotice(tr("The clipboard holds no link to download."));
            return;
        }
        m_main->addLinks(links);
    });

    m_flush = new QTimer(this);
    m_flush->setSingleShot(true);
    m_flush->setInterval(250);
    connect(m_flush, &QTimer::timeout, this, &SearchTab::flushSome);   // [search-1]

    SearchService *s = core->search();
    connect(s, &SearchService::hitsChanged, this, &SearchTab::onHits);
    connect(s, &SearchService::searchFinished, this, &SearchTab::onFinished);
    connect(s, &SearchService::hitsRemoved, this, &SearchTab::onRemoved);
    // [iss-2] a source had more than the list holds: the status line says so
    connect(s, &SearchService::searchCutsChanged, this, [this](quint32 id) {
        if (id && id == m_id)
            emit statusChanged();
    });
    // [qa-1] a download action must create a Transfers row or say why not: when the file list of a
    // bundle (e.g. an index-only torrent from a web index) cannot be fetched, download every file
    m_bundleTimer = new QTimer(this);
    m_bundleTimer->setSingleShot(true);
    m_bundleTimer->setInterval(30000);
    connect(m_bundleTimer, &QTimer::timeout, this, [this] { startWholeBundle(tr("no answer")); });
    connect(s, &SearchService::bundleFilesUnavailable, this, [this](quint32 id, const QString &key, const QString &reason) {
        if (id == m_id && !m_bundleDialogKey.isEmpty() && key == m_bundleDialogKey)
            startWholeBundle(reason);
    });
    // [ui-h] Settings > Search "Groups of duplicate results expanded by default": a result that several
    // users have (two or more source rows) opens by itself; bundles (file lists) stay closed
    auto expandGroups = [this](const QModelIndex &parent, int first, int last) {
        if (!m_core->settings()->b(keys::search::GroupsExpanded))
            return;
        const QModelIndex top = parent.isValid() ? parent : QModelIndex();
        for (int r = parent.isValid() ? 0 : first; r <= (parent.isValid() ? 0 : last); ++r) {
            const QModelIndex vi = parent.isValid() ? top : m_proxy->index(r, 0);
            const QModelIndex src = m_list->mapToSource(vi);
            if (!src.isValid() || src.parent().isValid() || m_list->isExpanded(vi))
                continue;
            const SearchHit &h = m_model->hitAt(src.row());
            if (!h.isBundle && m_proxy->rowCount(vi) >= 2)
                m_list->expand(vi);
        }
    };
    connect(m_proxy, &QAbstractItemModel::rowsInserted, this, expandGroups);
    connect(m_proxy, &QAbstractItemModel::modelReset, this, [this, expandGroups] {
        if (m_proxy->rowCount() > 0)
            expandGroups(QModelIndex(), 0, m_proxy->rowCount() - 1);
    });
    connect(m_proxy, &QAbstractItemModel::layoutChanged, this, [this, expandGroups] {
        if (m_applying)
            return;   // [search-1] a batch of results: its rows follow one by one (dataChanged)
        if (m_proxy->rowCount() > 0)
            expandGroups(QModelIndex(), 0, m_proxy->rowCount() - 1);
    });
    // [search-1] a big batch adds its rows and source rows in one layout change and then names each row
    connect(m_proxy, &QAbstractItemModel::dataChanged, this, [this, expandGroups](const QModelIndex &tl, const QModelIndex &br) {
        if (m_applying && tl.isValid() && br.isValid())
            expandGroups(tl.parent(), tl.row(), br.row());
    });
    // expanding a bundle row whose file list is unknown asks the core for it
    connect(m_list, &QTreeView::expanded, this, [this](const QModelIndex &vi) {
        const QModelIndex src = m_list->mapToSource(vi);
        if (!src.isValid() || src.parent().isValid())
            return;
        const SearchHit &h = m_model->hitAt(src.row());
        if (h.isBundle && h.files.isEmpty() && m_id)
            m_core->search()->requestBundleFiles(m_id, h.key);
    });
}

SearchTab::~SearchTab()
{
    if (m_id)
        m_core->search()->closeSearch(m_id);
}

void SearchTab::buildControls()
{
    Settings *st = m_core->settings();
    m_label = new StaticText(tr("Artist and / or Title"), this);
    m_clear = new VerticalButton(tr("CLEAR"), this);
    m_clear->setObjectName(QStringLiteral("searchClear"));
    auto *e1 = new KeywordEdit(this);
    auto *e2 = new KeywordEdit(this);
    e1->onEnter = [this] { startSearch(); };
    e2->onEnter = [this] { startSearch(); };
    m_edit1 = e1;
    m_edit2 = e2;
    m_edit1->setTextMargins(-1, 0, 0, 0);
    m_edit2->setTextMargins(-1, 0, 0, 0);
    m_edit1->setObjectName(QStringLiteral("searchText"));
    m_edit2->setObjectName(QStringLiteral("searchText2"));
    connect(m_clear, &QAbstractButton::clicked, this, [this] {
        m_edit1->clear();
        m_edit2->clear();
        if (m_list)
            m_list->hideFilter();   // [ui-g] the results filter too
        m_edit1->setFocus();
    });
    m_clear->setToolTip(tr("Empty both search fields and the results filter, to type a new search"));

    // [ui-e] recent searches: a drop-down arrow in the keyword box (and Alt+Down), "Clear Search History"
    {
        const int sz = S(16);
        QPixmap arrow(sz, sz);
        arrow.fill(Qt::transparent);
        QPainter pa(&arrow);
        const int w = (S(7) | 1), h = w / 2 + 1, x0 = (sz - w) / 2, y0 = (sz - h) / 2 + 1;
        for (int i = 0; i < h; ++i)
            pa.fillRect(QRect(x0 + i, y0 + i, w - 2 * i, 1), chrome::Text);
        pa.end();
        m_historyAction = m_edit1->addAction(QIcon(arrow), QLineEdit::TrailingPosition);
        m_historyAction->setObjectName(QStringLiteral("searchHistoryButton"));
        m_historyAction->setToolTip(tr("Recent searches"));
        connect(m_historyAction, &QAction::triggered, this, &SearchTab::showHistoryMenu);
        e1->onHistory = [this] { showHistoryMenu(); };
        m_historyAction->setVisible(m_core->settings()->b(keys::ui::SearchHistoryMenu));
        connect(m_core->settings(), &Settings::changed, this, [this](const QString &key, const QVariant &v) {
            if (key == QLatin1String(keys::ui::SearchHistoryMenu))
                m_historyAction->setVisible(v.toBool());
        });
    }

    m_historyModel = new QStringListModel(this);
    m_completer = new QCompleter(m_historyModel, this);
    m_completer->setCaseSensitivity(Qt::CaseInsensitive);
    m_completer->setCompletionMode(QCompleter::PopupCompletion);
    updateCompleter();

    auto mk = [this](const QString &text, const char *name) {
        auto *b = new PushButton(text, this);
        b->setObjectName(QString::fromLatin1(name));
        return b;
    };
    m_search = mk(tr("Search"), "searchGo");
    m_download = mk(tr("Download"), "searchDownload");
    m_resume = mk(tr("Manually Resume..."), "searchManualResume");
    m_newWindow = mk(tr("Search In New Window"), "searchNewWindow");
    m_availTop = mk(tr("Available Files On Top"), "searchAvailOnTop");
    m_fullPaths = mk(tr("Show Full Paths"), "searchFullPaths");
    m_stop = mk(tr("Stop"), "searchStop");
    m_close = mk(tr("Close"), "searchClose");
    m_pingScreen = mk(tr("Ping On-Screen Results"), "searchPingScreen");
    m_pingAll = mk(tr("Ping All Results"), "searchPingAll");
    m_all = mk(tr("All"), "searchAll");   // [ui-f] All Files, first of the quick buttons
    m_audio = mk(tr("Audio"), "searchAudio");
    m_video = mk(tr("Video"), "searchVideo");
    m_pictures = mk(tr("Pictures"), "searchPictures");
    // [ui-g] more quick types on a wide window (the owner: "add also archive and cd-image")
    m_moreTypes << mk(tr("Documents"), "searchDocuments") << mk(tr("Software"), "searchSoftware")
                << mk(tr("Archives"), "searchArchives") << mk(tr("Disc Images"), "searchDiscImages");
    for (PushButton *b : {m_all, m_audio, m_video, m_pictures})
        b->setCheckable(true);   // the button of the current filter looks pressed (latched)
    {
        static const char *const codes[] = {"documents", "software", "archives", "discimages"};
        for (int i = 0; i < m_moreTypes.size(); ++i) {
            PushButton *b = m_moreTypes[i];
            const QString code = QString::fromLatin1(codes[i]);
            b->setCheckable(true);
            b->setProperty("typeCode", code);
            b->setToolTip(tr("Search only for this kind of file: %1").arg(filetypes::description(code)));
            b->hide();
            connect(b, &QPushButton::clicked, this, [this, code] { setFileTypeCode(code); });
        }
    }
    m_all->setToolTip(filetypes::description(QStringLiteral("any")));
    m_availTop->setCheckable(true);
    m_fullPaths->setCheckable(true);
    m_fullPaths->setChecked(st->b(keys::search::ShowFullPaths));

    // [ui-g] what each button does (item 5 of the ui-g brief)
    m_search->setToolTip(tr("Ask every connected network for files whose names contain all the words typed on the left. "
                            "A magnet, ed2k or http link, or a file hash, searches for that one file."));
    m_download->setToolTip(tr("Start downloading the selected results; they appear on the Transfers page. "
                              "Double-clicking a result does the same."));
    m_resume->setToolTip(tr("Continue a partial file you already have (for example from another program) with the selected "
                            "result as its source: choose the partial file, OctoMX checks and completes it."));
    m_newWindow->setToolTip(tr("Run this search in a new tab and keep the results of the current one"));
    m_availTop->setToolTip(tr("Sort the files that can be downloaded right now (free sources, seeds) to the top of the list"));
    m_fullPaths->setToolTip(tr("Show the folder each file is in on the sharing computer, not only its name"));
    m_stop->setToolTip(tr("Stop asking the networks; the results found so far stay in the list"));
    m_close->setToolTip(tr("Close this search tab and its results"));
    m_pingScreen->setToolTip(tr("Measure the response time of the users in the visible rows. Lower is better, "
                                "and users who do not answer are probably offline."));
    m_pingAll->setToolTip(tr("Measure the response time of the users of every result, also those scrolled out of view. "
                             "Takes longer with many results."));
    connect(m_search, &QPushButton::clicked, this, &SearchTab::startSearch);
    connect(m_download, &QPushButton::clicked, this, &SearchTab::downloadSelected);
    connect(m_resume, &QPushButton::clicked, this, &SearchTab::manuallyResumeSelected);
    connect(m_newWindow, &QPushButton::clicked, this, [this] { emit newWindowRequested(m_edit1->text(), m_edit2->text()); });
    connect(m_availTop, &QPushButton::toggled, this, [this](bool on) { m_proxy->setAvailableOnTop(on); });
    connect(m_fullPaths, &QPushButton::toggled, this, [this](bool on) {
        m_model->setShowFullPaths(on);
        m_core->settings()->setValue(keys::search::ShowFullPaths, on);
    });

    connect(m_stop, &QPushButton::clicked, this, &SearchTab::stopSearch);
    connect(m_close, &QPushButton::clicked, this, &SearchTab::closeRequested);
    connect(m_pingScreen, &QPushButton::clicked, this, [this] { ping(false); });
    connect(m_pingAll, &QPushButton::clicked, this, [this] { ping(true); });

    // Auto Find Sources / Auto Enter Queue (UI_SPEC §3.4)
    m_afs = new MenuButton(this);
    m_afs->setObjectName(QStringLiteral("searchAfs"));
    m_afs->addChoice(tr("Never"), 0, tr("Auto Find Sources - Never"));
    for (int m : {10, 15, 20, 25, 30, 40, 50, 60})
        m_afs->addChoice(tr("Every %1 min").arg(m), m, tr("Auto Find Sources - %1m").arg(m));
    m_afs->setCurrentData(st->i(keys::search::AutoFindSourcesMin));
    m_afs->setToolTip(tr("While a download started from here still misses parts, search again for more sources every "
                         "few minutes (here the interval). Click to change the interval, or choose Never."));
    connect(m_afs, &MenuButton::choiceChanged, this, [this](const QVariant &v) {
        m_core->settings()->setValue(keys::search::AutoFindSourcesMin, v.toInt());
        if (v.toInt() > 0)
            m_core->settings()->setValue(keys::transfers::SourceSearchIntervalMin, v.toInt());
    });
    m_aeq = new MenuButton(this);
    m_aeq->setObjectName(QStringLiteral("searchAeq"));
    m_aeq->addChoice(tr("Never"), 0, tr("Auto Enter Queue - Never"));
    for (int n : {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 15, 20, 25, 30, 35, 40, 45, 50, 60, 70, 80, 90, 100})
        m_aeq->addChoice(QString::number(n), n, tr("Auto Enter Queue - %1").arg(n));
    m_aeq->setCurrentData(st->i(keys::search::AutoEnterQueue));
    m_aeq->setToolTip(tr("When a user's uploads are busy, wait in their queue only if your place is at most this number. "
                         "A longer queue is left when the download has other sources to use. Click to change it."));
    connect(m_aeq, &MenuButton::choiceChanged, this, [this](const QVariant &v) {
        m_core->settings()->setValue(keys::search::AutoEnterQueue, v.toInt());
    });

    // file type (UI_SPEC §3.4 + §8.4, [ui-f] §8.11): labels generated from the type table
    m_fileType = new MenuButton(this);
    m_fileType->setObjectName(QStringLiteral("searchFileType"));
    filetypes::populateMenu(m_fileType, true);
    m_fileType->setTextFitter([this](const QVariant &, const QFontMetrics &fm, int room) {
        return filetypes::fittedButtonText(m_typeCode, fm, room);   // also "custom:mkv,srt" behind the "custom" entry
    });
    for (QMenu *menu : filetypes::menusOf(m_fileType))
        connect(menu, &QMenu::hovered, this, [this](QAction *a) {
            if (!a->statusTip().isEmpty())
                m_main->showNotice(a->statusTip());   // the whole extension list in the status bar
        });
    m_customExts = parseExtensionList(st->s(keys::search::CustomExtensions));
    // the last type used is the default of the next search (search/defaultType holds the code)
    setFileType(fileTypeCodeForText(st->s(keys::search::DefaultType)));
    connect(m_fileType, &MenuButton::choiceChanged, this, &SearchTab::onFileTypeChosen);
    updateTypeButtons();
    const QList<PushButton *> typeBtns = {m_audio, m_video, m_pictures};
    for (int i = 0; i < 3; ++i)
        connect(typeBtns[i], &QPushButton::clicked, this, [this, i] {
            const QString text = m_core->settings()->s(QString::fromLatin1(kTypeButtons[i].typeKey));
            setFileTypeCode(fileTypeCodeForText(text));
        });
    connect(m_all, &QPushButton::clicked, this, [this] { setFileTypeCode(QStringLiteral("any")); });

    // networks (UI_SPEC §8.4)
    m_networks = new MenuButton(this);
    m_networks->setObjectName(QStringLiteral("searchNetworks"));
    m_networks->addChoice(tr("All Available Networks"), QString());
    m_networks->addSeparator();
    m_networks->addChoice(tr("OctoMX Peer Network"), netName(Net::Overlay));
    m_networks->addChoice(tr("BitTorrent (DHT)"), netName(Net::BitTorrent));
    m_networks->addChoice(tr("eD2k Servers"), netName(Net::ED2K));
    m_networks->addChoice(tr("Kad"), netName(Net::Kad));
    m_networks->addChoice(tr("Gnutella"), netName(Net::Gnutella));
    m_networks->addChoice(tr("Soulseek"), netName(Net::Soulseek));   // [slsk-1]
    if (st->b(keys::ed3k::Enabled))                                   // [ed3k-1] only while it is on
        m_networks->addChoice(tr("ed3k (preview)"), netName(Net::Ed3k));
    m_networks->addChoice(tr("Web Torrent Indexes"), netName(Net::Web));
    m_networks->setCurrentData(st->s(keys::ui::SearchNetworkFilter));
    m_networks->setToolTip(tr("Which network the next search asks: all networks that are online, or only one of them"));
    connect(m_networks, &MenuButton::choiceChanged, this, [this](const QVariant &v) {
        m_core->settings()->setValue(keys::ui::SearchNetworkFilter, v.toString());
    });

    // connection filter
    m_connection = new MenuButton(this);
    m_connection->setObjectName(QStringLiteral("searchConnection"));
    m_connection->addChoice(connectionTextForRank(0), 0);
    m_connection->addSeparator();
    for (int r = kConnectionSpeedRankMax; r >= 1; --r)   // [qa-1] modern connection types, fastest first
        m_connection->addChoice(connectionTextForRank(r), r);
    m_connection->setCurrentData(connectionRankForText(st->s(keys::search::DefaultConnection)));
    m_connection->setToolTip(tr("Hide results from users whose declared connection is slower than this. "
                                "Results without a declared speed (most BitTorrent and eD2k) always stay."));
    connect(m_connection, &MenuButton::choiceChanged, this, [this](const QVariant &v) {
        m_proxy->setMinConnectionRank(v.toInt());
        m_core->settings()->setValue(keys::search::DefaultConnection, connectionTextForRank(v.toInt()));
    });

    // the same keys change from the Settings dialog / another search tab
    connect(st, &Settings::changed, this, [this](const QString &k, const QVariant &v) {
        if (k == keys::search::AutoFindSourcesMin)
            m_afs->setCurrentData(v.toInt());
        else if (k == keys::search::AutoEnterQueue)
            m_aeq->setCurrentData(v.toInt());
        else if (k == keys::search::DefaultType && !m_everSearched && fileTypeCodeForText(v.toString()) != m_typeCode)
            setFileType(fileTypeCodeForText(v.toString()));
        else if (k == keys::search::DefaultConnection && !m_everSearched) {
            m_connection->setCurrentData(connectionRankForText(v.toString()));
            m_proxy->setMinConnectionRank(m_connection->currentData().toInt());
        } else if (k.startsWith(QLatin1String("search/typeButton")))
            updateTypeButtons();
        else if (k == keys::search::FlagSuspects)
            m_model->setFlagSuspects(v.toBool());
        else if (k == keys::search::HideSuspects)
            m_proxy->setHideSuspects(v.toBool());
        else if (k == keys::search::ShowFullPaths && m_fullPaths->isChecked() != v.toBool())
            m_fullPaths->setChecked(v.toBool());   // [set-1] from the Settings dialog: every tab
        else if (k == keys::search::AutoComplete)
            updateCompleter();                     // [set-1] at once, not at the next search
    });

    m_legend << new LegendItem(QString(keys::colors::MatchIncomplete), tr("Matches incomplete local file"), this)
             << new LegendItem(QString(keys::colors::CanJoinDownload), tr("Can be added to running multi-point download"), this)
             << new LegendItem(QString(keys::colors::CurrentlyDownloading), tr("Currently downloading"), this);
}

void SearchTab::persistFilters()
{
    m_core->settings()->setValue(keys::search::DefaultType, m_typeCode);
    // the coarse media type of the last search (ui/searchType, schema enum)
    SearchQuery q;
    applyFileTypeToQuery(q);
    static const char *const types[] = {"any", "audio", "video", "image", "document", "software", "archive", "any"};
    m_core->settings()->setValue(keys::ui::SearchType, QString::fromLatin1(types[qBound(0, int(q.type), 7)]));
}

QString SearchTab::fileTypeCode() const
{
    return m_typeCode;
}

void SearchTab::setFileTypeCode(const QString &code)
{
    setFileType(code);
    persistFilters();
    m_main->showNotice(filetypes::description(m_typeCode));
}

void SearchTab::setFileType(const QString &code)
{
    FileTypeFilter f = FileTypeFilter::fromCode(code);
    if (!f.isValid() || (f.kind == QLatin1String("custom") && f.custom.isEmpty()))
        f = FileTypeFilter::fromCode(QStringLiteral("any"));
    QString data = f.code();
    if (f.kind == QLatin1String("custom")) {
        m_customExts = f.custom;
        data = QStringLiteral("custom");
        for (QAction *a : m_fileType->menu()->actions())
            if (a->data().toString() == data)
                a->setProperty("buttonText", filetypes::buttonText(f.code()));
    }
    m_fileType->setCurrentData(data);
    if (m_fileType->currentData().toString() != data) {   // not in the menu (cannot happen for a valid code)
        f = FileTypeFilter::fromCode(QStringLiteral("any"));
        m_fileType->setCurrentData(f.code());
    }
    m_typeCode = f.code();
    updateFileTypeButton();
}

void SearchTab::onFileTypeChosen(const QVariant &data)
{
    const QString previous = m_typeCode;
    if (data.toString() == QLatin1String("custom")) {
        // the dialog runs after the menu has closed
        QTimer::singleShot(0, this, [this, previous] { askCustomExtensions(previous); });
        return;
    }
    setFileTypeCode(data.toString());
}

std::function<bool(QString *)> SearchTab::s_customExtensionsHook;

void SearchTab::askCustomExtensions(const QString &previousCode)
{
    Settings *st = m_core->settings();
    QString text = (m_customExts.isEmpty() ? parseExtensionList(st->s(keys::search::CustomExtensions)) : m_customExts)
                       .join(QLatin1Char(' '));
    bool ok = false;
    if (s_customExtensionsHook) {
        ok = s_customExtensionsHook(&text);
    } else {
        CustomExtensionsDialog dlg(text, this);
        ok = dlg.exec() == QDialog::Accepted;
        text = dlg.text();
    }
    const QStringList exts = parseExtensionList(text);
    if (!ok || exts.isEmpty()) {
        setFileType(previousCode);   // Cancel (or nothing usable typed): the filter stays as it was
        if (ok)
            m_main->showNotice(tr("No file extension typed: the file type stays %1.").arg(filetypes::buttonText(m_typeCode)));
        return;
    }
    st->setValue(keys::search::CustomExtensions, exts.join(QLatin1Char(' ')));
    setFileTypeCode(QStringLiteral("custom:") + exts.join(QLatin1Char(',')));
}

void SearchTab::updateFileTypeButton()
{
    // the text fits the button (fewer extensions rather than a clipped label); the tool tip has them all
    m_fileType->refitText();
    m_fileType->setToolTip(filetypes::description(m_typeCode));
    // the quick button of the current filter looks pressed (All = All Files)
    Settings *st = m_core->settings();
    const QList<PushButton *> btns = {m_audio, m_video, m_pictures};
    m_all->setChecked(m_typeCode == QLatin1String("any"));
    bool any = m_all->isChecked();
    updateSearchLabel();
    for (int i = 0; i < btns.size(); ++i) {
        const QString preset = fileTypeCodeForText(st->s(QString::fromLatin1(kTypeButtons[i].typeKey)));
        const bool on = !any && preset == m_typeCode;   // two presets with the same type: the first
        btns[i]->setChecked(on);
        any = any || on;
    }
    for (PushButton *b : std::as_const(m_moreTypes)) {   // [ui-g]
        const bool on = !any && b->property("typeCode").toString() == m_typeCode;
        b->setChecked(on);
        any = any || on;
    }
}

QString SearchTab::searchLabelFor(const QString &typeCode)
{
    // [ui-g] the owner: "Artist and / or Title" only when audio is chosen. Both lines are keywords that
    // must all appear in the name (the second line may also hold a link or a HASH> line).
    const QString kind = typeCode.section(QLatin1Char(':'), 0, 0);
    if (kind == QLatin1String("audio") || kind == QLatin1String("mp3") || kind == QLatin1String("lossless"))
        return tr("Artist and / or Title");
    if (kind == QLatin1String("video"))
        return tr("Title of the film or show");
    if (kind == QLatin1String("pictures"))
        return tr("Words in the picture's name");
    if (kind == QLatin1String("documents"))
        return tr("Title or author");
    if (kind == QLatin1String("software"))
        return tr("Program name");
    if (kind == QLatin1String("archives") || kind == QLatin1String("discimages") || kind == QLatin1String("torrents"))
        return tr("Name or words");
    if (kind == QLatin1String("servers"))
        return tr("Server list name");
    if (kind == QLatin1String("clr"))
        return tr("Colour scheme name");
    return tr("File name or words");
}

QString SearchTab::searchLabel() const
{
    return m_label ? m_label->text() : QString();
}

void SearchTab::updateSearchLabel()
{
    if (!m_label)
        return;
    m_label->setText(searchLabelFor(m_typeCode));
    // the second line: a title for music, more words for everything else
    const QString kind = m_typeCode.section(QLatin1Char(':'), 0, 0);
    const bool audio = kind == QLatin1String("audio") || kind == QLatin1String("mp3") || kind == QLatin1String("lossless");
    m_edit2->setPlaceholderText(audio ? QString() : tr("more words (optional)"));
    m_edit1->setToolTip(audio ? tr("Artist or title, or words of the file name. All words of both lines must appear in the name.")
                              : tr("Words of the file name; all words of both lines must appear. A magnet or ed2k link or a "
                                   "hash searches for that file."));
    m_edit2->setToolTip(audio ? tr("Title or more words (optional); all words of both lines must appear in the name")
                              : tr("More words that must also appear in the name (optional)"));
}

void SearchTab::updateTypeButtons()
{
    Settings *st = m_core->settings();
    const QList<PushButton *> btns = {m_audio, m_video, m_pictures};
    for (int i = 0; i < 3; ++i) {
        const QVariant v = st->value(QString::fromLatin1(kTypeButtons[i].labelKey));
        // [lang-1] the default caption (also when it was stored unchanged) in the language of the interface
        const QString def = QCoreApplication::translate("QObject", kTypeButtons[i].def);
        const QString stored = v.toString().trimmed();
        const QString caption = stored.isEmpty() || stored == QLatin1String(kTypeButtons[i].def) ? def : v.toString();
        btns[i]->setText(caption);
        btns[i]->setToolTip(filetypes::description(fileTypeCodeForText(st->s(QString::fromLatin1(kTypeButtons[i].typeKey)))));
    }
    updateFileTypeButton();
}

void SearchTab::applyFileTypeToQuery(SearchQuery &q) const
{
    FileTypeFilter::fromCode(m_typeCode).applyTo(q);   // [ui-f] type, extension(s), bitrate limits
}

void SearchTab::showHistoryMenu()
{
    if (!m_core->settings()->b(keys::ui::SearchHistoryMenu))
        return;
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("searchHistoryMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const QStringList hist = m_core->search()->history();
    for (const QString &h : hist.mid(0, 20)) {
        QAction *a = menu->addAction(literalMenuText(h));
        connect(a, &QAction::triggered, this, [this, h] {
            m_edit1->setText(h);
            m_edit2->clear();
            startSearch();
        });
    }
    if (hist.isEmpty())
        menu->addAction(tr("(no recent searches)"))->setEnabled(false);
    menu->addSeparator();
    QAction *clear = menu->addAction(tr("Clear Search History"), this, [this] {
        m_core->search()->clearHistory();
        updateCompleter();
        m_main->showNotice(tr("The search history is cleared."));
    });
    clear->setEnabled(!hist.isEmpty());
    menu->setMinimumWidth(m_edit1->width());
    tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
    menu->popup(m_edit1->mapToGlobal(QPoint(0, m_edit1->height())));
}

void SearchTab::updateCompleter()
{
    if (m_core->settings()->b(keys::search::AutoComplete)) {
        m_historyModel->setStringList(m_core->search()->history());
        m_edit1->setCompleter(m_completer);
    } else {
        m_edit1->setCompleter(nullptr);
    }
}

void SearchTab::resizeEvent(QResizeEvent *)
{
    // geometry measured on web/search_idle_354b4_wikipedia.png (page coordinates, page top = client y 48).
    // [ui-g] on a window at least kWideFormWidth design px wide the left block grows by 266 px: wider
    // keyword fields, four more quick type buttons (Documents, Software, Archives, Disc Images) and wider
    // network / connection menus; the button block moves right with it. 800 x 600 keeps the classic rows.
    m_wideForm = toDesign(width()) >= kWideFormWidth;
    const int E = m_wideForm ? 266 : 0;   // extra width of the left block
    const int L = 334 + E;                // right edge of the left block
    const int y0 = 28;   // label
    m_label->setGeometry(SR(18, y0 - 1, 300 + E, 14));
    const int r1 = 41, r2 = 62, r3 = 83, r4 = 104;
    // the edits start under the CLEAR button's right edge (x 16), as in the original WinMX
    m_edit1->setGeometry(SR(16, r1, L - 18, 21));
    m_edit2->setGeometry(SR(16, r2, L - 18, 21));
    m_clear->setGeometry(SR(0, r1, 17, 42));
    m_clear->raise();
    m_search->setGeometry(SR(L, r1, 123, 42));
    m_download->setGeometry(SR(L + 123, r1, 123, 21));
    m_resume->setGeometry(SR(L + 246, r1, 123, 21));
    m_afs->setGeometry(SR(L + 123, r2, 123, 21));
    m_aeq->setGeometry(SR(L + 246, r2, 123, 21));
    // [ui-f] All | Audio | Video | Pictures in the 165 px of the classic three (54 54 57): All takes
    // 30, the others give 10 each; [ui-g] wide: Documents 70 | Software 60 | Archives 60 | Disc Images 76
    m_all->setGeometry(SR(0, r3, 30, 21));
    m_audio->setGeometry(SR(30, r3, 44, 21));
    m_video->setGeometry(SR(74, r3, 44, 21));
    m_pictures->setGeometry(SR(118, r3, 47, 21));
    static const int moreW[] = {70, 60, 60, 76};
    int x = 165;
    for (int i = 0; i < m_moreTypes.size(); ++i) {
        m_moreTypes[i]->setVisible(m_wideForm);
        m_moreTypes[i]->setGeometry(SR(x, r3, moreW[i], 21));
        x += moreW[i];
    }
    if (fit::autoFit()) {   // [lang-2a] a translation: the band of type buttons shared out by what each text needs
        QList<PushButton *> row{m_all, m_audio, m_video, m_pictures};
        for (PushButton *t : std::as_const(m_moreTypes))
            if (m_wideForm)
                row << t;
        QList<int> need;
        int total = 0, needSum = 0;
        bool tight = false;
        for (PushButton *b : std::as_const(row)) {
            need << buttonNeed(b);
            tight = tight || need.last() > b->width();
            total += b->width();
            needSum += need.last();
        }
        if (tight && needSum <= total) {   // only when a text does not fit: the spare room goes by designed width
            const int spare = total - needSum;
            int bx = row.first()->x(), given = 0;
            for (int i = 0; i < row.size(); ++i) {
                const int add = i == row.size() - 1 ? spare - given : spare * row.at(i)->width() / total;
                given += add;
                row.at(i)->setGeometry(bx, row.at(i)->y(), need.at(i) + add, row.at(i)->height());
                bx += need.at(i) + add;
            }
        }
    }
    m_fileType->setGeometry(SR(165 + E, r3, 169, 21));
    updateFileTypeButton();
    m_newWindow->setGeometry(SR(L, r3, 123, 21));
    m_availTop->setGeometry(SR(L + 123, r3, 123, 21));
    m_fullPaths->setGeometry(SR(L + 246, r3, 123, 21));
    m_networks->setGeometry(SR(0, r4, 165 + E / 2, 21));
    m_connection->setGeometry(SR(165 + E / 2, r4, 169 + E - E / 2, 21));
    m_stop->setGeometry(SR(L, r4, 62, 21));
    m_close->setGeometry(SR(L + 62, r4, 61, 21));
    m_pingScreen->setGeometry(SR(L + 123, r4, 123, 21));
    m_pingAll->setGeometry(SR(L + 246, r4, 123, 21));
    const int ly = 127;
    m_legend[0]->setGeometry(SR(4, ly, 210, 16));
    m_legend[1]->setGeometry(SR(223, ly, 290, 16));
    m_legend[2]->setGeometry(SR(522, ly, 200, 16));
    int legendRight = S(722);
    bool legendTight = false;
    for (LegendItem *li : std::as_const(m_legend))
        legendTight = legendTight || li->sizeHint().width() > li->width();
    if (fit::autoFit() && legendTight) {   // [lang-2a] a translation: each item as wide as its text, one after the other
        int lx = S(4);
        for (LegendItem *li : std::as_const(m_legend)) {
            const QRect r = li->geometry();
            li->setGeometry(lx, r.y(), qMax(r.width(), li->sizeHint().width()), r.height());
            lx += li->width() + S(9);
        }
        legendRight = lx - S(9);
    }
    // [ui-g] "Filter results:" directly above the list: beside the legend when it fits, else its own row
    const int fx = qMax(S(736), legendRight + S(14));
    int listTop = S(146);
    if (width() - fx - S(4) >= m_filterRow->preferredWidth()) {
        m_filterRow->setGeometry(fx, S(ly - 3), m_filterRow->preferredWidth(), S(21));
    } else {
        m_filterRow->setGeometry(S(4), S(147), qMin(width() - S(8), m_filterRow->preferredWidth()), S(21));
        listTop = S(171);
    }
    m_list->setGeometry(0, listTop, width(), height() - listTop);
}

QString SearchTab::label() const
{
    // a search by hash: the file's name (search_tabs_hash_expanded_group.png: "Artist with HASH ...")
    if (m_isHashSearch)
        return tr("\"%1 with HASH\"").arg(m_hashName);
    return QStringLiteral("\"%1\" \"%2\"").arg(m_t1, m_t2);
}

QString SearchTab::hashDisplayName(const QString &t1, const QString &t2)
{
    if (t2.startsWith(QLatin1String("HASH>"), Qt::CaseInsensitive) && !t1.isEmpty())
        return t1;
    const QString link = t2.isEmpty() ? t1 : t2;
    if (link.startsWith(QLatin1String("ed2k://"), Qt::CaseInsensitive)) {
        const QString n = QUrl::fromPercentEncoding(link.section(QLatin1Char('|'), 2, 2).toUtf8());
        if (!n.isEmpty())
            return n;
    } else if (link.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)) {
        // [qa-1] form-encoded: "+" is a space ("Big+Buck+Bunny"), and "&" inside a name is %26
        for (const QString &kv : QUrl(link).query(QUrl::FullyEncoded).split(QLatin1Char('&')))
            if (kv.startsWith(QLatin1String("dn=")))
                return QUrl::fromPercentEncoding(kv.mid(3).replace(QLatin1Char('+'), QLatin1Char(' ')).toUtf8());
    }
    if (!t1.isEmpty() && !looksLikeHashOrLink(t1))
        return t1;
    const QString h = link.section(QLatin1Char(':'), -1);
    return h.left(12) + (h.size() > 12 ? QStringLiteral("...") : QString());
}

QStringList SearchTab::statusFields() const
{
    QStringList out;
    if (!m_resumeFile.isEmpty())
        out << tr("Double-click the matching file to resume %1").arg(QFileInfo(m_resumeFile).fileName());
    if (!m_bundleDialogKey.isEmpty())
        out << tr("Getting the file list of the selected download...");
    if (!m_everSearched)
        return out;
    int n = m_model->hitCount();
    if (m_proxy->hasTypeFilter())   // [ui-f] rows the file type hides (a late file list) are not results
        for (int r = 0; r < m_model->hitCount(); ++r)
            if (!m_proxy->typeAccepts(m_model->hitAt(r)))
                --n;
    // [ui-g] the results filter: the count is what is shown
    if (m_list && !m_list->filterText().isEmpty() && n > 0) {
        const int shown = m_list->filterMatches();
        out.prepend(tr("%1 of %n result(s) shown (Filter results: %2)", nullptr, n).arg(shown).arg(m_list->filterText()));
    } else if (m_running && n == 0)
        out.prepend(tr("Waiting for results..."));
    else if (const qint64 found = filesFound(); found > n && n > 0) {
        // [search-1] the list is full (search/maxResults): how many files the networks found in all
        const int all = int(qMin<qint64>(found, INT_MAX));
        QString text;
        if (!m_running && m_stopped) {
            //: the status line when the search's list is full and the search was stopped. %1: the number of rows shown;
            //: %n: the number of files the networks found in all (it carries the plural)
            text = tr("Search stopped. Showing the first %1 of %n result(s): add a word to see others", nullptr, all);
        } else {
            //: the status line when the search's list is full. %1: the number of rows shown; %n: the number of files the
            //: networks found in all (it carries the plural)
            text = tr("Showing the first %1 of %n result(s): add a word to see others", nullptr, all);
        }
        out.prepend(text.arg(n));
    } else if (moreExist() && n > 0) {
        // [iss-2] the list is not all there is: say it, and what helps
        const QString count = tr("%n result(s)", nullptr, n);
        out.prepend(!m_running && m_stopped ? tr("Search stopped - %1, more exist: add a word to see others").arg(count)
                                            : tr("%1, more exist: add a word to see others").arg(count));
    } else if (!m_running && m_stopped)
        out.prepend(tr("Search stopped - %n result(s)", nullptr, n));   // [qa-1] the original WinMX: "164 results"
    else
        out.prepend(tr("%n result(s)", nullptr, n));
    // the selected row is a suspected fake: say why (also the rows' tooltip)
    const QModelIndex cur = m_list->selectionModel() ? m_list->currentIndex() : QModelIndex();
    if (cur.isValid()) {
        const QModelIndex src = m_list->mapToSource(cur);
        const QModelIndex top = src.parent().isValid() ? src.parent() : src;
        if (top.isValid() && top.row() < m_model->hitCount()) {
            const QString why = m_model->suspectReason(m_model->hitAt(top.row()));
            if (!why.isEmpty())
                out << tr("Suspected fake: %1").arg(why);
        }
    }
    return out;
}

qint64 SearchTab::filesFound() const
{
    if (!m_id || m_isHashSearch)
        return -1;
    for (const SearchCut &c : m_core->search()->searchCuts(m_id))
        if (c.net == Net::Unknown && c.reason == SearchCut::OurLimit)   // the search's own limit (SearchManager)
            return c.total;
    return -1;
}

bool SearchTab::moreExist() const
{
    return m_id && !m_isHashSearch && !m_core->search()->searchCuts(m_id).isEmpty();
}

QStringList SearchTab::statusFieldTips() const
{
    // the result count is the first field (statusFields() prepends it)
    const QStringList f = statusFields();
    if (f.isEmpty() || !moreExist() || (m_list && !m_list->filterText().isEmpty()))
        return {};
    return {cutsToolTip(m_core->search()->searchCuts(m_id))};
}

QString SearchTab::cutsToolTip(const QList<SearchCut> &cuts)
{
    QStringList lines;
    lines << tr("The list holds the first results of each source. These sources had more:");
    for (const SearchCut &c : cuts) {
        const QString who = c.source.isEmpty() ? netName(c.net) : c.source;
        QString what;
        switch (c.reason) {
        case SearchCut::SourceTotal:
            if (c.total >= 0 && c.delivered >= 0)
                what = tr("%n match(es), %1 fetched", nullptr, int(qMin<qint64>(c.total, INT_MAX))).arg(c.delivered);
            else if (c.total >= 0)
                what = tr("%n match(es)", nullptr, int(qMin<qint64>(c.total, INT_MAX)));
            else
                what = tr("more pages than were fetched");
            break;
        case SearchCut::FullPage:
            what = tr("the last page fetched was full");
            break;
        case SearchCut::OurLimit:
            what = c.limit > 0 ? tr("the limit of %n result(s) was reached", nullptr, c.limit) : tr("a result limit was reached");
            break;
        }
        lines << tr("%1: %2").arg(who, what);
    }
    lines << tr("A narrower search (one more word) shows others. The limits are in Settings: Search, Web Search and Rats Search.");
    return lines.join(QLatin1Char('\n'));
}

void SearchTab::setResumeFile(const QString &path)
{
    m_resumeFile = path;
    emit statusChanged();
}

QString SearchTab::hashQueryFor(const QString &t1, const QString &t2)
{
    // HASH> line: "HASH>9a2f...  -12345" (Search For Alternates) or a pasted link / raw hash
    QString h = t2;
    if (h.startsWith(QLatin1String("HASH>"), Qt::CaseInsensitive)) {
        h = h.mid(5).trimmed();
        const QStringList parts = h.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        h = parts.value(0);
        qint64 size = 0;
        for (const QString &p : parts.mid(1))
            if (p.startsWith(QLatin1Char('-')))
                size = p.mid(1).toLongLong();
        // an eD2k hash with its size becomes an ed2k:// link, so the size is known before any source answers
        if (size > 0 && h.size() == 32 && QByteArray::fromHex(h.toLatin1()).size() == 16)
            return QStringLiteral("ed2k://|file|%1|%2|%3|/").arg(t1.isEmpty() ? QStringLiteral("file") : t1, QString::number(size), h);
        return h;
    }
    if (looksLikeHashOrLink(t2))
        return t2;
    if (t2.isEmpty() && looksLikeHashOrLink(t1))
        return t1;
    return QString();
}

bool SearchTab::looksLikeHashOrLink(const QString &raw)
{
    const QString s = raw.trimmed();
    if (s.isEmpty() || s.contains(QLatin1Char(' ')))
        return false;
    if (s.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) || s.startsWith(QLatin1String("ed2k://"), Qt::CaseInsensitive))
        return true;
    QString h = s;
    static const char *const prefixes[] = {"urn:sha1:", "urn:btih:", "urn:tree:tiger:", "urn:ed2k:", "urn:ed2khash:",
                                           "ed2k:", "sha1:", "btih:", "tth:", "sha256:", "urn:"};
    for (const char *p : prefixes)
        if (h.startsWith(QLatin1String(p), Qt::CaseInsensitive)) {
            h = h.mid(int(qstrlen(p)));
            break;
        }
    auto all = [&h](bool (*ok)(QChar)) {
        for (QChar c : h)
            if (!ok(c))
                return false;
        return true;
    };
    const bool hex = all([](QChar c) { return c.isDigit() || (c.toLower() >= QLatin1Char('a') && c.toLower() <= QLatin1Char('f')); });
    const bool b32 = all([](QChar c) {
        const QChar u = c.toUpper();
        return (u >= QLatin1Char('A') && u <= QLatin1Char('Z')) || (u >= QLatin1Char('2') && u <= QLatin1Char('7'));
    });
    const int n = int(h.size());
    // 32 hex eD2k / MD4, 40 hex SHA-1 / BTIH, 64 hex SHA-256, 32 base32 SHA-1 / BTIH, 39 base32 TTH.
    // A pure-letter 32-char word is not a hash: require a digit.
    bool digit = false;
    for (QChar c : h)
        digit = digit || c.isDigit();
    return digit && ((hex && (n == 32 || n == 40 || n == 64)) || (b32 && (n == 32 || n == 39)));
}

void SearchTab::setTexts(const QString &t1, const QString &t2)
{
    m_edit1->setText(t1);
    m_edit2->setText(t2);
}

void SearchTab::startSearch()
{
    const QString t1 = m_edit1->text().trimmed();
    const QString t2 = m_edit2->text().trimmed();
    // an http(s) URL or a .torrent file downloads directly (UI_SPEC §8.4: the keyword lines accept links)
    if (t2.isEmpty() && looksLikeDirectLink(t1)) {
        m_main->addLinks({t1});
        m_edit1->clear();
        return;
    }
    if (t1.isEmpty() && t2.isEmpty())
        return;
    SearchService *s = m_core->search();
    if (m_id)
        s->closeSearch(m_id);
    m_pending.clear();
    m_model->clear();
    // magnet: / ed2k:// links and raw hashes (keyword line or the HASH> line): search by hash,
    // one row for that file whose sources grow as the networks answer
    const QString hashQuery = hashQueryFor(t1, t2);
    if (!hashQuery.isEmpty()) {
        m_t1 = t1;
        m_t2 = t2;
        m_running = true;
        m_stopped = false;
        m_everSearched = true;
        m_isHashSearch = true;
        m_proxy->setTypeFilter(SearchQuery());   // [ui-f] a hash names one file: no type filter
        m_hashName = hashDisplayName(t1, t2);
        m_id = s->searchHash(hashQuery);
        emit labelChanged();
        emit statusChanged();
        return;
    }
    m_isHashSearch = false;
    SearchQuery q;
    q.text = t1;
    q.text2 = t2;
    applyFileTypeToQuery(q);
    m_proxy->setTypeFilter(q);   // [ui-f] the merged list follows the same rule (late file lists, child names)
    const QString net = m_networks->currentData().toString();
    if (!net.isEmpty())
        q.networks = {netFromName(net)};
    q.maxResults = m_core->settings()->i(keys::search::MaxResults);
    if (q.maxResults <= 0)
        q.maxResults = 2000;
    m_t1 = t1;
    m_t2 = t2;
    m_running = true;
    m_stopped = false;
    m_everSearched = true;
    m_id = s->startSearch(q);
    emit labelChanged();
    emit statusChanged();
    updateCompleter();
}

void SearchTab::stopSearch()
{
    if (!m_id || !m_running)
        return;
    m_core->search()->stopSearch(m_id);
    flushPending();
    m_running = false;
    m_stopped = true;
    emit statusChanged();
}

void SearchTab::onHits(quint32 id, const QList<SearchHit> &hits)
{
    if (id != m_id || !m_id)
        return;
    m_pending << hits;
    if (!m_flush->isActive())
        m_flush->start();
    if (!m_bundleDialogKey.isEmpty()) {
        for (const SearchHit &h : hits)
            if (h.key == m_bundleDialogKey && wholeFileList(h.files)) {
                m_bundleDialogKey.clear();
                m_bundleTimer->stop();
                emit statusChanged();
                const SearchHit copy = h;
                QTimer::singleShot(0, this, [this, copy] { flushPending(); openBundleDialog(copy); });
                break;
            }
    }
}

// [search-1] the timer gives the list at most kFlushChunk results at a time and the rest a moment later, so a flood of
// results never holds the window longer than one part of it (a batch of 4,000 updated rows took 70 ms)
static constexpr int kFlushChunk = 500;

void SearchTab::flushSome()
{
    if (m_pending.size() <= kFlushChunk) {
        flushPending();
        return;
    }
    QList<SearchHit> rest = m_pending.mid(kFlushChunk);
    m_pending.resize(kFlushChunk);
    flushPending();
    m_pending = rest + m_pending;   // what came meanwhile stays after it
    m_flush->start(0);              // the rest after the events that wait (painting, input)
}

void SearchTab::flushPending()
{
    m_flush->stop();
    m_flush->setInterval(250);   // [search-1] flushSome() may have shortened it
    if (m_pending.isEmpty())
        return;
    // keep the first visible row in place while rows are inserted above it
    QScrollBar *vs = m_list->verticalScrollBar();
    const bool atTop = vs->value() == 0;
    const QPersistentModelIndex anchor = atTop ? QPersistentModelIndex() : QPersistentModelIndex(m_list->indexAt(QPoint(2, 2)));
    const QList<SearchHit> batch = m_pending;
    m_pending.clear();
    m_applying = true;   // [search-1]
    m_model->applyHits(batch);
    m_applying = false;
    if (anchor.isValid())
        m_list->scrollTo(anchor, QAbstractItemView::PositionAtTop);
    emit statusChanged();
}

void SearchTab::onRemoved(quint32 id, const QStringList &keys)
{
    if (id != m_id || !m_id)
        return;
    flushPending();   // apply queued updates first; the survivor follows in the next hitsChanged
    QScrollBar *vs = m_list->verticalScrollBar();
    QPersistentModelIndex anchor;
    if (vs->value() > 0) {
        // anchor on the first visible row that survives
        for (QModelIndex i = m_list->indexAt(QPoint(2, 2)); i.isValid(); i = m_list->indexBelow(i)) {
            const QModelIndex src = m_list->mapToSource(i);
            const QModelIndex top = src.parent().isValid() ? src.parent() : src;
            if (!keys.contains(m_model->hitAt(top.row()).key)) {
                anchor = i;
                break;
            }
        }
    }
    m_model->removeHits(keys);
    if (anchor.isValid())
        m_list->scrollTo(anchor, QAbstractItemView::PositionAtTop);
    emit statusChanged();
}

void SearchTab::openBundleDialog(const SearchHit &h)
{
    BundleFilesDialog dlg(h.fileName, h.files, {}, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    DownloadRequest req;
    req.name = h.fileName;
    req.size = h.size;
    req.hashes = h.hashes;
    req.sources = h.sources;
    req.wantedFiles = dlg.selectedIndexes();
    req.saveDir = m_saveDir;   // [ui-l]
    WindowStart ws(m_core);   // [ask-612]
    if (m_core->transfers()->download(req).isEmpty())   // [qa-1] never silent
        m_main->reportDownloadProblem(h.fileName, tr("The download could not be started."));
}

void SearchTab::onFinished(quint32 id)
{
    if (id != m_id)
        return;
    flushSome();   // [search-1] a long queue goes on in parts (each part updates the status)
    m_running = false;
    emit statusChanged();
}

bool SearchTab::confirmDownload(const SearchHit &h)
{
    Settings *st = m_core->settings();
    if (dangerous(h.fileName) && !Session::instance()->suppressDangerousWarning() &&
        !st->b(keys::transfers::SuppressDangerousWarning)) {
        if (ask(tr("OctoMX"),
                tr("You are about to download\n\n    %1\n\nThis is a program or script, or a file that can hide one. Such files may "
                   "carry a virus or other harmful code, so it is safer not to download it.\n\nDownload it all the same?\n\n"
                   "(This warning can be switched off for the rest of the session in the program settings.)")
                    .arg(h.fileName)) != QMessageBox::Yes)
            return false;
    }
    // a suspected fake: warn once per file (the same row is not asked about again in this tab)
    const QString why = m_model->suspectReason(h);
    if (!why.isEmpty() && !m_suspectConfirmed.contains(h.key)) {
        if (ask(tr("OctoMX"),
                tr("You are about to download\n\n%1\n\nIt looks like a fake:\n%2\n\nFiles like this are often "
                   "mislabelled, damaged or harmful.  Download it all the same?\n\n(Suspected fakes can be hidden in the "
                   "program settings, Search Options page.)")
                    .arg(h.fileName, why)) != QMessageBox::Yes)
            return false;
        m_suspectConfirmed.insert(h.key);
    }
    return true;
}

int SearchTab::ask(const QString &title, const QString &text)
{
    if (s_askHook)
        return s_askHook(title, text);
    QMessageBox box(QMessageBox::Warning, title, text, QMessageBox::Yes | QMessageBox::No, this);
    box.setObjectName(QStringLiteral("searchWarning"));
    // [qa-1] dialog_dangerous_file_warning.png: "Yes" is the default button and the long sentence is not
    // wrapped (the dialog is ~610 px wide); QMessageBox would wrap at 500 px
    box.setDefaultButton(QMessageBox::Yes);
    // [qa-2] the widest line, not line 5: the fake-file warning's line 5 is "looks like a fake:", which
    // made a 178-px box that cut every longer line off
    if (auto *label = box.findChild<QLabel *>(QStringLiteral("qt_msgbox_label"))) {
        int widest = 0;
        for (const QString &line : text.split(QLatin1Char('\n')))
            widest = qMax(widest, label->fontMetrics().horizontalAdvance(line));
        label->setMinimumWidth(qMin(widest + S(4), S(700)));
    }
    return box.exec();
}

std::function<int(const QString &, const QString &)> SearchTab::s_askHook;

void SearchTab::downloadIndex(const QModelIndex &viewIndex)
{
    const QModelIndex src = m_list->mapToSource(viewIndex);
    if (!src.isValid())
        return;
    const SearchHit h = m_model->hitFor(src.sibling(src.row(), 0));
    if (h.sources.isEmpty() && h.hashes.isEmpty()) {
        m_main->reportDownloadProblem(h.fileName, tr("This result has no source or link to download from."));
        return;
    }
    if (!confirmDownload(h))
        return;
    if (!m_resumeFile.isEmpty()) {
        // "Load Incomplete": this search looks for the file to resume
        if (resumeFrom(h, m_resumeFile))
            setResumeFile(QString());
        return;
    }
    if (h.isBundle && !wholeFileList(h.files)) {
        // [ui-e] file list unknown (e.g. a torrent only a web index listed, or the index names some of its files): the download starts at once,
        // its Transfers row appears now and fetches the torrent; files can be picked there later
        // (Select Files...). Owner report: waiting for the list looked like "nothing happens".
        WindowStart ws(m_core);   // [ask-612]
        if (m_core->transfers()->downloadHit(h, m_saveDir, true).isEmpty()) {   // [ask-files]
            m_main->reportDownloadProblem(h.fileName, tr("The download could not be started."));
            return;
        }
        if (m_core->settings()->b(keys::transfers::AskTorrentFiles))   // [ask-files]
            m_main->showNotice(tr("%1: its file list is fetched first; then you choose the files to download.").arg(h.fileName));
        else
            m_main->showNotice(tr("Downloading %1: the file list comes with the torrent (right-click it in Transfers and pick Select Files... to choose files).")
                                   .arg(h.fileName));
        markDownloading(src);
        return;
    }
    if (h.isBundle && h.files.size() > 1) {
        openBundleDialog(h);
    } else {
        // [ask-612] a file that is here already (the library, a finished download): asked first; the start itself runs
        // as a start of the window (a new torrent that meets files in its folder waits for the user)
        TransferService *ts = m_core->transfers();
        const QPersistentModelIndex row(src);
        QPointer<SearchTab> self(this);
        const QString dir = m_saveDir;
        const auto run = [ts, h, dir, self, row](bool again) {
            Q_UNUSED(again)   // the start mode says it (startChecked: WindowStart with again)
            const QString id = ts->downloadHit(h, dir, true);   // [ask-files]
            if (!self)
                return id;
            if (id.isEmpty())   // the core says why through downloadNotStarted; this covers a core that refuses silently
                self->m_main->reportDownloadProblem(h.fileName, tr("The download could not be started."));
            else if (row.isValid())
                self->markDownloading(row);
            return id;
        };
        startChecked(this, m_core, {CheckedStart{ts->hereForHit(h), run, h.key}});
        return;
    }
    markDownloading(src);
}

void SearchTab::startWholeBundle(const QString &why)
{
    if (m_bundleDialogKey.isEmpty())
        return;
    m_bundleTimer->stop();
    m_bundleDialogKey.clear();
    const SearchHit h = m_bundlePendingHit;
    m_bundlePendingHit = SearchHit();
    emit statusChanged();
    WindowStart ws(m_core);   // [ask-612]
    if (m_core->transfers()->downloadHit(h).isEmpty())
        m_main->reportDownloadProblem(h.fileName, tr("The download could not be started."));
    else
        m_main->showNotice(tr("The file list of %1 is not available (%2): downloading all of its files.").arg(h.fileName, why));
}

void SearchTab::markDownloading(const QModelIndex &src)
{
    // the row now matches a running download
    SearchHit marked = m_model->hitAt(src.parent().isValid() ? src.parent().row() : src.row());
    marked.currentlyDownloading = true;
    m_model->applyHits({marked});
}

DownloadRequest SearchTab::requestFor(const SearchHit &h)
{
    DownloadRequest req;
    req.name = h.fileName;
    req.size = h.size;
    req.hashes = h.hashes;
    req.sources = h.sources;
    return req;
}

bool SearchTab::resumeFrom(const SearchHit &h, const QString &file)
{
    DownloadRequest req = requestFor(h);
    req.saveDir = m_saveDir;   // [ui-l]
    const QString id = m_core->transfers()->resumeDownload(req, file);
    if (id.isEmpty()) {
        QMessageBox::warning(this, tr("OctoMX"),
                             tr("Unable to resume from\n\n%1\n\nThe file is larger than the download, cannot be read, or is "
                                "already used by another download.")
                                 .arg(QDir::toNativeSeparators(file)));
        return false;
    }
    rememberResumedFile(m_core->settings(), id, file);
    const int row = m_model->rowOfKey(h.key);
    if (row >= 0)
        markDownloading(m_model->index(row, 0));
    return true;
}

void SearchTab::rememberResumedFile(Settings *s, const QString &transferId, const QString &file)
{
    QVariantMap m = s->value(QStringLiteral("ui/resumedFiles")).toMap();
    m.insert(transferId, file);
    s->setValue(QStringLiteral("ui/resumedFiles"), m);
}

void SearchTab::manuallyResumeSelected()
{
    const QModelIndexList rows = m_list->selectionModel()->selectedRows(0);
    if (rows.isEmpty())
        return;
    const QModelIndex src = m_list->mapToSource(rows.first());
    const SearchHit h = m_model->hitFor(src);
    if (h.sources.isEmpty() || !confirmDownload(h))
        return;
    FileDownloadDialog dlg(h, m_core->transfers()->partialFiles(), m_core->transfers()->incompleteDir(), this, m_core->settings());
    if (s_resumeDialogHook ? !s_resumeDialogHook(&dlg) : dlg.exec() != QDialog::Accepted)
        return;
    const QString file = dlg.chosenFile();
    if (file.isEmpty()) {
        // "Save to a new file", [ui-l] in the folder chosen beside it
        const QPersistentModelIndex row(src);
        const QString folder = dlg.folderBox()->folder();
        savefolder::startChecked(this, m_core->settings(), folder, h.size, [=] {
            withFolder(folder, [&] {
                WindowStart ws(m_core);   // [ask-612]
                m_core->transfers()->downloadHit(h, folder, true);   // [ask-files]
            });
            if (row.isValid())
                markDownloading(row);
        });
    } else {
        resumeFrom(h, file);
    }
}

std::function<bool(FileDownloadDialog *)> SearchTab::s_resumeDialogHook;
std::function<bool(BundleFilesDialog *)> SearchTab::s_otherFilesHook;

// ---------------------------------------------------------------------------- [parent-files] the torrent of a result
int SearchTab::ParentTorrent::realFiles() const
{
    if (files.isEmpty()) return -1;
    int n = 0;
    for (const BundleFile &f : files)
        if (!f.path.startsWith(QLatin1String(".pad/")) && !f.path.contains(QLatin1String("/.pad/"))) ++n;
    return n;
}

namespace {
QString torrentKeyOf(const SearchTab::ParentTorrent &p)
{
    const QByteArray id = p.ask.id();
    return !id.isEmpty() ? QString::fromLatin1(id.toHex()) : p.ask.torrentUrls.value(0);
}

// what a torrent row of the search says of its torrent
void takeFromRow(SearchTab::ParentTorrent &pt, const SearchHit &b)
{
    if (pt.ask.hashes.btih.isEmpty() && b.hashes.btih.size() == 20) pt.ask.hashes.btih = b.hashes.btih;
    pt.ask.name = b.fileName;
    pt.ask.size = b.size;
    pt.rowKey = b.key;
    if (wholeFileList(b.files)) {
        pt.files = b.files;
        pt.fileCount = int(b.files.size());
    }
    for (const SearchSource &s : b.sources) {
        if (s.uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) && !pt.ask.links.contains(s.uri)) {
            QByteArray v1, v2;
            if (torrentIdsOfLink(s.uri, &v1, &v2) && (v1.isEmpty() || pt.ask.hashes.btih.isEmpty() || v1 == pt.ask.hashes.btih)) {
                pt.ask.links << s.uri;
                if (pt.ask.btmh.isEmpty()) pt.ask.btmh = v2;
            }
        }
        const QString tu = s.extra.value(QStringLiteral("torrentUrl")).toString();
        if (tu.startsWith(QLatin1String("http"), Qt::CaseInsensitive) && !pt.ask.torrentUrls.contains(tu)) pt.ask.torrentUrls << tu;
    }
}

bool torrentOnlySource(const SearchSource &s)
{
    if (s.extra.contains(QStringLiteral("innerOf"))) return false;
    if (s.net == Net::BitTorrent || s.net == Net::Web || s.net == Net::Rats) return true;
    return s.uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) && torrentIdsOfLink(s.uri, nullptr, nullptr);
}
} // namespace

QList<SearchTab::ParentTorrent> SearchTab::parentTorrentsOf(const SearchModel *model, const SearchHit &row, const SearchSource &clicked,
                                                            bool wholeRowIfNone)
{
    QList<ParentTorrent> out;
    auto bundleRow = [model](const QByteArray &btih) -> int {
        if (!model || btih.size() != 20) return -1;
        for (int r = 0; r < model->rowCount(); ++r) {
            const SearchHit &b = model->hitAt(r);
            if (b.isBundle && b.hashes.btih == btih) return r;
        }
        return -1;
    };
    auto add = [&out](const ParentTorrent &pt) {
        const QString key = torrentKeyOf(pt);
        if (key.isEmpty()) return;
        for (ParentTorrent &o : out) {
            if (torrentKeyOf(o) != key) continue;
            for (const QString &l : pt.ask.links)
                if (!o.ask.links.contains(l)) o.ask.links << l;
            for (const QString &u : pt.ask.torrentUrls)
                if (!o.ask.torrentUrls.contains(u)) o.ask.torrentUrls << u;
            if (o.ask.btmh.isEmpty()) o.ask.btmh = pt.ask.btmh;
            if (o.files.isEmpty()) o.files = pt.files;
            if (o.fileCount < 0) o.fileCount = pt.fileCount;
            if (o.rowKey.isEmpty()) o.rowKey = pt.rowKey;
            if (o.file < 0) o.file = pt.file;
            return;
        }
        out << pt;
    };
    const bool collapsed = clicked.net == Net::Unknown && clicked.uri.isEmpty() && clicked.extra.isEmpty();
    // a source row of a file that is in a torrent (its eD2k copy, say) has the torrents of the whole row
    if (!collapsed && wholeRowIfNone) {
        const QList<ParentTorrent> own = parentTorrentsOf(model, row, clicked, false);
        return own.isEmpty() ? parentTorrentsOf(model, row, SearchSource(), false) : own;
    }
    const QList<SearchSource> sources = collapsed ? row.sources : QList<SearchSource>{clicked};
    for (const SearchSource &s : sources) {
        ParentTorrent pt;
        pt.ask.name = row.fileName;
        pt.ask.size = row.size;
        if (s.extra.contains(QStringLiteral("innerOf"))) {   // a file "inside" a torrent of the search (SearchMerger::relinkAll)
            const FileHashes inner = FileHashes::fromVariant(s.extra.value(QStringLiteral("hashes")).toMap());
            pt.ask.hashes.btih = inner.btih;
            pt.ask.name = s.extra.value(QStringLiteral("insideBundle")).toString();
            pt.ask.size = s.extra.value(QStringLiteral("bundleSize"), -1).toLongLong();
            pt.fileCount = s.extra.value(QStringLiteral("bundleFiles"), -1).toInt();
            pt.file = s.extra.value(QStringLiteral("btFileIndex"), -1).toInt();
            if (s.uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive)) pt.ask.links << s.uri;
            const QString tu = s.extra.value(QStringLiteral("torrentUrl")).toString();
            if (!tu.isEmpty()) pt.ask.torrentUrls << tu;
            const int r = model ? model->rowOfKey(s.extra.value(QStringLiteral("innerOf")).toString()) : -1;
            if (r >= 0 && model->hitAt(r).isBundle) takeFromRow(pt, model->hitAt(r));
            add(pt);
            continue;
        }
        QByteArray v1, v2;
        torrentIdsOfLink(s.uri, &v1, &v2);
        if (s.uri.startsWith(QLatin1String("magnet:"), Qt::CaseInsensitive) && (!v1.isEmpty() || !v2.isEmpty())) {
            pt.ask.links << s.uri;
            const QString dn = QUrlQuery(QUrl(s.uri).query()).queryItemValue(QStringLiteral("dn"), QUrl::FullyDecoded);
            if (!dn.isEmpty()) pt.ask.name = QString(dn).replace(QLatin1Char('+'), QLatin1Char(' '));   // the torrent's own name
        }
        // a copy matched by name and size carries its own hashes: a file of a torrent has the torrent's
        const FileHashes own = FileHashes::fromVariant(s.extra.value(QStringLiteral("hashes")).toMap());
        if (v1.isEmpty() && own.btih.size() == 20) v1 = own.btih;
        if (v1.isEmpty() && v2.isEmpty() && (s.net == Net::BitTorrent || s.net == Net::Web || s.net == Net::Rats) && row.hashes.btih.size() == 20)
            v1 = row.hashes.btih;   // a torrent source without a link of its own: the result's own torrent
        const QString tu = s.extra.value(QStringLiteral("torrentUrl")).toString();
        if (tu.startsWith(QLatin1String("http"), Qt::CaseInsensitive)) pt.ask.torrentUrls << tu;
        if (v1.isEmpty() && v2.isEmpty() && pt.ask.torrentUrls.isEmpty()) continue;
        pt.ask.hashes.btih = v1;
        pt.ask.btmh = v2;
        if (!v1.isEmpty() && own.btih == v1 && own.btFileIndex >= 0) pt.file = own.btFileIndex;
        else if (!v1.isEmpty() && row.hashes.btih == v1 && row.hashes.btFileIndex >= 0) pt.file = row.hashes.btFileIndex;
        if (row.isBundle && (v1.isEmpty() || row.hashes.btih == v1)) takeFromRow(pt, row);
        else if (const int r = bundleRow(v1); r >= 0) takeFromRow(pt, model->hitAt(r));
        add(pt);
    }
    // its own identity names a torrent that no source names (a torrent row whose sources carry no link)
    if (out.isEmpty() && row.hashes.btih.size() == 20) {
        ParentTorrent pt;
        pt.ask.hashes.btih = row.hashes.btih;
        pt.ask.name = row.fileName;
        pt.ask.size = row.size;
        pt.file = row.hashes.btFileIndex;
        if (row.isBundle) takeFromRow(pt, row);
        else if (const int r = bundleRow(row.hashes.btih); r >= 0) takeFromRow(pt, model->hitAt(r));
        if (pt.ask.links.isEmpty()) pt.ask.links << row.hashes.toMagnet(pt.ask.name, pt.ask.size);
        add(pt);
    }
    // the torrent itself: a torrent row, or a result that only torrents offer, as a whole
    bool onlyTorrents = !row.sources.isEmpty() && row.hashes.btFileIndex < 0;
    for (const SearchSource &x : row.sources) onlyTorrents = onlyTorrents && torrentOnlySource(x);
    for (ParentTorrent &pt : out) {
        if (row.isBundle) pt.itself = pt.rowKey == row.key || (row.hashes.btih.size() == 20 && row.hashes.btih == pt.ask.hashes.btih);
        else pt.itself = onlyTorrents && pt.file < 0 && out.size() == 1;
        // a file of the torrent: its size is not the torrent's (known only from the torrent's row or its list)
        if (!pt.itself && !row.isBundle && pt.rowKey.isEmpty() && pt.ask.size == row.size) pt.ask.size = -1;
    }
    return out;
}

void SearchTab::addTorrentFilesEntry(QMenu *menu, const SearchHit &row, const SearchSource &clicked, int selected)
{
    QList<ParentTorrent> parents = parentTorrentsOf(m_model, row, clicked);
    if (parents.isEmpty()) return;
    for (ParentTorrent &p : parents)
        if (p.files.isEmpty() && !p.ask.id().isEmpty()) {
            p.files = m_core->search()->knownTorrentFiles(p.ask.id());
            if (!p.files.isEmpty()) p.fileCount = int(p.files.size());
        }
    if (parents.size() == 1) {
        const ParentTorrent pt = parents.first();
        QAction *a = menu->addAction(pt.itself ? tr("Files Of This Torrent...") : tr("Other Files Of This Torrent..."), this,
                                     [this, pt, row] { openTorrentFiles(pt, row); });
        a->setObjectName(QStringLiteral("actOtherFiles"));
        if (!pt.itself && pt.realFiles() == 1) {   // certain: the torrent is this one file
            a->setEnabled(false);
            a->setToolTip(tr("The torrent \"%1\" holds this one file only: it has no other files.").arg(mx::ui::oneLine(pt.ask.name)));
        }
        selmenu::oneRow(a, selected);
        return;
    }
    // several torrents: a sub menu that names each (its name, size and number of files where known)
    QMenu *sub = menu->addMenu(tr("Other Files Of This Torrent"));
    sub->setObjectName(QStringLiteral("menuOtherFiles"));
    sub->menuAction()->setObjectName(QStringLiteral("actOtherFiles"));
    for (const ParentTorrent &pt : std::as_const(parents)) {
        QStringList facts;
        if (pt.ask.size > 0) facts << fmt::size(pt.ask.size);
        const int n = pt.realFiles() >= 0 ? pt.realFiles() : pt.fileCount;
        if (n > 0) facts << tr("%n file(s)", nullptr, n);
        const QString name = pt.ask.name.isEmpty() ? QString::fromLatin1(pt.ask.id().toHex()) : mx::ui::oneLine(pt.ask.name);
        QAction *a = sub->addAction(literalMenuText(facts.isEmpty() ? name : tr("%1 (%2)").arg(name, facts.join(QStringLiteral(", ")))), this,
                                    [this, pt, row] { openTorrentFiles(pt, row); });
        a->setObjectName(QStringLiteral("actTorrentFilesOf"));
        a->setToolTip(tr("See the files of this torrent and choose which to download"));
    }
    selmenu::oneRow(sub->menuAction(), selected);
}

void SearchTab::openTorrentFiles(const ParentTorrent &pt, const SearchHit &row)
{
    TorrentPick pick;
    pick.all = pt.itself;
    pick.index = pt.file;
    pick.name = row.fileName;
    pick.size = (row.isBundle || row.size <= 0) ? -1 : row.size;
    QList<BundleFile> known = pt.files;
    const int bundle = pt.rowKey.isEmpty() ? -1 : m_model->rowOfKey(pt.rowKey);
    if (known.isEmpty() && bundle >= 0 && wholeFileList(m_model->hitAt(bundle).files)) known = m_model->hitAt(bundle).files;
    openTorrentFilesWindow(this, m_core->search(), pt.ask, known, pick,
                           [this, pt, row](const QString &name, const QList<BundleFile> &files, const QList<int> &ticked) {
        DownloadRequest req;
        const int b = pt.rowKey.isEmpty() ? -1 : m_model->rowOfKey(pt.rowKey);
        if (b >= 0) {
            const SearchHit bh = m_model->hitAt(b);
            req = requestFor(bh);
            for (const SearchHit::InnerMatch &m : bh.innerMatches)   // the other networks' copies of its files (as Download does)
                req.sources << m.sources;
        } else {
            req.name = name;
            req.hashes.btih = pt.ask.hashes.btih;
            for (const BundleFile &f : files) req.size += f.size;
            for (const QString &l : pt.ask.links) {
                SearchSource s;
                s.net = Net::BitTorrent;
                s.uri = l;
                if (!pt.ask.torrentUrls.isEmpty()) s.extra.insert(QStringLiteral("torrentUrl"), pt.ask.torrentUrls.first());
                req.sources << s;
                if (req.uri.isEmpty()) req.uri = l;
            }
            if (req.sources.isEmpty() && !pt.ask.torrentUrls.isEmpty()) req.uri = pt.ask.torrentUrls.first();
        }
        // the clicked file's copies on the other networks serve that file of the torrent (every block checked by its pieces)
        int at = -1;
        for (const BundleFile &f : files)
            if (ticked.isEmpty() || ticked.contains(f.index))
                if ((pt.file >= 0 && f.index == pt.file) || (pt.file < 0 && !row.isBundle && f.size == row.size
                                                             && QFileInfo(f.path).fileName().compare(row.fileName, Qt::CaseInsensitive) == 0))
                    at = f.index;
        if (at >= 0 && !row.isBundle) {
            QString path;
            for (const BundleFile &f : files)
                if (f.index == at) path = f.path;
            for (SearchSource s : row.sources) {
                if (torrentOnlySource(s) || s.extra.contains(QStringLiteral("innerOf")) || s.extra.contains(QStringLiteral("bundlePath"))) continue;
                s.extra.insert(QStringLiteral("candidate"), true);
                if (!s.extra.contains(QStringLiteral("hashes"))) s.extra.insert(QStringLiteral("hashes"), row.hashes.toVariant());
                s.extra.insert(QStringLiteral("bundlePath"), path);
                req.sources << s;
            }
        }
        req.wantedFiles = ticked;
        req.saveDir = m_saveDir;   // [ui-l]
        WindowStart ws(m_core);   // [ask-612]
        if (m_core->transfers()->download(req).isEmpty())
            m_main->reportDownloadProblem(name, tr("The download could not be started."));
    }, s_otherFilesHook);
}

void SearchTab::openOtherFiles(const QString &bundleKey, int file)
{
    const int r = m_model->rowOfKey(bundleKey);
    if (r < 0) return;
    const SearchHit bh = m_model->hitAt(r);
    ParentTorrent pt;
    pt.ask.hashes.btih = bh.hashes.btih;
    takeFromRow(pt, bh);
    pt.file = file;
    SearchHit row;   // a file of it
    openTorrentFiles(pt, row);
}

// [ui-l] what is started in `start` goes to `folder`; the core says when it was here already and stays
void SearchTab::withFolder(const QString &folder, const std::function<void()> &start)
{
    const QMetaObject::Connection c = connect(m_core->transfers(), &TransferService::downloadNotice, this,
                                              [this](const QString &, const QString &text) { m_main->showNotice(text); });
    m_saveDir = folder;
    start();
    m_saveDir.clear();
    disconnect(c);
}

void SearchTab::downloadSelectedTo(const QString &folder)
{
    const QList<QPersistentModelIndex> rows = selectedResults();   // the check takes a moment: these, whatever is selected then
    qint64 bytes = 0;
    for (const QPersistentModelIndex &i : rows) {
        const QModelIndex src = m_list->mapToSource(i);
        bytes += qMax<qint64>(0, m_model->hitFor(src.sibling(src.row(), 0)).size);
    }
    savefolder::startChecked(this, m_core->settings(), folder, bytes, [=] { withFolder(folder, [&] { downloadRows(rows); }); });
}

QList<QPersistentModelIndex> SearchTab::selectedResults() const
{
    QList<QPersistentModelIndex> out;
    for (const QModelIndex &i : m_list->selectionModel()->selectedRows(0))
        if (!m_list->isFilteredOut(i))   // [ui-g] only what the results filter shows
            out << i;
    return out;
}

void SearchTab::downloadSelected()
{
    downloadRows(selectedResults());
}

void SearchTab::downloadRows(const QList<QPersistentModelIndex> &rows)
{
    if (rows.isEmpty()) {   // [ui-e] never silent
        m_main->showNotice(tr("Select a file in the list first, then press Download."));
        return;
    }
    for (const QPersistentModelIndex &i : rows)
        if (i.isValid())
            downloadIndex(i);
}

void SearchTab::ping(bool allResults)
{
    if (!m_id) {
        m_main->showNotice(tr("Nothing to ping: start a search first."));
        return;
    }
    QStringList keysToPing;
    for (int r = 0; r < m_model->hitCount(); ++r) {
        if (!allResults) {
            const QModelIndex vi = m_list->mapFromSource(m_model->index(r, 0));
            if (!vi.isValid() || !m_list->viewport()->rect().intersects(m_list->visualRect(vi)))
                continue;
        }
        keysToPing << m_model->hitAt(r).key;
    }
    if (!keysToPing.isEmpty())
        m_core->search()->pingHits(m_id, keysToPing);   // answers arrive as hitsChanged (pingMs / "?")
}

void SearchTab::showContextMenu(const QModelIndex &viewIndex, const QPoint &globalPos)
{
    if (!viewIndex.isValid())
        return;
    const QModelIndex src = m_list->mapToSource(viewIndex);
    const SearchHit h = m_model->hitFor(src);
    const SearchSource s = h.sources.size() == 1 ? h.sources.first() : SearchSource();
    const UserRef u = s.user;
    // [iss-3] the results every entry acts on: the selection (the right click on a selected row kept it)
    QList<SearchHit> hits;
    QStringList keys;
    if (m_list->selectionModel()->isSelected(viewIndex.sibling(viewIndex.row(), 0)))
        for (const QPersistentModelIndex &i : selectedResults()) {
            const QModelIndex si = m_list->mapToSource(i);
            const SearchHit x = m_model->hitFor(si.sibling(si.row(), 0));
            if (!keys.contains(x.key)) {
                keys << x.key;
                hits << x;
            }
        }
    if (hits.isEmpty()) {
        hits << h;
        keys << h.key;
    }
    const int n = int(hits.size());
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("searchMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QAction *dl = menu->addAction(tr("Download"), this, &SearchTab::downloadSelected);
    selmenu::targets(dl, keys);
    menu->setDefaultAction(dl);
    QMenu *to = savefolder::addMenu(menu, tr("Download To"), tr("Download the selected results into a folder you choose, instead of the incoming folder"),
                                    this, m_core->settings(), [this](const QString &folder) { downloadSelectedTo(folder); });   // [ui-l]
    selmenu::targetsAll(to, keys);
    // one result: the window that picks the partial file to resume from is about one file
    selmenu::oneRow(menu->addAction(tr("Manually Download"), this, &SearchTab::manuallyResumeSelected), n);
    // [parent-files] a result that is, or comes from, a torrent: its files ([bundle-1] the other files of that torrent)
    addTorrentFilesEntry(menu, src.parent().isValid() ? m_model->hitFor(src.parent()) : h, src.parent().isValid() ? s : SearchSource(), n);
    menu->addSeparator();
    const bool hasUser = u.isValid();
    QStringList userKeys, userRows;   // the results whose user is added
    QList<UserRef> users;
    for (const SearchHit &x : std::as_const(hits))
        if (x.sources.size() == 1 && x.sources.first().user.isValid()) {
            userRows << x.key;
            if (!userKeys.contains(x.sources.first().user.key())) {
                userKeys << x.sources.first().user.key();
                users << x.sources.first().user;
            }
        }
    const int ua = hasUser ? m_core->users()->userActions(u) : 0;   // [iss-15] what the user's network offers
    QAction *b = menu->addAction(tr("Browse"), this, [this, u] { m_main->openBrowse(u); });
    b->setEnabled(ua & UserService::CanBrowseUser);
    selmenu::oneRow(b, n);
    QAction *hot = menu->addAction(tr("Add To Hotlist"), this, [this, users] {
        for (const UserRef &x : users)
            m_core->users()->addToHotlist(x);
    });
    hot->setEnabled(!users.isEmpty());
    selmenu::targets(hot, userRows);
    QAction *w = menu->addAction(tr("Whois"), this, [this, u] { m_main->openWhois(u); });
    w->setEnabled(ua & UserService::CanWhoisUser);
    selmenu::oneRow(w, n);
    QAction *pm = menu->addAction(tr("Send Message"), this, [this, u] { m_main->openPrivateMessage(u); });
    pm->setEnabled(ua & UserService::CanMessageUser);
    selmenu::oneRow(pm, n);
    QAction *chat = menu->addAction(tr("Chat"), this, [this, u] { m_main->openChat(u); });   // a shared room, else a message
    chat->setEnabled(ua & UserService::CanMessageUser);
    selmenu::oneRow(chat, n);
    // [ui-e] links and name for the clipboard ([iss-3] of every result, one per line); a result that is
    // already on this computer opens
    menu->addSeparator();
    QStringList magnets, ed2ks, ed3ks, names, magnetKeys, ed2kKeys, ed3kKeys;
    for (const SearchHit &x : std::as_const(hits)) {
        names << x.fileName;
        if (const QString m = magnetLinkOf(x); !m.isEmpty()) {
            magnets << m;
            magnetKeys << x.key;
        }
        if (const QString e = ed2kLink(x.fileName, x.size, x.hashes); !e.isEmpty()) {
            ed2ks << e;
            ed2kKeys << x.key;
        }
        if (const QString e = ed3kLinkOf(x); !e.isEmpty()) {   // [ed3k-1]
            ed3ks << e;
            ed3kKeys << x.key;
        }
    }
    auto copy = [](const QStringList &lines) { QGuiApplication::clipboard()->setText(lines.join(QLatin1Char('\n'))); };
    QAction *cm = menu->addAction(tr("Copy Magnet Link"), this, [copy, magnets] { copy(magnets); });
    cm->setEnabled(!magnets.isEmpty());
    selmenu::targets(cm, magnetKeys);
    if (m_core->settings()->b(keys::ed3k::Enabled)) {   // [ed3k-1] only while ed3k is on
        QAction *c3 = menu->addAction(tr("Copy ed3k Link"), this, [copy, ed3ks] { copy(ed3ks); });
        c3->setEnabled(!ed3ks.isEmpty());
        selmenu::targets(c3, ed3kKeys);
    }
    QAction *ce = menu->addAction(tr("Copy ed2k Link"), this, [copy, ed2ks] { copy(ed2ks); });
    ce->setEnabled(!ed2ks.isEmpty());
    selmenu::targets(ce, ed2kKeys);
    selmenu::targets(menu->addAction(tr("Copy Name"), this, [copy, names] { copy(names); }), keys);
    const QString local = localPathFor(h);
    if (!local.isEmpty()) {
        menu->addSeparator();
        QAction *of = menu->addAction(tr("Open File"), this, [this, local] {
            QString why;
            if (!launcher::openFile(this, m_core->settings(), local, &why) && !why.isEmpty())
                m_main->showNotice(why);
        });
        of->setObjectName(QStringLiteral("actOpenFile"));
        selmenu::oneRow(of, n);
        QAction *sf = menu->addAction(tr("Open Containing Folder"), this, [this, local] {
            QString why;
            if (!launcher::showInFolder(local, &why))
                m_main->showNotice(why);
        });
        sf->setObjectName(QStringLiteral("actShowInFolder"));
        selmenu::oneRow(sf, n);
    }
    tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
    menu->popup(globalPos);
}

QString SearchTab::localPathFor(const SearchHit &h) const
{
    // a completed download of the same file, else a shared file (same hash, or same name and size)
    auto same = [&h](const QString &name, qint64 size, const FileHashes &hashes) {
        if (!h.hashes.isEmpty() && !hashes.isEmpty())
            return h.hashes.matches(hashes);
        return size == h.size && size > 0 && name.compare(h.fileName, Qt::CaseInsensitive) == 0;
    };
    for (const TransferInfo &t : m_core->transfers()->downloads())
        if (t.state == TransferState::Completed || t.state == TransferState::Seeding)
            if (!t.savePath.isEmpty() && same(t.name, t.size, t.hashes) && QFileInfo::exists(t.savePath))
                return t.savePath;
    for (const SharedFile &f : m_core->library()->files())
        if (same(f.name, f.size, f.hashes))
            return f.path;
    return QString();
}

// ----------------------------------------------------------------------------------- SearchPage

SearchPage::SearchPage(mx::Core *core, MainWindow *mw, QWidget *parent)
    : Page(QStringLiteral("search"), tr("Search"), core, mw, parent)
{
    m_tabs = new TabStrip(this);
    m_tabs->setObjectName(QStringLiteral("searchTabs"));
    m_tabs->setSlotGeometry(168, 172, 0, 682);
    m_tabs->setLeadingButton(IconId::OpenNewSearch, tr("Open New Search"))->setObjectName(QStringLiteral("searchOpenNew"));
    if (QWidget *b = m_tabs->findChild<QWidget *>(QStringLiteral("searchOpenNew")))
        b->setToolTip(tr("Open an empty search tab; the other tabs keep their results"));
    m_stack = new QStackedWidget(this);
    connect(m_tabs, &TabStrip::leadingClicked, this, [this] { newTab(true); });
    connect(m_tabs, &TabStrip::currentChanged, this, [this](int i) {
        if (SearchTab *t = m_tabList.value(i))
            m_stack->setCurrentWidget(t);
        emit statusChanged();
    });
    newTab(true);
}

SearchTab *SearchPage::newTab(bool makeCurrent)
{
    auto *t = new SearchTab(core(), mainWindow(), m_stack);
    m_tabList << t;
    m_stack->addWidget(t);
    const int idx = m_tabs->addTab(t->label(), true, IconId::SearchTab);
    m_tabs->tabButton(idx)->setObjectName(QStringLiteral("searchTab%1").arg(idx));
    connect(t, &SearchTab::labelChanged, this, &SearchPage::updateLabels);
    connect(t, &SearchTab::statusChanged, this, [this, t] {
        if (t == currentTab())
            emit statusChanged();
    });
    connect(t, &SearchTab::newWindowRequested, this, &SearchPage::searchInNewTab);
    connect(t, &SearchTab::closeRequested, this, [this, t] { closeTab(t); });
    if (makeCurrent) {
        m_tabs->setCurrentIndex(idx);
        m_stack->setCurrentWidget(t);
        t->keywords()->setFocus();
    }
    return t;
}

void SearchPage::closeTab(SearchTab *t)
{
    const int i = m_tabList.indexOf(t);
    if (i < 0)
        return;
    if (m_tabList.size() == 1) {
        // the last tab is never removed: it is reset to an empty search
        auto *fresh = newTab(false);
        Q_UNUSED(fresh);
    }
    m_tabList.removeAt(i);
    m_tabs->removeTab(i);
    m_stack->removeWidget(t);
    t->deleteLater();
    for (int k = 0; k < m_tabList.size(); ++k)
        m_tabs->tabButton(k)->setObjectName(QStringLiteral("searchTab%1").arg(k));
    if (SearchTab *c = currentTab())
        m_stack->setCurrentWidget(c);
    emit statusChanged();
}

void SearchPage::searchInNewTab(const QString &t1, const QString &t2)
{
    SearchTab *t = currentTab();
    // reuse the current tab if it never searched
    if (!t || t->searchId() != 0)
        t = newTab(true);
    t->setTexts(t1, t2);
    t->startSearch();
}

void SearchPage::updateLabels()
{
    for (int i = 0; i < m_tabList.size(); ++i)
        m_tabs->setTabText(i, m_tabList[i]->label());
}

SearchTab *SearchPage::currentTab() const
{
    return m_tabList.value(m_tabs->currentIndex());
}

SearchTab *SearchPage::tab(int i) const
{
    return m_tabList.value(i);
}

int SearchPage::tabCount() const
{
    return int(m_tabList.size());
}

QStringList SearchPage::statusFields() const
{
    SearchTab *t = currentTab();
    return t ? t->statusFields() : QStringList();
}

QStringList SearchPage::statusFieldTips() const
{
    SearchTab *t = currentTab();
    return t ? t->statusFieldTips() : QStringList();
}

void SearchPage::activated()
{
    if (SearchTab *t = currentTab())
        t->keywords()->setFocus();
}

bool SearchPage::selectSubTab(const QString &name)
{
    bool ok = false;
    const int i = name.toInt(&ok);
    if (ok && i >= 0 && i < m_tabList.size()) {
        m_tabs->setCurrentIndex(i);
        return true;
    }
    for (int k = 0; k < m_tabList.size(); ++k)
        if (m_tabList[k]->label().contains(name, Qt::CaseInsensitive)) {
            m_tabs->setCurrentIndex(k);
            return true;
        }
    return false;
}

void SearchPage::saveState()
{
    for (SearchTab *t : std::as_const(m_tabList))
        t->list()->saveState();
}

void SearchPage::resizeEvent(QResizeEvent *)
{
    m_tabs->setGeometry(S(2), S(3), width() - S(2), S(21));
    m_stack->setGeometry(0, 0, width(), height());
    m_tabs->raise();
}

} // namespace mx::ui
