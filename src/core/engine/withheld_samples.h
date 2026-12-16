// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [net-611]: what a withheld incomplete file holds, told by a few samples of it.
//
// A file of a torrent that was not complete when its row went is withheld (never hashed, listed or offered) while it
// stays the fragment it was. Its size, time and identity do not tell that: a good file of the user's of the same size
// at its place, or the fragment completed in place by another program, look the same as the fragment. So when a file is
// withheld a few blocks of it are noted:
//   missing  up to 32 blocks of 4 KiB at places the torrent did not have (the engine knows its pieces); only blocks that
//            hold zeros (or lie past the end of the file) are kept: libtorrent leaves a place it has not written as
//            zeros, and a place that holds data already (a piece received in part) is no sign of anything
//   have     up to 4 blocks at places it had (the torrent's data, as verified)
//   spread   16 blocks spread evenly over the file, where nothing is known of its places (an entry of 6.10, or of
//            6.11 before this, or one whose missing places all held data)
// Each block is noted by a digest of what it holds (the first 8 bytes of its SHA-1; none past the end of the file).
//
// The file is looked at again only when its size, time or identity changed (off the main thread). The entry ends
// (the file is shared as any file) when
//   every missing block is in the file and differs from what was noted (the missing places were filled), or
//   a have block or a spread block differs (another content: not this fragment)
// and stays otherwise; the same content under another identity (a backup put back) stays withheld.
// "Filled" by the samples is not enough on its own (another program that fills the fragment rarest first has most
// sampled places filled long before it is complete): the engine takes it only when the file has not changed for 10
// minutes and a read of ALL its missing places finds no 4 KiB block of zeros (missingPlacesFilled); else it stays
// withheld and is looked at again when it changes.
// What it cannot tell: a file completed in place whose data at every sampled missing place is zeros (it stays
// withheld); a fragment filled further at places that were not sampled and nowhere else (it stays withheld, as it
// should); a file that differs from the fragment only outside the blocks it samples (a missing place filled where no
// block was taken: still a fragment for it, which is the safe side; a have place changed outside the blocks: not seen).
#pragma once

#include "mx/file_identity.h"

#include <QtCore/QByteArray>
#include <QtCore/QList>
#include <QtCore/QPair>
#include <QtCore/QString>
#include <QtCore/QVariantList>
#include <QtCore/QVariantMap>

#include <atomic>

namespace mx::engine {

using ByteRanges = QList<QPair<qint64, qint64>>;   // (offset, length) in the file

// what the engine knows of a file of a torrent when it is withheld: the places the torrent did not have and those it had
struct FileGaps {
    bool known = false;
    ByteRanges missing, have;
    QVariantMap toVariant() const;
    static FileGaps fromVariant(const QVariantMap &m);
};

struct ContentSample {
    enum Kind { Missing = 0, Have = 1, Spread = 2 };
    Kind kind = Spread;
    qint64 offset = 0;
    int length = 0;
    QByteArray digest;   // 8 bytes; empty: the block lies (partly) past the end of the file
};
using ContentSamples = QList<ContentSample>;
QVariantList samplesToVariant(const ContentSamples &s);
ContentSamples samplesFromVariant(const QVariantList &l);

constexpr int kSampleBlock = 4096;
constexpr int kMissingSamples = 32;
constexpr int kHaveSamples = 4;
constexpr int kSpreadSamples = 16;

// the places to note (nothing read): with gaps up to 32 missing and 4 have blocks, without them 16 spread blocks
ContentSamples samplePlaces(qint64 size, const FileGaps &gaps);

// size, time and identity of a file, as it was looked at
struct SampleStamp {
    qint64 size = -1;
    qint64 mtimeMs = 0;
    mx::FileIdentity id;
};
SampleStamp sampleStampOf(const QString &path);

// Notes the samples of the plain file at `path` (no link followed; any thread): the places of samplePlaces(), the
// missing ones that do not hold zeros dropped (none left: spread blocks instead). False: not read (not there, not a
// plain file, a read error, or it changed while it was read). `stamp`: the file as it was read
bool takeSamples(const QString &path, const FileGaps &gaps, ContentSamples *out, SampleStamp *stamp);

enum class SampleVerdict {
    Same,      // the fragment as it was noted (also under another identity): it stays withheld
    Filled,    // every missing block is in the file and holds something else now
    Other,     // a have or spread block differs: another content
    NotRead    // could not be read (it is looked at again later)
};
SampleVerdict compareSamples(const QString &path, const ContentSamples &noted, SampleStamp *now);

// Filled is confirmed by this: every block of 4 KiB of the missing places (each range read whole, in blocks of the
// file's 4 KiB grid that lie inside it, and its part at either end, judged when it has 512 bytes or more or is the whole
// range) holds something else than zeros, and the file did
// not change while it was read. False also when it could not be read. `stop`: asked between blocks (the program closes)
bool missingPlacesFilled(const QString &path, const FileGaps &gaps, const SampleStamp &expected, const std::atomic<bool> *stop);
const char *verdictName(SampleVerdict v);

// [net-611] a copy that a cut move made (Worker::settleCutMove proves it by its identity, birth and size) is deleted
// only when its content proves it too: of the size of `source` (the file it was copied from, in the folder the move
// left), and every block of 4 KiB either equal to the source's block there or all zeros (not copied yet). `copy` must be
// as `expected` before and after the read. False: another content (one block neither), not read, or `stop` was set
bool contentIsCutCopy(const QString &copy, const QString &source, const SampleStamp &expected, const std::atomic<bool> *stop);

} // namespace mx::engine
