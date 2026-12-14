// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: links for the clipboard ("Copy Magnet Link", "Copy ed2k Link"). [ui-e]
#pragma once

#include <QtCore/QString>

#include "mx/types.h"

namespace mx::ui {

// "ed2k://|file|<name>|<size>|<ed2k hash hex>|/" (empty without an eD2k hash or size)
QString ed2kLink(const QString &name, qint64 size, const mx::FileHashes &h);
// "magnet:?xt=..." (empty without a hash a magnet carries; a BLAKE3 root goes in the ed3k link)
QString magnetLink(const QString &name, qint64 size, const mx::FileHashes &h);
// a magnet link a search result carries itself (BitTorrent sources), else magnetLink()
QString magnetLinkOf(const mx::SearchHit &h);
// [ed3k-1] "ed3k:file?b3=..&sz=.." (empty without a BLAKE3 root or size)
QString ed3kLink(const QString &name, qint64 size, const mx::FileHashes &h);
QString ed3kLinkOf(const mx::SearchHit &h);

} // namespace mx::ui
