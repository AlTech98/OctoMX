// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-avail] How many sources a found file has, over every keyword record of one search.
//
// A keyword record is one publisher's signed claim (Protocol.md 10.7): its `FileInfo.sources` are the complete
// sources known to that publisher, `partial` the ones holding the file in part (10.3, 5.4). The publisher is the
// record's author, "what a client counts once" (10.7), and a searcher "merges by publisher and file, keeping the
// newer record: later `expires`, tie: lower `Signed.body`" (10.3 Paging). A storing node keeps at most 3 records
// per file (10.8), and each of the 10 closest nodes may keep other ones, so the records of one file come from
// several nodes and pages, and the same publisher's record from more than one node.
//
// Counted per root (as eMuleQt's Ed3kSearch::availabilityOf does it per answer):
//   complete = the most of: publishers whose record says complete (sources > 0, or 0 and 0: older publishers
//              wrote nothing for their own complete file), any record's own `sources`, and the `sites` the
//              answering nodes counted (keyword-load.md 2.1, 4), taken only where two nodes report at least
//              that many (keyword-load.md 4: no value above 1 from one node alone)
//   partial  = the most of: publishers whose record says partial only (sources 0, partial > 0) and any
//              record's own `partial`
// Only records the caller checked (signature, keyword, sizes: keywordRecordValid) may be added. The publishers
// remembered over one search are bounded; a record of a further publisher then counts for nothing.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QHash>

namespace mx::ed3k {

class Availability {
public:
    static constexpr int kMaxPublishers = 4096;     // per search, over all its files
    static constexpr int kMaxNodesPerFile = 32;     // `sites` remembered per file: one value per answering node
    static constexpr quint32 kMaxCount = 100000;    // a count above this is shown as this
    explicit Availability(int maxPublishers = kMaxPublishers) : m_max(maxPublishers) {}

    enum class Took { New, Newer, Duplicate, Over };
    // one valid record of an answer: the file's root, the publisher key (32 B), the record's `expires` and body
    // (the tie of 10.3), its own counts; `node` = the answering node's ID, `sites` what it counted for the file
    Took add(const QByteArray &root, const QByteArray &publisher, quint64 expires, const QByteArray &body,
             quint32 sources, quint32 partial, const QByteArray &node = {}, quint32 sites = 0);

    struct Count {
        int complete = 0, partial = 0;
        int publishers = 0;                         // distinct publishers counted
        bool operator==(const Count &o) const { return complete == o.complete && partial == o.partial; }
    };
    Count of(const QByteArray &root) const;
    int publishers() const { return m_publishers; }
    int duplicates() const { return m_duplicates; }  // records of a publisher already counted (another node or page)
    int over() const { return m_over; }              // records not counted: the bound was reached

private:
    struct Rec { quint64 expires = 0; QByteArray body; quint32 sources = 0, partial = 0; };
    struct File {
        QHash<QByteArray, Rec> byPublisher;
        QHash<QByteArray, quint32> sitesByNode;
    };
    QHash<QByteArray, File> m_files;
    int m_max;
    int m_publishers = 0, m_duplicates = 0, m_over = 0;
};

} // namespace mx::ed3k
