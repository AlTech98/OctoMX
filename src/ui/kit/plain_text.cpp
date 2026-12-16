// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/plain_text.h"
#include "ui/kit/quit_guard.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QUrl>
#include <QtGui/QIcon>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QSystemTrayIcon>

#ifdef MX_HAVE_DBUS
#include <QtCore/QPointer>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusPendingCallWatcher>
#include <QtDBus/QDBusServiceWatcher>
#endif

namespace mx::ui {

namespace {

// Every QLabel is plain text unless the code asked for a format: Qt::AutoText (the default, Qt's guess from the
// first line) becomes Qt::PlainText when the label is polished. Qt polishes a widget before it is shown, laid out or
// measured by sizeHint, and its tool-tip label in the constructor, before the tip text is set: the guess never runs
// on a text. An explicit Qt::RichText (setRichText) is kept.
// [mac-2] Every QMessageBox is Qt's own box, never the system's (QMessageBox::Option::DontUseNativeDialog): on macOS
// Qt (6.5 and later) shows a box whose text does not look like rich text as a native NSAlert, which has no QLabel for
// this rule, sizes itself to any text, and from a show() without exec() runs its own modal loop. The option is set
// when the box gets its first child (its label, made in QMessageBox's constructor), before it can be shown. File,
// colour and font dialogs keep their native forms.
class PlainTextRule : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (e->type() == QEvent::Polish) {
            if (auto *l = qobject_cast<QLabel *>(o); l && l->textFormat() == Qt::AutoText)
                l->setTextFormat(Qt::PlainText);
        } else if (e->type() == QEvent::ChildAdded) {
            if (auto *box = qobject_cast<QMessageBox *>(o); box && !box->testOption(QMessageBox::Option::DontUseNativeDialog))
                box->setOption(QMessageBox::Option::DontUseNativeDialog);
        }
        return false;
    }
};

QString escaped(const QString &plain)
{
    QString s = plain.toHtmlEscaped();
    s.replace(QLatin1Char('\n'), QLatin1String("<br>"));
    return s;
}

} // namespace

void installPlainTextRule(QApplication *app)
{
    // once per application object: the filter lives and dies with it (a later QApplication gets its own)
    if (!app || app->property("mxPlainTextRule").toBool())
        return;
    app->setProperty("mxPlainTextRule", true);
    app->installEventFilter(new PlainTextRule(app));
}

RichText &RichText::text(const QString &plain)
{
    m_html += escaped(plain);
    return *this;
}

RichText &RichText::bold(const QString &plain)
{
    m_html += QLatin1String("<b>") + escaped(plain) + QLatin1String("</b>");
    return *this;
}

RichText &RichText::italic(const QString &plain)
{
    m_html += QLatin1String("<i>") + escaped(plain) + QLatin1String("</i>");
    return *this;
}

RichText &RichText::lineBreak()
{
    m_html += QLatin1String("<br>");
    return *this;
}

RichText &RichText::sized(const QString &plain, int pixelSize, bool bold)
{
    m_html += QStringLiteral("<span style=\"font-size:%1px%2\">%3</span>")
                  .arg(QString::number(qBound(1, pixelSize, 200)), bold ? QStringLiteral("; font-weight:bold") : QString(), escaped(plain));
    return *this;
}

RichText &RichText::link(const QString &plain, const QString &target)
{
    // the whole target (anchored: "$" alone would also accept a final line break)
    static const QRegularExpression word(QRegularExpression::anchoredPattern(QStringLiteral("[A-Za-z0-9-]+")));
    const QUrl u(target, QUrl::StrictMode);
    const bool https = u.isValid() && u.scheme() == QLatin1String("https") && !u.host().isEmpty();
    if (!https && !word.match(target).hasMatch())
        return text(plain);
    m_html += QStringLiteral("<a href=\"%1\">%2</a>").arg(target.toHtmlEscaped(), escaped(plain));
    return *this;
}

RichLabel::RichLabel(const RichText &text, QWidget *parent) : QLabel(parent)
{
    QLabel::setTextFormat(Qt::RichText);
    setRichText(text);
}

void RichLabel::setRichText(const RichText &text)
{
    QLabel::setText(text.html());
}

bool showsRichText(const QLabel *label)
{
    switch (label->textFormat()) {
    case Qt::RichText:
    case Qt::MarkdownText:
        return true;
    case Qt::AutoText:
        return Qt::mightBeRichText(label->text());
    default:
        return false;
    }
}

QString literalMenuText(const QString &text)
{
    QString s = text;
    s.replace(QLatin1Char('&'), QLatin1String("&&"));
    for (QChar &c : s)
        if (c == QLatin1Char('\t') || c == QLatin1Char('\n') || c == QLatin1Char('\r'))
            c = QLatin1Char(' ');
    return s;
}

QString stripMnemonics(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i) {
        if (text.at(i) == QLatin1Char('&')) {
            if (i + 1 < text.size() && text.at(i + 1) == QLatin1Char('&'))
                out += text.at(++i);
            continue;
        }
        out += text.at(i);
    }
    return out;
}

QString oneLine(const QString &text)
{
    QString s = text;
    for (QChar &c : s)
        if (c.category() == QChar::Other_Control || c == QChar::LineSeparator || c == QChar::ParagraphSeparator)
            c = QLatin1Char(' ');
    return s;
}

QString literalTitle(const QString &text)
{
    QString s = text;
    s.replace(QLatin1String("[*]"), QLatin1String("[*][*]"));   // Qt shows "[*][*]" as "[*]"
    return s;
}

// ------------------------------------------------------------------------------------------------ tray notices

namespace {
#ifdef MX_HAVE_DBUS
const QString kNoticeService = QStringLiteral("org.freedesktop.Notifications");

// What the desktop's notification service said about markup in a notice body, asked without waiting: when the tray
// icon is made and again each time the service gets an owner (a daemon started, replaced or back). One question per
// owner, never one per notice; nothing waits for the answer. Until the current owner has answered, and when it
// does not answer at all, the body counts as markup (escaped).
class NoticeCapabilities : public QObject {
public:
    explicit NoticeCapabilities(QObject *parent) : QObject(parent)
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            return;
        auto *w = new QDBusServiceWatcher(kNoticeService, bus, QDBusServiceWatcher::WatchForOwnerChange, this);
        connect(w, &QDBusServiceWatcher::serviceOwnerChanged, this,
                [this](const QString &, const QString &, const QString &owner) { ask(owner, false); });
        ask(QString(), true);   // whoever owns it now
    }
    // the current owner answered, and "body-markup" was not among its capabilities
    bool plain() const { return m_plain; }

private:
    void ask(const QString &owner, bool first)
    {
        const int asked = ++m_question;
        m_plain = false;
        if (owner.isEmpty() && !first)
            return;   // the service is gone: nobody to ask (a notice would start a new one: escaped until it answers)
        // to the owner itself: its answer counts only while it owns the service
        const QDBusMessage m = QDBusMessage::createMethodCall(owner.isEmpty() ? kNoticeService : owner, QStringLiteral("/org/freedesktop/Notifications"),
                                                              kNoticeService, QStringLiteral("GetCapabilities"));
        auto *call = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m), this);
        connect(call, &QDBusPendingCallWatcher::finished, this, [this, asked](QDBusPendingCallWatcher *c) {
            c->deleteLater();
            const QDBusMessage r = c->reply();
            if (asked != m_question || r.type() != QDBusMessage::ReplyMessage || r.signature() != QLatin1String("as"))
                return;   // a later owner, an error, no answer in time or an answer of another kind: stays escaped
            m_plain = !r.arguments().constFirst().toStringList().contains(QStringLiteral("body-markup"));
        });
    }

    int m_question = 0;
    bool m_plain = false;
};

QPointer<NoticeCapabilities> g_capabilities;

NoticeCapabilities *capabilities()
{
    if (!g_capabilities && qApp)
        g_capabilities = new NoticeCapabilities(qApp);   // lives and dies with the application object
    return g_capabilities;
}
#endif
} // namespace

void prepareTrayNotices()
{
#ifdef MX_HAVE_DBUS
    capabilities();
#endif
}

QString trayNoticeBody(const QString &body)
{
#ifdef MX_HAVE_DBUS
    // no session bus: Qt shows its own balloon (a plain label); with one, the notice may go to the notification
    // service (Qt sends it there when a StatusNotifier host was registered when the icon was made)
    if (!QDBusConnection::sessionBus().isConnected())
        return body;
    const NoticeCapabilities *c = capabilities();
    return c && c->plain() ? body : body.toHtmlEscaped();
#elif defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
    return body.toHtmlEscaped();   // a Qt without D-Bus: cannot ask, escape (the safe side)
#else
    return body;                   // Windows balloon, macOS notification: plain
#endif
}

void forgetTrayBackend()
{
#ifdef MX_HAVE_DBUS
    delete g_capabilities;
#endif
}

void trayNotice(QSystemTrayIcon *icon, const QString &title, const QString &body, const QIcon &picture, int msecs)
{
    if (icon && !quit::begun())   // [freeze-611] no new message once the quit has begun
        icon->showMessage(title, trayNoticeBody(body), picture, msecs);
}

} // namespace mx::ui
