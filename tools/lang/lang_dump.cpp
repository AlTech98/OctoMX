// SPDX-License-Identifier: GPL-3.0-or-later
// [lang-1] The texts of the settings schema the interface shows (labels, choices, connection types), one per
// line, for tools/lang/collect.py (src/ui/kit/schema_texts_gen.h). Used by tools/lang-update.sh and by
// tools/lang/check_all.sh (the ctest lang_checks and tools/release.sh: the generated file must list exactly
// these texts). Built on request only (ninja mx_langdump), in every tree, the release trees included.
#include <QtCore/QCoreApplication>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QTextStream>

#include "mx/settings_keys.h"

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QStringList out;
    QSet<QString> seen;
    auto add = [&](const QString &s) {
        const QString t = s.trimmed();
        if (t.isEmpty() || seen.contains(t))
            return;
        // a text with letters (a choice "100" or "#ffffff" is not translated)
        bool letters = false;
        for (const QChar c : t)
            letters = letters || c.isLetter();
        if (!letters)
            return;
        seen.insert(t);
        out << t;
    };
    for (const mx::SettingDef &d : mx::settingsSchema()) {
        add(d.label);   // hidden ones too: the Advanced page lists every key
        // the label without its unit (src/ui/dialogs/settings_pages.cpp settingLabel())
        QString l = d.label;
        static const QRegularExpression unit(QStringLiteral("\\s*\\((seconds|minutes|ms|KB/s|KB|MB|%|bytes)\\)$"));
        add(l.remove(unit));
        for (const QString &c : d.choiceLabels)
            add(c);
    }
    for (const QString &t : mx::connectionTypes()) {
        add(t);
        add(mx::connectionTypeLabel(t));
    }
    QTextStream ts(stdout);
    ts.setEncoding(QStringConverter::Utf8);
    for (const QString &s : out)
        ts << s << '\n';
    return 0;
}
