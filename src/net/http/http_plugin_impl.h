// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: the HTTP NetworkPlugin. Private to mxnet_http.
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QList>
#include <QtCore/QPointer>
#include <QtCore/QTimer>

#include "http_plugin.h"
#include "http_util.h"

class QNetworkAccessManager;

namespace mx {

class HttpRangeSource;

class HttpPlugin : public NetworkPlugin {
    Q_OBJECT
public:
    explicit HttpPlugin(QObject *parent = nullptr);
    ~HttpPlugin() override;

    Net net() const override { return Net::Http; }
    int capabilities() const override { return CanFetchRanges; }
    void init(const PluginContext &ctx) override;
    void start() override;
    void stop() override;
    NetworkStatus status() const override { return m_status; }
    QList<ServerEntry> servers() const override;   // [maps-1] http_map.cpp
    RangeSource *openSource(const QString &downloadId, const FileHashes &h, qint64 size,
                            const SearchSource &src) override;

    // --- for HttpRangeSource
    QNetworkAccessManager *nam();
    HttpConfig config() const { return HttpConfig::load(m_ctx.settings); }
    RateLimiter *limiter() const { return m_ctx.limiter; }
    bool tryAcquireSlot(const QString &host);
    void releaseSlot(const QString &host);
    void addSource(HttpRangeSource *s);
    void removeSource(HttpRangeSource *s);
    void reportHints(const QString &downloadId, const QUrl &self, const QStringList &mirrors, const FileHashes &hashes);
    void log(const QString &text) { emit logMessage(text); }
    // [maps-1] http_map.cpp: what the tab "Http" of the Networks page lists
    void serverUsed(const QUrl &url, const QUrl &from = QUrl());   // from: who sent us there (a redirect)
    void serverFailed(const QUrl &url, const TypedText &why);
    void serverGave(const QUrl &url);
    void serversTouched();

private:
    void setStatus(ConnState st, const TypedText &text);
    // [maps-1] a server of this session, in memory only
    static constexpr int kMaxServersSeen = 500;
    struct ServerSeen {
        QString key, name;           // httpHostKey(); the host as it is shown
        int errors = 0;
        TypedText lastError;         // cleared when a request succeeds
        bool gave = false, passedOn = false;
        quint64 lastUsed = 0;
    };
    ServerSeen &seen(const QUrl &url);
    void tellServers();
    QList<ServerSeen> m_seen;        // in the order of their first use
    quint64 m_useCount = 0;
    QTimer m_touch;
    QElapsedTimer m_sinceTold;
    PluginContext m_ctx;
    NetworkStatus m_status;
    QNetworkAccessManager *m_nam = nullptr;
    QHash<QString, int> m_hostActive;
    QList<QPointer<HttpRangeSource>> m_sources;
};

} // namespace mx
