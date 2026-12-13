// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [lang-1] review 3: a text of ours that carries its values typed (mx/typed_text.h)
#include "mx/typed_text.h"

#include "mx/log_text.h"
#include "mx/types.h"

#include <algorithm>

namespace mx {

namespace {

// the distinct place numbers of a template, lowest first ("%2 of %1, %2" -> 1, 2)
QList<int> placesOf(const QString &t)
{
    QList<int> out;
    for (qsizetype i = 0; i + 1 < t.size(); ++i)
        if (t.at(i) == QLatin1Char('%') && t.at(i + 1) >= QLatin1Char('1') && t.at(i + 1) <= QLatin1Char('9')) {
            const int p = t.at(i + 1).digitValue();
            if (!out.contains(p)) out << p;
        }
    std::sort(out.begin(), out.end());
    return out;
}

// the template with its values in one pass (a value that holds "%1" stays as it is); a place without a value
// stays as it is, like QString::arg leaves it
QString fill(const QString &tmpl, const QList<QString> &values)
{
    const QList<int> places = placesOf(tmpl);
    QString out;
    out.reserve(tmpl.size() + 16 * values.size());
    for (qsizetype i = 0; i < tmpl.size(); ++i) {
        if (tmpl.at(i) == QLatin1Char('%') && i + 1 < tmpl.size() && tmpl.at(i + 1) >= QLatin1Char('1') && tmpl.at(i + 1) <= QLatin1Char('9')) {
            const int k = int(places.indexOf(tmpl.at(i + 1).digitValue()));
            if (k >= 0 && k < values.size()) {
                out += values.at(k);
                ++i;
                continue;
            }
        }
        out += tmpl.at(i);
    }
    return out;
}

// [plural-1] the English template a node fills: a counted one in its English form for its count, %n written
QString baseOf(const TypedNode &n)
{
    if (!n.counted)
        return n.text;
    QString t = n.n == 1 ? n.one : n.text;
    return t.replace(QLatin1String("%n"), QString::number(n.n));
}

QString render(const TypedNode &n, bool marked)
{
    switch (n.type) {
    case TypedNode::Type::Outside: return marked ? userText(n.text) : n.text;
    case TypedNode::Type::Untyped:
    case TypedNode::Type::Noun: return n.english;
    case TypedNode::Type::Template: break;
    }
    if (!marked)
        return n.english;
    QList<QString> vals;
    for (const TypedValue &v : n.values)
        vals << (v.kind == 't' && v.node ? render(*v.node, true) : v.kind == 'o' ? userText(v.text) : v.text);
    return fill(baseOf(n), vals);
}

} // namespace

TypedText::TypedText(const QString &englishTemplate) : d(std::make_shared<TypedNode>())
{
    d->type = TypedNode::Type::Template;
    d->text = englishTemplate;
    d->english = englishTemplate;
}

void TypedText::detach()
{
    if (!d)
        d = std::make_shared<TypedNode>();
    else if (d.use_count() > 1)
        d = std::make_shared<TypedNode>(*d);
}

TypedText &TypedText::add(char kind, const QString &text, std::shared_ptr<const TypedNode> sub)
{
    detach();
    if (d->type != TypedNode::Type::Template)
        return *this;
    d->values << TypedValue{kind, text, std::move(sub)};
    QList<QString> vals;
    vals.reserve(d->values.size());
    for (const TypedValue &v : std::as_const(d->values))
        vals << v.text;
    d->english = fill(baseOf(*d), vals);
    return *this;
}

TypedText TypedText::counted(const QString &one, const QString &many, qint64 n, const char *disambiguation)
{
    TypedText t(many);
    t.d->counted = true;
    t.d->one = one;
    t.d->n = n;
    t.d->disambiguation = disambiguation;
    t.d->english = baseOf(*t.d);
    return t;
}

TypedText &TypedText::arg(const TypedText &ours)
{
    return add('t', ours.english(), ours.d);
}

TypedText &TypedText::num(qint64 n)
{
    return add('n', QString::number(n), nullptr);
}

TypedText &TypedText::num(const QString &formatted)
{
    return add('n', formatted, nullptr);
}

TypedText &TypedText::user(const QString &value)
{
    return add('o', value, nullptr);
}

TypedText &TypedText::maybe(const QString &text)
{
    return add('e', text, nullptr);
}

TypedText &TypedText::ours(const QString &text)
{
    return add('r', text, nullptr);
}

TypedText TypedText::outside(const QString &whole)
{
    TypedText t;
    t.d = std::make_shared<TypedNode>();
    t.d->type = TypedNode::Type::Outside;
    t.d->text = whole;
    t.d->english = whole;
    return t;
}

TypedText TypedText::untyped(const QString &oursWhole)
{
    TypedText t;
    t.d = std::make_shared<TypedNode>();
    t.d->type = TypedNode::Type::Untyped;
    t.d->text = oursWhole;
    t.d->english = oursWhole;
    return t;
}

TypedText TypedText::either(const QString &whole)
{
    return TypedText(QStringLiteral("%1")).maybe(whole);
}

TypedText TypedText::fromShared(std::shared_ptr<const TypedNode> node)
{
    TypedText t;
    t.d = std::const_pointer_cast<TypedNode>(std::move(node));   // shared: a change copies it first (detach())
    return t;
}

bool TypedText::isEmpty() const
{
    return !d || d->english.isEmpty();
}

QString TypedText::english() const
{
    return d ? d->english : QString();
}

QString TypedText::logged() const
{
    return d ? render(*d, true) : QString();
}

TypedText typedList(const QList<TypedText> &items)
{
    if (items.isEmpty())
        return TypedText();
    TypedText out = items.first();
    for (qsizetype i = 1; i < items.size(); ++i)
        out = MX_TT("%1, %2").arg(out).arg(items.at(i));
    return out;
}

TypedText typedLines(const QList<TypedText> &items)
{
    if (items.isEmpty())
        return TypedText();
    TypedText out = items.first();
    for (qsizetype i = 1; i < items.size(); ++i)
        out = MX_TT("%1\n%2").arg(out).arg(items.at(i));
    return out;
}

TypedText typedNoun(qint64 n, const QString &singular, const QString &plural)
{
    TypedText t;
    auto node = std::make_shared<TypedNode>();
    node->type = TypedNode::Type::Noun;
    node->text = singular;
    node->plural = plural.isEmpty() ? singular + QLatin1Char('s') : plural;
    node->n = n;
    node->english = countNoun(n, singular, plural);
    return TypedText::fromShared(node);
}

ShownText::ShownText(const TypedText &t) : QString(t.english()), m_typed(t.shared())
{
}

ShownText ShownText::untyped(const QString &text)
{
    return ShownText(text);
}

ShownText &ShownText::operator=(const TypedText &t)
{
    QString::operator=(t.english());
    m_typed = t.shared();
    return *this;
}

void ShownText::clear()
{
    QString::clear();
    m_typed.reset();
}

TypedText ShownText::typed() const
{
    if (!m_typed || m_typed->english != static_cast<const QString &>(*this))
        return TypedText();
    return TypedText::fromShared(m_typed);
}

TypedText ShownText::toTyped() const
{
    const TypedText t = typed();
    return t.isNull() ? TypedText::untyped(static_cast<const QString &>(*this)) : t;
}

} // namespace mx
