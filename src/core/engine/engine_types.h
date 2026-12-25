// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine: internal bookkeeping types shared by Download, the stores and the scheduler.
#pragma once

#include <functional>

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QList>
#include <QtCore/QPointer>
#include <QtCore/QString>

#include "core/engine/range_set.h"
#include "mx/plugin.h"

namespace mx::engine {

// Tunables. Defaults are the production values; tests shrink the timeouts through
// DownloadEngine::setTuning() (engine.h).
struct Tuning {
    int     requestTimeoutMs = 60000;      // no data for this long on an outstanding request → cancel
    int     slowRateBps = 2048;            // "slow" source ...
    int     slowForMs = 30000;             // ... for this long while others are much faster
    int     slowHoldMs = 60000;            // a replaced slow source gets no new chunk for this long
    int     reservationIdleMs = 45000;     // a reserved piece without progress for this long → returned
    int     reservationMaxMs = 180000;     // hard cap for a reservation
    int     sourceRetryBaseMs = 30000;     // reopen a failed source after base·2^n (capped 30 min)
    int     maxOpenSourcesPerDownload = 40;
    int     maxOpenSourcesGlobal = 400;
    int     persistIntervalMs = 10000;     // engine-state blob written at least this often when dirty
    int     findSourcesBaseMs = 0;         // 0 = transfers/sourceSearchIntervalMin
    qint64  maxBufferedBytes = 96LL << 20; // write backlog + inject assemblies (all downloads)
    double  maxReservedShare = 0.30;       // of the missing pieces, while libtorrent has peers
    int     reserveHorizonSec = 30;        // reserve what the foreign sources deliver in this time
    int     endgamePercent = 2;
    int     endgameChunks = 4;
    int     strikesToBan = 3;
    // [engine-4] candidates (size+name / hint-only sources) of a download without a fine hash set
    // are tried provisionally when no verifiable source served anything for this long
    int     provisionalGraceMs = 45000;
    int     nameSearchDelayMs = 3000;      // first background size+name search after activation
    int     afsMinuteMs = 60000;           // one "minute" of Auto Find Sources (tests shrink it)
    int     deadEndMs = 5 * 60 * 1000;     // [set-1] no data for this long and every source failed: an error
    // [del-1] a deleted torrent's files go when it has left the session, or after this long without word of it (then
    // once more when it has); removeEventDelayMs: a test seam that hears of it that much later
    int     removeFallbackMs = 10000;
    // [flush-1] a complete torrent is announced only when the backend said that it wrote everything: asked again
    // after this long (an answer may be lost), and when none came in flushGiveUpMs its files are checked again first
    int     flushAskAgainMs = 15000;
    int     flushGiveUpMs = 300000;
    int     removeEventDelayMs = 0;
    // [up-615] a finished file the library hashed before the backend reported its torrent: looked at again this often
    // (30 times), then when the torrent is reported (a test seam shortens it)
    int     hashWaitMs = 2000;
    // [del-611] what a delete could not remove (a file in use) is tried again after each of these pauses (about 4
    // minutes in all), then at the next start
    QList<int> deleteRetryMs = {2000, 4000, 8000, 15000, 30000, 60000, 60000, 60000};
    // [del-611] withheld incomplete files of torrents are looked at this often (changed or gone: forgotten)
    int     withheldCheckMs = 60000;
    // [net-611] a withheld file whose sampled missing places all hold data is taken as complete only when it did not
    // change for this long and a read of all its missing places finds no block of zeros (withheld_samples.h)
    int     withheldFilledSettleMs = 600000;
    // [del-611] records of files that may be gone (withheld files, kept downloads) are looked at off the main thread at
    // the start and then this often: deleted with their folder: they end; on a drive that is away: they stay
    int     recordSweepMs = 600000;
    // [own3-613] one look at them: a drive (or share) whose answer took longer than recordSlowMs is left for the rest of
    // that look and asked again only after recordBackoffMs (a share that is gone costs one wait of the system an hour);
    // a look ends after recordBudgetMs, the records it did not reach come first at the next one
    int     recordSlowMs = 2000;
    int     recordBudgetMs = 20000;
    int     recordBackoffMs = 3600000;
    // [merge-1] sources matched only by name and size (candidates) of a network that no verified unit
    // confirmed yet: at most this many units of the judge in flight / unverified at once (the waste
    // cap), and that network is dropped from the download after this many different sources failed
    // the check (or when every candidate of it failed)
    int     candidateUnitsInFlight = 2;
    int     candidateNetFailures = 3;
    int     nameSearchMax = 12;            // background size+name searches per session
    // [ver-1] Verify File: a pause between two checked blocks (0 = none; tests slow a check down to stop
    // it in the middle), and how long a damaged file whose only checksum covers the whole file waits for
    // the networks to send block hashes that locate the damage
    int     verifyBlockPauseMs = 0;
    int     verifyHashSetWaitMs = 3 * 60 * 1000;
    // [aich-616] AICH recovery of an eD2k part that failed its check: how long the asked source has for its answer, how
    // long (while the download runs) the part waits for a source that can be asked before it is fetched whole again,
    // and how many sources are asked for one part at most
    int     aichAnswerMs = 40000;
    int     aichWaitMs = 60000;          // [aich-616] r2 after a restart, for a source to connect and say the root
    int     aichConnectWaitMs = 20000;   // [aich-616] r2 a source said the root and may connect: the wait for it
    int     aichMaxAsks = 3;
    // [slsk-1] a file without any hash comes from one user only. When that user sends nothing for this
    // long, plus the time fetching the held part again takes at that speed, another user's copy is taken
    // from the start
    int     copyPatienceMs = 10 * 60 * 1000;
    int     copyRefetchBps = 100 * 1000;
    // [str-1] a stream whose torrent gives no file list goes on as a part file from the other networks
    // after this (a normal download waits transfers/metadataTimeoutSec)
    int     streamMetadataFallbackMs = 10000;
    // [after-files] unwanted, incomplete files of a finished torrent go from the disk (false: as 6.02 left them; tests
    // make such a profile with it)
    bool    dropUnwanted = true;
    // [after-files] tests: the released files are recorded and nothing is deleted (a stop between the two)
    bool    dropHold = false;
    // [frag-611] unticked files of a torrent that still downloads go at once (the backend takes their pieces out while it
    // runs); false: they wait for the completion (6.10; tests of the completion's own steps)
    bool    dropWhileRunning = true;
    int     dropLateLooks = 0;      // tests: the backend says "finished" this many looks after the completion
    // [iss-7] a magnet with a web source (ws=) and its size (xl): the web source starts as a part file
    // when no peer gave the metadata after this long (three times as long while peers are connected);
    // the metadata search goes on and the part file becomes the torrent when it comes
    int     webSeedMetadataWaitMs = 5000;
    // [ed3k-1] a download that tries another size than its link's goes back to the link's size when no final
    // block proved the other size within this time (Download::noteSize; below deadEndMs)
    int     sizeTrialMs = 4 * 60 * 1000;
    // [i2p-616] tests: a change to or from "only" (Download::setI2pMode) asks this between its two writes (the session's
    // and the engine's); true: it stops there, as when the program is killed at that moment (what is on the disk stays)
    std::function<bool(const QString &downloadId)> i2pStopBetweenWrites;
};

// [merge-1] eD2k and Kad serve the same copy (one hash family); every other network is its own
inline int netFamily(Net n) { return n == Net::Kad ? int(Net::ED2K) : int(n); }

// Hash kinds a network can look sources up with (used to decide whether a source found by a
// plugin was found through a trusted hash or only through an unconfirmed hint).
inline bool netUsesHashOf(Net n, const FileHashes &h)
{
    switch (n) {
    case Net::ED2K:
    case Net::Kad:        return !h.ed2k.isEmpty();
    case Net::Gnutella:   return !h.sha1.isEmpty() || !h.tth.isEmpty();
    case Net::BitTorrent: return !h.btih.isEmpty();
    case Net::Ed3k:       return !h.blake3.isEmpty();   // [ed3k-1]
    case Net::Overlay:    // libraries are indexed by file hashes; a btih alone finds nothing there
        return !h.ed2k.isEmpty() || !h.sha1.isEmpty() || !h.tth.isEmpty() || !h.sha256.isEmpty()
               || !h.md5.isEmpty() || !h.aich.isEmpty();
    default:              return true;   // HTTP & co: the URL is the identity
    }
}

struct Request {
    qint64 off = 0;          // store coordinates
    qint64 len = 0;
    qint64 got = 0;          // contiguous bytes received from off
    qint64 startMs = 0;
    qint64 lastDataMs = 0;
    bool   sequential = false;   // whole-prefix request of a no-range source (data before the gap is ignored)
    qint64 end() const { return off + len; }
};

// Bytes per second over a sliding window of whole seconds.
class RateMeter {
public:
    void add(qint64 nowMs, qint64 bytes);
    int rate(qint64 nowMs, int windowSec = 10) const;   // bytes/s
    qint64 lastActivityMs() const { return m_lastMs; }
private:
    static constexpr int N = 32;
    qint64 m_sec[N] = {};
    qint64 m_bytes[N] = {};
    qint64 m_lastMs = 0;
};

// One known source of a download (open or not).
struct SourceSlot {
    QString      key;                 // dedupe key (net + user id / address / uri)
    SearchSource desc;
    QString      path;                // [slsk-1] the remote file that rs was opened for
    QPointer<RangeSource> rs;         // open RangeSource (owned by the engine) or null
    NetworkPlugin *plugin = nullptr;
    int          fileIndex = -1;      // torrent store: file the source serves (-1 = unmapped)
    qint64       base = 0;            // store offset of the source's file start
    qint64       span = -1;           // file size in store coordinates (-1 = whole/unknown)
    bool         trusted = true;      // false: candidate / found only through a hash-link hint
    FileHashes   claimed;             // what an untrusted source claims (confirmed on a verified unit)
    bool         banned = false;
    int          strikes = 0;
    int          failures = 0;        // consecutive open / request failures
    qint64       retryAtMs = 0;       // earliest reopen
    qint64       openedMs = 0;
    QList<Request> reqs;
    RateMeter    rate;
    qint64       bytes = 0;           // accepted bytes (this session)
    qint64       verifiedBytes = 0;   // bytes of verified units this source contributed
    RangeSet     contributed;         // store coordinates, not yet verified
    qint64       cancelGraceUntilMs = 0;   // late data after cancelRequests() is ignored until then
    qint64       slowSinceMs = 0;
    qint64       holdUntilMs = 0;
    qint64       lastReplacedMs = 0;
    bool         isTorrentLink = false;    // Net::BitTorrent: contributes the magnet only
    int          priority = 0;             // [glue-2] user priority -1/0/1 (open + chunk order)
    bool         removedByUser = false;    // [glue-2] TransferService::cancelSource
    // [engine-4] reporting (every known source is a row in the Transfers tree)
    int          order = 0;                // insertion order (stable rows)
    ShownText    lastError;                // why it was last closed / banned (original WinMX wording; [lang-1] typed)
    int          queueRank = 0;            // last remote queue rank seen (0 = none)
    bool         aeqParked = false;        // left a remote queue longer than the AEQ limit
    bool         candidateFromName = false; // found by the background size+name search
    bool         wasCandidate = false;      // [merge-1] matched only by name and size (shown until confirmed)
    bool         ignoreHashSets = false;    // [up-1] it sent a hash set that proved wrong: never use its sets again
    int          orderedPicks = 0;         // [dl-1] requests chosen by the download order (rare-part protection)
    bool         descUnsaved = false;      // [ed3k-1] desc.extra grew in memory (a known source found again), not stored yet
    // [ed3k2-604] ranges it gave back as not available since its last data or change of its map: the same one again, or
    // a second, and it is not asked before naUntilMs (250 ms, doubled each time up to 10 s): never a loop
    qint64       naOff = -1, naEnd = -1;   // the last one given back
    int          naBacks = 0;              // given back since the last pause
    int          naPauses = 0;
    qint64       naUntilMs = 0;
    void         naReset() { naOff = naEnd = -1; naBacks = naPauses = 0; naUntilMs = 0; }
    bool         sequentialOnly() const;
    bool         isOpen() const { return !rs.isNull(); }
    RangeSet     inflight() const;
};

QString sourceKey(const SearchSource &s);
qint64 nowMs();                       // monotonic milliseconds (process-wide clock)

} // namespace mx::engine
