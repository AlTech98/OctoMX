// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/engine/verify_job.h"

#include "mx/background.h"
#include "mxhash/hasher.h"
#include "mxhash/multi_hasher.h"
#include "mxhash/tiger_tree.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QTimer>

#include <functional>

namespace mx::engine {

namespace {
// [hash-612] [start, end) of the file (end < 0: to its end) through the reader that leaves the disk cache to
// other programs, and the gate between two blocks. The bytes read; -1 = cancelled or not readable
qint64 readRange(const QString &path, qint64 start, qint64 end, HashGate *gate, const HashGate::Job &job,
                 const std::atomic<bool> &cancel, const std::function<void(const char *, qint64)> &take, QString *error)
{
    constexpr qint64 Block = 2 * 1024 * 1024;
    background::Reader in(Block);
    if (!in.open(path, start, end)) {
        if (error) *error = in.errorString();
        return -1;
    }
    if (gate) gate->onFile(job, path);
    QByteArray buf(Block, Qt::Uninitialized);
    QElapsedTimer clock;
    clock.start();
    qint64 done = 0;
    for (;;) {
        if (cancel.load(std::memory_order_relaxed)) return -1;
        const qint64 n = in.read(buf.data());
        const qint64 readUs = clock.nsecsElapsed() / 1000;
        if (n < 0) {
            if (error) *error = in.errorString();
            return -1;
        }
        if (n == 0) break;
        take(buf.constData(), n);
        done += n;
        if (gate && !gate->pace(job, n, clock.nsecsElapsed() / 1000, readUs)) return -1;
        clock.start();
    }
    return done;
}
} // namespace

VerifyJob::VerifyJob(QThreadPool *pool, const QString &path, QObject *parent)
    : QObject(parent), m_path(path), m_io(pool), m_cancel(std::make_shared<std::atomic<bool>>(false))
{
}

VerifyJob::~VerifyJob()
{
    *m_cancel = true;
    if (m_gate) m_gate->cancel(*m_job);
    m_io.discardPending();
    m_io.drain(2000);
}

void VerifyJob::checkBlocks(const QList<Block> &blocks, int pauseMs)
{
    m_blocks = blocks;
    m_index = 0;
    m_pauseMs = qMax(0, pauseMs);
    m_total = 0;
    m_done = 0;
    for (const Block &b : blocks) m_total += b.end - b.start;
    m_running = true;
    QTimer::singleShot(0, this, [this] { next(); });
}

void VerifyJob::next()
{
    if (!m_running) return;
    if (*m_cancel || m_index >= m_blocks.size()) {
        m_running = false;
        emit finished(*m_cancel);
        return;
    }
    const Block b = m_blocks.at(m_index++);
    const QString path = m_path;
    auto cancel = m_cancel;
    m_io.run([this, b, path, cancel, gate = m_gate, job = m_job] {
        bool readable = false, ok = false;
        if (!*cancel) {
            std::unique_ptr<hash::Hasher> h;
            if (b.kind == Md4) h = std::make_unique<hash::Md4>();
            else h = std::make_unique<hash::TigerTree>();
            const qint64 got = readRange(path, b.start, b.end, gate.get(), *job, *cancel,
                                         [&](const char *d, qint64 n) { h->update(d, n); }, nullptr);
            if (*cancel) return;
            readable = got == b.end - b.start;   // gone, shorter, locked: not readable
            ok = readable && h->finish() == b.expect;
        }
        if (*cancel) return;
        IoQueue::post(this, [this, b, ok, readable] {
            if (!m_running || *m_cancel) return;
            m_done += b.end - b.start;
            emit blockChecked(b.start, b.end, ok, readable);
            emit progress(m_done, m_total);
            if (!m_running) return;   // stopped by a slot
            if (m_pauseMs > 0) QTimer::singleShot(m_pauseMs, this, [this] { next(); });
            else next();
        });
    });
}

void VerifyJob::checkWhole(const FileHashes &expect, qint64 tthUnit)
{
    m_running = true;
    m_done = 0;
    m_total = QFile(m_path).size();
    const QString path = m_path;
    auto cancel = m_cancel;
    m_io.run([this, path, cancel, expect, tthUnit, gate = m_gate, job = m_job] {
        Whole w;
        hash::MultiHasher h(hash::MultiHasher::Default | hash::MultiHasher::Md5
                            | (expect.blake3.isEmpty() ? 0 : int(hash::MultiHasher::Blake)));   // [ed3k-1]
        // progress is posted at most every 8 MiB
        qint64 done = 0, told = 0;
        auto prog = [this](qint64 n) {
            IoQueue::post(this, [this, n] {
                if (!m_running) return;
                m_done = n;
                emit progress(m_done, m_total);
            });
        };
        const qint64 got = readRange(path, 0, -1, gate.get(), *job, *cancel, [&](const char *d, qint64 n) {
            h.update(d, n);
            done += n;
            if (done - told >= 8 * 1024 * 1024) {
                told = done;
                prog(done);
            }
        }, &w.error);
        w.readable = got >= 0;
        if (w.readable) {
            h.finish();
            prog(done);
        }
        if (*cancel) return;
        if (w.readable) {
            w.hashes = h.hashes();
            w.ed2kParts = h.ed2kPartHashes();
            if (tthUnit > 0) w.tthLevel = h.tthLevel(tthUnit);
            auto cmp = [&](const QByteArray &want, const QByteArray &got, const char *kind) {
                if (!want.isEmpty() && !got.isEmpty() && want != got) w.mismatch << QLatin1String(kind);
            };
            cmp(expect.ed2k, w.hashes.ed2k, "ed2k");
            cmp(expect.sha1, w.hashes.sha1, "sha1");
            cmp(expect.sha256, w.hashes.sha256, "sha256");
            cmp(expect.md5, w.hashes.md5, "md5");
            cmp(expect.blake3, w.hashes.blake3, "blake3");
            cmp(expect.tth, w.hashes.tth, "tth");
            cmp(expect.aich, w.hashes.aich, "aich");
        }
        IoQueue::post(this, [this, w] {
            if (!m_running) return;
            m_running = false;
            m_done = m_total;
            emit wholeChecked(w);
            emit finished(false);
        });
    });
}

void VerifyJob::stop()
{
    if (!m_running) return;
    m_running = false;
    *m_cancel = true;
    if (m_gate) m_gate->cancel(*m_job);
    m_io.discardPending();
}

} // namespace mx::engine
