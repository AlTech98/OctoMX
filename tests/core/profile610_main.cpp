// SPDX-License-Identifier: GPL-3.0-or-later
// [audit-611] profile610 make <root> [heavy] | check <root>: built against the code of 6.10 by tests/core/profile610.sh.
// make: a profile of 6.10 with something in every store (profile610_maker.h); check: 6.10 opens the profile after the
// clean-up of 6.11 and finds every file, row and hash link that stays.
#include "profile610_maker.h"

#include <QtCore/QCoreApplication>
#include <cstdio>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments();
    if (a.size() >= 3 && a.at(1) == QLatin1String("make")) {
        const bool heavy = a.size() >= 4 && a.at(3) == QLatin1String("heavy");
        const bool ok = mx::profile610::makeProfile(a.at(2), heavy ? mx::profile610::heavyScale() : mx::profile610::Scale());
        std::printf("%s\n", ok ? "made" : "FAILED");
        return ok ? 0 : 1;
    }
    if (a.size() >= 3 && a.at(1) == QLatin1String("check")) {
        const QStringList bad = mx::profile610::checkProfile(a.at(2));
        for (const QString &b : bad) std::printf("MISSING %s\n", qPrintable(b));
        std::printf("%s\n", bad.isEmpty() ? "all there" : "FAILED");
        return bad.isEmpty() ? 0 : 1;
    }
    std::fprintf(stderr, "usage: profile610 make <root> [heavy] | check <root>\n");
    return 2;
}
