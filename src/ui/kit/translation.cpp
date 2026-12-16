// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/translation.h"

#include "ui/kit/fit_layout.h"

#include <atomic>

#include <QtGui/QFont>

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QHash>
#include <QtCore/QLocale>
#include <QtCore/QMutex>
#include <QtCore/QRegularExpression>
#include <QtCore/QTranslator>

#include "mx/log_text.h"
#include "mx/services.h"
#include "mx/settings_keys.h"

namespace mx::ui::translation {

namespace {

// [lang-1] the one translator installed on the application: it asks the user's file, the shipped
// translation and Qt's own one in this order (or makes the pseudo-language), and remembers the English
// source of every text it translated (sourceOf())
class Hub : public QTranslator {
public:
    QTranslator *user = nullptr;   // misc/languageFile
    QTranslator *app = nullptr;    // :/i18n/octomx_<code>.qm
    QTranslator *qt = nullptr;     // :/i18n/qtbase_<code>.qm
    QTranslator *catalog = nullptr;   // pseudo: :/i18n/catalog.qm, every source text marked "~~MX~~"
    QTranslator *english = nullptr;   // [lang-1] :/i18n/octomx_en.qm under everything: the English plural forms
                                      // of a text no other file has ("2 copies", not "2 copys"), always loaded

    ~Hub() override;
    bool isEmpty() const override { return !user && !app && !qt && !catalog; }
    QString translate(const char *context, const char *source, const char *disambiguation, int n) const override
    {
        QString r;
        for (QTranslator *t : {user, app, qt}) {
            if (t && (r = t->translate(context, source, disambiguation, n), !r.isEmpty()))
                break;
        }
        // the pseudo-language translates only what the translators get (lupdate found it under this context):
        // a text that stays English in it is missing from the translation files
        if (r.isEmpty() && catalog && !user && source && *source) {
            r = catalog->translate(context, source, disambiguation, n);
            if (!r.isEmpty())
                r = translation::pseudo(r.startsWith(QLatin1String("~~MX~~")) ? r.mid(6) : r);
        }
        if (r.isEmpty() && english && n >= 0)   // only the plural forms are in it
            r = english->translate(context, source, disambiguation, n);
        if (!r.isEmpty() && source) {
            QMutexLocker lock(&m_mutex);
            if (m_sources.size() < 50000)
                m_sources.insert(r, QString::fromUtf8(source));
        }
        return r;
    }
    QString sourceOf(const QString &t) const
    {
        QMutexLocker lock(&m_mutex);
        return m_sources.value(t);
    }
    void clearSources()
    {
        QMutexLocker lock(&m_mutex);
        m_sources.clear();
    }

private:
    mutable QMutex m_mutex;
    mutable QHash<QString, QString> m_sources;
};

Hub *g_hub = nullptr;
QString g_current;          // the user's file
QString g_language = QStringLiteral("en");
QString g_forced;
bool g_quietStart = false;
QLocale g_systemDefault;    // QLocale() before any language changed it
bool g_localeSaved = false;

Hub *hub()
{
    if (!g_hub && QCoreApplication::instance()) {
        g_hub = new Hub;
        g_hub->setParent(QCoreApplication::instance());   // installed by reinstall() once it has a translation
    }
    return g_hub;
}

std::atomic<int> g_generation{0};

// [mac-1] the hub is a child of the application object and dies with it: nothing may point to it after (a program
// that makes a second application, tests/ui/tst_iss13.cpp, used the freed one: a crash on arm64 macOS). The next
// application starts as a program does: English (installEnglishPlurals makes a new hub), no user's file
Hub::~Hub()
{
    if (g_hub != this)
        return;
    g_hub = nullptr;
    g_current.clear();   // the user's file was loaded into this hub
    g_language = QStringLiteral("en");
    ++g_generation;
}

// installed only while it has something to say (English asks no translator at all)
void reinstall()
{
    ++g_generation;
    if (!g_hub)
        return;
    QCoreApplication::removeTranslator(g_hub);
    g_hub->clearSources();
    if (!g_hub->isEmpty())
        QCoreApplication::installTranslator(g_hub);
    // a translation gets room where its texts do not fit (kit/fit_layout.h); English keeps its layout
    fit::setAutoFit(currentLanguage() != QLatin1String("en"));
}

QString qmName(const QString &prefix, const QString &code)
{
    return QStringLiteral(":/i18n/%1_%2.qm").arg(prefix, code);
}

void setFormats(const QString &code)
{
    if (!g_localeSaved) {
        g_systemDefault = QLocale();
        g_localeSaved = true;
    }
    // Numbers, dates and times keep the system's regional formats in every language (as Windows programs
    // do, and as OctoMX did before 6.00): the language changes the words and the units, never how a
    // number is written (src/ui/kit/format.cpp reads QLocale::system() as well).
    Q_UNUSED(code);
    QLocale::setDefault(g_systemDefault);
}

QString capitalized(QString s)
{
    if (!s.isEmpty())
        s[0] = s.at(0).toUpper();
    return s;
}

} // namespace

QList<Language> shippedLanguages()
{
    QList<Language> out{{QStringLiteral("en"), QStringLiteral("English")}};
    QStringList codes;
    for (const QString &f : QDir(QStringLiteral(":/i18n")).entryList({QStringLiteral("octomx_*.qm")}, QDir::Files, QDir::Name))
        codes << f.mid(7, f.size() - 7 - 3);
    for (const QString &c : codes)
        if (c != QLatin1String("en") && c != QLatin1String("pseudo"))
            out << Language{c, languageName(c)};
    return out;
}

bool isShipped(const QString &code)
{
    if (code == QLatin1String("en"))
        return true;
    return !code.isEmpty() && QFileInfo::exists(qmName(QStringLiteral("octomx"), code));
}

QString languageName(const QString &code)
{
    if (code == QLatin1String("en"))
        return QStringLiteral("English");
    if (code == QLatin1String("pseudo"))
        return QStringLiteral("[Pseudo]");
    const QLocale l(code);
    if (l.language() == QLocale::C)
        return code;
    QString n = l.nativeLanguageName();
    // [lang-2a] a language shipped for every country is named without one: Qt names "es" after its first
    // country ("español de España"); the plainest name Qt has for the language is the shortest one among its
    // countries ("español", "français", "Deutsch")
    if (!code.contains(QLatin1Char('_'))) {
        for (const QLocale &m : QLocale::matchingLocales(l.language(), QLocale::AnyScript, QLocale::AnyTerritory)) {
            const QString x = m.nativeLanguageName();
            if (!x.isEmpty() && x.size() < n.size())
                n = x;
        }
    }
    n = capitalized(n);
    // a language shipped for one country names it: "Português (Brasil)"
    if (code.contains(QLatin1Char('_')))
        n += QStringLiteral(" (%1)").arg(l.nativeTerritoryName());
    return n;
}

namespace {
QStringList g_systemLanguagesForTests;   // [lang-2b] setSystemLanguagesForTests()
} // namespace

void setSystemLanguagesForTests(const QStringList &uiLanguages)
{
    g_systemLanguagesForTests = uiLanguages;
}

QString systemLanguage()
{
    return languageFor(g_systemLanguagesForTests.isEmpty() ? QLocale::system().uiLanguages() : g_systemLanguagesForTests);
}

QString languageFor(const QStringList &uiLanguages)
{
    for (QString ui : uiLanguages) {
        ui.replace(QLatin1Char('-'), QLatin1Char('_'));
        const QString lang = ui.section(QLatin1Char('_'), 0, 0);
        const QString region = ui.section(QLatin1Char('_'), -1);
        if (lang == QLatin1String("en"))
            return QStringLiteral("en");
        if (isShipped(lang + QLatin1Char('_') + region))
            return lang + QLatin1Char('_') + region;
        if (isShipped(lang))
            return lang;
        // a language shipped only for one country (pt_BR) serves the other countries of that language too
        for (const Language &l : shippedLanguages())
            if (l.code.section(QLatin1Char('_'), 0, 0) == lang)
                return l.code;
    }
    return QStringLiteral("en");
}

QString resolve(const QString &setting)
{
    const QString s = setting.trimmed();
    if (s.isEmpty() || s.compare(QLatin1String("system"), Qt::CaseInsensitive) == 0)
        return systemLanguage();
    if (s == QLatin1String("pseudo") || isShipped(s))
        return s;
    return QStringLiteral("en");
}

bool setLanguage(const QString &code)
{
    Hub *h = hub();
    if (!h)
        return false;
    const bool known = code == QLatin1String("pseudo") || isShipped(code);
    const QString c = known ? code : QStringLiteral("en");
    delete h->app;
    delete h->qt;
    delete h->catalog;
    h->app = nullptr;
    h->qt = nullptr;
    h->catalog = nullptr;
    auto load = [h](const QString &file) -> QTranslator * {
        auto *t = new QTranslator(h);
        if (t->load(file))
            return t;
        delete t;
        return nullptr;
    };
    if (!h->english)
        h->english = load(qmName(QStringLiteral("octomx"), QStringLiteral("en")));
    if (c == QLatin1String("pseudo")) {
        h->catalog = load(QStringLiteral(":/i18n/catalog.qm"));
    } else {
        // English too: octomx_en.qm has the English plural forms ("%n file(s)" -> "1 file" / "2 files")
        h->app = load(qmName(QStringLiteral("octomx"), c));
        if (c != QLatin1String("en"))
            h->qt = load(qmName(QStringLiteral("qtbase"), c));
    }
    g_language = c;
    setFormats(c);
    reinstall();
    if (!g_quietStart)
        qInfo("octomx: language %s", qUtf8Printable(c));
    return known;
}

// Names in other scripts (Chinese, Japanese, Korean, Arabic, Hebrew, Cyrillic, Greek ...) appear in search
// results, chats and lists in every language. The bundled Tahoma covers Latin, Greek and Cyrillic; for
// any other character Qt takes the glyph from another font (font merging, never switched off in OctoMX):
// these substitutes first, then the system's own fallback list. Windows and macOS always have such fonts;
// a Linux system shows a box only when it has no font for that script at all.
static void installFontFallbacks()
{
    const QStringList fallbacks = {
        QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei"), QStringLiteral("Yu Gothic"), QStringLiteral("Malgun Gothic"),
        QStringLiteral("Microsoft JhengHei"), QStringLiteral("Arial"), QStringLiteral("Arial Unicode MS"),
        QStringLiteral("Lucida Grande"), QStringLiteral("PingFang SC"), QStringLiteral("Hiragino Sans"), QStringLiteral("Apple SD Gothic Neo"),
        QStringLiteral("Geeza Pro"), QStringLiteral("Noto Sans"), QStringLiteral("Noto Sans CJK SC"), QStringLiteral("Noto Sans Arabic"),
        QStringLiteral("Noto Sans Hebrew"), QStringLiteral("Droid Sans Fallback"), QStringLiteral("WenQuanYi Micro Hei"),
        QStringLiteral("DejaVu Sans")};
    for (const QString &family : {QStringLiteral("OctoMX Tahoma"), QStringLiteral("Tahoma")})
        QFont::insertSubstitutions(family, fallbacks);
}
Q_COREAPP_STARTUP_FUNCTION(installFontFallbacks)

// The English plural forms from the first moment on, before follow() and in programs that never call it
// (the tests): tr("%n file(s)", nullptr, 1) reads "1 file", never "1 file(s)". format.cpp refers to this
// file (generation()), so every program with the interface links it.
static void installEnglishPlurals()
{
    if (g_hub)
        return;
    g_quietStart = true;
    setLanguage(QStringLiteral("en"));
    g_quietStart = false;
}
Q_COREAPP_STARTUP_FUNCTION(installEnglishPlurals)

QString currentLanguage()
{
    if (g_hub && g_hub->user)
        return g_hub->user->language().isEmpty() ? QStringLiteral("file") : g_hub->user->language();
    return g_language;
}

void setForcedLanguage(const QString &code)
{
    g_forced = code.trimmed();
}

QString forcedLanguage()
{
    return g_forced;
}

bool isTranslationFile(const QString &path)
{
    if (path.isEmpty() || !QFileInfo(path).isFile())
        return false;
    QTranslator t;
    return t.load(path);
}

bool apply(const QString &qmPath, QString *error)
{
    Hub *h = hub();
    if (!h)
        return false;
    if (qmPath.isEmpty()) {
        delete h->user;
        h->user = nullptr;
        g_current.clear();
        reinstall();
        return true;
    }
    auto *t = new QTranslator(h);
    if (!QFileInfo(qmPath).isFile() || !t->load(qmPath)) {
        delete t;
        if (error)
            *error = QCoreApplication::translate("mx::ui::translation", "%1 is not a Qt translation file (.qm).")
                         .arg(QFileInfo(qmPath).fileName());
        qWarning("octomx: language file %s could not be loaded, keeping the language", qUtf8Printable(userText(qmPath)));
        return false;
    }
    delete h->user;
    h->user = t;
    g_current = qmPath;
    // the file's language decides the formats and Qt's own texts when OctoMX ships that language
    const QString lang = t->language().replace(QLatin1Char('-'), QLatin1Char('_'));
    if (!lang.isEmpty() && g_language == QLatin1String("en")) {
        setFormats(lang.section(QLatin1Char('_'), 0, 0));
        auto *q = new QTranslator(h);
        if (q->load(qmName(QStringLiteral("qtbase"), lang)) || q->load(qmName(QStringLiteral("qtbase"), lang.section(QLatin1Char('_'), 0, 0)))) {
            delete h->qt;
            h->qt = q;
        } else {
            delete q;
        }
    }
    reinstall();
    return true;
}

QString current()
{
    return g_current;
}

QString wantedLanguage(mx::Settings *settings)
{
    if (!g_forced.isEmpty())
        return resolve(g_forced);
    return settings ? resolve(settings->s(keys::misc::Language)) : QStringLiteral("en");
}

QString nextStartLanguage(mx::Settings *settings)
{
    return settings ? resolve(settings->s(keys::misc::Language)) : QStringLiteral("en");
}

void follow(mx::Settings *settings)
{
    if (!g_forced.isEmpty()) {   // the language of this run: no user file either
        apply(QString());
        setLanguage(resolve(g_forced));
        return;
    }
    if (!settings)
        return;
    setLanguage(resolve(settings->s(keys::misc::Language)));
    apply(settings->s(keys::misc::LanguageFile));   // empty: none
}

QString sourceOf(const QString &translated)
{
    return g_hub ? g_hub->sourceOf(translated) : QString();
}

QString statusOf(const QString &code)
{
    if (code == QLatin1String("en") || !isShipped(code))
        return QString();
    QTranslator t;
    if (!t.load(qmName(QStringLiteral("octomx"), code)))
        return QString();
    // in every .ts file: who made the translation and whether a person checked it
    static const struct {
        const char *source;
        const char *comment;
    } msg = QT_TRANSLATE_NOOP3("Translation", "Original English texts",
                               "The state of this translation, for example \"Machine translation, awaiting human review\" "
                               "or \"Reviewed by <name>, <year>\". Shown in the tool tip of the language list.");
    return t.translate("Translation", msg.source, msg.comment);
}

QTranslator *shippedTranslator(const QString &code)
{
    if (code == QLatin1String("en") || !isShipped(code))
        return nullptr;
    auto *t = new QTranslator;
    if (!t->load(qmName(QStringLiteral("octomx"), code))) {
        delete t;
        return nullptr;
    }
    return t;
}

int generation()
{
    return g_generation;
}

QString pseudo(const QString &source)
{
    // accented look-alikes that OctoMX Tahoma has (Latin-1 and Latin Extended-A)
    static const QHash<QChar, QChar> map = [] {
        QHash<QChar, QChar> m;
        const QString from = QStringLiteral("aceinosuyACEINOSUYgGhHjJlLrRtTwWzZ");
        const QString to = QStringLiteral("áçéîñöšûýÅÇÉÎÑÖŠÛÝĝĜĥĤĵĴĺĹŕŔţŢŵŴžŽ");
        for (int i = 0; i < from.size() && i < to.size(); ++i)
            m.insert(from.at(i), to.at(i));
        return m;
    }();
    // kept as they are: %1 %L2 %n, HTML tags and entities, links, \n
    static const QRegularExpression keep(QStringLiteral("(%L?\\d+|%n|<[^>]*>|&[a-zA-Z]+;|&#\\d+;|[a-z][a-z0-9+.-]*://\\S+|\\b[a-z0-9.-]+\\.(org|com|net)\\b|\\*\\.?[A-Za-z0-9]*)"));
    QString out;
    int letters = 0;
    int pos = 0;
    QRegularExpressionMatchIterator it = keep.globalMatch(source);
    auto plainPart = [&](const QString &s) {
        for (const QChar ch : s) {
            out += map.value(ch, ch);
            if (ch.isLetter())
                ++letters;
        }
    };
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        plainPart(source.mid(pos, m.capturedStart() - pos));
        out += m.captured();
        pos = m.capturedEnd();
    }
    plainPart(source.mid(pos));
    if (letters == 0)
        return source;   // "%1", "...", numbers: nothing to translate
    // about 40 % longer: the padding counts the letters (brackets included)
    const int pad = qMax(1, (letters * 4 + 5) / 10 - 2);
    QString padding;
    static const QString fill = QStringLiteral("ŵéîöûáñ");
    for (int i = 0; i < pad; ++i)
        padding += fill.at(i % fill.size());
    // a line break stays where it is: the padding goes at the end of the first line
    const int nl = out.indexOf(QLatin1Char('\n'));
    if (nl >= 0)
        out.insert(nl, QLatin1Char(' ') + padding);
    else
        out += QLatin1Char(' ') + padding;
    return QLatin1Char('[') + out + QLatin1Char(']');
}

} // namespace mx::ui::translation
