// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/free_space.h"

#include <QtCore/QFileInfo>

#include <filesystem>
#include <thread>

namespace mx::ui {

static qint64 freeBytes(std::filesystem::path p)
{
    for (;;) {
        std::error_code ec;
        const std::filesystem::space_info si = std::filesystem::space(p, ec);
        if (!ec)
            return qint64(si.available);
        const std::filesystem::path up = p.parent_path();
        if (up.empty() || up == p)
            return -1;
        p = up;
    }
}

qint64 freeBytesOf(const QString &folder)
{
    // [lang-1] pictures that can be compared from run to run (the fit detector): MX_FREE_SPACE_BYTES=<n>
    static const qint64 fixed = qEnvironmentVariableIsSet("MX_FREE_SPACE_BYTES") ? qEnvironmentVariable("MX_FREE_SPACE_BYTES").toLongLong() : -2;
    if (fixed >= -1)
        return fixed;
    return folder.isEmpty() ? -1 : freeBytes(QFileInfo(folder).filesystemAbsoluteFilePath());
}

void FreeSpace::read(const QString &folder)
{
    if (folder != m_folder) {
        m_folder = folder;
        m_bytes = -1;
        m_last.reset();   // the answer for the old folder is not wanted any more
    }
    if (folder.isEmpty() || isReading())
        return;
    bytes();   // keep the last answer until the next one is here
    m_last = std::make_shared<Reading>();
    // no Qt in the thread: it may still wait for a drive when the program ends
    std::thread([reading = m_last, path = QFileInfo(folder).filesystemAbsoluteFilePath()] {
        reading->bytes = freeBytes(path);
        reading->busy = false;
    }).detach();
}

qint64 FreeSpace::bytes() const
{
    if (m_last && !m_last->busy)
        m_bytes = m_last->bytes;
    return m_bytes;
}

} // namespace mx::ui
