// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: model of the Shared Files page (UI_SPEC §3.2.1, reference
// web/shared_files_page_columns_353.png, web/menu_shared_files_folder_353.png).
//
// Top-level rows = one row per folder that holds shared files (full path with a trailing
// separator, small yellow folder icon), sorted by path, exactly as WinMX 3.53 lists
// "C:\MX Shared\", "C:\MX Shared\Artist 1\" ... Shared roots without files of their own are listed
// too (without an expander). Expanding a folder shows its files: File Path (name) / Size / Bitrate
// / Time / Freq. Files the hasher has not finished yet are drawn in the inactive gray.
//
// The model is rebuilt from mx::LibraryService (folders() + files()) with setContent(); the page
// keeps expansion and selection across rebuilds. SharedProxy sorts by ItemRole::SortRole.
//
// [pubview] the Published column: per network a mark whose form tells the state (ui/publish_texts.h), the words in
// its tool tip. Asked lazily: a file row asks the library (LibraryService::publishInfo, a few calls per network)
// when it is drawn or pointed at, and keeps the answer kPublishFreshMs; a folder row shows the totals of the
// folder and its sub folders (folderPublishInfo: counted off the window's thread, in steps, publishTotalsReady
// redraws the row). Nothing goes over all files at once: sorting by the column first fetches every file's
// answer in steps of kPublishStep files per turn of the event loop (prepareSort), then sorts the cached values.
#pragma once

#include <QtCore/QAbstractItemModel>
#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QSortFilterProxyModel>
#include <functional>

#include "mx/publish_info.h"
#include "mx/types.h"

namespace mx::ui {

namespace shared {
enum Column { Path = 0, Size, Bitrate, Time, Freq, Published, ColumnCount };
// "/home/x/MX Shared" style key for a directory (forward slashes, no trailing slash)
QString dirKey(const QString &path);
// native display form with trailing separator ("C:\MX Shared\")
QString displayDir(const QString &dirKey);
} // namespace shared

class SharedFilesModel : public QAbstractItemModel {
    Q_OBJECT
public:
    explicit SharedFilesModel(QObject *parent = nullptr);

    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    bool hasChildren(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    // Rebuild everything (model reset).
    void setContent(const QList<mx::SharedFolder> &roots, const QList<mx::SharedFile> &files);

    bool isFolderRow(const QModelIndex &i) const { return i.isValid() && i.internalId() == 0; }
    // folder key of a folder row, or of the folder a file row belongs to
    QString folderKey(const QModelIndex &i) const;
    bool isSharedRoot(const QModelIndex &i) const;      // folder row that is a shared root
    const mx::SharedFile *fileAt(const QModelIndex &i) const;
    QModelIndex folderIndex(const QString &dirKey) const;
    QModelIndex fileIndex(const QString &path) const;
    int folderCount() const { return int(m_folders.size()); }
    int fileCount() const { return int(m_files.size()); }
    qint64 totalBytes() const { return m_total; }
    int hashedCount() const { return m_hashed; }
    // the shared root that contains `dirKey` (empty if none)
    QString rootOf(const QString &dirKey) const;
    QStringList filesInFolder(const QString &dirKey) const;   // paths

    // [pubview] where the answers come from (the page: the core's library; tests: their own)
    using FileSource = std::function<QList<mx::PublishInfo>(const QString &path)>;
    using FolderSource = std::function<QList<mx::PublishTotals>(const QString &folder)>;
    void setPublishSource(FileSource file, FolderSource folder);
    // [net-611] a folder row's Path text and the tool tip lines of the networks switched off for it (the page gives
    // them: SharedNets); netMarksChanged() when the choices changed
    using NetText = std::function<QString(const QString &dirKey, const QString &shown)>;
    using NetTip = std::function<QString(const QString &dirKey)>;
    void setNetMarks(NetText text, NetTip tip) { m_netText = std::move(text); m_netTip = std::move(tip); }
    void netMarksChanged();
    static constexpr int kPublishFreshMs = 5000;
    static constexpr int kPublishStep = 250;
    QList<mx::PublishInfo> publishOf(const QString &path) const;      // cached, asked again when older
    QList<mx::PublishTotals> publishOfFolder(const QString &dirKey) const;
    void folderTotalsReady(const QString &folder);                     // redraws that folder's cell
    // fetches every file's answer in steps, then calls done (sorting by the column); a second call replaces done
    void prepareSort(std::function<void()> done);
    bool sortPending() const { return m_sortNext >= 0; }
    qint64 publishCalls() const { return m_pubCalls; }                 // tests: file answers asked
    qint64 folderCalls() const { return m_folderCalls; }
    int largestPublishStep() const { return m_largestStep; }

private:
    struct PubFile { QList<mx::PublishInfo> infos; qint64 at = 0; };
    struct PubFolder { QList<mx::PublishTotals> totals; qint64 at = 0; };
    QVariant publishData(const QString &key, bool folder, int role) const;
    void sortStep();
    FileSource m_pubFile;
    FolderSource m_pubFolder;
    mutable QHash<QString, PubFile> m_pubFiles;
    mutable QHash<QString, PubFolder> m_pubFolders;
    mutable qint64 m_pubCalls = 0, m_folderCalls = 0;
    QElapsedTimer m_clock;
    int m_sortNext = -1;                                    // the next file prepareSort() asks for; -1: none runs
    int m_largestStep = 0;
    std::function<void()> m_sortDone;

    struct Folder {
        QString key;          // dirKey()
        QString display;      // native, trailing separator
        QList<int> files;     // indexes into m_files
        bool root = false;
        bool offline = false;  // [iss-47] B6 a shared folder that is not there now
        qint64 bytes = 0;
    };
    QList<mx::SharedFile> m_files;
    QList<Folder> m_folders;
    QHash<QString, int> m_rowOfDir;
    QHash<QString, int> m_fileOfPath;
    QStringList m_roots;      // dir keys of the shared roots
    NetText m_netText;        // [net-611]
    NetTip m_netTip;
    qint64 m_total = 0;
    int m_hashed = 0;
};

class SharedProxy : public QSortFilterProxyModel {
    Q_OBJECT
public:
    explicit SharedProxy(QObject *parent = nullptr);

protected:
    bool lessThan(const QModelIndex &a, const QModelIndex &b) const override;
};

} // namespace mx::ui
