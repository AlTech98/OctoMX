// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: one TCP connection to or from another user, from the first byte on: the init message
// (PeerInit or PierceFirewall, plain or obfuscated), then messages ('P' and 'D') or raw bytes ('F').
#pragma once

#include "slsk_proto.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QTimer>

class QTcpSocket;

namespace mx::slsk {

class PeerLink : public QObject {
    Q_OBJECT
public:
    // out: the socket is not connected yet (connectTo follows); else an accepted connection
    PeerLink(QTcpSocket *sock, bool out, bool obfuscated, QObject *parent);
    ~PeerLink() override;

    void sendInitOnConnect(const QByteArray &initFrame, const QString &user, char type, int timeoutMs = 20000);
    void expectInit();   // incoming: wait for PeerInit / PierceFirewall
    void adopt(const QString &user, char type);   // incoming pierce: what our token stood for

    QTcpSocket *socket() const { return m_sock; }
    QString user() const { return m_user; }
    char type() const { return m_type; }
    bool isReady() const { return m_ready && !m_closed; }
    bool isClosed() const { return m_closed; }
    bool isOut() const { return m_out; }
    quint32 peerIp() const { return m_ip; }
    // The address is the one the server gave for this user (we connected to it, or the other side
    // answered our own token), or the address was compared with it, so the name is not only claimed
    bool trusted = false;
    bool listWaits = false;          // a list for it is being made; 'F': its token is being looked at
    bool wired = false;              // its messages go to the plugin
    bool pierced = false;            // we made it because that user asked for it through the server
    bool wanted = false;             // ... and it is one we exchange files with
    bool brief = false;              // made for one answer to a search: not kept long
    quint32 dialIp = 0;              // outgoing: where it goes to
    qint64 idleMs() const { return m_last.elapsed(); }
    void touch() { m_last.restart(); m_whole.restart(); }
    // since the last complete message, either way: single bytes now and then do not make a connection busy
    qint64 quietMs() const { return m_whole.elapsed(); }
    bool answered = false;           // the last thing it brought was its answer to a search: nothing else comes
    qint64 ageMs() const { return m_born.elapsed(); }
    // [maps-1] for the map of the network (slsk_map.cpp)
    quint64 number() const { return m_number; }          // its own while the program runs
    qint64 openedAt() const { return m_openedAt; }       // ms since 1970, 0 = not usable yet
    bool isObfuscated() const { return m_frames.obfuscated(); }
    bool throughServer() const { return pierced || m_byToken; }   // the server passed the wish for it on

    void send(quint32 code, const QByteArray &body);   // 'P'
    void sendRaw(const QByteArray &bytes);
    qint64 pendingBytes() const;
    qsizetype buffered() const { return m_frames.buffered(); }
    // Raw connections: gives the socket and the bytes already read away; the link is then only a shell
    QTcpSocket *takeSocket(QByteArray *rest);
    void setLimit(std::function<qint64(quint32)> f) { m_limit = std::move(f); }
    void close();   // what is written still goes out, when it is little; a lot that nobody reads does not
    void drop() { fail(QString()); }   // at once: bad input

signals:
    void ready();                                         // outgoing: connected and init sent
    void initReceived(const QString &user, char type);    // incoming PeerInit
    void pierceReceived(quint32 token);                   // incoming PierceFirewall
    void message(quint32 code, const QByteArray &payload);   // payload without the code
    void rawData();                                       // 'F': bytes wait in the link
    void closed(const QString &why);
    void traffic(bool up, qint64 bytes);

private:
    void put(const QByteArray &bytes);   // what does not fit into the socket now waits here
    void feed();
    QList<QByteArray> m_queue;           // shared with the plugin's list where it is one: in memory once
    qint64 m_queued = 0, m_sentOfFirst = 0;
    void onReadyRead();
    void parse();
    void fail(const QString &why);

    QTcpSocket *m_sock;
    void nowReady();                     // [maps-1] slsk_map.cpp: m_ready, and since when
    void noteForMap(QTcpSocket *s) const;   // [maps-1] slsk_map.cpp: a file connection goes on without its link
    bool m_out, m_ready = false, m_closed = false, m_waitInit = false;
    QByteArray m_init;
    QString m_user;
    char m_type = 'P';
    quint32 m_ip = 0;
    FrameReader m_frames;
    std::function<qint64(quint32)> m_limit;
    QElapsedTimer m_last, m_whole, m_born;
    QTimer m_initTimer;
    static quint64 s_number;             // [maps-1]
    quint64 m_number = ++s_number;
    qint64 m_openedAt = 0;
    bool m_byToken = false;              // it came with a token of ours
};

} // namespace mx::slsk
