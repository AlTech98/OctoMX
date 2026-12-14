// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: how a file name is split into words and keywords (Protocol.md 10.1). Publisher, the one who
// looks for a file and the storing node must do exactly the same, the targets are hashes of these words.
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

namespace mx::ed3k {

struct NameWords {
    QStringList words;       // distinct, in the order of the name
    QStringList keywords;    // words of 2 bytes and more, without those of the extension
    QString ext;             // normalised, without the dot; empty = none
};
QString normaliseName(const QString &s);              // step 1
QStringList splitWords(const QString &normalised);    // steps 2 and 3; distinct
NameWords nameWords(const QString &fileName);
qint64 nameWordsCalls();                                // tests: how often nameWords ran
// the keywords a file is published under: 3 bytes and more, 2-byte ones only without a longer one
QStringList publishKeywords(const QString &fileName, int max = 40);
// the word a search looks under (the longest), empty when the text has no keyword; rest = the others
QString searchKeyword(const QString &text, QStringList *rest);

} // namespace mx::ed3k
