// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/classic_style.h"

#include <QtGui/QPainter>
#include <QtCore/QDateTime>
#include <QtCore/QEvent>
#include <QtGui/QPainterPath>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFrame>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QAbstractSpinBox>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QStyleFactory>
#include <QtWidgets/QStyleOption>

#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_manager.h"

namespace mx::ui {

using namespace chrome;

namespace {
int g_tallerIndicatorRows = 0;   // [lang-5] setTallerIndicatorRowsForTests()
int g_narrowerComboFields = 0;   // [small-613] setNarrowerComboFieldsForTests()
} // namespace

void setTallerIndicatorRowsForTests(int px)
{
    g_tallerIndicatorRows = qBound(0, px, 8);
}

void setNarrowerComboFieldsForTests(int px)
{
    g_narrowerComboFields = qBound(0, px, 16);
}

ClassicStyle::ClassicStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Windows")))
{
    setObjectName(QStringLiteral("mxclassic"));
}

QPalette ClassicStyle::standardPalette() const
{
    return classicPalette();
}

void ClassicStyle::polish(QPalette &pal)
{
    pal = classicPalette();
}

namespace {
// [theme-1] menus and tool tips with round corners (a theme's [shape] radius): a window mask that follows
// the size; removed again by unpolish (another theme)
class RoundMask : public QObject {
public:
    explicit RoundMask(QObject *parent) : QObject(parent) { setObjectName(QStringLiteral("mxRoundMask")); }
    static QRegion region(const QSize &s, int r)
    {
        QPainterPath path;
        path.addRoundedRect(QRectF(0, 0, s.width(), s.height()), r, r);
        return QRegion(path.toFillPolygon().toPolygon());
    }
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show) {
            auto *w = static_cast<QWidget *>(o);
            if (draw::radius() > 0)
                w->setMask(region(w->size(), draw::radius()));
            else
                w->clearMask();
        }
        return false;
    }
};
} // namespace

void ClassicStyle::polish(QWidget *w)
{
    QProxyStyle::polish(w);
    if (qobject_cast<QMenu *>(w))
        w->setFont(normalFont());
    // [theme-1] round menus and tool tips
    if (draw::flat() && draw::radius() > 0 && (qobject_cast<QMenu *>(w) || w->inherits("QTipLabel")) &&
        !w->findChild<QObject *>(QStringLiteral("mxRoundMask"), Qt::FindDirectChildrenOnly)) {
        w->installEventFilter(new RoundMask(w));
        if (w->isVisible())
            w->setMask(RoundMask::region(w->size(), draw::radius()));
    }
    if (draw::flat() && (qobject_cast<QAbstractButton *>(w) || qobject_cast<QComboBox *>(w) || qobject_cast<QScrollBar *>(w)))
        w->setAttribute(Qt::WA_Hover, true);
}

void ClassicStyle::unpolish(QWidget *w)
{
    if (QObject *m = w->findChild<QObject *>(QStringLiteral("mxRoundMask"), Qt::FindDirectChildrenOnly)) {
        w->removeEventFilter(m);
        delete m;
        w->clearMask();
    }
    QProxyStyle::unpolish(w);
}

int ClassicStyle::pixelMetric(PixelMetric m, const QStyleOption *opt, const QWidget *w) const
{
    // [ui-e] every metric is a length in design pixels: S() / uiLine() scale it (identity at 100 %)
    const int t = uiLine();
    switch (m) {
    case PM_ButtonShiftHorizontal:
    case PM_ButtonShiftVertical:
        return draw::flat() ? 0 : t;   // [theme-1] flat buttons do not move their text
    case PM_DefaultFrameWidth:
        return 2 * t;
    case PM_ScrollBarExtent:
        return S(themes::shape().scrollBarWidth);   // [theme-1] 16 in the Classic theme
    case PM_ScrollBarSliderMin:
        return S(8);
    case PM_SplitterWidth:
        return S(4);
    case PM_IndicatorWidth:
    case PM_IndicatorHeight:
        return S(13);
    case PM_ExclusiveIndicatorWidth:
    case PM_ExclusiveIndicatorHeight:
        return S(12);
    case PM_SmallIconSize:
    case PM_ButtonIconSize:
    case PM_ListViewIconSize:
        return S(16);
    case PM_MenuPanelWidth:
        return 3 * t;
    case PM_MenuHMargin:
    case PM_MenuVMargin:
        return 0;
    case PM_SubMenuOverlap:
        return -3 * t;
    case PM_MenuBarPanelWidth:
        return 0;
    case PM_ToolTipLabelFrameWidth:
        return t;
    case PM_HeaderMargin:
        return S(4);
    case PM_FocusFrameHMargin:
    case PM_FocusFrameVMargin:
        return t;
    case PM_CheckBoxLabelSpacing:
    case PM_RadioButtonLabelSpacing:
        return S(7);
    case PM_MenuButtonIndicator:
        return 0;
    case PM_SizeGripSize:
        return S(13);
    case PM_ButtonDefaultIndicator:
        return 0;   // [qa-1] the default frame is drawn inside the button rect (PE_PanelButtonCommand)
    default: {
        const int v = QProxyStyle::pixelMetric(m, opt, w);
        return isScaled() ? S(v) : v;
    }
    }
}

int ClassicStyle::styleHint(StyleHint h, const QStyleOption *opt, const QWidget *w, QStyleHintReturn *ret) const
{
    switch (h) {
    case SH_EtchDisabledText:
    case SH_DitherDisabledText:
        return draw::flat() ? 0 : 1;
    case SH_ItemView_ShowDecorationSelected:
        return 1;
    case SH_Menu_AllowActiveAndDisabled:
        return 0;
    case SH_Menu_SpaceActivatesItem:
        return 1;
    case SH_Menu_SubMenuPopupDelay:
        return 400;
    case SH_UnderlineShortcut:
        return 0;
    case SH_Header_ArrowAlignment:
        return int(Qt::AlignRight | Qt::AlignVCenter);
    case SH_ToolTip_WakeUpDelay:
        return 500;
    case SH_ItemView_ActivateItemOnSingleClick:
        return 0;
    case SH_ScrollBar_LeftClickAbsolutePosition:
        return 0;
    case SH_ScrollView_FrameOnlyAroundContents:
        return 0;
    case SH_Widget_Animation_Duration:
        return 0;
#ifdef Q_OS_MACOS
    // [mac-1] the classic (Windows) behaviour, not what the macOS platform theme suggests
    case SH_DialogButtonLayout:
        return int(QDialogButtonBox::WinLayout);   // OK / Cancel, not Cancel / OK
    case SH_MessageBox_CenterButtons:
        return 0;
    case SH_ScrollBar_Transient:
        return 0;   // classic scroll bars, never overlay ones
    case SH_Menu_FlashTriggeredItem:
    case SH_Menu_FadeOutOnHide:
    case SH_ComboBox_UseNativePopup:
    case SH_FocusFrame_AboveWidget:
        return 0;
    case SH_TabBar_Alignment:
        return int(Qt::AlignLeft);
#endif
    default:
        return QProxyStyle::styleHint(h, opt, w, ret);
    }
}

void ClassicStyle::drawPrimitive(PrimitiveElement pe, const QStyleOption *opt, QPainter *p, const QWidget *w) const
{
    if (drawFlatPrimitive(pe, opt, p, w))   // [theme-1]
        return;
    switch (pe) {
    case PE_PanelButtonCommand:
    case PE_PanelButtonBevel:
    case PE_PanelButtonTool: {
        QRect r = opt->rect;
        const bool sunken = opt->state & State_Sunken;
        const bool on = opt->state & State_On;
        // [qa-1] Win32 default push button (dialog OK / Continue / Yes): 1-px black frame, bevel inside;
        // pressed = black frame + flat 1-px shadow frame (dialog_close_prompt / dialog_chat_warning refs)
        const auto *btn = qstyleoption_cast<const QStyleOptionButton *>(opt);
        if (pe == PE_PanelButtonCommand && btn && (btn->features & QStyleOptionButton::DefaultButton) && !on) {
            draw::edge(p, r, Text, Text);
            r = draw::inset(r, 1);
            if (sunken) {
                p->fillRect(r, Face);
                draw::edge(p, r, Shadow, Shadow);
                return;
            }
        }
        if (on && !sunken) {
            // latched toggle: 2-px sunken edge + 50 % dither face (UI_SPEC §1.3.4)
            draw::dither(p, draw::inset(r, 2), Light, Face);
            draw::edge(p, r, DarkShadow, Light);
            draw::edge(p, draw::inset(r, 1), Shadow, Face);
        } else if (sunken) {
            p->fillRect(draw::inset(r, 2), Face);
            draw::buttonPressed(p, r);
        } else {
            p->fillRect(draw::inset(r, 2), opt->palette.button());
            draw::buttonRaised(p, r);
        }
        return;
    }
    case PE_FrameDefaultButton:
        return;
    case PE_IndicatorCheckBox:
    case PE_IndicatorItemViewItemCheck:
        if (isScaled()) {   // [ui-e] 2-line sunken box + a check mark drawn at the scaled size
            const QRect r = opt->rect;
            const bool enabled = opt->state & State_Enabled;
            const bool down = opt->state & State_Sunken;
            p->fillRect(draw::inset(r, 2), enabled && !down ? opt->palette.base() : opt->palette.button());
            draw::fieldSunken(p, r);
            if (opt->state & (State_On | State_NoChange)) {
                const QColor c = !enabled || (opt->state & State_NoChange) ? QColor(DisabledText) : QColor(Text);
                const QRect in = draw::inset(r, 2);
                const double u = in.width() / 9.0;   // the classic 7×7 check in a 9×9 field
                const QPointF o = in.topLeft();
                QPolygonF poly;
                poly << o + QPointF(1 * u, 3.5 * u) << o + QPointF(3.5 * u, 6 * u) << o + QPointF(8 * u, 1.5 * u)
                     << o + QPointF(8 * u, 4 * u) << o + QPointF(3.5 * u, 8.5 * u) << o + QPointF(1 * u, 6 * u);
                p->save();
                p->setRenderHint(QPainter::Antialiasing, true);
                p->setPen(Qt::NoPen);
                p->setBrush(c);
                p->drawPolygon(poly);
                p->restore();
            }
            return;
        }
        break;
    case PE_IndicatorRadioButton:
        if (isScaled()) {   // [ui-e] the classic two-ring radio at the scaled size
            const QRectF r = QRectF(opt->rect).adjusted(0.5, 0.5, -0.5, -0.5);
            const double t = uiLine();
            p->save();
            p->setRenderHint(QPainter::Antialiasing, true);
            auto arc = [&](const QRectF &rr, const QColor &tl, const QColor &br) {
                p->setPen(QPen(tl, t, Qt::SolidLine, Qt::FlatCap));
                p->drawArc(rr, 45 * 16, 180 * 16);
                p->setPen(QPen(br, t, Qt::SolidLine, Qt::FlatCap));
                p->drawArc(rr, 225 * 16, 180 * 16);
            };
            const double h = t / 2.0;
            p->setPen(Qt::NoPen);
            p->setBrush((opt->state & State_Enabled) && !(opt->state & State_Sunken) ? opt->palette.base() : opt->palette.button());
            p->drawEllipse(r.adjusted(t, t, -t, -t));
            arc(r.adjusted(h, h, -h, -h), Shadow, Light);
            arc(r.adjusted(t + h, t + h, -t - h, -t - h), DarkShadow, Face);
            if (opt->state & State_On) {
                const double d = r.width() * 4.0 / 12.0;
                p->setPen(Qt::NoPen);
                p->setBrush((opt->state & State_Enabled) ? QColor(Text) : QColor(DisabledText));
                p->drawEllipse(QRectF(r.center().x() - d / 2, r.center().y() - d / 2, d, d));
            }
            p->restore();
            return;
        }
        break;
    case PE_FrameGroupBox:
        if (isScaled()) {   // [ui-e] etched frame, one line = uiLine()
            const QRect r = opt->rect;
            const int t = uiLine();
            draw::edge(p, r.adjusted(0, 0, -t, -t), Shadow, Shadow);
            draw::edge(p, r.adjusted(t, t, 0, 0), Light, Light);
            draw::edge(p, r.adjusted(t, t, -t, -t), Shadow, Light);
            return;
        }
        break;
    case PE_IndicatorBranch:
        if (isScaled()) {   // [ui-e] Win32 tree decoration (dotted lines, [+] box) at the scaled size
            const QRect r = opt->rect;
            const int t = uiLine();
            int b = S(9);
            if (!(b & 1))
                ++b;
            const int cx = r.left() + (r.width() - t) / 2, cy = r.top() + (r.height() - t) / 2;
            const QColor lc(Shadow);
            auto dotsV = [&](int y0, int y1) {
                for (int y = y0; y <= y1; ++y)
                    if (((y / t) & 1) == 0)
                        p->fillRect(QRect(cx, y, t, 1), lc);
            };
            auto dotsH = [&](int x0, int x1) {
                for (int x = x0; x <= x1; ++x)
                    if (((x / t) & 1) == 0)
                        p->fillRect(QRect(x, cy, 1, t), lc);
            };
            if (opt->state & State_Item)
                dotsH(cx, r.right());
            if (opt->state & State_Sibling)
                dotsV(r.top(), r.bottom());
            else if (opt->state & State_Item)
                dotsV(r.top(), cy);
            if (opt->state & State_Children) {
                const QRect box(r.left() + (r.width() - b) / 2, r.top() + (r.height() - b) / 2, b, b);
                p->fillRect(box, opt->palette.base());
                draw::edge(p, box, Shadow, Shadow);
                const int arm = b - 4 * t;
                const int mx = box.left() + (b - t) / 2, my = box.top() + (b - t) / 2;
                p->fillRect(QRect(box.left() + 2 * t, my, arm, t), Text);
                if (!(opt->state & State_Open))
                    p->fillRect(QRect(mx, box.top() + 2 * t, t, arm), Text);
            }
            return;
        }
        break;
    case PE_IndicatorMenuCheckMark:
        if (isScaled()) {
            const QRect r = opt->rect;
            const double u = qMin(r.width(), r.height()) / 12.0;
            const QPointF o(r.center().x() - 6 * u, r.center().y() - 6 * u);
            QPolygonF poly;
            poly << o + QPointF(3 * u, 5.5 * u) << o + QPointF(5 * u, 7.5 * u) << o + QPointF(9.5 * u, 3 * u)
                 << o + QPointF(9.5 * u, 5.5 * u) << o + QPointF(5 * u, 10 * u) << o + QPointF(3 * u, 8 * u);
            p->save();
            p->setRenderHint(QPainter::Antialiasing, true);
            p->setPen(Qt::NoPen);
            p->setBrush((opt->state & State_On) ? opt->palette.highlightedText() : opt->palette.buttonText());
            if (!(opt->state & State_Enabled))
                p->setBrush(QColor(DisabledText));
            p->drawPolygon(poly);
            p->restore();
            return;
        }
        break;
    case PE_FrameMenu:
    case PE_PanelMenu: {
        const QRect r = opt->rect;
        if (pe == PE_PanelMenu)
            p->fillRect(r, Face);
        // EDGE_RAISED: outer 3D-light/dark-shadow, inner white/shadow
        draw::edge(p, r, Face, DarkShadow);
        draw::edge(p, draw::inset(r, 1), Light, Shadow);
        return;
    }
    case PE_PanelTipLabel: {
        p->fillRect(opt->rect, Info);
        draw::edge(p, opt->rect, Text, Text);
        return;
    }
    case PE_FrameLineEdit:
    case PE_Frame: {
        draw::fieldSunken(p, opt->rect);
        return;
    }
    case PE_PanelLineEdit: {
        if (const auto *f = qstyleoption_cast<const QStyleOptionFrame *>(opt)) {
            if (f->lineWidth > 0) {
                p->fillRect(draw::inset(opt->rect, 2), opt->palette.brush(QPalette::Base));
                draw::fieldSunken(p, opt->rect);
                return;
            }
        }
        p->fillRect(opt->rect, opt->palette.brush(QPalette::Base));
        return;
    }
    case PE_PanelItemViewRow:
    case PE_PanelItemViewItem:
        // MxListView paints its own row backgrounds (black / #808080 selection)
        if (w && w->inherits("mx::ui::MxListView"))
            return;
        break;
    case PE_FrameFocusRect: {
        // item views never show a focus rectangle (the original WinMX lists don't)
        if (w && qobject_cast<const QAbstractItemView *>(w))
            return;
        if (w && w->inherits("QAbstractItemView"))
            return;
        // [ui-b] QTreeView::drawRow draws the row focus rect without passing the widget
        if (!w && opt->styleObject && opt->styleObject->inherits("QAbstractItemView"))
            return;
        break;
    }
    case PE_IndicatorHeaderArrow: {
        // Win2000-style embossed triangle: shadow on the left edge, white on the right edge.
        const auto *hdr = qstyleoption_cast<const QStyleOptionHeader *>(opt);
        if (!hdr)
            break;
        const QRect r = opt->rect;
        const int cx = r.center().x(), cy = r.center().y();
        // The Windows convention: ascending (A to Z, small to large) points up, descending points
        // down. QHeaderView reports ascending as "SortDown" (Qt's own styles draw it the other way
        // round), so the triangle points up for SortDown.
        const bool up = hdr->sortIndicator == QStyleOptionHeader::SortDown;
        // 7 wide, 4 tall; [ui-e] at larger scales every pixel is a t×t block (the arrow stays an arrow)
        const int t = uiLine();
        for (int i = 0; i < 4; ++i) {
            const int y = up ? cy - 2 * t + i * t : cy + t - i * t;
            const int half = i * t;   // 0..3
            p->fillRect(QRect(cx - half, y, t, t), Shadow);
            p->fillRect(QRect(cx + half, y, t, t), Light);
        }
        const int baseY = up ? cy + t : cy - 2 * t;
        p->fillRect(QRect(cx - 3 * t, baseY, 7 * t, t), up ? Light : Shadow);
        return;
    }
    default:
        break;
    }
    QProxyStyle::drawPrimitive(pe, opt, p, w);
}

// [ui-e] menu items at interface scales above 100 %: the layout of Qt's Windows style (check column,
// margins, sub-menu arrow, embossed disabled text) with every constant scaled
namespace {
constexpr int kItemFrame = 2, kItemHMargin = 3, kItemVMargin = 2, kArrowHMargin = 6, kRightBorder = 15,
              kCheckWidth = 12, kTabSpacing = 20;
}

QSize ClassicStyle::scaledMenuItemSize(const QStyleOptionMenuItem *mi, const QSize &contents) const
{
    if (mi->menuItemType == QStyleOptionMenuItem::Separator)
        return QSize(S(10), S(9));
    const QFontMetrics fm(mi->font);
    QString text = mi->text;
    const qsizetype tab = text.indexOf(QLatin1Char('\t'));
    int w = fm.horizontalAdvance(stripMnemonics(text).replace(QLatin1Char('\t'), QLatin1Char(' ')));
    w = qMax(w, contents.width());
    if (tab >= 0)
        w += S(kTabSpacing);
    else if (mi->menuItemType == QStyleOptionMenuItem::SubMenu)
        w += 2 * S(kArrowHMargin);
    const int checkcol = qMax(mi->maxIconWidth, S(kCheckWidth));
    w += checkcol + S(kRightBorder) + S(10) + 2 * S(kItemFrame);
    const int h = qMax(S(17), fm.height() + 2 * S(kItemVMargin));
    return QSize(w, h);
}

void ClassicStyle::drawScaledMenuItem(const QStyleOptionMenuItem *mi, QPainter *p, const QWidget *w) const
{
    const QRect r = mi->rect;
    const int x = r.x(), y = r.y(), wd = r.width(), h = r.height();
    const bool dis = !(mi->state & State_Enabled);
    const bool act = mi->state & State_Selected;
    const int t = uiLine();
    const bool fl = draw::flat();   // [theme-1] flat menus: the menu colour, a round selection, no embossed text
    if (fl) {
        p->fillRect(r, Menu);
        if (act)
            draw::panel(p, r.adjusted(S(2), 0, -S(2), 0), mi->palette.highlight().color(), QColor(), draw::radius(), 0);
    } else {
        p->fillRect(r, act ? mi->palette.brush(QPalette::Highlight) : mi->palette.brush(QPalette::Button));
    }
    if (mi->menuItemType == QStyleOptionMenuItem::Separator) {
        const int yoff = y + h / 2 - t;
        p->fillRect(QRect(x + S(2), yoff, wd - S(6), t), fl ? Border : Shadow);
        if (!fl)
            p->fillRect(QRect(x + S(2), yoff + t, wd - S(6), t), Light);
        return;
    }
    const int checkcol = qMax(mi->maxIconWidth, S(kCheckWidth));
    const QColor fg = dis ? QColor(DisabledText) : act ? mi->palette.highlightedText().color()
                                                 : fl ? QColor(MenuText) : mi->palette.buttonText().color();
    if (mi->checkType != QStyleOptionMenuItem::NotCheckable && mi->checked) {
        const QRect cr(x + S(kItemFrame), y + S(kItemFrame), checkcol - 2 * S(kItemFrame) + S(4), h - 2 * S(kItemFrame));
        if (mi->checkType == QStyleOptionMenuItem::Exclusive) {
            const double d = S(5) + 0.5;
            p->save();
            p->setRenderHint(QPainter::Antialiasing, true);
            p->setPen(Qt::NoPen);
            p->setBrush(fg);
            p->drawEllipse(QRectF(x + S(7), cr.center().y() - d / 2 + 0.5, d, d));
            p->restore();
        } else {
            QStyleOptionMenuItem c = *mi;
            c.rect = cr;
            c.state = dis ? State_None : State_Enabled;
            if (act)
                c.state |= State_On;
            drawPrimitive(PE_IndicatorMenuCheckMark, &c, p, w);
        }
    } else if (!mi->icon.isNull()) {
        const int is = S(16);
        const QPixmap pm = mi->icon.pixmap(QSize(is, is), dis ? QIcon::Disabled : QIcon::Normal);
        p->drawPixmap(x + (checkcol + 2 * S(kItemFrame) - pm.width()) / 2, y + (h - pm.height()) / 2, pm);
    }
    const int xm = S(kItemFrame) + checkcol + S(kItemHMargin);
    QString text = mi->text;
    QString shortcut;
    const qsizetype tab = text.indexOf(QLatin1Char('\t'));
    if (tab >= 0) {
        shortcut = text.mid(tab + 1);
        text = text.left(tab);
    }
    text = stripMnemonics(text);   // [iss-13] "&&" is a '&' (an entry named by outside text)
    QFont f = mi->font;
    if (mi->menuItemType == QStyleOptionMenuItem::DefaultItem)
        f.setBold(true);
    p->save();
    p->setFont(f);
    const QRect tr(x + xm, y + S(kItemVMargin), wd - xm - S(kRightBorder) - mi->reservedShortcutWidth + 1, h - 2 * S(kItemVMargin));
    const QRect sr(tr.right() + 1, tr.top(), r.right() - tr.right() - S(kRightBorder), tr.height());
    const int flags = Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine | Qt::TextDontClip;
    if (dis && !act && !fl) {
        p->setPen(Light);
        p->drawText(tr.translated(t, t), flags, text);
        if (!shortcut.isEmpty())
            p->drawText(sr.translated(t, t), flags, shortcut);
    }
    p->setPen(fg);
    p->drawText(tr, flags, text);
    if (!shortcut.isEmpty())
        p->drawText(sr, flags, shortcut);
    p->restore();
    if (mi->menuItemType == QStyleOptionMenuItem::SubMenu) {
        // solid right-pointing triangle
        const int dim = qMax(S(4), (h - 2 * S(kItemFrame)) / 2);
        const int ax = x + wd - S(kArrowHMargin) - S(kItemFrame) - dim / 2;
        const int ay = y + h / 2;
        const int half = dim / 2;
        p->save();
        p->setPen(Qt::NoPen);
        p->setBrush(fg);
        p->drawPolygon(QPolygon({QPoint(ax, ay - half), QPoint(ax + half, ay), QPoint(ax, ay + half)}));
        p->restore();
    }
}

void ClassicStyle::drawControl(ControlElement ce, const QStyleOption *opt, QPainter *p, const QWidget *w) const
{
    if (drawFlatControl(ce, opt, p, w))   // [theme-1]
        return;
    switch (ce) {
    case CE_HeaderSection: {
        const QRect r = opt->rect;
        p->fillRect(r, Face);
        if (opt->state & State_Sunken) {
            draw::edge(p, r, Shadow, Shadow);
        } else {
            draw::edge(p, r, Light, DarkShadow);
            draw::edge(p, draw::inset(r, 1), Face, Shadow);
        }
        return;
    }
    case CE_HeaderLabel: {
        const auto *h = qstyleoption_cast<const QStyleOptionHeader *>(opt);
        if (!h)
            break;
        QRect r = h->rect.adjusted(S(6), 0, -S(6), 0);
        if (h->state & State_Sunken)
            r.translate(uiLine(), uiLine());
        const QFontMetrics fm(p->font());
        const QString t = fmt::elide(h->text, fm, r.width());
        p->setPen(opt->palette.color(QPalette::ButtonText));
        draw::text(p, r, int(h->textAlignment & Qt::AlignHorizontal_Mask), t);
        return;
    }
    case CE_Header: {
        const auto *h = qstyleoption_cast<const QStyleOptionHeader *>(opt);
        if (!h)
            break;
        drawControl(CE_HeaderSection, h, p, w);
        QStyleOptionHeader sub = *h;
        sub.rect = h->rect;
        if (h->sortIndicator != QStyleOptionHeader::None) {
            // make room for the arrow
            const int aw = S(12);
            QStyleOptionHeader arrow = *h;
            if (h->textAlignment & Qt::AlignRight) {
                arrow.rect = QRect(h->rect.left() + S(3), h->rect.top(), aw, h->rect.height());
            } else {
                const QFontMetrics fm(p->font());
                const int tw = fm.horizontalAdvance(h->text);
                const int x = qMin(h->rect.left() + S(5) + tw + S(4), h->rect.right() - aw - S(2));
                arrow.rect = QRect(x, h->rect.top(), aw, h->rect.height());
                sub.rect.setRight(x - 1 + S(5));
            }
            drawPrimitive(PE_IndicatorHeaderArrow, &arrow, p, w);
            if (h->textAlignment & Qt::AlignRight)
                sub.rect.setLeft(h->rect.left() + aw);
        }
        drawControl(CE_HeaderLabel, &sub, p, w);
        return;
    }
    case CE_PushButtonLabel: {
        if (const auto *b = qstyleoption_cast<const QStyleOptionButton *>(opt)) {
            QStyleOptionButton c = *b;
            if ((c.state & (State_On | State_Sunken)) && !draw::flat()) // pressed / latched buttons shift their text
                c.rect.translate(uiLine(), uiLine());
            if (!c.icon.isNull() || c.text.contains(QLatin1Char('\n'))) {
                QProxyStyle::drawControl(ce, &c, p, w);
                return;
            }
            // single-line label: centred; 1 px above the generic baseline of the contents rect
            // (measured on the native references for 19-, 21- and 42-px buttons)
            const QRect br = c.rect;
            const QString t = stripMnemonics(c.text);
            p->setFont(fitFont(p->font(), t, br.width() - 2 * uiLine()));   // [qa-2] scaled only
            const QFontMetrics fm(p->font());
            const int x = br.left() + (br.width() - fm.horizontalAdvance(t)) / 2;
            const int y = fm.ascent() <= 11 && fm.height() <= 13 ? draw::baselineFor(br.top(), br.height()) - 1
                                                                 : br.top() + (br.height() - fm.height()) / 2 + fm.ascent();
            if (!(c.state & State_Enabled)) {
                if (!draw::flat()) {   // [theme-1] the embossed text of the classic look
                    p->setPen(Light);
                    p->drawText(QPoint(x + uiLine(), y + uiLine()), t);
                }
                p->setPen(DisabledText);
            } else {
                p->setPen(c.palette.color(QPalette::ButtonText));
            }
            p->drawText(QPoint(x, y), t);
            return;
        }
        break;
    }
    case CE_RadioButtonLabel:
    case CE_CheckBoxLabel: {
        // single-line labels at the explicit classic WinMX baseline (identical on every font engine)
        const auto *b = qstyleoption_cast<const QStyleOptionButton *>(opt);
        if (b && b->icon.isNull() && !b->text.contains(QLatin1Char('\n'))) {
            QString t = b->text;
            t.remove(QLatin1Char('&'));
            const QFont keep = p->font();   // [qa-2] scaled: shrink a little rather than cut the text
            p->setFont(fitFont(keep, t, b->rect.width()));
            if (!(b->state & State_Enabled)) {
                if (!draw::flat()) {
                    p->setPen(Light);
                    draw::text(p, b->rect.translated(uiLine(), uiLine()), Qt::AlignLeft, t);
                }
                p->setPen(DisabledText);
            } else {
                p->setPen(b->palette.color(QPalette::WindowText));
            }
            draw::text(p, b->rect, Qt::AlignLeft, t);
            p->setFont(keep);
            return;
        }
        break;
    }
    case CE_MenuItem: {
        // exclusive choices show the classic radio bullet instead of a check mark (UI_SPEC §1.7)
        const auto *mi = qstyleoption_cast<const QStyleOptionMenuItem *>(opt);
        if (mi && (isScaled() || draw::flat())) {   // [ui-e] Qt's Windows style uses fixed pixel constants for menus
            drawScaledMenuItem(mi, p, w);
            return;
        }
        if (mi && mi->checkType == QStyleOptionMenuItem::Exclusive && mi->checked) {
            QStyleOptionMenuItem c = *mi;
            c.checked = false;
            QProxyStyle::drawControl(ce, &c, p, w);
            const bool hi = (mi->state & State_Selected) && (mi->state & State_Enabled);
            const QColor col = !(mi->state & State_Enabled) ? DisabledText : hi ? Light : Text;
            static const char *dot[] = {".###.", "#####", "#####", "#####", ".###."};
            const int x0 = mi->rect.left() + 7, y0 = mi->rect.top() + (mi->rect.height() - 5) / 2;
            for (int y = 0; y < 5; ++y)
                for (int x = 0; x < 5; ++x)
                    if (dot[y][x] == '#')
                        p->fillRect(QRect(x0 + x, y0 + y, 1, 1), col);
            return;
        }
        break;
    }
    default:
        break;
    }
    QProxyStyle::drawControl(ce, opt, p, w);
}

void ClassicStyle::drawComplexControl(ComplexControl cc, const QStyleOptionComplex *opt, QPainter *p, const QWidget *w) const
{
    if (drawFlatComplex(cc, opt, p, w))   // [theme-1]
        return;
    QProxyStyle::drawComplexControl(cc, opt, p, w);
}

QSize ClassicStyle::sizeFromContents(ContentsType ct, const QStyleOption *opt, const QSize &size, const QWidget *w) const
{
    switch (ct) {
    case CT_CheckBox:
    case CT_RadioButton: {
        QSize s = QProxyStyle::sizeFromContents(ct, opt, size, w);
        s.rheight() += g_tallerIndicatorRows;   // [lang-5] tests only, 0 in the program
        return s;
    }
    case CT_HeaderSection: {
        QSize s = QProxyStyle::sizeFromContents(ct, opt, size, w);
        s.setHeight(S(17));
        return s;
    }
    case CT_MenuItem: {
        if (isScaled() || draw::flat())
            if (const auto *mi = qstyleoption_cast<const QStyleOptionMenuItem *>(opt))
                return scaledMenuItemSize(mi, size);
        QSize s = QProxyStyle::sizeFromContents(ct, opt, size, w);
        if (const auto *mi = qstyleoption_cast<const QStyleOptionMenuItem *>(opt)) {
            if (mi->menuItemType == QStyleOptionMenuItem::Separator)
                s.setHeight(9);
            else
                s.setHeight(17);
        }
        return s;
    }
    default:
        return QProxyStyle::sizeFromContents(ct, opt, size, w);
    }
}

QRect ClassicStyle::subControlRect(ComplexControl cc, const QStyleOptionComplex *opt, SubControl sc, const QWidget *w) const
{
    static thread_local bool narrowing = false;
    if (g_narrowerComboFields > 0 && !narrowing && cc == CC_ComboBox && sc == SC_ComboBoxEditField) {   // [small-613] tests only
        narrowing = true;
        QRect r = subControlRect(cc, opt, sc, w);
        narrowing = false;
        if (opt->direction == Qt::RightToLeft)
            r.setLeft(r.left() + g_narrowerComboFields);
        else
            r.setRight(r.right() - g_narrowerComboFields);
        return r;
    }
    // [theme-1] thin scroll bars have no arrow buttons: the groove is the whole bar
    if (cc == CC_ScrollBar && themes::shape().thinScrollBar) {
        if (const auto *sb = qstyleoption_cast<const QStyleOptionSlider *>(opt)) {
            const QRect r = sb->rect;
            const bool hor = sb->orientation == Qt::Horizontal;
            const int len = hor ? r.width() : r.height();
            // 64 bits: maximum - minimum overflows an int for a range such as INT_MIN ... INT_MAX
            const qint64 range = qint64(sb->maximum) - sb->minimum;
            const qint64 page = qMax<qint64>(0, sb->pageStep);
            int slen = range > 0 ? int(page * len / (range + page)) : len;
            slen = qBound(qMin(len, pixelMetric(PM_ScrollBarSliderMin, sb, w)), slen, len);
            const int start = sliderPositionFromValue(sb->minimum, sb->maximum, sb->sliderPosition, len - slen, sb->upsideDown);
            auto seg = [&](int a, int b) { return hor ? QRect(r.left() + a, r.top(), b - a, r.height()) : QRect(r.left(), r.top() + a, r.width(), b - a); };
            QRect out;
            switch (sc) {
            case SC_ScrollBarGroove: out = r; break;
            case SC_ScrollBarSlider: out = seg(start, start + slen); break;
            case SC_ScrollBarSubPage: out = seg(0, start); break;
            case SC_ScrollBarAddPage: out = seg(start + slen, len); break;
            default: out = QRect(); break;   // SubLine, AddLine, First, Last: none
            }
            return out.isNull() ? out : visualRect(sb->direction, r, out);
        }
    }
    // [qa-2] Qt's Windows style gives the combo box arrow button a fixed 16 px: at 250 % that was a
    // sliver with a 7-px arrow next to a 51-px tall field. Scaled: S(16) wide (the arrow scales with it)
    if (cc == CC_ComboBox && isScaled() && (sc == SC_ComboBoxArrow || sc == SC_ComboBoxEditField)) {
        if (const auto *cb = qstyleoption_cast<const QStyleOptionComboBox *>(opt)) {
            const QRect r = cb->rect;
            const int f = cb->frame ? 2 * uiLine() : 0;
            const int aw = qMin(S(16), r.width() / 2);
            const QRect arrow(r.right() - f - aw + 1, r.top() + f, aw, r.height() - 2 * f);
            if (sc == SC_ComboBoxArrow)
                return visualRect(cb->direction, r, arrow);
            const int m = f + uiLine();
            return visualRect(cb->direction, r, QRect(r.left() + m, r.top() + m, arrow.left() - r.left() - m - uiLine(), r.height() - 2 * m));
        }
    }
    return QProxyStyle::subControlRect(cc, opt, sc, w);
}

QRect ClassicStyle::subElementRect(SubElement se, const QStyleOption *opt, const QWidget *w) const
{
    return QProxyStyle::subElementRect(se, opt, w);
}

// ------------------------------------------------------------------------- [theme-1] the flat shape
// A theme with [shape] bevel = flat replaces every bevel by an outline ("border", "radius"), header = flat
// draws the list headers without bevels, scrollbar = thin draws narrow bars without arrows. Everything
// Qt's Windows style would draw with a bevel is drawn here, so no widget is left half-themed. The
// Classic theme never reaches these functions (they return false at once).

namespace {
void flatArrow(QPainter *p, const QRect &r, Qt::ArrowType dir, const QColor &c)
{
    // a small open chevron, centred, about a third of the box
    const double s = qMax(3.0, qMin(r.width(), r.height()) / 4.0);
    const QPointF m = QRectF(r).center();
    QPolygonF pts;
    switch (dir) {
    case Qt::UpArrow: pts << m + QPointF(-s, s / 2) << m + QPointF(0, -s / 2) << m + QPointF(s, s / 2); break;
    case Qt::DownArrow: pts << m + QPointF(-s, -s / 2) << m + QPointF(0, s / 2) << m + QPointF(s, -s / 2); break;
    case Qt::LeftArrow: pts << m + QPointF(s / 2, -s) << m + QPointF(-s / 2, 0) << m + QPointF(s / 2, s); break;
    default: pts << m + QPointF(-s / 2, -s) << m + QPointF(s / 2, 0) << m + QPointF(-s / 2, s); break;
    }
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setPen(QPen(c, qMax(1.2, 1.4 * uiLine()), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p->setBrush(Qt::NoBrush);
    p->drawPolyline(pts);
    p->restore();
}

QColor pressedOf(const QColor &c)
{
    return draw::mix(c, chrome::Text, 0.18);
}

QColor hoverOf(const QColor &c)
{
    return draw::mix(c, chrome::Accent, 0.12);
}
} // namespace

bool ClassicStyle::drawFlatPrimitive(PrimitiveElement pe, const QStyleOption *opt, QPainter *p, const QWidget *w) const
{
    const themes::Shape &sh = themes::shape();
    if (pe == PE_IndicatorHeaderArrow && sh.flatHeader) {
        const auto *hdr = qstyleoption_cast<const QStyleOptionHeader *>(opt);
        if (!hdr)
            return false;
        const bool up = hdr->sortIndicator == QStyleOptionHeader::SortDown;   // see the classic arrow
        flatArrow(p, opt->rect, up ? Qt::UpArrow : Qt::DownArrow, opt->palette.color(QPalette::ButtonText));
        return true;
    }
    if (!sh.flat)
        return false;
    const int bw = draw::borderWidth();
    const int rad = draw::radius();
    const bool enabled = opt->state & State_Enabled;
    switch (pe) {
    case PE_PanelButtonCommand:
    case PE_PanelButtonBevel:
    case PE_PanelButtonTool: {
        const bool sunken = opt->state & State_Sunken;
        const bool on = opt->state & State_On;
        const auto *btn = qstyleoption_cast<const QStyleOptionButton *>(opt);
        const bool def = pe == PE_PanelButtonCommand && btn && (btn->features & QStyleOptionButton::DefaultButton);
        QColor fill = opt->palette.color(QPalette::Button);
        if (on)
            fill = SelectedTab;
        if (sunken)
            fill = pressedOf(fill);
        else if (enabled && (opt->state & State_MouseOver))
            fill = hoverOf(fill);
        const QColor border = !enabled ? draw::mix(Border, Face, 0.5) : (def || on || sunken) ? QColor(Accent) : QColor(Border);
        draw::panel(p, opt->rect, fill, border, rad, def ? bw + uiLine() : bw);
        return true;
    }
    case PE_FrameDefaultButton:
        return true;
    case PE_IndicatorCheckBox:
    case PE_IndicatorItemViewItemCheck: {
        const QRect r = opt->rect;
        const bool on = opt->state & (State_On | State_NoChange);
        const QColor acc = enabled ? QColor(Accent) : QColor(DisabledText);
        draw::panel(p, r, on ? acc : opt->palette.color(QPalette::Base), on ? acc : draw::mix(Border, Text, 0.35), qMin(rad, S(3)), bw);
        if (opt->state & State_NoChange) {
            p->fillRect(QRect(r.left() + r.width() / 4, r.center().y() - uiLine() / 2, r.width() / 2, qMax(1, uiLine() + 1)), HighlightText);
        } else if (opt->state & State_On) {
            const QRectF in = QRectF(r).adjusted(r.width() * 0.22, r.height() * 0.22, -r.width() * 0.22, -r.height() * 0.22);
            QPolygonF tick;
            tick << QPointF(in.left(), in.top() + in.height() * 0.55) << QPointF(in.left() + in.width() * 0.38, in.bottom())
                 << QPointF(in.right(), in.top() + in.height() * 0.08);
            p->save();
            p->setRenderHint(QPainter::Antialiasing, true);
            p->setPen(QPen(HighlightText, qMax(1.5, 1.6 * uiLine()), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p->drawPolyline(tick);
            p->restore();
        }
        return true;
    }
    case PE_IndicatorRadioButton: {
        const QRectF r = QRectF(opt->rect).adjusted(0.5, 0.5, -0.5, -0.5);
        const bool on = opt->state & State_On;
        const QColor acc = enabled ? QColor(Accent) : QColor(DisabledText);
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        p->setPen(QPen(on ? acc : draw::mix(Border, Text, 0.35), bw));
        p->setBrush(opt->palette.color(QPalette::Base));
        p->drawEllipse(r.adjusted(bw / 2.0, bw / 2.0, -bw / 2.0, -bw / 2.0));
        if (on) {
            const double d = r.width() * 0.45;
            p->setPen(Qt::NoPen);
            p->setBrush(acc);
            p->drawEllipse(QRectF(r.center().x() - d / 2, r.center().y() - d / 2, d, d));
        }
        p->restore();
        return true;
    }
    case PE_FrameGroupBox:
        draw::outline(p, opt->rect, Border, rad, uiLine());
        return true;
    case PE_FrameMenu:
    case PE_PanelMenu:
        draw::panel(p, opt->rect, pe == PE_PanelMenu ? QColor(Menu) : QColor(), Border, rad, uiLine());
        return true;
    case PE_PanelTipLabel:
        draw::panel(p, opt->rect, Info, Border, rad, uiLine());
        return true;
    case PE_FrameLineEdit:
        draw::outline(p, opt->rect, (opt->state & State_HasFocus) ? QColor(Accent) : QColor(Border), rad, bw);
        return true;
    case PE_PanelLineEdit: {
        const auto *f = qstyleoption_cast<const QStyleOptionFrame *>(opt);
        if (f && f->lineWidth > 0) {
            const QColor border = (opt->state & State_HasFocus) && enabled ? QColor(Accent) : QColor(Border);
            draw::panel(p, opt->rect, opt->palette.color(enabled ? QPalette::Active : QPalette::Disabled, QPalette::Base), border, rad, bw);
        } else {
            p->fillRect(opt->rect, opt->palette.brush(QPalette::Base));
        }
        return true;
    }
    case PE_Frame:
        draw::fieldSunken(p, opt->rect, opt->palette.color(QPalette::Base));
        return true;
    case PE_FrameFocusRect: {
        // buttons, check boxes, radio buttons: the default button / accent outline shows the focus
        if (w && (qobject_cast<const QAbstractButton *>(w) || w->inherits("QAbstractItemView")))
            return true;
        if (!w && opt->styleObject && opt->styleObject->inherits("QAbstractItemView"))
            return true;
        draw::outline(p, opt->rect, Accent, qMin(rad, S(2)), uiLine());
        return true;
    }
    case PE_IndicatorArrowUp:
    case PE_IndicatorArrowDown:
    case PE_IndicatorArrowLeft:
    case PE_IndicatorArrowRight: {
        const Qt::ArrowType a = pe == PE_IndicatorArrowUp ? Qt::UpArrow : pe == PE_IndicatorArrowDown ? Qt::DownArrow
                              : pe == PE_IndicatorArrowLeft ? Qt::LeftArrow : Qt::RightArrow;
        flatArrow(p, opt->rect, a, enabled ? opt->palette.color(QPalette::ButtonText) : QColor(DisabledText));
        return true;
    }
    default:
        return false;
    }
}

bool ClassicStyle::drawFlatControl(ControlElement ce, const QStyleOption *opt, QPainter *p, const QWidget *w) const
{
    const themes::Shape &sh = themes::shape();
    if (ce == CE_HeaderSection && sh.flatHeader) {
        const QRect r = opt->rect;
        const int t = uiLine();
        p->fillRect(r, (opt->state & State_Sunken) ? pressedOf(Face) : QColor(Face));
        p->fillRect(QRect(r.right() - t + 1, r.top() + S(3), t, r.height() - S(6)), Border);   // between sections
        p->fillRect(QRect(r.left(), r.bottom() - t + 1, r.width(), t), Border);                  // under the header
        return true;
    }
    if (!sh.flat)
        return false;
    const int rad = draw::radius();
    switch (ce) {
    case CE_ProgressBarGroove:
        draw::panel(p, opt->rect, opt->palette.color(QPalette::Base), Border, rad, draw::borderWidth());
        return true;
    case CE_ProgressBarContents: {
        const auto *pb = qstyleoption_cast<const QStyleOptionProgressBar *>(opt);
        if (!pb)
            return false;
        const QRect r = draw::inset(opt->rect, 1);
        const qint64 range = qint64(pb->maximum) - pb->minimum;
        if (range <= 0) {   // busy: a moving third
            const int x = int((QDateTime::currentMSecsSinceEpoch() / 8) % qMax(1, r.width()));
            draw::panel(p, QRect(r.left() + x - r.width() / 6, r.top(), r.width() / 3, r.height()).intersected(r), Accent, QColor(), rad, 0);
            return true;
        }
        const int wpx = int((qint64(pb->progress) - pb->minimum) * r.width() / range);
        if (wpx > 0)
            draw::panel(p, QRect(r.left(), r.top(), wpx, r.height()), Accent, QColor(), rad, 0);
        return true;
    }
    case CE_SizeGrip: {
        const QRect r = opt->rect;
        const int d = qMax(2, S(2));
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j <= i; ++j)
                p->fillRect(QRect(r.right() - S(3) - j * S(4), r.bottom() - S(3) - (i - j) * S(4), d, d), Border);
        return true;
    }
    case CE_Splitter:
        p->fillRect(opt->rect, Face);
        return true;
    case CE_ShapedFrame: {
        const auto *f = qstyleoption_cast<const QStyleOptionFrame *>(opt);
        if (f && (f->frameShape == QFrame::HLine || f->frameShape == QFrame::VLine)) {
            const QRect r = opt->rect;
            const int t = uiLine();
            if (f->frameShape == QFrame::HLine)
                p->fillRect(QRect(r.left(), r.center().y(), r.width(), t), Border);
            else
                p->fillRect(QRect(r.center().x(), r.top(), t, r.height()), Border);
            return true;
        }
        if (f && f->frameShape == QFrame::Box) {
            draw::outline(p, opt->rect, Border, 0, uiLine());
            return true;
        }
        return false;
    }
    default:
        Q_UNUSED(w)
        return false;
    }
}

bool ClassicStyle::drawFlatComplex(ComplexControl cc, const QStyleOptionComplex *opt, QPainter *p, const QWidget *w) const
{
    const themes::Shape &sh = themes::shape();
    if (cc == CC_ScrollBar && (sh.flat || sh.thinScrollBar)) {
        const auto *sb = qstyleoption_cast<const QStyleOptionSlider *>(opt);
        if (!sb)
            return false;
        const bool hor = sb->orientation == Qt::Horizontal;
        p->fillRect(sb->rect, sh.thinScrollBar ? QColor(ScrollTrack) : draw::mix(Face, Base, 0.5));
        if (!sh.thinScrollBar) {
            for (SubControl sc : {SC_ScrollBarSubLine, SC_ScrollBarAddLine}) {
                const QRect r = subControlRect(cc, sb, sc, w);
                if (r.isEmpty())
                    continue;
                const bool down = (sb->activeSubControls & sc) && (sb->state & State_Sunken);
                draw::panel(p, r, down ? pressedOf(Button) : QColor(Button), Border, 0, uiLine());
                const Qt::ArrowType a = sc == SC_ScrollBarSubLine ? (hor ? Qt::LeftArrow : Qt::UpArrow) : (hor ? Qt::RightArrow : Qt::DownArrow);
                flatArrow(p, r, a, (sb->state & State_Enabled) ? QColor(Text) : QColor(DisabledText));
            }
        }
        const QRect slider = subControlRect(cc, sb, SC_ScrollBarSlider, w);
        if ((sb->state & State_Enabled) && !slider.isEmpty() && sb->maximum > sb->minimum) {
            QColor c = ScrollThumb;
            if ((sb->activeSubControls & SC_ScrollBarSlider) && (sb->state & State_Sunken))
                c = pressedOf(c);
            else if (sb->state & State_MouseOver)
                c = hoverOf(c);
            if (sh.thinScrollBar) {
                const int m = qMax(1, (hor ? slider.height() : slider.width()) / 5);
                const QRect r = hor ? slider.adjusted(m, m, -m, -m) : slider.adjusted(m, m, -m, -m);
                draw::panel(p, r, c, QColor(), qMin(r.width(), r.height()) / 2, 0);
            } else {
                draw::panel(p, slider, c, Border, qMin(draw::radius(), S(3)), uiLine());
            }
        }
        return true;
    }
    if (!sh.flat)
        return false;
    const int rad = draw::radius();
    const int bw = draw::borderWidth();
    const bool enabled = opt->state & State_Enabled;
    if (cc == CC_ComboBox) {
        const auto *cb = qstyleoption_cast<const QStyleOptionComboBox *>(opt);
        if (!cb)
            return false;
        const bool focus = (cb->state & State_HasFocus) && enabled;
        QColor fill = cb->editable ? cb->palette.color(QPalette::Base) : cb->palette.color(QPalette::Button);
        if (!cb->editable && enabled && (cb->state & State_MouseOver))
            fill = hoverOf(fill);
        if (!enabled)
            fill = Face;
        draw::panel(p, cb->rect, fill, focus || (cb->state & State_On) ? QColor(Accent) : QColor(Border), rad, cb->frame ? bw : 0);
        const QRect arrow = subControlRect(CC_ComboBox, cb, SC_ComboBoxArrow, w);
        flatArrow(p, arrow, Qt::DownArrow, enabled ? cb->palette.color(cb->editable ? QPalette::Text : QPalette::ButtonText) : QColor(DisabledText));
        return true;
    }
    if (cc == CC_SpinBox) {
        const auto *sp = qstyleoption_cast<const QStyleOptionSpinBox *>(opt);
        if (!sp)
            return false;
        if (sp->frame)
            draw::panel(p, sp->rect, sp->palette.color(enabled ? QPalette::Active : QPalette::Disabled, QPalette::Base),
                        (sp->state & State_HasFocus) ? QColor(Accent) : QColor(Border), rad, bw);
        for (SubControl sc : {SC_SpinBoxUp, SC_SpinBoxDown}) {
            const QRect r = subControlRect(CC_SpinBox, sp, sc, w);
            if (r.isEmpty() || sp->buttonSymbols == QAbstractSpinBox::NoButtons)
                continue;
            const bool on = (sc == SC_SpinBoxUp ? (sp->stepEnabled & QAbstractSpinBox::StepUpEnabled)
                                                 : (sp->stepEnabled & QAbstractSpinBox::StepDownEnabled)) && enabled;
            if ((sp->activeSubControls & sc) && (sp->state & State_Sunken))
                p->fillRect(r.adjusted(0, 0, -bw, 0), pressedOf(sp->palette.color(QPalette::Base)));
            flatArrow(p, r, sc == SC_SpinBoxUp ? Qt::UpArrow : Qt::DownArrow, on ? sp->palette.color(QPalette::Text) : QColor(DisabledText));
        }
        return true;
    }
    return false;
}

} // namespace mx::ui
