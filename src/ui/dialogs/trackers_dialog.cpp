// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/trackers_dialog.h"

#include <QtCore/QMap>
#include <QtCore/QSignalBlocker>
#include <QtCore/QTimer>
#include <QtGui/QStandardItemModel>
#include <QtWidgets/QButtonGroup>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QRadioButton>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QVBoxLayout>

#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/icons.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"
#include "ui/models/roles.h"

namespace mx::ui {

std::function<int(const QString &text)> s_privateTrackersHook;

namespace {
QVBoxLayout *column(QWidget *w, int margin)
{
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(S(margin), S(margin), S(margin), S(margin));
    l->setSpacing(S(6));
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

PushButton *okCancel(QDialog *d, QVBoxLayout *lay, const QString &okTip)
{
    auto *row = new QHBoxLayout;
    auto *ok = button(d, QObject::tr("OK"), "dlgOk", okTip);
    auto *cancel = button(d, QObject::tr("Cancel"), "dlgCancel", QObject::tr("Change nothing."));
    QObject::connect(ok, &QPushButton::clicked, d, &QDialog::accept);
    QObject::connect(cancel, &QPushButton::clicked, d, &QDialog::reject);
    ok->setDefault(true);
    row->setSpacing(S(6));
    row->addStretch();
    row->addWidget(ok);
    row->addWidget(cancel);
    lay->addLayout(row);
    return ok;
}

QWidget *title(QWidget *parent, const QString &text)
{
    auto *l = new StaticText(text, parent);
    l->setFixedHeight(S(14));
    return l;
}

// a list in the colours of the program's other lists; the first of `fill` grow with the window
MxListView *table(QWidget *parent, const char *name, const QStringList &heads, const QList<int> &widths, const QList<int> &fill,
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
    v->setFillColumns(fill);
    QObject::connect(Colors::instance(), &Colors::changed, v->viewport(), QOverload<>::of(&QWidget::update));
    return v;
}

// one cell; nothing is drawn again when it did not change
void put(QStandardItemModel *m, int row, int col, const QString &text, const QColor &c, const QString &tip = QString(), bool number = false)
{
    const QModelIndex i = m->index(row, col);
    m->setData(i, text, Qt::DisplayRole);
    m->setData(i, c, Qt::ForegroundRole);
    if (!tip.isEmpty() || i.data(Qt::ToolTipRole).isValid()) m->setData(i, tip.isEmpty() ? QVariant() : tip, Qt::ToolTipRole);
    if (number) m->setData(i, int(Qt::AlignRight | Qt::AlignVCenter), Qt::TextAlignmentRole);
}

QStringList selected(const MxListView *v)
{
    QStringList out;
    for (const QModelIndex &i : v->selectedSourceRows()) out << i.data(IdRole).toString();
    return out;
}

// the rows get these ids; what was selected stays selected when rows moved
void setIds(MxListView *v, QStandardItemModel *m, const QStringList &ids)
{
    const QStringList sel = selected(v);
    bool same = m->rowCount() == ids.size();
    for (int i = 0; same && i < ids.size(); ++i) same = m->index(i, 0).data(IdRole).toString() == ids.at(i);
    if (same) return;
    m->setRowCount(int(ids.size()));
    QItemSelection s;
    for (int i = 0; i < ids.size(); ++i) {
        m->setData(m->index(i, 0), ids.at(i), IdRole);
        const QModelIndex vi = v->mapFromSource(m->index(i, 0));
        if (sel.contains(ids.at(i))) s.select(vi, vi);
    }
    v->selectionModel()->select(s, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
}

QColor stateColor(const Tracker &t)
{
    return t.state == Tracker::Working ? color(keys::colors::PingGood) : t.state == Tracker::Failed ? color(keys::colors::PingBad)
           : t.state == Tracker::Waiting ? color(keys::colors::PingMedium) : color(keys::colors::ListText);
}

QString stateText(const Tracker &t)
{
    switch (t.state) {
    case Tracker::Waiting:
        if (t.message.isEmpty()) return QObject::tr("Asking...");
        // [i2p-616] a tracker asked again after it failed: the Message column says what happened the last time
        //: Edit Trackers, the State column: the tracker is asked again after it failed
        return QObject::tr("Asking again...");
    case Tracker::Working: return QObject::tr("Working");
    case Tracker::Failed: return QObject::tr("Not working");
    case Tracker::Unknown: break;
    }
    return QObject::tr("Not asked yet");
}

const Tracker *trackerIn(const QList<Tracker> &list, const QString &key)
{
    for (const Tracker &t : list)
        if (trackerKey(t.url) == key) return &t;
    return nullptr;
}

// the addresses of `a` that are not in `b`
QStringList missing(const QList<Tracker> &a, const QList<Tracker> &b)
{
    const QSet<QString> have = trackerKeys(b);
    QStringList out;
    for (const Tracker &t : a)
        if (!have.contains(trackerKey(t.url))) out << t.url;
    return out;
}

} // namespace

int askPrivateTrackers(QWidget *parent, const QStringList &names, const QStringList &hosts, bool several)
{
    QStringList shown = names.mid(0, 5);
    for (QString &n : shown) n = QLatin1Char('"') + n + QLatin1Char('"');
    if (names.size() > 5) shown << QObject::tr("and %n more", nullptr, int(names.size() - 5));
    const QString text = (names.size() == 1 ? QObject::tr("This torrent is private:") : QObject::tr("These torrents are private:"))
                         + QStringLiteral("\n\n%1\n\n").arg(shown.join(QLatin1Char('\n')))
                         + QObject::tr("New trackers: %1\n\nThe tracker of a private torrent allows only its own members and may ban "
                                       "you when the torrent is announced elsewhere. Add only trackers that belong to it.")
                               .arg(hosts.join(QStringLiteral(", ")));
    if (s_privateTrackersHook) return s_privateTrackersHook(text);
    QMessageBox box(QMessageBox::Warning, QObject::tr("Private Torrent"), text, QMessageBox::NoButton, parent);
    box.setObjectName(QStringLiteral("privateTrackers"));
    auto *yes = box.addButton(several ? QObject::tr("Change All") : QObject::tr("Change It Anyway"), QMessageBox::YesRole);
    auto *no = several ? box.addButton(QObject::tr("Leave the Private Ones Out"), QMessageBox::NoRole) : nullptr;
    auto *cancel = box.addButton(QMessageBox::Cancel);
    yes->setToolTip(QObject::tr("Use these trackers for the private torrents too."));
    if (no) no->setToolTip(QObject::tr("Change only the other torrents."));
    cancel->setToolTip(QObject::tr("Go back, nothing is changed."));
    box.setDefaultButton(cancel);
    box.exec();
    return box.clickedButton() == yes ? QMessageBox::Yes : no && box.clickedButton() == no ? QMessageBox::No : QMessageBox::Cancel;
}

// ------------------------------------------------------------------------------------ TrackerInput
TrackerInput::TrackerInput(bool one, QWidget *parent) : QWidget(parent)
{
    auto *lay = column(this, 0);
    m_note = new WrapLabel(QString(), this);
    m_note->setObjectName(QStringLiteral("trackerNote"));
    m_note->setFixedHeight(S(one ? 14 : 27));
    if (one) {
        m_line = new QLineEdit(this);
        m_line->setObjectName(QStringLiteral("trackerAddress"));
        m_line->setFixedHeight(S(21));
        m_line->setToolTip(tr("The address of the tracker. It starts with http://, https:// or udp://."));
        connect(m_line, &QLineEdit::textChanged, this, &TrackerInput::check);
        lay->addWidget(m_line);
        setFocusProxy(m_line);
    } else {
        m_text = new QPlainTextEdit(this);
        m_text->setObjectName(QStringLiteral("trackerText"));
        m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
        m_text->setTabChangesFocus(true);
        m_text->setToolTip(tr("One address per line, a blank line starts the next tier. A list copied from another program can be "
                              "pasted here."));
        connect(m_text, &QPlainTextEdit::textChanged, this, &TrackerInput::check);
        lay->addWidget(m_text);
        setFocusProxy(m_text);
    }
    lay->addWidget(m_note);
    if (one) lay->addStretch();
    check();
}

void TrackerInput::setAddress(const QString &url)
{
    m_line->setText(url);
    m_line->selectAll();
}

bool TrackerInput::ok() const
{
    return m_read.errors.isEmpty() && !m_read.list.isEmpty();
}

void TrackerInput::check()
{
    m_read = trackersFromText(m_line ? m_line->text() : m_text->toPlainText());
    QString note;
    if (m_line) {
        if (!m_read.errors.isEmpty()) note = coreText(trackerError(m_line->text()));   // [lang-1] review 2: the core's texts
    } else if (!m_read.errors.isEmpty()) {
        note = coreText(m_read.errors.first());
        if (m_read.errors.size() > 1) note += QLatin1Char('\n') + tr("and %n more", nullptr, int(m_read.errors.size() - 1));
    } else if (m_read.list.isEmpty()) {
        note = tr("One address per line, a blank line starts the next tier.");
    } else {
        note = tr("%n tracker(s)", nullptr, int(m_read.list.size()));
    }
    m_note->setText(note);
    emit changed();
}

// ------------------------------------------------------------------------------ EditTrackersDialog
EditTrackersDialog::EditTrackersDialog(TransferService *ts, const TransferInfo &t, QWidget *parent)
    : QDialog(parent), m_ts(ts), m_id(t.id), m_name(t.name)
{
    setObjectName(QStringLiteral("editTrackers"));
    setWindowTitle(tr("Edit Trackers"));
    setWindowIcon(appIcon());
    setAttribute(Qt::WA_DeleteOnClose);
    auto *lay = column(this, 8);
    lay->addWidget(title(this, tr("Trackers of \"%1\"").arg(t.name)));
    m_private = new WrapLabel(tr("This torrent is private: its tracker may ban you when you add others."), this);
    m_private->setObjectName(QStringLiteral("trackersPrivate"));
    m_private->setFont(boldFont());
    m_private->hide();
    lay->addWidget(m_private);

    m_view = table(this, "trackerList", {tr("Address"), tr("Tier"), tr("State"), tr("Seeds"), tr("Peers"), tr("Message")},
                   {280, 34, 82, 44, 44, 160}, {0, 5},
                   tr("The trackers of this torrent. The first tier is asked first; a tracker tells who else has the torrent."), &m_model);
    connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this, &EditTrackersDialog::updateButtons);
    connect(m_view, &MxListView::rowActivated, this, [this] { ask(true); });
    connect(m_view, &MxListView::deleteRequested, m_view, [this] { m_remove->click(); });
    connect(Colors::instance(), &Colors::changed, this, &EditTrackersDialog::fill);
    lay->addWidget(m_view, 1);

    m_add = button(this, tr("Add..."), "trackerAdd", tr("Add trackers, also a whole pasted list. They become tiers of their own after the others."));
    m_change = button(this, tr("Change..."), "trackerChange", tr("Change the address of the selected tracker."));
    m_remove = button(this, tr("Remove"), "trackerRemove", tr("Remove the selected trackers. OctoMX does not add them to this torrent again."));
    m_up = button(this, tr("Tier Up"), "trackerUp", tr("Ask the selected trackers earlier: one tier up."));
    m_down = button(this, tr("Tier Down"), "trackerDown", tr("Ask the selected trackers later: one tier down."));
    m_resetButton = button(this, tr("Reset"), "trackerReset", tr("Back to the trackers the torrent came with."));
    auto *row = new QHBoxLayout;
    row->setSpacing(S(6));
    for (PushButton *b : {m_add, m_change, m_remove, m_up, m_down, m_resetButton}) row->addWidget(b);
    row->addStretch();
    lay->addLayout(row);
    m_ok = okCancel(this, lay, tr("Use this list. It is kept after a restart too."));
    connect(m_add, &QPushButton::clicked, this, [this] { ask(false); });
    connect(m_change, &QPushButton::clicked, this, [this] { ask(true); });
    connect(m_remove, &QPushButton::clicked, this, [this] { change(trackersWithout(m_list, selected(m_view))); });
    connect(m_up, &QPushButton::clicked, this, [this] { change(trackersMoved(m_list, selected(m_view), -1)); });
    connect(m_down, &QPushButton::clicked, this, [this] { change(trackersMoved(m_list, selected(m_view), 1)); });
    connect(m_resetButton, &QPushButton::clicked, this, [this] {
        m_reset = true;
        change(m_now.original);
    });

    resize(SS(680, 340));
    updateButtons();
    connect(ts, &TransferService::downloadTrackers, this, &EditTrackersDialog::onTrackers);
    auto *timer = new QTimer(this);   // the states go on while the window is open
    connect(timer, &QTimer::timeout, this, [this] { m_ts->requestTrackers(m_id); });
    timer->start(3000);
    ts->requestTrackers(m_id);
}

void EditTrackersDialog::onTrackers(const QString &id, const TorrentTrackers &t)
{
    if (id != m_id) return;
    if (!m_changed) {
        m_now = t;
        m_list = trackersSorted(t.list);
    } else {   // the user's list stays, only the states are new
        for (Tracker &x : m_list)
            if (const Tracker *now = trackerIn(t.list, trackerKey(x.url))) {
                const int tier = x.tier;
                x = *now;
                x.tier = tier;
            }
    }
    m_loaded = true;
    m_private->setVisible(t.isPrivate);
    fill();
}

void EditTrackersDialog::change(const QList<Tracker> &list)
{
    m_list = trackersSorted(list);
    m_changed = true;
    fill();
}

void EditTrackersDialog::fill()
{
    QStringList ids;
    for (const Tracker &t : std::as_const(m_list)) ids << trackerKey(t.url);
    setIds(m_view, m_model, ids);
    const QColor text = color(keys::colors::ListText);
    auto number = [](int n) { return n >= 0 ? QString::number(n) : QString(); };
    for (int i = 0; i < m_list.size(); ++i) {
        const Tracker &t = m_list.at(i);
        put(m_model, i, 0, t.url, text, t.url);
        put(m_model, i, 1, QString::number(t.tier + 1), text, QString(), true);
        put(m_model, i, 2, stateText(t), stateColor(t));
        put(m_model, i, 3, number(t.seeds), text, QString(), true);
        put(m_model, i, 4, number(t.peers), text, QString(), true);
        // [i2p-616] while it is asked again, the message is the last time's
        put(m_model, i, 5,
            t.state == Tracker::Waiting && !t.message.isEmpty()
                //: Edit Trackers, the Message column while the tracker is asked again: %1 what the tracker or the system said the last time
                ? QObject::tr("Last time: %1").arg(t.message.simplified())
                : t.message.simplified(),
            text, t.message);
    }
    updateButtons();
}

void EditTrackersDialog::updateButtons()
{
    const int n = int(selected(m_view).size());
    m_add->setEnabled(m_loaded);
    m_change->setEnabled(n == 1);
    for (PushButton *b : {m_remove, m_up, m_down}) b->setEnabled(n > 0);
    m_resetButton->setEnabled(!m_now.original.isEmpty());
    m_ok->setEnabled(m_loaded);
}

void EditTrackersDialog::ask(bool replace)
{
    const QStringList sel = selected(m_view);
    if (replace && sel.size() != 1) return;
    auto *d = new QDialog(this);
    d->setObjectName(QStringLiteral("trackerInput"));
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle(replace ? tr("Change Tracker") : tr("Add Trackers"));
    auto *lay = column(d, 8);
    lay->addWidget(title(d, replace ? tr("The address of the tracker:") : tr("The addresses to add:")));
    auto *in = new TrackerInput(replace, d);
    if (replace) in->setAddress(trackerIn(m_list, sel.first())->url);
    lay->addWidget(in);
    auto *ok = okCancel(d, lay, replace ? tr("Use this address instead.") : tr("Add these trackers to the list."));
    auto check = [in, ok] { ok->setEnabled(in->ok()); };
    connect(in, &TrackerInput::changed, d, check);
    check();
    connect(d, &QDialog::accepted, this, [this, in, replace, sel] {
        if (!in->ok()) return;
        change(replace ? trackersReplaced(m_list, sel.first(), in->trackers().first().url) : trackersAdded(m_list, in->trackers()));
    });
    d->resize(SS(460, replace ? 104 : 220));
    d->open();
    in->setFocus();
}

void EditTrackersDialog::accept()
{
    if (m_changed) {
        const QStringList foreign = m_now.isPrivate ? foreignTrackerHosts(m_now, m_list) : QStringList();
        if (!foreign.isEmpty() && askPrivateTrackers(this, {m_name}, foreign, false) != QMessageBox::Yes) return;
        m_ts->editTrackers(m_id, trackerEdit(m_now, m_list, false, m_reset));
    }
    QDialog::accept();
}

// -------------------------------------------------------------------------- EditManyTrackersDialog
EditManyTrackersDialog::EditManyTrackersDialog(TransferService *ts, const QList<TransferInfo> &torrents, QWidget *parent, int skipped)
    : QDialog(parent), m_ts(ts)
{
    setObjectName(QStringLiteral("editManyTrackers"));
    setWindowTitle(tr("Edit Trackers"));
    setWindowIcon(appIcon());
    setAttribute(Qt::WA_DeleteOnClose);
    for (const TransferInfo &t : torrents) m_rows << Row{t.id, t.name, {}, false};
    auto *lay = column(this, 8);
    // [iss-3] how many torrents the change applies to, and the selected rows that are not torrents
    QString head = tr("Trackers of %n torrent(s)", nullptr, int(m_rows.size()));
    if (skipped > 0)   // [plural-1] English 1: "(1 selected download is no torrent and stays as it is)"
        head += QStringLiteral(" ") + tr("(%n selected downloads are no torrents and stay as they are)", nullptr, skipped);
    QWidget *headLabel = title(this, head);
    headLabel->setObjectName(QStringLiteral("trackersHead"));
    lay->addWidget(headLabel);

    auto *pages = new QStackedWidget(this);
    m_list = new TrackerInput(false, pages);
    m_known = table(pages, "knownTrackers", {tr("Address"), tr("Torrents")}, {480, 70}, {0},
                    tr("Every tracker these torrents have. Select the ones to remove from all of them (Ctrl or Shift for several)."), &m_knownModel);
    auto *replace = new QWidget(pages);
    auto *rl = column(replace, 0);
    m_old = new QComboBox(replace);
    m_old->setObjectName(QStringLiteral("oldTracker"));
    m_old->setToolTip(tr("The address that is replaced wherever it is found."));
    m_with = new TrackerInput(true, replace);
    rl->addWidget(m_old);
    rl->addWidget(title(replace, tr("The new address:")));
    rl->addWidget(m_with, 1);
    pages->addWidget(m_list);
    pages->addWidget(m_known);
    pages->addWidget(replace);
    pages->setFixedHeight(S(120));

    auto *ways = new QButtonGroup(this);
    const struct { const char *name; QString text, tip; } w[] = {
        {"trackersAdd", tr("Add"), tr("Add trackers to every one of these torrents; the ones it has already are skipped.")},
        {"trackersRemove", tr("Remove"), tr("Remove trackers from every one of these torrents. OctoMX does not add them again.")},
        {"trackersReplace", tr("Replace one address"), tr("Replace one address by another in every torrent that has it.")},
        {"trackersWhole", tr("Replace the whole list"), tr("Every torrent gets exactly these trackers. OctoMX adds no others by itself afterwards.")},
    };
    auto *row = new QHBoxLayout;
    row->setSpacing(S(12));
    for (int i = 0; i < 4; ++i) {
        auto *r = new QRadioButton(w[i].text, this);
        r->setObjectName(QLatin1String(w[i].name));
        r->setToolTip(w[i].tip);
        r->setChecked(i == Add);
        ways->addButton(r, i);
        row->addWidget(r);
    }
    row->addStretch();
    lay->addLayout(row);
    lay->addWidget(pages);
    m_summary = new WrapLabel(QString(), this);
    m_summary->setObjectName(QStringLiteral("trackersSummary"));
    m_summary->setFont(boldFont());
    m_summary->setFixedHeight(S(14));
    lay->addWidget(m_summary);
    m_preview = table(this, "trackersPreview", {tr("Torrent"), tr("Added"), tr("Removed"), tr("Trackers afterwards")}, {320, 60, 60, 120}, {0},
                      tr("What changes for each torrent. Point at a number to see the addresses."), &m_previewModel);
    m_preview->setSelectionMode(QAbstractItemView::NoSelection);
    lay->addWidget(m_preview, 1);
    m_ok = okCancel(this, lay, tr("Make this change. It is kept after a restart too."));

    m_soon = new QTimer(this);
    m_soon->setSingleShot(true);
    m_soon->setInterval(30);
    connect(m_soon, &QTimer::timeout, this, [this] {
        fillKnown();
        preview();
    });
    connect(ways, &QButtonGroup::idClicked, this, [this, pages](int way) {
        m_way = way;
        pages->setCurrentIndex(way == Remove ? 1 : way == Replace ? 2 : 0);
        preview();
    });
    connect(m_list, &TrackerInput::changed, this, &EditManyTrackersDialog::preview);
    connect(m_with, &TrackerInput::changed, this, &EditManyTrackersDialog::preview);
    connect(m_known->selectionModel(), &QItemSelectionModel::selectionChanged, this, &EditManyTrackersDialog::preview);
    connect(Colors::instance(), &Colors::changed, m_soon, QOverload<>::of(&QTimer::start));
    connect(m_old, &QComboBox::currentIndexChanged, this, &EditManyTrackersDialog::preview);
    resize(SS(620, 460));
    preview();
    connect(ts, &TransferService::downloadTrackers, this, &EditManyTrackersDialog::onTrackers);
    for (const Row &r : std::as_const(m_rows)) ts->requestTrackers(r.id);
}

void EditManyTrackersDialog::onTrackers(const QString &id, const TorrentTrackers &t)
{
    for (Row &r : m_rows)
        if (r.id == id && !r.loaded) {
            r.now = t;
            r.loaded = true;
            m_soon->start();   // hundreds may answer at once
        }
}

void EditManyTrackersDialog::fillKnown()
{
    QMap<QString, QPair<QString, int>> known;   // key -> address, in how many torrents
    for (const Row &r : std::as_const(m_rows))
        for (const Tracker &t : r.now.list) {
            auto &k = known[trackerKey(t.url)];
            k.first = t.url;
            ++k.second;
        }
    setIds(m_known, m_knownModel, known.keys());
    const QSignalBlocker quiet(m_old);
    const QString old = m_old->currentText();
    m_old->clear();
    int row = 0;
    for (const auto &k : std::as_const(known)) {
        put(m_knownModel, row, 0, k.first, color(keys::colors::ListText), k.first);
        // [iss-3] "in 3 of 12": nothing looks common when it is not
        put(m_knownModel, row++, 1, tr("%1 of %2").arg(k.second).arg(m_rows.size()), color(keys::colors::ListText), QString(), true);
        m_old->addItem(k.first);
    }
    m_old->setCurrentIndex(qMax(0, m_old->findText(old)));
}

QList<Tracker> EditManyTrackersDialog::result(const Row &r) const
{
    if (m_way == Add) return m_list->ok() ? trackersAdded(r.now.list, m_list->trackers()) : r.now.list;
    if (m_way == Whole) return m_list->ok() ? m_list->trackers() : r.now.list;
    if (m_way == Replace) return m_with->ok() ? trackersReplaced(r.now.list, trackerKey(m_old->currentText()), m_with->trackers().first().url) : r.now.list;
    return trackersWithout(r.now.list, selected(m_known));
}

void EditManyTrackersDialog::preview()
{
    int torrents = 0, added = 0, removed = 0, waiting = 0;
    QStringList ids;
    for (const Row &r : std::as_const(m_rows))
        if (r.loaded) ids << r.id;
    setIds(m_preview, m_previewModel, ids);
    int row = 0;
    for (const Row &r : std::as_const(m_rows)) {
        if (!r.loaded) {
            ++waiting;
            continue;
        }
        const QList<Tracker> list = result(r);
        const QStringList in = missing(list, r.now.list), out = missing(r.now.list, list);
        if (!in.isEmpty() || !out.isEmpty()) ++torrents;
        added += int(in.size());
        removed += int(out.size());
        const QColor c = color(in.isEmpty() && out.isEmpty() ? keys::colors::InactiveText : keys::colors::ListText);
        put(m_previewModel, row, 0, r.name, c, r.name);
        put(m_previewModel, row, 1, QString::number(in.size()), c, in.join(QLatin1Char('\n')), true);
        put(m_previewModel, row, 2, QString::number(out.size()), c, out.join(QLatin1Char('\n')), true);
        put(m_previewModel, row++, 3, QString::number(list.size()), c, QString(), true);
    }
    QString text = torrents == 0 ? tr("Nothing changes yet.")
                                 : tr("Changes %1 of %n torrent(s): %2, %3.", nullptr, int(m_rows.size()))   // [plural-1] each count its own form
                                       .arg(QString::number(torrents), tr("%n tracker(s) added", nullptr, added),
                                            /*: Edit Trackers, the summary under the preview: trackers removed ("3 trackers added, 2 removed") */
                                            tr("%n removed", nullptr, removed));
    //: Edit Trackers, the summary under the preview: torrents whose tracker lists are not read yet (English 1: "is left out")
    if (waiting) text += QLatin1Char(' ') + tr("%n did not answer yet and are left out.", nullptr, waiting);
    m_summary->setText(text);
    m_ok->setEnabled(torrents > 0);
}

void EditManyTrackersDialog::accept()
{
    QStringList names, hosts;
    for (const Row &r : std::as_const(m_rows)) {
        const QStringList foreign = r.now.isPrivate ? foreignTrackerHosts(r.now, result(r)) : QStringList();
        if (foreign.isEmpty()) continue;
        names << r.name;
        hosts << foreign;
    }
    hosts.removeDuplicates();
    const int answer = names.isEmpty() ? int(QMessageBox::Yes) : askPrivateTrackers(this, names, hosts, m_rows.size() > names.size());
    if (answer != QMessageBox::Yes && answer != QMessageBox::No) return;
    for (const Row &r : std::as_const(m_rows)) {
        const QList<Tracker> list = result(r);
        if (!r.loaded || (answer == QMessageBox::No && r.now.isPrivate && !foreignTrackerHosts(r.now, list).isEmpty())) continue;
        const TrackerEdit e = trackerEdit(r.now, list, m_way == Whole);
        if (m_way == Whole || trackersToText(list) != trackersToText(r.now.list)) m_ts->editTrackers(r.id, e);
    }
    QDialog::accept();
}

} // namespace mx::ui
