// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: the protobuf encoding (a small reader and writer, no library), the messages this module uses,
// and the frames they travel in (Protocol.md 5 and proto/ed3k.proto). Everything read here comes from
// strangers: lengths are checked against what is there, nothing is allocated from an announced size.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QByteArrayView>
#include <QtCore/QList>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <optional>

namespace mx::ed3k {

// ---------------------------------------------------------------- protobuf
class PbWriter {
public:
    QByteArray out;
    static void varint(QByteArray *b, quint64 v);
    void num(int field, quint64 v) { if (v) always(field, v); }        // left out when 0
    void always(int field, quint64 v);
    void fixed64(int field, quint64 v);
    void bytes(int field, QByteArrayView v) { if (!v.isEmpty()) alwaysBytes(field, v); }
    void alwaysBytes(int field, QByteArrayView v);
    void str(int field, const QString &v) { bytes(field, v.toUtf8()); }
    void packed(int field, const QList<quint64> &v);
};

class PbReader {
public:
    explicit PbReader(QByteArrayView b) : m_b(b) {}
    bool next();                        // the next field; false at the end or after an error
    bool ok() const { return m_ok; }
    int field() const { return m_field; }
    bool isNum() const { return m_type == 0; }
    bool isBytes() const { return m_type == 2; }
    bool isFixed64() const { return m_type == 1; }
    quint64 num() const { return m_num; }
    qsizetype pos() const { return m_pos; }
    QByteArrayView view() const { return m_view; }
    QByteArray bytes() const { return m_view.toByteArray(); }
    bool str(QString *s);               // false (and !ok()) when the bytes are no UTF-8
    bool packedInto(QList<quint64> *l, int max);       // packed or single values
    static int varint(QByteArrayView b, quint64 *v);   // bytes used, 0 = incomplete, -1 = over 10 bytes
private:
    bool fail() { m_ok = false; return false; }
    bool skipGroup(int field);
    QByteArrayView m_b, m_view;
    qsizetype m_pos = 0;
    quint64 m_num = 0;
    int m_field = 0, m_type = 0;
    bool m_ok = true;
};

// ---------------------------------------------------------------- messages
enum class Msg : int {
    Hello = 1, Error, KadRequest, KadAnswer, FileRequest, FileStatus, BlockRequest, Block, HashRequest, HashAnswer,
    Punch, Relay, ReachTest, SlotOffer = 17, BadBlock = 38,
};
enum class Err : int { Unknown = 0, Unsupported, Malformed, NotFound, Busy, Denied };
enum class Kind : int {                                         // 4 to 18 belong to extensions (10.3)
    None = 0, Source, Keyword, Note, Head, Member, Live, Sub, Hidden, Part, Friend, Anon, Gate, Alias, Name, Claim, Mail,
    Proxy, Svc,
};
enum StoreResult : int { Stored = 0, Full, BusyResult, Rejected, Far, Older, Declined };
// capability bits (Protocol.md 2)
enum Caps : quint64 { CapRouter = 1, CapRelay = 2, CapIndex = 4 };

struct PeerRec {
    QByteArray id, ep4, ep6, relays4, relays6;
    QByteArray encode() const;
    bool parse(QByteArrayView b, bool strict = true);   // strict: false also for fields of a wrong length
    bool lengthsOk() const;
};
struct FileInfo {
    QByteArray root, ed2k;
    quint64 size = 0;
    QString name, artist, album, title, codec;
    quint32 sources = 0, duration = 0, bitrate = 0, partial = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct HelloMsg {
    quint64 caps = 0;
    QString agent, nick;
    QByteArray observed, ep4, ep6;
    quint32 nat = 0, dict = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);        // also the limits of 5.5
};
struct ErrorMsg {
    Err code = Err::Unknown;
    quint32 retryAfter = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct QueryMsg {
    QStringList all, none, exts;
    QString ext, codec;
    quint64 minSize = 0, maxSize = 0;
    quint32 minSources = 0, offset = 0, minDuration = 0, minBitrate = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct SignatureMsg { quint32 alg = 0; QByteArray sig; };
struct SignedMsg {
    QByteArray body;
    quint32 key = 0;
    QList<SignatureMsg> sigs;
    qsizetype wire = 0;                 // as parsed: its bytes on the wire without `key` (unknown fields, long varints)
    QByteArray encode(bool withKey = true) const;
    bool parse(QByteArrayView b);
};
struct NoteMsg {
    quint32 rating = 0;
    QString text, nick;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct RecordMsg {
    quint64 expires = 0;
    std::optional<FileInfo> file;
    std::optional<NoteMsg> note;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct StoreMsg {
    std::optional<PeerRec> source;
    QList<SignedMsg> files;
    std::optional<SignedMsg> note;
    std::optional<SignedMsg> head, anon, proxy, service;        // 5: HEAD, HIDDEN, PART; 10: ANON, GATE; 16; 17
    QList<SignedMsg> members, aliases, names;                   // 7: MEMBER; 11: ALIAS; 13: NAME, CLAIM
    std::optional<QByteArray> sealed;                           // 9: FRIEND
    QList<QByteArray> mail;                                     // 15: MAIL
    QByteArray signer, also;
    QStringList fileNames;
    int records = 0;                     // parse: record fields of every kind (10.3: 1, 2, 3, 5, 7, 9, 10, 11, 13, 15)
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct KadRequestMsg {
    QByteArray target;
    quint32 want = 0, level = 0;
    int kind = 0;
    std::optional<QueryMsg> search;
    std::optional<StoreMsg> store;
    QByteArray encode() const;
    bool parse(QByteArrayView b);        // false also for a target that is not 16 bytes
};
struct KadAnswerMsg {
    QByteArray nodes4, nodes6;
    bool responsible = false, more = false, spill = false;
    quint32 load = 0;
    QList<PeerRec> sources;
    QList<SignedMsg> files, notes;
    QList<QByteArray> keys;
    QList<quint64> results;
    QStringList fileNames;
    QList<quint64> sites;                                       // 12: MEMBER, ALIAS, CLAIM answers
    QList<SignedMsg> sets, aliases, names, proxies, services;   // 14, 18, 20, 26, 27
    QList<QByteArray> friends, mail;                            // 15, 24
    QByteArray anon;                                            // 16: n x 16 B node IDs
    std::optional<SignedMsg> gate;                              // 17
    quint64 mailEpoch = 0;                                      // 25 (fixed64)
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct FileRequestMsg {
    QByteArray root;
    std::optional<QByteArray> have, relays4, relays6;
    quint32 wantSources = 0;
    bool brief = false;
    bool done = false;                  // 12.5 (spec 334c62b): the slot released without hold, the entry dropped
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct FileStatusMsg {
    quint64 size = 0;
    QString name;
    QByteArray ed2k;
    std::optional<QByteArray> have;
    std::optional<quint32> rank, recheck;
    QList<PeerRec> sources;
    bool ping = false;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct BlockRequestMsg {
    QList<quint64> offset, length;
    bool raw = false;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct BlockMsg {
    quint64 offset = 0;
    quint32 size = 0, plain = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct HashRequestMsg {
    quint64 first = 0;
    quint32 count = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct HashAnswerMsg {
    QByteArray cvs, proof;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct PunchMsg {
    QByteArray peerId, ep4, ep6;
    quint32 nat = 0, seen = 0;
    quint64 nonce = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct RelayMsg {
    bool reserve = false;
    quint32 ttl = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};
struct ReachTestMsg {
    QByteArray targetId, targetEp;
    quint64 nonce = 0;
    bool ok = false;
    quint32 tcpPort = 0;
    QByteArray encode() const;
    bool parse(QByteArrayView b);
};

// ---------------------------------------------------------------- signed records (10.7)
QByteArray signedInput(Kind kind, QByteArrayView target, QByteArrayView body);
int signedSize(const SignedMsg &s);          // as its canonical form counts
// 10.3 "7-day switch": KEYWORD, NOTE, MEMBER, ALIAS and CLAIM records live up to 7 days, stored so at once;
// publishers sign 24 h until 2026-12-20 00:00 UTC, 7 days from then, and store again 2 h before the end
constexpr qint64 kKeywordMaxLife = 7 * 24 * 3600;
constexpr qint64 kSevenDaySwitch = 1797724800;               // 2026-12-20 00:00 UTC
constexpr qint64 kRestoreBeforeEnd = 2 * 3600;
inline qint64 signedLifeAt(qint64 unixNow) { return unixNow >= kSevenDaySwitch ? kKeywordMaxLife : 24 * 3600; }
// the signature rules only; the caller checks target, time and content
bool signatureValid(const SignedMsg &s, Kind kind, QByteArrayView target, QByteArrayView publicKey);
// a KEYWORD record that may be stored or shown: signature, content, sizes and the keyword of the target;
// signature false: all but the signature (a storing node checks it last, after its cheap bounds)
bool keywordRecordValid(const SignedMsg &s, QByteArrayView target, int level, QByteArrayView publicKey, qint64 now,
                        bool storing, RecordMsg *out, bool signature = true);

// ---------------------------------------------------------------- frames (5.1)
QByteArray frame(Msg type, QByteArrayView body);
// the frame compressed (5.3) where that makes it smaller: a body of 64 bytes or more with long runs of one byte
QByteArray packedFrame(Msg type, QByteArrayView body);
qint64 frameBodyBytes(QByteArrayView frame);            // the `len` of a frame's header
class FrameReader {
public:
    enum Result { NeedMore, Frame, BadHeader, Malformed, Unsupported };
    void feed(QByteArrayView b) { m_buf += b; }
    // The next frame: type and (decompressed) body. BadHeader ends the connection, Malformed the exchange,
    // Unsupported (a zstd dictionary this client lacks, 5.3) too, answered so.
    Result next(int *type, QByteArray *body);
    // what is left once the peer half-closed and next() needs more (5.1, 5.2): nothing (NeedMore: the exchange
    // failed), a header cut short (BadHeader) or a body longer than the bytes left (Malformed)
    Result ended() const;
    QByteArray takeRaw(qint64 n);            // up to n bytes that follow a Block frame
    qint64 buffered() const { return m_buf.size() - m_pos; }
private:
    void compact();
    QByteArray m_buf;
    qsizetype m_pos = 0;
};

} // namespace mx::ed3k
