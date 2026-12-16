// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/problem_report_dialog.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QStandardPaths>
#include <QtGui/QClipboard>
#include <QtGui/QDesktopServices>
#include <QtGui/QGuiApplication>
#include <QtGui/QTextBlock>
#include <QtGui/QTextCursor>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QScrollBar>

#include "mx/crash_handler.h"
#include "mx/problem_report.h"
#include "mx/services.h"
#include "ui/kit/icons.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"

namespace mx::ui {

std::function<QString(QWidget *, const QString &)> ProblemReportDialog::s_saveHook;
std::function<void(const QString &)> ProblemReportDialog::s_openUrlHook;

ProblemReportDialog *ProblemReportDialog::open(mx::Core *core, QWidget *parent, bool afterUncleanStop, const QDateTime &sessionStart)
{
    auto *d = new ProblemReportDialog(core, afterUncleanStop, sessionStart, parent);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->show();
    d->raise();
    return d;
}

ProblemReportDialog::ProblemReportDialog(mx::Core *core, bool afterUncleanStop, const QDateTime &sessionStart, QWidget *parent)
    : QDialog(parent), m_core(core)
{
    setObjectName(QStringLiteral("problemReport"));
    setWindowTitle(tr("Problem Report"));
    setWindowIcon(appIcon());
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setFixedSize(SS(560, 440));

    // the crash file: of the last session, or (Help menu) one that is not older than two weeks
    QString crash;
    QFile f(crash::crashFile(core->profileDir()));
    if (f.open(QIODevice::ReadOnly)) crash = QString::fromUtf8(f.read(64 * 1024));
    const QDateTime when = crash::crashTime(crash);
    if (afterUncleanStop ? !crash::previousSessionCrashed() : when < QDateTime::currentDateTime().addDays(-14)) crash.clear();
    m_crash = afterUncleanStop;
    if (afterUncleanStop) m_logEnd = !crash.isEmpty() && when.isValid() ? when.addSecs(2) : sessionStart;

    auto *head = new WrapLabel(tr("This is the whole report. Read it, change or delete what you like, and write what happened. "
                                  "OctoMX sends nothing: copy or save the text, or open the project page and paste it there."), this);
    head->setObjectName(QStringLiteral("reportHead"));
    head->setGeometry(SR(12, 10, 536, 30));

    m_text = new QPlainTextEdit(this);
    m_text->setObjectName(QStringLiteral("reportText"));
    m_text->setToolTip(tr("The report as it is copied or saved. You can change everything in it."));
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_text->setPlainText(report::text(core, crash, afterUncleanStop));
    m_text->setGeometry(SR(12, 46, 536, 312));
    // the empty line under "What happened"
    QTextCursor c(m_text->document()->findBlockByNumber(3));
    m_text->setTextCursor(c);

    m_log = new QCheckBox(tr("Include the last log lines"), this);
    m_log->setObjectName(QStringLiteral("reportLog"));
    m_log->setToolTip(tr("Add the last lines of the log to the text above. File names, paths, addresses, user names, searches and "
                         "links in them are replaced first."));
    m_log->setGeometry(SR(12, 364, 536, 16));
    connect(m_log, &QCheckBox::toggled, this, &ProblemReportDialog::showLog);

    m_note = new StaticText(QString(), this);
    m_note->setObjectName(QStringLiteral("reportNote"));
    m_note->setGeometry(SR(12, 384, 536, 16));

    struct B { const char *name; QString text, tip; int x, w; void (ProblemReportDialog::*slot)(); };
    const B buttons[] = {
        {"reportCopy", tr("Copy"), tr("Copy the whole text to the clipboard."), 12, 80, &ProblemReportDialog::copyReport},
        {"reportSave", tr("Save..."), tr("Save the whole text as a file."), 98, 80, &ProblemReportDialog::saveReport},
        {"reportGitHub", tr("Open GitHub"), tr("Open the page for a new issue of the OctoMX project in your browser (you need a GitHub "
                                               "account). Press Copy first and paste the report there. What you post there is public."),
         184, 100, &ProblemReportDialog::openGitHub},
    };
    for (const B &b : buttons) {
        auto *p = new PushButton(b.text, this);
        p->setObjectName(QLatin1String(b.name));
        p->setToolTip(b.tip);
        p->setAutoDefault(false);
        p->setGeometry(SR(b.x, 406, b.w, 23));
        connect(p, &QPushButton::clicked, this, b.slot);
    }
    auto *close = new PushButton(tr("Close"), this);
    close->setObjectName(QStringLiteral("reportClose"));
    close->setToolTip(tr("Close this window. Nothing is sent."));
    close->setAutoDefault(false);
    close->setGeometry(SR(468, 406, 80, 23));
    connect(close, &QPushButton::clicked, this, &QDialog::close);
}

QString ProblemReportDialog::reportText() const
{
    return m_text->toPlainText();
}

// the log lines are the end of the text: from their heading on (what the user wrote before it stays)
void ProblemReportDialog::showLog(bool on)
{
    QTextCursor c = m_text->document()->find(QLatin1String(report::kLogHeading));
    const bool there = !c.isNull();
    if (on == there) return;
    if (on) {
        c = QTextCursor(m_text->document());
        c.movePosition(QTextCursor::End);
        const int at = c.position();
        c.insertText(QStringLiteral("\n") + report::logText(m_core, m_logEnd));
        c.setPosition(at + 1);
        m_text->setTextCursor(c);
        m_text->verticalScrollBar()->setValue(c.blockNumber());   // the heading is the first visible line
    } else {
        c.setPosition(qMax(0, c.selectionStart() - 1));
        c.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        c.removeSelectedText();
    }
}

void ProblemReportDialog::copyReport()
{
    QGuiApplication::clipboard()->setText(reportText());
    m_note->setText(tr("The report is in the clipboard."));
}

void ProblemReportDialog::saveReport()
{
    const QString suggested = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
                                  .filePath(QStringLiteral("octomx-problem-report-%1.txt").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmm"))));
    const QString path = s_saveHook ? s_saveHook(this, suggested)
                                    : QFileDialog::getSaveFileName(this, tr("Save Report"), suggested, tr("Text files (*.txt);;All files (*)"));
    if (path.isEmpty()) return;
    QFile f(path);
    const QByteArray text = reportText().toUtf8();
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(text) != text.size() || !f.flush()) {
        m_note->setText(tr("Could not write %1: %2").arg(QDir::toNativeSeparators(path), f.errorString()));
        return;
    }
    m_note->setText(tr("Report saved to %1").arg(QDir::toNativeSeparators(path)));
}

void ProblemReportDialog::openGitHub()
{
    const QUrl url = report::issueUrl(m_crash);
    if (s_openUrlHook) {
        s_openUrlHook(url.toString(QUrl::FullyEncoded));
    } else if (qEnvironmentVariableIsSet("MX_LAUNCH_LOG") || qEnvironmentVariableIsSet("MX_OS_ROOT")) {   // scripted runs
        qInfo("octomx: would open %s", qUtf8Printable(url.toString(QUrl::FullyEncoded)));
    } else if (!QDesktopServices::openUrl(url)) {
        m_note->setText(tr("The browser could not be opened."));
        return;
    }
    m_note->setText(tr("The page is open in your browser. Press Copy here and paste the report there."));
}

} // namespace mx::ui
