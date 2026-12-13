// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// [lang-1] review 3: every formatter of the lower layers whose output goes into an n place of a text (a number,
// a size, a rate, a count with its unit). The interface translates such a value only when it has exactly the
// form these write (src/ui/kit/core_text.cpp valueForm()); tests/ui/tst_lang_values.cpp puts every one of them,
// over its whole range, through every n place of the catalog in every shipped language and number format, so a
// formatter that starts writing another form fails there and not on the screen. A new formatter of a lower
// layer that writes into an n place is added here and to that test.
#include <QtCore/QString>
#include <QtCore/QtGlobal>

namespace mx::engine {
QString valueFormatBytes(qint64 n);      // download.cpp humanBytes: "512 bytes", "12 KB", "4.2 MB", "1.25 GB"
QString valueFormatRate(qint64 bps);     // download.cpp rateText: "12 KB/s", "1.5 MB/s"
} // namespace mx::engine
namespace mx::stream {
QString valueFormatBytes(qint64 n);      // stream_service.cpp humanBytes: "12 KB", "4.2 MB", "1.25 GB"
} // namespace mx::stream
namespace mx::hygiene {
QString valueFormatMib(qint64 bytes);    // search_hygiene.cpp mib: "12.3 MiB", "700 MiB"
} // namespace mx::hygiene
namespace mx::diag {
QString valueFormatKbs(qint64 bps);      // diag_rules.cpp kbs: "4.5", "120"
} // namespace mx::diag
namespace mx {
QString valueFormatLibrarySize(qint64 bytes);   // library.cpp humanSize: "512 bytes", "1.2 MB"
} // namespace mx
namespace mx::ovl {
QString valueFormatShortCount(qint64 n);  // rats_search_plugin.cpp shortCount: "950", "12k", "1.2M"
QString humanSize(qint64 bytes);          // ovl_util.h: "512 B", "1.2 MB"
} // namespace mx::ovl
namespace mx::ed2k {
QString formatBytes(qint64 b);            // ed2k_util.h: "512 B", "1.5 KiB", "12.3 MiB", "1.25 GiB"
} // namespace mx::ed2k
namespace mx::slsk {
QString speedText(quint32 bytesPerSec);   // slsk_proto.h: "850 KB/s", "1.5 MB/s", "12 MB/s"
} // namespace mx::slsk
