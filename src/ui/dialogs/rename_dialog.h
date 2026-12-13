// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] Rename... of a download (issue #43): the dialog, the Transfers menu entry and F2, the
// Rename button of Select Files... (the files and folders inside a torrent).
//
// The dialog checks the name as it is typed (mx::names: one name, the rules of Windows on every
// system) and shows the name it becomes when something has to be repaired. A name that is taken in
// the folder is never overwritten: the user is asked whether to take a free name ("name (2).ext")
// or to type another one. What the disk says (open in a player, read-only, full) comes back from the
// core as a message; nothing is changed then.
#pragma once

#include <QtCore/QList>
#include <QtCore/QPair>
#include <QtCore/QString>
#include <QtWidgets/QDialog>

#include <functional>

#include "mx/types.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;

namespace mx {
class Core;
}

namespace mx::ui {

class RenameDialog : public QDialog {
    Q_OBJECT
public:
    // what: the choices of what is renamed (label, inner path; inner empty = the download itself);
    // with more than one a box offers them. current: the name of each choice now (same order).
    // folder: where the choices are on the disk (for "a file of that name is there"), empty if not known
    struct Choice {
        QString label;
        QString inner;
        QString current;
        QString folder;   // the folder that holds it on the disk (empty: not on the disk yet)
    };
    RenameDialog(const QList<Choice> &choices, const QString &originalName, const QString &note, QWidget *parent = nullptr);
    QString newName() const;   // repaired, as it is used
    QString inner() const;
    const Choice &choice() const;
    QLineEdit *edit() const { return m_edit; }

    // tests: instead of exec() (returns the dialog's result)
    static std::function<int(RenameDialog *)> s_execHook;
    int run();

private:
    void update();
    QList<Choice> m_choices;
    QString m_originalName;   // [iss-12] the name before a rename: always allowed
    QComboBox *m_what = nullptr;
    QLineEdit *m_edit = nullptr;
    QLabel *m_hint = nullptr;
    QPushButton *m_ok = nullptr;
};

namespace rename {

// The question when the name is taken: Yes = use `free`, No = type another name. Tests answer it.
extern std::function<bool(QWidget *parent, const QString &name, const QString &free)> s_takenHook;

// Rename one download (the dialog, the question, the core). inner: a file or folder inside a torrent
// (Select Files...); empty = the download. Returns true when the core took the rename.
bool renameDownload(QWidget *parent, Core *core, const TransferInfo &t, const QString &inner = QString());
// The "Rename..." entry of the Transfers menu (one download; F2)
QAction *addMenuEntry(QMenu *menu, QWidget *parent, Core *core, const QList<TransferInfo> &sel, const TransferInfo &clicked);
// The Rename... button of Select Files... (files and folders inside the torrent); the list follows
void addToFilesDialog(QDialog *dlg, Core *core, const QString &id);
// The magnet link of a download: under the name its torrent has (a renamed one keeps the original)
QString linkName(const TransferInfo &t);

} // namespace rename

} // namespace mx::ui
