// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI [net-611]: networks switched off for a folder of Shared Files (mx/folder_nets.h), the interface part.
// - the Networks sub menu of a folder row (one check box per network that is on or chosen in this profile; eD2k and
//   Kad are one), and the notice after a change;
// - what a folder row shows: "(not on Soulseek)" after its path, and a line of its tool tip per choice;
// - the question before a shared folder leaves Shared Files when that forgets choices or unshared files below it;
// - the notice when a folder with choices is gone (deleted outside OctoMX and not found at another place).
// Kept apart from SharedPage's own functions: the page calls these at one place each.
#pragma once

#include <QtCore/QCoreApplication>
#include <QtCore/QList>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <functional>

#include "mx/folder_nets.h"
#include "mx/types.h"

class QMenu;
class QMessageBox;
class QWidget;

namespace mx {
class Core;
class LibraryService;
}

namespace mx::ui {

class SharedNets {
    Q_DECLARE_TR_FUNCTIONS(mx::ui::SharedNets)
public:
    // the switches shown: the networks that are on in Settings (eD2k for eD2k or Kad), and any that a choice of this
    // profile names (so that it can be switched back on while the network is off). In the menu order
    static QList<Net> shown(Core *core, const FolderNets &nets);
    static QString name(Net n);   // "eD2k and Kad", "BitTorrent", ..., "ed3k (preview)"
    // the Networks sub menu for these folders (their dir keys); notice() gets the text for the status bar
    static void addMenu(QMenu *menu, Core *core, const QStringList &folders, const std::function<void(const QString &)> &notice);
    // a folder row: its Path text with what is off for it, and the lines its tool tip gains (empty: nothing is off)
    static QString pathText(const FolderNets &nets, quint32 shownBits, const QString &folder, const QString &shownPath);
    static QString tipLines(const FolderNets &nets, quint32 shownBits, const QString &folder);
    // before these folders leave Shared Files: asks when that forgets something (LibraryService::forgetsWithFolder);
    // true: go on
    static bool confirmLeaving(QWidget *parent, LibraryService *lib, const QStringList &folders);
    static QString forgottenNotice(const QString &folder);   // folderNetsForgotten
    // tests and the layout walk: answers the question instead of exec() (gets the box; true: Yes)
    static std::function<bool(QMessageBox &)> s_askHook;
};

} // namespace mx::ui
