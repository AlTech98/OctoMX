// SPDX-License-Identifier: GPL-3.0-or-later
// [diag-1] report helpers: levels, address classification and masking, the plain-text report.
#include "mx/diagnostics.h"
#include "mx/log_text.h"

#include <QtCore/QDir>
#include <QtCore/QMutex>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QSysInfo>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkInterface>

#include <algorithm>

namespace mx {

QString diagLevelName(DiagLevel l)
{
    switch (l) {
    case DiagLevel::Ok: return QStringLiteral("OK");
    case DiagLevel::Limited: return QStringLiteral("LIMITED");
    case DiagLevel::Broken: return QStringLiteral("BROKEN");
    case DiagLevel::Off: return QStringLiteral("OFF");
    case DiagLevel::Unknown: break;
    }
    return QStringLiteral("UNKNOWN");
}

static int severity(DiagLevel l)
{
    switch (l) {
    case DiagLevel::Off: return 0;
    case DiagLevel::Unknown: return 1;
    case DiagLevel::Ok: return 2;
    case DiagLevel::Limited: return 3;
    case DiagLevel::Broken: return 4;
    }
    return 1;
}

DiagLevel diagWorse(DiagLevel a, DiagLevel b)
{
    return severity(a) >= severity(b) ? a : b;
}

// ------------------------------------------------------------------------------------ addresses
static QString stripPort(QString a)
{
    a = a.trimmed();
    if (a.startsWith(QLatin1Char('['))) {
        const int e = int(a.indexOf(QLatin1Char(']')));
        return e > 0 ? a.mid(1, e - 1) : a.mid(1);
    }
    if (a.count(QLatin1Char(':')) == 1) return a.section(QLatin1Char(':'), 0, 0);
    const int pct = int(a.indexOf(QLatin1Char('%')));
    if (pct > 0) a = a.left(pct);
    return a;
}

AddressKind classifyAddress(const QString &address)
{
    const QString s = stripPort(address);
    // QHostAddress accepts "1" or "1.2" as IPv4 shorthands; insist on the dotted quad
    static const QRegularExpression quad(QStringLiteral("^\\d{1,3}(\\.\\d{1,3}){3}$"));
    if (!s.contains(QLatin1Char(':')) && !quad.match(s).hasMatch()) return AddressKind::Invalid;
    QHostAddress a;
    if (!a.setAddress(s)) return AddressKind::Invalid;
    if (a.protocol() == QAbstractSocket::IPv6Protocol) {
        bool ok = false;
        const QHostAddress v4(a.toIPv4Address(&ok));
        if (ok) return classifyAddress(v4.toString());
    }
    if (a.isLoopback()) return AddressKind::Loopback;
    if (a.isLinkLocal()) return AddressKind::LinkLocal;
    if (a.protocol() == QAbstractSocket::IPv4Protocol) {
        const quint32 v = a.toIPv4Address();
        if ((v & 0xFFC00000u) == 0x64400000u) return AddressKind::CarrierNat;   // 100.64.0.0/10
        if (a.isPrivateUse() || (v >> 24) == 0) return AddressKind::Private;
        if (a.isMulticast() || a.isBroadcast()) return AddressKind::Private;
        return AddressKind::Public;
    }
    if (a.isPrivateUse() || a.isUniqueLocalUnicast() || a.isSiteLocal() || a.isMulticast() || a.isNull())
        return AddressKind::Private;
    return AddressKind::Public;
}

bool isPublicAddress(const QString &address) { return classifyAddress(address) == AddressKind::Public; }

QString AddressMasker::mask(const QString &text)
{
    // IPv4 dotted quads, and IPv6 runs of hex groups with at least two colons
    static const QRegularExpression re(QStringLiteral(
        "(?<![\\w.:-])(\\d{1,3}(?:\\.\\d{1,3}){3})(?![\\w.-])"
        "|(?<![\\w:])((?:[0-9A-Fa-f]{0,4}:){2,7}[0-9A-Fa-f]{0,4})(?![\\w:])"));
    QString out;
    out.reserve(text.size());
    qsizetype last = 0;
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const int g = m.capturedStart(1) >= 0 ? 1 : 2;
        const QString addr = m.captured(g);
        if (g == 2 && addr.count(QLatin1Char(':')) < 2) continue;
        if (classifyAddress(addr) != AddressKind::Public) continue;
        out += text.mid(last, m.capturedStart(g) - last);
        QString &rep = m_map[addr];
        if (rep.isEmpty()) rep = QStringLiteral("ext-%1").arg(m_map.size());
        out += rep;
        last = m.capturedEnd(g);
    }
    out += text.mid(last);
    return out;
}

// ------------------------------------------------------------------------------------ [res-1] hide the network
bool genericAdapterName(const QString &name)
{
    // the names systems give by themselves: Windows ("Ethernet 2", "Wi-Fi", "Local Area Connection* 10", "vEthernet
    // (WSL)"), Linux and macOS interface names ("eth0", "enp3s0", "wlp2s0", "wg0", "tun0", "en0", "utun3", "bridge100")
    static const QRegularExpression windows(QStringLiteral(
        "^(?:Ethernet|Wi-?Fi|WLAN|Local Area Connection\\*?|Wireless Network Connection|Bluetooth Network Connection|"
        "Mobile Broadband Connection|Cellular|Loopback Pseudo-Interface|WireGuard Tunnel|OpenVPN TAP-Windows6|OpenVPN Wintun|"
        "Tailscale|ZeroTier One|NordLynx|ProtonVPN|Mullvad)(?: \\d{1,3})?$|^vEthernet \\((?:Default Switch|WSL[^)]{0,20}|nat)\\)$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression system(QStringLiteral(
        "^(?:lo|nordlynx"
        "|(?:eth|wlan|wwan|tun|tap|wg|ppp|br|br-|bridge|docker|veth|virbr|vmnet|vboxnet|bond|team|vlan|dummy|usb|rmnet|ipsec|"
        "utun|en|awdl|llw|ap|anpi|gif|stf|zt|tailscale|proton|lxcbr|lxdbr|incusbr|podman|cni|cali)[0-9a-f]*\\d[0-9a-f]*(?:-nic)?"
        "|(?:en|wl|ww)[bopsxv][0-9a-z]*\\d[0-9a-z]*|mullvad-[a-z]{2}\\d{1,3})$"));
    const QString n = name.trimmed();
    return !n.isEmpty() && (windows.match(n).hasMatch() || system.match(n).hasMatch());
}

namespace {
QString addressKey(const QString &address)
{
    QHostAddress a;
    if (!a.setAddress(address.trimmed().section(QLatin1Char('%'), 0, 0))) return QString();
    bool v4 = false;
    const quint32 mapped = a.toIPv4Address(&v4);
    if (v4 && a.protocol() == QAbstractSocket::IPv6Protocol) a = QHostAddress(mapped);
    return a.toString();
}
} // namespace

NetworkRedactor::NetworkRedactor(const DiagPrivateValues &known)
{
    // this computer is always known: its name and its addresses, whatever the report was told
    for (const QHostAddress &a : QNetworkInterface::allAddresses()) m_own.insert(addressKey(a.toString()));
    for (const QString &a : known.ownAddresses) m_own.insert(addressKey(a));
    for (const QString &a : known.routerAddresses) {
        const QString k = addressKey(a);
        if (!m_own.contains(k)) m_routers.insert(k);
    }
    m_own.remove(QString());
    m_routers.remove(QString());
    auto add = [this](const QStringList &values, const char *kind) {
        for (const QString &v : values)
            if (v.trimmed().size() >= 3 && classifyAddress(v) == AddressKind::Invalid) m_known << qMakePair(v.trimmed(), QString::fromLatin1(kind));
    };
    add(known.routerUrls, "router-url");
    add(known.routerNames, "router-name");
    add(known.adapterNames, "adapter");
    add(known.hostNames + QStringList{QSysInfo::machineHostName()}, "host");
    std::stable_sort(m_known.begin(), m_known.end(), [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
    const QString home = QDir::homePath();
    if (home.size() > 1) m_homes << home << QDir::toNativeSeparators(home) << QDir::fromNativeSeparators(home);
    m_homes.removeDuplicates();
}

QString NetworkRedactor::placeholder(const QString &kind, const QString &value)
{
    QString &p = m_given[kind + QLatin1Char(' ') + value];
    if (p.isEmpty()) p = QStringLiteral("%1-%2").arg(kind, QString::number(++m_counts[kind]));
    return p;
}

QString NetworkRedactor::redact(const QString &input)
{
    // the pieces already replaced stand as \uE000<n>\uE001 until the end: no later rule reads into them
    QStringList done;
    auto hold = [&done](const QString &replacement) {
        done << replacement;
        return QChar(0xE000) + QString::number(done.size() - 1) + QChar(0xE001);
    };
    QString t = input;
    // 1. a home folder in a path: the own one wherever it is, anyone's under /home, /Users, C:\Users
    for (const QString &h : std::as_const(m_homes)) {
        for (qsizetype i = 0; (i = t.indexOf(h, i, Qt::CaseInsensitive)) >= 0;) {
            const qsizetype e = i + h.size();
            if (e < t.size() && (t.at(e).isLetterOrNumber() || t.at(e) == QLatin1Char('_') || t.at(e) == QLatin1Char('.'))) { i = e; continue; }
            const QString r = hold(QStringLiteral("~"));
            t.replace(i, h.size(), r);
            i += r.size();
        }
    }
    static const QRegularExpression homes(QStringLiteral("(?<![\\w.])(?:[A-Za-z]:[\\\\/]Users|/home|/Users)[\\\\/][^\\\\/\\s\"'<>|*?:;,()]+"));
    t.replace(homes, QString(QChar(0xE002)));   // the same "~" for every other home
    t.replace(QChar(0xE002), hold(QStringLiteral("~")));
    // 2. the known names, as whole words, in the order they stand (the longest at a place first)
    {
        QString out;
        out.reserve(t.size());
        for (qsizetype i = 0; i < t.size();) {
            const bool startOk = i == 0 || !t.at(i - 1).isLetterOrNumber();
            bool hit = false;
            if (startOk) {
                for (const auto &k : std::as_const(m_known)) {
                    const qsizetype e = i + k.first.size();
                    if (e > t.size() || (e < t.size() && t.at(e).isLetterOrNumber()) || QStringView(t).mid(i, k.first.size()) != k.first) continue;
                    out += hold(placeholder(k.second, k.first));
                    i = e;
                    hit = true;
                    break;
                }
            }
            if (!hit) out += t.at(i++);
        }
        t = out;
    }
    // 3. MAC addresses
    static const QRegularExpression mac(QStringLiteral("(?<![\\w:-])[0-9A-Fa-f]{2}([:-])[0-9A-Fa-f]{2}(?:\\1[0-9A-Fa-f]{2}){4}(?![\\w:-])"));
    {
        QString out;
        qsizetype last = 0;
        for (auto it = mac.globalMatch(t); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            out += t.mid(last, m.capturedStart() - last);
            out += hold(placeholder(QStringLiteral("mac"), m.captured().toLower().replace(QLatin1Char('-'), QLatin1Char(':'))));
            last = m.capturedEnd();
        }
        t = out + t.mid(last);
    }
    // 4. every address but the ones that name no one (loopback, unspecified, multicast, broadcast)
    // (an address at the end of a sentence too: "... to 192.168.1.70.")
    static const QRegularExpression re(QStringLiteral(
        "(?<![\\w.:-])(\\d{1,3}(?:\\.\\d{1,3}){3})(?![\\w-]|\\.\\w)"
        "|(?<![\\w:])((?:[0-9A-Fa-f]{0,4}:){2,7}[0-9A-Fa-f]{0,4})(?![\\w:])"));
    {
        QString out;
        qsizetype last = 0;
        for (auto it = re.globalMatch(t); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            const int g = m.capturedStart(1) >= 0 ? 1 : 2;
            const QString addr = m.captured(g);
            if (g == 2 && addr.count(QLatin1Char(':')) < 2) continue;
            const AddressKind kind = classifyAddress(addr);
            if (kind == AddressKind::Invalid || kind == AddressKind::Loopback) continue;
            const QHostAddress a(addressKey(addr));
            if (a == QHostAddress(QHostAddress::AnyIPv4) || a == QHostAddress(QHostAddress::AnyIPv6) || a.isMulticast() || a.isBroadcast()) continue;
            const QString key = a.toString();
            const QString what = m_own.contains(key) ? QStringLiteral("pc") : m_routers.contains(key) ? QStringLiteral("router")
                                 : kind == AddressKind::Public ? QStringLiteral("ext") : QStringLiteral("lan");
            out += t.mid(last, m.capturedStart(g) - last);
            out += hold(placeholder(what, key));
            last = m.capturedEnd(g);
        }
        t = out + t.mid(last);
    }
    // the pieces back
    static const QRegularExpression held(QStringLiteral("\\x{E000}(\\d+)\\x{E001}"));
    QString out;
    qsizetype last = 0;
    for (auto it = held.globalMatch(t); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        out += t.mid(last, m.capturedStart() - last) + done.value(m.captured(1).toInt());
        last = m.capturedEnd();
    }
    return out + t.mid(last);
}

QString diagGroupIdForDownload(const QString &transferId) { return QStringLiteral("dl.") + transferId; }

// ------------------------------------------------------------------------------------ probe datagrams
namespace {
QMutex g_probeMutex;
QSet<QString> g_probeSeen;   // "nonce:port"
const QByteArray kProbeMagic("WMXNG-PROBE ");
}

QByteArray probeDatagram(const QString &nonce, quint16 port)
{
    return kProbeMagic + nonce.toLatin1() + ' ' + QByteArray::number(port);
}

bool consumeProbeDatagram(const QByteArray &datagram)
{
    if (!datagram.startsWith(kProbeMagic) || datagram.size() > 80) return false;
    const QList<QByteArray> parts = datagram.mid(kProbeMagic.size()).trimmed().split(' ');
    if (parts.size() != 2 || parts.at(0).size() > 40) return true;
    QMutexLocker lock(&g_probeMutex);
    if (g_probeSeen.size() > 256) g_probeSeen.clear();
    g_probeSeen.insert(QString::fromLatin1(parts.at(0)) + QLatin1Char(':') + QString::fromLatin1(parts.at(1)));
    return true;
}

bool probeDatagramSeen(const QString &nonce, quint16 port)
{
    QMutexLocker lock(&g_probeMutex);
    return g_probeSeen.contains(nonce + QLatin1Char(':') + QString::number(port));
}

// ------------------------------------------------------------------------------------ text report
QString diagReportText(const DiagReport &r, bool hideAddresses)
{
    QStringList lines;
    lines << QStringLiteral("OctoMX connection report");
    lines << QStringLiteral("Version:   OctoMX %1").arg(r.version);
    lines << QStringLiteral("System:    %1").arg(r.os);
    lines << QStringLiteral("Generated: %1").arg(r.generated.toString(Qt::ISODate));
    lines << QStringLiteral("Last test: %1").arg(r.lastTest.isValid() ? r.lastTest.toString(Qt::ISODate)
                                                                      : QStringLiteral("not run in this session"));
    lines << QStringLiteral("Network details hidden: %1")
                 .arg(hideAddresses ? QStringLiteral("yes (addresses: this computer pc-1, ..., routers router-1, ..., other local "
                                                     "ones lan-1, ..., public ones ext-1, ...; names of the routers, adapters and "
                                                     "this computer, MAC addresses and home folders replaced)")
                                    : QStringLiteral("no"));
    lines << QString();
    lines << QStringLiteral("Summary: [%1] %2").arg(diagLevelName(r.level), r.summary);
    bool downloadsHeader = false;
    for (const DiagGroup &g : r.groups) {
        if (!g.downloadId.isEmpty() && !downloadsHeader) {
            downloadsHeader = true;
            lines << QString() << QStringLiteral("==== Downloads ====");
        }
        lines << QString();
        lines << QStringLiteral("== %1: [%2] %3").arg(g.title, diagLevelName(g.level), g.result);
        if (!g.explain.isEmpty()) lines << QStringLiteral("   %1").arg(g.explain);
        for (const DiagItem &it : g.items) {
            QString line = QStringLiteral("  [%1] %2: %3").arg(diagLevelName(it.level), -7).arg(it.check, it.result);
            if (!it.details.isEmpty()) line += QStringLiteral(" (%1)").arg(QString(it.details).replace(QLatin1Char('\n'), QStringLiteral(", ")));   // [lang-1] a list, one per line
            lines << line;
            if (!it.explain.isEmpty() && it.level != DiagLevel::Ok && it.level != DiagLevel::Off)
                lines << QStringLiteral("            %1").arg(it.explain);
        }
    }
    lines << QString();
    lines << QStringLiteral("== Recent warnings and errors (%1 lines, from %2)")
                 .arg(r.logLines.size()).arg(r.logFile.isEmpty() ? QStringLiteral("the log") : QStringLiteral("octomx.log"));
    for (const QString &l : r.logLines) lines << l;
    lines << QString();
    QString text = lines.join(QLatin1Char('\n'));
    // [res-1] built whole and hidden whole (NetworkRedactor): a line added later cannot miss it
    if (hideAddresses) text = NetworkRedactor(r.privateValues).redact(text);
    shownText(text, "connection test report");   // [iss-10] the window, Copy Report, Save Report, mxcli diag
    return text;
}

} // namespace mx
