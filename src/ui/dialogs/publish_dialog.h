// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [pubview] "Where Is This Shared?" (Shared Files, context menu): for one file a table of the networks
// with the state, since when and the details in words; for a folder the counts per network (the folder and its
// sub folders) and the files that are not published somewhere, with the reason. The answers come from
// LibraryService::publishInfo / folderPublishInfo and are asked again every few seconds while the window is open;
// a folder's files are asked in steps (kStep per turn of the event loop), never all at once.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QStringList>
#include <QtWidgets/QDialog>

#include "mx/services.h"

class QStandardItemModel;
class QTimer;

namespace mx::ui {

class MxListView;
class StaticText;
class WrapLabel;

class PublishDialog : public QDialog {
    Q_OBJECT
public:
    static constexpr int kStep = 250;      // files of a folder asked per turn
    static constexpr int kMaxRows = 2000;  // rows of not published files shown at most
    // a file: path; a folder: its key and the shared files in it and below it (from the page's model)
    PublishDialog(LibraryService *lib, const QString &path, bool folder, const QStringList &files, QWidget *parent = nullptr);

    MxListView *table() const { return m_table; }          // file: networks; folder: the counts
    MxListView *missing() const { return m_missing; }      // folder: files not published, and why
    bool checking() const { return m_next >= 0; }
    int largestStep() const { return m_largest; }
    void refresh();                                         // ask again now (the timer does it every few seconds)

protected:
    void resizeEvent(QResizeEvent *e) override;
    void showEvent(QShowEvent *e) override;

private:
    void fitWidth(MxListView *list, int stretch);
    void fillFile();
    void fillFolder();
    void startCheck();
    void checkStep();

    LibraryService *m_lib;
    QString m_path;
    bool m_folder;
    QStringList m_files;
    MxListView *m_table = nullptr;
    QStandardItemModel *m_model = nullptr;
    MxListView *m_missing = nullptr;
    QStandardItemModel *m_missingModel = nullptr;
    WrapLabel *m_progress = nullptr;
    QTimer *m_timer;
    int m_next = -1, m_largest = 0, m_found = 0;
    bool m_userSized = false, m_fitting = false, m_fitted = false;
    QList<int> m_designWidths, m_missingWidths;
    QHash<int, QStringList> m_tableTexts, m_missingTexts;   // per column the words it must show whole
};

} // namespace mx::ui
