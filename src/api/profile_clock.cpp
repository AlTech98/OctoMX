// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: [audit-611] the clock of a profile (mx/profile_clock.h)
#include "mx/profile_clock.h"

#include <QtCore/QDateTime>
#include <QtCore/QList>

#include <atomic>
#include <limits>

namespace mx {

namespace {
std::atomic<qint64> g_wallShift{0};
std::atomic<qint64> g_shift{0};

constexpr qint64 kMax = std::numeric_limits<qint64>::max();
constexpr qint64 kMin = std::numeric_limits<qint64>::min();

qint64 add(qint64 a, qint64 b)   // saturating
{
    if (b > 0 && a > kMax - b) return kMax;
    if (b < 0 && a < kMin - b) return kMin;
    return a + b;
}
} // namespace

qint64 ProfileClock::wallMs() { return add(QDateTime::currentMSecsSinceEpoch(), g_wallShift.load()); }
void ProfileClock::setWallShiftForTest(qint64 ms) { g_wallShift = ms; }
void ProfileClock::setShiftForTest(qint64 ms) { g_shift = ms; }

void ProfileClock::start(const QByteArray &saved)
{
    const QList<QByteArray> parts = saved.trimmed().split(' ');
    bool okClock = false, okWall = false, okHigh = false, okFloor = false;
    const qint64 clock = parts.value(0).toLongLong(&okClock), wall = parts.value(1).toLongLong(&okWall);
    const qint64 high = parts.value(2).toLongLong(&okHigh), floor = parts.value(3).toLongLong(&okFloor);
    const qint64 wallNow = wallMs();
    const qint64 highest = qMax(wall, okHigh ? high : wall);   // (an entry of two numbers: the first 6.11 builds)
    // (more than 5 years ahead of the wall clock: a damaged value, or a wall clock that was that far ahead once)
    const qint64 limit = add(wallNow, kUnusableAheadMs);
    const bool usable = okClock && okWall && clock > 0 && wall > 0 && clock <= limit && highest <= limit;
    if (usable) {
        m_base = add(clock, qBound<qint64>(0, add(wallNow, -highest), kMaxStepMs));
        m_highestWall = qMax(highest, wallNow);
        m_floor = okFloor ? qBound<qint64>(0, floor, m_base) : 0;
    } else {
        // nothing usable kept (a new profile, a damaged entry): from the wall clock, and nothing before it counts
        m_base = qMax<qint64>(1, wallNow);
        m_highestWall = wallNow;
        m_floor = m_base;
    }
    m_mono.start();
    m_started = true;
}

qint64 ProfileClock::now() const
{
    if (!m_started) return add(wallMs(), g_shift.load());
    return add(add(m_base, m_mono.elapsed()), g_shift.load());
}

qint64 ProfileClock::ageMs(qint64 stamp) const
{
    const qint64 n = now();
    qint64 from = qMax(stamp, m_floor);
    if (from > add(n, kFutureSlackMs)) from = n;   // made by another clock: it counts from now
    return qMax<qint64>(0, add(n, -from));
}

QByteArray ProfileClock::saved() const
{
    // (the tests' shift is not kept: it moves the clock of every profile, not this one)
    const qint64 wallNow = wallMs();
    const qint64 clock = m_started ? add(m_base, m_mono.elapsed()) : wallNow;
    return QByteArray::number(clock) + ' ' + QByteArray::number(wallNow) + ' ' + QByteArray::number(qMax(m_highestWall, wallNow))
           + ' ' + QByteArray::number(m_floor);
}

} // namespace mx
