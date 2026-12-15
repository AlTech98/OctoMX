// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: connection diagnostics ("Connection Test"): the report model shared by the core, the
// mock core, the UI and mxcli, plus the plain-text report and address masking helpers.
// [added by diag-1] Owner: coordinator. Additive changes only.
#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QHash>
#include <QtCore/QList>
#include <QtCore/QMetaType>
#include <QtCore/QPair>
#include <QtCore/QSet>

#include "mx/typed_text.h"
#include <QtCore/QString>
#include <QtCore/QStringList>

#include "mx/types.h"

namespace mx {

// Colour of a row in the Connection Test window: green = fine, yellow = works with limits,
// red = broken, white = unknown (no evidence yet), gray = switched off.
enum class DiagLevel : int { Unknown = 0, Ok, Limited, Broken, Off };
QString diagLevelName(DiagLevel l);            // "OK", "LIMITED", "BROKEN", "UNKNOWN", "OFF"
// The worse of two levels for a group (Broken > Limited > Ok > Unknown > Off).
DiagLevel diagWorse(DiagLevel a, DiagLevel b);

// One check: a row of the list.
struct DiagItem {
    QString   id;          // stable, e.g. "bt.port.tcp"
    // [lang-1] review 3: the texts carry their pieces typed (mx/typed_text.h)
    ShownText check;       // "Listen port (TCP 6881)"
    DiagLevel level = DiagLevel::Unknown;
    ShownText result;      // short: "Yes", "Mapped, external 6881", "LowID"
    ShownText details;     // evidence in a few words
    ShownText explain;     // plain words for the text box: what it means and what to do
};

// A group of checks: "General", one per network, one per active download.
struct DiagGroup {
    QString   id;          // "general", "net.BitTorrent", "dl.<transfer id>"
    QString   title;       // "General", "BitTorrent", "ubuntu-24.04.3-desktop-amd64.iso"
    Net       net = Net::Unknown;
    QString   downloadId;  // non-empty for a download group (TransferInfo::id)
    DiagLevel level = DiagLevel::Unknown;
    ShownText result;      // one line for the group row ("Reachable", "Firewalled, works") ([lang-1] typed)
    ShownText explain;
    QList<DiagItem> items;
};

// [res-1] What names this network and this computer, as the core knows it when it builds the report: with
// "Hide my IP addresses" (diag/hideAddresses) NetworkRedactor replaces these wherever they stand.
struct DiagPrivateValues {
    QStringList ownAddresses;      // this computer's addresses (every adapter, IPv6 and link-local too)
    QStringList routerAddresses;   // the default gateway and every router that answered
    QStringList routerNames;       // the routers' names, makers and models, as they tell them
    QStringList routerUrls;        // UPnP description and control addresses
    QStringList adapterNames;      // adapter names that are not plain system names (genericAdapterName())
    QStringList hostNames;         // this computer's name
};

// [fw-ui] A connected network that others cannot reach from the internet although it shares files there, as the
// Networks pages say it (DiagnosticsService::reachNotes; the words come from the Connection Test's rules,
// src/core/diag/diag_rules.h, so the report and the pages say the same).
struct ReachNote {
    Net       net = Net::Unknown;
    ShownText rowWords;    // added to the network's row ("firewalled"); empty where the row says it already (LowID)
    ShownText tip;         // what it means for others getting your files, and what to do
    ShownText clause;      // a few words for a list ("Kad not at all (no buddy yet)")
};

struct DiagReport {
    QDateTime generated;
    QString   version;     // MX_VERSION_STRING
    QString   os;          // QSysInfo::prettyProductName() + kernel / wine note
    DiagLevel level = DiagLevel::Unknown;
    ShownText summary;     // [lang-1] review 3: typed; "Everything works", "Works, but you cannot be reached from the internet ..."
    QList<DiagGroup> groups;
    QStringList logLines;  // the last warnings / errors of the text log (at most 200)
    QString   logFile;     // <profile>/logs/octomx.log
    // the active test ("Test Now")
    bool      testRunning = false;
    int       testPercent = 0;
    QString   testStep;
    QDateTime lastTest;    // invalid = never run in this session
    DiagPrivateValues privateValues;   // [res-1] for NetworkRedactor
};

// Masks public IP addresses in text consistently (the first public address becomes "ext-1", the
// next different one "ext-2", ...). Private, loopback, link-local and carrier-grade NAT
// (100.64.0.0/10) addresses are kept: they identify nobody and are needed to give advice.
class AddressMasker {
public:
    QString mask(const QString &text);
    int count() const { return int(m_map.size()); }
private:
    QHash<QString, QString> m_map;
};

enum class AddressKind : int { Invalid = 0, Loopback, Private, LinkLocal, CarrierNat, Public };
// Classify an IPv4 / IPv6 address text (ports and brackets allowed: "1.2.3.4:5", "[::1]:6").
AddressKind classifyAddress(const QString &address);
bool isPublicAddress(const QString &address);

// [res-1] "Hide my IP addresses": the one rule for the Connection Test window, Copy Report and Save Report, applied
// to the whole text (so a line added later cannot miss it). Replaced, the same value by the same placeholder:
//   every IPv4 / IPv6 address but loopback, unspecified, multicast and broadcast ones: this computer's pc-1, pc-2 ...,
//   a router's or the gateway's router-1 ..., any other public one ext-1 ..., any other one lan-1 ...;
//   MAC addresses mac-1 ...; the known names (DiagPrivateValues; this computer's name and addresses are always
//   known): router-name-1 ..., router-url-1 ..., adapter-1 ..., host-1 ...;
//   a home folder in a path (/home/x, /Users/x, C:\Users\x and the own one wherever it is): ~
class NetworkRedactor {
public:
    explicit NetworkRedactor(const DiagPrivateValues &known = {});
    QString redact(const QString &text);

private:
    QString placeholder(const QString &kind, const QString &value);
    QList<QPair<QString, QString>> m_known;   // value, kind; longest first
    QSet<QString> m_own, m_routers;           // QHostAddress::toString() forms
    QStringList m_homes;                      // the own home folder, both kinds of slash
    QHash<QString, QString> m_given;          // kind + value -> placeholder
    QHash<QString, int> m_counts;             // kind -> numbers given
};
// [res-1] a name the system gives an adapter by itself ("Ethernet 2", "Wi-Fi", "eth0", "wlp3s0", "en0", "wg0",
// "vEthernet (WSL)"): kept by NetworkRedactor; any other (a name the user gave it) is replaced
bool genericAdapterName(const QString &name);

// The self-contained plain-text report (Copy Report / Save Report / mxcli diag); hideAddresses: NetworkRedactor.
QString diagReportText(const DiagReport &r, bool hideAddresses);
// The group / item a UI should select for a download ("Why Is This Slow?").
QString diagGroupIdForDownload(const QString &transferId);

// Overlay "probe my ports", UDP part: an OctoMX helper sends probeDatagram(nonce, port) to one of
// our UDP ports. A plugin that owns a UDP socket hands every datagram it receives to
// consumeProbeDatagram() first (true = it was a probe, drop it); the requester then asks
// probeDatagramSeen(). Thread-safe.
QByteArray probeDatagram(const QString &nonce, quint16 port);
bool consumeProbeDatagram(const QByteArray &datagram);
bool probeDatagramSeen(const QString &nonce, quint16 port);

} // namespace mx

Q_DECLARE_METATYPE(mx::DiagReport)
