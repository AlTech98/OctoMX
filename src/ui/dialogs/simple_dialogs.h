// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: small classic dialogs: Change Screen Name, Add/Edit Server, Add Link,
// bundle (multi-file torrent) file selection.
#pragma once

#include <QtWidgets/QDialog>

#include <memory>

#include "mx/types.h"

class QCheckBox;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QTreeWidget;
class QTreeWidgetItem;
class QLabel;
class QPushButton;

namespace mx {
class Settings;
}

namespace mx::ui {

class SaveFolderBox;
class FreeSpace;   // [ask-files]

class ChangeNameDialog : public QDialog {
    Q_OBJECT
public:
    ChangeNameDialog(const QString &current, QWidget *parent = nullptr);
    QString name() const;

private:
    QLineEdit *m_edit;
};

// [ui-f] Search ▸ file type ▸ "Custom Extensions...": one line of extensions ("mkv srt", ".mkv, .srt").
class CustomExtensionsDialog : public QDialog {
    Q_OBJECT
public:
    CustomExtensionsDialog(const QString &current, QWidget *parent = nullptr);
    QString text() const;
    QStringList extensions() const;   // mx::parseExtensionList(text())

private:
    QLineEdit *m_edit;
};

class ServerDialog : public QDialog {
    Q_OBJECT
public:
    ServerDialog(const QString &title, QWidget *parent = nullptr);
    // [maps-1] the network is the one of the tab the window was opened from: its usual port, or one link instead of
    // host and port (ed3k)
    void setKind(int defaultPort, bool byLink);
    void setAddress(const QString &a);
    void setName(const QString &n);
    QString address() const;
    QString name() const;

private:
    QLabel *m_nameLabel, *m_hostLabel, *m_portLabel;
    QLineEdit *m_name;
    QLineEdit *m_host;
    QLineEdit *m_port;
};

// "Add Link": paste magnet: / ed2k:// / http(s):// links (one per line) or browse for .torrent files.
QString i2pTorrentTip();   // [i2p-1] what the choices for a torrent mean

class AddLinkDialog : public QDialog {
    Q_OBJECT
public:
    explicit AddLinkDialog(QWidget *parent = nullptr, mx::Settings *settings = nullptr);
    void setText(const QString &t);
    QStringList links() const;
    // [dl-1] the two order flags for the new downloads (defaults: transfers/sequentialDefault,
    // transfers/firstLastDefault, set by the caller)
    void setOrder(bool sequential, bool firstLast);
    bool sequential() const;
    bool firstLast() const;
    SaveFolderBox *folderBox() const { return m_folder; }   // [ui-l] where the new downloads are saved
    QComboBox *i2pBox() const { return m_i2p; }             // [i2p-1] null while I2P is off
    int i2pMode() const;                                    // of the torrents (-1 = the default)

private:
    QPlainTextEdit *m_edit;
    QCheckBox *m_seq = nullptr;
    QCheckBox *m_firstLast = nullptr;
    SaveFolderBox *m_folder = nullptr;
    QComboBox *m_i2p = nullptr;
};

// Choose which files of a bundle (multi-file torrent) to download. Classic white tree with check
// boxes, "Select All" / "Select None", total size line.
// [ask-files] the files in their folders (a folder ticks and unticks its files; the folder every file is in is the
// bundle itself and not shown), sorted by a click on a column, a filter by name (Select All / None act on the files
// it shows), the free space of the target disk (setTargetFolder) and the setting "ask for every torrent of several
// files" (showAskSetting). The tree holds thousands of files: it is built once, the totals follow each tick.
class BundleFilesDialog : public QDialog {
    Q_OBJECT
public:
    BundleFilesDialog(const QString &bundleName, const QList<mx::BundleFile> &files, const QList<int> &selected,
                      QWidget *parent = nullptr);
    ~BundleFilesDialog() override;
    // empty list means "all"; [bundle-1] OK is disabled while nothing is ticked; [ask-files] with nothing ticked or
    // while the list is empty (not fetched yet) it is {-1}: nothing, never "all"
    QList<int> selectedIndexes() const;
    // [ask-files] the list (again): may be called while the window is shown; pad files are left out. selected: the
    // indexes ticked, empty = every file, {-1} = nothing ticked (OK disabled until a file is ticked)
    void setFiles(const QList<mx::BundleFile> &files, const QList<int> &selected);
    void setTargetFolder(const QString &folder);   // [ask-files] its disk's free space beside the total
    void showAskSetting(mx::Settings *settings);   // [ask-files] the tick box of transfers/askTorrentFiles
    // [iss-12] the files were renamed: the rows take their new names in place (ticks, selection and order stay)
    void renameFiles(const QList<mx::BundleFile> &files);
    // [ask-files] files that are here already, complete: shown ticked and marked, their bytes are not counted in what
    // will be downloaded (call after setFiles; a setFiles clears the mark)
    void setFilesHere(const QList<int> &indexes);
    // [ask-files] one free line under the totals for a control of the caller (a tick box): placed and shown there
    void addExtraLine(QWidget *w);
    // [mine-614] the torrent has a row in the list already (opened again): the free line says that the choice
    // changes that download (the ticks are its present choice)
    void showInList();

private:
    void updateTotal();
    void applyFilter(const QString &text);
    void tickShown(bool on);
    QTreeWidget *m_tree;
    QLabel *m_intro = nullptr;
    QLabel *m_total;
    QLineEdit *m_filter = nullptr;
    QCheckBox *m_ask = nullptr;
    QPushButton *m_ok = nullptr;   // [bundle-1] disabled while no file is ticked
    QString m_bundleName;
    QList<mx::BundleFile> m_files;
    QList<QTreeWidgetItem *> m_leaves;          // [ask-files] the file items, in the order of m_files
    QList<char> m_leafTicked;                   // ... ticked as counted in m_tickedCount / m_tickedBytes
    QList<char> m_leafHere;                     // ... here already, complete (setFilesHere)
    int m_tickedCount = 0;
    qint64 m_tickedBytes = 0;                   // bytes to download: ticked files that are not here
    qint64 m_hereBytes = 0;                     // ticked files that are here
    bool m_building = false;
    std::unique_ptr<FreeSpace> m_free;          // [ask-files] read in a thread (a network drive never holds the window)
};

} // namespace mx::ui
