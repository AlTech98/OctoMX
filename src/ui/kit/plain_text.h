// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI [iss-13]: text that OctoMX did not write itself (file names, paths, nicknames, room names and topics,
// server and tracker messages, a router's name ...) is never interpreted: not as rich text, not as an accelerator,
// not as a resource to load.
//
// What is guaranteed (tests/ui/tst_iss13.cpp checks each point, counting file accesses at Qt's file engine):
// * Plain by default: installPlainTextRule() makes every QLabel of the program plain text when it is polished, before
//   it is shown or measured: the labels of every dialog, of every QMessageBox and of every tool tip (Qt polishes its
//   tip label before it gets its text). Qt's "looks like rich text" guess (Qt::AutoText) does not run on a text.
//   Limit: a label measured with heightForWidth() before it was ever polished still parses its text once (Qt does
//   not polish there); the source check allows heightForWidth() only on reviewed widgets.
//   The same rule makes every QMessageBox Qt's own box (on macOS not a native alert): the box that is checked here.
// * Rich text only from OctoMX's own pieces: setRichText() takes a RichText, built from a fixed set of elements
//   (text, bold, italic, a sized span, a line break, a link to an https address or to an action word). Every text in
//   it is escaped: a RichText cannot name a picture, a style sheet or any other resource.
// * The one text view that holds outside text (ChatOutput: chat rooms, server messages) is filled with plain text
//   and loads no resource at all (its loadResource answers every request with nothing).
// * '&' in a menu entry or a tab named by outside text: literalMenuText(); "[*]" in a window title: literalTitle().
// * Qt classes that interpret their text and are not needed (QWhatsThis, QTextEdit::append / setHtml, QErrorMessage
//   ...) are kept out of src/ui and src/app by the source check.
#pragma once

#include <QtCore/QString>
#include <QtWidgets/QLabel>

class QApplication;
class QIcon;
class QSystemTrayIcon;

namespace mx::ui {

// Application-wide (once per application object): the plain-text rule. Called at the start of main() and by
// installClassicLook().
void installPlainTextRule(QApplication *app);

// OctoMX's own rich text, made of a fixed set of pieces; every text in it is shown exactly as its characters
class RichText {
public:
    RichText &text(const QString &plain);                 // a newline is a line break
    RichText &bold(const QString &plain);
    RichText &italic(const QString &plain);
    RichText &lineBreak();
    // a span with a pixel font size (QWizard derives its title font from a point size; the classic look uses pixels)
    RichText &sized(const QString &plain, int pixelSize, bool bold = false);
    // a link: `target` is an https address or an action word (letters, digits, '-'; the label's linkActivated
    // handler acts on it); anything else is shown as plain text without a link
    RichText &link(const QString &plain, const QString &target);
    QString html() const { return m_html; }

private:
    QString m_html;
};

// The one label of rich text: OctoMX's own, from a RichText (Qt::RichText, kept by the rule). Its text can only ever
// come from a RichText: QLabel's setText(), setNum() and setTextFormat() are deleted here, so no outside text can
// reach a rich label later (tests/ui/tst_iss13.cpp checks that they do not compile; the source check allows
// Qt::RichText only in this file and for the Setup Wizard's titles)
class RichLabel : public QLabel {
public:
    explicit RichLabel(const RichText &text, QWidget *parent = nullptr);
    void setRichText(const RichText &text);
    void setText(const QString &) = delete;
    void setNum(int) = delete;
    void setNum(double) = delete;
    void setTextFormat(Qt::TextFormat) = delete;
};
// true when the label shows its text as rich text (explicit, or Qt's guess for a label not polished yet)
bool showsRichText(const QLabel *label);

// Outside text as a menu entry, a button or a tab text: '&' is a character (doubled), a tab or a newline is a space
// (a tab in a menu entry starts the shortcut column)
QString literalMenuText(const QString &text);
// What a menu entry or a button shows: "&&" is one '&', a single '&' (the accelerator mark) is not drawn
QString stripMnemonics(const QString &text);
// Outside text on one line, for a name in a tool tip: a line break, a tab or any other control character is a
// space (the lists draw a name on one line: there a line break is not drawn at all, a tab is a wide gap and another
// control character a box)
QString oneLine(const QString &text);
// Outside text in a window title: "[*]" (Qt's place of the "modified" mark) stays as it is
QString literalTitle(const QString &text);

// A tray notice, plain on every platform. On Linux with a session bus Qt may send it to the desktop's notification
// service (org.freedesktop.Notifications), which reads the body as markup when it has the "body-markup" capability.
// The body goes out as it is only when the service's current owner has said that it reads no markup; otherwise
// (asked but not answered yet, no answer, an error, no service) it is escaped. The question is asked without waiting
// (prepareTrayNotices(), and again when the service gets another owner): a notice never waits for the desktop.
// Without a session bus (Qt's own balloon), on Windows and on macOS the body goes out as it is.
void trayNotice(QSystemTrayIcon *icon, const QString &title, const QString &body, const QIcon &picture, int msecs);
// Ask the notification service now (when the tray icon is made); trayNotice() asks too if this was not called
void prepareTrayNotices();
// The body as the notice goes out on this desktop now (tests)
QString trayNoticeBody(const QString &body);
// tests: forget the answer and the watch (the next notice or prepareTrayNotices() asks again)
void forgetTrayBackend();

} // namespace mx::ui
