// SPDX-License-Identifier: GPL-3.0-or-later
#include "slsk_source.h"
#include "slsk_plugin_impl.h"
#include "mx/ui_text.h"

#include <QtCore/QtEndian>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpSocket>

namespace mx::slsk {

namespace {
constexpr qint64 kAgreedTimeoutMs = 60000;   // we said yes, the file connection did not come
constexpr qint64 kIdleMs = 30000;            // connected, and nothing left to ask for
}

SlskSource::SlskSource(SoulseekPlugin *plugin, const mx::SearchSource &src, qint64 size)
    : m_plugin(plugin), m_src(src), m_size(size)
{
    m_user = src.user.id;
    m_path = src.extra.value(QStringLiteral("path")).toString();
    // (never from the uri: that is for links, and the path is text another user made up)
    m_latin1 = src.extra.value(QStringLiteral("latin1")).toBool();
    m_clock.start();
    m_pump.setSingleShot(true);
    connect(&m_pump, &QTimer::timeout, this, &SlskSource::readFile);
}

SlskSource::~SlskSource()
{
    if (m_plugin) m_plugin->sourceGone(this);
    if (m_file) m_file->disconnect(this);
}

void SlskSource::set(State st, const mx::TypedText &text)
{
    if (m_state == st && m_text.english() == text.english()) return;
    m_state = st;
    m_text = text;
    emit stateChanged();   // the engine may close us in here
}

QString SlskSource::stateText() const
{
    return stateTyped().english();
}

mx::TypedText SlskSource::stateTyped() const
{
    if (m_state == Queued && m_place > 0) return MX_TT("Remotely Queued (%1)").num(m_place);
    return m_text;
}

QList<QPair<qint64, qint64>> SlskSource::available() const
{
    if (m_size <= 0) return {};
    const qint64 from = m_file && m_offsetSent ? m_pos : 0;
    if (from >= m_size) return {{m_size, m_size}};
    return {{from, m_size}};
}

qint64 SlskSource::preferredRequestSize() const { return qBound(qint64(1) << 20, m_rate * 20, qint64(16) << 20); }

void SlskSource::fail(const mx::TypedText &why)
{
    if (m_state == Failed || m_state == Closed) return;
    dropFile(mx::TypedText(), false);
    m_agreed = false;
    set(Failed, why);
}

void SlskSource::pluginGone()
{
    m_plugin = nullptr;
    fail(MX_TT("Soulseek is off"));
}

void SlskSource::wentOffline() { if (m_state != Idle) fail(MX_TT("Not logged in to Soulseek")); }

void SlskSource::open()
{
    if (m_state != Idle) return;
    if (m_user.isEmpty() || m_path.isEmpty()) return fail(MX_TT("File/User Unavailable"));
    set(Connecting, MX_TT("Connecting..."));
    enqueue();
}

void SlskSource::close()
{
    if (m_state == Closed) return;
    m_reqs.clear();
    dropFile(mx::TypedText(), false);
    m_agreed = false;
    m_state = Closed;   // the uploader hears "Cancelled" when our turn comes
    if (m_plugin) m_plugin->sourceGone(this);
}

// ---------------------------------------------------------------- the queue of the other user
void SlskSource::enqueue()
{
    m_requeueAt = 0;
    m_place = 0;
    ask(true);
}

void SlskSource::ask(bool wantFile)
{
    if (m_asking || !m_plugin) return;
    m_asking = true;
    m_plugin->withPeer(m_user, 'P', this, [this, wantFile](PeerLink *l, const QString &why) {
        m_asking = false;
        if (m_state == Failed || m_state == Closed || m_file || m_agreed) return;
        const qint64 now = m_clock.elapsed();
        if (!l) {
            // known to be in the queue: the user may only be unreachable for a moment
            if (m_state != Queued || ++m_unanswered >= 3) return fail(MX_TT("File/User Unavailable (%1)").ours(why));
            m_nextAsk = now + (m_plugin ? m_plugin->timing.queueAskMs : 120000);
            return;
        }
        l->send(wantFile ? peer::QueueUpload : peer::PlaceInQueueRequest, Writer().str(encodePath(m_path, m_latin1)).d);
        m_nextAsk = now + (wantFile ? m_plugin->timing.queueFirstAskMs : m_plugin->timing.queueAskMs);
        if (wantFile) {
            m_unanswered = 0;
            set(Queued, MX_TT("Remotely Queued"));
        } else if (++m_unanswered >= 3) {
            m_unanswered = 0;
            m_nextAsk = now;        // the queue may be gone (that program was started again): ask for a place again
            m_requeueAt = now;
        }
    });
}

void SlskSource::placeInQueue(quint32 place)
{
    m_unanswered = 0;
    if (m_state != Queued || place == 0 || place > 1000000) return;
    m_place = int(place);
    m_src.extra.insert(QStringLiteral("queueRank"), m_place);
    emit stateChanged();
}

void SlskSource::denied(const QString &why)
{
    if (m_file || m_state == Closed) return;
    const QString w = why.trimmed();
    if (w == QLatin1String("Queued")) return;
    if (w.startsWith(QLatin1String("File not shared"))) return fail(MX_TT("File/User Unavailable (not shared any more)"));
    fail(w.isEmpty() ? MX_TT("Refused by the user") : MX_TT("Refused: %1").user(w.left(60)));
}

void SlskSource::uploadFailed()
{
    if (m_file || m_state != Queued) return;   // with a file connection its end says the same
    m_agreed = false;
    m_requeueAt = m_clock.elapsed() + (m_plugin ? m_plugin->timing.requeueMs : 20000);
}

void SlskSource::userStatus(bool online)
{
    if (!online && m_state == Queued && !m_file) fail(MX_TT("File/User Unavailable (offline)"));
}

// ---------------------------------------------------------------- our turn
bool SlskSource::offered(quint32 token, quint64 size, QString *no)
{
    if (m_state == Failed || m_state == Closed || m_state == Idle || m_file) return false;
    if (m_size > 0 && size != quint64(m_size)) {
        *no = QStringLiteral("Cancelled");
        QTimer::singleShot(0, this, [this] { fail(MX_TT("File Mismatch (the file has another size now)")); });
        return false;
    }
    if (size == 0 || size > (quint64(1) << 50)) return false;
    m_size = qint64(size);
    m_token = token;
    m_agreed = true;
    m_agreedAt = m_clock.elapsed();
    m_place = 0;
    m_src.extra.remove(QStringLiteral("queueRank"));
    return true;
}

bool SlskSource::takeFile(const QString &user, const QByteArray &got, QTcpSocket *s)
{
    if (!m_agreed || m_file || user != m_user || got.size() < 4 || qFromLittleEndian<quint32>(got.constData()) != m_token) return false;
    m_agreed = false;
    m_file = s;
    s->setParent(this);
    s->setReadBufferSize(512 * 1024);
    m_early = got.mid(4);
    m_offsetSent = false;
    m_pos = 0;
    m_idleSince = m_lastData = m_clock.elapsed();
    m_rateSince = m_idleSince;
    m_rateBytes = 0;
    // [wine-2] while the pump waits for the limiter, the pump reads, not every readyRead: a read of the few
    // bytes refilled meanwhile made room in the full read buffer, the socket took that much more from the
    // system and said readyRead again (thousands of tiny reads a second)
    connect(s, &QTcpSocket::readyRead, this, [this] { if (!m_pump.isActive()) readFile(); });
    connect(s, &QTcpSocket::disconnected, this, [this] {
        // what came before the end is still used, as the engine asks for it
        if (m_file && m_file->bytesAvailable() == 0 && m_early.isEmpty()) dropFile(MX_TT("The user ended the transfer"), true);
        else readFile();
    });
    // queued: the plugin still goes through its sources
    QTimer::singleShot(0, this, [this] { if (m_file && !m_offsetSent) set(Ready, MX_TT("Connected")); });
    return true;
}

void SlskSource::sendOffset(qint64 off)
{
    m_offsetSent = true;
    m_pos = off;
    if (m_file) m_file->write(Writer().u64(quint64(off)).d);
}

void SlskSource::request(qint64 offset, qint64 length)
{
    auto refuse = [&](const QString &why) {
        QTimer::singleShot(0, this, [this, offset, length, why] { emit requestFinished(offset, length, false, why); });
    };
    if (!m_file || length <= 0 || offset < 0) return refuse(MX_TR("Not connected"));
    const qint64 at = m_reqs.isEmpty() ? m_pos : m_reqs.last().off + m_reqs.last().len;
    if (m_offsetSent && offset < at) return refuse(rangeNotAvailableError());
    if (!m_offsetSent) sendOffset(offset);
    m_reqs << Req{offset, length, 0};
    m_idleSince = 0;
    m_lastData = m_clock.elapsed();
    set(Busy, MX_TT("Transferring"));
    m_pump.start(0);
}

void SlskSource::cancelRequests()
{
    m_reqs.clear();
    if (!m_file) return;
    m_idleSince = m_clock.elapsed();
    set(Ready, MX_TT("Connected"));
}

void SlskSource::readFile()
{
    const QPointer<SlskSource> self(this);
    if (!m_file || !m_plugin) return;
    if (!m_offsetSent) return;      // nothing is expected before the offset is told
    mx::RateLimiter *lim = m_plugin->ctx().limiter;
    const bool exempt = lim && lim->exempt(m_file->peerAddress());
    bool starved = false;
    while (self && m_file && !m_reqs.isEmpty() && !starved) {
        Req &r = m_reqs.first();
        const qint64 skip = r.off + r.got - m_pos;   // bytes another source has brought meanwhile
        qint64 want = qMin<qint64>(64 * 1024, skip > 0 ? skip : r.len - r.got);
        const qint64 have = m_early.isEmpty() ? m_file->bytesAvailable() : m_early.size();
        want = qMin(want, have);
        if (want <= 0) break;
        if (lim && !exempt) {
            const qint64 asked = want;
            want = lim->acquireFor(mx::RateLimiter::Down, mx::Net::Soulseek, want);
            if (want <= 0) { m_pump.start(50); return; }
            starved = want < asked;
        }
        QByteArray d;
        if (!m_early.isEmpty()) {
            d = m_early.left(want);
            m_early.remove(0, want);
        } else {
            d = m_file->read(want);
        }
        if (d.isEmpty()) break;
        if (lim && exempt) lim->accountExempt(mx::RateLimiter::Down, mx::Net::Soulseek, d.size(), skip > 0 ? 0 : d.size());
        else if (lim) lim->accountTraffic(mx::RateLimiter::Down, mx::Net::Soulseek, d.size(), skip > 0 ? 0 : d.size());
        const qint64 at = m_pos;
        m_pos += d.size();
        const qint64 now = m_clock.elapsed();
        m_lastData = now;
        m_rateBytes += d.size();
        if (now - m_rateSince >= 2000) {
            m_rate = m_rateBytes * 1000 / (now - m_rateSince);
            m_rateSince = now;
            m_rateBytes = 0;
        }
        if (skip > 0) continue;
        r.got += d.size();
        const Req done = r;
        m_drops = 0;
        if (done.got >= done.len) m_reqs.removeFirst();
        emit data(at, d);
        if (!self || m_state == Closed) return;
        if (done.got >= done.len) {
            if (m_reqs.isEmpty()) {
                m_idleSince = now;
                if (m_pos < m_size) set(Ready, MX_TT("Connected"));
                if (!self || m_state == Closed) return;
            }
            emit requestFinished(done.off, done.len, true, QString());
            if (!self || m_state == Closed) return;
        }
    }
    if (!self || !m_file) return;
    if (m_size > 0 && m_pos >= m_size) {
        // the whole rest is here: the downloader closes the connection, that says "done"
        dropFile(mx::TypedText(), true);
        return;
    }
    if (starved) { m_pump.start(50); return; }
    if (m_file->state() != QAbstractSocket::ConnectedState && m_file->bytesAvailable() == 0 && m_early.isEmpty())
        dropFile(MX_TT("The user ended the transfer"), true);
}

// Ends the file connection. why: the requests that still run fail with it. again: back into the
// queue after a while, when the engine still keeps this source then (it closes it when it is done).
void SlskSource::dropFile(const mx::TypedText &why, bool again)
{
    if (QTcpSocket *s = m_file) {
        m_file = nullptr;
        s->disconnect(this);
        s->setParent(nullptr);
        if (s->state() == QAbstractSocket::ConnectedState) s->disconnectFromHost();
        s->deleteLater();
    }
    m_early.clear();
    m_offsetSent = false;
    m_pump.stop();
    const QList<Req> reqs = m_reqs;
    m_reqs.clear();
    if (!again || m_state == Closed || m_state == Failed) return;
    const QPointer<SlskSource> self(this);
    bool first = true;
    if (!why.isEmpty()) ++m_drops;
    if (m_drops >= 5) return fail(why);
    m_requeueAt = m_clock.elapsed() + (m_plugin ? m_plugin->timing.requeueMs : 20000);
    set(Queued, why.isEmpty() ? MX_TT("Remotely Queued") : why);
    for (const Req &r : reqs) {
        if (!self || m_state == Closed) return;
        // one fault for one lost connection
        emit requestFinished(r.off, r.len, false, first ? why.english() : rangeNotAvailableError());
        first = false;
    }
}

void SlskSource::tick()
{
    const qint64 now = m_clock.elapsed();
    if (m_state == Closed || m_state == Failed || m_state == Idle || !m_plugin) return;
    if (m_file) {
        if (m_reqs.isEmpty() && m_idleSince && now - m_idleSince > kIdleMs) fail(MX_TT("Not needed now (the rest comes from others)"));
        else if (!m_reqs.isEmpty() && now - m_lastData > 90000) dropFile(MX_TT("Timed Out"), true);
        return;
    }
    if (m_agreed) {
        if (now - m_agreedAt < kAgreedTimeoutMs) return;
        m_agreed = false;
        m_requeueAt = now;
    }
    if (m_requeueAt && now >= m_requeueAt) return enqueue();
    if (m_state == Queued && !m_requeueAt && !m_asking && now >= m_nextAsk) ask(false);
}

} // namespace mx::slsk
