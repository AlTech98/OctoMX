// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI [net-611]: see shared_nets.h
#include "ui/pages/shared_nets.h"

#include <QtCore/QDir>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>

#include "mx/services.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/tips.h"

namespace mx::ui {

namespace {
// the library's spelling of a folder row's key (no trailing separator but at a root)
QString libPath(const QString &key)
{
    return QDir::fromNativeSeparators(key);
}

QString shownFolder(const QString &key)
{
    return QDir::toNativeSeparators(key);
}

QString listOf(const QList<Net> &nets)
{
    QStringList names;
    for (Net n : nets) {
        if (n == Net::ED2K)
            names << netName(Net::ED2K) << netName(Net::Kad);
        else
            names << netName(n);
    }
    return names.join(QStringLiteral(", "));
}
} // namespace

QString SharedNets::name(Net n)
{
    switch (n) {
    case Net::ED2K:
        //: Shared Files, a folder's Networks menu: one switch for both networks (they send files the same way)
        return tr("eD2k and Kad");
    case Net::Ed3k:
        //: Shared Files, a folder's Networks menu: the network as it is named everywhere else
        return tr("ed3k (preview)");
    default:
        return netName(n);
    }
}

QList<Net> SharedNets::shown(Core *core, const FolderNets &nets)
{
    quint32 chosen = 0;
    for (const QString &f : nets.folders()) {
        const FolderNets::Choice c = nets.choiceOf(f);
        chosen |= c.off | c.on;
    }
    QList<Net> present;
    if (core && core->network())
        for (const NetworkStatus &s : core->network()->networks())
            present << s.net;
    QList<Net> out;
    for (Net n : FolderNets::switches()) {
        const bool here = present.contains(n) || (n == Net::ED2K && present.contains(Net::Kad));
        if (!here)
            continue;
        bool on = core->network()->isEnabled(n);
        if (n == Net::ED2K)
            on = on || core->network()->isEnabled(Net::Kad);
        if (on || (chosen & FolderNets::bit(n)))
            out << n;
    }
    return out;
}

void SharedNets::addMenu(QMenu *menu, Core *core, const QStringList &folders, const std::function<void(const QString &)> &notice)
{
    LibraryService *lib = core->library();
    const FolderNets nets = lib->folderNets();
    //: Shared Files, context menu of a folder: the sub menu with one check box per network
    QMenu *sub = menu->addMenu(tr("Networks"));
    sub->setObjectName(QStringLiteral("menuFolderNets"));
    sub->menuAction()->setObjectName(QStringLiteral("actFolderNets"));
    //: Shared Files, the tool tip of the Networks sub menu of a folder
    sub->menuAction()->setToolTip(tr("Choose the networks the files of this folder are offered on. Sub folders follow it "
                                     "unless you set them on their own."));
    const QList<Net> list = shown(core, nets);
    if (list.isEmpty()) {
        //: Shared Files, a folder's Networks menu when no network that offers files is on in Settings
        sub->addAction(tr("(no network is on)"))->setEnabled(false);
        return;
    }
    QStringList paths;
    for (const QString &k : folders)
        paths << libPath(k);
    for (Net n : list) {
        bool allOn = true;
        for (const QString &p : std::as_const(paths))
            if (nets.offAt(p) & FolderNets::bit(n))
                allOn = false;
        QAction *a = sub->addAction(literalMenuText(name(n)));
        a->setObjectName(QStringLiteral("actFolderNet-") + netName(n));
        a->setCheckable(true);
        a->setChecked(allOn);
        selmenu::targets(a, folders);   // [iss-3] the selected folders (not the files selected with them)
        QString tip = allOn
            //: Shared Files, a folder's Networks menu, a ticked network (%1: its name)
            ? tr("The files of this folder are offered on %1. Untick it to stop that at once. Others may still see the files "
                 "for a while, but cannot get them.").arg(name(n))
            //: Shared Files, a folder's Networks menu, an unticked network (%1: its name)
            : tr("The files of this folder are not offered on %1. Tick it to offer them there again.").arg(name(n));
        if (n == Net::ED2K)
            //: Shared Files, a folder's Networks menu: added to the tip of "eD2k and Kad"
            tip += QLatin1Char(' ') + tr("eD2k and Kad are one switch: they send files the same way.");
        if (n == Net::BitTorrent)
            //: Shared Files, a folder's Networks menu: added to the tip of BitTorrent. Switched off, a finished torrent
            //: (in Transfers or kept without its row) with a file in this folder stops seeding, all of its files; a
            //: torrent that is still downloading goes on, and does not seed once it is complete
            tip += QLatin1Char(' ') + tr("A finished torrent with a file in this folder stops seeding, with all its files. "
                                         "A download goes on, and does not seed when it is complete.");
        a->setToolTip(tip);
        const QString who = folders.size() == 1 ? shownFolder(folders.first()) : QString();   // (several: counted)
        const int count = int(folders.size());
        QObject::connect(a, &QAction::triggered, lib, [lib, paths, n, allOn, who, count, notice] {
            lib->setFolderNet(paths, n, !allOn);
            if (!notice)
                return;
            if (!who.isEmpty())
                notice(allOn
                    //: Shared Files, the status bar after a network was switched off for a folder (%1 the network,
                    //: %2 the folder)
                    ? tr("%1 is off for \"%2\" now. Others may still see its files for a while, but cannot get them.")
                          .arg(name(n), who)
                    //: Shared Files, the status bar after a network was switched on again for a folder
                    : tr("%1 is on for \"%2\" again: its files are offered there.").arg(name(n), who));
            else
                notice(allOn
                    //: Shared Files, the status bar after a network was switched off for several folders (%1 the
                    //: network, %n how many)
                    ? tr("%1 is off for %n folder(s) now. Others may still see their files for a while, but cannot get "
                         "them.", nullptr, count).arg(name(n))
                    //: Shared Files, the status bar after a network was switched on again for several folders
                    : tr("%1 is on for %n folder(s) again: their files are offered there.", nullptr, count).arg(name(n)));
        });
    }
    tips::explainMenu(sub);
}

QString SharedNets::pathText(const FolderNets &nets, quint32 shownBits, const QString &folder, const QString &shownPath)
{
    if (nets.isEmpty() || shownBits == 0)
        return shownPath;
    const quint32 off = nets.offAt(libPath(folder)) & shownBits;
    if (off == 0)
        return shownPath;
    if (off == shownBits)
        //: Shared Files, Path column of a folder that every network is switched off for (%1: the folder)
        return tr("%1 (not on any network)").arg(shownPath);
    //: Shared Files, Path column of a folder with networks switched off (%1: the folder, %2: "Soulseek, BitTorrent")
    return tr("%1 (not on %2)").arg(shownPath, listOf(FolderNets::netsOf(off)));
}

QString SharedNets::tipLines(const FolderNets &nets, quint32 shownBits, const QString &folder)
{
    const QString path = libPath(folder);
    const quint32 off = nets.offAt(path) & shownBits;
    if (off == 0)
        return QString();
    // grouped by the folder that decides: this one, or one above it
    QStringList order;
    QHash<QString, QList<Net>> by;
    for (Net n : FolderNets::netsOf(off)) {
        const QString at = nets.setAt(path, n);
        if (!by.contains(at))
            order << at;
        by[at] << n;
    }
    QStringList lines;
    for (const QString &at : std::as_const(order))
        lines << (at == path
            //: Shared Files, tool tip of a folder row (%1: "Soulseek, BitTorrent")
            ? tr("Not offered on %1 (set for this folder).").arg(listOf(by.value(at)))
            //: Shared Files, tool tip of a folder row (%1: the networks, %2: the folder above it whose choice it follows)
            : tr("Not offered on %1 (set for %2).").arg(listOf(by.value(at)), shownFolder(at)));
    return lines.join(QLatin1Char('\n'));
}

bool SharedNets::confirmLeaving(QWidget *parent, LibraryService *lib, const QStringList &folders)
{
    QStringList asked;
    for (const SharedFolder &f : lib->folders())
        for (const QString &k : folders)
            if (QDir::fromNativeSeparators(f.path) == libPath(k) && lib->forgetsWithFolder(f.path))
                asked << shownFolder(k);
    if (asked.isEmpty())
        return true;
    const QString text = asked.size() == 1
        //: Shared Files, the question before a shared folder leaves Shared Files (%1: the folder); the second sentence
        //: says what is lost: its network choices and the files unshared in it are not remembered
        ? tr("Un-share \"%1\"?\n\nThe networks you switched off for it and the files you un-shared in it are "
             "forgotten.").arg(asked.first())
        //: Shared Files, the same question for several shared folders (%n how many)
        : tr("Un-share %n folder(s)?\n\nThe networks you switched off for them and the files you un-shared in them are "
             "forgotten.", nullptr, int(asked.size()));
    //: Shared Files, the title of the question before a shared folder leaves Shared Files
    QMessageBox box(QMessageBox::Question, tr("Un-share Folder"), text, QMessageBox::Yes | QMessageBox::No, parent);
    box.setObjectName(QStringLiteral("sharedLeaveQuestion"));
    box.setDefaultButton(QMessageBox::No);
    if (s_askHook)
        return s_askHook(box);
    return box.exec() == QMessageBox::Yes;
}

QString SharedNets::forgottenNotice(const QString &folder)
{
    //: Shared Files, status bar: a folder with networks switched off was deleted outside OctoMX (%1: the folder)
    return tr("The folder \"%1\" is gone, and so are the networks chosen for it. If you moved it, choose them again "
              "at its new place.").arg(shownFolder(folder));
}

std::function<bool(QMessageBox &)> SharedNets::s_askHook;

} // namespace mx::ui
