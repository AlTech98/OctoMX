// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI [ask-612]: the two questions before a download that meets a file that is here already.
//
// ExistingFilesDialog (case A): a new torrent's files have the names of files that are in its folder already
// (TransferInfo::existWait 2). It names the file (or the number of files and the first few) and the folder, says
// whether the size is the same, and offers "Save under a new name" (the default button), "Use my file" (the text says
// that the file is changed if it is not the same) and Cancel (the download is not added). No "replace".
//
// AlreadyHereDialog (case B): "You already have this file. Download it again?" for one request or several at once (one
// question for all of them), with the place of each: "Download again", "Open folder" (the dialog stays open) and
// Cancel (the default button).
//
// ClearCompleteDialog [clear-612] (#62): before Transfers ▸ Clear Complete takes finished downloads off the list: how many
// leave it, that their files stay on the disk and nothing is deleted, and (torrents among them) that a torrent goes on
// seeding while its files are shared and is in the list again when it is added again. "Clear" / Cancel (the default).
//
// Classic message boxes as the remove questions (icon, text, buttons right-aligned). The texts are built by free
// functions so tests read exactly what the user reads.
#pragma once

#include <functional>

#include <QtWidgets/QDialog>

#include "mx/types.h"

class QLabel;
class QPushButton;

namespace mx::ui {

class WrapLabel;

struct ExistTexts {
    QString title;
    QString what;        // "\"x\" is already in <folder>." / "3 files of \"x\" are already in <folder>:"
    QString list;        // several: the first few, one per line
    QString size;        // the same size or not
    QString wait;        // nothing happens until the answer
    QString newName;     // what "Save under a new name" does
    QString useMine;     // what "Use my file" does (bold: it changes the file)
    QString newButton, mineButton;
};
ExistTexts existTexts(const TransferInfo &t);

class ExistingFilesDialog : public QDialog {
    Q_OBJECT
public:
    explicit ExistingFilesDialog(const TransferInfo &t, QWidget *parent = nullptr);
    // int(IfExists): NewName, UseMine or Cancel (the buttons); kNoAnswer: closed (Escape, the title bar): the row waits
    static constexpr int kNoAnswer = -9;
    int answer() const { return m_answer; }
    const ExistTexts &texts() const { return m_texts; }
    QPushButton *newNameButton() const { return m_new; }
    QPushButton *useMineButton() const { return m_mine; }
    QPushButton *cancelButton() const { return m_cancel; }

private:
    ExistTexts m_texts;
    int m_answer = kNoAnswer;
    QPushButton *m_new = nullptr, *m_mine = nullptr, *m_cancel = nullptr;
};

struct HereTexts {
    QString title;
    QString question;    // "You already have this file. Download it again?"
    QString list;        // where: one line per file (the first 6, "and 2 more")
    QString onlyOnce;    // a torrent of the list is not downloaded again
    QString againButton, folderButton;
    bool canAgain = true;
};
HereTexts hereTexts(const QList<HereFile> &files);

class AlreadyHereDialog : public QDialog {
    Q_OBJECT
public:
    enum Choice { Cancel = 0, Again };
    explicit AlreadyHereDialog(const QList<HereFile> &files, QWidget *parent = nullptr);
    Choice choice() const { return m_choice; }
    const HereTexts &texts() const { return m_texts; }
    QPushButton *againButton() const { return m_again; }
    QPushButton *folderButton() const { return m_folder; }
    QPushButton *cancelButton() const { return m_cancel; }
    // tests: instead of exec(); return the Choice
    static std::function<int(AlreadyHereDialog *)> s_execHook;
    static std::function<void(const QString &path)> s_openHook;   // tests: "Open folder" without a file manager
    Choice ask();

private:
    QList<HereFile> m_files;
    HereTexts m_texts;
    Choice m_choice = Cancel;
    QPushButton *m_again = nullptr, *m_folder = nullptr, *m_cancel = nullptr;
};

// ================================================================================= Clear Complete
struct ClearTexts {
    QString title;
    QString question;    // "Remove the 3 finished downloads from the list?"
    QString keep;        // their files stay, nothing is deleted
    QString torrents;    // torrents among them that go on seeding, they come back when added again (may be empty)
    QString stopped;     // [mine-612] torrents among them that have stopped seeding: they stay stopped (may be empty)
    QString clearButton;
};
// finished: the downloads that leave the list (finished, also those the filter hides); torrents: those among them that
// are torrents and go on seeding without their row; stopped: [mine-612] the torrents among them that do not (stopped at
// the seed limit, seeding paused by the user, or seeding of finished torrents off)
ClearTexts clearTexts(int finished, int torrents, int stopped = 0);

class ClearCompleteDialog : public QDialog {
    Q_OBJECT
public:
    ClearCompleteDialog(int finished, int torrents, int stopped, QWidget *parent = nullptr);
    const ClearTexts &texts() const { return m_texts; }
    QPushButton *clearButton() const { return m_clear; }
    QPushButton *cancelButton() const { return m_cancel; }
    // tests: instead of exec(); return QDialog::Accepted to clear
    static std::function<int(ClearCompleteDialog *)> s_execHook;
    bool ask();   // true: clear

private:
    ClearTexts m_texts;
    QPushButton *m_clear = nullptr, *m_cancel = nullptr;
};

} // namespace mx::ui
