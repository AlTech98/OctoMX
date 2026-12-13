// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [lang-1] review 3. A text of ours that carries its values typed, from where it is made to the widget.
//
// The lines people see all the time (the Transfers status column and its source lines, the network status lines,
// the server list's reasons, the Connection Test items, the search suspect reasons, the chat's join / leave
// lines) are built as a TypedText: the English template (collected for the translators like MX_TR) and each
// value with its kind, said where the value is put in:
//
//     src.statusText = MX_TT("Remote busy, retry in %1 s").num(secs);
//     st.statusText = MX_TT("Connected to %1 (LowID)").user(serverName);
//     e.description = MX_TT("Refused the login: \"%1\"").user(message);
//     line = MX_TT("%1, %2 answered").arg(nodeStatus).arg(mx::typedNoun(n, MX_TR("request")));
//
//   .arg(TypedText)  a text of ours, itself typed (translated piece by piece)
//   .num(n)          a number or a size, rate, duration our formatters wrote (the language's decimal mark)
//   .user(value)     a value of someone else: a name, a path, an address, words of a server or a peer (as it is)
//   .maybe(text)     one of our texts as a whole, or something else (translated only when it is one of ours)
//   .ours(text)      a text of ours held as plain text, read on its own by the interface (no pieces known)
//
// [plural-1] A sentence in which a number decides the form of its words (in English or in any other language) is
// counted: MX_TN("%n download is active", "%n downloads are active", n). %n is the count; the other places are
// %1, %2 ... filled as above (a count shown in another way, "~12k", is one of them: the forms then hold no %n).
// The English is the first form for 1 and the second for every other number; the interface uses the plural
// forms of the language shown (the translation is looked up with n). A counted noun alone ("3 files") stays
// typedNoun() / countNoun().
// [plural-2] A piece that does not name what it counts ("%n banned", "%n of %1 resolve") gets a translator comment
// right before it, as lupdate reads them: //: or /*: ... */ (tools/lang/collect.py carries it into the .ts files):
//
//     parts << /*: download sources (Transfers, the "+ 3 more sources" row) */ MX_TN("%n queued", "%n queued", n);
//
// The same English that counts two different things is two texts: a fourth argument, the disambiguation, tells
// them apart (MX_TN("%n banned", "%n banned", n, "sources")); the English shown is the same.
//
// The values fill the places like QString::arg: the lowest place number first. english() is the English text
// (what the API, mxcli and the log get, exactly as MX_TR(...).arg(...) wrote it); the interface translates the
// template and puts the values in by their kinds, so whatever a value holds, the sentence around it is
// translated and the value is left exactly as it is (src/ui/kit/core_text.h, coreText(const ShownText &)).
//
// A field that holds such a line is a ShownText: a QString (the English, read like before) that also carries the
// pieces. Assigning a plain QString to it does not compile: say what it is (a TypedText, or
// ShownText::untyped(text) for a text whose pieces are not known, which the interface then reads as before).
#pragma once

#include <QtCore/QList>
#include <QtCore/QString>

#include <memory>

namespace mx {

struct TypedNode;
class ShownText;

class TypedText
{
public:
    TypedText() = default;
    explicit TypedText(const QString &englishTemplate);   // MX_TT("...")

    TypedText &arg(const TypedText &ours);   // t
    TypedText &num(qint64 n);                // n
    TypedText &num(const QString &formatted);   // n: "12.3 MB", "2.5 KB/s", "3:05", "60 %"
    TypedText &user(const QString &value);   // o
    TypedText &maybe(const QString &text);   // e
    TypedText &ours(const QString &text);    // t, read on its own
    TypedText &ours(const TypedText &typed) { return arg(typed); }   // (the same as arg())
    // [lang-1] round 5 review: a ShownText is a QString too and would lose its pieces in the QString overloads above
    // (read on the plain path, a value of someone else in it could be read as ours): put it in with arg(shown)
    explicit TypedText(const ShownText &) = delete;
    TypedText &num(const ShownText &) = delete;
    TypedText &user(const ShownText &) = delete;
    TypedText &maybe(const ShownText &) = delete;
    TypedText &ours(const ShownText &) = delete;

    // [plural-1] a counted sentence (MX_TN): `many` is the template the translators see ("%n downloads are
    // active"), `one` its English for 1; [plural-2] `disambiguation` (a string literal) tells apart two texts
    // with the same English
    static TypedText counted(const QString &one, const QString &many, qint64 n, const char *disambiguation = nullptr);

    // a whole text: of someone else (shown as it is), or of ours without its pieces (read by the interface)
    static TypedText outside(const QString &whole);
    static TypedText untyped(const QString &oursWhole);
    // a whole text that is one of ours or something else (an error of a library, of the other side): translated
    // only when it is exactly one of ours
    static TypedText either(const QString &whole);
    static TypedText outside(const ShownText &) = delete;   // [lang-1] the same: shown.toTyped() or arg(shown)
    static TypedText untyped(const ShownText &) = delete;
    static TypedText either(const ShownText &) = delete;

    bool isNull() const { return !d; }
    void clear() { d.reset(); }
    bool isEmpty() const;
    QString english() const;
    // the English with the values of someone else marked for the log (mx/log_text.h userText())
    QString logged() const;
    const TypedNode *node() const { return d.get(); }
    std::shared_ptr<const TypedNode> shared() const { return d; }
    static TypedText fromShared(std::shared_ptr<const TypedNode> node);

private:
    TypedText &add(char kind, const QString &text, std::shared_ptr<const TypedNode> sub);
    void detach();
    std::shared_ptr<TypedNode> d;
};

// texts of ours one after the other, ", " between them (MX_TT("%1, %2") nested)
TypedText typedList(const QList<TypedText> &items);
// texts of ours one per line
TypedText typedLines(const QList<TypedText> &items);
// a counted noun of ours ("3 files"): the English as countNoun() writes it, the plural form of the language shown
TypedText typedNoun(qint64 n, const QString &singular, const QString &plural = QString());
TypedText typedNoun(qint64 n, const ShownText &, const QString & = QString()) = delete;

struct TypedValue {
    char kind = 'o';                        // t, n, e, o, r (a text of ours read on its own)
    QString text;                           // its English
    std::shared_ptr<const TypedNode> node;  // t: the typed text
};

struct TypedNode {
    enum class Type : char { Template, Noun, Outside, Untyped };
    Type type = Type::Template;
    QString text;      // Template: the English template; Noun: the singular; Outside / Untyped: the whole text
    QString plural;    // Noun
    qint64 n = 0;      // Noun; a counted Template: the count
    bool counted = false;   // [plural-1] Template made by MX_TN: text is the plural template, one its English for 1
    QString one;
    const char *disambiguation = nullptr;   // [plural-2] a counted Template: a string literal, or null
    QList<TypedValue> values;   // Template: in the order of the place numbers
    QString english;   // the whole text in English
};

class ShownText : public QString
{
public:
    ShownText() = default;
    ShownText(const TypedText &t);   // NOLINT: implicit, the English and its pieces
    static ShownText untyped(const QString &text);   // pieces unknown: the interface reads the text
    ShownText &operator=(const TypedText &t);
    ShownText &operator=(const QString &) = delete;   // [lang-1] a TypedText, or ShownText::untyped(text)
    ShownText &operator+=(const QString &) = delete;
    void clear();
    // the pieces, when the text was made as a TypedText and not changed since (else null)
    TypedText typed() const;
    // the pieces, or the whole text as one of ours without its pieces (read by the interface)
    TypedText toTyped() const;
    operator TypedText() const { return toTyped(); }   // NOLINT: put into a typed text as it was made

private:
    explicit ShownText(const QString &s) : QString(s) {}
    std::shared_ptr<const TypedNode> m_typed;
};

} // namespace mx

#define MX_TT(text) ::mx::TypedText(QStringLiteral(text))
// [plural-1] a counted sentence: MX_TN("%n file is shared", "%n files are shared", n); [plural-2] with a fourth
// argument, the disambiguation: MX_TN("%n banned", "%n banned", n, "sources")
#define MX_TN(one, many, ...) ::mx::TypedText::counted(QStringLiteral(one), QStringLiteral(many), __VA_ARGS__)
