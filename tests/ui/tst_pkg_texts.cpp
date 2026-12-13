// SPDX-License-Identifier: GPL-3.0-or-later
// [pkg-1c] The texts of a copy installed by a system package (the .deb, system-package.txt in the program folder).
//
// 1. Translated: Settings > Miscellaneous > System Integration (the two self-update choices disabled with the reason,
//    the note and its tip), Settings > Miscellaneous > Links and Files (the note of the registration for all users)
//    and the update box (the reason, built in the api layer as MX_TR and shown through coreText()) are in Italian with
//    the language set to Italian, the package manager's name and command in place.
// 2. iss-13: `manager` and `upgrade` come from a file the package wrote, so they are outside text: a hostile value
//    (pictures, a link, a style sheet, "%1", a line break, 300 characters) is shown as written in the note, the tip
//    and the update box (a name in a tip is on one line: oneLine()), never as rich text, and makes Qt open, look up or
//    size no file. The accesses are counted at Qt's file engine the way tests/ui/tst_iss13.cpp counts them.
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QMutex>
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryDir>
#include <QtCore/private/qabstractfileengine_p.h>
#include <QtCore/private/qfsfileengine_p.h>
#include <QtGui/QImage>
#include <QtTest/QtTest>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QRadioButton>
#include <QtWidgets/QToolTip>

#include <optional>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "mx/update_check.h"
#include "mx/update_install.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/kit/core_text.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/theme.h"
#include "ui/kit/translation.h"
#include "ui/kit/widgets.h"
#include "ui/os_integration.h"
#include "ui/update_ui.h"

using namespace mx;
using namespace mx::ui;

namespace {

const QString kTok = QStringLiteral("Zorblat");   // every hostile value holds it
QString g_probePng;                                // a local picture (Qt would open it for a rich text)

struct Accesses {
    QMutex lock;
    int count = 0;
    int names = 0;
    QStringList what;
} g_acc;

void accessed(const char *how, const QString &name)
{
    QMutexLocker l(&g_acc.lock);
    ++g_acc.count;
    if (g_acc.what.size() < 8)
        g_acc.what << QStringLiteral("%1 %2").arg(QLatin1String(how), name);
}

// 192.0.2.7 and /dev/zero: never touched (an open fails, the file does not exist)
class FailingEngine : public QAbstractFileEngine {
public:
    explicit FailingEngine(const QString &name) : m_name(name) {}
    bool open(QIODevice::OpenMode, std::optional<QFile::Permissions>) override
    {
        accessed("open", m_name);
        return false;
    }
    FileFlags fileFlags(FileFlags) const override
    {
        accessed("look up", m_name);
        return {};
    }
    qint64 size() const override
    {
        accessed("size", m_name);
        return 0;
    }

private:
    QString m_name;
};

// the local picture: the real file, every access counted
class CountingEngine : public QFSFileEngine {
public:
    explicit CountingEngine(const QString &name) : QFSFileEngine(name), m_name(name) {}
    bool open(QIODevice::OpenMode mode, std::optional<QFile::Permissions> p) override
    {
        accessed("open", m_name);
        return QFSFileEngine::open(mode, p);
    }
    FileFlags fileFlags(FileFlags type) const override
    {
        if (type & (ExistsFlag | FileType | DirectoryType | LinkType))
            accessed("look up", m_name);
        return QFSFileEngine::fileFlags(type);
    }
    qint64 size() const override
    {
        accessed("size", m_name);
        return QFSFileEngine::size();
    }

private:
    QString m_name;
};

class SourceWatch : public QAbstractFileEngineHandler {
public:
    std::unique_ptr<QAbstractFileEngine> create(const QString &name) const override
    {
        if (!g_watching)
            return nullptr;
        const QString n = name.toLower();
        const QString last = n.section(QRegularExpression(QStringLiteral("[/\\\\]")), -1);
        static const QRegularExpression src(QStringLiteral("^zorblat(-probe)?(@[0-9.]+x)?\\.(png|css)$"));
        const bool zero = n.startsWith(QLatin1String("/dev/zero")) || n.contains(QLatin1String("file:///dev/zero"));
        if (!zero && !src.match(last).hasMatch())
            return nullptr;
        {
            QMutexLocker l(&g_acc.lock);
            ++g_acc.names;
        }
        if (zero || n.contains(QLatin1String("192.0.2.")))
            return std::make_unique<FailingEngine>(name);
        return std::make_unique<CountingEngine>(name);
    }
    static inline bool g_watching = false;
};

int accesses()
{
    QMutexLocker l(&g_acc.lock);
    return g_acc.count;
}

QString accessText()
{
    QMutexLocker l(&g_acc.lock);
    return QStringLiteral("%1 file accesses to the sources of the values (%2 names seen): %3")
        .arg(QString::number(g_acc.count), QString::number(g_acc.names), g_acc.what.join(QStringLiteral(", ")));
}

void resetAccesses()
{
    QMutexLocker l(&g_acc.lock);
    g_acc.count = 0;
    g_acc.names = 0;
    g_acc.what.clear();
}

bool isRich(const QLabel *l)
{
    return l->textFormat() == Qt::RichText || l->textFormat() == Qt::MarkdownText ||
           (l->textFormat() == Qt::AutoText && Qt::mightBeRichText(l->text()));
}

QLabel *visibleTip()
{
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w->isVisible() && w->inherits("QTipLabel"))
            return qobject_cast<QLabel *>(w);
    return nullptr;
}

QString shortText(QString t) { return t.left(90).replace(QLatin1Char('\n'), QStringLiteral("\\n")); }
QString noSpace(QString t) { return t.remove(QRegularExpression(QStringLiteral("\\s"))); }

// a hostile value: what the package's file holds, whether it can come through the file (one line), and the name
struct Value {
    QString text;
    bool oneLineInFile;
    const char *what;
};

QList<Value> hostileValues()
{
    const QString png = g_probePng;
    return {
        {QStringLiteral("<img src=\"%1\"> Zorblat apt").arg(png), true, "a local picture"},
        {QStringLiteral("<img src=\"//192.0.2.7/share/zorblat.png\"> Zorblat"), true, "a //host/share picture"},
        {QStringLiteral("<img src=\"\\\\192.0.2.7\\share\\zorblat.png\"> Zorblat"), true, "a \\\\host\\share picture"},
        {QStringLiteral("<img src=\"/dev/zero\"> Zorblat"), true, "an endless picture"},
        {QStringLiteral("Zorblat %1 %2 %L1 %n %3"), true, "place holders"},
        {QStringLiteral("<a href=\"https://192.0.2.7/\">Zorblat</a> &amp; &lt;b&gt;x&lt;/b&gt; &&x"), true, "a link, entities, accelerators"},
        {QStringLiteral("<link rel=\"stylesheet\" type=\"text/css\" href=\"//192.0.2.7/share/zorblat.css\"><p>Zorblat sheet</p>"), true,
         "a style sheet"},
        {QStringLiteral("<p style=\"background-image:url(%1)\">Zorblat background</p>").arg(png), true, "a background"},
        {QStringLiteral("Zorblat first line\n<b>second</b> <img src=\"%1\">").arg(png), false, "a line break"},
        {QStringLiteral("Zorblat\rcarriage <img src=\"%1\">").arg(png), true, "a carriage return"},
        {QStringLiteral("<b>Zorblat</b>") + QString(300, QLatin1Char('x')), false, "300 characters"},
    };
}

} // namespace

class TstPkgTexts : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;

    UpdateController *controller() { return UpdateController::of(m_app.mw); }

    // the layout of a copy whose package wrote this file: through the real reader (detectLayout) when the values fit
    // on one line of the file, else set directly (as a reader of another format could hand them over)
    mx::upd::Layout layoutWith(const QString &manager, const QString &upgrade, bool viaFile)
    {
        mx::upd::Layout lay;
        if (viaFile) {
            const QString prog = m_dir.filePath(QStringLiteral("pkg-%1").arg(QString::number(++m_n)));
            const bool win = mx::upd::platformTag() == QLatin1String("win64");
            QDir().mkpath(prog + QStringLiteral("/bin"));
            QFile f(QDir(prog).filePath(QString::fromLatin1(mx::upd::kSystemPackageMarker)));
            if (!f.open(QIODevice::WriteOnly))
                return lay;
            f.write("# written by the package\nmanager " + manager.toUtf8() + "\npackage octomx\nupgrade " + upgrade.toUtf8() + "\n");
            f.close();
            lay = mx::upd::detectLayout(win ? prog : prog + QStringLiteral("/bin"));
        } else {
            lay.systemPackage.installed = true;
            lay.systemPackage.manager = manager;
            lay.systemPackage.package = QStringLiteral("octomx");
            lay.systemPackage.upgrade = upgrade;
            lay.why = mx::upd::systemPackageWhy(lay.systemPackage);
        }
        return lay;
    }
    int m_n = 0;

    mx::UpdateChecker::Result newer() const
    {
        mx::UpdateChecker::Result r;
        r.outcome = mx::UpdateChecker::Outcome::Newer;
        r.release.tag = QStringLiteral("v99.0.0");
        r.release.version = QStringLiteral("99.0.0");
        r.release.name = QStringLiteral("OctoMX 99.00");
        r.release.body = QStringLiteral("## In this release\n\n* Something new\n");
        r.release.htmlUrl = QStringLiteral("https://github.com/robtacconelli/OctoMX/releases/tag/v99.0.0");
        r.current = QStringLiteral(MX_VERSION_FULL);
        return r;
    }

    // what the tip shows: plain, the value in it (bounded: line breaks may be put in, so compared without spaces)
    QString hoverTip(QWidget *w, QStringList *bad, const QString &where)
    {
        const QPoint c(5, 5);
        QHelpEvent he(QEvent::ToolTip, c, w->mapToGlobal(c));
        QApplication::sendEvent(w, &he);
        QLabel *tip = visibleTip();
        if (!tip) {
            *bad << where + QStringLiteral(": no tip shown");
            return QString();
        }
        if (isRich(tip))
            *bad << where + QStringLiteral(": rich tip: ") + shortText(tip->text());
        const QString t = tip->text();
        QToolTip::hideText();
        return t;
    }

private slots:
    void initTestCase()
    {
#ifdef Q_OS_MACOS
        QSKIP("no system package on macOS");
#endif
        QVERIFY(m_dir.isValid());
        QImage red(48, 24, QImage::Format_RGB32);
        red.fill(Qt::red);
        g_probePng = m_dir.filePath(QStringLiteral("zorblat-probe.png"));
        QVERIFY(red.save(g_probePng));
        SourceWatch::g_watching = true;
        m_app.start(m_dir.filePath(QStringLiteral("profile")));
        QVERIFY(controller());
    }
    void cleanupTestCase()
    {
        UpdateController::resetLayout();
        translation::setLanguage(QStringLiteral("en"));
        m_app.stop();
    }
    void init() { resetAccesses(); }

    // the control: the counter sees what Qt does with one of the values in a rich label (past the program)
    void counterSeesLoads()
    {
        QWidget host;
        host.resize(300, 200);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        for (const Value &v : hostileValues()) {
            if (!v.text.contains(QLatin1String("<img")) && !v.text.contains(QLatin1String("<link")))
                continue;
            resetAccesses();
            QLabel l(&host);
            l.setTextFormat(Qt::RichText);
            l.setText(v.text);
            l.show();
            QCoreApplication::processEvents();
            (void)l.grab();
            QVERIFY2(accesses() > 0, v.what);
        }
    }

    // the reader keeps what the package wrote: the line as it is (without the key), at most 200 characters; a carriage
    // return is dropped (the file is read in text mode)
    void readerKeepsTheValues()
    {
        auto asRead = [](QString t) { return t.remove(QLatin1Char('\r')).trimmed().left(200); };
        for (const Value &v : hostileValues()) {
            if (!v.oneLineInFile)
                continue;
            const mx::upd::Layout lay = layoutWith(v.text, v.text + QStringLiteral(" && upgrade"), true);
            QVERIFY2(lay.systemPackage.installed && !lay.ok, v.what);
            QCOMPARE(lay.systemPackage.manager, asRead(v.text));
            QCOMPARE(lay.systemPackage.upgrade, asRead(v.text + QStringLiteral(" && upgrade")));
            QVERIFY2(lay.why.contains(lay.systemPackage.manager) && lay.why.contains(lay.systemPackage.upgrade), v.what);
        }
        // 300 characters in the file: the first 200
        const QString longValue = QStringLiteral("Zorblat") + QString(300, QLatin1Char('y'));
        const mx::upd::Layout lay = layoutWith(longValue, longValue, true);
        QCOMPARE(lay.systemPackage.manager, longValue.left(200));
        QCOMPARE(accesses(), 0);
    }

    // the texts in English and in Italian, with ordinary values and with every hostile one
    void textsTranslatedValuesAsWritten_data()
    {
        QTest::addColumn<QString>("lang");
        QTest::newRow("en") << QStringLiteral("en");
        QTest::newRow("it") << QStringLiteral("it");
    }
    void textsTranslatedValuesAsWritten()
    {
        QFETCH(QString, lang);
        QVERIFY(translation::setLanguage(lang));
        const bool it = lang == QLatin1String("it");
        Settings *s = m_app.core->settings();
        s->setValue(QString(keys::updates::Mode), QStringLiteral("auto"));
        UpdateController *uc = controller();
        UpdateController::s_offerHook = {};
        QStringList bad;

        QList<Value> values = {{QStringLiteral("apt"), true, "apt"}};
        values += hostileValues();
        for (const Value &v : values) {
            for (bool viaFile : {true, false}) {
                if (viaFile && !v.oneLineInFile)
                    continue;
                const QString where = QStringLiteral("%1 (%2, %3)").arg(QLatin1String(v.what), lang,
                                                                       viaFile ? QStringLiteral("file") : QStringLiteral("direct"));
                const QString upgradeIn = QStringLiteral("sudo apt update && ") + v.text;
                const mx::upd::Layout lay = layoutWith(v.text, upgradeIn, viaFile);
                QVERIFY2(lay.systemPackage.installed, qPrintable(where));
                const QString manager = lay.systemPackage.manager, upgrade = lay.systemPackage.upgrade;
                UpdateController::setLayoutForTests(lay);

                // ---- Settings > Miscellaneous > System Integration
                {
                    SettingsDialog d(m_app.core, m_app.mw);
                    d.show();
                    QVERIFY(d.showPage(QStringLiteral("misc/system")));
                    QCoreApplication::processEvents();
                    auto *note = d.findChild<WrapLabel *>(QStringLiteral("updatesSystemPackage"));
                    QVERIFY2(note, qPrintable(where));
                    const QString frame = QCoreApplication::translate("QObject", "Installed by a system package (%1): its package manager installs new versions.");
                    if (it && frame.startsWith(QLatin1String("Installed by")))
                        bad << where + QStringLiteral(": the note is not translated");
                    if (note->text() != frame.arg(manager))
                        bad << where + QStringLiteral(": note ") + shortText(note->text());
                    if (!note->toolTip().contains(oneLine(upgrade)))
                        bad << where + QStringLiteral(": the command is not in the tip as written");
                    if (it && note->toolTip().contains(QLatin1String("software updates")))
                        bad << where + QStringLiteral(": the tip is not translated");
                    const QString tip = hoverTip(note, &bad, where + QStringLiteral(" note tip"));
                    if (!noSpace(tip).contains(noSpace(oneLine(upgrade))))
                        bad << where + QStringLiteral(": the shown tip lacks the command: ") + shortText(tip);
                    for (const char *m : {"auto", "ask"}) {
                        auto *r = d.findChild<QRadioButton *>(QStringLiteral("set_updates_mode_") + QLatin1String(m));
                        QVERIFY2(r && !r->isEnabled(), m);
                        if (it && r->toolTip().contains(QLatin1String("Not available")))
                            bad << where + QStringLiteral(": the disabled choice's tip is not translated");
                        hoverTip(r, &bad, where + QStringLiteral(" disabled choice tip"));
                    }
                    for (QLabel *l : d.findChildren<QLabel *>())
                        if (l->text().contains(kTok) && isRich(l))
                            bad << where + QStringLiteral(": rich label ") + l->objectName();
                    d.close();
                }

                // ---- the update box (Help > Check for Updates... finding a newer release)
                {
                    uc->showResult(newer(), true);
                    QMessageBox *mb = nullptr;
                    QTRY_VERIFY2((mb = m_app.mw->findChild<QMessageBox *>(QStringLiteral("updateBox"))) && mb->isVisible(), qPrintable(where));
                    const QString reason = coreText(lay.why);
                    if (!mb->text().contains(reason))
                        bad << where + QStringLiteral(": the box lacks the reason: ") + shortText(mb->text());
                    if (!mb->text().contains(manager) || !mb->text().contains(upgrade))
                        bad << where + QStringLiteral(": the box changed a value: ") + shortText(mb->text());
                    if (it && (reason == lay.why || mb->text().contains(QLatin1String("installed by a system package"))))
                        bad << where + QStringLiteral(": the reason is not translated: ") + shortText(reason);
                    for (QLabel *l : mb->findChildren<QLabel *>())
                        if (l->text().contains(kTok) && isRich(l))
                            bad << where + QStringLiteral(": rich label in the box ") + shortText(l->text());
                    (void)mb->grab();
                    mb->findChild<QAbstractButton *>(QStringLiteral("updateLater"))->click();
                    QTRY_VERIFY(!m_app.mw->findChild<QMessageBox *>(QStringLiteral("updateBox")) ||
                                !m_app.mw->findChild<QMessageBox *>(QStringLiteral("updateBox"))->isVisible());
                }
            }
        }

        // ---- Settings > Miscellaneous > Links and Files: the note of the registration for all users (no values)
        {
            auto *os = static_cast<FakeOsIntegration *>(OsIntegration::createFake());
            os->attach(s);
            for (bool &w : os->systemWide)
                w = true;
            {
                SettingsDialog d(m_app.core, m_app.mw);
                d.show();
                QVERIFY(d.showPage(QStringLiteral("misc/links")));
                QCoreApplication::processEvents();
                auto *note = d.findChild<WrapLabel *>(QStringLiteral("assocSystemPackageNote"));
                QVERIFY(note && note->isVisibleTo(&d));
                const QString want = QCoreApplication::translate(
                    "QObject", "Installed for all users by a system package, OctoMX is registered for these links and files. "
                               "Whether it opens them is each user's choice: the boxes above change it for you only.");
                QCOMPARE(note->text(), want);
                if (it && want.startsWith(QLatin1String("Installed for all users")))
                    bad << QStringLiteral("links note not translated");
                hoverTip(note, &bad, QStringLiteral("links note tip"));
                d.close();
            }
            delete os;
        }
        UpdateController::resetLayout();
        translation::setLanguage(QStringLiteral("en"));
        bad.removeDuplicates();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }
};

int main(int argc, char **argv)
{
    SourceWatch watch;
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstPkgTexts t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_pkg_texts.moc"
