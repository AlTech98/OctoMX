// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-files] OctoMX UI: the window "Select Files To Download" for a torrent of several files that waits for the
// user's choice (TransferService::filesToChoose: its list came, nothing of it is downloaded yet; or a request for the
// whole torrent would add files to a download of it). It is never in the way:
//   * not modal; several torrents open one after the other;
//   * it never takes the keyboard focus from another program, nor from a text field of OctoMX (shown without being
//     made active then);
//   * while the main window is minimised or in the tray nothing opens: the tray notification says it, and the window
//     opens when the main window comes back or the notification is clicked.
// OK gives the choice (setWantedFiles); Cancel or closing the window leaves the row waiting: a double click on it or
// Select Files... opens the window again (ask(id, {}, true)).
#pragma once

#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QString>
#include <QtWidgets/QWidget>

#include <functional>

namespace mx {
struct TransferInfo;
}

namespace mx::ui {

class MainWindow;
class BundleFilesDialog;

class FileChoice : public QObject {
    Q_OBJECT
public:
    explicit FileChoice(MainWindow *mw);
    static FileChoice *of(const MainWindow *mw);

    // the window for download `id`; proposed: the files ticked (empty: every file); byUser: a double click or
    // Select Files... (opens now and takes the focus)
    void ask(const QString &id, const QList<int> &proposed, bool byUser);
    BundleFilesDialog *window() const;
    QString windowId() const { return m_dlgId; }
    QStringList pending() const;   // waiting for their turn (not the one shown)

    static std::function<void(const QString &title, const QString &body)> s_noticeHook;   // tests: the tray message

protected:
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    struct Ask {
        QString id;
        QList<int> proposed;
        bool byUser = false;
        bool noticed = false;   // the tray said it already
    };
    void pump();
    void schedulePump();
    bool mainShown() const;
    bool userTyping() const;
    void open(const Ask &a);
    void notifyHidden(Ask &a);
    void forget(const QString &id);
    bool known(const QString &id) const;
    void giveBackFocus();
    MainWindow *m_mw;
    QList<Ask> m_queue;
    QPointer<BundleFilesDialog> m_dlg;
    QString m_dlgId;
    bool m_dlgWaits = false;   // the shown window is for a download that waits (not a widening): closed if it stops waiting
    bool m_pumpQueued = false;
    QPointer<QWidget> m_typing;   // the text field the user types in when the window opened (keeps the focus)
    qint64 m_quietUntil = 0;
};

} // namespace mx::ui
