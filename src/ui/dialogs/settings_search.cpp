// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"
#include "ui/dialogs/settings_search.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtGui/QKeyEvent>
#include <QtGui/QPainter>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QAbstractSpinBox>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QRadioButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QTreeWidget>

#include "ui/dialogs/settings_binding.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/kit/colors.h"
#include "ui/kit/scale.h"
#include "ui/kit/translation.h"
#include "ui/kit/widgets.h"

#include <algorithm>
#include <climits>

namespace mx::ui {

namespace {

// "Proxy Login Name (if required)" -> " proxy login name if required ": words in one case, one space
// before each, so " nam" finds a word that starts with "nam"
QString folded(QString t)
{
    static const QRegularExpression mnemonic(QStringLiteral("&(?=\\w)"), QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression gaps(QStringLiteral("[^\\p{L}\\p{N}\\p{M}]+"));
    t.remove(mnemonic);
    return QLatin1Char(' ') + t.replace(gaps, QStringLiteral(" ")).trimmed().toCaseFolded() + QLatin1Char(' ');
}

// [lang-2a] a text as shown and, under a translation, its English source: in every language a setting is
// found by its English words too (translation::sourceOf() knows the source of every text translated in this run)
QString withEnglish(const QString &shown)
{
    if (shown.isEmpty() || translation::currentLanguage() == QLatin1String("en"))
        return shown;
    const QString en = translation::sourceOf(shown);
    return en.isEmpty() || en == shown ? shown : shown + QLatin1Char('\n') + en;
}

// Other words a user may type -> the words the settings use. A language file may translate a line (and
// put the words of its language there).
// [lang-2a] The rule for every language (docs/TRANSLATING.md, "Settings search words"): under a translation a
// setting is found by its translated words AND by its English ones, and these English lines stay in force
// too, so a translated line holds words of its own language only (names such as bittorrent, ed2k, upnp, vpn
// as the language writes them). Left of ":" the words a user may type, each a whole word in lower case
// (a typed word must be one of them; several words are alternatives). Right of ":" what the settings of the
// language say, each the beginning that all the forms of a word share (a stem: Russian "порт" finds "порта",
// "портов"; French "couleur" finds "couleurs"), at least three letters, and each must find a setting; a term
// of several words is written with "_" between them ("nombre_de_usuario") and is found only as a whole.
const char *const kSynonyms[] = {
    //: Settings search words. "words a user types: words the settings use". Rule: docs/TRANSLATING.md, "Settings
    //: search words": left whole words of your language in lower case, right the shared beginnings (stems) of words
    //: the translated settings use, a term of several words joined with _ (nombre_de_usuario); the English line
    //: works in every language, do not repeat English words.
    QT_TRANSLATE_NOOP("QObject", "speed: bandwidth throttle"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "limit: maximum throttle"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "max: limit"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "seed: ratio"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "torrent: bittorrent"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "bt: bittorrent"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "emule: ed2k"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "edonkey: ed2k"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "port: firewall"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "router: port firewall"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "upnp: router"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "vpn: adapter proxy"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "dark: theme scheme"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "light: theme scheme"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "theme: scheme colour"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "skin: theme scheme"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "color: colour"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "colour: color"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "zoom: scale interface"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "dpi: scale interface"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "translation: language"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "nickname: screen"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "username: screen login"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "directory: folder"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "path: folder"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "autostart: start"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "startup: start"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "notification: balloon alert"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "popup: balloon"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "mute: sound"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "player: program"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "ban: ignore block"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "block: ignore"),
    //: Settings search words, as the first line (docs/TRANSLATING.md, "Settings search words")
    QT_TRANSLATE_NOOP("QObject", "upgrade: update"),
};

// one word of the query: any of these words will do
using Term = QStringList;

QList<Term> termsOf(const QString &query)
{
    QList<Term> out;
    const QList<QPair<QString, QStringList>> table = SettingsSearch::synonymTable();
    for (const QString &word : folded(query).split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        Term t{word};
        if (word.size() > 3 && word.endsWith(QLatin1Char('s')))   // "ports" also finds "port"
            t << word.chopped(1);
        for (const auto &s : table)
            if (t.contains(s.first))
                t << s.second;
        out << t;
    }
    return out;
}

// every term in own or (as typed) in context, at least one of them in own: a group's title alone does not
// mark all its settings; anywhere: inside words too, not only at their start
bool matches(const QList<Term> &terms, const QString &own, const QString &context, bool anywhere)
{
    bool inOwn = false;
    for (const Term &t : terms) {
        bool found = false;
        for (const QString &w : t) {
            const QString n = anywhere ? w : QLatin1Char(' ') + w;
            const bool o = own.contains(n);
            inOwn |= o;
            found |= o || (&w == &t.first() && context.contains(n));
        }
        if (!found)
            return false;
    }
    return inOwn;
}

struct Entry {
    QWidget *control = nullptr;
    QRect rect;                // in page coordinates
    QString own, context;
    QString group;
    QList<QWidget *> labels;   // texts that describe the control
    bool setting = false;      // a control; false: a group title, an explanation
    bool captioned = true;     // has a text of its own; false: a label next to it describes it
};

QString labelText(const QWidget *w)
{
    if (auto *s = qobject_cast<const StaticText *>(w))
        return s->text();
    if (auto *l = qobject_cast<const WrapLabel *>(w))
        return l->text();
    if (auto *l = qobject_cast<const QLabel *>(w))
        return l->text();
    return QString();
}

bool isLabel(const QWidget *w)
{
    return qobject_cast<const StaticText *>(w) || qobject_cast<const WrapLabel *>(w) || qobject_cast<const QLabel *>(w);
}

void menuTexts(const QMenu *m, QStringList *out)
{
    for (const QAction *a : m->actions()) {
        *out << a->text();
        if (a->menu())
            menuTexts(a->menu(), out);
    }
}

// what a control says: captions, choices, column titles, tool tips (its parts included). Never the value
// the user typed into it.
void controlTexts(const QWidget *w, QStringList *out)
{
    *out << w->toolTip();
    if (isLabel(w))
        *out << labelText(w);
    else if (auto *b = qobject_cast<const QAbstractButton *>(w)) {
        *out << b->text();
        if (auto *pb = qobject_cast<const QPushButton *>(b))
            if (pb->menu())
                menuTexts(pb->menu(), out);
    } else if (auto *g = qobject_cast<const QGroupBox *>(w))
        *out << g->title();
    else if (auto *c = qobject_cast<const QComboBox *>(w)) {
        for (int i = 0; i < c->count(); ++i)
            *out << c->itemText(i);
        return;   // its popup and edit are no parts with texts
    } else if (qobject_cast<const QAbstractSpinBox *>(w) || qobject_cast<const QLineEdit *>(w))
        return;
    else if (auto *t = qobject_cast<const QTreeWidget *>(w)) {
        if (!t->isHeaderHidden())
            for (int i = 0; i < t->columnCount(); ++i)
                *out << t->headerItem()->text(i);
        return;
    } else if (qobject_cast<const QAbstractItemView *>(w))
        return;
    for (const QObject *o : w->children())
        if (auto *c = qobject_cast<const QWidget *>(o))
            if (!c->isWindow())
                controlTexts(c, out);
}

bool isControl(const QWidget *w)
{
    return !w->property(kKeyProp).toString().isEmpty() || qobject_cast<const QAbstractButton *>(w)
        || qobject_cast<const QComboBox *>(w) || qobject_cast<const QAbstractSpinBox *>(w)
        || qobject_cast<const QLineEdit *>(w) || qobject_cast<const QAbstractItemView *>(w)
        || dynamic_cast<const BoundWidget *>(w);
}

class PageReader {
public:
    PageReader(QWidget *page) : m_page(page) { visit(page); }

    QList<Entry> entries()
    {
        attachLabels();
        for (Entry &e : m_entries)
            for (const Entry &g : std::as_const(m_groups))
                if (g.control != e.control && g.rect.contains(e.rect.center()))
                    e.context += g.own;
        // in reading order, for Enter
        std::stable_sort(m_entries.begin(), m_entries.end(), [](const Entry &a, const Entry &b) {
            return a.rect.top() != b.rect.top() ? a.rect.top() < b.rect.top() : a.rect.left() < b.rect.left();
        });
        return m_entries;
    }

private:
    void visit(QWidget *parent)
    {
        for (QObject *o : parent->children()) {
            auto *w = qobject_cast<QWidget *>(o);
            if (!w || w->isWindow() || qobject_cast<SearchMark *>(w))
                continue;
            const QString part = w->property(kPartOfProp).toString();
            if (!part.isEmpty()) {
                m_parts[part] << w;
                continue;
            }
            Entry e;
            e.control = w;
            e.rect = QRect(w->mapTo(m_page, QPoint()), w->size());
            QStringList texts;
            if (isControl(w)) {
                e.setting = true;
                controlTexts(w, &texts);
                e.captioned = (qobject_cast<QAbstractButton *>(w) && !qobject_cast<MenuButton *>(w)) || isLabel(w);
                const bool radio = qobject_cast<QRadioButton *>(w);
                const QString keys = w->property(kKeyProp).toString();
                if (radio)
                    e.group = keys;
                for (const QString &k : keys.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                    m_byKey.insert(k, int(m_entries.size()));
                    if (const SettingDef *d = findSetting(k)) {
                        texts << settingText(d->label);
                        if (!radio)   // each radio button is one of the choices and says which
                            for (const QString &c : d->choiceLabels)
                                texts << settingText(c);   // [lang-1] as the control shows them
                    }
                }
                for (QString &t : texts)
                    t = withEnglish(t);
                if (translation::currentLanguage() != QLatin1String("en"))   // the schema's English label as it is
                    for (const QString &k : keys.split(QLatin1Char(','), Qt::SkipEmptyParts))
                        if (const SettingDef *d = findSetting(k))
                            texts << d->label;
                e.own = folded(texts.join(QLatin1Char('\n')));
                m_entries << e;
            } else if (auto *g = qobject_cast<QGroupBox *>(w)) {
                e.own = folded(withEnglish(g->title()) + QLatin1Char('\n') + withEnglish(g->toolTip()));
                m_groups << e;
                m_entries << e;
                visit(w);
            } else if (isLabel(w)) {
                e.own = folded(withEnglish(labelText(w)) + QLatin1Char('\n') + withEnglish(w->toolTip()));
                if (qobject_cast<WrapLabel *>(w))
                    m_entries << e;   // an explanation: stands for itself
                else
                    m_labels << e;
            } else {
                visit(w);
            }
        }
    }

    // a one-line text describes the field next to it on its row, or the one right below it
    void attachLabels()
    {
        for (auto it = m_parts.cbegin(); it != m_parts.cend(); ++it)
            if (m_byKey.contains(it.key()))
                for (QWidget *w : it.value())
                    m_entries[m_byKey.value(it.key())].labels << w;
        for (const Entry &l : std::as_const(m_labels)) {
            Entry *best = nullptr;
            int bestGap = INT_MAX;
            for (Entry &e : m_entries) {
                if (e.captioned || e.control->parentWidget() != l.control->parentWidget())
                    continue;
                int gap = INT_MAX;
                const bool sameRow = qAbs(e.rect.center().y() - l.rect.center().y()) <= S(7);
                if (sameRow && l.rect.center().x() < e.rect.left())
                    gap = qMax(0, e.rect.left() - l.rect.right());
                else if (sameRow && l.rect.left() >= e.rect.right() - S(2) && l.rect.left() - e.rect.right() <= S(12))
                    gap = l.rect.left() - e.rect.right();
                else if (!sameRow && l.rect.center().y() < e.rect.top() && e.rect.top() - l.rect.bottom() <= S(6)
                         && l.rect.left() <= e.rect.right() && l.rect.right() >= e.rect.left())
                    gap = S(13) + qAbs(e.rect.left() - l.rect.left());
                if (gap < bestGap) {
                    bestGap = gap;
                    best = &e;
                }
            }
            if (best) {
                best->own += l.own;
                best->labels << l.control;
            } else {
                m_entries << l;
            }
        }
    }

    QWidget *m_page;
    QList<Entry> m_entries, m_labels, m_groups;
    QHash<QString, QList<QWidget *>> m_parts;
    QHash<QString, int> m_byKey;
};

} // namespace

// ---------------------------------------------------------------- the frame around a match

SearchMark::SearchMark(QWidget *target) : QWidget(target->parentWidget()), m_target(target)
{
    setObjectName(QStringLiteral("settingsSearchMark"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    target->installEventFilter(this);
    follow();
}

void SearchMark::follow()
{
    if (!m_target)
        return;
    QRect r = m_target->geometry();
    // a check box is as wide as its column: frame its text, not the empty rest
    if (qobject_cast<QCheckBox *>(m_target) || qobject_cast<QRadioButton *>(m_target))
        r.setWidth(qMin(r.width(), m_target->sizeHint().width() + S(4)));
    if (qobject_cast<QGroupBox *>(m_target))
        r.setHeight(qMin(r.height(), S(15)));   // its title line
    const int out = 2 * uiLine();
    setGeometry(r.adjusted(-out, -out, out, out));
    setVisible(!m_target->isHidden());
    raise();
}

void SearchMark::setCurrent(bool on)
{
    m_current = on;
    update();
}

bool SearchMark::eventFilter(QObject *o, QEvent *e)
{
    switch (e->type()) {
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::ShowToParent:
    case QEvent::HideToParent:
        follow();
        break;
    default:
        break;
    }
    return QWidget::eventFilter(o, e);
}

void SearchMark::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    // multiplied: a yellow ground under text that stays as dark as it was; [theme-1] the theme's
    // "findMark", and on a dark theme screened instead (light text stays light)
    p.setCompositionMode(chrome::FindMark.lightness() >= 128 ? QPainter::CompositionMode_Multiply : QPainter::CompositionMode_Screen);
    p.fillRect(rect(), chrome::FindMark);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    const int line = uiLine() * (m_current ? 2 : 1);
    const QColor c = m_current ? chrome::MenuHighlight : chrome::FindMarkBorder;
    p.fillRect(0, 0, width(), line, c);
    p.fillRect(0, height() - line, width(), line, c);
    p.fillRect(0, 0, line, height(), c);
    p.fillRect(width() - line, 0, line, height(), c);
}

// ---------------------------------------------------------------- the search

QList<QPair<QString, QStringList>> SettingsSearch::synonymTable()
{
    QList<QPair<QString, QStringList>> out;
    auto add = [&out](const QString &t) {
        // [lang-2a] right of ":" a term may be several words that must stand together, joined with "_"
        // ("nombre_de_usuario"), or a word with a hyphen ("pare-feu"): the pages are folded the same way
        QStringList to;
        for (const QString &term : t.section(QLatin1Char(':'), 1).split(QLatin1Char(' '), Qt::SkipEmptyParts))
            if (const QString f = folded(QString(term).replace(QLatin1Char('_'), QLatin1Char(' '))).trimmed(); !f.isEmpty())
                to << f;
        for (const QString &from : folded(t.section(QLatin1Char(':'), 0, 0)).split(QLatin1Char(' '), Qt::SkipEmptyParts))
            if (!out.contains({from, to}))
                out.append({from, to});
    };
    for (const char *line : kSynonyms)
        add(QObject::tr(line));
    // [lang-2a] the English lines in every language: the pages carry their English texts too (withEnglish())
    if (translation::currentLanguage() != QLatin1String("en"))
        for (const char *line : kSynonyms)
            add(QString::fromUtf8(line));
    return out;
}

SettingsSearch::SettingsSearch(SettingsDialog *dlg, QLineEdit *field) : QObject(dlg), m_dlg(dlg), m_field(field)
{
    field->installEventFilter(this);
    dlg->tree()->installEventFilter(this);
    connect(field, &QLineEdit::textChanged, this, &SettingsSearch::search);
    connect(dlg, &SettingsDialog::pageShown, this, [this] {
        if (m_active)
            markPage();
    });
}

void SettingsSearch::clear()
{
    m_field->clear();
}

void SettingsSearch::search(const QString &text)
{
    m_current = nullptr;
    m_found.clear();
    const QList<Term> terms = termsOf(text);
    m_active = !terms.isEmpty();
    if (!m_active) {
        removeMarks();
        m_dlg->filterTree(false, {});
        return;
    }
    // read the pages as they are now: always complete, whatever was added or changed since the last key
    struct Page {
        QString id, own, context;
        QList<Entry> entries;
    };
    QList<Page> all;
    for (QTreeWidgetItemIterator it(m_dlg->tree()); *it; ++it) {
        Page p;
        p.id = (*it)->data(0, Qt::UserRole).toString();
        p.own = folded(withEnglish((*it)->text(0)));
        for (QTreeWidgetItem *up = (*it)->parent(); up; up = up->parent())
            p.context += folded(withEnglish(up->text(0)));
        if (QWidget *w = m_dlg->pageWidget(p.id))
            p.entries = PageReader(w).entries();
        all << p;
    }
    // words that start with what was typed ("port", not "support"); only when there are none, any part
    // of a word (compound words, languages without spaces)
    for (const bool anywhere : {false, true}) {
        for (const Page &p : std::as_const(all)) {
            PageMatches pm{p.id, {}};
            QList<Match> texts;
            for (const Entry &e : p.entries) {
                if (!matches(terms, e.own, e.context + p.own + p.context, anywhere))
                    continue;
                Match m{e.control, {e.control}, e.group};
                for (QWidget *l : e.labels)
                    m.marks << l;
                (e.setting ? pm.matches : texts) << m;
            }
            if (pm.matches.isEmpty())   // titles and explanations only where no setting matches
                pm.matches = texts;
            if (!pm.matches.isEmpty() || matches(terms, p.own, p.context, anywhere))
                m_found << pm;
        }
        if (!m_found.isEmpty())
            break;
    }
    m_dlg->filterTree(true, pages());
    markPage();
}

const SettingsSearch::PageMatches *SettingsSearch::matchesOf(const QString &id) const
{
    for (const PageMatches &p : m_found)
        if (p.id == id)
            return &p;
    return nullptr;
}

QStringList SettingsSearch::pages() const
{
    QStringList out;
    for (const PageMatches &p : m_found)
        out << p.id;
    return out;
}

QList<QWidget *> SettingsSearch::marked() const
{
    QList<QWidget *> out;
    for (const QPointer<SearchMark> &m : m_marks)
        if (m && m->target())
            out << m->target();
    return out;
}

QWidget *SettingsSearch::current() const
{
    return m_current;
}

void SettingsSearch::removeMarks()
{
    for (const QPointer<SearchMark> &m : std::as_const(m_marks))
        delete m.data();
    m_marks.clear();
}

void SettingsSearch::markPage()
{
    removeMarks();
    const PageMatches *pm = matchesOf(m_dlg->currentPageId());
    if (!pm || std::none_of(pm->matches.cbegin(), pm->matches.cend(), [this](const Match &m) { return m.control == m_current; }))
        m_current = nullptr;   // the user went on to another page
    if (!pm)
        return;
    QWidget *first = nullptr;
    for (const Match &m : pm->matches)
        for (const QPointer<QWidget> &w : m.marks) {
            if (!w)
                continue;
            if (!first)
                first = w;
            auto *mark = new SearchMark(w);
            mark->setCurrent(m_current && m.control == m_current);
            m_marks << mark;
        }
    if (QWidget *w = m_current ? m_current.data() : first)
        reveal(w);
}

// scrolls the list of the Advanced page to w
void SettingsSearch::reveal(QWidget *w)
{
    for (QWidget *p = w->parentWidget(); p && p != m_dlg; p = p->parentWidget()) {
        auto *area = qobject_cast<QScrollArea *>(p);
        if (!area)
            continue;
        if (w->isHidden())   // its own "Find:" hides it
            if (auto *find = m_dlg->findChild<QLineEdit *>(QStringLiteral("advancedFind")))
                find->clear();
        area->ensureWidgetVisible(w, 0, S(30));
    }
}

void SettingsSearch::next()
{
    const PageMatches *open = matchesOf(m_dlg->currentPageId());
    if (open) {
        // the first match after the current one; the radio buttons of one setting count once
        bool after = !m_current;
        QSet<QString> seen;
        for (const Match &m : open->matches) {
            const bool again = !m.group.isEmpty() && seen.contains(m.group);
            seen.insert(m.group);
            if (after && !again) {
                m_current = m.control;
                markPage();
                return;
            }
            after = after || m.control == m_current;
        }
    }
    if (m_found.isEmpty())
        return;
    // the next page with a match, the first one after the last (or when the open page has none)
    const PageMatches &pm = m_found.at(open ? (open - m_found.constData() + 1) % m_found.size() : 0);
    m_current = pm.matches.isEmpty() ? nullptr : pm.matches.first().control.data();
    m_dlg->showPage(pm.id);
    markPage();   // also when it is the page that was open
}

bool SettingsSearch::eventFilter(QObject *o, QEvent *e)
{
    if (e->type() != QEvent::KeyPress)
        return QObject::eventFilter(o, e);
    auto *k = static_cast<QKeyEvent *>(e);
    if (o == m_field) {
        if (k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) {
            next();
            return true;
        }
        // from the field into the setting Enter went to
        if (k->key() == Qt::Key_Tab && k->modifiers() == Qt::NoModifier && m_current && m_current->isVisible()) {
            QList<QWidget *> candidates{m_current};
            candidates << m_current->findChildren<QWidget *>();
            for (QWidget *w : std::as_const(candidates))
                if ((w->focusPolicy() & Qt::TabFocus) && w->isVisible() && w->isEnabled()) {
                    w->setFocus(Qt::TabFocusReason);
                    return true;
                }
        }
    } else if (m_active && (k->key() == Qt::Key_Down || k->key() == Qt::Key_Up)) {
        // the open page is not among the matches: the arrows start at the first page that is
        QTreeWidget *tree = m_dlg->tree();
        if (tree->currentItem() && tree->currentItem()->isHidden()) {
            for (QTreeWidgetItemIterator it(tree, QTreeWidgetItemIterator::NotHidden); *it; ++it) {
                tree->setCurrentItem(*it);
                break;
            }
            return true;
        }
    }
    return QObject::eventFilter(o, e);
}

} // namespace mx::ui
