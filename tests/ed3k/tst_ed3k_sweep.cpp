// SPDX-License-Identifier: GPL-3.0-or-later
// [audit-611] ed3k keeps the BLAKE3 tree of a file only while it means something: a root not listed for 24 h of
// running time after complete scans of the library goes with its tree; one whose file is away stays 90 days; a scan
// that is not complete makes nothing go and no time count; roots.txt of 6.10 (lines twice, trees without a line) is
// made clean.
#include <QtTest/QtTest>

#include "ed3k_test_util.h"
#include "mx/profile_clock.h"

using namespace mx;
using namespace mx::ed3k;

namespace {

class SweepLibrary : public FakeLibrary {
public:
    bool complete = true;
    QList<SharedFile> away;
    bool scanComplete() const override { return complete; }
    QList<SharedFile> awayFiles() const override { return away; }
};

QByteArray content(int seed)
{
    QByteArray d(int(3 * kBlock + 100), Qt::Uninitialized);
    QRandomGenerator g{quint32(seed)};
    for (char &c : d) c = char(g.generate());
    return d;
}

QStringList rootLines(const QString &dir)
{
    QFile f(QDir(dir).filePath(QStringLiteral("roots.txt")));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromLatin1(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

constexpr qint64 kHour = 3600LL * 1000;
constexpr qint64 kDay = 24 * kHour;

QByteArray kept(qint64 clock) { return QByteArray::number(clock) + ' ' + QByteArray::number(ProfileClock::wallMs()); }

} // namespace

class TestEd3kSweep : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        ShareIndex::s_sweepClockShift = 0;
        ShareIndex::s_sweepRunExtraMs = 0;
    }

    void treesOfFilesNoLongerShared()
    {
        QTemporaryDir dir;
        SweepLibrary lib;
        const SharedFile a = lib.add(QStringLiteral("a.bin"), content(1)), b = lib.add(QStringLiteral("b.bin"), content(2)),
                         c = lib.add(QStringLiteral("c.bin"), content(3));
        QByteArray ra, rb, rc;
        {
            ShareIndex idx(&lib, dir.path());
            idx.setFiles({a, b, c});
            QTRY_COMPARE_WITH_TIMEOUT(idx.waiting(), 0, 60000);
            ra = idx.rootOf(a);
            rb = idx.rootOf(b);
            rc = idx.rootOf(c);
            QVERIFY(!ra.isEmpty() && !rb.isEmpty() && !rc.isEmpty());
            const auto tree = [&](const QByteArray &r) { return QFileInfo::exists(dir.filePath(QStringLiteral("trees/") + QString::fromLatin1(r.toHex()))); };
            QVERIFY(tree(ra) && tree(rb) && tree(rc));
            // b is unshared, c's drive is away
            idx.setFiles({a});
            lib.away = {c};
            ShareIndex::s_sweepRunExtraMs = 20 * kHour;
            idx.sweep();
            QVERIFY(tree(rb));   // 20 h: not yet
            // a scan that is not complete: nothing goes, no time counts
            lib.complete = false;
            ShareIndex::s_sweepRunExtraMs = 48 * kHour;
            idx.sweep();
            QVERIFY(tree(rb));
            lib.complete = true;
            ShareIndex::s_sweepRunExtraMs = 0;
        }
        // the 20 h are kept over a restart
        {
            ShareIndex idx(&lib, dir.path());
            const auto tree = [&](const QByteArray &r) { return QFileInfo::exists(dir.filePath(QStringLiteral("trees/") + QString::fromLatin1(r.toHex()))); };
            idx.setFiles({a});
            ShareIndex::s_sweepRunExtraMs = 5 * kHour;
            idx.sweep();
            QVERIFY(!tree(rb));   // 25 h of running time: gone, with its line
            QVERIFY(tree(ra));
            QVERIFY(tree(rc));    // away: stays
            QCOMPARE(rootLines(dir.path()).size(), 2);
            QCOMPARE(idx.forgottenRoots(), 1);
            // 91 days after it was last listed, the away file's tree goes too
            ShareIndex::s_sweepClockShift = 91LL * 24 * kHour;
            idx.sweep();
            QVERIFY(!tree(rc));
            QVERIFY(tree(ra));
            QCOMPARE(rootLines(dir.path()), QStringList{QString::fromLatin1(QByteArray::number(a.size) + '-' + a.hashes.sha1.toHex() + ' ' + ra.toHex())});
        }
    }

    // what 6.10 left: a line twice, a damaged line, a tree no line names; a file of someone else stays
    void leftoversOf610()
    {
        QTemporaryDir dir;
        SweepLibrary lib;
        const SharedFile a = lib.add(QStringLiteral("a.bin"), content(7));
        QByteArray ra;
        {
            ShareIndex idx(&lib, dir.path());
            idx.setFiles({a});
            QTRY_COMPARE_WITH_TIMEOUT(idx.waiting(), 0, 60000);
            ra = idx.rootOf(a);
        }
        const QString line = rootLines(dir.path()).value(0);
        {
            QFile f(dir.filePath(QStringLiteral("roots.txt")));
            QVERIFY(f.open(QIODevice::Append));
            f.write((line + QStringLiteral("\n") + line + QStringLiteral("\nbroken line\n")).toLatin1());
        }
        QFile::remove(dir.filePath(QStringLiteral("roots-seen.txt")));   // 6.10 has none
        const QString orphan = dir.filePath(QStringLiteral("trees/") + QString(64, QLatin1Char('a')));
        QVERIFY(QFile(orphan).open(QIODevice::WriteOnly));
        const QString mine = dir.filePath(QStringLiteral("trees/notes.txt"));
        QVERIFY(QFile(mine).open(QIODevice::WriteOnly));
        QCOMPARE(rootLines(dir.path()).size(), 4);
        ShareIndex idx(&lib, dir.path());
        idx.setFiles({a});
        idx.sweep();
        QCOMPARE(rootLines(dir.path()), QStringList{line});
        QVERIFY(!QFileInfo::exists(orphan));
        QVERIFY(QFileInfo::exists(mine));
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("trees/") + QString::fromLatin1(ra.toHex()))));
        // a root of 6.10 counts as listed at the first start: not gone at once
        idx.setFiles({});
        ShareIndex::s_sweepRunExtraMs = kHour;
        idx.sweep();
        QCOMPARE(rootLines(dir.path()).size(), 1);
    }
    // review (rev2-611, tst_rev2clock): two ways a stamp of ed3k was not on the profile's clock
    // the profile's clock is 120 days ahead of the wall clock (its first start had the wall clock ahead; it never goes
    // back). A root without a line in roots-seen.txt (6.10 added it, or a kill came before the 10 minutes of the first
    // sweep) was stamped by the constructor before the clock was set: by the wall clock (the clock is given to the
    // constructor now). Its file goes away: its tree goes at
    // the first sweep, after minutes, not after 90 days
    void wallStampBeforeTheClock_data()
    {
        QTest::addColumn<qint64>("ahead");
        QTest::newRow("clock = wall") << 0LL;
        QTest::newRow("clock 120 days ahead") << 120 * kDay;
    }
    void wallStampBeforeTheClock()
    {
        QFETCH(qint64, ahead);
        QTemporaryDir dir;
        SweepLibrary lib;
        const SharedFile a = lib.add(QStringLiteral("a.bin"), content(11));
        ProfileClock clock;
        clock.start(kept(ProfileClock::wallMs() + ahead));
        QByteArray ra;
        {
            ShareIndex idx(&lib, dir.path(), &clock);
            idx.setFiles({a});
            QTRY_COMPARE_WITH_TIMEOUT(idx.waiting(), 0, 60000);
            ra = idx.rootOf(a);
            QVERIFY(!ra.isEmpty());
        }
        // a kill before the first sweep: roots.txt has the line, roots-seen.txt has none
        QFile::remove(dir.filePath(QStringLiteral("roots-seen.txt")));
        const QString tree = dir.filePath(QStringLiteral("trees/") + QString::fromLatin1(ra.toHex()));
        QVERIFY(QFileInfo::exists(tree));
        // the next start: the file's drive is away (the library says so after a complete scan)
        ShareIndex idx(&lib, dir.path(), &clock);
        lib.away = {a};
        idx.sweep();
        qInfo() << "clock ahead by days" << ahead / kDay << "tree kept" << QFileInfo::exists(tree);
        QVERIFY2(QFileInfo::exists(tree), "the tree of a file away for minutes went");
    }

    // the profile's clock lags the wall clock by 100 days (a computer started once a month: each start adds 7 days at
    // most). Its kv entry is lost or damaged: the clock starts again at the wall clock, 100 days later. A root listed
    // minutes ago, its file away now, went at once (a stamp from before the restart counts from it now)
    void resetToTheWallWhileLagging()
    {
        QTemporaryDir dir;
        SweepLibrary lib;
        const SharedFile a = lib.add(QStringLiteral("a.bin"), content(12));
        QByteArray ra;
        {
            ProfileClock clock;
            clock.start(kept(ProfileClock::wallMs() - 100 * kDay));
            ShareIndex idx(&lib, dir.path(), &clock);
            idx.setFiles({a});
            QTRY_COMPARE_WITH_TIMEOUT(idx.waiting(), 0, 60000);
            ra = idx.rootOf(a);
            idx.sweep();   // roots-seen.txt written (listed now, by the lagging clock)
        }
        const QString tree = dir.filePath(QStringLiteral("trees/") + QString::fromLatin1(ra.toHex()));
        QVERIFY(QFileInfo::exists(tree));
        ProfileClock clock;
        clock.start("garbage");   // what start() does with an entry that cannot be read, is 0, or is missing
        ShareIndex idx(&lib, dir.path(), &clock);
        lib.away = {a};
        idx.sweep();
        qInfo() << "after a reset to the wall clock: tree kept" << QFileInfo::exists(tree);
        QVERIFY2(QFileInfo::exists(tree), "the tree of a file away for minutes went (the clock jumped to the wall)");
    }

};

QTEST_MAIN(TestEd3kSweep)
#include "tst_ed3k_sweep.moc"
