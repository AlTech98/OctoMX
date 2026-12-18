// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: the Transfers page (UI_SPEC §3.6 + §8.7): download buttons (2 centred rows),
// download list (file rows + source children), the inline "<n> downloads from ..." line, a
// splitter, the upload buttons and the upload list. Every button and context-menu entry goes to
// mx::TransferService. Links can be pasted (Ctrl+V on the list, "Paste Link..."), opened
// (Load Incomplete / Open Torrent File...) or dropped onto the window.
#pragma once

#include <functional>

#include <QtCore/QModelIndex>

#include "mx/types.h"
#include "ui/pages/page.h"
#include "ui/dialogs/remove_dialogs.h"   // [del-611] RemoveItem

class QLabel;
class QMenu;
class QSplitter;
class QTimer;

namespace mx::ui {

class MenuButton;
class MxListView;
class PushButton;
class TransferModel;
class StaticText;
class FilterRow;
class LoadIncompleteDialog;
class AddLinkDialog;
class BundleFilesDialog;

class TransfersPage : public Page {
    Q_OBJECT
public:
    TransfersPage(mx::Core *core, MainWindow *mw, QWidget *parent = nullptr);
    QStringList statusFields() const override;
    void saveState() override;
    bool scriptCommand(const QString &verb, const QStringList &args, QString *error) override;   // [ver-1]

    MxListView *downloadList() const { return m_down; }
    MxListView *uploadList() const { return m_up; }
    FilterRow *filterRow() const { return m_filter; }   // [iss-5] the filter of both lists (issue #30)
    TransferModel *downloadModel() const { return m_downModel; }
    TransferModel *uploadModel() const { return m_upModel; }
    void showDownloadMenu(const QModelIndex &viewIndex, const QPoint &globalPos);
    void showUploadMenu(const QModelIndex &viewIndex, const QPoint &globalPos);
    void pasteLinks();
    void openTorrentFile();
    void openTorrentFileTo(const QString &folder);   // [ui-l]
    void loadIncomplete();                     // "Load Incomplete": resume an incomplete file on disk
    void clearComplete();                      // [clear-612] "Clear Complete": asks first when finished downloads leave the list
    // tests: answer Yes/No questions, the folder chooser and the Load Incomplete dialog
    static std::function<int(const QString &title, const QString &text)> s_askHook;
    static std::function<QString(QWidget *, const QString &dir)> s_dirHook;
    static QString s_dirTitle;   // [iss-3] the title of the last folder chooser ("... of 3 Downloads")
    // [ui-e] replaces the message box of an open / show-in-folder that failed (tests)
    static std::function<void(const QString &why)> s_messageHook;
    // [del-611] tests: the state of a download right before its delete (default: the core's)
    static std::function<mx::TransferInfo(const QString &id)> s_stateNowHook;
    static std::function<bool(LoadIncompleteDialog *)> s_loadIncompleteHook;
    static std::function<bool(AddLinkDialog *)> s_addLinkHook;   // [dl-1] tests: fill + accept the Add Link dialog
    static std::function<QStringList()> s_torrentFilesHook;      // [iss-10] tests: the files the .torrent chooser picks
    // [bundle-1] "Other Files Of This Torrent..." of a download of one file of a torrent of several files: the window
    // Select Files for that torrent, the files it wants ticked; OK makes the download want the ticked files (it becomes
    // the torrent's row; a finished one downloads the new files)
    void selectOtherFiles(const mx::TransferInfo &t);
    // [parent-files] "Other Files Of This Torrent..." on a download (or one of its source rows) that comes from a torrent: one
    // file of a torrent of several, or any download whose file has a torrent's info hash (the list is fetched when it is
    // not known); greyed with the reason when its torrent is certainly this one file
    void addTorrentFilesEntry(QMenu *menu, const mx::TransferInfo &t, int selected);
    static std::function<bool(BundleFilesDialog *)> s_otherFilesHook;   // tests: answer the window (false = Cancel)
    // [after-files] Select Files... of a torrent's row (also from Shared Files, Other Files Of This Torrent...); tests
    // answer its window through s_otherFilesHook
    static void selectFilesOf(QWidget *parent, mx::Core *core, const mx::TransferInfo &t);

protected:
    bool eventFilter(QObject *o, QEvent *e) override;
    void showEvent(QShowEvent *e) override;

private:
    QWidget *buildDownloadHalf();
    QWidget *buildUploadHalf();
    void layoutDownloadHalf();
    void layoutUploadHalf();
    // [iss-3] the selected file rows; only when none is selected, the downloads of the selected source rows
    QList<mx::TransferInfo> selectedDownloads() const;
    bool fileRowSelected() const;
    QList<mx::TransferInfo> menuDownloads(const QModelIndex &viewIndex) const;   // what a menu entry acts on
    void showSourceMenu(QMenu *menu, const QModelIndex &viewIndex, bool clickedSelected);
    // [iss-10] Paste Link... / Open Torrent File... / Open Torrent File To: the entries of the buttons Add Link...
    // and Add Torrent..., in every download menu (the empty area, a file row, a source row)
    void addNewDownloadEntries(QMenu *menu);
    QList<mx::TransferInfo> selectedUploads() const;
    // [iss-5] the selected rows the filter shows (source model indexes): what the buttons and the menus act on
    static QModelIndexList shownSelection(const MxListView *list);
    QString filterNote(const MxListView *list, bool uploads) const;   // "3 of 31 downloads shown"; empty: no filter
    void addAfsAeqMenus(QMenu *menu, const QList<mx::TransferInfo> &sel);   // [qa-1] per download
    // [dl-1] download order flags and Preview
    void addOrderEntries(QMenu *menu, const QList<mx::TransferInfo> &sel);
    void addPreviewEntry(QMenu *menu, const mx::TransferInfo &t, int selectedCount);
    // [ver-1] Verify File / Restart Download... (every selected download that can)
    void addVerifyEntries(QMenu *menu, const QList<mx::TransferInfo> &targets);
    void verifyDownloads(const QStringList &ids);
    QString restartQuestion(const QList<mx::TransferInfo> &items) const;
    void addTrackersEntry(QMenu *menu, const QList<mx::TransferInfo> &targets);   // [trk-1]
    void editTrackers(const QStringList &ids, int skipped = 0);   // [iss-3] skipped: selected rows that are no torrent
    bool restartDownloads(const QStringList &ids, int answer = 0);   // answer: 0 = ask (default No)
    void previewTransfer(const mx::TransferInfo &t, int fileIndex);
    void cancelSelected();
    void clearSelected();
    void retrySelected();
    void findSourcesSelected();
    bool cancelSelectedSources();
    void changeDestination(const QList<mx::TransferInfo> &items);   // [iss-3] one chooser for all
    void startUpload(const mx::TransferInfo &t);
    void showNotice(const QString &text);
    int ask(const QString &title, const QString &text, int icon);
    // [ui-j] every way of removing a download (Cancel, Clear, Del, the menu, Delete File...) comes
    // here: one question for all of them (keep the file / delete it / Cancel), or the remembered
    // choice (Settings, File Transfers); Delete File... always asks
    enum class RemoveWay { Cancel, Clear, DeleteFile };
    void removeDownloads(const QList<mx::TransferInfo> &sel, RemoveWay way);
    // [del-611] the question (filled in when the look at the disk ends) and what the answer does
    void askRemoval(QList<RemoveItem> items, const QStringList *ids);
    mx::TransferInfo stateNow(const mx::TransferInfo &was) const;   // [del-611]
    void finishRemoval(const QList<RemoveItem> &items, RemoveDownloadDialog::Choice choice);
    void onFilesDeleted(const QString &id, const QString &name, const QStringList &trashed, const QStringList &deleted,
                        const QStringList &failed, const QStringList &errors);
    void reportDeletes();
    // [ui-e] completed downloads: open the file (a bundle: its folder) / show it in the file manager
    void addLaunchEntries(QMenu *menu, const mx::TransferInfo &t, bool finished);   // [ui-h]
    void openTransfer(const mx::TransferInfo &t);
    void showTransferInFolder(const mx::TransferInfo &t);
    void launchFailed(const QString &why);
    void searchAlternates(const mx::TransferInfo &t);
    void selectBundleFiles(const mx::TransferInfo &t);
    void addLinksTo(const QStringList &links, const QString &folder, bool sequential, bool firstLast, int i2pMode = -1);
    void addI2pMenu(QMenu *menu, const QList<mx::TransferInfo> &sel);   // [i2p-1]
      // [ui-l]
    void updateSummary();
    void updateTraffic();                      // [ui-l] the speed / uploaded columns, while one is shown
    void updateButtons();

    QSplitter *m_split;
    QWidget *m_downHalf;
    QWidget *m_upHalf;
    QList<PushButton *> m_rowC, m_rowD, m_upRow;
    PushButton *m_addTorrent = nullptr, *m_addLink = nullptr;   // [iss-10] issue #36: first in row C
    MenuButton *m_afs;
    MenuButton *m_aeq;
    PushButton *m_retry;
    MxListView *m_down;
    MxListView *m_up;
    TransferModel *m_downModel;
    TransferModel *m_upModel;
    StaticText *m_summary;
    FilterRow *m_filter = nullptr;             // [iss-5]
    QTimer *m_summaryTimer;
    QString m_notice;                          // transient status-bar note (8 s)
    QStringList m_noticeBatch;                 // [ver-1] downloadNotice texts arriving together
    QTimer *m_noticeBatchTimer = nullptr;
    // [ui-j] outcome of deletes, reported together (status bar; a message box for what failed)
    QTimer *m_deleteReport = nullptr;
    QStringList m_deletedNames, m_failedPaths, m_failedErrors;   // [del-611] nothing goes to the trash
    QStringList m_leftFolders, m_leftReasons;                     // [del-611] left alone on purpose (downloadFilesLeft)
    bool m_splitRestored = false;
};

} // namespace mx::ui
