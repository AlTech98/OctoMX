// SPDX-License-Identifier: GPL-3.0-or-later
// [pubview] OctoMX core: where the shared files are really published, in the local API (docs/API.md, "Shared
// files: where they are published").
//
//   GET /api/v1/shared/published                     every shared file: per network, how many files are in each state
//   GET /api/v1/shared/published?folder=<path>       the same for a shared folder (or one below it)
//   GET /api/v1/shared/published/file?path=<path>    one shared file: per network its state, reason and facts
//   GET /api/v1/shared/published/file?ed2k=<hex>     ... found by its ed2k hash (32 hex digits)
//
// The states and reasons are the stable names of mx/publish_info.h (publishStateName, publishReasonName), never
// the window's words. Safety: a path or folder of the request is only compared with the library's list of shared
// files and folders (never looked up on the disk); one that is not shared gets 404 "not_shared", whether or not
// it exists. No call lists the files of a folder.
#include "core/stream/stream_service.h"

#include "core/library.h"
#include "core/publish_view.h"
#include "mx/log_text.h"
#include "mx/publish_info.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QPointer>
#include <QtCore/QUrlQuery>

namespace mx::stream {

namespace {

void json(HttpResponse &r, int status, const QJsonObject &o)
{
    r.status = status;
    r.setHeader("Content-Type", "application/json; charset=utf-8");
    r.setHeader("Cache-Control", "no-store");
    r.setHeader("X-Content-Type-Options", "nosniff");
    r.body = QJsonDocument(o).toJson(QJsonDocument::Indented);
    shownText(QString::fromUtf8(r.body), "local API");   // [iss-10] no log mark in an answer
}

void error(HttpResponse &r, int status, const QString &code, const QString &message)
{
    json(r, status, QJsonObject{{QStringLiteral("error"), code}, {QStringLiteral("message"), message}});
}

QJsonValue timeJson(const QDateTime &t)
{
    return t.isValid() ? QJsonValue(t.toUTC().toString(Qt::ISODate)) : QJsonValue(QJsonValue::Null);
}

// [small-612] how long a request for totals waits for a count it started (then it answers what there is)
constexpr qint64 kCountWaitMs = 10000;

QJsonValue countJson(qint64 n) { return n >= 0 ? QJsonValue(n) : QJsonValue(QJsonValue::Null); }

// [pubview] the library's spelling (publish_view.cpp, library.cpp normPath): '/' separators, no "." or "..", the drive on Windows
QString cleanAbs(const QString &p) { return QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(p).absoluteFilePath())); }

bool under(const QString &path, const QString &folder)
{
    return path == folder || path.startsWith(folder.endsWith(QLatin1Char('/')) ? folder : folder + QLatin1Char('/'));
}

} // namespace

void StreamService::setLibrary(Library *library) { m_library = library; }

// [net-611] the networks switched off for a folder, by the names the "network" fields use (eD2k and Kad are one switch:
// both are named)
static QJsonArray netsOffJson(quint32 bits)
{
    QJsonArray a;
    for (Net n : FolderNets::netsOf(bits)) {
        a << netName(n);
        if (n == Net::ED2K) a << netName(Net::Kad);
    }
    return a;
}

QJsonObject StreamService::publishJson(const PublishInfo &i)
{
    QJsonObject o;
    o.insert(QStringLiteral("network"), netName(i.net));
    o.insert(QStringLiteral("state"), publishStateName(i.state));
    o.insert(QStringLiteral("reason"), i.reason == PublishReason::None ? QJsonValue(QJsonValue::Null)
                                                                       : QJsonValue(publishReasonName(i.reason)));
    o.insert(QStringLiteral("args"), QJsonArray::fromVariantList(i.args));
    o.insert(QStringLiteral("since"), timeJson(i.since));
    o.insert(QStringLiteral("due"), timeJson(i.due));
    o.insert(QStringLiteral("expires"), timeJson(i.expires));
    o.insert(QStringLiteral("confirmedBy"), countJson(i.confirmedBy));
    o.insert(QStringLiteral("outOf"), countJson(i.outOf));
    o.insert(QStringLiteral("where"), i.where.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(i.where));
    o.insert(QStringLiteral("evidence"), QJsonObject{{QStringLiteral("requests"), countJson(i.evidence.requests)},
                                                     {QStringLiteral("uploadsStarted"), countJson(i.evidence.uploadsStarted)},
                                                     {QStringLiteral("bytesUploaded"), countJson(i.evidence.bytesUploaded)},
                                                     {QStringLiteral("lastRequest"), timeJson(i.evidence.lastRequest)},
                                                     {QStringLiteral("lastUpload"), timeJson(i.evidence.lastUpload)}});
    return o;
}

QJsonObject StreamService::totalsJson(const PublishTotals &t)
{
    QJsonObject states;
    for (int s = 0; s < kPublishStates; ++s)
        states.insert(publishStateName(PublishState(s)), t.byState[s]);
    return QJsonObject{{QStringLiteral("network"), netName(t.net)}, {QStringLiteral("files"), t.files},
                       {QStringLiteral("states"), states}};
}

void StreamService::sharedCall(const HttpRequest &req, HttpResponse &resp, const QList<QByteArray> &seg,
                               const QByteArray &m)
{
    if (seg.value(1) != "published" || seg.size() > 3 || (seg.size() == 3 && seg.value(2) != "file")) {
        error(resp, 404, QStringLiteral("not_found"),
              QStringLiteral("Not found: the calls are /api/v1/shared/published and /api/v1/shared/published/file."));
        return;
    }
    if (m != "GET") {
        resp.setHeader("Allow", "GET");
        error(resp, 405, QStringLiteral("method"), QStringLiteral("This call takes GET."));
        return;
    }
    if (!m_library) {
        error(resp, 503, QStringLiteral("no_library"), QStringLiteral("The shared files are not loaded."));
        return;
    }
    const QUrlQuery query(QString::fromUtf8(req.query));
    const auto notShared = [&resp](const QString &what) {
        error(resp, 404, QStringLiteral("not_shared"), QStringLiteral("Not a shared %1.").arg(what));
    };

    // ---- one file
    if (seg.size() == 3) {
        const QString path = query.queryItemValue(QStringLiteral("path"), QUrl::FullyDecoded);
        const QString ed2k = query.queryItemValue(QStringLiteral("ed2k"));
        if (path.isEmpty() == ed2k.isEmpty()) {
            error(resp, 400, QStringLiteral("query"), QStringLiteral("Give either path=<path of a shared file> or ed2k=<32 hex digits>."));
            return;
        }
        SharedFile f;
        bool found = false;
        if (!ed2k.isEmpty()) {
            const QByteArray h = QByteArray::fromHex(ed2k.toLatin1());
            if (h.size() != 16 || ed2k.size() != 32) {
                error(resp, 400, QStringLiteral("query"), QStringLiteral("ed2k takes 32 hex digits."));
                return;
            }
            FileHashes want;
            want.ed2k = h;
            found = m_library->findByHash(want, &f) && f.hashes.ed2k == h;
        } else {
            const QString p = cleanAbs(path);
            found = QFileInfo(path).isAbsolute() && m_library->sharedFileAt(p, &f);
        }
        if (!found)
            return notShared(QStringLiteral("file"));
        QJsonArray nets;
        for (const PublishInfo &i : m_library->publishInfo(f.path))
            nets << publishJson(i);
        json(resp, 200, QJsonObject{{QStringLiteral("path"), f.path},
                                    {QStringLiteral("name"), f.name},
                                    {QStringLiteral("size"), f.size},
                                    {QStringLiteral("hashed"), f.hashed},
                                    {QStringLiteral("networksOff"), netsOffJson(f.netsOff)},   // [net-611]
                                    {QStringLiteral("networks"), nets}});
        return;
    }

    // ---- totals: every shared file, or a shared folder and what is below it
    QString folder;
    if (query.hasQueryItem(QStringLiteral("folder"))) {
        const QString asked = query.queryItemValue(QStringLiteral("folder"), QUrl::FullyDecoded);
        if (asked.isEmpty() || !QFileInfo(asked).isAbsolute())
            return notShared(QStringLiteral("folder"));
        folder = cleanAbs(asked);
        bool ok = false;
        for (const SharedFolder &sf : m_library->folders())
            if (under(folder, cleanAbs(sf.path)) && (sf.recursive || folder == cleanAbs(sf.path)))
                ok = true;
        if (!ok)
            return notShared(QStringLiteral("folder"));
    }
    // [small-612] a count older than PublishView::kFreshMs (or none yet): folderPublishInfo() starts a new one and gives
    // the last; the answer waits for the new count (a few steps of the event loop; at most kCountWaitMs, then what there
    // is). Before, the first request after a quiet while answered the old count and only the next one the new
    const QDateTime before = m_library->folderPublishCountedAt(folder);
    const bool stale = !before.isValid() || before.msecsTo(QDateTime::currentDateTimeUtc()) > PublishView::kFreshMs;
    (void)m_library->folderPublishInfo(folder);
    QPointer<StreamService> self(this);
    const qint64 since = m_clock.elapsed();
    auto fill = [self, folder, before, stale, since](HttpResponse &x) -> bool {
        if (!self || !self->m_library) {
            error(x, 503, QStringLiteral("closed"), QStringLiteral("OctoMX is closing."));
            return true;
        }
        Library *lib = self->m_library;
        const QDateTime at = lib->folderPublishCountedAt(folder);
        if (stale && (!at.isValid() || at == before) && self->m_clock.elapsed() - since < kCountWaitMs)
            return false;
        const QList<PublishTotals> totals = lib->folderPublishInfo(folder);
        QJsonArray nets;
        for (const PublishTotals &t : totals)
            nets << totalsJson(t);
        json(x, 200, QJsonObject{{QStringLiteral("folder"), folder.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(folder)},
                                 {QStringLiteral("ready"), at.isValid()},
                                 {QStringLiteral("countedAt"), timeJson(at)},
                                 // [net-611] switched off for the folder (and so for what is below it, unless chosen there)
                                 {QStringLiteral("networksOff"), netsOffJson(folder.isEmpty() ? 0 : lib->netsOffAt(folder))},
                                 {QStringLiteral("networks"), nets}});
        return true;
    };
    if (!fill(resp))
        resp.deferred = fill;
}

} // namespace mx::stream
