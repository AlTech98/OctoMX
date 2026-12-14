// SPDX-License-Identifier: GPL-3.0-or-later
// Parsing / formatting of magnet:, ed2k:// and ed3k:file links.
#pragma once

#include "mx/types.h"

#include <QtCore/QList>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVariantMap>

namespace mx::hash {

struct ParsedLink {
    enum Kind { Invalid = 0, Magnet, Ed2k, Ed3k };   // [ed3k-1] Ed3k
    Kind kind = Invalid;
    mx::FileHashes hashes;            // btih (hex or base32), ed2k, sha1, tth, aich, md5 (bitprint -> sha1+tth)
    QString name;                     // dn / ed2k name (percent-decoded)
    qint64 size = -1;                 // xl / ed2k size
    QStringList trackers;             // tr
    QStringList webSeeds;             // ws (and ed2k "s=" web sources)
    QStringList acceptableSources;    // as
    QStringList exactSources;         // xs (as given)
    QList<int> selectOnly;            // so=0,2,4-6 expanded
    QStringList sources;              // ed2k |sources,ip:port,...| ; magnet x.pe peers
    QStringList ed2kHashsetParts;     // ed2k p=hash:hash:... (hex part hashes)
    QVariantMap extras;               // anything else (unknown params, kt=, btmh, x.* ...)
    QString error;                    // when Invalid
    bool isValid() const { return kind != Invalid; }
};

ParsedLink parseMagnet(const QString &uri);
// ed2k://|file|name|size|md4hex|[h=AICHBASE32|][p=hash:hash..|][s=url|]/[|sources,ip:port,...|/]
// ("%7C" instead of '|' accepted). Server links (ed2k://|server|ip|port|/) are Invalid here.
ParsedLink parseEd2kLink(const QString &uri);
// [ed3k-1] ed3k:file?b3=<root, base32>&sz=<size>[&dn=][&ed2k=][&ws=][&wh=][&hl=], strictly as ed3k
// Protocol.md 13.2 says (every rule there makes a link invalid). ws go to webSeeds, wh and hl to extras.
ParsedLink parseEd3kLink(const QString &uri);
QString formatEd3kLink(const QString &name, qint64 size, const mx::FileHashes &h);   // empty without root and size
bool isFileLink(const QString &s);              // [ed3k-1] magnet:, ed2k:// or ed3k:file (any case of the scheme)
ParsedLink parseLink(const QString &uri);       // dispatches on scheme; Invalid otherwise
// xt for every hash kind known but BLAKE3 (its link is formatEd3kLink), dn, xl, tr, ws, as, xs, so
QString formatMagnet(const ParsedLink &l);
QString formatEd2kLink(const QString &name, qint64 size, const mx::FileHashes &h); // |h=AICH| when known

} // namespace mx::hash
