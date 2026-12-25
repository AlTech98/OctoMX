// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"
#include "ui/pages/transfers_page.h"

#include <QtCore/QPointer>
#include "ui/file_choice.h"
#include "ui/exist_ask.h"   // [ask-612]
#include "ui/dialogs/exist_dialogs.h"   // [clear-612]
#include "ui/dialogs/connection_test.h"

#include <cmath>
#include <functional>
#include <memory>

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QLocale>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QClipboard>
#include <QtGui/QCursor>
#include <QtGui/QDesktopServices>
#include <QtGui/QGuiApplication>
#include <QtGui/QKeyEvent>
#include <QtGui/QPainter>
#include <QtGui/QActionGroup>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QSplitter>
#include <QtWidgets/QVBoxLayout>

#include "mx/download_order.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/file_download_dialog.h"
#include "ui/dialogs/preview_dialog.h"
#include "ui/dialogs/remove_dialogs.h"
#include "ui/dialogs/rename_dialog.h"   // [iss-12]
#include "ui/dialogs/save_folder.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/dialogs/torrent_files_window.h"   // [parent-files]
#include "ui/dialogs/trackers_dialog.h"
#include "ui/kit/fit_layout.h"
#include "ui/kit/format.h"
#include "ui/kit/tips.h"
#include "ui/kit/text_filter.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/list_view.h"
#include "ui/kit/widgets.h"
#include "ui/kit/launcher.h"
#include "ui/kit/plain_text.h"   // [parent-files]
#include "ui/kit/links.h"
#include "ui/kit/scale.h"
#include "ui/main_window.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/search_page.h"

namespace mx::ui {

namespace {
const QLatin1StringView kAfsKey = keys::search::AutoFindSourcesMin;
const QLatin1StringView kAeqKey = keys::search::AutoEnterQueue;

// The original WinMX's "Bandwidth Priority" submenu (menu_transfers_upload_bandwidth_priority.png) on the
// three-level priority of the service API: x10 ... x1.5 = high, Normal, 90% ... 10% = low.
const char *const kPrioItems[] = {"x10", "x8", "x6", "x5", "x4", "x3", "x2", "x1.5", QT_TRANSLATE_NOOP("TransfersPage", "Normal"), "90%", "80%", "70%", "60%", "50%",
                                  "40%", "30%", "20%", "10%"};
int prioOfItem(const char *item)
{
    return item[0] == 'x' ? 1 : qstrcmp(item, "Normal") == 0 ? 0 : -1;
}
// the item shown checked for a priority (one representative per level); [iss-3] none for a value
// outside -1 ... 1 (the rows of a multiple selection differ)
const char *itemOfPrio(int p)
{
    return p == 1 ? "x2" : p == -1 ? "50%" : p == 0 ? "Normal" : "";
}
void addPriorityMenu(QMenu *bp, int current, const std::function<void(int)> &apply)
{
    auto *group = new QActionGroup(bp);
    for (const char *item : kPrioItems) {
        QAction *a = bp->addAction(QCoreApplication::translate("TransfersPage", item));   // [lang-1] "Normal"
        a->setCheckable(true);
        a->setActionGroup(group);
        a->setChecked(qstrcmp(item, itemOfPrio(current)) == 0);
        const int p = prioOfItem(item);
        QObject::connect(a, &QAction::triggered, bp, [apply, p] { apply(p); });
    }
}

// Splitter whose handle is a plain face strip with a classic etched line on top (the bar the
// user drags between the download and the upload half).
class EtchedHandle : public QSplitterHandle {
public:
    using QSplitterHandle::QSplitterHandle;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), chrome::Face);
        draw::etchedHLine(&p, 0, width() - 1, 0);
    }
};

class EtchedSplitter : public ProportionalSplitter {   // [ui-e] keeps the halves' proportions
public:
    using ProportionalSplitter::ProportionalSplitter;

protected:
    QSplitterHandle *createHandle() override { return new EtchedHandle(orientation(), this); }
};

// [ui-k] the two lists sort themselves while transfers run (TransferModel). Rows never move away from a
// mouse that is about to click one: while a button is pressed, a menu is open or the mouse is over the
// rows the order is held. A mouse that has not moved for 30 s holds nothing (the user only watches).
void sortLikeOtherLists(MxListView *view, TransferModel *model)
{
    // a third click on a header takes the arrow away: the order in which the transfers were added
    view->header()->setSortIndicatorClearable(true);
    auto last = std::make_shared<QPoint>();
    auto still = std::make_shared<QElapsedTimer>();
    model->setSortHold([view, last, still] {
        if (!view->isVisible())
            return false;
        if (QApplication::mouseButtons() != Qt::NoButton || QApplication::activePopupWidget())
            return true;
        if (!view->viewport()->underMouse())
            return false;
        const QPoint pos = QCursor::pos();
        if (!still->isValid() || pos != *last) {
            *last = pos;
            still->start();
        }
        return still->elapsed() < 30000;
    });
}

// lay out push buttons centred with the original WinMX's gaps (0 between "joined" buttons, 6 between groups).
// [iss-10] issue #36: where the classic widths do not fit (a narrow window, the Hotlist beside the page, a
// larger scale) the buttons first shrink towards the width their text needs, then the row breaks into
// more lines, between groups where it can; no text is cut. Returns the number of lines used, each `step`
// design pixels below the one before.
int buttonTextWidth(const PushButton *b)
{
    const QFontMetrics fm(b->font());
    int w = 0;
    auto take = [&](QString t) {
        t.remove(QLatin1Char('&'));
        w = qMax(w, fm.horizontalAdvance(t));
    };
    take(b->text());
    if (const auto *m = qobject_cast<const MenuButton *>(b))   // every text the button can show
        for (const QAction *a : m->menu()->actions())
            take(a->property("buttonText").toString());
    return w + 2 * uiLine() + S(8);
}

int centreRow(const QList<PushButton *> &btns, const QList<int> &widthsIn, const QList<int> &gapsBefore, int width, int y, int h,
              int step = 22)
{
    // widths / gaps / y / h / step in design pixels, `width` in device pixels
    // [lang-1] a translation (not English: fit::autoFit()) longer than the classic width gets the width its text
    // needs; the row then wraps as it does for a narrow window
    QList<int> widths = widthsIn;
    if (fit::autoFit())
        for (int i = 0; i < widths.size() && i < btns.size(); ++i)
            widths[i] = qMax(widths[i], int(std::ceil(buttonTextWidth(btns[i]) / uiScale())));
    int total = 0;
    for (int i = 0; i < widths.size(); ++i)
        total += widths[i] + gapsBefore.value(i);
    const int room = width - 2 * S(3);
    if (S(total) <= room) {   // the classic row, as it always was
        const int x0 = (width - S(total)) / 2;
        int x = 0;
        for (int i = 0; i < btns.size(); ++i) {
            x += gapsBefore.value(i);
            btns[i]->setGeometry(SR(x, y, widths[i], h).translated(x0, 0));
            x += widths[i];
        }
        return 1;
    }
    const int n = int(btns.size());
    QList<int> classic, least, gap;
    for (int i = 0; i < n; ++i) {
        classic << S(widths[i]);
        least << qMin(classic[i], buttonTextWidth(btns[i]));
        gap << S(gapsBefore.value(i));
    }
    // lines of whole groups (a group: buttons joined without a gap), filled at the least widths
    QList<QList<int>> lines{{}};
    int used = 0;
    for (int i = 0; i < n;) {
        int j = i + 1;
        while (j < n && gapsBefore.value(j) == 0)
            ++j;
        int need = 0;
        for (int k = i; k < j; ++k)
            need += least[k];
        if (!lines.last().isEmpty() && used + gap[i] + need > room) {
            lines << QList<int>();
            used = 0;
        }
        for (int k = i; k < j; ++k) {   // a group wider than the room breaks between its buttons
            if (!lines.last().isEmpty() && used + (k == i ? gap[k] : 0) + least[k] > room) {
                lines << QList<int>();
                used = 0;
            }
            used += (lines.last().isEmpty() ? 0 : (k == i ? gap[k] : 0)) + least[k];
            lines.last() << k;
        }
        i = j;
    }
    int lineY = y;
    for (const QList<int> &line : std::as_const(lines)) {
        int sumLeast = 0, sumClassic = 0, gaps = 0;
        for (int p = 0; p < line.size(); ++p) {
            sumLeast += least[line[p]];
            sumClassic += classic[line[p]];
            if (p > 0)
                gaps += gap[line[p]];
        }
        // the room left is shared out towards the classic widths
        const double grow = sumClassic > sumLeast ? qBound(0.0, double(room - gaps - sumLeast) / (sumClassic - sumLeast), 1.0) : 0.0;
        QList<int> w;
        int lineW = gaps;
        for (int k : line) {
            w << least[k] + int((classic[k] - least[k]) * grow);
            lineW += w.last();
        }
        int x = (width - lineW) / 2;
        for (int p = 0; p < line.size(); ++p) {
            if (p > 0)
                x += gap[line[p]];
            btns[line[p]]->setGeometry(x, S(lineY), w[p], S(h));
            x += w[p];
        }
        lineY += step;
    }
    return int(lines.size());
}
} // namespace

TransfersPage::TransfersPage(mx::Core *core, MainWindow *mw, QWidget *parent)
    : Page(QStringLiteral("transfers"), tr("Transfers"), core, mw, parent)
{
    m_split = new EtchedSplitter(Qt::Vertical, this);
    m_split->setObjectName(QStringLiteral("transfersSplitter"));
    m_split->setHandleWidth(S(5));
    m_split->setChildrenCollapsible(false);
    m_downHalf = buildDownloadHalf();
    m_upHalf = buildUploadHalf();
    // [iss-5] issue #30: one filter for both lists ("words, -exclude, "a phrase"", as the search results), on the
    // line under the downloads beside their summary; it looks at what a row shows: name, user, network, status.
    // The buttons and menus act on the selected rows it shows; Clear Complete, Pause All and the like on all rows.
    m_filter = new FilterRow(tr("Filter:"), QStringLiteral("transfersFilter"), m_downHalf);
    m_filter->setCountShown(false);   // the summary line says how many are shown
    m_filter->edit()->setToolTip(tr("Show only the downloads and uploads whose name, user, network or status contains every word "
                                    "typed here. -word hides the rows with that word, \"two words\" finds a phrase. Esc or Clear "
                                    "shows every row again; Ctrl+F comes here. Clear Complete, Pause All and Resume All still act on "
                                    "every row."));
    m_down->setFilterColumns({transfers::DFile, transfers::DUser, transfers::DSpeed, transfers::DStatus});
    m_up->setFilterColumns({transfers::UFile, transfers::UUser, transfers::USpeed, transfers::UStatus});
    m_filter->attach(m_down);
    m_up->setFilterEdit(m_filter->edit(), false);
    m_split->addWidget(m_downHalf);
    m_split->addWidget(m_upHalf);
    m_downHalf->installEventFilter(this);
    m_upHalf->installEventFilter(this);
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->addWidget(m_split);
    m_split->setStretchFactor(0, 3);
    m_split->setStretchFactor(1, 2);
    // the stored sizes are applied once the page has its final size (QSplitter would spread a later
    // resize over both halves by their stretch factors): see showEvent
    m_split->setSizes({S(330), S(200)});
    connect(m_split, &QSplitter::splitterMoved, this, [this] {
        this->core()->settings()->setValue(keys::ui::splitterKey(QStringLiteral("transfers")), m_split->saveState());
    });

    m_summaryTimer = new QTimer(this);
    m_summaryTimer->setInterval(500);
    m_summaryTimer->setSingleShot(true);
    connect(m_summaryTimer, &QTimer::timeout, this, &TransfersPage::updateSummary);
    auto kick = [this] {
        if (!m_summaryTimer->isActive())
            m_summaryTimer->start();
    };
    connect(core->transfers(), &TransferService::transferChanged, this, kick);
    connect(core->transfers(), &TransferService::transferAdded, this, [this, kick](const TransferInfo &t) {
        kick();
        // new downloads are expanded only when the box in Settings ▸ File Transfers is ticked [ui-h] (off by default)
        if (!t.isUpload && this->core()->settings()->b(keys::transfers::NewDownloadsExpanded)) {
            const int row = m_downModel->rowOfId(t.id);
            if (row >= 0)
                m_down->expand(m_down->mapFromSource(m_downModel->index(row, 0)));
        }
    });
    connect(core->transfers(), &TransferService::transferRemoved, this, kick);
    connect(m_down, &MxListView::filterApplied, this, kick);   // [iss-5] "3 of 31 downloads shown"
    connect(m_up, &MxListView::filterApplied, this, kick);
    // [ui-j] what happened to the files of removed downloads
    m_deleteReport = new QTimer(this);
    m_deleteReport->setSingleShot(true);
    m_deleteReport->setInterval(300);
    connect(m_deleteReport, &QTimer::timeout, this, &TransfersPage::reportDeletes);
    connect(core->transfers(), &TransferService::downloadFilesDeleted, this, &TransfersPage::onFilesDeleted);
    // [del-611] files OctoMX chose not to delete: a box of their own, not "could not be deleted"
    connect(core->transfers(), &TransferService::downloadFilesLeft, this,
            [this](const QString &, const QString &, const QStringList &folders, const QString &reason) {
                for (const QString &f : folders) {
                    m_leftFolders << f;
                    m_leftReasons << reason;
                }
                m_deleteReport->start();
            });
    // [ver-1] the outcome of Verify File / Restart Download; the answers for several downloads at once
    // arrive together and are shown together
    m_noticeBatchTimer = new QTimer(this);
    m_noticeBatchTimer->setSingleShot(true);
    m_noticeBatchTimer->setInterval(250);
    connect(m_noticeBatchTimer, &QTimer::timeout, this, [this] {
        const QStringList all = m_noticeBatch;
        m_noticeBatch.clear();
        if (!all.isEmpty())
            showNotice(all.join(QLatin1Char(' ')));
    });
    connect(core->transfers(), &TransferService::downloadNotice, this, [this](const QString &, const QString &text) {
        if (!m_noticeBatch.contains(text))
            m_noticeBatch << text;
        m_noticeBatchTimer->start();
    });
    auto *traffic = new QTimer(this);   // [ui-l]
    traffic->setInterval(1000);
    connect(traffic, &QTimer::timeout, this, &TransfersPage::updateTraffic);
    traffic->start();
    updateSummary();
}

void TransfersPage::updateTraffic()
{
    if (!isVisible() || window()->isMinimized())
        return;
    for (const MxListView *v : {m_down, m_up})
        for (int c : transfers::trafficColumns())
            if (!v->header()->isSectionHidden(c) || v->header()->sortIndicatorSection() == c) {
                const QHash<QString, FileTraffic> t = core()->transfers()->fileTraffic();
                m_downModel->setTraffic(t);
                m_upModel->setTraffic(t);
                return;
            }
}

QWidget *TransfersPage::buildDownloadHalf()
{
    auto *w = new QWidget(this);
    w->setObjectName(QStringLiteral("downloadHalf"));
    auto mk = [w](const QString &t, const char *name) {
        auto *b = new PushButton(t, w);
        b->setObjectName(QString::fromLatin1(name));
        return b;
    };
    m_rowC << mk(tr("Clear Complete"), "dlClearComplete") << mk(tr("Load Incomplete"), "dlLoadIncomplete")
           << mk(tr("Purge Users"), "dlPurgeUsers") << mk(tr("Queuing..."), "dlQueuing") << mk(tr("Options..."), "dlOptions")
           << mk(tr("Open Incoming Files Folder"), "dlOpenIncoming");
    // [iss-10] issue #36: the two ways to add a download, as buttons; the same actions as the menu entries
    // Open Torrent File... and Paste Link...
    m_addTorrent = mk(tr("Add Torrent..."), "dlAddTorrent");
    m_addLink = mk(tr("Add Link..."), "dlAddLink");
    m_rowD << mk(tr("Cancel"), "dlCancel") << mk(tr("Clear"), "dlClear");
    m_retry = mk(tr("Retry"), "dlRetry");
    m_rowD << m_retry << mk(tr("Find Sources Now"), "dlFindSources");

    Settings *st = core()->settings();
    m_afs = new MenuButton(w);
    m_afs->setObjectName(QStringLiteral("dlAfs"));
    m_afs->addChoice(tr("Never"), 0, tr("Auto Find Sources - Never"));
    for (int m : {10, 15, 20, 25, 30, 40, 50, 60})
        m_afs->addChoice(tr("Every %1 min").arg(m), m, tr("Auto Find Sources - %1m").arg(m));
    m_afs->setCurrentData(st->i(kAfsKey));
    m_aeq = new MenuButton(w);
    m_aeq->setObjectName(QStringLiteral("dlAeq"));
    m_aeq->addChoice(tr("Never"), 0, tr("Auto Enter Queue - Never"));
    for (int n : {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 15, 20, 25, 30, 35, 40, 45, 50, 60, 70, 80, 90, 100})
        m_aeq->addChoice(QString::number(n), n, tr("Auto Enter Queue - %1").arg(n));
    m_aeq->setCurrentData(st->i(kAeqKey));
    // [qa-1] the row-D buttons set the default for new downloads and apply to the selected downloads
    connect(m_afs, &MenuButton::choiceChanged, this, [this](const QVariant &v) {
        core()->settings()->setValue(kAfsKey, v.toInt());
        if (v.toInt() > 0)
            core()->settings()->setValue(keys::transfers::SourceSearchIntervalMin, v.toInt());
        for (const TransferInfo &d : selectedDownloads())
            core()->transfers()->setAutoFindSources(d.id, v.toInt());
    });
    connect(m_aeq, &MenuButton::choiceChanged, this, [this](const QVariant &v) {
        core()->settings()->setValue(kAeqKey, v.toInt());
        for (const TransferInfo &d : selectedDownloads())
            core()->transfers()->setAutoEnterQueue(d.id, v.toInt());
    });
    connect(st, &Settings::changed, this, [this](const QString &k, const QVariant &v) {
        if (k == kAfsKey)
            m_afs->setCurrentData(v.toInt());
        else if (k == kAeqKey)
            m_aeq->setCurrentData(v.toInt());
    });

    // [ui-g] what each button does
    m_addTorrent->setToolTip(tr("Choose a .torrent file on this computer and download what it describes (as Open Torrent File... in "
                                "the menu of the list)"));
    m_addLink->setToolTip(tr("Download from magnet, ed2k or http links: paste or type them, one per line; a link copied to the "
                             "clipboard is filled in (as Paste Link... in the menu of the list, or Ctrl+V on it)"));
    m_rowC[0]->setToolTip(tr("Remove the finished downloads from the list, also those the filter hides; their files stay on your "
                             "disk (nothing is deleted; you are asked first)"));
    m_rowC[1]->setToolTip(tr("Continue a download from an earlier session: pick a partial file from the incomplete folder "
                             "and OctoMX looks for sources again."));
    m_rowC[2]->setToolTip(tr("Reconnect at once to every source of the downloads that failed, timed out or are queued "
                             "remotely (also those the filter hides), instead of waiting for the next try. Use it after your "
                             "connection came back."));
    m_rowC[3]->setToolTip(tr("Settings for how many downloads and uploads run at the same time and how queues work"));
    m_rowC[4]->setToolTip(tr("Settings for downloads: folders, what happens when a download finishes, limits"));
    m_rowC[5]->setToolTip(tr("Open the folder where finished downloads are saved"));
    m_rowD[0]->setToolTip(tr("Stop the selected unfinished downloads and remove them from the list; you are asked whether the "
                             "partial file stays (Load Incomplete continues it) or is deleted (with a source row selected: drop "
                             "only that source)"));
    m_rowD[1]->setToolTip(tr("Remove the selected downloads from the list, finished or not; you are asked whether the file stays "
                             "or is deleted (Settings, File Transfers can remember the answer)"));
    m_retry->setToolTip(tr("Connect to the known sources of the selected downloads again now, without waiting for the next attempt"));
    m_rowD[3]->setToolTip(tr("Search all networks again for more users who have the selected downloads"));
    m_afs->setToolTip(tr("Search again for more sources of the selected downloads (and of new ones) every so many minutes "
                         "while parts are missing. Click to change the interval."));
    m_aeq->setToolTip(tr("Wait in a user's upload queue only when your place is at most this number; a longer queue is left "
                         "when the download has other sources. Applies to the selected downloads and new ones. Click to change it."));
    TransferService *ts = core()->transfers();
    connect(m_addTorrent, &QPushButton::clicked, this, &TransfersPage::openTorrentFile);
    connect(m_addLink, &QPushButton::clicked, this, &TransfersPage::pasteLinks);
    connect(m_rowC[0], &QPushButton::clicked, this, &TransfersPage::clearComplete);
    connect(m_rowC[1], &QPushButton::clicked, this, &TransfersPage::loadIncomplete);
    connect(m_rowC[2], &QPushButton::clicked, this, [this] {
        // "Purge Users": reconnect every known source of the stalled / errored downloads now
        // (clears back-off timers; errored downloads are revived)
        for (const TransferInfo &t : core()->transfers()->downloads())
            if (t.state == TransferState::Error || t.state == TransferState::TimedOut || t.state == TransferState::RemotelyQueued)
                core()->transfers()->enterQueue(t.id);
    });
    connect(m_rowC[3], &QPushButton::clicked, this, [this] { mainWindow()->openSettings(QStringLiteral("Queuing")); });
    connect(m_rowC[4], &QPushButton::clicked, this, [this] { mainWindow()->openSettings(QStringLiteral("File Transfers")); });
    connect(m_rowC[5], &QPushButton::clicked, this, [this] {
        const QString dir = core()->transfers()->incomingDir();
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    connect(m_rowD[0], &QPushButton::clicked, this, &TransfersPage::cancelSelected);
    connect(m_rowD[1], &QPushButton::clicked, this, &TransfersPage::clearSelected);
    connect(m_retry, &QPushButton::clicked, this, &TransfersPage::retrySelected);
    connect(m_rowD[3], &QPushButton::clicked, this, &TransfersPage::findSourcesSelected);

    m_downModel = new TransferModel(ts, false, st, this);
    m_down = new MxListView(w);
    m_down->setObjectName(QStringLiteral("downloadList"));
    m_down->setRowHeight(14);
    m_down->setTreeMode(true);
    sortLikeOtherLists(m_down, m_downModel);
    m_down->setModel(m_downModel);
    // [qa-1] Bytes / Status / K/s / Time Left and the File:User growth (5:1) as measured on
    // transfers_downloads_header_354b4.png at 1024 px (438 / 200 / 46 / 136 / 79 / 51 / 64)
    // [ui-e] Network (was Speed) and Size / Rate in KB / MB: the network and the status get room
    // [iss-10] Network shows any three networks at 100 % ("Soulseek+Gnutella+OctoMX"), the room from File, User and
    // Size (the same total); a layout the user saved keeps its widths (MxListView::restoreState)
    m_down->setDefaultColumnWidths({252, 160, 164, 100, 130, 62, 60, 80, 68, 116, 100, 46});
    m_down->setDefaultHiddenColumns(transfers::trafficColumns());   // [ui-l] until chosen from the header menu
    m_down->setFillWeights({5, 1, 2});
    m_down->setStateKey(st, QStringLiteral("downloads"));
    m_down->setFillColumns({0, 1, 4});   // File, User - AFS - AEQ, Status grow on a wide window
    // [ui-h] the rows of the last session open as "New downloads expanded by default" says
    if (st->b(keys::transfers::NewDownloadsExpanded))
        m_down->expandAll();
    m_down->installEventFilter(this);
    connect(m_down, &MxListView::contextMenuAt, this, &TransfersPage::showDownloadMenu);
    connect(m_down, &MxListView::rowActivated, this, [this](const QModelIndex &vi) {
        const QModelIndex i = m_down->mapToSource(vi);
        const TransferInfo t = m_downModel->transferFor(i);
        if (t.chooseFiles == 2 && !m_downModel->isSourceRow(i)) {   // [ask-files] it waits for the choice of its files
            if (FileChoice *fc = FileChoice::of(mainWindow()))
                fc->ask(t.id, {}, true);
        } else if (t.existWait == 2 && !m_downModel->isSourceRow(i)) {   // [ask-612] it waits: files of its names are there
            if (ExistAsk *ea = ExistAsk::of(mainWindow()))
                ea->ask(t.id, true);
        } else if (transfers::isFinished(t) && t.state != TransferState::Cancelled) {
            // [ui-e] double-click opens a completed download (dangerous types warn first);
            // [ui-h] Settings > Launch Options "Double-click on a file": open / containing folder / nothing
            const QString action = core()->settings()->s(keys::launch::DoubleClickAction);
            if (action == QLatin1String("openFolder"))
                showTransferInFolder(t);
            else if (action != QLatin1String("nothing"))
                openTransfer(t);
        }
        else if (!m_downModel->isSourceRow(i))
            m_down->setExpanded(vi, !m_down->isExpanded(vi));
    });
    connect(m_down->selectionModel(), &QItemSelectionModel::selectionChanged, this, &TransfersPage::updateButtons);
    connect(m_downModel, &QAbstractItemModel::modelReset, m_down, [this] {
        if (core()->settings()->b(keys::transfers::NewDownloadsExpanded))
            m_down->expandAll();
    });

    m_summary = new StaticText(QString(), w);
    m_summary->setObjectName(QStringLiteral("downloadSummary"));
    updateButtons();
    return w;
}

QWidget *TransfersPage::buildUploadHalf()
{
    auto *w = new QWidget(this);
    w->setObjectName(QStringLiteral("uploadHalf"));
    auto mk = [w](const QString &t, const char *name) {
        auto *b = new PushButton(t, w);
        b->setObjectName(QString::fromLatin1(name));
        return b;
    };
    m_upRow << mk(tr("Clear Complete"), "ulClearComplete") << mk(tr("Clear Incomplete"), "ulClearIncomplete")
            << mk(tr("Cancel"), "ulCancel") << mk(tr("Clear"), "ulClear") << mk(tr("Queuing..."), "ulQueuing")
            << mk(tr("Options..."), "ulOptions");
    TransferService *ts = core()->transfers();
    connect(m_upRow[0], &QPushButton::clicked, this, [this] {
        for (const TransferInfo &t : core()->transfers()->uploads())
            if (t.state == TransferState::Completed)
                core()->transfers()->clearUpload(t.id);
    });
    connect(m_upRow[1], &QPushButton::clicked, this, [this] {
        for (const TransferInfo &t : core()->transfers()->uploads())
            if (t.state == TransferState::Cancelled || t.state == TransferState::TimedOut || t.state == TransferState::Error)
                core()->transfers()->clearUpload(t.id);
    });
    connect(m_upRow[2], &QPushButton::clicked, this, [this] {
        for (const TransferInfo &t : selectedUploads())
            core()->transfers()->cancelUpload(t.id);
    });
    connect(m_upRow[3], &QPushButton::clicked, this, [this] {
        for (const TransferInfo &t : selectedUploads())
            core()->transfers()->clearUpload(t.id);
    });
    m_upRow[0]->setToolTip(tr("Remove the finished uploads from the list, also those the filter hides"));
    m_upRow[1]->setToolTip(tr("Remove the uploads that were cancelled, timed out or failed from the list, also those the filter "
                              "hides"));
    m_upRow[2]->setToolTip(tr("Stop sending to the selected users"));
    m_upRow[3]->setToolTip(tr("Remove the selected uploads from the list (a running one is stopped)"));
    m_upRow[4]->setToolTip(tr("Settings for upload slots and how the queue of waiting users works"));
    m_upRow[5]->setToolTip(tr("Settings for sharing and uploads: speed limits, who may download"));
    connect(m_upRow[4], &QPushButton::clicked, this, [this] { mainWindow()->openSettings(QStringLiteral("Queuing")); });
    connect(m_upRow[5], &QPushButton::clicked, this, [this] { mainWindow()->openSettings(QStringLiteral("File Transfers")); });

    m_upModel = new TransferModel(ts, true, core()->settings(), this);
    m_up = new MxListView(w);
    m_up->setObjectName(QStringLiteral("uploadList"));
    m_up->setRowHeight(14);
    sortLikeOtherLists(m_up, m_upModel);
    m_up->setModel(m_upModel);
    m_up->setDefaultColumnWidths({230, 110, 96, 104, 130, 62, 60, 80, 68, 116, 100, 46});
    m_up->setDefaultHiddenColumns(transfers::trafficColumns());   // [ui-l]
    m_up->setStateKey(core()->settings(), QStringLiteral("uploads"));
    m_up->setFillColumns({0, 1, 4});   // File / User / Status grow; Network, Size, Rate, Time Left stay
    connect(m_up, &MxListView::deleteRequested, this, [this] {   // [qa-1] Del = Cancel
        for (const TransferInfo &t : selectedUploads())
            core()->transfers()->cancelUpload(t.id);
    });
    connect(m_up, &MxListView::contextMenuAt, this, &TransfersPage::showUploadMenu);
    return w;
}

bool TransfersPage::eventFilter(QObject *o, QEvent *e)
{
    if (o == m_down && e->type() == QEvent::KeyPress) {
        auto *k = static_cast<QKeyEvent *>(e);
        if (k->matches(QKeySequence::Paste)) {
            pasteLinks();
            return true;
        }
#ifdef Q_OS_MACOS
        const bool delKey = k->key() == Qt::Key_Delete || k->key() == Qt::Key_Backspace;   // [mac-1] the Mac's delete key
#else
        const bool delKey = k->key() == Qt::Key_Delete;
#endif
        if (delKey) {   // [ui-j] Del = Clear: the selected rows leave the list (the question)
            clearSelected();
            return true;
        }
        if (k->key() == Qt::Key_F2 && k->modifiers() == Qt::NoModifier) {   // [iss-12] Rename... of the one selected download
            if (const QList<TransferInfo> sel = selectedDownloads(); sel.size() == 1)
                rename::renameDownload(this, core(), sel.first());
            return true;
        }
    }
    if ((o == m_downHalf || o == m_upHalf) && e->type() == QEvent::Resize) {
        if (o == m_downHalf)
            layoutDownloadHalf();
        else
            layoutUploadHalf();
    }
    return Page::eventFilter(o, e);
}

void TransfersPage::startUpload(const TransferInfo &t)
{
    if (!core()->transfers()->startUploadNow(t.id))
        showNotice(tr("%1 cannot start this queued upload now; it starts when a slot is free.").arg(netName(t.peer.net)));
}

void TransfersPage::showNotice(const QString &text)
{
    m_notice = text;
    emit statusChanged();
    QTimer::singleShot(8000, this, [this, text] {
        if (m_notice == text) {
            m_notice.clear();
            emit statusChanged();
        }
    });
}

void TransfersPage::layoutDownloadHalf()
{
    const int w = m_downHalf->width();
    // [iss-10] Add Torrent... / Add Link... first; rows that do not fit take more lines and push the list down
    const QList<PushButton *> c = QList<PushButton *>{m_addTorrent, m_addLink} + m_rowC;
    const int linesC = centreRow(c, {81, 66, 96, 93, 93, 60, 60, 169}, {0, 0, 6, 0, 0, 6, 6, 6}, w, 5, 19);
    QList<PushButton *> d = m_rowD;
    d << m_afs << m_aeq;
    const int yD = 5 + 22 * linesC;
    const int linesD = centreRow(d, {60, 60, 60, 121, 135, 135}, {0, 0, 6, 6, 6, 0}, w, yD, 19);
    const int listTop = S(yD + 22 * (linesD - 1) + 21);
    const int summaryH = S(20);
    m_down->setGeometry(0, listTop, w, qMax(S(40), m_downHalf->height() - listTop - summaryH));
    // [iss-5] the filter at the right end of the summary line (it never moves the buttons)
    const int fw = m_filter ? qMin(m_filter->preferredWidth(), qMax(m_filter->minimumRowWidth(), w / 2)) : 0;
    m_summary->setGeometry(S(5), m_downHalf->height() - summaryH, qMax(0, w - S(10) - (fw > 0 ? fw + S(8) : 0)), summaryH);
    if (m_filter)
        m_filter->setGeometry(w - S(5) - fw, m_downHalf->height() - summaryH, fw, summaryH);
}

void TransfersPage::layoutUploadHalf()
{
    const int w = m_upHalf->width();
    const int lines = centreRow(m_upRow, {96, 96, 130, 130, 60, 60}, {0, 0, 6, 0, 6, 6}, w, 3, 19);
    const int listTop = S(26 + 22 * (lines - 1));
    m_up->setGeometry(0, listTop, w, qMax(S(30), m_upHalf->height() - listTop));
}

QString TransfersPage::filterNote(const MxListView *list, bool uploads) const
{
    if (!list || list->filterText().isEmpty())
        return QString();
    // [plural-1] the noun follows the whole
    return uploads ? tr("%1 of %n upload(s) shown", nullptr, list->filterTotal()).arg(QString::number(list->filterMatches()))
                   : tr("%1 of %n download(s) shown", nullptr, list->filterTotal()).arg(QString::number(list->filterMatches()));
}

QModelIndexList TransfersPage::shownSelection(const MxListView *list)
{
    QModelIndexList out;
    if (!list->selectionModel())
        return out;
    for (const QModelIndex &i : list->selectionModel()->selectedRows(0))
        if (!list->isFilteredOut(i))   // [iss-5] what the filter hides is never acted on
            out << list->mapToSource(i);
    return out;
}

QStringList TransfersPage::statusFields() const
{
    const QString upNote = filterNote(m_up, true);   // [iss-5]
    QStringList out{upNote.isEmpty() ? m_upModel->summaryText() : upNote + QStringLiteral("; ") + m_upModel->summaryText()};
    if (!m_notice.isEmpty())
        out << m_notice;
    return out;
}

void TransfersPage::updateSummary()
{
    const QString note = filterNote(m_down, false);   // [iss-5]
    m_summary->setText(note.isEmpty() ? m_downModel->summaryText() : note + QStringLiteral("; ") + m_downModel->summaryText());
    emit statusChanged();
}

void TransfersPage::updateButtons()
{
    bool userRow = false;
    const QModelIndexList sel = shownSelection(m_down);
    for (const QModelIndex &i : sel)
        if (m_downModel->isSourceRow(i))
            userRow = true;
    m_retry->setEnabled(userRow);
}

void TransfersPage::showEvent(QShowEvent *e)
{
    Page::showEvent(e);
    if (m_splitRestored)
        return;
    m_splitRestored = true;
    const QByteArray st = core()->settings()->value(keys::ui::splitterKey(QStringLiteral("transfers"))).toByteArray();
    if (!st.isEmpty())
        m_split->restoreState(st);
}

void TransfersPage::saveState()
{
    m_down->saveState();
    m_up->saveState();
    if (m_splitRestored)   // never overwrite the stored sizes with the defaults of a page never shown
        core()->settings()->setValue(keys::ui::splitterKey(QStringLiteral("transfers")), m_split->saveState());
}

QList<TransferInfo> TransfersPage::selectedDownloads() const
{
    // [iss-3] the selected file rows; their own source rows selected with them (Select All with
    // expanded rows) add nothing. Only when no file row is selected do source rows stand for their
    // downloads (Retry, Find Sources Now of a source row).
    QList<TransferInfo> files, parents;
    QStringList seenFiles, seenParents;
    for (const QModelIndex &i : shownSelection(m_down)) {
        const TransferInfo t = m_downModel->transferFor(i);
        if (t.id.isEmpty())
            continue;
        const bool source = m_downModel->isSourceRow(i);
        QStringList &seen = source ? seenParents : seenFiles;
        if (!seen.contains(t.id)) {
            seen << t.id;
            (source ? parents : files) << t;
        }
    }
    return files.isEmpty() ? parents : files;
}

bool TransfersPage::fileRowSelected() const
{
    for (const QModelIndex &i : shownSelection(m_down))
        if (!m_downModel->isSourceRow(i))
            return true;
    return false;
}

// [iss-3] the downloads a menu entry acts on: every selected download when the clicked row is part of
// the selection, else the clicked one (a right click on an unselected row selects it alone first,
// so this is only the keyboard's menu on a current row outside the selection)
QList<TransferInfo> TransfersPage::menuDownloads(const QModelIndex &viewIndex) const
{
    const QModelIndex first = viewIndex.sibling(viewIndex.row(), 0);
    if (m_down->selectionModel()->isSelected(first)) {
        const QList<TransferInfo> sel = selectedDownloads();
        if (!sel.isEmpty())
            return sel;
    }
    return {m_downModel->transferFor(m_down->mapToSource(viewIndex))};
}

QList<TransferInfo> TransfersPage::selectedUploads() const
{
    QList<TransferInfo> out;
    for (const QModelIndex &i : shownSelection(m_up)) {
        const TransferInfo t = m_upModel->transferFor(i);
        if (!t.id.isEmpty())
            out << t;
    }
    return out;
}

bool TransfersPage::cancelSelectedSources()
{
    // user rows selected (and not their file row): Cancel / Clear drop just those sources
    const QModelIndexList rows = shownSelection(m_down);
    QList<QPair<QString, QString>> victims;
    bool fileRow = false;
    for (const QModelIndex &i : rows) {
        if (!m_downModel->isSourceRow(i)) {
            fileRow = true;
            continue;
        }
        const TransferSource s = m_downModel->sourceFor(i);
        if (!s.id.isEmpty())
            victims << qMakePair(m_downModel->transferFor(i).id, s.id);
    }
    if (fileRow || rows.isEmpty())
        return false;
    for (const auto &v : victims)
        core()->transfers()->cancelSource(v.first, v.second);
    return true;
}

void TransfersPage::cancelSelected()
{
    if (cancelSelectedSources())
        return;
    // Cancel acts on the unfinished downloads of the selection (a finished one is left alone)
    QList<TransferInfo> sel;
    for (const TransferInfo &t : selectedDownloads())
        if (!transfers::isFinished(t))
            sel << t;
    removeDownloads(sel, RemoveWay::Cancel);
}

void TransfersPage::clearSelected()
{
    if (cancelSelectedSources())
        return;
    removeDownloads(selectedDownloads(), RemoveWay::Clear);
}

void TransfersPage::retrySelected()
{
    // "Retry" / "Enter Remote Queue": reconnect to the sources now (gets us into remote queues)
    for (const TransferInfo &t : selectedDownloads())
        core()->transfers()->enterQueue(t.id);
}

void TransfersPage::findSourcesSelected()
{
    for (const TransferInfo &t : selectedDownloads())
        if (!transfers::isFinished(t))
            core()->transfers()->findMoreSources(t.id);
}

int TransfersPage::ask(const QString &title, const QString &text, int icon)
{
    if (s_askHook)
        return s_askHook(title, text);
    QMessageBox box(QMessageBox::Icon(icon), title, text, QMessageBox::Yes | QMessageBox::No, this);
    box.setObjectName(QStringLiteral("transfersQuestion"));
    box.setDefaultButton(QMessageBox::No);   // [i2p-616] what it asks cannot be undone: Enter changes nothing
    return box.exec();
}

std::function<int(const QString &, const QString &)> TransfersPage::s_askHook;

void TransfersPage::removeDownloads(const QList<TransferInfo> &sel, RemoveWay way)
{
    if (sel.isEmpty())
        return;
    TransferService *ts = core()->transfers();
    Settings *st = core()->settings();
    const QString remembered = st->s(keys::transfers::RemoveAction);
    const bool askNow = way == RemoveWay::DeleteFile || (remembered != QLatin1String("keep") && remembered != QLatin1String("delete"));
    QList<RemoveItem> items;
    QStringList ids;
    for (const TransferInfo &t : sel) {
        items << RemoveItem{t, DownloadDiskInfo{}};
        ids << t.id;
    }
    // [del-611] the look at the disk (what the question shows: the files and what they take) runs off the main thread
    // (a torrent of 401 files on a slow disk took 590 ms there); nothing waits for it that does not need it
    if (!askNow && remembered == QLatin1String("keep")) {
        finishRemoval(items, RemoveDownloadDialog::Keep);   // keep: nothing to look at
        return;
    }
    if (!askNow) {   // a remembered "delete": asked only where something would be deleted, which the look tells
        ts->diskInfoLater(ids, this, [this, items](const QList<DownloadDiskInfo> &infos) mutable {
            bool risky = false;
            for (int i = 0; i < items.size() && i < infos.size(); ++i) {
                items[i].disk = infos.at(i);
                items[i].t = stateNow(items.at(i).t);   // [del-611] the state the numbers are of
                risky = risky || !infos.at(i).paths.isEmpty();
            }
            if (!risky) {
                finishRemoval(items, RemoveDownloadDialog::Delete);   // nothing on the disk: nothing is deleted
                return;
            }
            askRemoval(items, nullptr);
        });
        return;
    }
    askRemoval(items, &ids);
}

// [del-611] the question; ids: what it still has to look at (it opens at once, "Counting ...", and fills in)
void TransfersPage::askRemoval(QList<RemoveItem> items, const QStringList *ids)
{
    RemoveDownloadDialog dlg(items, this, ids != nullptr);
    if (ids) {
        QPointer<RemoveDownloadDialog> guard(&dlg);
        core()->transfers()->diskInfoLater(*ids, &dlg, [this, guard, &items](const QList<DownloadDiskInfo> &infos) {
            if (!guard)
                return;
            for (int i = 0; i < items.size() && i < infos.size(); ++i) {
                items[i].disk = infos.at(i);
                items[i].t = stateNow(items.at(i).t);   // [del-611] the state the numbers are of
            }
            guard->setItems(items);
        });
    }
    const RemoveDownloadDialog::Choice choice = dlg.ask();
    if (choice == RemoveDownloadDialog::Cancel)
        return;
    if (choice == RemoveDownloadDialog::Delete && dlg.counting())
        return;   // never: the delete button is off until the question says what goes
    if (dlg.dontAskAgain())
        core()->settings()->setValue(keys::transfers::RemoveAction, choice == RemoveDownloadDialog::Delete ? QStringLiteral("delete") : QStringLiteral("keep"));
    finishRemoval(items, choice);
}

// [del-611] a download as it is now (its row's last state when the core no longer has it)
TransferInfo TransfersPage::stateNow(const TransferInfo &was) const
{
    TransferInfo now = s_stateNowHook ? s_stateNowHook(was.id) : core()->transfers()->transfer(was.id);
    return now.id.isEmpty() ? was : now;
}

void TransfersPage::finishRemoval(const QList<RemoveItem> &items, RemoveDownloadDialog::Choice choice)
{
    TransferService *ts = core()->transfers();
    // [del-611] a chosen download that finished (or stopped being finished) since the question's numbers were taken: the
    // question spoke of other files. Nothing is deleted: it is asked again with the state of now
    if (choice == RemoveDownloadDialog::Delete) {
        QList<RemoveItem> again;
        QStringList ids;
        bool changed = false;
        for (const RemoveItem &it : items) {
            const TransferInfo now = stateNow(it.t);
            changed = changed || transfers::isFinished(now) != transfers::isFinished(it.t);
            again << RemoveItem{now, DownloadDiskInfo{}};
            ids << now.id;
        }
        if (changed) {
            qInfo() << "remove: a chosen download finished while the question was open: asked again, nothing deleted";
            askRemoval(again, &ids);
            return;
        }
    }
    Settings *st = core()->settings();
    // a manual resume used its file in place: the row is gone, so is the note about it
    QVariantMap resumed = st->value(QStringLiteral("ui/resumedFiles")).toMap();
    bool resumedChanged = false;
    for (const RemoveItem &it : std::as_const(items)) {
        FileRemoval mode = FileRemoval::Keep;
        if (choice == RemoveDownloadDialog::Delete && !it.disk.paths.isEmpty())
            mode = FileRemoval::Delete;   // [del-611] for good: the question said so
        ts->removeDownload(it.t.id, mode);
        resumedChanged = resumed.remove(it.t.id) > 0 || resumedChanged;
    }
    if (resumedChanged)
        st->setValue(QStringLiteral("ui/resumedFiles"), resumed);
    if (choice == RemoveDownloadDialog::Keep)
        showNotice(items.size() == 1 ? tr("Removed \"%1\" from the list; its file stays on the disk.").arg(items.first().t.name)
                                     : tr("Removed %n downloads from the list; their files stay on the disk.", nullptr, int(items.size())));
}

void TransfersPage::onFilesDeleted(const QString &id, const QString &name, const QStringList &trashed, const QStringList &deleted,
                                   const QStringList &failed, const QStringList &errors)
{
    Q_UNUSED(id)
    Q_UNUSED(trashed)   // [del-611] nothing goes to the trash
    if (!deleted.isEmpty())
        m_deletedNames << name;
    m_failedPaths << failed;
    m_failedErrors << errors;
    m_deleteReport->start();
}

void TransfersPage::reportDeletes()
{
    QStringList parts;
    if (m_deletedNames.size() == 1)
        parts << tr("Deleted \"%1\" for good.").arg(m_deletedNames.first());
    else if (m_deletedNames.size() > 1)
        parts << tr("Deleted the files of %n downloads for good.", nullptr, int(m_deletedNames.size()));
    const QStringList failed = m_failedPaths, errors = m_failedErrors;
    const QStringList leftFolders = m_leftFolders, leftReasons = m_leftReasons;
    m_deletedNames.clear();
    m_failedPaths.clear();
    m_failedErrors.clear();
    m_leftFolders.clear();
    m_leftReasons.clear();
    // [del-611] one box for each reason OctoMX left files alone
    QStringList reasons;
    for (const QString &r : leftReasons)
        if (!reasons.contains(r))
            reasons << r;
    for (const QString &reason : std::as_const(reasons)) {
        QStringList shown;
        int n = 0;
        for (int i = 0; i < leftFolders.size(); ++i) {
            if (leftReasons.at(i) != reason)
                continue;
            if (n++ < 5)
                shown << QDir::toNativeSeparators(leftFolders.at(i));
        }
        if (n > 5)
            shown << tr("and %n more", nullptr, n - 5);
        launchFailed(tr("OctoMX did not delete these files:\n\n%1\n\n%2").arg(shown.join(QLatin1Char('\n')), coreText(reason)));
    }
    if (!failed.isEmpty()) {
        QStringList shown;
        for (int i = 0; i < failed.size() && i < 5; ++i)
            shown << QDir::toNativeSeparators(failed.at(i));
        if (failed.size() > 5)
            shown << tr("and %n more", nullptr, int(failed.size() - 5));   // [lang-1] review 2: a real plural
        launchFailed(tr("These files could not be deleted and are still on the disk:\n\n%1\n\n%2")
                         .arg(shown.join(QLatin1Char('\n')), coreText(errors.value(0))));
        return;
    }
    if (!parts.isEmpty())
        showNotice(parts.join(QLatin1Char(' ')));
}

// [iss-3] one folder chooser for every download the menu is for: it starts in their common folder
// (the incoming folder when they differ), its title says how many it applies to, and the ones that
// cannot move are named together afterwards
void TransfersPage::changeDestination(const QList<TransferInfo> &items)
{
    if (items.isEmpty())
        return;
    QString common;
    bool same = true;
    for (const TransferInfo &t : items) {
        const QString folder = t.savePath.isEmpty() ? QString() : QFileInfo(t.savePath).absolutePath();
        if (common.isEmpty() && same)
            common = folder;
        else if (folder != common)
            same = false;
    }
    const QString start = same ? common : core()->transfers()->incomingDir();
    s_dirTitle = items.size() == 1 ? tr("Change Destination") : tr("Change Destination of %n Downloads", nullptr, int(items.size()));
    const QString dir = s_dirHook ? s_dirHook(this, start) : QFileDialog::getExistingDirectory(this, s_dirTitle, start);
    if (dir.isEmpty())
        return;
    QStringList failed;
    for (const TransferInfo &t : items)
        if (!core()->transfers()->setDownloadTarget(t.id, dir))
            failed << t.name;
    if (failed.isEmpty())
        return;
    const QString why = failed.size() == 1
                            ? tr("The destination of '%1' cannot be changed (finished downloads and running torrents keep their place).")
                                  .arg(failed.first())
                            : tr("The destination of these %n downloads cannot be changed (finished downloads and running torrents keep "
                                 "their place):", nullptr, int(failed.size()))
                                  + QStringLiteral("\n\n") + failed.mid(0, 10).join(QLatin1Char('\n'));
    if (s_messageHook)
        s_messageHook(why);
    else
        QMessageBox::information(this, tr("OctoMX"), why);
}

std::function<QString(QWidget *, const QString &)> TransfersPage::s_dirHook;
QString TransfersPage::s_dirTitle;

// [clear-612] (#62) "Clear Complete": the finished downloads leave the list (also those the filter hides, as the engine
// counts them) after a question; none finished: no question (the finished uploads are cleared as before)
void TransfersPage::clearComplete()
{
    TransferService *ts = core()->transfers();
    // [mine-612] a torrent goes on seeding without its row only as it seeds now: one stopped at the seed limit or paused
    // by the user (sharing 0), or all of them while seeding of finished torrents is off, stay stopped
    const bool seedOn = !core()->settings() || core()->settings()->b(keys::bt::SeedCompleted);
    int finished = 0, torrents = 0, stopped = 0;
    for (const TransferInfo &t : ts->downloads()) {
        if (t.state != TransferState::Completed && t.state != TransferState::Seeding && t.state != TransferState::Cancelled)
            continue;
        ++finished;
        if (t.hashes.btih.isEmpty() || t.state == TransferState::Cancelled) continue;
        if (!seedOn || t.sharing == 0) ++stopped;
        else ++torrents;
    }
    if (finished > 0) {
        ClearCompleteDialog dlg(finished, torrents, stopped, this);
        if (!dlg.ask())
            return;
    }
    ts->clearCompleted();
}

void TransfersPage::loadIncomplete()
{
    TransferService *ts = core()->transfers();
    LoadIncompleteDialog dlg(ts->partialFiles(), ts->incompleteDir(), this);
    if (s_loadIncompleteHook ? !s_loadIncompleteHook(&dlg) : dlg.exec() != QDialog::Accepted)
        return;
    const QString file = dlg.chosenFile();
    if (file.isEmpty())
        return;
    const QString link = dlg.link();
    if (!link.isEmpty()) {
        DownloadRequest req;
        req.uri = link;
        req.name = dlg.chosenName().isEmpty() ? QFileInfo(file).fileName() : dlg.chosenName();
        if (req.name.startsWith(QLatin1String("__INCOMPLETE___")))
            req.name = req.name.mid(15);
        const QString id = ts->resumeDownload(req, file);
        if (id.isEmpty())
            QMessageBox::warning(this, tr("OctoMX"),
                                 tr("Unable to resume from\n\n%1\n\nThe file is larger than the download, cannot be read, or "
                                    "is already used by another download.")
                                     .arg(QDir::toNativeSeparators(file)));
        else
            SearchTab::rememberResumedFile(core()->settings(), id, file);
        return;
    }
    // no link: search for the name; the double-clicked result resumes from the file
    QString name = QFileInfo(dlg.chosenName().isEmpty() ? file : dlg.chosenName()).completeBaseName();
    if (name.startsWith(QLatin1String("__INCOMPLETE___")))
        name = name.mid(15);
    mainWindow()->startSearch(name);
    if (auto *sp = qobject_cast<SearchPage *>(mainWindow()->page(QStringLiteral("search"))))
        if (SearchTab *tab = sp->currentTab())
            tab->setResumeFile(file);
}

std::function<bool(LoadIncompleteDialog *)> TransfersPage::s_loadIncompleteHook;

void TransfersPage::searchAlternates(const TransferInfo &t)
{
    QString hashLine;
    if (!t.hashes.ed2k.isEmpty())
        hashLine = QStringLiteral("HASH>%1 -%2").arg(QString::fromLatin1(t.hashes.ed2k.toHex())).arg(t.size);
    else if (!t.hashes.btih.isEmpty())
        hashLine = QStringLiteral("HASH>%1").arg(QString::fromLatin1(t.hashes.btih.toHex()));
    mainWindow()->startSearch(QFileInfo(t.name).completeBaseName(), hashLine);
}

// [after-files] the files it wants ticked, the ones of them that are here and complete marked (not counted in what will be
// downloaded); a finished row downloads what was added. Unticking a complete file keeps it on the disk unless the
// tick box under the totals says otherwise (it shows only while a complete file is unticked)
void TransfersPage::selectBundleFiles(const TransferInfo &t) { selectFilesOf(this, core(), t); }

void TransfersPage::selectFilesOf(QWidget *parent, Core *core, const TransferInfo &t)
{
    if (t.chooseFiles == 2)   // [ask-files] it waits for the choice: the same window as the one that opens by itself
        if (FileChoice *fc = FileChoice::of(qobject_cast<MainWindow *>(parent->window()))) {
            fc->ask(t.id, {}, true);
            return;
        }
    // [after2] the files as the window shows them: a complete one goes only when it is still so
    const QHash<int, QPair<qint64, qint64>> shown = core->transfers()->unwantedFileStamps(t.id);
    QList<int> wanted, here;
    QHash<int, qint64> complete;
    bool all = true;
    for (const BundleFile &f : t.files) {
        if (f.wanted) wanted << f.index;
        else all = false;
        if (f.size > 0 && f.done >= f.size) {   // complete: marked when wanted (the window ticks what it marks, and the
            if (f.wanted) here << f.index;        // choice is shown as it is), counted for the box while unticked
            // [small-611] a file unticked before libtorrent wrote it keeps its pieces in the torrent's hidden .parts
            // file: complete there, but no such file on the disk to delete
            if (f.wanted || shown.value(f.index, {-1, 0}).first == f.size) complete.insert(f.index, f.size);
        }
    }
    // every file wanted: empty; none: {-1} (nothing ticked; an empty list would tick every file)
    BundleFilesDialog dlg(t.name, t.files, all ? QList<int>() : (wanted.isEmpty() ? QList<int>{-1} : wanted), parent);
    dlg.setFilesHere(here);
    rename::addToFilesDialog(&dlg, core, t.id);   // [iss-12] its files and folders can be renamed there
    auto *drop = new QCheckBox(&dlg);
    drop->setObjectName(QStringLiteral("bundleDropComplete"));
    //: Select Files, the tool tip of the tick box that deletes the complete files that are unticked
    drop->setToolTip(tr("Ticked: the complete files you untick are deleted from the disk for good when you press OK. "
                        "Not ticked: they stay on the disk and stay shared. What this download wrote of other files you unticked "
                        "is deleted when the download is complete, where it is certain that it is its own; such files are never "
                        "shared. Files that were on the disk before the download are never deleted."));
    drop->hide();
    dlg.addExtraLine(drop);
    if (auto *tree = dlg.findChild<QTreeWidget *>()) {
        auto update = [drop, tree, complete] {
            int n = 0;
            qint64 bytes = 0;
            QList<QTreeWidgetItem *> stack;
            for (int i = 0; i < tree->topLevelItemCount(); ++i) stack << tree->topLevelItem(i);
            while (!stack.isEmpty()) {
                QTreeWidgetItem *it = stack.takeLast();
                for (int i = 0; i < it->childCount(); ++i) stack << it->child(i);
                const int idx = it->data(0, Qt::UserRole).toInt();
                if (it->childCount() == 0 && complete.contains(idx) && it->checkState(0) == Qt::Unchecked) {
                    ++n;
                    bytes += complete.value(idx);
                }
            }
            //: Select Files of a torrent of several files, a tick box under the totals; it shows while files that are complete are
            //: unticked. %1 is their size ("2.86 MB"). Not ticked: they stay on the disk
            drop->setText(tr("%n unticked file(s) complete (%1): delete them from the disk", nullptr, n).arg(fmt::size(bytes)));
            drop->setVisible(n > 0);
        };
        QObject::connect(tree, &QTreeWidget::itemChanged, drop, update);
        update();
    }
    if (s_otherFilesHook ? !s_otherFilesHook(&dlg) : dlg.exec() != QDialog::Accepted)   // tests answer it through the hook
        return;
    core->transfers()->setWantedFiles(t.id, dlg.selectedIndexes());
    if (!drop->isHidden() && drop->isChecked()) core->transfers()->dropCompleteUnwanted(t.id, shown);
}

std::function<bool(BundleFilesDialog *)> TransfersPage::s_otherFilesHook;

void TransfersPage::addTorrentFilesEntry(QMenu *menu, const TransferInfo &t, int selected)
{
    if (t.isBundle || t.isUpload) return;   // a torrent's own row has Select Files...
    if (t.torrentFiles.isEmpty() && t.hashes.btih.size() != 20) return;
    QAction *other = menu->addAction(tr("Other Files Of This Torrent..."), this, [this, t] { selectOtherFiles(t); });
    other->setObjectName(QStringLiteral("actOtherFiles"));
    QList<BundleFile> files = t.torrentFiles;
    if (files.isEmpty()) files = core()->search()->knownTorrentFiles(t.hashes.btih);
    int real = 0;
    for (const BundleFile &f : std::as_const(files))
        if (!f.path.startsWith(QLatin1String(".pad/")) && !f.path.contains(QLatin1String("/.pad/"))) ++real;
    if (!files.isEmpty() && real == 1) {
        other->setEnabled(false);
        other->setToolTip(tr("The torrent \"%1\" holds this one file only: it has no other files.")
                              .arg(mx::ui::oneLine(t.torrentName.isEmpty() ? t.name : t.torrentName)));
    }
    selmenu::oneRow(other, selected);
}

void TransfersPage::selectOtherFiles(const TransferInfo &t)
{
    if (t.torrentFiles.isEmpty()) {
        // [parent-files] the torrent's list is not here: the window opens at once and fetches it; OK asks for the ticked
        // files of the torrent (the engine widens this download when it holds the torrent, [bundle-1])
        TorrentFilesAsk ask;
        ask.hashes.btih = t.hashes.btih;
        ask.name = t.torrentName.isEmpty() ? t.name : t.torrentName;
        ask.links << t.hashes.toMagnet(ask.name, -1);
        TorrentPick pick;
        pick.index = t.hashes.btFileIndex;
        pick.name = t.name;
        pick.size = t.size > 0 ? t.size : -1;
        openTorrentFilesWindow(this, core()->search(), ask, {}, pick,
                               [this, t, ask](const QString &name, const QList<BundleFile> &files, const QList<int> &ticked) {
            DownloadRequest req;
            req.name = name;
            req.hashes.btih = ask.hashes.btih;
            for (const BundleFile &f : files) req.size += f.size;
            SearchSource s;
            s.net = Net::BitTorrent;
            s.uri = ask.links.value(0);
            req.sources << s;
            req.uri = s.uri;
            req.wantedFiles = ticked;
            WindowStart ws(core());   // [ask-612]
            if (core()->transfers()->download(req).isEmpty())
                mainWindow()->reportDownloadProblem(name, tr("The download could not be started."));
        }, s_otherFilesHook);
        return;
    }
    QList<int> wanted;
    for (const BundleFile &f : t.torrentFiles)
        if (f.wanted)
            wanted << f.index;
    if (wanted.isEmpty())
        wanted << -1;   // nothing ticked rather than everything
    BundleFilesDialog dlg(t.torrentName, t.torrentFiles, wanted, this);
    if (s_otherFilesHook ? !s_otherFilesHook(&dlg) : dlg.exec() != QDialog::Accepted)
        return;
    core()->transfers()->setWantedFiles(t.id, dlg.selectedIndexes());
}

void TransfersPage::pasteLinks()
{
    AddLinkDialog dlg(this, core()->settings());
    const QString clip = QGuiApplication::clipboard()->text().trimmed();
    if (clip.startsWith(QLatin1String("magnet:")) || clip.startsWith(QLatin1String("ed2k://")) ||
        clip.startsWith(QLatin1String("ed3k:file?"), Qt::CaseInsensitive) ||   // [ed3k-1]
        clip.startsWith(QLatin1String("http")))
        dlg.setText(clip);
    // [dl-1] the order flags for the new downloads: the defaults, changeable here
    Settings *st = core()->settings();
    dlg.setOrder(st && st->b(keys::transfers::SequentialDefault), st && st->b(keys::transfers::FirstLastDefault));
    if (s_addLinkHook ? !s_addLinkHook(&dlg) : dlg.exec() != QDialog::Accepted)
        return;
    addLinksTo(dlg.links(), dlg.folderBox()->folder(), dlg.sequential(), dlg.firstLast(), dlg.i2pMode());
}

// [ui-l] folder: for these downloads only (empty = the incoming folder)
void TransfersPage::addLinksTo(const QStringList &links, const QString &folder, bool seq, bool fl, int i2pMode)
{
    qint64 bytes = 0;
    for (const QString &l : links)
        bytes += savefolder::sizeInLink(l);
    savefolder::startChecked(this, core()->settings(), folder, bytes, [=] {
        const QMetaObject::Connection c = connect(mainWindow(), &MainWindow::linksAdded, this, [this, seq, fl](const QStringList &, const QStringList &ids) {
            for (const QString &id : ids) {
                core()->transfers()->setSequentialDownload(id, seq);
                core()->transfers()->setFirstLastPiecesFirst(id, fl);
            }
        });
        mainWindow()->addLinks(links, folder, i2pMode);
        disconnect(c);
    });
}

std::function<bool(AddLinkDialog *)> TransfersPage::s_addLinkHook;
std::function<QStringList()> TransfersPage::s_torrentFilesHook;

void TransfersPage::addNewDownloadEntries(QMenu *menu)
{
    QAction *paste = menu->addAction(tr("Paste Link..."), this, &TransfersPage::pasteLinks);
    paste->setObjectName(QStringLiteral("actPasteLink"));
    selmenu::notRows(paste);
    QAction *open = menu->addAction(tr("Open Torrent File..."), this, &TransfersPage::openTorrentFile);
    open->setObjectName(QStringLiteral("actOpenTorrentFile"));
    selmenu::notRows(open);
    QMenu *to = savefolder::addMenu(menu, tr("Open Torrent File To"), tr("Choose the folder first, then the .torrent file: what it describes is saved there"),
                                    this, core()->settings(), [this](const QString &folder) { openTorrentFileTo(folder); });   // [ui-l]
    if (to) {
        for (QAction *a : to->actions())
            selmenu::notRows(a);
        selmenu::notRows(to->menuAction());
    }
}

void TransfersPage::openTorrentFile()
{
    openTorrentFileTo(QString());
}

void TransfersPage::openTorrentFileTo(const QString &folder)
{
    const QStringList files = s_torrentFilesHook ? s_torrentFilesHook()
                                                 : QFileDialog::getOpenFileNames(this, tr("Open Torrent File"), QString(),
                                                                                 tr("Torrent files (*.torrent);;All files (*)"));
    if (!files.isEmpty())
        savefolder::startChecked(this, core()->settings(), folder, 0, [=] { mainWindow()->addLinks(files, folder); });
}

// [qa-1] per-download Auto Find Sources / Auto Enter Queue (engine-4: TransferService::
// setAutoFindSources / setAutoEnterQueue; TransferInfo carries the effective values, -1 = not
// reported -> the global setting). [iss-3] The submenus apply to every download the menu is for; the
// check mark and the title show the value they all have, "(several)" and no mark when they differ.
void TransfersPage::addAfsAeqMenus(QMenu *menu, const QList<TransferInfo> &sel)
{
    Settings *st = core()->settings();
    QSet<int> afsValues, aeqValues;
    QStringList ids;
    for (const TransferInfo &t : sel) {
        afsValues.insert(t.autoFindSourcesMin >= 0 ? t.autoFindSourcesMin : st->i(kAfsKey));
        aeqValues.insert(t.autoEnterQueue >= 0 ? t.autoEnterQueue : st->i(kAeqKey));
        ids << t.id;
    }
    const int afs = afsValues.size() == 1 ? *afsValues.cbegin() : -1;
    const int aeq = aeqValues.size() == 1 ? *aeqValues.cbegin() : -1;
    QMenu *a = menu->addMenu(afs < 0 ? tr("Auto Find Sources - (several)") : afs > 0 ? tr("Auto Find Sources - %1m").arg(afs)
                                                                                     : tr("Auto Find Sources - Never"));
    a->setObjectName(QStringLiteral("afsMenu"));
    auto *ga = new QActionGroup(a);
    auto addA = [&](const QString &text, int v) {
        QAction *x = a->addAction(text, this, [this, ids, v] {
            for (const QString &id : ids)
                core()->transfers()->setAutoFindSources(id, v);
        });
        x->setCheckable(true);
        x->setChecked(v == afs);
        ga->addAction(x);
    };
    addA(tr("Never"), 0);
    for (int m : {10, 15, 20, 25, 30, 40, 50, 60})
        addA(tr("Every %1 min").arg(m), m);
    selmenu::targetsAll(a, ids);
    QMenu *q = menu->addMenu(aeq < 0 ? tr("Auto Enter Queue - (several)") : aeq > 0 ? tr("Auto Enter Queue - %1").arg(aeq)
                                                                                    : tr("Auto Enter Queue - Never"));
    q->setObjectName(QStringLiteral("aeqMenu"));
    auto *gq = new QActionGroup(q);
    auto addQ = [&](const QString &text, int v) {
        QAction *x = q->addAction(text, this, [this, ids, v] {
            for (const QString &id : ids)
                core()->transfers()->setAutoEnterQueue(id, v);
        });
        x->setCheckable(true);
        x->setChecked(v == aeq);
        gq->addAction(x);
    };
    addQ(tr("Never"), 0);
    for (int n : {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 15, 20, 25, 30, 35, 40, 45, 50, 60, 70, 80, 90, 100})
        addQ(QString::number(n), n);
    selmenu::targetsAll(q, ids);
}

void TransfersPage::addVerifyEntries(QMenu *menu, const QList<TransferInfo> &targets)
{
    TransferService *ts = core()->transfers();
    QStringList canVerify, canRestart;
    QString whyNotVerify, whyNotRestart;
    for (const TransferInfo &x : targets) {
        QString why;
        if (ts->canVerifyDownload(x.id, &why))
            canVerify << x.id;
        else if (whyNotVerify.isEmpty())
            whyNotVerify = why;
        why.clear();
        if (ts->canRestartDownload(x.id, &why))
            canRestart << x.id;
        else if (whyNotRestart.isEmpty())
            whyNotRestart = why;
    }
    QAction *v = menu->addAction(tr("Verify File"), this, [this, canVerify] { verifyDownloads(canVerify); });
    v->setObjectName(QStringLiteral("actVerifyFile"));
    v->setEnabled(!canVerify.isEmpty());
    selmenu::targets(v, canVerify);
    v->setToolTip(canVerify.isEmpty() ? tr("Cannot be verified now: %1").arg(whyNotVerify)
                                      : tr("Read the file on the disk again and check every part against its checksum; only damaged "
                                           "parts are downloaded again (a running download pauses for the check and goes on by itself)"));
    QAction *r = menu->addAction(tr("Restart Download..."), this, [this, canRestart] { restartDownloads(canRestart); });
    r->setObjectName(QStringLiteral("actRestartDownload"));
    r->setEnabled(!canRestart.isEmpty());
    selmenu::targets(r, canRestart);
    r->setToolTip(canRestart.isEmpty() ? tr("Cannot be restarted now: %1").arg(whyNotRestart)
                                       : tr("Delete what was received (also a finished file, permanently) and download the whole file "
                                            "again from the beginning; you are asked first"));   // [del-611]
}

// [trk-1] Edit Trackers... for every selected download with a torrent; [iss-3] the others are
// skipped, and the window says how many
void TransfersPage::addTrackersEntry(QMenu *menu, const QList<TransferInfo> &targets)
{
    QStringList ids;
    QString whyNot;
    for (const TransferInfo &x : targets) {
        QString why;
        if (core()->transfers()->canEditTrackers(x.id, &why))
            ids << x.id;
        else if (whyNot.isEmpty())
            whyNot = why;
    }
    const int skipped = int(targets.size() - ids.size());
    QAction *a = menu->addAction(tr("Edit Trackers..."), this, [this, ids, skipped] { editTrackers(ids, skipped); });
    a->setObjectName(QStringLiteral("actEditTrackers"));
    a->setEnabled(!ids.isEmpty());
    selmenu::targets(a, ids);
    a->setToolTip(ids.isEmpty() ? tr("There are no trackers to edit: %1").arg(whyNot)
                                : tr("See, add, change and remove the trackers of the torrent; with several selected, of all of them at once"));
}

void TransfersPage::editTrackers(const QStringList &ids, int skipped)
{
    QList<TransferInfo> items;
    for (const QString &id : ids)
        if (const TransferInfo t = core()->transfers()->transfer(id); !t.id.isEmpty())
            items << t;
    if (items.size() == 1 && skipped == 0)
        (new EditTrackersDialog(core()->transfers(), items.first(), this))->open();
    else if (!items.isEmpty())
        (new EditManyTrackersDialog(core()->transfers(), items, this, skipped))->open();
}

void TransfersPage::verifyDownloads(const QStringList &ids)
{
    for (const QString &id : ids)
        core()->transfers()->verifyDownload(id);
}

QString TransfersPage::restartQuestion(const QList<TransferInfo> &items) const
{
    TransferService *ts = core()->transfers();
    QStringList lines;
    for (const TransferInfo &t : items) {
        const DownloadDiskInfo di = ts->diskInfo(t.id);
        const bool finished = transfers::isFinished(t);
        QString what;
        if (di.paths.isEmpty() && !di.kept.isEmpty())   // [own-612] on the disk, but nothing of it to delete
            what = QObject::tr("its files stay, nothing to delete");
        else if (di.paths.isEmpty())
            what = finished ? tr("its file is not on the disk any more, nothing is deleted") : tr("nothing was received yet");
        else if (finished)   // [del-611] deleted permanently
            what = tr("the finished file (%1) is deleted permanently").arg(QLocale::system().formattedDataSize(di.bytes));
        else
            what = tr("what was received so far (%1 on the disk) is deleted permanently").arg(QLocale::system().formattedDataSize(di.bytes));
        QString line = tr("\"%1\": %2").arg(t.name, what);
        if (!di.kept.isEmpty())
            line += tr("; %1 stays on the disk (%2)").arg(QDir::toNativeSeparators(di.kept.first()), coreText(di.keptWhy));
        lines << line;
    }
    const QString head = items.size() == 1 ? tr("Restart \"%1\" from the beginning?").arg(items.first().name)
                                           : tr("Restart these %n downloads from the beginning?", nullptr, int(items.size()));
    return tr("%1\n\n%2\n\nEverything is then downloaded again from zero, with the same sources, folder, name and options.")
        .arg(head, lines.join(QLatin1Char('\n')));
}

bool TransfersPage::restartDownloads(const QStringList &ids, int answer)
{
    if (ids.isEmpty())
        return false;
    QList<TransferInfo> items;
    for (const QString &id : ids) {
        const TransferInfo t = core()->transfers()->transfer(id);
        if (!t.id.isEmpty())
            items << t;
    }
    if (items.isEmpty())
        return false;
    const QString text = restartQuestion(items);
    int reply = answer;
    if (reply == 0) {
        if (s_askHook) {
            reply = s_askHook(tr("Restart Download"), text);
        } else {
            QMessageBox box(QMessageBox::Question, tr("Restart Download"), text, QMessageBox::Yes | QMessageBox::No, this);
            box.setObjectName(QStringLiteral("restartQuestion"));
            box.setDefaultButton(QMessageBox::No);   // nothing is thrown away by a hasty Enter
            reply = box.exec();
        }
    }
    if (reply != QMessageBox::Yes)
        return false;
    for (const TransferInfo &t : std::as_const(items))
        core()->transfers()->restartDownload(t.id);
    return true;
}

// [ver-1] script driver: verify-file <name part> / restart-download <name part> [yes|no]
bool TransfersPage::scriptCommand(const QString &verb, const QStringList &args, QString *error)
{
    if (verb != QLatin1String("verify-file") && verb != QLatin1String("restart-download"))
        return Page::scriptCommand(verb, args, error);
    QStringList words = args;
    int answer = 0;
    if (verb == QLatin1String("restart-download") && !words.isEmpty() &&
        (words.last() == QLatin1String("yes") || words.last() == QLatin1String("no")))
        answer = words.takeLast() == QLatin1String("yes") ? int(QMessageBox::Yes) : int(QMessageBox::No);
    const QString part = words.join(QLatin1Char(' '));
    QStringList ids;
    for (const TransferInfo &t : core()->transfers()->downloads())
        if (!part.isEmpty() && t.name.contains(part, Qt::CaseInsensitive))
            ids << t.id;
    if (ids.isEmpty()) {
        *error = QStringLiteral("no download named like '%1'").arg(part);
        return true;
    }
    if (verb == QLatin1String("verify-file")) {
        QStringList ok;
        for (const QString &id : ids)
            if (core()->transfers()->canVerifyDownload(id))
                ok << id;
        if (ok.isEmpty())
            *error = QStringLiteral("'%1' cannot be verified now").arg(part);
        verifyDownloads(ok);
        return true;
    }
    QStringList ok;
    for (const QString &id : ids)
        if (core()->transfers()->canRestartDownload(id))
            ok << id;
    if (ok.isEmpty())
        *error = QStringLiteral("'%1' cannot be restarted now").arg(part);
    else
        restartDownloads(ok, answer);
    return true;
}

void TransfersPage::showDownloadMenu(const QModelIndex &viewIndex, const QPoint &globalPos)
{
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("downloadMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    TransferService *ts = core()->transfers();
    if (!viewIndex.isValid()) {
        addNewDownloadEntries(menu);
        menu->addSeparator();
        // [iss-5] as in qBittorrent: every download, and the seeding of every finished torrent (the filter does not limit them)
        QAction *pa = menu->addAction(tr("Pause All"), ts, &TransferService::pauseAll);
        pa->setObjectName(QStringLiteral("actPauseAll"));
        pa->setToolTip(tr("Pause every download, and the seeding of every finished torrent, also the rows the filter hides"));
        selmenu::notRows(pa);
        QAction *ra = menu->addAction(tr("Resume All"), ts, &TransferService::resumeAll);
        ra->setObjectName(QStringLiteral("actResumeAll"));
        ra->setToolTip(tr("Go on with every paused download, and let every paused finished torrent seed again, also the rows the "
                          "filter hides"));
        selmenu::notRows(ra);
        tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
        menu->popup(globalPos);
        return;
    }
    const QModelIndex i = m_down->mapToSource(viewIndex);
    const QModelIndex first = viewIndex.sibling(viewIndex.row(), 0);
    const bool clickedSelected = m_down->selectionModel()->isSelected(first);
    // [iss-3] a source row is its own menu only when no file row is selected with it: after Select All
    // with expanded downloads the downloads count, whichever row the right click was on
    if (m_downModel->isSourceRow(i) && !(clickedSelected && fileRowSelected())) {
        showSourceMenu(menu, viewIndex, clickedSelected);
        menu->addSeparator();
        addNewDownloadEntries(menu);   // [iss-10]
        tips::explainMenu(menu);
        menu->popup(globalPos);
        return;
    }
    const QList<TransferInfo> sel = menuDownloads(viewIndex);
    const TransferInfo t = m_downModel->transferFor(i);   // the clicked one (of a source row: its download)
    const int n = int(sel.size());
    QStringList ids, unfinished, errored, paused, pausable;
    for (const TransferInfo &x : sel) {
        ids << x.id;
        if (transfers::isFinished(x)) {
            // [iss-5] a finished torrent: Pause / Resume its seeding
            if (x.sharing == 1)
                pausable << x.id;
            else if (x.sharing == 0)
                paused << x.id;
            continue;
        }
        unfinished << x.id;
        if (x.state == TransferState::Paused)
            paused << x.id;
        else
            pausable << x.id;
        if (x.state == TransferState::Error || x.state == TransferState::TimedOut)
            errored << x.id;
    }
    const bool finished = transfers::isFinished(t);
    auto byIds = [this](const QStringList &want) {
        QList<TransferInfo> out;
        for (const QString &id : want)
            if (const TransferInfo x = core()->transfers()->transfer(id); !x.id.isEmpty())
                out << x;
        return out;
    };
    // [ui-j] Cancel, Clear and Delete File... remove the row(s) through the same question (one, with the number)
    QAction *cancelAct = menu->addAction(tr("Cancel"), this, [this, unfinished, byIds] { removeDownloads(byIds(unfinished), RemoveWay::Cancel); });
    cancelAct->setEnabled(!unfinished.isEmpty());
    selmenu::targets(cancelAct, unfinished);
    cancelAct->setToolTip(tr("Stop the download and remove it from the list; you choose whether its partial file stays or is deleted"));
    QAction *clearAct = menu->addAction(tr("Clear"), this, [this, ids, byIds] { removeDownloads(byIds(ids), RemoveWay::Clear); });
    clearAct->setToolTip(tr("Remove the download from the list; you choose whether its file stays or is deleted"));
    selmenu::targets(clearAct, ids);
    menu->addSeparator();
    QAction *delAct = menu->addAction(n > 1 ? tr("Delete %n Files...", nullptr, n) : tr("Delete File..."), this,
                                      [this, ids, byIds] { removeDownloads(byIds(ids), RemoveWay::DeleteFile); });
    delAct->setObjectName(QStringLiteral("actDeleteFile"));
    selmenu::targets(delAct, ids);
    delAct->setToolTip(tr("Remove the download from the list and choose to delete its file (finished or partial); you are "
                          "always asked first"));
    menu->addAction(tr("Trim 10K from end of file"))->setEnabled(false);
    menu->addSeparator();
    QAction *find = menu->addAction(tr("Find Sources Now"), this, [this, unfinished] {
        for (const QString &id : unfinished)
            core()->transfers()->findMoreSources(id);
    });
    find->setEnabled(!unfinished.isEmpty());
    selmenu::targets(find, unfinished);
    // [iss-51] Force Reannounce: the rows that are torrents (trackers and the DHT asked now, minimum intervals kept);
    // only shown when the selection holds a torrent
    {
        QStringList torrents, canAnnounce;
        QString whyNot;
        for (const QString &id : ids) {
            QString why;
            if (core()->transfers()->canForceReannounce(id, &why))
                canAnnounce << id;
            else if (!why.isEmpty() && whyNot.isEmpty())
                whyNot = why;
            if (!canAnnounce.contains(id) && why.isEmpty())
                continue;   // not a torrent
            torrents << id;
        }
        if (!torrents.isEmpty()) {
            //: [iss-51] Transfers, menu of a torrent download (as in other BitTorrent programs): ask its trackers and the DHT for peers now
            QAction *ra = menu->addAction(tr("Force Reannounce"), this, [this, canAnnounce] {
                for (const QString &id : canAnnounce)
                    core()->transfers()->forceReannounce(id);
            });
            ra->setObjectName(QStringLiteral("actForceReannounce"));
            ra->setEnabled(!canAnnounce.isEmpty());
            selmenu::targets(ra, canAnnounce);
            //: [iss-51] tool tip of Force Reannounce. "minimum interval": the shortest time a tracker wants between two requests
            ra->setToolTip(canAnnounce.isEmpty() ? tr("Cannot ask for peers now: %1").arg(coreText(whyNot))
                                                 : tr("Ask the trackers of the torrent and the DHT for peers now. A tracker is asked when "
                                                      "its minimum interval since the last request is over; the status line says what was done"));
        }
    }
    // [diag-1] the Connection Test, scrolled to this download (UI_SPEC 8.11)
    QAction *slow = menu->addAction(tr("Why Is This Slow?..."), this, [this, id = t.id] { ConnectionTestDialog::open(core(), this, id); });
    slow->setEnabled(!finished);
    selmenu::oneRow(slow, n);
    // [qa-1] not in the original WinMX file-row menu: only offered for a failed download (revives it into the queues)
    if (!errored.isEmpty())
        selmenu::targets(menu->addAction(tr("Enter Queue"), this, [this, errored] {
            for (const QString &id : errored)
                core()->transfers()->enterQueue(id);
        }), errored);
    addAfsAeqMenus(menu, sel);
    menu->addSeparator();
    QAction *alt = menu->addAction(tr("Search For Alternates..."), this, [this, t] { searchAlternates(t); });
    selmenu::oneRow(alt, n);
    QAction *similar = menu->addAction(tr("Search For Similar..."), this, [this, t] { mainWindow()->startSearch(QFileInfo(t.name).completeBaseName()); });
    selmenu::oneRow(similar, n);
    menu->addSeparator();
    // OctoMX additions: pause / resume / priority / bundles / links. [iss-3] A selection with paused and
    // running downloads offers both, each for the downloads it fits.
    if (!paused.isEmpty()) {
        QAction *r = menu->addAction(tr("Resume"), this, [ts, paused] {
            for (const QString &id : paused)
                ts->resume(id);
        });
        r->setObjectName(QStringLiteral("actResume"));
        selmenu::targets(r, paused);
        r->setToolTip(tr("Go on with the download; a finished torrent seeds again"));
    }
    if (!pausable.isEmpty() || paused.isEmpty()) {
        QAction *p = menu->addAction(tr("Pause"), this, [ts, pausable] {
            for (const QString &id : pausable)
                ts->pause(id);
        });
        p->setObjectName(QStringLiteral("actPause"));
        p->setEnabled(!pausable.isEmpty());
        selmenu::targets(p, pausable);
        // [iss-5] issue #31: a finished torrent is paused too (it stops seeding); what cannot be paused says why
        QString whyNot;
        if (pausable.isEmpty())
            for (const TransferInfo &x : sel)
                if (transfers::isFinished(x) && x.state != TransferState::Cancelled) {
                    whyNot = x.i2pMode < 0 ? tr("Nothing to pause: a finished file of eD2k, Gnutella, OctoMX or Soulseek is offered from "
                                                "Shared Files (stop sharing it there); only a torrent that seeds can be paused here.")
                                           : tr("Nothing to pause: the torrent does not seed now (%1).").arg(coreText(x.statusText));
                    break;
                }
        p->setToolTip(!whyNot.isEmpty() ? whyNot
                                        : tr("Stop the download for now (Resume goes on); a finished torrent stops seeding: no uploads, "
                                             "no announces, until you resume it, also after a restart"));
    }
    addVerifyEntries(menu, sel);   // [ver-1] Verify File / Restart Download...
    QMenu *prio = menu->addMenu(tr("Priority"));
    prio->setObjectName(QStringLiteral("priorityMenu"));
    const struct { const char *t; int v; } prios[] = {{QT_TR_NOOP("High"), 1}, {QT_TR_NOOP("Normal"), 0}, {QT_TR_NOOP("Low"), -1}};
    for (const auto &p : prios) {
        QAction *a = prio->addAction(tr(p.t), this, [ts, ids, v = p.v] {
            for (const QString &id : ids)
                ts->setPriority(id, v);
        });
        a->setCheckable(true);
        bool all = true;   // [iss-3] checked = every one of them has it
        for (const TransferInfo &x : sel)
            all = all && x.priority == p.v;
        a->setChecked(all);
    }
    selmenu::targetsAll(prio, ids);
    addTrackersEntry(menu, sel);   // [trk-1] Edit Trackers...
    addOrderEntries(menu, sel);   // [dl-1] Download In Sequential Order / First And Last Pieces First
    addI2pMenu(menu, sel);
    if (t.isBundle) {
        // the files of one torrent: a choice that means nothing for another torrent
        QAction *files = menu->addAction(tr("Select Files..."), this, [this, t] { selectBundleFiles(t); });
        files->setEnabled(!t.files.isEmpty());
        selmenu::oneRow(files, n);
    }
    addTorrentFilesEntry(menu, t, n);   // [bundle-1] [parent-files]
    if (t.existWait == 2) {   // [ask-612] the question again: files of its names are in its folder
        QAction *answer = menu->addAction(tr("Files Already There..."), this, [this, id = t.id] {
            if (ExistAsk *ea = ExistAsk::of(mainWindow()))
                ea->ask(id, true);
        });
        answer->setObjectName(QStringLiteral("existAnswerAction"));
        selmenu::oneRow(answer, n);
    }
    QAction *dest = menu->addAction(n > 1 ? tr("Change Destination of %1...").arg(unfinished.size()) : tr("Change Destination..."), this,
                                    [this, unfinished, byIds] { changeDestination(byIds(unfinished)); });
    dest->setEnabled(!unfinished.isEmpty());
    selmenu::targets(dest, unfinished);
    rename::addMenuEntry(menu, this, core(), sel, t);   // [iss-12] Rename... (F2)
    // [ui-e] Copy Magnet Link / Copy ed2k Link / Copy Name; [iss-3] of all, one per line
    QStringList magnets, ed2ks, ed3ks, names, magnetIds, ed2kIds, ed3kIds;
    for (const TransferInfo &x : sel) {
        names << x.name;
        if (const QString e = x.isBundle ? QString() : ed3kLink(x.name, x.size, x.hashes); !e.isEmpty()) {   // [ed3k-1]
            ed3ks << e;
            ed3kIds << x.id;
        }
        if (const QString m = magnetLink(rename::linkName(x), x.size, x.hashes); !m.isEmpty()) {   // [iss-12] the torrent's own name
            magnets << m;
            magnetIds << x.id;
        }
        if (const QString e = ed2kLink(x.name, x.size, x.hashes); !e.isEmpty()) {
            ed2ks << e;
            ed2kIds << x.id;
        }
    }
    auto copy = [](const QStringList &lines) { QGuiApplication::clipboard()->setText(lines.join(QLatin1Char('\n'))); };
    QAction *cm = menu->addAction(tr("Copy Magnet Link"), this, [copy, magnets] { copy(magnets); });
    cm->setEnabled(!magnets.isEmpty());
    selmenu::targets(cm, magnetIds);
    if (core()->settings()->b(keys::ed3k::Enabled)) {   // [ed3k-1] only while ed3k is on
        QAction *c3 = menu->addAction(tr("Copy ed3k Link"), this, [copy, ed3ks] { copy(ed3ks); });
        c3->setEnabled(!ed3ks.isEmpty());
        selmenu::targets(c3, ed3kIds);
    }
    QAction *ce = menu->addAction(tr("Copy ed2k Link"), this, [copy, ed2ks] { copy(ed2ks); });
    ce->setEnabled(!ed2ks.isEmpty());
    selmenu::targets(ce, ed2kIds);
    selmenu::targets(menu->addAction(tr("Copy Name"), this, [copy, names] { copy(names); }), ids);
    if (!finished) {
        // the classic bottom block of a download that is not complete yet: Open / Play stay greyed
        menu->addSeparator();
        const QString suffix = QFileInfo(t.name).suffix().toLower();
        const bool exe = suffix == QLatin1String("exe") || suffix == QLatin1String("msi");
        menu->addAction(tr("Open"))->setEnabled(false);
        menu->addAction(exe ? tr("Start") : tr("Play"))->setEnabled(false);
        addPreviewEntry(menu, t, n);   // [dl-1] Preview of the partial audio / video file
        selmenu::oneRow(menu->addAction(tr("Open Containing Folder"), this, [this, t] { showTransferInFolder(t); }), n);
    } else {
        // [qa-2] complete: only the two entries at the top. The classic Open / Play did the same as
        // Open File, and a second Open Containing Folder was a duplicate.
        // [ui-e] a completed download: Open File (default, = double-click) / Open Containing Folder first
        QAction *top = menu->actions().value(0);
        QAction *openFile = new QAction(t.isBundle ? tr("Open Folder") : tr("Open File"), menu);
        openFile->setObjectName(QStringLiteral("actOpenFile"));
        connect(openFile, &QAction::triggered, this, [this, t] { openTransfer(t); });
        selmenu::oneRow(openFile, n);
        QAction *showIt = new QAction(tr("Open Containing Folder"), menu);
        showIt->setObjectName(QStringLiteral("actShowInFolder"));
        connect(showIt, &QAction::triggered, this, [this, t] { showTransferInFolder(t); });
        selmenu::oneRow(showIt, n);
        menu->insertAction(top, openFile);
        menu->insertAction(top, showIt);
        // [ui-h] the File Launching entries (Settings) that have a program, or a Windows verb
        if (!t.isBundle && !t.savePath.isEmpty()) {
            for (const QVariantMap &e : launcher::menuEntries(core()->settings(), t.savePath)) {
                QAction *a = new QAction(launcher::entryTitle(e), menu);
                a->setObjectName(QStringLiteral("actLaunch_") + e.value(QStringLiteral("title")).toString());
                connect(a, &QAction::triggered, this, [this, e, path = t.savePath] {
                    QString why;
                    if (!launcher::runEntry(this, core()->settings(), e, path, &why) && !why.isEmpty())
                        launchFailed(why);
                });
                selmenu::oneRow(a, n);
                menu->insertAction(top, a);
            }
        }
        QAction *afterTop = menu->insertSeparator(top);
        if (n == 1)
            menu->setDefaultAction(openFile);
        // [dl-1] a completed audio / video file: the preview player too (Open File keeps the system default)
        if (!t.isBundle && preview::isMediaFile(t.name) && !t.savePath.isEmpty()) {
            QAction *withPlayer = new QAction(tr("Open With Preview Player"), menu);
            withPlayer->setObjectName(QStringLiteral("actOpenWithPreviewPlayer"));
            withPlayer->setToolTip(tr("Play the file with the player chosen for previews (Settings, File Launching, Preview Player)."));
            connect(withPlayer, &QAction::triggered, this, [this, t] { previewTransfer(t, -1); });
            selmenu::oneRow(withPlayer, n);
            menu->insertAction(afterTop, withPlayer);   // after Open Containing Folder
        }
    }
    menu->addSeparator();
    addNewDownloadEntries(menu);   // [iss-10] issue #36: also from a row
    tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
    menu->popup(globalPos);
}

// [iss-3] the menu of source (user) rows: every selected source when the clicked one is selected
void TransfersPage::showSourceMenu(QMenu *menu, const QModelIndex &viewIndex, bool clickedSelected)
{
    TransferService *ts = core()->transfers();
    const QModelIndex i = m_down->mapToSource(viewIndex);
    const TransferInfo t = m_downModel->transferFor(i);
    const TransferSource s = m_downModel->sourceFor(i);
    const UserRef u = s.user;
    const bool finished = transfers::isFinished(t);
    struct Src { QString tid; TransferSource s; bool finished; };
    QList<Src> srcs;
    const QModelIndexList rows = clickedSelected ? shownSelection(m_down) : QModelIndexList{i};
    for (const QModelIndex &r : rows)
        if (m_downModel->isSourceRow(r))
            srcs << Src{m_downModel->transferFor(r).id, m_downModel->sourceFor(r), transfers::isFinished(m_downModel->transferFor(r))};
    const int n = int(srcs.size());
    QStringList addressable, downloadIds;
    QList<QPair<QString, QString>> pairs;   // (download, source) of the addressable ones
    QList<UserRef> users;
    QStringList userKeys, userRows;
    for (const Src &x : srcs) {
        if (!downloadIds.contains(x.tid))
            downloadIds << x.tid;
        if (!x.s.id.isEmpty() && !x.finished) {
            addressable << x.tid + QLatin1Char('/') + x.s.id;
            pairs << qMakePair(x.tid, x.s.id);
        }
        const bool hasUser = x.s.user.isValid() && x.s.net != Net::BitTorrent && x.s.net != Net::Http;
        if (hasUser) {
            userRows << x.tid + QLatin1Char('/') + x.s.id;
            if (!userKeys.contains(x.s.user.key())) {
                userKeys << x.s.user.key();
                users << x.s.user;
            }
        }
    }
    // a source without an id (BitTorrent peer) cannot be addressed: its actions are disabled
    QList<QPair<QString, QString>> removable;
    QStringList removableKeys;
    for (const Src &x : srcs)
        if (!x.s.id.isEmpty()) {
            removable << qMakePair(x.tid, x.s.id);
            removableKeys << x.tid + QLatin1Char('/') + x.s.id;
        }
    auto drop = [ts, removable] {
        for (const auto &v : removable)
            ts->cancelSource(v.first, v.second);
    };
    QAction *c = menu->addAction(tr("Cancel"), this, drop);
    c->setEnabled(!removable.isEmpty());
    selmenu::targets(c, removableKeys);
    QAction *cl = menu->addAction(tr("Clear"), this, drop);
    cl->setEnabled(!removable.isEmpty());
    selmenu::targets(cl, removableKeys);
    // [qa-1] original WinMX user row (menu_transfers_user_row.png): Cancel / Clear / - / Bandwidth Priority ...;
    // "Retry" / "Enter Remote Queue" only appear when applicable (spec 3.6), i.e. a source that is not
    // moving data: Retry after a failure, Enter Remote Queue when it is busy / waiting
    if (!finished && s.rateBps == 0) {
        const QString st = s.statusText.toLower();
        const bool failed = st.contains(QLatin1String("timed out")) || st.contains(QLatin1String("refused")) ||
                            st.contains(QLatin1String("unavailable")) || st.contains(QLatin1String("disconnected")) ||
                            st.contains(QLatin1String("reset")) || st.contains(QLatin1String("firewalled"));
        auto retry = [ts, downloadIds] {
            for (const QString &id : downloadIds)
                ts->enterQueue(id);
        };
        if (failed)
            selmenu::targets(menu->addAction(tr("Retry"), this, retry), downloadIds);
        else if (!st.contains(QLatin1String("queued")))
            selmenu::targets(menu->addAction(tr("Enter Remote Queue"), this, retry), downloadIds);
    }
    menu->addSeparator();
    QMenu *bp = menu->addMenu(tr("Bandwidth Priority"));
    bp->setObjectName(QStringLiteral("sourcePriorityMenu"));
    QSet<int> prios;
    for (const Src &x : srcs)
        if (!x.s.id.isEmpty())
            prios.insert(x.s.priority);
    addPriorityMenu(bp, prios.size() == 1 ? *prios.cbegin() : 99, [ts, pairs](int p) {
        for (const auto &v : pairs)
            ts->setSourcePriority(v.first, v.second, p);
    });
    bp->setEnabled(!pairs.isEmpty());
    selmenu::targetsAll(bp, addressable);
    if (s.net == Net::BitTorrent && downloadIds.size() == 1)   // [parent-files] a BitTorrent source of a file of a torrent
        addTorrentFilesEntry(menu, t, 1);
    menu->addSeparator();
    const bool hasUser = u.isValid() && s.net != Net::BitTorrent && s.net != Net::Http;
    const int ua = hasUser ? core()->users()->userActions(u) : 0;   // [iss-15] what the user's network offers
    QAction *b = menu->addAction(tr("Browse"), this, [this, u] { mainWindow()->openBrowse(u); });
    b->setEnabled(ua & UserService::CanBrowseUser);
    selmenu::oneRow(b, n);
    QAction *m = menu->addAction(tr("Send Message"), this, [this, u] { mainWindow()->openPrivateMessage(u); });
    m->setEnabled(ua & UserService::CanMessageUser);
    selmenu::oneRow(m, n);
    QAction *w = menu->addAction(tr("Whois"), this, [this, u] { mainWindow()->openWhois(u); });
    w->setEnabled(ua & UserService::CanWhoisUser);
    selmenu::oneRow(w, n);
    QAction *h = menu->addAction(tr("Add To Hotlist"), this, [this, users] {
        for (const UserRef &x : users)
            core()->users()->addToHotlist(x);
    });
    h->setEnabled(!users.isEmpty());
    selmenu::targets(h, userRows);   // the rows whose user is added
    QAction *pg = menu->addAction(tr("Ping"), this, [this, u] { mainWindow()->pingUser(u); });
    pg->setEnabled(u.isValid());
    selmenu::oneRow(pg, n);
    menu->addSeparator();
    QAction *o = menu->addAction(tr("Open"), this, [this, t] { openTransfer(t); });
    o->setEnabled(finished);
    selmenu::oneRow(o, n);
    const int before = int(menu->actions().size());
    addLaunchEntries(menu, t, finished);   // [ui-h] Settings > File Launching (was Play / Enqueue = Open)
    for (int k = before; k < menu->actions().size(); ++k)
        selmenu::oneRow(menu->actions().at(k), n);
}

// [dl-1] the two order flags of qBittorrent, for every download of the menu (checked = all of them
// have it; a click switches it for all). Priorities, never conditions (TransferService).
void TransfersPage::addOrderEntries(QMenu *menu, const QList<TransferInfo> &all)
{
    QList<TransferInfo> sel;
    for (const TransferInfo &x : all)
        if (!transfers::isFinished(x))
            sel << x;
    bool allSeq = !sel.isEmpty(), allFl = !sel.isEmpty();
    for (const TransferInfo &x : std::as_const(sel)) {
        allSeq = allSeq && x.sequential;
        allFl = allFl && x.firstLastFirst;
    }
    QStringList ids;
    for (const TransferInfo &x : std::as_const(sel))
        ids << x.id;
    QAction *seq = menu->addAction(tr("Download In Sequential Order"), this, [this, ids, allSeq] {
        for (const QString &id : ids)
            core()->transfers()->setSequentialDownload(id, !allSeq);
    });
    seq->setObjectName(QStringLiteral("actSequential"));
    seq->setCheckable(true);
    seq->setChecked(allSeq);
    seq->setEnabled(!ids.isEmpty());
    selmenu::targets(seq, ids);
    seq->setToolTip(tr("Fetch the file from its beginning to its end, as far as the sources allow: each source is asked for the "
                       "lowest part it has that is still missing. A priority only: parts no source has right now never hold the "
                       "download up."));
    QAction *fl = menu->addAction(tr("Download First And Last Pieces First"), this, [this, ids, allFl] {
        for (const QString &id : ids)
            core()->transfers()->setFirstLastPiecesFirst(id, !allFl);
    });
    fl->setObjectName(QStringLiteral("actFirstLast"));
    fl->setCheckable(true);
    fl->setChecked(allFl);
    fl->setEnabled(!ids.isEmpty());
    selmenu::targets(fl, ids);
    fl->setToolTip(tr("Fetch the beginning and the end of the file first (1 %, at least 4 MB each), where players and video "
                      "containers keep what they need to start, so the file can be previewed early."));
}

// [i2p-1] how the downloads of the menu use I2P (only while I2P is on, or for a torrent that uses it);
// [iss-3] a mark = all of them use it that way; a refused change is said in the status line. [i2p-616] issue #70:
// "only" for one that ran openly (i2pOnlyClosed) asks first what that cannot undo, as leaving "only" does
void TransfersPage::addI2pMenu(QMenu *menu, const QList<TransferInfo> &all)
{
    const bool on = core()->settings()->b(keys::i2p::Enabled);
    QList<TransferInfo> sel;
    QSet<int> modes;
    bool anyClosed = false;
    for (const TransferInfo &x : all) {
        if (x.i2pMode < 0 || (x.i2pMode == 0 && !on))
            continue;
        sel << x;
        modes.insert(x.i2pMode);
        anyClosed = anyClosed || (x.i2pMode != 2 && x.i2pOnlyClosed);
    }
    if (sel.isEmpty())
        return;
    const int mode0 = modes.size() == 1 ? *modes.cbegin() : -1;
    QStringList ids;
    for (const TransferInfo &x : std::as_const(sel))
        ids << x.id;
    QMenu *m = menu->addMenu(tr("I2P"));
    m->setObjectName(QStringLiteral("i2pMenu"));
    m->setToolTipsVisible(true);
    auto *g = new QActionGroup(m);
    const QString texts[] = {tr("Normal (no I2P)"), tr("Also Over I2P (hides nothing)"), tr("Only Over I2P")};
    // [i2p-1] leaving "only": the swarm sees the address, and the torrents that stay share the I2P address it had
    const QString leaving = tr("The other users of this torrent then see your internet address. They, and whoever runs its trackers, "
                               "can also tie it to your other torrents that are only over I2P, since those use the same I2P address. "
                               "It runs again 10 to 30 minutes after the change.");
    for (int mode = 0; mode < 3; ++mode) {
        QAction *a = m->addAction(texts[mode], this, [this, mode, leaving, sel, title = texts[2]] {
            bool leaves = false;
            int closed = 0;   // [i2p-616] those that ran openly and become "only"
            for (const TransferInfo &x : sel) {
                leaves = leaves || (x.i2pMode == 2 && mode != 2);
                closed += mode == 2 && x.i2pMode != 2 && x.i2pOnlyClosed;
            }
            if (leaves && ask(tr("Leave I2P"), leaving + QStringLiteral("\n\n") + tr("Change it all the same?"), int(QMessageBox::Warning)) != QMessageBox::Yes)
                return;
            if (closed > 0) {
                // [i2p-616] what the normal network saw stays seen: it ties the I2P address to the internet address. And what
                // the change does besides (round 2): no goodbye to trackers and DHT, its files out of the shared files
                // (unshareHidden(), every network, not shared again when it leaves "only"), a copy elsewhere stays shared
                const QString seen = sel.size() == 1
                    //: Transfers, the question before a torrent that ran on the normal network becomes "Only Over I2P"
                    ? tr("This torrent already ran on the normal network, or its files did not come over I2P. Its trackers and the "
                         "other users of the torrent may have seen your internet address with it, and which pieces you had. That "
                         "cannot be undone, and no goodbye is sent, so its trackers and the DHT may go on listing that address for a "
                         "while. From now on it runs only over I2P. Its files are taken out of your shared files on every network, "
                         "and changing it back does not share them again. A copy of the same files shared from another folder stays "
                         "shared. Whoever saw both can still tie your I2P address to that internet address, and through it to your "
                         "other torrents that are only over I2P.")
                    //: Transfers, the question before several torrents become "Only Over I2P". %n: those of them that ran on the normal network
                    : tr("%n of the selected torrents already ran on the normal network, or their files did not come over I2P. Their "
                         "trackers and the other users of those torrents may have seen your internet address with them, and which "
                         "pieces you had. That cannot be undone, and no goodbye is sent, so their trackers and the DHT may go on "
                         "listing that address for a while. From now on all run only over I2P. Their files are taken out of your "
                         "shared files on every network, and changing them back does not share them again. A copy of the same files "
                         "shared from another folder stays shared. Whoever saw both can still tie your I2P address to that internet "
                         "address, and through it to your other torrents that are only over I2P.",
                         nullptr, closed);
                if (ask(title, seen + QStringLiteral("\n\n") + tr("Change it all the same?"), int(QMessageBox::Warning)) != QMessageBox::Yes)
                    return;
            }
            QStringList refused;
            for (const TransferInfo &x : sel)
                if (!core()->transfers()->setI2pMode(x.id, mode))
                    refused << x.name;
            if (!refused.isEmpty())
                showNotice(refused.size() == 1 ? tr("\"%1\" keeps how it used I2P: the change was refused.").arg(refused.first())
                                               : tr("%n torrents keep how they used I2P: the change was refused.", nullptr, int(refused.size())));
        });
        a->setCheckable(true);
        a->setChecked(mode == mode0);
        if (mode == 2) {
            a->setToolTip(i2pTorrentTip() + QLatin1Char(' ') +
                          //: Transfers, the tool tip of I2P > Only Over I2P: when the torrent starts again in its new way
                          tr("It runs 10 to 30 minutes after the change.") +
                          //: Transfers, the tool tip of I2P > Only Over I2P, when a selected torrent ran on the normal network
                          (anyClosed ? QLatin1Char(' ') + tr("Asks first for one that already ran on the normal network: what was seen there cannot be undone.")
                                     : QString()));
        } else {
            a->setToolTip(modes.contains(2) ? leaving : i2pTorrentTip());
        }
        g->addAction(a);
    }
    selmenu::targetsAll(m, ids);
}

void TransfersPage::addPreviewEntry(QMenu *menu, const TransferInfo &t, int selectedCount)
{
    const previewui::MenuEntry e = previewui::menuEntry(core(), t);
    if (!e.show)
        return;
    QAction *a = menu->addAction(e.text);
    a->setObjectName(QStringLiteral("actPreview"));
    a->setEnabled(e.enabled);
    a->setToolTip(e.tip);
    a->setStatusTip(e.tip);
    selmenu::oneRow(a, selectedCount);
    if (e.ready) {
        connect(a, &QAction::triggered, this, [this, t] { previewTransfer(t, -2); });
    } else {
        connect(a, &QAction::triggered, this, [this, t] {
            // not playable yet: fetch the beginning and the end first, so it soon is
            core()->transfers()->setSequentialDownload(t.id, true);
            core()->transfers()->setFirstLastPiecesFirst(t.id, true);
            showNotice(tr("\"%1\" now downloads its beginning and end first; Preview becomes possible when enough of it is on disk.")
                           .arg(t.name));
        });
    }
}

void TransfersPage::previewTransfer(const TransferInfo &t, int fileIndex)
{
    QString why;
    if (!previewui::run(this, core(), t, fileIndex, &why) && !why.isEmpty())
        launchFailed(why);
}

void TransfersPage::addLaunchEntries(QMenu *menu, const TransferInfo &t, bool finished)
{
    if (t.isBundle || t.savePath.isEmpty())
        return;
    for (const QVariantMap &e : launcher::menuEntries(core()->settings(), t.savePath)) {
        QAction *a = menu->addAction(launcher::entryTitle(e), this, [this, e, path = t.savePath] {
            QString why;
            if (!launcher::runEntry(this, core()->settings(), e, path, &why) && !why.isEmpty())
                launchFailed(why);
        });
        a->setEnabled(finished);
    }
}

void TransfersPage::openTransfer(const TransferInfo &t)
{
    if (t.savePath.isEmpty()) {   // an engine that does not report the path: its own launcher
        core()->transfers()->openFile(t.id);
        return;
    }
    QString why;
    const bool ok = t.isBundle || QFileInfo(t.savePath).isDir() ? launcher::showInFolder(t.savePath, &why)
                                                                : launcher::openFile(this, core()->settings(), t.savePath, &why);
    if (!ok && !why.isEmpty())
        launchFailed(why);
}

void TransfersPage::showTransferInFolder(const TransferInfo &t)
{
    if (t.savePath.isEmpty()) {
        core()->transfers()->openFolder(t.id);
        return;
    }
    QString why;
    if (!launcher::showInFolder(t.savePath, &why))
        launchFailed(why);
}

void TransfersPage::launchFailed(const QString &why)
{
    // [ui-e] never silent: the status bar and a classic message box say why
    showNotice(why);
    if (s_messageHook) {
        s_messageHook(why);
        return;
    }
    QMessageBox box(QMessageBox::Information, tr("OctoMX"), why, QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("launchProblem"));
    box.exec();
}

std::function<void(const QString &)> TransfersPage::s_messageHook;
std::function<TransferInfo(const QString &)> TransfersPage::s_stateNowHook;   // [del-611]

void TransfersPage::showUploadMenu(const QModelIndex &viewIndex, const QPoint &globalPos)
{
    if (!viewIndex.isValid())
        return;
    const TransferInfo t = m_upModel->transferFor(m_up->mapToSource(viewIndex));
    const UserRef u = t.peer;
    // [iss-3] every selected upload when the clicked one is selected
    QList<TransferInfo> sel;
    if (m_up->selectionModel()->isSelected(viewIndex.sibling(viewIndex.row(), 0)))
        sel = selectedUploads();
    if (sel.isEmpty())
        sel << t;
    const int n = int(sel.size());
    QStringList ids, queued, active, userKeys, userRows;
    QList<UserRef> users;
    QSet<int> prios;
    for (const TransferInfo &x : sel) {
        ids << x.id;
        if (x.state == TransferState::Queued || x.state == TransferState::RemotelyQueued)
            queued << x.id;
        if (!transfers::isFinished(x)) {
            active << x.id;
            prios.insert(x.priority);
        }
        if (x.peer.isValid()) {
            userRows << x.id;
            if (!userKeys.contains(x.peer.key())) {
                userKeys << x.peer.key();
                users << x.peer;
            }
        }
    }
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("uploadMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    TransferService *ts = core()->transfers();
    QAction *start = menu->addAction(tr("Start Transfer"), this, [this, queued] {
        for (const QString &id : queued)
            startUpload(core()->transfers()->transfer(id));
    });
    start->setEnabled(!queued.isEmpty());
    selmenu::targets(start, queued);
    QAction *cancel = menu->addAction(tr("Cancel"), this, [ts, active] {
        for (const QString &id : active)
            ts->cancelUpload(id);
    });
    cancel->setEnabled(!active.isEmpty());
    selmenu::targets(cancel, active);
    selmenu::targets(menu->addAction(tr("Clear"), this, [ts, ids] {
        for (const QString &id : ids)
            ts->clearUpload(id);
    }), ids);
    menu->addSeparator();
    QMenu *bp = menu->addMenu(tr("Bandwidth Priority"));
    bp->setObjectName(QStringLiteral("uploadPriorityMenu"));
    addPriorityMenu(bp, prios.size() == 1 ? *prios.cbegin() : 99, [this, active](int p) {
        QStringList refused;
        for (const QString &id : active)
            if (!core()->transfers()->setUploadPriority(id, p))
                refused << id;
        if (refused.size() == 1)
            showNotice(tr("The priority of this upload cannot be changed on %1.").arg(netName(core()->transfers()->transfer(refused.first()).peer.net)));
        else if (!refused.isEmpty())
            showNotice(tr("The priority of %1 of these uploads cannot be changed on their network.").arg(refused.size()));
    });
    bp->setEnabled(!active.isEmpty());
    selmenu::targetsAll(bp, active);
    menu->addSeparator();
    const int ua = u.isValid() ? core()->users()->userActions(u) : 0;   // [iss-15] what the user's network offers
    QAction *b = menu->addAction(tr("Browse"), this, [this, u] { mainWindow()->openBrowse(u); });
    b->setEnabled(ua & UserService::CanBrowseUser);
    selmenu::oneRow(b, n);
    QAction *m = menu->addAction(tr("Send Message"), this, [this, u] { mainWindow()->openPrivateMessage(u); });
    m->setEnabled(ua & UserService::CanMessageUser);
    selmenu::oneRow(m, n);
    QAction *w = menu->addAction(tr("Whois"), this, [this, u] { mainWindow()->openWhois(u); });
    w->setEnabled(ua & UserService::CanWhoisUser);
    selmenu::oneRow(w, n);
    QAction *h = menu->addAction(tr("Add To Hotlist"), this, [this, users] {
        for (const UserRef &x : users)
            core()->users()->addToHotlist(x);
    });
    h->setEnabled(!users.isEmpty());
    selmenu::targets(h, userRows);   // the rows whose user is added
    menu->addSeparator();
    menu->addAction(tr("Open"))->setEnabled(false);
    menu->addAction(tr("Play"))->setEnabled(false);
    menu->addAction(tr("Enqueue"))->setEnabled(false);   // [qa-1] menu_transfers_upload_bandwidth_priority.png
    tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
    menu->popup(globalPos);
}

} // namespace mx::ui
