// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/disk_load.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numeric>

namespace mx {

namespace {
// b - a, or nothing when it went back
bool forward(quint64 a, quint64 b, double *d)
{
    if (b < a) return false;
    *d = double(b - a);
    return true;
}

double median(std::vector<double> v)
{
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}
} // namespace

qint64 DiskSystem::nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

const char *diskLoadStateName(DiskLoad::State s)
{
    switch (s) {
    case DiskLoad::State::Free: return "free";
    case DiskLoad::State::Others: return "others";
    case DiskLoad::State::Memory: return "memory";
    case DiskLoad::State::Slow: return "slow";
    }
    return "?";
}

double DiskLoad::guessCapacity(const QString &kind)
{
    // until the disk has shown what it does: a usual one of its kind (only the share depends on it)
    if (kind == QLatin1String("nvme")) return 1500 * MiB;
    if (kind == QLatin1String("ssd")) return 400 * MiB;
    if (kind == QLatin1String("hdd")) return 120 * MiB;
    if (kind == QLatin1String("usb")) return 60 * MiB;
    return 100 * MiB;
}

DiskLoad::DiskLoad(const QString &kind)
    : m_seed(guessCapacity(kind))
{
    m_rate = share();   // a start that nobody notices; full speed within about 5 s when the disk is quiet
}

double DiskLoad::capacity() const { return std::max(m_seed, m_learned); }

double DiskLoad::share() const { return std::max(MinShare, capacity() / 10); }

double DiskLoad::segment() const
{
    return m_segments.size() < 4 ? 128 * 1024.0 : median(m_segments);
}

void DiskLoad::baseline(const Window &w)
{
    m_lastMs = w.nowMs;
    m_lastCounters = w.counters;
    if (w.counters) m_last = w.disk;
    m_lastOwnKnown = w.ownKnown;
    m_lastOwnRead = w.ownRead;
    m_lastOwnWritten = w.ownWritten;
    m_lastHashed = w.hashed;
}


bool DiskLoad::step(const Window &w)
{
    if (!m_started) {
        m_started = true;
        baseline(w);
        return false;
    }
    const qint64 dt = w.nowMs - m_lastMs;
    if (dt <= 0) return false;
    if (m_probing && w.nowMs < m_holdUntil) return false;   // [hash-612c] the probe's window is the whole hold
    if (dt > GapMs) {   // asleep, paused, between two files for long: the numbers since then say nothing
        baseline(w);
        if (m_probing) {   // a probe whose window says nothing: another one soon
            m_probing = false;
            m_probeAt = w.nowMs + ProbeFirstMs;
        }
        return false;
    }
    const double secs = double(dt) / 1000.0;

    double hashed = 0;
    if (!forward(m_lastHashed, w.hashed, &hashed)) hashed = 0;
    double ownRead = 0, ownWritten = 0;
    if (w.ownKnown && m_lastOwnKnown) {
        if (!forward(m_lastOwnRead, w.ownRead, &ownRead)) ownRead = 0;
        if (!forward(m_lastOwnWritten, w.ownWritten, &ownWritten)) ownWritten = 0;
    }
    // what we read: the process's own count where there is one (it also holds downloads, uploads and checks),
    // never less than what the gate let through (a system that counts nothing for us)
    ownRead = std::max(ownRead, hashed);

    // our writes are written back later: remembered for 35 s, what the disk wrote meanwhile is ours first
    const size_t keep = size_t(35000 / StepMs);
    m_ownWrites.push_back(ownWritten);
    if (m_ownWrites.size() > keep) m_ownWrites.erase(m_ownWrites.begin());
    m_writeCredit = std::min(m_writeCredit + ownWritten, std::accumulate(m_ownWrites.begin(), m_ownWrites.end(), 0.0));

    bool others = false, slow = false, known = false;
    bool probed = false, alone = false;   // [hash-612c] this window was a probe; the others stayed below the line
    if (w.counters && m_lastCounters) {
        double dr = 0, dw = 0, dro = 0, dwo = 0;
        const bool ok = forward(m_last.readBytes, w.disk.readBytes, &dr) && forward(m_last.writeBytes, w.disk.writeBytes, &dw)
                        && forward(m_last.readOps, w.disk.readOps, &dro) && forward(m_last.writeOps, w.disk.writeOps, &dwo)
                        // a counter that jumped (another disk under the same name, a counter set anew): not believed
                        && (dr + dw) / secs < 64.0 * 1024 * MiB && (dro + dwo) / secs < 10e6;
        if (ok) {
            known = true;
            m_learned = std::max(m_learned, (dr + dw) / secs);
            // the block read ahead (2 MiB) may reach the disk a step before the gate counts it
            const double ahead = hashed > 0 ? 2 * MiB : 0;
            const double othersRead = std::max(0.0, dr - ownRead - ahead);
            const double alongRead = std::max(0.0, dr - ownRead);   // [hash-612c] for what a follower reads: no slack
            const double seen = std::min(dw, m_writeCredit);
            m_writeCredit -= seen;
            const double othersWritten = dw - seen;
            // nearly alone on the disk, and what we read came from it (not from the cache): how large our operations are
            if (dro > 0 && hashed > 4 * MiB && ownRead >= 0.9 * dr && dr >= 0.9 * ownRead) {
                m_segments.push_back(std::clamp(dr / dro, 4096.0, 16 * MiB));
                if (m_segments.size() > 16) m_segments.erase(m_segments.begin());
            }
            // our reads in operations of `segment` bytes, give or take a tenth; theirs are what is left
            const double ownOps = std::ceil(ownRead / segment());
            const double othersOps = std::max(0.0, dro - ownOps * 1.1);
            m_othersRead = othersRead / secs;
            m_othersWritten = othersWritten / secs;
            m_othersOps = othersOps / secs;
            if (m_probing) {
                // [hash-612c] we read (nearly) nothing for a second: what the others do on their own
                probed = true;
                alone = m_othersRead <= OthersBytes && m_othersWritten <= OthersBytes && m_othersOps <= OthersOps;
                if (alone) {
                    // what they read while we read is what follows us, if it is not more than a follower reads
                    const double k = m_sumOurs > 0 ? m_sumOthersRead / m_sumOurs : 0;
                    const double kOps = m_sumOurs > 0 ? m_sumOthersOps / m_sumOurs : 0;
                    const bool follower = k <= FollowMax && kOps <= FollowMax / 4096;   // its reads of 4 KiB at least
                    m_follow = follower ? k : 0;
                    m_followOps = follower ? kOps : 0;
                }
                m_sumOthersRead = m_sumOthersOps = m_sumOurs = 0;
                m_probing = false;
                others = !alone;
            } else {
                if (hashed > 0) {
                    m_sumOthersRead += alongRead;
                    m_sumOthersOps += othersOps;
                    m_sumOurs += ownRead;
                }
                // a known follower's share of what is seen (and half again) is not another program's
                const double effRead = std::max(0.0, othersRead - FollowMargin * m_follow * ownRead) / secs;
                const double effOps = std::max(0.0, othersOps - FollowMargin * m_followOps * ownRead) / secs;
                others = effRead > OthersBytes || m_othersWritten > OthersBytes || effOps > OthersOps;
            }
        }
    }
    if (m_probing && !probed) m_probing = false;   // no counters in its window: nothing learnt
    if (!w.counters && !w.usPerMiB.empty()) {
        // no counters: our own read time per MiB against the quiet one of this disk (the lowest seen, rising by
        // 1 % a minute so that it follows a disk that became slower for good)
        known = true;
        m_quiet *= 1.0 + 0.01 * double(dt) / 60000.0;
        const double med = median(w.usPerMiB);
        if (m_quiet <= 0 || med < m_quiet) m_quiet = med;
        slow = med > 2 * m_quiet;
    }
    baseline(w);
    if (probed) {
        // [hash-612c] the probe decides, also when nothing was read in its window
        const State before = m_state;
        if (!w.memoryShort) {
            if (alone && m_state == State::Others) m_state = State::Free;   // the rate climbs from the share
            else if (!alone) {
                m_rate = share();
                m_state = State::Others;
            }
        }
        if (m_state == State::Others) m_othersSeenMs = w.nowMs;
        m_probeAt = (m_state == State::Others || m_follow > 0) ? w.nowMs + ProbeGapMs : 0;
        return m_state != before;
    }
    if (hashed <= 0) return false;   // nothing read: nothing learnt about our effect, no change

    const State before = m_state;
    if (w.memoryShort) {
        // from what was read (the user's limit, waits between files may have kept it below the rate)
        const double now = m_rate > 0 ? std::min(m_rate, hashed / secs) : hashed / secs;
        m_rate = std::max(Floor, now / 2);
        m_state = State::Memory;
    } else if (others || slow) {
        // also upwards: after memory was short, a disk that others always use does not keep hashing at the floor
        m_rate = share();
        m_state = others ? State::Others : State::Slow;
    } else if (known || w.counters == false) {
        m_state = State::Free;
        if (m_rate > 0) {
            m_rate += std::max(4 * MiB, m_rate / 4);
            if (m_rate >= capacity()) m_rate = 0;
        }
    }
    // [hash-612c] a probe: soon after others were first seen, then every 30 s while they are or a follower is known
    if (m_state == State::Others) m_othersSeenMs = w.nowMs;
    if (w.counters && !w.memoryShort) {
        // others seen in the last 30 s count too: a state that goes back and forth is looked at as well
        if (m_state == State::Others || m_follow > 0 || (m_othersSeenMs > 0 && w.nowMs - m_othersSeenMs < ProbeGapMs)) {
            if (m_probeAt == 0) m_probeAt = w.nowMs + (m_follow > 0 ? ProbeGapMs : ProbeFirstMs);
        } else {
            m_probeAt = 0;
        }
        if (m_probeAt > 0 && w.nowMs >= m_probeAt) {
            m_probing = true;
            m_holdUntil = w.nowMs + ProbeMs;
            m_probeAt = 0;
        }
    }
    return m_state != before;
}

} // namespace mx
