// SPDX-License-Identifier: GPL-3.0-or-later
// [pubview] "Where Is This Shared?" (publish_dialog.h)
#include "ui/dialogs/publish_dialog.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QTimer>
#include <QtGui/QGuiApplication>
#include <QtGui/QResizeEvent>
#include <QtGui/QScreen>
#include <QtGui/QStandardItemModel>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include "ui/kit/colors.h"
#include "ui/kit/format.h"
#include "ui/kit/icons.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"
#include "ui/models/roles.h"
#include "ui/publish_texts.h"

namespace mx::ui {

namespace {

MxListView *makeTable(QWidget *parent, const char *name, const QStringList &heads, const QList<int> &widths, int fill,
                      const QString &tip, QStandardItemModel **model)
{
    auto *v = new MxListView(parent);
    v->setObjectName(QLatin1String(name));
    v->setToolTip(tip);
    v->setSortingEnabled(false);
    *model = new QStandardItemModel(0, int(heads.size()), v);
    (*model)->setHorizontalHeaderLabels(heads);
    v->setModel(*model);
    v->setDefaultColumnWidths(widths);
    v->setFillColumns({fill});
    QObject::connect(Colors::instance(), &Colors::changed, v->viewport(), QOverload<>::of(&QWidget::update));
    return v;
}

void put(QStandardItemModel *m, int row, int col, const QString &text, const QColor &c = QColor(), const QString &tip = QString(),
         bool number = false, bool middle = false)
{
    const QModelIndex i = m->index(row, col);
    m->setData(i, text, Qt::DisplayRole);
    m->setData(i, c.isValid() ? c : color(keys::colors::ListText), Qt::ForegroundRole);
    m->setData(i, tip.isEmpty() ? QVariant() : QVariant(tip), Qt::ToolTipRole);
    if (number)
        m->setData(i, int(Qt::AlignRight | Qt::AlignVCenter), Qt::TextAlignmentRole);
    m->setData(i, middle ? QVariant(true) : QVariant(), ElideMiddleRole);
}

// the columns' first widths: at least what their words and headers need in this language (design pixels)
void widenDefaults(MxListView *v, const QList<int> &designWidths, const QHash<int, QStringList> &texts)
{
    for (auto it = texts.cbegin(); it != texts.cend(); ++it)   // measured again in the fonts the window shows with
        v->setMinimumColumnTexts(it.key(), it.value());
    // the classic style draws a header's label 6 px in from each side (classic_style.cpp CE_HeaderLabel)
    const QFontMetrics hfm(v->header()->font());
    QList<int> w = designWidths;
    for (int c = 0; c < w.size(); ++c) {
        const QString head = v->model()->headerData(c, Qt::Horizontal).toString();
        const int need = qMax(v->minimumColumnWidth(c), hfm.horizontalAdvance(head) + S(14));
        w[c] = qMax(w.at(c), toDesign(need) + 1);
    }
    v->setDefaultColumnWidths(w);
}

// a detail that names a path (a Soulseek share path): cut in the middle when it does not fit, so that its start (the
// state) and its end (the file name) stay readable
bool hasPath(const QString &s) { return s.contains(QLatin1Char('/')) || s.contains(QLatin1Char('\\')); }

// every network's name and every state as the State column writes it (the columns never cut them)
QStringList netNames()
{
    QStringList l;
    for (Net n : {Net::ED2K, Net::Kad, Net::BitTorrent, Net::Gnutella, Net::Overlay, Net::Soulseek, Net::Ed3k})
        l << netName(n);
    return l;
}
QStringList stateTexts()
{
    QStringList l;
    for (int s = 0; s < kPublishStates; ++s)
        l << PublishTexts::mark(PublishState(s)) + QLatin1Char(' ') + PublishTexts::stateWord(PublishState(s));
    l << PublishTexts::mark(PublishState::Off) + QLatin1Char(' ') + PublishTexts::notConnectedWord();   // [pubview]
    return l;
}

PushButton *button(QWidget *parent, const QString &text, const char *name, const QString &tip)
{
    auto *b = new PushButton(text, parent);
    b->setObjectName(QLatin1String(name));
    b->setToolTip(tip);
    b->setFixedHeight(S(23));
    b->setMinimumWidth(S(75));
    return b;
}

// a file is "not published" on a network when it waits there or a rule of the network keeps it out; a network
// that is off or not connected for every file is in the counts, not in this list
bool notPublished(const PublishInfo &i)
{
    if (PublishTexts::networkWide(i))
        return false;
    return i.state == PublishState::Waiting || i.state == PublishState::NotPossible || i.state == PublishState::Off;
}

} // namespace

PublishDialog::PublishDialog(LibraryService *lib, const QString &path, bool folder, const QStringList &files, QWidget *parent)
    : QDialog(parent), m_lib(lib), m_path(path), m_folder(folder), m_files(files)
{
    setObjectName(QStringLiteral("publishDetails"));
    //: Shared Files: the window that shows on which networks a file or folder is published (also the context
    //: menu entry that opens it)
    setWindowTitle(tr("Where Is This Shared?"));
    setWindowIcon(appIcon());
    setAttribute(Qt::WA_DeleteOnClose);
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(S(8), S(8), S(8), S(8));
    lay->setSpacing(S(6));
    const QString shown = QDir::toNativeSeparators(path);
    auto *head = new WrapLabel(folder
                                   //: Where Is This Shared? window, first line for a folder: %1 the folder
                                   ? tr("Folder %1, with its sub folders").arg(shown)
                                   //: Where Is This Shared? window, first line for a file: %1 the file's path
                                   : tr("File %1").arg(shown),
                               this);
    head->setObjectName(QStringLiteral("publishWhat"));
    //: Where Is This Shared? window, the tool tip of the first line: %1 the whole path of the file or folder
    head->setToolTip(tr("Full path: %1").arg(shown));
    lay->addWidget(head);

    //: Where Is This Shared? window, a column header: the network (eD2k, Kad, BitTorrent ...)
    const QString netHead = tr("Network");
    if (!folder) {
        //: Where Is This Shared? window, a column header: the state (Confirmed, Sent, Waiting ...)
        const QString stateHead = tr("State");
        //: Where Is This Shared? window, a column header: when the state began (a time)
        const QString sinceHead = tr("Since");
        //: Where Is This Shared? window, a column header: the state in words, the reason, what other users did
        const QString detailsHead = tr("Details");
        m_table = makeTable(this, "publishTable", {netHead, stateHead, sinceHead, detailsHead}, {80, 100, 70, 350}, 3,
                            //: Where Is This Shared? window, the table's tool tip
                            tr("Every network that shares files: whether other users can find this file there, and why not. "
                               "\"Confirmed\" only where nodes of the network acknowledged it."),
                            &m_model);
        // the first three columns as wide as their longest word or header in this language; Details takes the rest
        const QDateTime sample(QDate(2026, 12, 31), QTime(23, 59));
        m_tableTexts = {{0, netNames()}, {1, stateTexts()},
                        {2, {PublishTexts::when(QDateTime::currentDateTime()), PublishTexts::when(sample)}}};
        m_designWidths = {80, 100, 70, 350};
        lay->addWidget(m_table, 1);
    } else {
        //: Where Is This Shared? window for a folder, a column header of the counts: all files of the folder
        const QString filesHead = tr("Files");
        //: a column header of the counts: files the network's nodes confirmed
        const QString confirmedHead = tr("Confirmed");
        //: a column header of the counts: files sent to a server or in the list searches are answered from
        const QString sentHead = tr("Sent or listed");
        //: a column header of the counts: files waiting (hashing, a queue)
        const QString waitingHead = tr("Waiting");
        //: a column header of the counts: files the network does not have (off, not connected, a rule)
        const QString notThereHead = tr("Not there");
        //: a column header of the counts: files whose state the network cannot tell
        const QString notKnownHead = tr("Not known");
        m_table = makeTable(this, "publishCounts",
                            {netHead, filesHead, confirmedHead, sentHead, waitingHead, notThereHead, notKnownHead},
                            {80, 56, 70, 90, 60, 70, 70}, 0,
                            //: Where Is This Shared? window for a folder, the counts' tool tip
                            tr("How many files of this folder and its sub folders are in each state, per network."), &m_model);
        m_table->setMinimumHeight(S(120));
        // every column as wide as its header in this language and a five-digit count: no header is cut, the window
        // grows instead
        m_tableTexts.insert(0, netNames());
        for (int c = 1; c < 7; ++c)
            m_tableTexts.insert(c, {fmt::number(99999)});
        m_designWidths = {80, 56, 70, 90, 60, 70, 70};
        lay->addWidget(m_table);
        m_progress = new WrapLabel(QString(), this);
        m_progress->setObjectName(QStringLiteral("publishProgress"));
        //: Where Is This Shared? window for a folder: the tool tip of the line above the list of files
        m_progress->setToolTip(tr("The files below are asked a few hundred at a time, so the window stays responsive."));
        lay->addWidget(m_progress);
        //: Where Is This Shared? window for a folder, a column header of the list of files not published: the file
        const QString fileHead = tr("File");
        //: a column header of that list: why the file is not published on that network
        const QString whyHead = tr("Why");
        m_missing = makeTable(this, "publishMissing", {fileHead, netHead, whyHead}, {200, 80, 320}, 2,
                              //: the tool tip of that list
                              tr("Files that wait on a network or that a rule keeps from it, with the reason. Networks that "
                                 "are off or not connected are only counted above."),
                              &m_missingModel);
        m_missingTexts.insert(1, netNames());
        m_missingWidths = {200, 80, 320};
        lay->addWidget(m_missing, 1);
    }
    auto *row = new QHBoxLayout;
    row->setSpacing(S(6));
    if (folder) {
        //: Where Is This Shared? window for a folder: a button that asks every file of the folder again
        auto *again = button(this, tr("Check Again"), "publishCheck",
                             //: the tool tip of the Check Again button
                             tr("Ask every network again about each file of this folder."));
        connect(again, &QPushButton::clicked, this, &PublishDialog::startCheck);
        row->addWidget(again);
    }
    row->addStretch();
    //: Where Is This Shared? window: the button that closes it
    const QString closeText = tr("Close");
    //: Where Is This Shared? window: the tool tip of the Close button
    auto *close = button(this, closeText, "dlgClose", tr("Close this window."));
    close->setDefault(true);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    row->addWidget(close);
    lay->addLayout(row);

    m_timer = new QTimer(this);
    m_timer->setInterval(5000);
    connect(m_timer, &QTimer::timeout, this, &PublishDialog::refresh);
    m_timer->start();
    if (folder) {
        connect(lib, &LibraryService::publishTotalsReady, this, [this](const QString &f) {
            if (QDir::cleanPath(QDir::fromNativeSeparators(f)) == QDir::cleanPath(QDir::fromNativeSeparators(m_path)))
                fillFolder();
        });
        resize(S(620), S(460));
        startCheck();
    } else {
        resize(S(640), S(260));
    }
    setSizeGripEnabled(true);   // the last column stretches with the window
    refresh();
}

// [pubview] the widths once the window has its fonts (the style sets them when it is shown): the columns at least
// as wide as their words and headers, then the window as wide as its tables need
void PublishDialog::showEvent(QShowEvent *e)
{
    QDialog::showEvent(e);
    if (m_fitted)
        return;
    m_fitted = true;
    widenDefaults(m_table, m_designWidths, m_tableTexts);
    if (m_missing)
        widenDefaults(m_missing, m_missingWidths, m_missingTexts);
    const QMargins mg = layout()->contentsMargins();
    int need = m_table->minimumListWidth();
    if (m_missing)
        need = qMax(need, m_missing->minimumListWidth());
    if (need + mg.left() + mg.right() > width()) {
        m_fitting = true;
        resize(need + mg.left() + mg.right(), height());
        m_fitting = false;
    }
    if (!m_folder)
        fitWidth(m_table, 3);
    else if (m_missingModel && m_missingModel->rowCount() > 0)
        fitWidth(m_missing, 2);
}

// [pubview] the window as wide as its longest text in the stretching column needs, never wider than nine tenths of
// the screen (the classic dialogs fit the same way); a narrower window still shows every text in the row's tool tip
void PublishDialog::fitWidth(MxListView *list, int stretch)
{
    if (m_userSized || !list || !list->model())
        return;
    const QFontMetrics fm(list->font());
    int longest = 0;
    for (int r = 0; r < list->model()->rowCount(); ++r)
        longest = qMax(longest, fm.horizontalAdvance(list->model()->index(r, stretch).data().toString()));
    int others = 0;
    for (int c = 0; c < list->model()->columnCount(); ++c)
        if (c != stretch && !list->isColumnHidden(c))
            others += qMax(list->columnWidth(c), list->minimumColumnWidth(c));
    const int scroll = style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, list);
    const QMargins m = layout()->contentsMargins();
    int want = others + longest + S(12) + 2 * list->frameWidth() + scroll + m.left() + m.right();
    const QScreen *sc = screen();
    if (sc)
        want = qMin(want, sc->availableGeometry().width() * 9 / 10);
    if (want > width()) {
        m_fitting = true;
        resize(want, height());
        m_fitting = false;
    }
}

void PublishDialog::resizeEvent(QResizeEvent *e)
{
    QDialog::resizeEvent(e);
    // the window manager or the size grip (dragged with a button down): the user's size wins from now on
    if (!m_fitting && isVisible() && (e->spontaneous() || QGuiApplication::mouseButtons() != Qt::NoButton))
        m_userSized = true;
}

void PublishDialog::refresh()
{
    if (m_folder)
        fillFolder();
    else
        fillFile();
}

void PublishDialog::fillFile()
{
    const QList<PublishInfo> l = m_lib->publishInfo(m_path);
    m_model->setRowCount(int(l.size()));
    for (int r = 0; r < l.size(); ++r) {
        const PublishInfo &i = l.at(r);
        put(m_model, r, 0, netName(i.net));
        put(m_model, r, 1, PublishTexts::mark(i.state) + QLatin1Char(' ') + PublishTexts::stateWord(i),
            PublishTexts::markColor(i.state));
        put(m_model, r, 2, PublishTexts::when(i.since));
        QString d = PublishTexts::detail(i, false);   // the Since column has the time
        if (const QString ev = PublishTexts::evidence(i.evidence); !ev.isEmpty())
            //: Where Is This Shared? window, Details column: %1 the state in words, %2 what other users did
            d = tr("%1. %2").arg(d, ev);
        put(m_model, r, 3, d, QColor(), d, false, hasPath(d));
    }
}

void PublishDialog::fillFolder()
{
    const QList<PublishTotals> l = m_lib->folderPublishInfo(m_path);
    m_model->setRowCount(int(l.size()));
    for (int r = 0; r < l.size(); ++r) {
        const PublishTotals &t = l.at(r);
        put(m_model, r, 0, netName(t.net), QColor(), PublishTexts::counts(t));
        put(m_model, r, 1, fmt::number(t.files), QColor(), QString(), true);
        const int cells[] = {t.count(PublishState::Confirmed), t.count(PublishState::Sent) + t.count(PublishState::InOurList),
                             t.count(PublishState::Waiting), t.count(PublishState::Off) + t.count(PublishState::NotPossible),
                             t.count(PublishState::NotKnown)};
        const PublishState kinds[] = {PublishState::Confirmed, PublishState::Sent, PublishState::Waiting, PublishState::NotPossible,
                                      PublishState::NotKnown};
        for (int c = 0; c < 5; ++c)
            put(m_model, r, 2 + c, fmt::number(cells[c]), cells[c] > 0 ? PublishTexts::markColor(kinds[c]) : QColor(), QString(), true);
    }
}

void PublishDialog::startCheck()
{
    if (!m_missingModel)
        return;
    m_missingModel->setRowCount(0);
    m_found = 0;
    const bool running = m_next >= 0;
    m_next = 0;
    if (!running)
        QTimer::singleShot(0, this, &PublishDialog::checkStep);
}

void PublishDialog::checkStep()
{
    if (m_next < 0)
        return;
    const int end = qMin(int(m_files.size()), m_next + kStep);
    m_largest = qMax(m_largest, end - m_next);
    for (int k = m_next; k < end; ++k) {
        const QString &p = m_files.at(k);
        for (const PublishInfo &i : m_lib->publishInfo(p)) {
            if (!notPublished(i))
                continue;
            ++m_found;
            if (m_missingModel->rowCount() >= kMaxRows)
                continue;
            const int r = m_missingModel->rowCount();
            m_missingModel->insertRow(r);
            const QString name = QFileInfo(p).fileName();
            put(m_missingModel, r, 0, name, QColor(), QDir::toNativeSeparators(p), false, true);   // keeps the extension
            put(m_missingModel, r, 1, netName(i.net));
            const QString why = PublishTexts::detail(i);
            put(m_missingModel, r, 2, why, PublishTexts::markColor(i.state), why, false, hasPath(why));
        }
    }
    m_next = end;
    if (m_next <= kStep && m_fitted)
        fitWidth(m_missing, 2);   // once, from the first files: the window does not jump while the user reads it
    const int n = int(m_files.size());
    if (m_next < n) {
        //: Where Is This Shared? window for a folder, while its files are asked: %1 files asked so far, %2 all
        m_progress->setText(tr("Asking the networks about %1 of %2 files...").arg(fmt::number(m_next), fmt::number(n)));
        QTimer::singleShot(0, this, &PublishDialog::checkStep);
        return;
    }
    m_next = -1;
    if (m_found == 0)
        //: Where Is This Shared? window for a folder, when done: no file waits or is kept from a network
        m_progress->setText(tr("No file of this folder waits on a network or is kept from one."));
    else if (m_found > kMaxRows)
        //: when done: %n waits or rules found in all (a file counts once per network); only the first %1 are listed
        m_progress->setText(tr("%n time(s) a file waits on a network or is kept from it; the first %1 are listed:", nullptr, m_found)
                                .arg(fmt::number(kMaxRows)));
    else
        //: when done: %n waits or rules found (a file counts once per network)
        m_progress->setText(tr("%n time(s) a file waits on a network or is kept from it:", nullptr, m_found));
}

} // namespace mx::ui
