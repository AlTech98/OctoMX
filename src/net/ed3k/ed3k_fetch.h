// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-12] ed3k bootstrap.md 3: node lists fetched over HTTPS from the sources the user accepted (an ed3k:nodes link
// he said yes to, kept in Settings > ed3k). Only those URLs are fetched: never a source named in a list, never one
// from the local API. The request goes through the same door as the program's other web requests (the proxy, or the
// chosen adapter: mx::netpolicy::applyTo, after mx::netpolicy::verdict(Net::Unknown)); none while I2P only is chosen.
// HTTPS only; redirects only to HTTPS on the same host and port, at most 3; at most 32 KiB; 15 s to connect, 30 s in
// all; no cookie, no referrer, the program's user agent; an address of a name must be global unicast.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtNetwork/QSslCertificate>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;

namespace mx {
class Settings;
}

namespace mx::ed3k {

class NodeListFetch : public QObject {
    Q_OBJECT
public:
    struct Source {
        QString url;
        QByteArray key;                                        // the signer the link named (32 bytes)
    };
    // the accepted sources of ed3k/nodeSources (links that do not parse are left out)
    static QList<Source> sources(const QStringList &links);
    // why no fetch may run now (English, for the log); empty: it may
    static QString refusal(const Settings *s);
    // a list fetched within the rules: true when it was used (signature by the source's key and the other checks)
    using Accept = std::function<bool(const QByteArray &body, const Source &from)>;

    NodeListFetch(const Settings *s, const QString &userAgent, QObject *parent = nullptr);
    ~NodeListFetch() override;
    // bootstrap.md 3: 2 sources at random, another for each that fails; nothing when refusal() says so
    void run(const QList<Source> &sources, const Accept &accept);
    bool running() const { return m_running > 0; }

    static inline QList<QSslCertificate> s_caForTests;        // tests: a certificate authority of their own server
    static inline bool s_loopbackForTests = false;            // tests: 127.0.0.1 / localhost count as global
    static inline int s_requestsForTests = 0;                 // requests that went out
signals:
    void log(const QString &line);                            // English
    void finished(int used);                                  // lists used in this run
private:
    void fetchOne(const Source &src);
    void request(const Source &src);
    void done(const Source &src, bool ok, const QString &why);
    bool hostAllowed(const QString &host) const;
    const Settings *m_settings;
    QString m_agent;
    QNetworkAccessManager *m_nam = nullptr;
    QList<Source> m_spare;
    Accept m_accept;
    int m_running = 0, m_used = 0;
};

} // namespace mx::ed3k
