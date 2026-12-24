// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"
#include "ui/pages/shared_page.h"

#include <QtCore/QCoreApplication>
#include "mx/app_paths.h"
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QClipboard>
#include <QtGui/QDesktopServices>
#include <QtGui/QGuiApplication>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QScrollBar>

#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/publish_dialog.h"
#include "ui/dialogs/remove_dialogs.h"
#include "ui/dialogs/share_dialogs.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/tips.h"
#include "ui/kit/fit_layout.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/widgets.h"
#include "ui/kit/launcher.h"
#include "ui/kit/links.h"
#include "ui/kit/scale.h"
#include "ui/main_window.h"
#include "ui/models/roles.h"
#include "ui/models/shared_model.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/shared_delete.h"
#include "ui/pages/shared_nets.h"
#include "ui/pages/transfers_page.h"
#include "ui/dialogs/simple_dialogs.h"

namespace mx::ui {

namespace {
const QString kLastShareDir = QStringLiteral("ui/lastShareDir");
}

SharedPage::SharedPage(mx::Core *core, MainWindow *mw, QWidget *parent)
    : Page(QStringLiteral("shared"), tr("Shared Files"), core, mw, parent)
{
    struct B { IconId icon; const char *text; const char *name; };
    const B defs[] = {
        {IconId::ShareFolder, QT_TR_NOOP("Share Folder"), "sharedShareFolder"},
        {IconId::UnshareFolder, QT_TR_NOOP("Unshare Folder"), "sharedUnshareFolder"},
        {IconId::Refresh, QT_TR_NOOP("Refresh"), "sharedRefresh"},
        {IconId::SharedFileTypes, QT_TR_NOOP("Shared File Types"), "sharedFileTypes"},
        {IconId::ScanForMedia, QT_TR_NOOP("Scan For Media"), "sharedScanForMedia"},
    };
    for (const B &b : defs) {
        auto *btn = new ThinButton(b.icon, tr(b.text), this);
        btn->setObjectName(QString::fromLatin1(b.name));
        m_buttons << btn;
    }
    // [ui-g] what each button does
    m_buttons[0]->setToolTip(tr("Choose a folder whose files other users may download (with its sub folders; hold Shift on OK for "
                                "this folder only)"));
    m_buttons[1]->setToolTip(tr("Stop sharing one of the shared folders; the files stay on your disk"));
    m_buttons[2]->setToolTip(tr("Look for new, changed and removed files in the shared folders now"));
    m_buttons[3]->setToolTip(tr("Choose which kinds of files (audio, video, documents ...) of the shared folders are offered"));
    m_buttons[4]->setToolTip(tr("Share the usual media folders of this computer (Music, Videos, Pictures, Downloads) that are not "
                                "shared yet; you are asked first"));
    LibraryService *lib = core->library();
    connect(m_buttons[0], &QAbstractButton::clicked, this, &SharedPage::shareFolder);
    connect(m_buttons[1], &QAbstractButton::clicked, this, &SharedPage::showUnshareMenu);
    connect(m_buttons[2], &QAbstractButton::clicked, lib, &LibraryService::rescan);
    connect(m_buttons[3], &QAbstractButton::clicked, this, &SharedPage::showFileTypes);
    connect(m_buttons[4], &QAbstractButton::clicked, this, &SharedPage::scanForMedia);

    // [hash-1] only while files are being hashed, or hashing is paused
    m_pause = new ThinButton(QString(), this);
    m_pause->setObjectName(QStringLiteral("sharedPauseHashing"));
    m_pause->setCentered(true);
    m_pause->setVisible(false);
    connect(m_pause, &QAbstractButton::clicked, this, [this] {
        Settings *st = this->core()->settings();
        st->setValue(keys::library::HashPaused, !st->b(keys::library::HashPaused));
    });
    connect(core->settings(), &Settings::changed, this, [this](const QString &key, const QVariant &) {
        if (key == keys::library::HashPaused) updatePause();
    });

    m_model = new SharedFilesModel(this);
    m_proxy = new SharedProxy(this);
    m_proxy->setSourceModel(m_model);
    m_list = new MxListView(this);
    m_list->setFilterEnabled(true);   // [ui-e] Ctrl+F
    m_list->setObjectName(QStringLiteral("sharedList"));
    m_list->setTreeMode(true);
    // 3.53 layout (menu_shared_files_folder_353.png): [+] 5 px into the cell, no dotted connectors,
    // folder icon at +20, text 2 px after the icon
    m_list->setTreeGeometry(5, 20, false, 2);
    m_list->setRowHeight(17);   // 17-px pitch measured on menu_shared_files_folder_353.png
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setModel(m_proxy);
    // measured on web/shared_files_page_columns_353.png; [pubview] Published after them
    m_list->setDefaultColumnWidths({489, 122, 44, 48, 43, 230});
    // [pubview] the filter reads the columns of the file itself, never every file's networks
    m_list->setFilterColumns({shared::Path, shared::Size, shared::Bitrate, shared::Time, shared::Freq});
    m_list->setStateKey(core->settings(), QStringLiteral("shared"));
    // [pubview] the Published column: asked for the rows on the screen (the model keeps an answer a few seconds and
    // the page draws the column again every few seconds while it is shown); a folder's count redraws its row;
    // sorting by it first fetches every file's answer in steps
    m_model->setPublishSource([lib](const QString &path) { return lib->publishInfo(path); },
                              [lib](const QString &folder) { return lib->folderPublishInfo(folder); });
    connect(lib, &LibraryService::publishTotalsReady, m_model, &SharedFilesModel::folderTotalsReady);
    wireFolderNets();   // [net-611]
    m_publishTimer = new QTimer(this);
    m_publishTimer->setInterval(SharedFilesModel::kPublishFreshMs);
    connect(m_publishTimer, &QTimer::timeout, this, [this] {
        if (isVisible() && !m_list->isColumnHidden(shared::Published))
            m_list->viewport()->update();
    });
    m_publishTimer->start();
    connect(m_list->header(), &QHeaderView::sortIndicatorChanged, this, [this](int section, Qt::SortOrder) {
        if (section == shared::Published)
            sortByPublished();
    });
    connect(m_list, &MxListView::contextMenuAt, this, &SharedPage::showContextMenu);
    connect(m_list, &MxListView::rowActivated, this, &SharedPage::activate);
    connect(m_list, &MxListView::deleteRequested, this, [this] { deleteSelected(); });   // [ui-j] Del

    m_reloadTimer = new QTimer(this);
    m_reloadTimer->setSingleShot(true);
    m_reloadTimer->setInterval(300);
    connect(m_reloadTimer, &QTimer::timeout, this, &SharedPage::reload);
    connect(lib, &LibraryService::foldersChanged, this, &SharedPage::scheduleReload);
    connect(lib, &LibraryService::filesChanged, this, &SharedPage::scheduleReload);
    connect(lib, &LibraryService::scanProgress, this, [this](int done, int total, const QString &file) {
        const bool was = m_hashing;
        m_hashing = total > 0 && done < total;
        if (!m_hashing) {
            m_scan.clear();
            if (was) reloadSoon();   // final hashed state
            else scheduleReload();
        } else {
            // [iss-64] of the whole library: the place of the file being read among the shared files (done of them are
            // hashed), as the library's own status says it
            const int place = qMin(done + 1, total);
            m_scan = file.isEmpty() ? tr("Hashing %1 of %2").arg(place).arg(total)
                                    : tr("Hashing %1 of %2: %3").arg(place).arg(total).arg(QFileInfo(file).fileName());
            // [hash-1] "paused", "slower while downloads run"
            if (const QString note = this->core()->library()->hashingNote(); !note.isEmpty())
                m_scan += QStringLiteral(" (%1)").arg(coreText(note));
        }
        updatePause();
        emit statusChanged();
    });
    updatePause();
    reload();
}

void SharedPage::updatePause()
{
    const bool paused = core()->settings()->b(keys::library::HashPaused);
    m_pause->setText(paused ? tr("Resume Hashing") : tr("Pause Hashing"));
    m_pause->setToolTip(paused ? tr("Go on reading the new shared files for their hashes (other users find a file by them)")
                               : tr("Stop reading the new shared files for their hashes until you resume it. Files that are hashed "
                                    "already stay shared, finished downloads are still hashed at once."));
    const bool show = paused || m_hashing;
    if (m_pause->isHidden() == show) {
        m_pause->setVisible(show);
        placeButtons();
    }
}

void SharedPage::scheduleReload()
{
    // [hash-1] hashing changes the list all the time: nobody sees it on another page or in the tray
    if (!isVisible()) {
        m_stale = true;
        return;
    }
    if (!m_reloadTimer->isActive())
        m_reloadTimer->start();
}

void SharedPage::reloadSoon()
{
    if (isVisible())
        m_reloadTimer->start(300);
    else
        m_stale = true;
}

void SharedPage::showEvent(QShowEvent *e)
{
    Page::showEvent(e);
    if (m_stale)
        reload();
}

void SharedPage::reload()
{
    QElapsedTimer clock;
    clock.start();
    m_stale = false;
    // keep expanded folders, selection and scroll position across the rebuild
    QSet<QString> expanded;
    for (int r = 0; r < m_proxy->rowCount(); ++r) {
        const QModelIndex vi = m_proxy->index(r, 0);
        if (m_list->isExpanded(vi))
            expanded.insert(vi.data(IdRole).toString());
    }
    QStringList selected;
    for (const QModelIndex &s : m_list->selectedSourceRows())
        selected << s.data(IdRole).toString();
    const QString current = m_list->currentSourceIndex().data(IdRole).toString();
    const int scroll = m_list->verticalScrollBar()->value();

    LibraryService *lib = core()->library();
    m_model->setContent(lib->folders(), lib->files());
    if (m_list->header()->sortIndicatorSection() >= 0)
        m_proxy->sort(m_list->header()->sortIndicatorSection(), m_list->header()->sortIndicatorOrder());
    if (m_list->header()->sortIndicatorSection() == shared::Published)
        sortByPublished();   // [pubview] the new files' answers first, in steps

    for (const QString &k : std::as_const(expanded)) {
        const QModelIndex vi = m_list->mapFromSource(m_model->folderIndex(k));
        if (vi.isValid())
            m_list->expand(vi);
    }
    QItemSelectionModel *sm = m_list->selectionModel();
    for (const QString &id : std::as_const(selected)) {
        QModelIndex si = m_model->folderIndex(id);
        if (!si.isValid())
            si = m_model->fileIndex(id);
        const QModelIndex vi = m_list->mapFromSource(si);
        if (vi.isValid())
            sm->select(vi, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }
    if (!current.isEmpty()) {
        QModelIndex si = m_model->folderIndex(current);
        if (!si.isValid())
            si = m_model->fileIndex(current);
        const QModelIndex vi = m_list->mapFromSource(si);
        if (vi.isValid())
            sm->setCurrentIndex(vi, QItemSelectionModel::NoUpdate);
    }
    m_list->verticalScrollBar()->setValue(scroll);
    if (lib->isScanning() && m_scan.isEmpty())
        m_scan = lib->scanStatus();
    else if (!lib->isScanning() && m_scan == lib->scanStatus())
        m_scan.clear();
    // [hash-1] a list of 100 000 files takes half a second: the next one waits ten times as long
    m_reloadTimer->setInterval(int(qBound(qint64(300), clock.elapsed() * 10, qint64(30000))));
    emit statusChanged();
}

QStringList SharedPage::statusFields() const
{
    const int n = m_model->fileCount();
    const qint64 megs = m_model->totalBytes() / (1024 * 1024);
    QStringList f;
    // [ui-e] "74 files shared (3.20 GB)"; classic with exact byte counts: "(3 277 megs)"
    const QString amount = fmt::exactSizes() ? tr("%1 megs").arg(fmt::number(megs)) : fmt::size(m_model->totalBytes());
    f << tr("%n file(s) shared (%1)", nullptr, n).arg(amount);
    if (!m_scan.isEmpty())
        f << coreText(m_scan);   // [lang-1] the library's English status (its own texts are tr() already)
    else if (n > 0 && m_model->hashedCount() < n)
        f << tr("%1 of %n file(s) hashed", nullptr, n).arg(QString::number(m_model->hashedCount()));
    return f;
}

// [pubview] every file's answer is fetched in steps (the model), then the rows are sorted by what is cached
void SharedPage::sortByPublished()
{
    m_model->prepareSort([this] {
        if (m_list->header()->sortIndicatorSection() == shared::Published)
            m_proxy->sort(shared::Published, m_list->header()->sortIndicatorOrder());
    });
}

void SharedPage::showPublished(const QString &path, bool folder)
{
    QStringList files;
    if (folder) {   // the folder's files and those of its sub folders, from the model (no pass over the library)
        const QString key = shared::dirKey(path);
        const QString prefix = key.endsWith(QLatin1Char('/')) ? key : key + QLatin1Char('/');
        for (int r = 0; r < m_model->rowCount(); ++r) {
            const QString k = m_model->folderKey(m_model->index(r, 0));
            if (k == key || k.startsWith(prefix))
                files << m_model->filesInFolder(k);
        }
    }
    auto *dlg = new PublishDialog(core()->library(), path, folder, files, this);
    dlg->show();
}

void SharedPage::saveState()
{
    m_list->saveState();
}

void SharedPage::shareFolder()
{
    Settings *st = core()->settings();
    QString start = st->s(kLastShareDir);
    if (start.isEmpty())
        start = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    auto *dlg = new ShareFolderDialog(start, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &QDialog::accepted, this, [this, dlg] {
        const QString path = QDir::toNativeSeparators(dlg->folder());
        core()->settings()->setValue(kLastShareDir, dlg->folder());
        core()->library()->addFolder(path, dlg->recursive());
    });
    dlg->open();
}

// [net-611] networks switched off for folders (shared_nets.h): the Path column's marks, kept current with the choices
// and with the networks that are on; the notice when a folder with choices is gone
void SharedPage::wireFolderNets()
{
    struct Marks {
        FolderNets nets;
        quint32 bits = 0;
    };
    auto marks = std::make_shared<Marks>();
    auto refresh = [this, marks] {
        Marks now;
        now.nets = core()->library()->folderNets();
        for (Net n : SharedNets::shown(core(), now.nets))
            now.bits |= FolderNets::bit(n);
        if (now.nets == marks->nets && now.bits == marks->bits)
            return;
        *marks = now;
        m_model->netMarksChanged();
    };
    m_model->setNetMarks([marks](const QString &key, const QString &shown) { return SharedNets::pathText(marks->nets, marks->bits, key, shown); },
                         [marks](const QString &key) { return SharedNets::tipLines(marks->nets, marks->bits, key); });
    refresh();
    LibraryService *lib = core()->library();
    connect(lib, &LibraryService::folderNetsChanged, this, refresh);
    connect(core()->network(), &NetworkService::networkChanged, this, refresh);
    connect(lib, &LibraryService::folderNetsForgotten, this, [this](const QString &f) { mainWindow()->showNotice(SharedNets::forgottenNotice(f)); });
}

void SharedPage::showUnshareMenu()
{
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("unshareMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const QList<SharedFolder> folders = core()->library()->folders();
    for (const SharedFolder &f : folders) {
        const QString key = shared::dirKey(f.path);
        QString label = shared::displayDir(key);
        if (!f.recursive)
            label += tr("  (no sub folders)");
        menu->addAction(literalMenuText(label), this, [this, key] {
            if (SharedNets::confirmLeaving(this, core()->library(), {key}))   // [net-611]
                unshareFolderKey(key);
        });
    }
    if (folders.isEmpty())
        menu->addAction(tr("(no shared folders)"))->setEnabled(false);
    tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
    menu->popup(m_buttons[1]->mapToGlobal(QPoint(0, m_buttons[1]->height())));
}

void SharedPage::unshareFolderKey(const QString &key)
{
    reloadSoon();
    LibraryService *lib = core()->library();
    for (const SharedFolder &f : lib->folders())
        if (shared::dirKey(f.path) == key) {
            lib->removeFolder(f.path);
            return;
        }
    // a sub folder of a shared root: exclude the folder (persisted by the service)
    lib->excludeFolder(key, true);
}

void SharedPage::showFileTypes()
{
    auto *dlg = new SharedFileTypesDialog(core()->library(), core()->settings(), this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->open();
}

void SharedPage::scanForMedia()
{
    // NG meaning: share the standard media folders the core suggests (Music / Videos / Pictures /
    // Downloads that exist) and that are not shared yet
    QStringList candidates;
    for (const QString &p : core()->library()->suggestMediaFolders()) {
        if (p.isEmpty() || !QFileInfo(p).isDir() || QDir(p) == QDir::home())
            continue;
        const QString k = shared::dirKey(p);
        if (m_model->rootOf(k).isEmpty() && !candidates.contains(p))
            candidates << p;
    }
    if (candidates.isEmpty()) {
        QMessageBox::information(this, tr("Scan For Media"), tr("All your media folders are already shared."));
        return;
    }
    QStringList shown;
    for (const QString &c : std::as_const(candidates))
        shown << QDir::toNativeSeparators(c);
    if (QMessageBox::question(this, tr("Scan For Media"),
                              tr("Share these media folders (including sub folders)?\n\n%1").arg(shown.join(QLatin1Char('\n'))),
                              QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
        return;
    for (const QString &c : std::as_const(shown))
        core()->library()->addFolder(c, true);
}

void SharedPage::activate(const QModelIndex &vi)
{
    const QModelIndex si = m_list->mapToSource(vi);
    if (m_model->isFolderRow(si)) {
        const QModelIndex first = vi.sibling(vi.row(), 0);
        m_list->setExpanded(first, !m_list->isExpanded(first));
        return;
    }
    if (const SharedFile *f = m_model->fileAt(si))
        QDesktopServices::openUrl(QUrl::fromLocalFile(f->path));
}

void SharedPage::showContextMenu(const QModelIndex &vi, const QPoint &globalPos)
{
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("sharedMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const QModelIndex si = m_list->mapToSource(vi);
    if (!si.isValid()) {
        selmenu::notRows(menu->addAction(tr("Share Folder..."), this, &SharedPage::shareFolder));
        selmenu::notRows(menu->addAction(tr("Refresh"), core()->library(), &LibraryService::rescan));
        tips::explainMenu(menu);
        menu->popup(globalPos);
        return;
    }
    // [iss-3] the rows every entry acts on: the selection when the clicked row is part of it (folders by
    // their folder, files by their path), else the clicked row
    QStringList folders, files, all;
    const bool inSel = m_list->selectionModel()->isSelected(vi.sibling(vi.row(), 0));
    const QModelIndexList rows = inSel ? m_list->selectedSourceRows() : QModelIndexList{si.sibling(si.row(), 0)};
    for (const QModelIndex &s : rows) {
        if (m_model->isFolderRow(s))
            folders << m_model->folderKey(s);
        else if (const SharedFile *sf = m_model->fileAt(s))
            files << sf->path;
    }
    all = folders + files;
    const int n = int(all.size());
    auto unshareAll = [this, folders, files] {
        if (!SharedNets::confirmLeaving(this, core()->library(), folders))   // [net-611]
            return;
        for (const QString &p : files)
            core()->library()->unshareFile(p);
        for (const QString &k : folders)
            unshareFolderKey(k);
        reloadSoon();
    };
    if (m_model->isFolderRow(si)) {
        const QModelIndex first = vi.sibling(vi.row(), 0);
        const bool exp = m_list->isExpanded(first);
        const QString key = m_model->folderKey(si);
        QAction *e = menu->addAction(exp ? tr("Collapse") : tr("Expand"), this, [this, first, exp] { m_list->setExpanded(first, !exp); });
        e->setEnabled(m_model->hasChildren(si));
        selmenu::oneRow(e, n);
        if (n == 1)
            menu->setDefaultAction(e);
        menu->addSeparator();
        selmenu::oneRow(menu->addAction(tr("Open Folder"), this, [this, key] { launch(false, key); }), n);
        // [pubview] the networks this folder's files are published on
        QAction *where = menu->addAction(PublishDialog::tr("Where Is This Shared?"), this, [this, key] { showPublished(key, true); });
        where->setObjectName(QStringLiteral("actWhereShared"));
        //: Shared Files, context menu of a folder: the tool tip of "Where Is This Shared?"
        where->setToolTip(tr("Show per network how many files of this folder other users can find there, and which ones not and why"));
        selmenu::oneRow(where, n);
        SharedNets::addMenu(menu, core(), folders, [this](const QString &t) { mainWindow()->showNotice(t); });   // [net-611]
        addOtherTorrentFiles(menu, key, n);   // [after-files]
        menu->addSeparator();
        selmenu::targets(menu->addAction(n > 1 ? tr("Un-share %n Items", nullptr, n) : tr("Un-share Folder"), this, unshareAll), all);
        // [ui-j] the folder (or the selection it belongs to) from the disk
        QAction *del = menu->addAction(n > 1 ? tr("Delete %n Items...", nullptr, n) : tr("Delete Folder..."), this, [this, all] { deleteSelected(all); });
        del->setObjectName(QStringLiteral("actDeleteFolder"));
        selmenu::targets(del, all);
        del->setToolTip(tr("Delete the files of this folder that the list shows from the disk, permanently, and the folder when "
                           "it is empty then; it also leaves the share. You are asked first."));   // [del-611]
    } else if (const SharedFile *f = m_model->fileAt(si)) {
        const SharedFile file = *f;
        // [ui-e] Open File / Open Containing Folder (the file selected in the file manager)
        QAction *open = menu->addAction(tr("Open File"), this, [this, file] { launch(true, file.path); });
        open->setObjectName(QStringLiteral("actOpenFile"));
        selmenu::oneRow(open, n);
        if (n == 1)
            menu->setDefaultAction(open);
        QAction *show = menu->addAction(tr("Open Containing Folder"), this, [this, file] { launch(false, file.path); });
        show->setObjectName(QStringLiteral("actShowInFolder"));
        selmenu::oneRow(show, n);
        // [pubview] the networks this file is published on, in words
        QAction *where = menu->addAction(PublishDialog::tr("Where Is This Shared?"), this, [this, file] { showPublished(file.path, false); });
        where->setObjectName(QStringLiteral("actWhereShared"));
        //: Shared Files, context menu of a file: the tool tip of "Where Is This Shared?"
        where->setToolTip(tr("Show per network whether other users can find this file there, since when, and why not"));
        selmenu::oneRow(where, n);
        addOtherTorrentFiles(menu, file.path, n);   // [after-files]
        menu->addSeparator();
        // [iss-3] the links and names of every selected file, one per line
        QStringList magnets, ed2ks, ed3ks, names, magnetKeys, ed2kKeys, ed3kKeys, seeds, seedKeys;
        for (const QModelIndex &s : rows)
            if (const SharedFile *sf = m_model->fileAt(s)) {
                names << sf->name;
                if (const QByteArray bt = core()->transfers()->librarySeedOf(sf->path); bt.size() == 20) {   // [iss-47] round 3
                    FileHashes h;
                    h.btih = bt;
                    seeds << magnetLink(sf->name, sf->size, h);
                    seedKeys << sf->path;
                }
                if (const QString m = magnetLink(sf->name, sf->size, sf->hashes); !m.isEmpty()) {   // [ed3k-1] ui/kit/links.h
                    magnets << m;
                    magnetKeys << sf->path;
                }
                if (!sf->hashes.ed2k.isEmpty()) {
                    ed2ks << ed2kLink(sf->name, sf->size, sf->hashes);
                    ed2kKeys << sf->path;
                }
                if (const QString e = ed3kLink(sf->name, sf->size, sf->hashes); !e.isEmpty()) {   // [ed3k-1]
                    ed3ks << e;
                    ed3kKeys << sf->path;
                }
            }
        auto copy = [](const QStringList &lines) { QGuiApplication::clipboard()->setText(lines.join(QLatin1Char('\n'))); };
        QAction *cm = menu->addAction(tr("Copy Magnet Link"), this, [copy, magnets] { copy(magnets); });
        cm->setEnabled(!magnets.isEmpty());
        selmenu::targets(cm, magnetKeys);
        if (core()->settings()->b(keys::ed3k::Enabled)) {   // [ed3k-1] only while ed3k is on
            QAction *c3 = menu->addAction(tr("Copy ed3k Link"), this, [copy, ed3ks] { copy(ed3ks); });
            c3->setEnabled(!ed3ks.isEmpty());
            selmenu::targets(c3, ed3kKeys);
        }
        // [iss-47] round 3: the torrent the file is seeded as; only while shared files are seeded as torrents (as the
        // ed3k link only while ed3k is on), and for a file whose torrent runs (not paused, not before it is made)
        if (core()->settings()->b(keys::bt::SeedLibrary)) {
            //: [iss-47] round 3, menu entry of Shared Files beside "Copy Magnet Link": the magnet link (BitTorrent info-hash)
            //: of the torrent this program seeds the file as. Keep "Magnet" as in "Copy Magnet Link"
            QAction *ct = menu->addAction(tr("Copy Torrent Magnet Link"), this, [copy, seeds] { copy(seeds); });
            ct->setEnabled(!seeds.isEmpty());
            selmenu::targets(ct, seedKeys);
        }
        QAction *ce = menu->addAction(tr("Copy ed2k Link"), this, [copy, ed2ks] { copy(ed2ks); });
        ce->setEnabled(!ed2ks.isEmpty());
        selmenu::targets(ce, ed2kKeys);
        selmenu::targets(menu->addAction(tr("Copy Name"), this, [copy, names] { copy(names); }), files);
        menu->addSeparator();
        selmenu::targets(menu->addAction(n > 1 ? (folders.isEmpty() ? tr("Un-share %n Files", nullptr, n) : tr("Un-share %n Items", nullptr, n))
                                               : tr("Un-share File"),
                                         this, unshareAll),
                         all);
        // [ui-j] the file (or the selection) from the disk
        QAction *del = menu->addAction(n > 1 ? tr("Delete %n Items...", nullptr, n) : tr("Delete File..."), this, [this, all] { deleteSelected(all); });
        del->setObjectName(QStringLiteral("actDeleteFile"));
        selmenu::targets(del, all);
        del->setToolTip(tr("Delete the file from the disk, permanently; it also leaves the share. You are asked first."));   // [del-611]
    }
    tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
    menu->popup(globalPos);
}

std::function<void(const QString &, const QString &)> SharedPage::s_messageHook;
std::function<bool(BundleFilesDialog *)> SharedPage::s_filesHook;

// [after-files] a file or folder that came from a torrent of several files (its row in Transfers, or the stored record of
// a row that was cleared): the window of the torrent's files, the ones here marked; more of them are downloaded into the
// same folder, what is here is not fetched again
void SharedPage::addOtherTorrentFiles(QMenu *menu, const QString &path, int n)
{
    const TorrentOrigin o = core()->transfers()->torrentOfPath(path);
    if (!o.found) return;
    QAction *more = menu->addAction(tr("Other Files Of This Torrent..."), this, [this, o] { otherTorrentFiles(o); });
    more->setObjectName(QStringLiteral("actOtherTorrentFiles"));
    //: Shared Files, context menu of a file or folder that came from a torrent of several files
    more->setToolTip(tr("Show the files of the torrent this came from: the ones that are here are ticked and marked; tick more "
                        "to download them into the same folder"));
    selmenu::oneRow(more, n);
}

void SharedPage::otherTorrentFiles(const TorrentOrigin &o)
{
    if (!o.rowId.isEmpty()) {   // its row is in Transfers: the same window as Select Files... there
        const TransferInfo t = core()->transfers()->transfer(o.rowId);
        if (!t.id.isEmpty() && t.isBundle) {
            TransfersPage::selectFilesOf(this, core(), t);
            return;
        }
    }
    if (o.files.isEmpty()) return;   // never stored without its files
    // the row was cleared: the stored list; here = the files of it the library lists (complete, not withheld)
    QSet<QString> listed;
    for (const SharedFile &f : core()->library()->files(o.saveDir)) listed.insert(QDir::cleanPath(f.path));
    QList<int> here;
    for (const BundleFile &b : o.files)
        if (listed.contains(QDir::cleanPath(QDir(o.saveDir).filePath(b.path)))) here << b.index;
    BundleFilesDialog dlg(o.name, o.files, here.isEmpty() ? QList<int>{-1} : here, this);
    dlg.setFilesHere(here);
    if (s_filesHook ? !s_filesHook(&dlg) : dlg.exec() != QDialog::Accepted) return;
    QList<int> want = dlg.selectedIndexes();
    QList<int> sortedHere = here;
    std::sort(sortedHere.begin(), sortedHere.end());
    std::sort(want.begin(), want.end());
    if (!want.isEmpty() && want == sortedHere) return;   // nothing new ticked
    DownloadRequest r;
    r.name = o.name;
    r.hashes.btih = o.btih;
    r.uri = o.link;
    SearchSource s;
    s.net = Net::BitTorrent;
    s.uri = o.link;
    r.sources << s;
    r.saveDir = o.saveDir;
    r.wantedFiles = want;
    // [ask-612] its files the library lists (shown as here in its list) are taken up, checked and used; any other file
    // of its names in the folder (the user's) is asked about, as at any start of the window
    r.ifExists = int(IfExists::Ask);
    r.mineFiles = here;
    for (const BundleFile &b : o.files)
        if (want.isEmpty() || want.contains(b.index)) r.size += b.size;
    core()->transfers()->download(r);
}

void SharedPage::message(const QString &title, const QString &text)
{
    if (s_messageHook) {
        s_messageHook(title, text);
        return;
    }
    QMessageBox box(QMessageBox::Warning, title, text, QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("sharedDeleteProblem"));
    box.exec();
}

void SharedPage::deleteSelected(const QStringList &only)
{
    // the rows: a folder row is its folder, a file row its file
    QList<shdel::Item> items;
    if (!only.isEmpty()) {
        for (const QString &p : only)
            items << shdel::Item{p, QFileInfo(p).isDir()};
    } else {
        for (const QModelIndex &s : m_list->selectedSourceRows()) {
            if (m_model->isFolderRow(s))
                items << shdel::Item{m_model->folderKey(s), true};
            else if (const SharedFile *f = m_model->fileAt(s))
                items << shdel::Item{f->path, false};
        }
    }
    if (items.isEmpty())
        return;
    // [del-611] a folder: only the files the list shows in it and below it go (not what the filter leaves out)
    for (shdel::Item &it : items) {
        if (!it.folder)
            continue;
        const QString base = QDir::cleanPath(QDir::fromNativeSeparators(it.path));
        for (int row = 0; row < m_model->rowCount(); ++row) {
            const QModelIndex fi = m_model->index(row, 0);
            const QString key = QDir::cleanPath(QDir::fromNativeSeparators(m_model->folderKey(fi)));
            if (key != base && !key.startsWith(base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/')))
                continue;
            for (const QString &f : m_model->filesInFolder(m_model->folderKey(fi))) {
                const QModelIndex view = m_list->mapFromSource(m_model->fileIndex(f));
                if (view.isValid() && !m_list->isFilteredOut(view))
                    it.shown << f;
            }
        }
    }
    // what must never go, from the core
    shdel::Context ctx;
    LibraryService *lib = core()->library();
    TransferService *ts = core()->transfers();
    for (const SharedFolder &f : lib->folders())
        ctx.roots << f.path;
    ctx.incoming = ts->incomingDir();
    ctx.incomplete = ts->incompleteDir();
    ctx.profile = core()->profileDir();
    ctx.program = mx::paths::programDir();   // [mac-1] the app bundle on macOS
    for (const TransferInfo &t : ts->downloads()) {
        const bool seeding = t.state == TransferState::Seeding;
        if (transfers::isFinished(t) && !seeding)
            continue;
        if (!t.savePath.isEmpty())
            ctx.busy << shdel::Busy{t.savePath, t.name, -1, QString(), false};
        for (const QString &p : ts->diskInfo(t.id).paths)
            ctx.busy << shdel::Busy{p, t.name, -1, QString(), false};
    }
    for (const TransferInfo &u : ts->uploads()) {
        const bool active = u.state == TransferState::Transferring || u.state == TransferState::Connecting;
        if (!active)
            continue;
        shdel::Busy b{u.savePath, u.savePath.isEmpty() ? u.name : QFileInfo(u.savePath).fileName(), u.size, u.peer.name, true};
        ctx.busy << b;
    }
    const shdel::Plan plan = shdel::plan(items, ctx);
    if (!plan.refusal.isEmpty()) {
        message(tr("Cannot Delete"), plan.refusal);
        return;
    }
    if (plan.paths.isEmpty())
        return;
    DeleteFilesDialog dlg(shdel::texts(items, plan), this);
    if (!dlg.ask())
        return;
    // [del-611] for good, file by file, each only as it was; then the folders that are empty
    if (plan.linked > 0)
        qInfo() << "Delete Folder: linked folders below the chosen folders, not entered and left as they are:" << plan.linked;
    const shdel::Outcome r = shdel::run(plan);
    // the library, the page and what others browse: at once
    const QStringList gone = r.deleted;
    if (!gone.isEmpty())
        lib->forgetPaths(gone + r.removedDirs);
    for (const QString &root : plan.roots)   // the user asked for the share to go with it (what stays is not shared)
        lib->removeFolder(QDir::toNativeSeparators(root));
    reload();
    if (!r.failed.isEmpty()) {
        QStringList shown;
        for (const QString &f : r.failed)
            shown << QDir::toNativeSeparators(f);
        message(tr("Delete"), tr("These could not be deleted and are still on the disk:\n\n%1\n\n%2").arg(shown.join(QLatin1Char('\n')), coreText(r.errors.value(0))));   // [lang-1]
        return;
    }
    const QString what = gone.size() == 1 ? QStringLiteral("\"%1\"").arg(QFileInfo(gone.first()).fileName()) : tr("%n files", nullptr, int(gone.size()));
    QString notice = gone.isEmpty() ? tr("Nothing was deleted.") : tr("Deleted %1 for good.").arg(what);
    // [del-611] what stays: changed since the question, or not shown by the list
    if (r.changed > 0)
        notice += QLatin1Char(' ') + tr("%n file(s) changed after the question and were not deleted.", nullptr, r.changed);
    if (plan.others > 0)
        notice += QLatin1Char(' ') + tr("%n other file(s) that the list did not show stay on the disk.", nullptr, plan.others);
    mainWindow()->showNotice(notice);
}

bool SharedPage::scriptCommand(const QString &verb, const QStringList &args, QString *error)
{
    // share-folder <path> [norecurse] | unshare-folder <path> | rescan
    if (verb == QLatin1String("share-folder")) {
        QStringList a = args;
        bool rec = true;
        if (!a.isEmpty() && a.last() == QLatin1String("norecurse")) {
            rec = false;
            a.removeLast();
        }
        if (a.isEmpty()) {
            *error = QStringLiteral("usage: share-folder <path> [norecurse]");
            return true;
        }
        core()->library()->addFolder(a.join(QLatin1Char(' ')), rec);
        return true;
    }
    if (verb == QLatin1String("unshare-folder")) {
        unshareFolderKey(shared::dirKey(args.join(QLatin1Char(' '))));
        return true;
    }
    if (verb == QLatin1String("rescan")) {
        core()->library()->rescan();
        return true;
    }
    return false;
}

void SharedPage::launch(bool open, const QString &path)
{
    QString why;
    const bool ok = open ? launcher::openFile(this, core()->settings(), path, &why) : launcher::showInFolder(path, &why);
    if (!ok && !why.isEmpty())
        mainWindow()->showNotice(why);
}

void SharedPage::resizeEvent(QResizeEvent *)
{
    placeButtons();
    m_list->setGeometry(0, S(29), width(), qMax(0, height() - S(29)));
}

void SharedPage::placeButtons()
{
    // measured on web/shared_files_page_columns_353.png: row C at page y 5, list frame from y 29
    static const int xs[] = {2, 139, 277, 414, 551};
    static const int ws[] = {133, 134, 133, 133, 133};
    // [hash-1] Pause Hashing: right of the band where there is room, else the six share it
    const bool six = !m_pause->isHidden() && width() < S(689 + 112);
    for (int i = 0; i < m_buttons.size(); ++i)
        m_buttons[i]->setGeometry(six ? SR(2 + i * 114, 5, 110, 21) : SR(xs[i], 5, ws[i], 21));
    m_pause->setGeometry(six ? SR(572, 5, 112, 21) : SR(689, 5, 110, 21));
    // [lang-2a] a translation on the full band: a button at least as wide as its text, the next one after it
    // its icon, the text and the frame (ThinButton paints them; kit/fit_check.cpp measures them so)
    const auto need = [](ThinButton *b) {
        return S(2) + (b->hasIcon() ? S(19) : 0) + QFontMetrics(b->font()).horizontalAdvance(b->text()) + uiLine() + S(4); };
    bool tight = false;
    for (ThinButton *b : std::as_const(m_buttons))
        tight = tight || need(b) > b->width();
    if (fit::autoFit() && !six && tight) {
        int x = S(2);
        for (ThinButton *b : std::as_const(m_buttons)) {
            b->setGeometry(x, b->y(), qMax(b->width(), need(b)), b->height());
            x = b->geometry().right() + 1 + S(4);
        }
        m_pause->move(qMax(m_pause->x(), x), m_pause->y());
    }
}

} // namespace mx::ui
