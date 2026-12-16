// SPDX-License-Identifier: GPL-3.0-or-later
// [audit-611] the clock of a profile (mx/profile_clock.h): kept in the profile's database, only forward, at most 7 days
// a start, by the monotonic clock during a session. A wall clock ahead, behind, both in turn, a program that is killed,
// a profile copied to a computer whose clock is elsewhere or carried between two of them, an entry that is lost or
// damaged: the profile's clock never jumps, and no stamp ages faster than the time that went
#include "core/database.h"
#include "mx/profile_clock.h"

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QScopeGuard>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

#include <limits>

using namespace mx;

namespace {
constexpr qint64 kDay = 24LL * 3600 * 1000;
constexpr qint64 kYear = 365 * kDay;
constexpr qint64 kSlack = 60 * 1000;   // a slow machine between two readings
} // namespace

class TstProfileClock : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;

    // one session of the profile at <path>: its clock when it opened and when it closed
    QPair<qint64, qint64> session(const QString &path, qint64 wallShift, bool kill = false)
    {
        ProfileClock::setWallShiftForTest(wallShift);
        auto *db = new Database;
        if (!db->open(path)) return {-1, -1};
        const qint64 opened = db->clock().now();
        QTest::qWait(20);
        const qint64 closed = db->clock().now();
        if (kill) {   // as a kill leaves it: no close (what the open and the timer wrote is in the file)
            db->saveClock();
            for (const QString &x : {QString(), QStringLiteral("-wal")}) {
                QFile::remove(path + QStringLiteral(".killed") + x);
                QFile::copy(path + x, path + QStringLiteral(".killed") + x);
            }
        }
        delete db;   // (closes)
        return {opened, closed};
    }

private slots:
    void cleanup() { ProfileClock::setWallShiftForTest(0); }

    void newProfileStartsAtTheWallClock()
    {
        ProfileClock c;
        c.start(QByteArray());
        QVERIFY(qAbs(c.now() - QDateTime::currentMSecsSinceEpoch()) < kSlack);
        const qint64 a = c.now();
        QTest::qWait(30);
        QVERIFY(c.now() >= a + 25);
        ProfileClock d;
        d.start("rubbish");
        QVERIFY(qAbs(d.now() - QDateTime::currentMSecsSinceEpoch()) < kSlack);
    }

    void stepsOfAStart_data()
    {
        QTest::addColumn<qint64>("wallMoved");
        QTest::addColumn<qint64>("clockMoved");
        QTest::newRow("an hour later") << 3600000LL << 3600000LL;
        QTest::newRow("3 days later") << 3 * kDay << 3 * kDay;
        QTest::newRow("a month later: 7 days") << 30 * kDay << ProfileClock::kMaxStepMs;
        QTest::newRow("a year ahead: 7 days") << kYear << ProfileClock::kMaxStepMs;
        QTest::newRow("a year behind: nothing") << -kYear << 0LL;
    }
    void stepsOfAStart()
    {
        QFETCH(qint64, wallMoved);
        QFETCH(qint64, clockMoved);
        const qint64 wall = QDateTime::currentMSecsSinceEpoch(), clock = wall - 5 * kYear;
        ProfileClock::setWallShiftForTest(wallMoved);
        ProfileClock c;
        c.start(QByteArray::number(clock) + ' ' + QByteArray::number(wall));
        QVERIFY2(qAbs(c.now() - (clock + clockMoved)) < kSlack, qPrintable(QString::number(c.now() - clock)));
    }

    // the profile in its database: ahead, behind, both in turn for ten sessions; it moves at most 7 days a start
    void aheadBehindInTurn()
    {
        const QString path = m_dir.filePath(QStringLiteral("turns/octomx.db"));
        auto first = session(path, 0);
        QVERIFY(first.first > 0);
        qint64 last = first.second;
        const qint64 shifts[] = {kYear, -kYear, kYear, 0, -kYear, -2 * kYear, kYear, 0, -kYear, 0};
        int n = 0;
        for (qint64 s : shifts) {
            const auto r = session(path, s);
            ++n;
            QVERIFY2(r.first >= last, "the clock of the profile went back");
            QVERIFY2(r.first <= last + ProfileClock::kMaxStepMs + kSlack, qPrintable(QStringLiteral("session %1 moved %2 ms").arg(n).arg(r.first - last)));
            last = r.second;
        }
        // ten sessions with a wrong clock in between: at most 7 days a start, in all far from a year
        QVERIFY(last - first.second <= 10 * (ProfileClock::kMaxStepMs + kSlack));
    }

    // a year behind for one session, then right: the clock moves at most 7 days (the review's clockBehindThenRight)
    void behindThenRight()
    {
        const QString path = m_dir.filePath(QStringLiteral("behind/octomx.db"));
        const auto a = session(path, 0);
        const auto b = session(path, -kYear);
        QVERIFY(b.first >= a.second && b.first <= a.second + kSlack);
        const auto c = session(path, 0);
        QVERIFY(c.first >= b.second && c.first <= b.second + ProfileClock::kMaxStepMs + kSlack);
    }

    // killed: what was kept is the clock at the last save; the next start goes on from there by the wall clock
    void killed()
    {
        const QString path = m_dir.filePath(QStringLiteral("kill/octomx.db"));
        const auto a = session(path, 0, true);
        ProfileClock::setWallShiftForTest(2 * 3600000LL);   // two hours later
        Database db;
        QVERIFY(db.open(path + QStringLiteral(".killed")));
        const qint64 now = db.clock().now();
        QVERIFY2(now >= a.second + 2 * 3600000LL - kSlack && now <= a.second + 2 * 3600000LL + kSlack, qPrintable(QString::number(now - a.second)));
        db.close();
    }

    // a profile copied to another computer whose clock is two years behind, then back
    void copiedToAnotherComputer()
    {
        const QString path = m_dir.filePath(QStringLiteral("copy/octomx.db")), other = m_dir.filePath(QStringLiteral("other/octomx.db"));
        const auto a = session(path, 0);
        QVERIFY(QDir().mkpath(m_dir.filePath(QStringLiteral("other"))));
        QVERIFY(QFile::copy(path, other));
        const auto b = session(other, -2 * kYear);
        QVERIFY(b.first >= a.second && b.first <= a.second + kSlack);
        const auto c = session(other, kYear);   // and to a third, a year ahead
        QVERIFY(c.first >= b.second && c.first <= b.second + ProfileClock::kMaxStepMs + kSlack);
    }
    // review (rev2-611): a kept clock near the end of qint64 (a damaged value that still reads as a number)
    void keptClockNearTheEnd()
    {
        ProfileClock c;
        c.start(QByteArray::number(std::numeric_limits<qint64>::max() - 1000) + ' ' + QByteArray::number(ProfileClock::wallMs() - 3600000));
        QTest::qWait(10);
        const qint64 now = c.now();
        ProfileClock next;
        next.start(c.saved());
        qInfo() << "now" << now << "saved" << c.saved() << "next start" << next.now() << "wall" << ProfileClock::wallMs();
        QVERIFY2(now > 0, "the clock ran over");
        // more than 5 years ahead of the wall clock: not usable, a start from the wall clock with its floor there
        QVERIFY(qAbs(next.now() - ProfileClock::wallMs()) < kSlack);
        QVERIFY(next.floor() >= ProfileClock::wallMs() - kSlack);
    }

    // [audit-611, review rev2-611 1] a profile carried between two computers, one 10 days ahead, 14 round trips: the
    // steps count only what goes past the highest wall clock seen, so the clock gains about 10 days in all, not 7 a trip
    void roundTripsBetweenTwoComputers()
    {
        const QString path = m_dir.filePath(QStringLiteral("trips/octomx.db"));
        QVERIFY(QDir().mkpath(m_dir.filePath(QStringLiteral("trips"))));
        const auto first = session(path, 0);
        qint64 last = first.second;
        for (int i = 0; i < 28; ++i) last = session(path, i % 2 ? 0 : 10 * kDay).second;
        qInfo() << "gained in 14 round trips (days)" << double(last - first.second) / kDay;
        QVERIFY2(last - first.second <= 10 * kDay + kSlack, qPrintable(QString::number(double(last - first.second) / kDay)));
    }

    // [review rev2-611 2, 4] an entry that is missing, cannot be read, is 0 or less, or is more than 5 years ahead: the
    // clock starts at the wall clock and its floor is there; a stamp from before counts from the floor (a clock that
    // lagged by months ends nothing early when it jumps to the wall clock)
    void unusableEntries_data()
    {
        QTest::addColumn<QByteArray>("entry");
        const QByteArray wall = QByteArray::number(ProfileClock::wallMs());
        QTest::newRow("missing") << QByteArray();
        QTest::newRow("unreadable") << QByteArray("\x01\x02");
        QTest::newRow("zero") << QByteArray("0 0");
        QTest::newRow("negative") << ("-5 " + wall);
        QTest::newRow("6 years ahead") << (QByteArray::number(ProfileClock::wallMs() + 6 * kYear) + ' ' + wall);
        QTest::newRow("6 years ahead, highest too") << (QByteArray::number(ProfileClock::wallMs() + 6 * kYear) + ' ' + wall + ' '
                                                        + QByteArray::number(ProfileClock::wallMs() + 6 * kYear));
        QTest::newRow("near the end") << (QByteArray::number(std::numeric_limits<qint64>::max()) + ' ' + wall);
    }
    void unusableEntries()
    {
        QFETCH(QByteArray, entry);
        ProfileClock c;
        c.start(entry);
        QVERIFY(qAbs(c.now() - ProfileClock::wallMs()) < kSlack);
        QVERIFY(c.floor() > 0 && c.floor() <= c.now());
        QVERIFY2(c.ageMs(c.now() - 100 * kDay) < kSlack, "a stamp of a lagging clock counted from itself");
        // the floor is kept: the next start (a right entry) still counts old stamps from it
        ProfileClock next;
        next.start(c.saved());
        QCOMPARE(next.floor(), c.floor());
        QVERIFY(next.ageMs(c.now() - 100 * kDay) < kSlack);
        // a usable entry of a clock 4 years ahead is used
        ProfileClock ahead;
        ahead.start(QByteArray::number(ProfileClock::wallMs() + 4 * kYear) + ' ' + QByteArray::number(ProfileClock::wallMs()));
        QVERIFY(ahead.now() > ProfileClock::wallMs() + 4 * kYear - kSlack);
        QCOMPARE(ahead.floor(), 0LL);
    }

    // a stamp more than a day ahead of the clock (another clock made it) counts from now; one within the day as it is
    void stampsAhead()
    {
        ProfileClock c;
        c.start(QByteArray::number(ProfileClock::wallMs() - 50 * kDay) + ' ' + QByteArray::number(ProfileClock::wallMs()));
        QVERIFY(c.ageMs(c.now() + kYear) < kSlack);
        QCOMPARE(c.ageMs(c.now() + 3600000), 0LL);
        QVERIFY(c.ageMs(c.now() - 91 * kDay) >= 91 * kDay);
    }
};

QTEST_GUILESS_MAIN(TstProfileClock)
#include "tst_profile_clock.moc"
