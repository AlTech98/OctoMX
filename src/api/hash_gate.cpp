// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/hash_gate.h"

#include "mx/background.h"

#include <QtCore/QLoggingCategory>

#include <algorithm>
#include <chrono>

Q_LOGGING_CATEGORY(lcHashGate, "mx.hash")

namespace mx {

namespace {
using Clock = std::chrono::steady_clock;
qint64 nowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}

constexpr qint64 LogGapMs = 30000;   // a disk whose state goes back and forth: one line in 30 s at most

QString mbs(qint64 bytesPerSec)
{
    return bytesPerSec > 0 ? QStringLiteral("%1 MB/s").arg(double(bytesPerSec) / (1024.0 * 1024.0), 0, 'f', 0)
                           : QStringLiteral("no limit of its own");
}
} // namespace

// [hash-612] one disk below the files read
struct HashGate::Disk {
    explicit Disk(const DiskSystem::Disk &info) : info(info), load(info.kind) {}
    DiskSystem::Disk info;
    DiskLoad load;
    quint64 hashed = 0;              // bytes read from it through the gate
    std::vector<double> samples;     // read time per MiB of the whole blocks since the last step
    qint64 freeAtUs = 0;             // its rate: when the bytes so far are paid for
    qint64 holdUntilUs = 0;          // [hash-612c] a look at the others while we read nothing (DiskLoad's probe)
    qint64 lastStepMs = -1;
    quint64 hashedAtStep = 0;        // `hashed` at the last step (the log: what hashing read since)
    bool stepping = false;
    // the log: what it said last and when
    DiskLoad::State logged = DiskLoad::State::Free;
    qint64 loggedMs = -1;
    int changes = 0;                 // state changes since that line
};

HashGate::HashGate() = default;
HashGate::~HashGate() = default;

void HashGate::setSystem(std::shared_ptr<DiskSystem> system)
{
    std::lock_guard<std::mutex> l(m_mutex);
    m_system = std::move(system);
}

void HashGate::setByDisk(bool on)
{
    { std::lock_guard<std::mutex> l(m_mutex); m_byDisk = on; }
    m_cond.notify_all();   // a job that waits for its disk goes on at once when it is switched off
}

bool HashGate::byDisk() const
{
    std::lock_guard<std::mutex> l(m_mutex);
    return m_byDisk;
}

void HashGate::onFile(const Job &job, const QString &path)
{
    std::unique_lock<std::mutex> l(m_mutex);
    job.path = path;
    // [hash-612c] off: nothing is looked up and no controller is made (6.11); pace() finds the disk when the
    // control is switched on while this file is read
    job.disk = m_byDisk ? attach(l, path) : -1;
}

QString HashGate::startFile(const Job &job, const QString &path)
{
    std::unique_lock<std::mutex> l(m_mutex);
    if (job.path.isEmpty()) job.path = path;
    const QString p = job.path;
    job.disk = m_byDisk ? attach(l, p) : -1;
    return p;
}

int HashGate::attach(std::unique_lock<std::mutex> &l, const QString &path)
{
    if (!m_system) m_system = DiskSystem::real();
    const auto sys = m_system;
    l.unlock();
    const DiskSystem::Disk info = sys->diskOf(path);   // a stat, and sysfs once per file system
    l.lock();
    for (size_t i = 0; i < m_disks.size(); ++i)
        if (m_disks[i]->info.key == info.key) return int(i);
    m_disks.push_back(std::make_unique<Disk>(info));   // its line comes with its first step (stepDisk)
    return int(m_disks.size()) - 1;
}

HashGate::Waited HashGate::lastWait() const
{
    std::lock_guard<std::mutex> l(m_mutex);
    return m_lastWait;
}

int HashGate::diskCount() const
{
    std::lock_guard<std::mutex> l(m_mutex);
    return int(m_disks.size());
}

bool HashGate::diskBusy() const
{
    std::lock_guard<std::mutex> l(m_mutex);
    if (!m_byDisk || !m_system) return false;
    const qint64 now = m_system->nowMs();
    for (const auto &d : m_disks)
        if (d->load.state() != DiskLoad::State::Free && d->lastStepMs >= 0 && now - d->lastStepMs < 3000) return true;
    return false;
}

qint64 HashGate::diskRate(const Job &job) const
{
    std::lock_guard<std::mutex> l(m_mutex);
    const int i = job.disk;
    return i >= 0 && i < int(m_disks.size()) ? m_disks[size_t(i)]->load.rate() : 0;
}

DiskLoad::State HashGate::diskState(const Job &job) const
{
    std::lock_guard<std::mutex> l(m_mutex);
    const int i = job.disk;
    return i >= 0 && i < int(m_disks.size()) ? m_disks[size_t(i)]->load.state() : DiskLoad::State::Free;
}

// Called with the lock held, returns with it held; the system is asked without it (files of /proc, PDH, IOKit)
void HashGate::stepDisk(std::unique_lock<std::mutex> &l, Disk &d)
{
    d.stepping = true;
    DiskLoad::Window w;
    w.hashed = d.hashed;
    w.usPerMiB.swap(d.samples);
    const auto sys = m_system;
    const DiskSystem::Disk info = d.info;
    l.unlock();
    w.counters = sys->counters(info, &w.disk);
    w.ownKnown = sys->ownBytes(&w.ownRead, &w.ownWritten);
    w.memoryShort = sys->memoryShort();
    w.nowMs = sys->nowMs();
    l.lock();
    d.stepping = false;
    const bool first = d.lastStepMs < 0;
    const double secs = first ? 0.0 : double(w.nowMs - d.lastStepMs) / 1000.0;
    const double hashedPerSec = secs > 0 ? double(w.hashed - d.hashedAtStep) / secs : 0.0;
    d.lastStepMs = w.nowMs;
    d.hashedAtStep = w.hashed;
    const qint64 rateBefore = d.load.rate();
    if (d.load.step(w)) ++d.changes;
    if (d.load.rate() != rateBefore) {   // the new rate counts from now, also for those waiting already
        d.freeAtUs = 0;
        m_cond.notify_all();
    }
    const QString disk = info.kind + (info.scheduler.isEmpty() ? QString() : QStringLiteral(", scheduler ") + info.scheduler);
    QString line;
    if (first) {
        // [hash-612] one line when hashing first reads a disk, for a problem report (no names, no paths): what kind
        // of disk, and whether the two figures the controller compares are there. Own byte counts that are all 0
        // after the program has started are no counts (a system that only pretends: our reads would look like
        // another program's)
        const bool own = w.ownKnown && w.ownRead + w.ownWritten > 0;
        line = QStringLiteral("hashing reads a disk (%1): disk counters %2, own byte counts %3, %4, starts at %5")
                   .arg(disk, w.counters ? QStringLiteral("yes") : QStringLiteral("no"),
                        own ? QStringLiteral("yes") : QStringLiteral("no"),
                        w.counters ? QStringLiteral("other programs are seen in them")
                                   : QStringLiteral("judged by its own read time"),
                        mbs(d.load.rate()));
    }
    // one line when the state changed, not one a step; a state that goes back and forth: at most one in 30 s
    if (d.load.state() != d.logged && (d.loggedMs < 0 || w.nowMs - d.loggedMs >= LogGapMs)) {
        const char *why = "";
        switch (d.load.state()) {
        case DiskLoad::State::Free: why = "the disk is free again"; break;
        case DiskLoad::State::Others: why = "other programs use the disk"; break;
        case DiskLoad::State::Memory: why = "memory is short"; break;
        case DiskLoad::State::Slow: why = "the disk answers slower than before"; break;
        }
        // with "others": what was seen of them and what hashing read in that half second, so that a report can tell
        // other programs from our own reads taken for theirs (then the two figures are about the same)
        const QString seen = d.load.state() == DiskLoad::State::Others
            ? QStringLiteral(" (others read %1 MB/s, write %2 MB/s, %3 operations/s; hashing read %4 MB/s)")
                  .arg(d.load.othersRead() / DiskLoad::MiB, 0, 'f', 0).arg(d.load.othersWritten() / DiskLoad::MiB, 0, 'f', 0)
                  .arg(d.load.othersOps(), 0, 'f', 0).arg(hashedPerSec / DiskLoad::MiB, 0, 'f', 0)
            : d.load.state() == DiskLoad::State::Free && d.load.follow() > 0
            // [hash-612c] a follower (a virus scanner): the owner's check on Windows looks for this
            ? QStringLiteral(" (others read along with hashing, about %1 % of what it reads: not a reason to slow down)")
                  .arg(d.load.follow() * 100, 0, 'f', 0)
            : QString();
        if (!line.isEmpty()) line += QLatin1Char('\n');
        line += QStringLiteral("hashing on a disk (%1): %2, %3%4%5")
                    .arg(disk, QLatin1String(why), mbs(d.load.rate()), seen,
                         d.changes > 1 ? QStringLiteral(" (%1 changes since the last line)").arg(d.changes) : QString());
        d.logged = d.load.state();
        d.loggedMs = w.nowMs;
        d.changes = 0;
    }
    if (!line.isEmpty()) {
        l.unlock();
        for (const QString &one : line.split(QLatin1Char('\n'))) qCInfo(lcHashGate).noquote() << one;
        l.lock();
    }
}

void HashGate::setPaused(bool on)
{
    { std::lock_guard<std::mutex> l(m_mutex); m_paused = on; }
    m_cond.notify_all();
}

void HashGate::setLimit(qint64 bytesPerSec)
{
    { std::lock_guard<std::mutex> l(m_mutex); m_limit = qMax<qint64>(0, bytesPerSec); m_freeAtUs = 0; }
    m_cond.notify_all();
}

void HashGate::setLoad(Load load)
{
    { std::lock_guard<std::mutex> l(m_mutex); m_load = load; }
    m_cond.notify_all();
}

void HashGate::setPromptJobs(int n)
{
    { std::lock_guard<std::mutex> l(m_mutex); m_promptJobs = n; }
    m_cond.notify_all();
}

void HashGate::setBulkJobs(int n)
{
    { std::lock_guard<std::mutex> l(m_mutex); if (m_bulkJobs == n) return; m_bulkJobs = n; }
    m_cond.notify_all();
}

void HashGate::cancel(Job &job)
{
    { std::lock_guard<std::mutex> l(m_mutex); job.cancelled = true; }
    m_cond.notify_all();
}

void HashGate::promote(Job &job)
{
    { std::lock_guard<std::mutex> l(m_mutex); job.prompt = true; }
    m_cond.notify_all();
}

void HashGate::cancel()
{
    { std::lock_guard<std::mutex> l(m_mutex); m_cancelled = true; }
    m_cond.notify_all();
}

void HashGate::reset()
{
    std::lock_guard<std::mutex> l(m_mutex);
    m_cancelled = false;
    m_bulkJobs = 0;
}

bool HashGate::mustWaitLocked(const Job &job) const
{
    // [hash-614] a rename holds its file: every job lets go of it, also one somebody waits for
    if (background::heldFile(job.path)) return true;
    return !job.prompt && !job.asked && (m_paused || m_promptJobs > 0 || (job.last && m_bulkJobs > 0));
}

quint64 HashGate::hold(const QString &path)
{
    const quint64 token = background::holdFiles(path);
    { std::lock_guard<std::mutex> l(m_mutex); }   // a job between its look and its wait sees it on waking
    m_cond.notify_all();   // a job resting after a block goes on to close its file now
    return token;
}

void HashGate::release(quint64 token)
{
    background::releaseFiles(token);
    { std::lock_guard<std::mutex> l(m_mutex); }
    m_cond.notify_all();
}

void HashGate::setPath(const Job &job, const QString &path)
{
    std::lock_guard<std::mutex> l(m_mutex);
    job.path = path;
}

QString HashGate::pathOf(const Job &job) const
{
    std::lock_guard<std::mutex> l(m_mutex);
    return job.path;
}

bool HashGate::mustWait(const Job &job) const
{
    std::lock_guard<std::mutex> l(m_mutex);
    return mustWaitLocked(job);
}

bool HashGate::wait(const Job &job)
{
    std::unique_lock<std::mutex> l(m_mutex);
    m_cond.wait(l, [&] { return m_cancelled || job.cancelled || !mustWaitLocked(job); });
    return !m_cancelled && !job.cancelled;
}

qint64 HashGate::restUs(Load load, qint64 workUs, qint64 readUs)
{
    qint64 rest = readUs;
    if (load == Load::Downloads) rest = qMax(rest, 3 * workUs);
    else if (load == Load::Check) rest = qMax(rest, 9 * workUs);
    return std::clamp<qint64>(rest, 0, 5000000);
}

bool HashGate::pace(const Job &job, qint64 bytes, qint64 workUs, qint64 readUs)
{
    std::unique_lock<std::mutex> l(m_mutex);
    // [hash-612] the disk below: its bytes, its read times, a step at most every half second. [hash-612c] Only
    // with the control on; switched on while this file is read: its disk is found now
    if (m_byDisk && job.disk < 0 && !job.path.isEmpty()) job.disk = attach(l, job.path);
    Disk *d = m_byDisk && job.disk >= 0 && job.disk < int(m_disks.size()) ? m_disks[size_t(job.disk)].get() : nullptr;
    if (d && bytes > 0) {
        d->hashed += quint64(bytes);
        if (bytes >= (1 << 20) && readUs > 0) d->samples.push_back(double(readUs) * 1048576.0 / double(bytes));
        if (d->samples.size() > 256) d->samples.erase(d->samples.begin());
        if (!d->stepping && (d->lastStepMs < 0 || m_system->nowMs() - d->lastStepMs >= DiskLoad::StepMs)) stepDisk(l, *d);
    }
    // [hash-612c] the controller looks at the others while we read nothing: everything read through the gate
    // from this disk waits that long (except a finished download's own hashes)
    if (d) {
        const qint64 holdMs = d->load.holdUntilMs() - m_system->nowMs();
        if (holdMs > 0) d->holdUntilUs = std::max(d->holdUntilUs, nowUs() + std::min<qint64>(holdMs, 5000) * 1000);
    }
    const qint64 start = nowUs();
    qint64 paidUs = 0;
    if (m_limit > 0 && !job.prompt && !job.asked) {
        m_freeAtUs = qMax(m_freeAtUs, start - workUs) + bytes * 1000000 / m_limit;
        paidUs = m_freeAtUs;
    }
    const qint64 limitNow = m_limit;
    // what the disk allows, for everything read from it through the gate together (asked jobs too)
    const qint64 diskRate = d && !job.prompt ? d->load.rate() : 0;
    qint64 diskPaidUs = 0;
    if (diskRate > 0) {
        d->freeAtUs = qMax(d->freeAtUs, start - workUs) + bytes * 1000000 / diskRate;
        diskPaidUs = d->freeAtUs;
    }
    Waited w;   // [hash-612d] what it waits for, for the tests (lastWait)
    w.diskRate = diskRate;
    for (;;) {
        if (m_cancelled || job.cancelled) return false;
        // a pause is the caller's to handle. [hash-614b] Not for an asked job (Verify File): it never stands still, also
        // not for a rename's hold (it does not ask mustWait), so it keeps its pace under one
        if (job.prompt || (!job.asked && mustWaitLocked(job))) return true;
        // every change (a download that started or ended, another limit) is looked at again at once
        qint64 until = job.asked ? start : start + restUs(m_load, workUs, readUs);
        w.restUs = until - start;
        w.limitUs = w.diskUs = w.holdUs = 0;
        if (limitNow > 0 && m_limit == limitNow) {
            until = qMax(until, paidUs);
            w.limitUs = paidUs - start;
        }
        // the rest after a block, the user's limit and the disk's: the latest of them, never their sum
        if (diskRate > 0 && m_byDisk && d->load.rate() == diskRate) {
            until = qMax(until, diskPaidUs);
            w.diskUs = diskPaidUs - start;
        }
        if (d && !job.prompt && m_byDisk) {
            until = qMax(until, d->holdUntilUs);
            w.holdUs = qMax<qint64>(0, d->holdUntilUs - start);
        }
        const qint64 now = nowUs();
        if (until <= now) {
            w.untilUs = until - start;
            w.tookUs = now - start;
            m_lastWait = w;
            return true;
        }
        ++w.waits;
        m_cond.wait_for(l, std::chrono::microseconds(until - now));
    }
}

} // namespace mx
