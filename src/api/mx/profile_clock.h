// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [audit-611] the clock of a profile. Times that end something after a while (the 90 days of the clean-up,
// the times a network keeps what it has for a file that is away) are counted on it, not on the wall clock: a wall
// clock that is wrong for a while (a year ahead or behind, for one session or ten, a profile carried between computers
// whose clocks differ) then ends nothing early.
//
// Milliseconds that only move forward. During a session the clock runs by the monotonic clock. At a start it moves by
// the time the wall clock went past the HIGHEST wall clock this profile has seen, never by less than 0 and never by more
// than kMaxStepMs: a step back counts 0, and a step forward again counts only what goes past the highest time seen, so
// a profile carried between two computers, one 10 days ahead, gains nothing by the round trips. The price: after the
// wall clock was once a year ahead, only running time counts for that year (things are kept longer). A computer used
// once a month keeps things longer by the days it was off beyond 7 as well. All of that is the safe side.
//
// The profile keeps it (the core: kv "profileClock" in the database, written every hour and at the close; a program
// that is killed loses nothing by it, the next start adds the time since). A kept entry that is missing, cannot be
// read, is 0 or less, or is more than 5 years ahead of the wall clock (its time or the highest wall clock it kept) is
// not used: the clock starts at the wall clock and marks that moment as its floor. A stamp from before the floor counts
// from the floor (ageMs()): a clock that lagged by months and jumps to the wall clock ends nothing early, wherever its
// stamps are kept (the database, files of the engine and of the networks). A profile of 6.10 (no entry) starts so too:
// what 6.10 stamped counts from the first start of 6.11. The floor is kept with the clock. A stamp more
// than a day in the future (made by another clock) counts from now. Count ages with ageMs(), not with now() - stamp.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QElapsedTimer>
#include <QtCore/QtGlobal>

namespace mx {

class ProfileClock {
public:
    static constexpr qint64 kMaxStepMs = 7LL * 24 * 3600 * 1000;
    static constexpr qint64 kUnusableAheadMs = 5LL * 365 * 24 * 3600 * 1000;
    static constexpr qint64 kFutureSlackMs = 24LL * 3600 * 1000;

    // at a start, from what saved() gave last time (empty: a new profile)
    void start(const QByteArray &saved);
    bool started() const { return m_started; }
    // the profile's time now (any thread once started; before: the wall clock)
    qint64 now() const;
    // how long ago a stamp of this clock was, as far as the clock can vouch for it: counted from the floor when it is
    // older (the clock started again without a usable entry since), from now when it is more than a day ahead; >= 0
    qint64 ageMs(qint64 stamp) const;
    qint64 floor() const { return m_floor; }
    // what to keep in the profile: "<clock> <wall clock now> <highest wall clock seen> <floor>"
    QByteArray saved() const;

    static qint64 wallMs();                        // the wall clock (moved by setWallShiftForTest)
    static void setWallShiftForTest(qint64 ms);    // tests: a wall clock that is wrong (ahead > 0, behind < 0)
    static void setShiftForTest(qint64 ms);        // tests: every profile clock this much later ("91 days later")

private:
    qint64 m_base = 0;
    qint64 m_highestWall = 0;
    qint64 m_floor = 0;
    QElapsedTimer m_mono;
    bool m_started = false;
};

} // namespace mx
