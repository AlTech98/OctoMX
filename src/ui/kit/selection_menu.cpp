// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI [iss-3]: see selection_menu.h
#include "ui/kit/selection_menu.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QVariant>
#include <QtGui/QAction>
#include <QtWidgets/QMenu>

namespace mx::ui::selmenu {

void targets(QAction *a, const QStringList &keys)
{
    if (a)
        a->setProperty(kTargets, keys);
}

QString oneRowTip(int selectedCount)
{
    //: the tool tip of a menu entry that works on one row only: the rows selected now (2 or more)
    return QCoreApplication::translate("selmenu", "Works on one item at a time: %n are selected. Right-click one of them alone to use it.", nullptr,
                                       selectedCount);
}

void oneRow(QAction *a, int selectedCount)
{
    if (!a)
        return;
    a->setProperty(kOneRow, true);
    if (selectedCount > 1) {
        a->setEnabled(false);
        a->setToolTip(oneRowTip(selectedCount));
        a->setStatusTip(a->toolTip());
    }
}

void notRows(QAction *a)
{
    if (a)
        a->setProperty(kNotRows, true);
}

void targetsAll(QMenu *m, const QStringList &keys)
{
    if (!m)
        return;
    targets(m->menuAction(), keys);
    for (QAction *a : m->actions()) {
        if (a->isSeparator())
            continue;
        if (a->menu())
            targetsAll(a->menu(), keys);
        else if (!a->property(kTargets).isValid() && !a->property(kOneRow).toBool() && !a->property(kNotRows).toBool())
            targets(a, keys);
    }
}

QString itemsNote(int n)
{
    return QCoreApplication::translate("selmenu", "%n item(s)", nullptr, n);
}

} // namespace mx::ui::selmenu
