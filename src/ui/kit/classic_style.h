// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: the classic Windows 2000 style on every platform.
// A QProxyStyle over Qt's built-in "Windows" style (which already draws classic bevels, radio
// buttons, check boxes and scrollbars) with a fixed palette and the details the original WinMX shows fixed up:
// push buttons (incl. the dithered "latched" state), menus (raised edge, navy selection), header
// sections and labels ("..." elision, embossed sort arrows), tooltips, group boxes, pixel metrics.
#pragma once

#include <QtWidgets/QProxyStyle>

class QStyleOptionMenuItem;

namespace mx::ui {

// [lang-5] tests only (mx_langfit --taller-boxes): every check box and radio button `px` pixels taller than the style
// measures it. macOS gives the same check box a 20-px row where Linux and Windows give 18 (its font's ascent and
// descent are larger at the same line spacing): the windows whose height holds only by a few pixels show on Linux
// with 2. 0 = off; call before the first window.
void setTallerIndicatorRowsForTests(int px);
// [small-613] tests only (mx_langfit --narrower-combos): every combo box's text field `px` pixels narrower than the style
// gives it. macOS gives the same combo box a text field 7 px narrower than Linux and Windows (its fit runs: "I am
// firewalled ..." has 150 px there, 157 here, the text 253 px on both); with 7 the combo boxes whose items fit only by a
// few pixels show on Linux. 0 = off; call before the first window.
void setNarrowerComboFieldsForTests(int px);

class ClassicStyle : public QProxyStyle {
    Q_OBJECT
public:
    ClassicStyle();

    void polish(QPalette &pal) override;
    void polish(QWidget *w) override;
    void unpolish(QWidget *w) override;
    QPalette standardPalette() const override;

    int pixelMetric(PixelMetric m, const QStyleOption *opt = nullptr, const QWidget *w = nullptr) const override;
    int styleHint(StyleHint h, const QStyleOption *opt = nullptr, const QWidget *w = nullptr,
                  QStyleHintReturn *ret = nullptr) const override;
    void drawPrimitive(PrimitiveElement pe, const QStyleOption *opt, QPainter *p,
                       const QWidget *w = nullptr) const override;
    void drawControl(ControlElement ce, const QStyleOption *opt, QPainter *p,
                     const QWidget *w = nullptr) const override;
    void drawComplexControl(ComplexControl cc, const QStyleOptionComplex *opt, QPainter *p,
                            const QWidget *w = nullptr) const override;
    QSize sizeFromContents(ContentsType ct, const QStyleOption *opt, const QSize &size,
                           const QWidget *w = nullptr) const override;
    QRect subControlRect(ComplexControl cc, const QStyleOptionComplex *opt, SubControl sc,
                         const QWidget *w = nullptr) const override;
    QRect subElementRect(SubElement se, const QStyleOption *opt, const QWidget *w = nullptr) const override;

private:
    // [theme-1] the flat shape of a theme ([shape] bevel = flat, scrollbar = thin): true when drawn
    bool drawFlatPrimitive(PrimitiveElement pe, const QStyleOption *opt, QPainter *p, const QWidget *w) const;
    bool drawFlatControl(ControlElement ce, const QStyleOption *opt, QPainter *p, const QWidget *w) const;
    bool drawFlatComplex(ComplexControl cc, const QStyleOptionComplex *opt, QPainter *p, const QWidget *w) const;
    // [ui-e] menu items above 100 % interface scale
    QSize scaledMenuItemSize(const QStyleOptionMenuItem *mi, const QSize &contents) const;
    void drawScaledMenuItem(const QStyleOptionMenuItem *mi, QPainter *p, const QWidget *w) const;
};

} // namespace mx::ui
