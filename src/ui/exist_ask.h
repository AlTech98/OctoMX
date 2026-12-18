// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-612] OctoMX UI: the questions before a download that meets a file that is here already.
//
// ExistAsk (case A): a new torrent download whose files have the names of files in its folder waits
// (TransferService::existingFilesFound, TransferInfo::existWait 2); this asks the user (ExistingFilesDialog) and gives
// the answer (answerExisting). As the window that chooses a torrent's files (file_choice.h) it is never in the way: not
// modal, one question at a time, nothing opens while the main window is minimised or in the tray (it opens when the
// window comes back), and a double click on the row or its menu opens it again (ask(id, true)).
//
// WindowStart: every start of the window (Search, Add Link..., a link or .torrent from the system, Browse) is made
// between TransferService::setStartMode(IfExists::Ask, again) and clearStartMode(), so that the engine holds a new
// torrent that meets files in its folder (the local API and the command line never do this).
//
// startChecked (case B): the window's starts that may be downloads of files that are here already
// (TransferService::hereFor): those whose file is still there (looked at off the main thread) are asked about in one
// question for all of them (AlreadyHereDialog); "Download again" starts them as DownloadRequest::again, Cancel starts
// none of them. The others start at once, as before.
#pragma once

#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QString>

#include <functional>

#include "mx/types.h"
#include "ui/dialogs/exist_dialogs.h"

namespace mx {
class Core;
}

namespace mx::ui {

class MainWindow;

class ExistAsk : public QObject {
    Q_OBJECT
public:
    explicit ExistAsk(MainWindow *mw);
    static ExistAsk *of(const MainWindow *mw);
    void ask(const QString &id, bool byUser);
    ExistingFilesDialog *window() const { return m_dlg; }
    QStringList pending() const { return m_queue; }

protected:
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    void pump();
    void schedulePump();
    bool mainShown() const;
    void open(const QString &id, bool byUser);
    void forget(const QString &id);
    MainWindow *m_mw;
    QStringList m_queue;
    QPointer<ExistingFilesDialog> m_dlg;
    QString m_dlgId;
    bool m_pumpQueued = false;
};

// the window's starts (see above)
class WindowStart {
public:
    explicit WindowStart(Core *core, bool again = false);
    ~WindowStart();
    WindowStart(const WindowStart &) = delete;
    WindowStart &operator=(const WindowStart &) = delete;

private:
    Core *m_core;
};

struct CheckedStart {
    QList<HereFile> here;                     // TransferService::hereFor / hereForHit of the request
    std::function<QString(bool again)> run;   // starts it (in a WindowStart); returns the id (empty: not started)
    QString tag;                              // the caller's (a link): given back with the id
    bool asks = true;                         // false: nobody to ask (the command line): no question, the request says it
};
using StartedList = QList<QPair<QString, QString>>;   // (tag, id) of the starts that were made
// the starts whose files are not here start now (in order): returned. The others start after the look at the disk and
// the question: done gets them (not called when none started)
StartedList startChecked(QWidget *parent, Core *core, const QList<CheckedStart> &starts, std::function<void(const StartedList &)> done = {});
// tests: how many looks at the disk are running (the window waits for none of them)
int checksRunning();

} // namespace mx::ui
