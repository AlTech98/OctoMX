// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-files] see file_choice.h
#include "ui/file_choice.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QEvent>
#include <QtCore/QFileInfo>
#include <QtCore/QTimer>
#include <QtGui/QGuiApplication>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QSystemTrayIcon>

#include "mx/log_text.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/icons.h"
#include "ui/kit/plain_text.h"
#include "ui/main_window.h"
#include "ui/os_integration.h"
#include "ui/tray.h"

namespace mx::ui {

std::function<void(const QString &, const QString &)> FileChoice::s_noticeHook;

FileChoice::FileChoice(MainWindow *mw) : QObject(mw), m_mw(mw)
{
    setObjectName(QStringLiteral("fileChoice"));
    TransferService *ts = mw->core() ? mw->core()->transfers() : nullptr;
    if (!ts)
        return;
    connect(ts, &TransferService::filesToChoose, this, [this](const QString &id, const QList<int> &proposed) { ask(id, proposed, false); });
    connect(ts, &TransferService::transferRemoved, this, [this](const QString &id, bool upload) {
        if (!upload)
            forget(id);
    });
    connect(ts, &TransferService::transferChanged, this, [this](const TransferInfo &t) {
        // chosen in another way (the local API, a second window): this one has nothing to ask any more
        if (m_dlg && m_dlgWaits && t.id == m_dlgId && t.chooseFiles == 0)
            m_dlg->reject();
    });
    mw->installEventFilter(this);   // minimised and back
    if (TrayController *tray = TrayController::of(mw)) {
        connect(tray, &TrayController::hiddenChanged, this, [this](bool hidden) {
            if (!hidden)
                schedulePump();
        });
        if (QSystemTrayIcon *icon = tray->trayIcon())
            connect(icon, &QSystemTrayIcon::messageClicked, this, [this, tray] {
                if (m_queue.isEmpty() && !m_dlg)
                    return;
                tray->restore();
                schedulePump();
            });
    }
}

FileChoice *FileChoice::of(const MainWindow *mw)
{
    return mw ? mw->findChild<FileChoice *>(QStringLiteral("fileChoice"), Qt::FindDirectChildrenOnly) : nullptr;
}

BundleFilesDialog *FileChoice::window() const
{
    return m_dlg;
}

QStringList FileChoice::pending() const
{
    QStringList out;
    for (const Ask &a : m_queue)
        out << a.id;
    return out;
}

void FileChoice::ask(const QString &id, const QList<int> &proposed, bool byUser)
{
    if (id.isEmpty())
        return;
    if (m_dlg && m_dlgId == id) {   // it is open: to the front
        if (byUser) {
            m_dlg->show();
            m_dlg->raise();
            m_dlg->activateWindow();
        }
        return;
    }
    Ask a{id, proposed, byUser, false};
    for (int i = 0; i < m_queue.size(); ++i)
        if (m_queue.at(i).id == id) {
            a.noticed = m_queue.at(i).noticed && !byUser;
            m_queue.removeAt(i);
            break;
        }
    if (byUser) {
        m_queue.prepend(a);
        if (m_dlg) {   // the user asked for this one: the one shown waits for its turn again
            Ask back{m_dlgId, m_dlg->selectedIndexes(), false, true};
            const QString was = m_dlgId;
            m_dlgId.clear();
            m_dlg->close();   // its finished() does not give a choice: m_dlgId is cleared
            m_dlg = nullptr;
            if (known(was))
                m_queue.insert(1, back);
        }
    } else {
        m_queue << a;
    }
    schedulePump();
}

bool FileChoice::known(const QString &id) const
{
    return m_mw->core() && m_mw->core()->transfers() && !m_mw->core()->transfers()->transfer(id).id.isEmpty();
}

void FileChoice::schedulePump()
{
    if (m_pumpQueued)
        return;
    m_pumpQueued = true;
    QTimer::singleShot(0, this, [this] {
        m_pumpQueued = false;
        pump();
    });
}

bool FileChoice::mainShown() const
{
    if (TrayController *tray = TrayController::of(m_mw))
        if (tray->isHiddenToTray())
            return false;
    return m_mw->isVisible() && !m_mw->isMinimized();
}

bool FileChoice::userTyping() const
{
    QWidget *f = QApplication::focusWidget();
    if (!f)
        return false;
    if (auto *le = qobject_cast<QLineEdit *>(f))
        return !le->isReadOnly();
    // every field that takes typed text (the text boxes, editable lists, the chat input) takes the input method;
    // a read-only one does not
    return f->testAttribute(Qt::WA_InputMethodEnabled);
}

void FileChoice::pump()
{
    if (m_dlg || m_queue.isEmpty())
        return;
    if (!mainShown()) {
        for (Ask &a : m_queue)
            if (!a.noticed)
                notifyHidden(a);
        return;
    }
    const Ask a = m_queue.takeFirst();
    open(a);
}

void FileChoice::notifyHidden(Ask &a)
{
    a.noticed = true;
    const TransferInfo t = m_mw->core()->transfers()->transfer(a.id);
    if (t.id.isEmpty())
        return;
    const QString title = tr("Choose the files to download");
    const QString body = tr("%1: its list of files is here. The window opens when you come back to OctoMX.").arg(t.name);
    shownText(t.name, "tray message");   // [iss-10]
    if (s_noticeHook) {
        s_noticeHook(title, body);
        return;
    }
    if (!m_mw->core()->settings()->b(keys::misc::TrayBalloons))
        return;
    if (TrayController *tray = TrayController::of(m_mw))
        if (QSystemTrayIcon *icon = tray->trayIcon())
            if (icon->isVisible() && QSystemTrayIcon::supportsMessages())
                trayNotice(icon, title, body, appIcon(), 10000);
}

void FileChoice::open(const Ask &a)
{
    const TransferInfo t = m_mw->core()->transfers()->transfer(a.id);
    // a download that waits for the choice, or one whose torrent's other files a request would add
    const bool waits = t.chooseFiles == 2;
    const QList<BundleFile> files = (t.isBundle || t.torrentFiles.isEmpty()) ? t.files : t.torrentFiles;
    if (t.id.isEmpty() || files.size() < 2 || (!waits && a.proposed.isEmpty())) {
        schedulePump();
        return;
    }
    const QString name = (t.isBundle || t.torrentName.isEmpty()) ? t.name : t.torrentName;
    auto *dlg = new BundleFilesDialog(name, files, a.proposed, m_mw);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowModality(Qt::NonModal);
    dlg->setObjectName(QStringLiteral("bundleFilesDialog"));
    dlg->setProperty("transferId", a.id);
    // the disk of the target folder (a torrent's row: its folder; the bundle folder need not exist yet)
    dlg->setTargetFolder(QFileInfo(t.savePath).absolutePath());
    dlg->showAskSetting(m_mw->core()->settings());
    if (!waits) {
        // [mine-614] the torrent opened again while its row is in the list: the ticks are what the row wants now (the
        // engine's proposal), its complete files among them marked as here, and one line says that OK changes that
        // download (Cancel changes nothing)
        QList<int> here;
        for (const BundleFile &f : files)
            if (f.wanted && f.size > 0 && f.done >= f.size && (a.proposed.contains(f.index) || a.proposed.isEmpty()))
                here << f.index;
        dlg->setFilesHere(here);
        dlg->showInList();
    }
    m_dlg = dlg;
    m_dlgId = a.id;
    m_dlgWaits = waits;
    connect(dlg, &QDialog::finished, this, [this, dlg](int r) {
        const QString id = dlg->property("transferId").toString();
        const bool current = m_dlgId == id;
        if (r == QDialog::Accepted && current) {
            const QList<int> sel = dlg->selectedIndexes();
            m_mw->core()->transfers()->setWantedFiles(id, sel);
        }
        if (current) {
            m_dlg = nullptr;
            m_dlgId.clear();
        }
        schedulePump();   // the next one
    });
    // the focus: taken only when the user asked or OctoMX is the active program and nobody types in it
    const bool takeFocus = a.byUser || (QGuiApplication::applicationState() == Qt::ApplicationActive && !userTyping());
    const QPointer<QWidget> typing = takeFocus ? nullptr : QApplication::focusWidget();
    dlg->setAttribute(Qt::WA_ShowWithoutActivating, !takeFocus);
    if (!takeFocus)
        dlg->setFocusPolicy(Qt::NoFocus);
    dlg->show();
    if (takeFocus) {
        dlg->raise();
        dlg->activateWindow();
    } else if (typing) {
        // a window manager (or the platform) that makes a new window active anyway, now or a moment later: the field
        // keeps the focus, unless the user clicks into the window first
        m_typing = typing;
        m_quietUntil = QDateTime::currentMSecsSinceEpoch() + 1500;
        dlg->installEventFilter(this);
        if (QApplication::focusWidget() != typing)
            giveBackFocus();
    }
    qInfo("octomx: the files of a torrent to choose: the window is shown%s", takeFocus ? "" : " without the focus");
}

void FileChoice::forget(const QString &id)
{
    for (int i = m_queue.size() - 1; i >= 0; --i)
        if (m_queue.at(i).id == id)
            m_queue.removeAt(i);
    if (m_dlg && m_dlgId == id) {
        m_dlgId.clear();
        BundleFilesDialog *d = m_dlg;
        m_dlg = nullptr;
        d->reject();
    }
}

void FileChoice::giveBackFocus()
{
    if (!m_typing)
        return;
    m_typing->activateWindow();
    m_typing->setFocus(Qt::OtherFocusReason);
}

bool FileChoice::eventFilter(QObject *o, QEvent *e)
{
    if (m_dlg && o == m_dlg && m_typing) {
        if (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::KeyPress || QDateTime::currentMSecsSinceEpoch() > m_quietUntil) {
            m_typing = nullptr;   // the user turned to the window: it keeps what it gets from now on
        } else if (e->type() == QEvent::WindowActivate) {
            QTimer::singleShot(0, this, [this] { giveBackFocus(); });
        }
    }
    if (o == m_mw && (e->type() == QEvent::WindowStateChange || e->type() == QEvent::Show) && !m_queue.isEmpty())
        schedulePump();
    return QObject::eventFilter(o, e);
}

} // namespace mx::ui
