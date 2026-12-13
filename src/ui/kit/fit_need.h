// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// [lang-2a] The width a push button needs for its text, measured the way kit/fit_check.cpp measures it
// (the style's contents rect, a line of room on each side, the icon). Used by the hand-placed button rows
// that grow in a translation; English keeps the designed widths.

#include "ui/kit/scale.h"

#include <QtGui/QFontMetrics>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QStyle>
#include <QtWidgets/QStyleOption>

namespace mx::ui {

namespace fitneed {
struct Button : QPushButton { using QPushButton::initStyleOption; };
} // namespace fitneed

inline int buttonNeed(const QPushButton *b)
{
    QStyleOptionButton opt;
    static_cast<const fitneed::Button *>(b)->initStyleOption(&opt);
    const int frame = b->width() - b->style()->subElementRect(QStyle::SE_PushButtonContents, &opt, b).width() + 2 * uiLine();
    const int icon = opt.icon.isNull() ? 0 : opt.iconSize.width() + S(4);
    return QFontMetrics(b->font()).horizontalAdvance(QString(b->text()).remove(QLatin1Char('&'))) + frame + icon;
}

} // namespace mx::ui
