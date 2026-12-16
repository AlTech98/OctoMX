// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/fit_check.h"
#include "ui/kit/plain_text.h"

#include <QtCore/QHash>
#include <QtCore/QRegularExpression>
#include <QtGui/QAction>
#include <QtGui/QScreen>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QAbstractSpinBox>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QRadioButton>
#include <QtWidgets/QStyleOption>
#include <QtWidgets/QTabBar>

#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"

namespace mx::ui::fit {

namespace {

// the protected initStyleOption() of the Qt widgets, for the rectangles their style draws the text in
struct PB : QPushButton { using QPushButton::initStyleOption; };
struct CB : QCheckBox { using QCheckBox::initStyleOption; };
struct RB : QRadioButton { using QRadioButton::initStyleOption; };
struct CO : QComboBox { using QComboBox::initStyleOption; };

QString pathOf(const QWidget *w, const QWidget *top)
{
    QStringList parts;
    for (const QWidget *p = w; p && p != top; p = p->parentWidget()) {
        const QString n = p->objectName();
        parts.prepend(n.isEmpty() ? QString::fromLatin1(p->metaObject()->className()) : n);
        if (parts.size() >= 3)
            break;
    }
    return parts.join(QLatin1Char('/'));
}

bool controlClass(const QWidget *w)
{
    return qobject_cast<const QAbstractButton *>(w) || qobject_cast<const QLabel *>(w) || qobject_cast<const StaticText *>(w) ||
           qobject_cast<const WrapLabel *>(w) || qobject_cast<const QLineEdit *>(w) || qobject_cast<const QComboBox *>(w) ||
           qobject_cast<const QAbstractSpinBox *>(w) || qobject_cast<const QAbstractItemView *>(w) ||
           qobject_cast<const LegendItem *>(w);
}

struct Ctx {
    QWidget *top;
    bool pseudo;
    QList<Finding> out;

    void add(Kind k, const QWidget *w, const QString &text, int need, int have, const QString &where = QString())
    {
        Finding f;
        f.kind = k;
        f.path = pathOf(w, top);
        f.cls = QString::fromLatin1(w->metaObject()->className());
        f.text = text;
        f.need = need;
        f.have = have;
        f.where = where;
        f.widget = const_cast<QWidget *>(w);
        out << f;
    }
    void untranslated(const QWidget *w, const QString &text, const QString &where)
    {
        // [lang-1] round 5: a label whose first lines are our text and the rest values (the players found on this
        // computer: names and paths, only where they are installed) says how many lines are text
        QString ours = text;
        const int lines = w->property("mxFitTextLines").toInt();
        if (lines > 0)
            ours = text.section(QLatin1Char('\n'), 0, lines - 1);
        if (pseudo && looksUntranslated(ours))
            add(Kind::Untranslated, w, text, 0, 0, where);
    }
    // the text ink (in the parent's coordinates) runs into a sibling control
    void overlap(const QWidget *w, const QRect &inkLocal, const QString &text)
    {
        const QWidget *p = w->parentWidget();
        if (!p || inkLocal.isEmpty())
            return;
        const QRect ink = inkLocal.intersected(w->rect()).translated(w->pos());
        for (const QObject *o : p->children()) {
            const auto *s = qobject_cast<const QWidget *>(o);
            if (!s || s == w || !s->isVisibleTo(top) || s->isWindow() || !controlClass(s))
                continue;
            if (s->geometry().intersects(ink)) {
                const QString n = s->objectName().isEmpty() ? QString::fromLatin1(s->metaObject()->className()) : s->objectName();
                add(Kind::Overlap, w, text, ink.right(), s->geometry().left(), n);
            }
        }
    }
};

int adv(const QFont &f, const QString &t)
{
    return QFontMetrics(f).horizontalAdvance(t);
}

QRect inkFor(const QRect &area, int need, int align)
{
    int x = area.left();
    if (align & Qt::AlignRight)
        x = area.right() + 1 - need;
    else if (align & Qt::AlignHCenter)
        x = area.left() + (area.width() - need) / 2;
    return QRect(x, area.top(), need, area.height());
}

void checkButton(Ctx &c, QAbstractButton *b)
{
    const QString t = plain(b->text());
    c.untranslated(b, t, QStringLiteral("text"));
    if (t.isEmpty() || t.contains(QLatin1Char('\n')) || b->property("mxFitted").toBool())
        return;
    if (auto *pb = qobject_cast<QPushButton *>(b)) {
        QStyleOptionButton opt;
        static_cast<PB *>(pb)->initStyleOption(&opt);
        QRect r = pb->style()->subElementRect(QStyle::SE_PushButtonContents, &opt, pb);
        int avail = r.width() - 2 * uiLine();
        if (!opt.icon.isNull())
            avail -= opt.iconSize.width() + S(4);
        const int need = adv(fitFont(pb->font(), t, avail), t);
        if (need > avail)
            c.add(Kind::Cut, b, t, need, avail);
        return;
    }
    if (qobject_cast<QCheckBox *>(b) || qobject_cast<QRadioButton *>(b)) {
        QStyleOptionButton opt;
        const bool radio = qobject_cast<QRadioButton *>(b);
        if (radio)
            static_cast<RB *>(static_cast<QRadioButton *>(b))->initStyleOption(&opt);
        else
            static_cast<CB *>(static_cast<QCheckBox *>(b))->initStyleOption(&opt);
        const QRect r = b->style()->subElementRect(radio ? QStyle::SE_RadioButtonContents : QStyle::SE_CheckBoxContents, &opt, b);
        const int need = adv(fitFont(b->font(), t, r.width()), t);
        if (need > r.width())
            c.add(Kind::Cut, b, t, need, r.width());
        c.overlap(b, QRect(r.left(), 0, need, b->height()), t);
        return;
    }
    if (auto *tb = qobject_cast<ThinButton *>(b)) {
        if (!tb->isEnabled() && t.isEmpty())
            return;
        int x = S(2);
        if (tb->hasIcon())
            x += S(16) + S(3);
        const int avail = tb->width() - x - uiLine();
        const int need = adv(fitFont(tb->font(), t, avail), t);
        if (need > avail)
            c.add(Kind::Cut, b, t, need, avail);
        return;
    }
    if (qobject_cast<VerticalButton *>(b)) {
        const int need = adv(b->font(), t);
        if (need > b->height() - S(4))
            c.add(Kind::Cut, b, t, need, b->height() - S(4));
    }
}

// the words a RichLabel of ours shows: tags dropped, a line break kept, the few entities RichText writes read back
QString wordsOfMarkup(QString t)
{
    static const QRegularExpression br(QStringLiteral("<br\\s*/?>"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tag(QStringLiteral("<[^>]*>"));
    t.replace(br, QStringLiteral("\n"));
    t.remove(tag);
    t.replace(QStringLiteral("&lt;"), QStringLiteral("<")).replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    t.replace(QStringLiteral("&quot;"), QStringLiteral("\"")).replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    t.replace(QStringLiteral("&nbsp;"), QString(QChar(0xa0))).replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    return t;
}

void checkLabel(Ctx &c, QLabel *l)
{
    if (!l->pixmap().isNull() || l->text().isEmpty())
        return;
    const QRect cr = l->contentsRect().adjusted(l->margin(), l->margin(), -l->margin(), -l->margin());
    // [iss-13] a label is plain unless it is a RichLabel of ours: its words are taken without reading the text as a
    // document (no QTextDocument here), and its height is measured from the font (no heightForWidth)
    QString shown = l->text();
    if (showsRichText(l))
        shown = wordsOfMarkup(shown);
    shown = plain(shown);
    c.untranslated(l, shown, QStringLiteral("text"));
    if (l->wordWrap()) {
        const int need = QFontMetrics(l->font()).boundingRect(QRect(0, 0, cr.width(), 1 << 20), Qt::TextWordWrap | int(l->alignment()), shown).height() +
                         (l->height() - cr.height());
        if (need > l->height() + 1)
            c.add(Kind::Cut, l, shown, need, l->height());
        return;
    }
    const QFontMetrics fm(l->font());
    int need = 0;
    const QStringList lines = shown.split(QLatin1Char('\n'));
    for (const QString &line : lines)
        need = qMax(need, fm.horizontalAdvance(line));
    if (need > cr.width())
        c.add(Kind::Cut, l, shown, need, cr.width());
    else if (lines.size() > 1 && lines.size() * fm.lineSpacing() > cr.height() + 1)
        c.add(Kind::Cut, l, shown, int(lines.size()) * fm.lineSpacing(), cr.height());
    c.overlap(l, inkFor(cr, need, int(l->alignment())), shown);
}

void checkStatic(Ctx &c, StaticText *s)
{
    const QString t = s->text();
    c.untranslated(s, t, QStringLiteral("text"));
    if (t.isEmpty())
        return;
    if (s->wrapping()) {   // [lang-1] kit/fit_layout.cpp wrapped it: the lines must fit the height
        const QRect r = s->wrappedRect();
        if (r.height() > s->height() || r.width() > s->width())
            c.add(Kind::Cut, s, t, r.height(), s->height());
        c.overlap(s, r, t);
        return;
    }
    const int need = adv(fitFont(s->font(), t, s->width()), t);
    if (need > s->width())
        c.add(Kind::Cut, s, t, need, s->width());
    c.overlap(s, inkFor(s->rect(), need, s->alignment()), t);
}

void checkWrap(Ctx &c, WrapLabel *l)
{
    const QString t = l->text();
    c.untranslated(l, t, QStringLiteral("text"));
    if (t.isEmpty())
        return;
    QFont f;
    int pitch = 0;
    QStringList lines;
    if (!l->fitText(&f, &pitch, &lines)) {
        const QFontMetrics fm(f);
        c.add(Kind::Cut, l, t, int(lines.size() - 1) * pitch + fm.ascent() + fm.descent(), l->height());
        return;
    }
    const QFontMetrics fm(f);
    for (const QString &line : lines)
        if (fm.horizontalAdvance(line) > l->width()) {
            c.add(Kind::Cut, l, line, fm.horizontalAdvance(line), l->width());
            break;
        }
}

void checkCombo(Ctx &c, QComboBox *cb)
{
    for (int i = 0; i < cb->count(); ++i)
        c.untranslated(cb, cb->itemText(i), QStringLiteral("item"));
    if (cb->isEditable() || cb->property("mxFitted").toBool())
        return;
    QStyleOptionComboBox opt;
    static_cast<CO *>(cb)->initStyleOption(&opt);
    const QRect r = cb->style()->subControlRect(QStyle::CC_ComboBox, &opt, QStyle::SC_ComboBoxEditField, cb);
    int worst = -1, need = 0;
    for (int i = 0; i < cb->count(); ++i) {
        int n = adv(cb->font(), cb->itemText(i));
        if (!cb->itemIcon(i).isNull())
            n += cb->iconSize().width() + S(4);
        if (n > r.width() && n > need) {
            need = n;
            worst = i;
        }
    }
    if (worst >= 0)
        c.add(Kind::Cut, cb, cb->itemText(worst), need, r.width());
}

void checkHeader(Ctx &c, QHeaderView *h)
{
    if (!h->model())
        return;
    for (int i = 0; i < h->count(); ++i) {
        if (h->isSectionHidden(i))
            continue;
        const QString t = h->model()->headerData(i, h->orientation(), Qt::DisplayRole).toString();
        c.untranslated(h, t, QStringLiteral("column title"));
        if (t.isEmpty() || h->orientation() != Qt::Horizontal)
            continue;
        const int need = adv(h->font(), t) + S(6);
        if (need > h->sectionSize(i) && h->sectionSize(i) > 0)
            c.add(Kind::Header, h, t, need, h->sectionSize(i));
    }
}

void checkMenu(Ctx &c, QMenu *m)
{
    QHash<QChar, QString> letters;
    for (QAction *a : m->actions()) {
        if (a->isSeparator() || !a->isVisible())
            continue;
        if (const QChar k = mnemonic(a->text()); !k.isNull()) {
            if (letters.contains(k))
                c.add(Kind::Accel, m, plain(a->text()), 0, 0, QLatin1Char('"') + letters.value(k) + QLatin1Char('"'));
            else
                letters.insert(k, plain(a->text()));
        }
        c.untranslated(m, plain(a->text()), QStringLiteral("menu entry"));
        if (!a->toolTip().isEmpty() && a->toolTip() != a->text())
            c.untranslated(m, a->toolTip(), QStringLiteral("menu tool tip"));
    }
    if (const QScreen *s = m->screen()) {
        const int sw = s->availableGeometry().width();
        if (m->sizeHint().width() > sw)
            c.add(Kind::Cut, m, m->title(), m->sizeHint().width(), sw);
    }
}

} // namespace

QString Finding::describe() const
{
    switch (kind) {
    case Kind::Overlap:
        return cls + QLatin1Char(' ') + path + QStringLiteral(" \"") + text + QStringLiteral("\" runs into ") + where;
    case Kind::Accel:
        return cls + QLatin1Char(' ') + path + QStringLiteral(" \"") + text + QStringLiteral("\" has the same letter as ") + where;
    case Kind::Untranslated:
        return cls + QLatin1Char(' ') + path + QLatin1Char(' ') + where + QStringLiteral(" \"") + text + QLatin1Char('"');
    default:
        return cls + QLatin1Char(' ') + path + QStringLiteral(" \"") + text +
               QStringLiteral("\" needs %1 px, has %2").arg(QString::number(need), QString::number(have));
    }
}

QString kindName(Kind k)
{
    switch (k) {
    case Kind::Cut: return QStringLiteral("CUT");
    case Kind::Overlap: return QStringLiteral("OVERLAP");
    case Kind::Untranslated: return QStringLiteral("UNTRANSLATED");
    case Kind::Header: return QStringLiteral("HEADER");
    case Kind::Accel: return QStringLiteral("ACCEL");
    }
    return QString();
}

QString plain(const QString &text)
{
    QString t = text.section(QLatin1Char('\t'), 0, 0);
    QString out;
    out.reserve(t.size());
    for (int i = 0; i < t.size(); ++i) {
        if (t.at(i) == QLatin1Char('&')) {
            if (i + 1 < t.size() && t.at(i + 1) == QLatin1Char('&')) {
                out += QLatin1Char('&');
                ++i;
            }
            continue;
        }
        out += t.at(i);
    }
    return out;
}

QChar mnemonic(const QString &text)
{
    for (int i = 0; i + 1 < text.size(); ++i) {
        if (text.at(i) != QLatin1Char('&'))
            continue;
        if (text.at(i + 1) == QLatin1Char('&')) {
            ++i;
            continue;
        }
        return text.at(i + 1).toLower();
    }
    return QChar();
}

bool looksUntranslated(const QString &text)
{
    QString t = text;
    if (t.contains(QLatin1Char('<'))) {   // a RichLabel's tags are not words
        static const QRegularExpression tag(QStringLiteral("<[^>]*>"));
        t.remove(tag);
    }
    // the translated parts: [ ... ] (innermost first: a translation can hold another one as a value)
    static const QRegularExpression inner(QStringLiteral("\\[[^\\[\\]]*\\]"));
    for (int i = 0; i < 6 && t.contains(inner); ++i)
        t.replace(inner, QStringLiteral(" "));
    // [small-611] a path, also one with spaces in its names: from its start (a drive, two backslashes of a server, "/"
    // or "~/" at the start of a word) to the end of the line or to a quotation mark or bracket around it; and a word with
    // a slash or backslash inside (a relative path such as Music/Incoming)
    static const QRegularExpression path(QStringLiteral(
        "(?:\\b[A-Za-z]:[\\\\/]|\\\\\\\\|(?<![\\w.])~?/(?=[^\\s/]))[^\\n\"'()\\[\\]<>]*"));
    static const QRegularExpression slashWord(QStringLiteral("\\S*\\w[\\\\/]\\w\\S*"));
    static const QRegularExpression link(QStringLiteral("\\b[a-z][a-z0-9+.-]*://\\S+"));   // first: a link is no path
    t.remove(link);
    t.remove(path);
    t.remove(slashWord);
    // links, file names, paths, addresses, versions: data, not texts
    static const QRegularExpression data(QStringLiteral("(\\b[a-z][a-z0-9+.-]*://\\S+|\\S+\\.[A-Za-z0-9]{2,4}\\b|[A-Za-z]:\\\\\\S*|/\\S+|\\S*\\d\\S*)"));
    t.remove(data);
    // names that are never translated (networks, programs, protocols, units)
    static const QRegularExpression names(QStringLiteral(
        "\\b(OctoMX|WinMX|BitTorrent|eD2k|ED2K|Kad|Gnutella|Soulseek|I2P|UPnP|NAT-PMP|PCP|HTTPS?|DHT|TCP|UDP|IP|URL|API|"
        "OpenNap|WPN|Tahoma|Qt|Linux|Windows|macOS|Ubuntu|Debian|Big|Buck|Bunny|Sintel|DemoUser|DemoFriend|OctoMX Lobby|"
        "KB|MB|GB|TB|K/s|KB/s|MB/s|ms|px|OK)\\b"));
    t.remove(names);
    static const QRegularExpression word(QStringLiteral("[A-Za-z]{3,}"));
    return word.match(t).hasMatch();
}

QList<Finding> check(QWidget *window, bool pseudo)
{
    Ctx c{window, pseudo, {}};
    if (!window)
        return c.out;
    if (pseudo && window->isWindow() && !window->windowTitle().isEmpty())
        c.untranslated(window, window->windowTitle(), QStringLiteral("window title"));
    if (auto *m = qobject_cast<QMenu *>(window)) {
        checkMenu(c, m);
        return c.out;
    }
    QList<QWidget *> all = window->findChildren<QWidget *>();
    for (QWidget *w : all) {
        if (!w->isVisibleTo(window) || w->isWindow() || w->width() <= 0 || w->height() <= 0)
            continue;
        // cells of lists and their editors are not checked
        bool inView = false;
        for (QWidget *p = w->parentWidget(); p && p != window; p = p->parentWidget())
            if (qobject_cast<QAbstractItemView *>(p) && !qobject_cast<QHeaderView *>(w)) {
                inView = true;
                break;
            }
        if (inView)
            continue;
        if (pseudo && !w->toolTip().isEmpty())
            c.untranslated(w, w->toolTip(), QStringLiteral("tool tip"));
        if (auto *b = qobject_cast<QAbstractButton *>(w))
            checkButton(c, b);
        else if (auto *l = qobject_cast<QLabel *>(w))
            checkLabel(c, l);
        else if (auto *s = qobject_cast<StaticText *>(w))
            checkStatic(c, s);
        else if (auto *wl = qobject_cast<WrapLabel *>(w))
            checkWrap(c, wl);
        else if (auto *cb = qobject_cast<QComboBox *>(w))
            checkCombo(c, cb);
        else if (auto *gb = qobject_cast<QGroupBox *>(w)) {
            c.untranslated(gb, plain(gb->title()), QStringLiteral("title"));
            const int need = adv(gb->font(), plain(gb->title())) + S(14);
            if (!gb->title().isEmpty() && need > gb->width())
                c.add(Kind::Cut, gb, plain(gb->title()), need, gb->width());
        } else if (auto *le = qobject_cast<QLineEdit *>(w)) {
            if (!le->placeholderText().isEmpty()) {
                c.untranslated(le, le->placeholderText(), QStringLiteral("place holder"));
                const int need = adv(le->font(), le->placeholderText()) + S(4);
                if (need > le->width())
                    c.add(Kind::Cut, le, le->placeholderText(), need, le->width());
            }
        } else if (auto *tb = qobject_cast<QTabBar *>(w)) {
            for (int i = 0; i < tb->count(); ++i) {
                const QString t = plain(tb->tabText(i));
                c.untranslated(tb, t, QStringLiteral("tab"));
                const int need = adv(tb->font(), t) + S(12);
                if (need > tb->tabRect(i).width())
                    c.add(Kind::Cut, tb, t, need, tb->tabRect(i).width());
            }
        } else if (auto *h = qobject_cast<QHeaderView *>(w)) {
            checkHeader(c, h);
        } else if (auto *li = qobject_cast<LegendItem *>(w)) {
            if (li->sizeHint().width() > li->width())
                c.add(Kind::Cut, li, li->text(), li->sizeHint().width(), li->width());
        } else if (auto *sb = qobject_cast<QAbstractSpinBox *>(w)) {
            Q_UNUSED(sb);
        }
    }
    // the same '&' letter twice among the buttons and labelled fields shown together
    QHash<QChar, QString> letters;
    for (QWidget *w : std::as_const(all)) {
        if (!w->isVisibleTo(window) || w->isWindow())
            continue;
        QString t;
        if (auto *b = qobject_cast<QAbstractButton *>(w))
            t = b->text();
        else if (auto *l = qobject_cast<QLabel *>(w); l && l->buddy())
            t = l->text();
        const QChar k = mnemonic(t);
        if (k.isNull())
            continue;
        if (letters.contains(k))
            c.add(Kind::Accel, w, plain(t), 0, 0, QLatin1Char('"') + letters.value(k) + QLatin1Char('"'));
        else
            letters.insert(k, plain(t));
    }
    return c.out;
}

} // namespace mx::ui::fit
