// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: one user that has the file. The network sends a file from an offset to its end, in one
// go, when our turn in that user's queue comes; it knows no ranges. So the source is a forward
// stream (RangeSource::forwardOnly): the first request sets the offset, every later one must lie
// at or after the place the stream has reached. When nothing is left to ask for, it ends.
#pragma once

#include "slsk_proto.h"

#include "mx/plugin.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QPointer>
#include <QtCore/QTimer>

class QTcpSocket;

namespace mx::slsk {

class SoulseekPlugin;

class SlskSource : public mx::RangeSource {
    Q_OBJECT
public:
    SlskSource(SoulseekPlugin *plugin, const mx::SearchSource &src, qint64 size);
    ~SlskSource() override;

    // ---- RangeSource
    mx::SearchSource descriptor() const override { return m_src; }
    State state() const override { return m_state; }
    QString stateText() const override;
    mx::TypedText stateTyped() const override;   // [lang-1] review 3
    QString clientName() const override { return QStringLiteral("Soulseek"); }
    QList<QPair<qint64, qint64>> available() const override;
    qint64 preferredRequestSize() const override;
    int maxPendingRequests() const override { return 2; }   // the next one waits while the first runs
    bool forwardOnly() const override { return true; }
    qint64 streamPosition() const override { return m_file && m_offsetSent ? m_pos : -1; }
    void open() override;
    void request(qint64 offset, qint64 length) override;
    void cancelRequests() override;
    void close() override;

    // ---- from the plugin
    QString user() const { return m_user; }
    QString path() const { return m_path; }
    bool offered(quint32 token, quint64 size, QString *no);   // our turn: the user wants to send now
    bool takeFile(const QString &user, const QByteArray &got, QTcpSocket *s);   // its file connection
    void placeInQueue(quint32 place);
    void uploadFailed();
    void denied(const QString &why);
    void userStatus(bool online);
    void wentOffline();
    void cameOnline() {}
    void pluginGone();
    void tick();
    bool mapNode(mx::MapNode *n) const;   // [maps-1] slsk_map.cpp: its file connection, if there is one

private:
    struct Req { qint64 off, len, got; };
    void set(State st, const mx::TypedText &text);
    void fail(const mx::TypedText &why);
    void enqueue();                  // ask for a place in the user's queue
    void ask(bool wantFile);
    void readFile();
    void sendOffset(qint64 off);
    void dropFile(const mx::TypedText &why, bool again);

    QPointer<SoulseekPlugin> m_plugin;
    mx::SearchSource m_src;
    QString m_user, m_path;
    bool m_latin1 = false;
    qint64 m_size;
    State m_state = Idle;
    mx::TypedText m_text;
    QPointer<QTcpSocket> m_file;
    QByteArray m_early;              // bytes of the file connection read before the source had it
    bool m_offsetSent = false;
    qint64 m_pos = 0;                // where the stream is
    QList<Req> m_reqs;
    quint32 m_token = 0;
    bool m_agreed = false;           // we said yes, the file connection must come
    int m_place = 0;
    bool m_asking = false;
    qint64 m_nextAsk = 0, m_idleSince = 0, m_requeueAt = 0, m_agreedAt = 0, m_lastData = 0;
    int m_unanswered = 0;
    int m_drops = 0;
    QTimer m_pump;
    QElapsedTimer m_clock;
    qint64 m_rateBytes = 0, m_rateSince = 0, m_rate = 0;
};

} // namespace mx::slsk
