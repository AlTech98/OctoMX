// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/simple_dialogs.h"

#include <QtCore/QDir>
#include <QtCore/QHash>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QTimer>

#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QTreeWidget>

#include "mx/i2p.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/save_folder.h"
#include "ui/kit/free_space.h"
#include "ui/kit/format.h"
#include "ui/kit/icons.h"
#include "ui/kit/widgets.h"
#include "ui/kit/scale.h"

namespace mx::ui {

namespace {
PushButton *okButton(QDialog *d, int x, int y)
{
    auto *b = new PushButton(QObject::tr("OK"), d);
    b->setObjectName(QStringLiteral("dlgOk"));
    b->setDefault(true);
    b->setAutoDefault(true);
    b->setGeometry(SR(x, y, 75, 23));
    QObject::connect(b, &QPushButton::clicked, d, &QDialog::accept);
    return b;
}
PushButton *cancelButton(QDialog *d, int x, int y)
{
    auto *b = new PushButton(QObject::tr("Cancel"), d);
    b->setObjectName(QStringLiteral("dlgCancel"));
    b->setGeometry(SR(x, y, 75, 23));
    QObject::connect(b, &QPushButton::clicked, d, &QDialog::reject);
    return b;
}
} // namespace

// ----------------------------------------------------------------------------- ChangeNameDialog

ChangeNameDialog::ChangeNameDialog(const QString &current, QWidget *parent) : QDialog(parent)
{
    setObjectName(QStringLiteral("changeNameDialog"));
    setWindowTitle(tr("Change Screen Name"));
    setFixedSize(SS(300, 104));
    auto *l = new QLabel(tr("Enter your new screen name:"), this);
    l->setGeometry(SR(12, 12, 276, 14));
    m_edit = new QLineEdit(this);
    m_edit->setObjectName(QStringLiteral("screenNameEdit"));
    m_edit->setMaxLength(40);
    // the original WinMX shows the name without the "_12345" suffix it appends
    QString base = current;
    const int us = base.lastIndexOf(QLatin1Char('_'));
    if (us > 0 && base.size() - us == 6)
        base = base.left(us);
    m_edit->setText(base);
    m_edit->selectAll();
    m_edit->setGeometry(SR(12, 32, 276, 21));
    // [ovl-2] the full name it becomes: the "_12345" part is fixed (the OctoMX network derives it from
    // your user key, so every other user sees exactly this name)
    const QString sfx = us > 0 && current.size() - us == 6 ? current.mid(us) : QString();
    if (!sfx.isEmpty()) {
        setFixedSize(SS(300, 124));
        auto *preview = new QLabel(this);
        preview->setObjectName(QStringLiteral("screenNamePreview"));
        preview->setGeometry(SR(12, 58, 276, 14));
        auto update = [this, preview, sfx] {
            QString b = m_edit->text().trimmed();
            static const QRegularExpression ws(QStringLiteral("[\\s\\\\/:*?\"<>|@%]+"));
            b.replace(ws, QStringLiteral("_"));
            static const QRegularExpression typed(QStringLiteral("_\\d{5}$"));
            b.remove(typed);
            preview->setText(tr("Others will see you as: %1").arg((b.isEmpty() ? QStringLiteral("Guest") : b.left(26)) + sfx));
        };
        connect(m_edit, &QLineEdit::textChanged, this, update);
        update();
        okButton(this, 132, 88);
        cancelButton(this, 213, 88);
        return;
    }
    okButton(this, 132, 68);
    cancelButton(this, 213, 68);
}

QString ChangeNameDialog::name() const
{
    return m_edit->text().trimmed();
}

// ----------------------------------------------------------------------- CustomExtensionsDialog

CustomExtensionsDialog::CustomExtensionsDialog(const QString &current, QWidget *parent) : QDialog(parent)
{
    setObjectName(QStringLiteral("customExtensionsDialog"));
    setWindowTitle(tr("Custom Extensions"));
    setFixedSize(SS(300, 120));
    auto *l = new QLabel(tr("Search for files with these extensions:"), this);
    l->setGeometry(SR(12, 12, 276, 14));
    m_edit = new QLineEdit(this);
    m_edit->setObjectName(QStringLiteral("customExtensionsEdit"));
    m_edit->setToolTip(tr("Extensions without dots, separated by spaces or commas, for example: mkv srt. Only files of these types are shown."));
    m_edit->setMaxLength(200);
    m_edit->setText(current);
    m_edit->selectAll();
    m_edit->setGeometry(SR(12, 30, 276, 21));
    auto *hint = new QLabel(tr("Separate them with spaces or commas, for example: mkv srt"), this);
    hint->setWordWrap(true);   // [small-612] one line too long in English (290 px of 276)
    hint->setGeometry(SR(12, 54, 276, 28));
    okButton(this, 132, 84);
    cancelButton(this, 213, 84);
}

QString CustomExtensionsDialog::text() const
{
    return m_edit->text();
}

QStringList CustomExtensionsDialog::extensions() const
{
    return mx::parseExtensionList(m_edit->text());
}

// --------------------------------------------------------------------------------- ServerDialog

ServerDialog::ServerDialog(const QString &title, QWidget *parent) : QDialog(parent)
{
    setObjectName(QStringLiteral("serverDialog"));
    setWindowTitle(title);
    setFixedSize(SS(320, 142));
    auto label = [this](const QString &t, int y) {
        auto *l = new QLabel(t, this);
        l->setGeometry(SR(12, y + 3, 80, 14));
        return l;
    };
    m_nameLabel = label(tr("Name:"), 12);
    m_name = new QLineEdit(this);
    m_name->setGeometry(SR(96, 12, 212, 21));
    m_hostLabel = label(tr("Host:"), 40);
    m_host = new QLineEdit(this);
    m_host->setObjectName(QStringLiteral("serverHost"));
    m_host->setGeometry(SR(96, 40, 212, 21));
    m_portLabel = label(tr("Port:"), 68);
    m_port = new QLineEdit(this);
    m_port->setObjectName(QStringLiteral("serverPort"));
    m_port->setGeometry(SR(96, 68, 60, 21));
    m_port->setText(QStringLiteral("4661"));
    okButton(this, 152, 106);
    cancelButton(this, 233, 106);
}

void ServerDialog::setKind(int defaultPort, bool byLink)
{
    m_port->setText(defaultPort > 0 ? QString::number(defaultPort) : QString());
    if (byLink)
        m_hostLabel->setText(tr("Link:"));
    for (QWidget *w : {static_cast<QWidget *>(m_nameLabel), static_cast<QWidget *>(m_name), static_cast<QWidget *>(m_portLabel),
                       static_cast<QWidget *>(m_port)})
        w->setVisible(!byLink);
}

void ServerDialog::setAddress(const QString &a)
{
    const int c = a.lastIndexOf(QLatin1Char(':'));
    if (c > 0) {
        m_host->setText(a.left(c));
        m_port->setText(a.mid(c + 1));
    } else {
        m_host->setText(a);
    }
}

void ServerDialog::setName(const QString &n)
{
    m_name->setText(n);
}

QString ServerDialog::address() const
{
    const QString h = m_host->text().trimmed();
    if (h.isEmpty())
        return {};
    if (h.contains(QLatin1Char(':')) || m_port->text().trimmed().isEmpty())
        return h;
    return h + QLatin1Char(':') + m_port->text().trimmed();
}

QString ServerDialog::name() const
{
    return m_name->text().trimmed();
}

// -------------------------------------------------------------------------------- AddLinkDialog

AddLinkDialog::AddLinkDialog(QWidget *parent, Settings *settings) : QDialog(parent)
{
    setObjectName(QStringLiteral("addLinkDialog"));
    setWindowTitle(tr("Add Link"));
    setFixedSize(SS(420, 264));
    auto *l = new QLabel(tr("Paste magnet:, ed2k:// or http:// links (one per line), or browse for .torrent files:"), this);
    l->setWordWrap(true);
    l->setGeometry(SR(12, 8, 396, 28));
    m_edit = new QPlainTextEdit(this);
    m_edit->setObjectName(QStringLiteral("linkEdit"));
    m_edit->setGeometry(SR(12, 40, 396, 110));
    auto *browse = new PushButton(tr("Browse..."), this);
    browse->setObjectName(QStringLiteral("linkBrowse"));
    browse->setToolTip(tr("Pick one or more .torrent files on your computer; their paths are added to the box above."));
    browse->setGeometry(SR(12, 228, 75, 23));
    // [dl-1] download order of the new downloads (qBittorrent's two flags)
    m_seq = new QCheckBox(tr("Download in sequential order"), this);
    m_seq->setObjectName(QStringLiteral("linkSequential"));
    m_seq->setGeometry(SR(12, 156, 396, 16));
    m_seq->setToolTip(tr("Fetch the file from its beginning to its end, as far as the sources allow."));
    m_firstLast = new QCheckBox(tr("Download first and last pieces first"), this);
    m_firstLast->setObjectName(QStringLiteral("linkFirstLast"));
    m_firstLast->setGeometry(SR(12, 174, 396, 16));
    m_firstLast->setToolTip(tr("Fetch the beginning and the end of the file first, so audio and video can be previewed early."));
    connect(browse, &QPushButton::clicked, this, [this] {
        const QStringList files = QFileDialog::getOpenFileNames(this, tr("Open Torrent"), QString(), tr("Torrent files (*.torrent)"));
        for (const QString &f : files)
            m_edit->appendPlainText(f);
    });
    auto *in = new QLabel(tr("Save in:"), this);   // [ui-l]
    in->setGeometry(SR(12, 200, 50, 14));
    m_folder = new SaveFolderBox(settings, this);
    m_folder->setGeometry(SR(64, 197, 344, 21));
    int y = 228;
    if (settings && settings->b(keys::i2p::Enabled)) {   // [i2p-1] how the torrents among the links use I2P
        auto *t = new QLabel(tr("Torrents:"), this);
        t->setGeometry(SR(12, 227, 50, 14));
        m_i2p = new QComboBox(this);
        m_i2p->setObjectName(QStringLiteral("linkI2p"));
        m_i2p->setGeometry(SR(64, 224, 344, 21));
        m_i2p->addItems({tr("Normal (no I2P)"), tr("Also over I2P (hides nothing)"), tr("Only over I2P")});
        m_i2p->setCurrentIndex(int(i2pModeFrom(settings->s(keys::i2p::TorrentMode))));
        m_i2p->setToolTip(i2pTorrentTip());
        y = 254;
        browse->move(SP(12, y));
        setFixedSize(SS(420, 290));
    }
    okButton(this, 252, y);
    cancelButton(this, 333, y);
}

int AddLinkDialog::i2pMode() const
{
    return m_i2p ? m_i2p->currentIndex() : -1;
}

QString i2pTorrentTip()
{
    return QObject::tr("Only over I2P: your address is hidden from the other users of this torrent. Slower, sometimes much. "
                       "Nothing else is used for the file; without I2P it waits. Also over I2P: more sources, but your address "
                       "is seen as always. Searches and the other networks are not hidden, and your provider sees that you use I2P.");
}

void AddLinkDialog::setOrder(bool sequential, bool firstLast)
{
    m_seq->setChecked(sequential);
    m_firstLast->setChecked(firstLast);
}

bool AddLinkDialog::sequential() const
{
    return m_seq->isChecked();
}

bool AddLinkDialog::firstLast() const
{
    return m_firstLast->isChecked();
}

void AddLinkDialog::setText(const QString &t)
{
    m_edit->setPlainText(t);
}

QStringList AddLinkDialog::links() const
{
    QStringList out;
    for (const QString &l : m_edit->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts))
        if (!l.trimmed().isEmpty())
            out << l.trimmed();
    return out;
}

// ---------------------------------------------------------------------------- BundleFilesDialog

namespace {
// [ask-files] a file or folder of the tree; the Bytes column sorts by size (a folder: the size of its files)
constexpr int kSizeRole = Qt::UserRole + 1;
constexpr int kFolderRole = Qt::UserRole + 2;
constexpr int kPosRole = Qt::UserRole + 3;   // a file's place in m_files
class FileItem : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &o) const override
    {
        const int col = treeWidget() ? treeWidget()->sortColumn() : 0;
        if (col == 1)
            return data(0, kSizeRole).toLongLong() < o.data(0, kSizeRole).toLongLong();
        return QString::localeAwareCompare(text(0), o.text(0)) < 0;
    }
};

bool isPad(const BundleFile &f)
{
    return f.path.startsWith(QLatin1String(".pad/")) || f.path.contains(QLatin1String("/.pad/"));
}
} // namespace

BundleFilesDialog::BundleFilesDialog(const QString &bundleName, const QList<BundleFile> &files, const QList<int> &selected,
                                     QWidget *parent)
    : QDialog(parent), m_bundleName(bundleName)
{
    setObjectName(QStringLiteral("bundleFilesDialog"));
    setWindowTitle(tr("Select Files To Download"));
    setFixedSize(SS(560, 450));   // [ask-files] room for the folders, the filter and the setting
    m_intro = new QLabel(this);
    m_intro->setObjectName(QStringLiteral("bundleIntro"));
    m_intro->setWordWrap(true);
    m_intro->setGeometry(SR(12, 8, 536, 28));
    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("bundleFilter"));
    m_filter->setPlaceholderText(tr("Filter by name"));
    m_filter->setToolTip(tr("Show only the files whose name or folder contains this text; Select All and Select None act on the files shown."));
    m_filter->setClearButtonEnabled(true);
    m_filter->setGeometry(SR(12, 40, 260, 21));
    connect(m_filter, &QLineEdit::textChanged, this, &BundleFilesDialog::applyFilter);
    m_tree = new QTreeWidget(this);
    m_tree->setObjectName(QStringLiteral("bundleTree"));
    m_tree->setRootIsDecorated(false);
    m_tree->setUniformRowHeights(true);   // [ask-files] thousands of rows
    m_tree->setColumnCount(2);
    m_tree->setHeaderLabels({tr("File"), tr("Bytes")});
    m_tree->header()->resizeSection(0, S(420));
    m_tree->header()->setSectionsClickable(true);
    m_tree->header()->setSortIndicatorShown(false);
    m_tree->header()->setToolTip(tr("Click a column to sort by name or by size; a second click reverses the order."));
    m_tree->headerItem()->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    // [ask-files] sorted on a click only: the order of the torrent until then
    connect(m_tree->header(), &QHeaderView::sectionClicked, this, [this](int col) {
        QHeaderView *h = m_tree->header();
        // a second click on the same column reverses it; sizes start with the largest
        Qt::SortOrder order = col == 1 ? Qt::DescendingOrder : Qt::AscendingOrder;
        if (h->isSortIndicatorShown() && h->sortIndicatorSection() == col)
            order = h->sortIndicatorOrder() == Qt::AscendingOrder ? Qt::DescendingOrder : Qt::AscendingOrder;
        h->setSortIndicatorShown(true);
        h->setSortIndicator(col, order);
        m_tree->sortItems(col, order);
    });
    m_tree->setGeometry(SR(12, 66, 536, 262));
    connect(m_tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *it, int col) {
        if (m_building || col != 0 || it->data(0, kFolderRole).toBool())
            return;
        const int pos = it->data(0, kPosRole).isValid() ? it->data(0, kPosRole).toInt() : -1;
        if (pos < 0 || pos >= m_leaves.size() || m_leaves.at(pos) != it)
            return;
        const char now = it->checkState(0) == Qt::Checked ? 1 : 0;
        if (now == m_leafTicked[pos])
            return;
        m_leafTicked[pos] = now;
        m_tickedCount += now ? 1 : -1;
        (m_leafHere.value(pos) ? m_hereBytes : m_tickedBytes) += (now ? 1 : -1) * m_files.at(pos).size;
        updateTotal();
    });
    m_total = new QLabel(this);
    m_total->setObjectName(QStringLiteral("bundleTotal"));
    m_total->setGeometry(SR(12, 334, 536, 14));
    m_ask = new QCheckBox(tr("Ask this for every torrent of several files"), this);
    m_ask->setObjectName(QStringLiteral("bundleAskAlways"));
    m_ask->setToolTip(tr("On: a torrent of several files that you start fetches only its list of files first, and this window "
                         "shows it before anything is downloaded. Off: every file is downloaded at once (Settings, Downloads)."));
    m_ask->setGeometry(SR(12, 356, 536, 18));
    m_ask->hide();
    auto *all = new PushButton(tr("Select All"), this);
    all->setObjectName(QStringLiteral("bundleSelectAll"));
    all->setToolTip(tr("Tick every file of this download, so all of them are downloaded."));
    all->setGeometry(SR(12, 414, 75, 23));
    connect(all, &QPushButton::clicked, this, [this] { tickShown(true); });
    auto *none = new PushButton(tr("Select None"), this);
    none->setObjectName(QStringLiteral("bundleSelectNone"));
    none->setToolTip(tr("Untick every file, then tick only the ones you want."));
    none->setGeometry(SR(92, 414, 75, 23));
    connect(none, &QPushButton::clicked, this, [this] { tickShown(false); });
    // the line at y 380 stays free for the caller (addExtraLine)
    m_ok = okButton(this, 392, 414);
    m_ok->setObjectName(QStringLiteral("bundleOk"));
    cancelButton(this, 473, 414);
    setFiles(files, selected);
}

void BundleFilesDialog::setFiles(const QList<BundleFile> &files, const QList<int> &selected)
{
    m_building = true;
    m_tree->clear();
    m_leaves.clear();
    m_leafTicked.clear();
    m_leafHere.clear();
    m_files.clear();
    m_tickedCount = 0;
    m_tickedBytes = 0;
    m_hereBytes = 0;
    // BitTorrent pad files (".pad/...", made by some clients) are never shown
    for (const BundleFile &f : files)
        if (!isPad(f))
            m_files << f;
    // [ask-files] the folder every file is in (the torrent's own folder) is the bundle: not shown as a row
    QString common;
    if (!m_files.isEmpty()) {
        const qsizetype cut = m_files.first().path.indexOf(QLatin1Char('/'));
        common = cut > 0 ? m_files.first().path.left(cut + 1) : QString();
        for (const BundleFile &f : std::as_const(m_files))
            if (common.isEmpty() || !f.path.startsWith(common)) {
                common.clear();
                break;
            }
    }
    QHash<QString, QTreeWidgetItem *> folders;
    bool anyFolder = false;
    const auto folderFor = [&](const QString &dir) {
        QTreeWidgetItem *parent = nullptr;
        QString sofar;
        for (const QString &part : dir.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
            sofar += part + QLatin1Char('/');
            QTreeWidgetItem *&it = folders[sofar];
            if (!it) {
                it = parent ? new FileItem(parent) : new FileItem(m_tree);
                it->setText(0, part);
                it->setIcon(0, icon(IconId::Folder));
                it->setData(0, kFolderRole, true);
                it->setData(0, Qt::UserRole, -1);
                it->setFlags(it->flags() | Qt::ItemIsAutoTristate | Qt::ItemIsUserCheckable);
                it->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
                anyFolder = true;
            }
            parent = it;
        }
        return parent;
    };
    for (const BundleFile &f : std::as_const(m_files)) {
        const QString rel = common.isEmpty() ? f.path : f.path.mid(common.size());
        const qsizetype slash = rel.lastIndexOf(QLatin1Char('/'));
        QTreeWidgetItem *parent = slash > 0 ? folderFor(rel.left(slash)) : nullptr;
        auto *it = parent ? new FileItem(parent) : new FileItem(m_tree);
        it->setText(0, slash > 0 ? rel.mid(slash + 1) : rel);
        it->setToolTip(0, f.path);
        it->setText(1, fmt::size(f.size));
        it->setToolTip(1, fmt::exactBytes(f.size));
        it->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        it->setIcon(0, icon(IconId::File));
        it->setData(0, Qt::UserRole, f.index);
        it->setData(0, kSizeRole, f.size);
        it->setData(0, kPosRole, int(m_leaves.size()));
        const bool on = selected.isEmpty() || selected.contains(f.index);
        it->setCheckState(0, on ? Qt::Checked : Qt::Unchecked);
        m_leaves << it;
        m_leafTicked << char(on ? 1 : 0);
        m_leafHere << char(0);
        if (on) {
            ++m_tickedCount;
            m_tickedBytes += f.size;
        }
        for (QTreeWidgetItem *p = parent; p; p = p->parent())
            p->setData(0, kSizeRole, p->data(0, kSizeRole).toLongLong() + f.size);
    }
    for (QTreeWidgetItem *it : std::as_const(folders)) {
        const qint64 sz = it->data(0, kSizeRole).toLongLong();
        it->setText(1, fmt::size(sz));
        it->setToolTip(1, fmt::exactBytes(sz));
    }
    m_tree->setRootIsDecorated(anyFolder);
    if (anyFolder && m_files.size() <= 2000)
        m_tree->expandAll();   // a big torrent opens with its folders closed (quick, and a clearer overview)
    else if (anyFolder)
        for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
            m_tree->topLevelItem(i)->setExpanded(m_tree->topLevelItemCount() == 1);
    // [qa-1] no literal "(s)" (no translations are loaded)
    const QString count = tr("%n file(s)", nullptr, int(m_files.size()));
    m_intro->setText(tr("The bundle \"%1\" contains %2. Check the files you want to download:").arg(m_bundleName, count));
    m_building = false;
    if (m_filter && !m_filter->text().isEmpty())
        applyFilter(m_filter->text());
    updateTotal();
}

void BundleFilesDialog::tickShown(bool on)
{
    // [ask-files] the files the filter shows (every file without a filter); the counts follow each one
    for (QTreeWidgetItem *it : std::as_const(m_leaves))
        if (!it->isHidden())
            it->setCheckState(0, on ? Qt::Checked : Qt::Unchecked);
    updateTotal();
}

void BundleFilesDialog::applyFilter(const QString &textIn)
{
    const QString text = textIn.trimmed();
    QSet<QTreeWidgetItem *> shownFolders;
    for (int i = 0; i < m_leaves.size(); ++i) {
        QTreeWidgetItem *it = m_leaves.at(i);
        const bool show = text.isEmpty() || m_files.at(i).path.contains(text, Qt::CaseInsensitive);
        it->setHidden(!show);
        if (show)
            for (QTreeWidgetItem *p = it->parent(); p && !shownFolders.contains(p); p = p->parent())
                shownFolders.insert(p);
    }
    QList<QTreeWidgetItem *> stack;
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        stack << m_tree->topLevelItem(i);
    while (!stack.isEmpty()) {
        QTreeWidgetItem *it = stack.takeLast();
        if (!it->data(0, kFolderRole).toBool())
            continue;
        it->setHidden(!shownFolders.contains(it));
        if (!text.isEmpty() && shownFolders.contains(it))
            it->setExpanded(true);
        for (int c = 0; c < it->childCount(); ++c)
            stack << it->child(c);
    }
}

BundleFilesDialog::~BundleFilesDialog() = default;

void BundleFilesDialog::setTargetFolder(const QString &folder)
{
    if (folder.isEmpty())
        return;
    if (!m_free)
        m_free = std::make_unique<FreeSpace>();
    m_free->read(folder);
    // the reading comes back from its thread: the line shows it then
    auto *poll = new QTimer(this);
    poll->setInterval(50);
    connect(poll, &QTimer::timeout, this, [this, poll] {
        if (m_free && m_free->isReading())
            return;
        poll->deleteLater();
        updateTotal();
    });
    poll->start();
}

void BundleFilesDialog::showAskSetting(Settings *settings)
{
    if (!settings)
        return;
    m_ask->setChecked(settings->b(keys::transfers::AskTorrentFiles));
    m_ask->show();
    connect(m_ask, &QCheckBox::toggled, this, [settings](bool on) { settings->setValue(QString(keys::transfers::AskTorrentFiles), on); });
}

void BundleFilesDialog::updateTotal()
{
    // [bundle-1] no file ticked means nothing to download: OK waits (an empty choice would read as "every file")
    if (m_ok)
        m_ok->setEnabled(m_tickedCount > 0);
    const qint64 total = m_tickedBytes;
    QString text = tr("%1 of %n file(s) selected, %2", nullptr, int(m_files.size()))
                       .arg(QString::number(m_tickedCount), fmt::exactSizes() ? fmt::exactBytes(total) : fmt::size(total));
    if (m_hereBytes > 0)   // [ask-files] what is here is not downloaded again
        text += tr(" to download (%1 here already)").arg(fmt::size(m_hereBytes));
    // [ask-files] the free space of the disk it is saved to (the nearest folder that exists)
    bool tooBig = false;
    // (MX_FREE_SPACE_BYTES: the fixed number of the pictures and the fit detector, kit/free_space.cpp)
    const qint64 free = !m_free ? -1 : qEnvironmentVariableIsSet("MX_FREE_SPACE_BYTES") ? freeBytesOf(QString()) : m_free->bytes();
    if (free >= 0) {
        tooBig = total > free;
        text += tooBig ? tr("; only %1 free on the target disk").arg(fmt::size(free)) : tr("; %1 free on the target disk").arg(fmt::size(free));
    }
    m_total->setText(text);
    m_total->setProperty("tooBig", tooBig);
}

void BundleFilesDialog::renameFiles(const QList<BundleFile> &files)
{
    QHash<int, QString> pathOf;
    for (const BundleFile &f : files)
        pathOf.insert(f.index, f.path);
    for (int i = 0; i < m_leaves.size(); ++i) {
        const auto p = pathOf.constFind(m_files.at(i).index);
        if (p == pathOf.constEnd() || *p == m_files.at(i).path)
            continue;
        m_files[i].path = *p;
        m_leaves.at(i)->setToolTip(0, *p);
        // the row and its folders from the end of the path (the shown depth stays: the bundle's folder is not a row)
        const QStringList parts = p->split(QLatin1Char('/'), Qt::SkipEmptyParts);
        QTreeWidgetItem *it = m_leaves.at(i);
        for (qsizetype k = parts.size() - 1; it && k >= 0; --k, it = it->parent())
            if (it->text(0) != parts.at(k))
                it->setText(0, parts.at(k));
    }
}

void BundleFilesDialog::setFilesHere(const QList<int> &indexes)
{
    for (int i = 0; i < m_leaves.size(); ++i) {
        const char here = indexes.contains(m_files.at(i).index) ? 1 : 0;
        if (here == m_leafHere.value(i))
            continue;
        QTreeWidgetItem *it = m_leaves.at(i);
        m_building = true;
        if (here && it->checkState(0) != Qt::Checked)
            it->setCheckState(0, Qt::Checked);
        m_building = false;
        if (here && !m_leafTicked[i]) {   // ticked now (counted below as here)
            m_leafTicked[i] = 1;
            ++m_tickedCount;
            m_hereBytes += m_files.at(i).size;
        } else if (m_leafTicked[i]) {   // its ticked bytes move between the two sums
            (here ? m_tickedBytes : m_hereBytes) -= m_files.at(i).size;
            (here ? m_hereBytes : m_tickedBytes) += m_files.at(i).size;
        }
        m_leafHere[i] = here;
        it->setToolTip(0, here ? tr("%1 (here already, complete)").arg(m_files.at(i).path) : m_files.at(i).path);
        it->setToolTip(1, here ? tr("%1, here already").arg(fmt::exactBytes(m_files.at(i).size)) : fmt::exactBytes(m_files.at(i).size));
        QFont f = it->font(0);
        f.setItalic(here);
        it->setFont(0, f);
        it->setFont(1, f);
    }
    updateTotal();
}

void BundleFilesDialog::addExtraLine(QWidget *w)
{
    if (!w)
        return;
    w->setParent(this);
    w->setGeometry(SR(12, 380, 536, 18));
    w->show();
}

void BundleFilesDialog::showInList()
{
    auto *l = new QLabel(this);
    l->setObjectName(QStringLiteral("bundleInList"));
    //: Select Files, a line under the totals when the torrent opened is in the Transfers list already: the files ticked
    //: are those its download gets now; OK changes them, Cancel changes nothing
    l->setText(tr("This torrent is in the list already: your choice changes its download."));
    addExtraLine(l);
}

QList<int> BundleFilesDialog::selectedIndexes() const
{
    QList<int> out;
    for (int i = 0; i < m_leaves.size(); ++i)
        if (m_leaves.at(i)->checkState(0) == Qt::Checked)
            out << m_files.at(i).index;
    if (m_leaves.isEmpty() || out.isEmpty())
        return {-1};   // [ask-files] no list yet or nothing ticked: nothing (an empty list would read as every file)
    return out.size() == m_leaves.size() ? QList<int>() : out;
}

} // namespace mx::ui
