// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [pubview] the words for where a shared file is published (mx/publish_info.h): the "Published" column
// of Shared Files, its tool tip and the "Where Is This Shared?" window.
//
// The rule of the whole view: a state is only as strong as what the network confirmed. "Published" or "stored"
// is said only for Confirmed; Sent and InOurList say what we did, Waiting what comes, NotKnown "not known". Each
// network's own words (the eD2k server's list, Kad's stores, the BitTorrent announce, the Gnutella search table).
// Every text is translated (context mx::ui::PublishTexts) and has a note for the translators.
#pragma once

#include <QtCore/QCoreApplication>
#include <QtCore/QList>
#include <QtCore/QString>
#include <QtGui/QColor>

#include "mx/publish_info.h"

namespace mx::ui {

class PublishTexts {
    Q_DECLARE_TR_FUNCTIONS(mx::ui::PublishTexts)

public:
    // the mark of a state in the column: its form tells the state, the colour only repeats it
    // (confirmed a check mark, sent or in our list a full dot, waiting an open dot, not there a cross, not known "?")
    static QString mark(PublishState s);
    static QString partlyMark();             // a folder whose files are partly published (a half dot)
    static QColor markColor(PublishState s);
    static int weight(PublishState s);       // the column's sort: confirmed 3, sent and in our list 2, waiting 1
    static bool published(PublishState s) { return weight(s) >= 2; }
    // a network whose state is the same for every file because of the network (off, not connected): the column
    // leaves it out, the tool tip names it
    static bool networkWide(const PublishInfo &i);

    static QString stateWord(PublishState s);
    // [pubview] part 4: the State column's word for one answer: "Not connected" for Off because of no connection
    // (notConnected, no ultrapeer, not logged in), else stateWord(state)
    static QString stateWord(const PublishInfo &i);
    static QString notConnectedWord();           // the details window's State column: "Confirmed", "Waiting"
    // "stored on 9 nodes at 14:02, until 19:02"; withSince false: without "at 14:02" (the window has a Since column)
    static QString detail(const PublishInfo &i, bool withSince = true);
    static QString line(const PublishInfo &i);          // "Kad: " + detail
    static QString evidence(const PublishEvidence &e);  // "last asked for 12 min ago; 3 uploads; 1.2 GB uploaded"
    static QString fileTip(const QList<PublishInfo> &l);
    static QString counts(const PublishTotals &t);      // "3 confirmed, 37 waiting (of 40 files)"
    static QString folderTip(const QList<PublishTotals> &l);   // empty: being counted
    static QString when(const QDateTime &t);            // "14:02" today, else the short date and time
    static QString columnTitle();                       // "Published"
    static QString columnTip();                         // the header's tool tip: what the marks mean
};

} // namespace mx::ui
