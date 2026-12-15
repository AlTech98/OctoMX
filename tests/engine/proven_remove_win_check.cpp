// SPDX-License-Identifier: GPL-3.0-or-later
// [after2] The Windows half of removeIfProven() (src/core/engine/proven_remove_win.cpp), checked on its own: a small
// program (ctest proven_remove_win_check in the Windows build). By hand with llvm-mingw and the Windows Qt:
//
//   moc tests/engine/proven_remove_win_check.cpp -o proven_remove_win_check.moc
//   x86_64-w64-mingw32-clang++ -std=c++17 -municode -DUNICODE -D_UNICODE -I src -I . -I $QT_WIN_DIR/include
//       -I $QT_WIN_DIR/include/QtCore -I $QT_WIN_DIR/include/QtTest tests/engine/proven_remove_win_check.cpp
//       src/core/engine/proven_remove_win.cpp -L $QT_WIN_DIR/lib -lQt6Test -lQt6Core -o proven_remove_win_check.exe
//
// Every file that stays keeps its bytes (each row compares them after the call).
#include <QtCore/QtGlobal>

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

#include "core/engine/proven_remove.h"

#include <windows.h>

#include <vector>

using mx::engine::ProvenCheck;
using mx::engine::ProvenReader;
using mx::engine::ProvenRemoveResult;
using mx::engine::removeIfProven;

namespace {

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(bytes) == bytes.size() && f.flush();
}

QByteArray readAll(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<cannot read>");
}

// The check a caller would make: the whole content read through the reader equals what libtorrent wrote
ProvenCheck contentIs(const QByteArray &expected, bool *called = nullptr)
{
    return [expected, called](const ProvenReader &read, qint64 size) {
        if (called) *called = true;
        if (size != expected.size()) return false;
        QByteArray got(int(size), '\0');
        return size == 0 || (read(0, got.data(), size) && got == expected);
    };
}

ProvenCheck always(bool yes) { return [yes](const ProvenReader &, qint64) { return yes; }; }

std::wstring w(const QString &p) { return QDir::toNativeSeparators(p).toStdWString(); }

QByteArray sample(int n)
{
    QByteArray b(n, '\0');
    for (int i = 0; i < n; ++i) b[i] = char((i * 131 + 7) & 0xff);
    return b;
}

}   // namespace

class ProvenRemoveWinCheck : public QObject
{
    Q_OBJECT
    QTemporaryDir m_tmp;
    QString m_root;

private slots:
    void init()
    {
        QVERIFY(m_tmp.isValid());
        m_root = m_tmp.path() + QLatin1String("/save ") + QString::number(QRandomGenerator::global()->generate());
        QVERIFY(QDir().mkpath(m_root));
    }

    void zeroByteGoes()
    {
        const QString p = m_root + QLatin1String("/empty.bin");
        QVERIFY(writeFile(p, QByteArray()));
        bool called = false;
        const ProvenRemoveResult r = removeIfProven(m_root, p, contentIs(QByteArray(), &called));
        qInfo("0 bytes: %s", qPrintable(r.why));
        QVERIFY(called);
        QVERIFY2(r.removed, qPrintable(r.why));
        QVERIFY(!QFile::exists(p));
    }

    void contentGoesOnlyWhenYes()
    {
        const QString p = m_root + QLatin1String("/fragment.bin");
        const QByteArray bytes = sample(3 * 65536 + 17);
        QVERIFY(writeFile(p, bytes));
        ProvenRemoveResult r = removeIfProven(m_root, p, contentIs(sample(100)));   // the check says no
        qInfo("the check says no: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(p), bytes);
        r = removeIfProven(m_root, p, always(false));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(p), bytes);
        r = removeIfProven(m_root, p, contentIs(bytes));   // the check reads it all and says yes
        qInfo("the check says yes: %s", qPrintable(r.why));
        QVERIFY2(r.removed, qPrintable(r.why));
        QVERIFY(!QFile::exists(p));
    }

    void shortReadStays()
    {
        const QString p = m_root + QLatin1String("/short.bin");
        const QByteArray bytes = sample(1000);
        QVERIFY(writeFile(p, bytes));
        bool readOk = true, beyond = true, negative = true;
        const ProvenRemoveResult r = removeIfProven(m_root, p, [&](const ProvenReader &read, qint64 size) {
            QByteArray buf(int(size) + 10, '\0');
            readOk = read(0, buf.data(), size);
            beyond = read(0, buf.data(), size + 10);   // 10 bytes past the end: a short read
            negative = read(-1, buf.data(), 1);
            return !beyond;   // a caller that ignores the reader's answer would say yes here
        });
        QVERIFY(readOk);
        QVERIFY(!beyond);
        QVERIFY(!negative);
        // the check said yes (the file is still the same): removed; the point is the reader's false above
        QVERIFY2(r.removed, qPrintable(r.why));
    }

    void openElsewhereStays()
    {
        const QString p = m_root + QLatin1String("/open.bin");
        const QByteArray bytes = sample(4096);
        QVERIFY(writeFile(p, bytes));
        {   // open with every share flag, as a program that lets others read, write and delete
            HANDLE other = CreateFileW(w(p).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            QVERIFY(other != INVALID_HANDLE_VALUE);
            bool called = false;
            const ProvenRemoveResult r = removeIfProven(m_root, p, contentIs(bytes, &called));
            CloseHandle(other);
            qInfo("open elsewhere (all sharing): %s", qPrintable(r.why));
            QVERIFY(!r.removed);
            QVERIFY(!called);
        }
        {   // Qt's own open
            QFile f(p);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const ProvenRemoveResult r = removeIfProven(m_root, p, contentIs(bytes));
            qInfo("open elsewhere (QFile): %s", qPrintable(r.why));
            QVERIFY(!r.removed);
        }
        QCOMPARE(readAll(p), bytes);
    }

    // Nobody can change the file while it is held (share mode 0): a write, a rename and a delete from elsewhere
    // during the check all fail, and a file whose content differs from what the check expects stays
    void changedStays()
    {
        const QString p = m_root + QLatin1String("/changed.bin");
        const QByteArray bytes = sample(8192);
        QVERIFY(writeFile(p, bytes));
        bool writeRefused = false, renameRefused = false, deleteRefused = false;
        const ProvenRemoveResult r = removeIfProven(m_root, p, [&](const ProvenReader &read, qint64 size) {
            HANDLE wr = CreateFileW(w(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            writeRefused = wr == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
            if (wr != INVALID_HANDLE_VALUE) {
                DWORD n = 0;
                WriteFile(wr, "XXXX", 4, &n, nullptr);
                CloseHandle(wr);
            }
            renameRefused = !MoveFileExW(w(p).c_str(), w(p + QLatin1String(".moved")).c_str(), 0);
            deleteRefused = !DeleteFileW(w(p).c_str());
            QByteArray got(int(size), '\0');
            return read(0, got.data(), size) && got == bytes;
        });
        qInfo("during the check: write refused %d, rename refused %d, delete refused %d; %s", writeRefused, renameRefused,
              deleteRefused, qPrintable(r.why));
        QVERIFY(writeRefused && renameRefused && deleteRefused);
        QVERIFY2(r.removed, qPrintable(r.why));   // unchanged, so the yes stands
        QVERIFY(!QFile::exists(p + QLatin1String(".moved")));

        // changed before the call: the content is not what the check expects
        QVERIFY(writeFile(p, bytes));
        QByteArray changed = bytes;
        changed[100] = char(changed[100] ^ 0x5a);
        QVERIFY(writeFile(p, changed));
        const ProvenRemoveResult r2 = removeIfProven(m_root, p, contentIs(bytes));
        QVERIFY(!r2.removed);
        QCOMPARE(readAll(p), changed);
    }

    // "name:stream" names a data stream: refused, the file and its stream untouched
    void colonStays()
    {
        const QString p = m_root + QLatin1String("/host.bin");
        QVERIFY(writeFile(p, QByteArray()));
        const ProvenRemoveResult r = removeIfProven(m_root, p + QLatin1String(":meta"), always(true));
        qInfo("a colon: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        QVERIFY(QFile::exists(p));
    }

    // A named data stream is someone else's data: the file stays with it, whatever the check says
    void namedStreamStays()
    {
        const QString p = m_root + QLatin1String("/with stream.bin");
        const QByteArray bytes = sample(300);
        QVERIFY(writeFile(p, bytes));
        HANDLE s = CreateFileW(w(p + QLatin1String(":Zone.Identifier")).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (s == INVALID_HANDLE_VALUE)
            QSKIP(qPrintable(QStringLiteral("a named stream cannot be made here (error %1): not proven").arg(GetLastError())));
        DWORD n = 0;
        const bool wrote = WriteFile(s, "[ZoneTransfer]\r\nZoneId=3\r\n", 26, &n, nullptr);
        CloseHandle(s);
        QVERIFY(wrote && n == 26);
        {   // only a stream the file itself lists proves anything (wine takes the name and makes no stream)
            HANDLE h = CreateFileW(w(p).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            QVERIFY(h != INVALID_HANDLE_VALUE);
            std::vector<unsigned char> buf(65536);
            const bool listed = GetFileInformationByHandleEx(h, FileStreamInfo, buf.data(), DWORD(buf.size()));
            CloseHandle(h);
            bool named = false;
            for (size_t at = 0; listed;) {
                const auto *e = reinterpret_cast<const FILE_STREAM_INFO *>(buf.data() + at);
                if (QString::fromWCharArray(e->StreamName, int(e->StreamNameLength / sizeof(wchar_t))) != QLatin1String("::$DATA")) named = true;
                if (!e->NextEntryOffset) break;
                at += e->NextEntryOffset;
            }
            if (!named) {
                DeleteFileW(w(p + QLatin1String(":Zone.Identifier")).c_str());
                QSKIP("the file lists no named stream after one was written (wine): named streams not proven");
            }
        }
        const ProvenRemoveResult r = removeIfProven(m_root, p, contentIs(bytes));
        qInfo("a named stream: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(p), bytes);
        QFile stream(p + QLatin1String(":Zone.Identifier"));
        QVERIFY(stream.open(QIODevice::ReadOnly));
        QCOMPARE(stream.readAll().size(), 26);
    }

    void folderStays()
    {
        const QString d = m_root + QLatin1String("/a folder");
        QVERIFY(QDir().mkpath(d));
        QVERIFY(writeFile(d + QLatin1String("/inside.bin"), sample(10)));
        const ProvenRemoveResult r = removeIfProven(m_root, d, always(true));
        qInfo("a folder: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        QVERIFY(QFileInfo(d).isDir());
        QCOMPARE(readAll(d + QLatin1String("/inside.bin")), sample(10));
    }

    void readOnlyStays()
    {
        const QString p = m_root + QLatin1String("/readonly.bin");
        QVERIFY(writeFile(p, QByteArray()));
        QVERIFY(SetFileAttributesW(w(p).c_str(), FILE_ATTRIBUTE_READONLY));
        const ProvenRemoveResult r = removeIfProven(m_root, p, always(true));
        qInfo("read-only: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        QVERIFY(QFile::exists(p));
        SetFileAttributesW(w(p).c_str(), FILE_ATTRIBUTE_NORMAL);
    }

    void hardLinkStays()
    {
        const QString p = m_root + QLatin1String("/linked.bin");
        const QString other = m_tmp.path() + QLatin1String("/elsewhere.bin");
        const QByteArray bytes = sample(5000);
        QVERIFY(writeFile(p, bytes));
        if (!CreateHardLinkW(w(other).c_str(), w(p).c_str(), nullptr))
            QSKIP(qPrintable(QStringLiteral("CreateHardLinkW failed (error %1): hard links not proven").arg(GetLastError())));
        const ProvenRemoveResult r = removeIfProven(m_root, p, contentIs(bytes));
        qInfo("a hard link: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(p), bytes);
        QCOMPARE(readAll(other), bytes);
    }

    void outsideStays()
    {
        const QString outside = m_tmp.path() + QLatin1String("/outside.bin");
        QVERIFY(writeFile(outside, sample(10)));
        ProvenRemoveResult r = removeIfProven(m_root, m_root + QLatin1String("/../outside.bin"), always(true));
        qInfo("outside by ..: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        r = removeIfProven(m_root, outside, always(true));
        QVERIFY(!r.removed);
        r = removeIfProven(m_root, m_root, always(true));
        QVERIFY(!r.removed);
        r = removeIfProven(QStringLiteral("relative"), QStringLiteral("relative/x"), always(true));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(outside), sample(10));
    }

    // A folder on the way that is a symbolic link (to a folder outside), and a file that is a symbolic link. Only a
    // link that works (the victim is reachable through it) proves anything: otherwise the row is skipped
    void linkOnTheWayStays()
    {
        const QString name = QLatin1String("link target ") + QString::number(QRandomGenerator::global()->generate());
        const QString target = m_tmp.path() + QLatin1Char('/') + name;
        QVERIFY(QDir().mkpath(target));
        const QByteArray bytes = sample(777);
        QVERIFY(writeFile(target + QLatin1String("/victim.bin"), bytes));
        const QString linkDir = m_root + QLatin1String("/via link");
        const DWORD unprivileged = 0x2;   // SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
        bool works = false;
        for (const QString &to : {target, QLatin1String("../") + name}) {
            RemoveDirectoryW(w(linkDir).c_str());
            if (!CreateSymbolicLinkW(w(linkDir).c_str(), w(to).c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY | unprivileged)) continue;
            if (readAll(linkDir + QLatin1String("/victim.bin")) == bytes) { works = true; break; }
        }
        if (!works) {
            RemoveDirectoryW(w(linkDir).c_str());
            QSKIP("no working folder link could be made here: a link on the way not proven");
        }
        qInfo("the folder link's attributes: 0x%lx", static_cast<unsigned long>(GetFileAttributesW(w(linkDir).c_str())));
        const ProvenRemoveResult r = removeIfProven(m_root, linkDir + QLatin1String("/victim.bin"), contentIs(bytes));
        qInfo("a folder link on the way: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(target + QLatin1String("/victim.bin")), bytes);

        const QString linkFile = m_root + QLatin1String("/file link.bin");
        bool fileWorks = false;
        for (const QString &to : {target + QLatin1String("/victim.bin"), QLatin1String("../") + name + QLatin1String("/victim.bin")}) {
            DeleteFileW(w(linkFile).c_str());
            if (!CreateSymbolicLinkW(w(linkFile).c_str(), w(to).c_str(), unprivileged)) continue;
            if (readAll(linkFile) == bytes) { fileWorks = true; break; }
        }
        if (!fileWorks) QSKIP("no working file link could be made here: a file link not proven");
        const ProvenRemoveResult r2 = removeIfProven(m_root, linkFile, contentIs(bytes));
        qInfo("a file link: %s", qPrintable(r2.why));
        QVERIFY(!r2.removed);
        QCOMPARE(readAll(target + QLatin1String("/victim.bin")), bytes);
    }

    // A folder on the way that the system resolves elsewhere without calling it a reparse point (under wine: a Unix
    // symbolic link made beforehand, MX_PROVEN_UNIX_LINK=<save folder> holding "outside link/victim.bin"). Only the
    // comparison of the resolved paths can catch it.
    void resolvedElsewhereStays()
    {
        const QString root = qEnvironmentVariable("MX_PROVEN_UNIX_LINK");
        if (root.isEmpty()) QSKIP("MX_PROVEN_UNIX_LINK not set: a folder resolved elsewhere not proven");
        const QString victim = root + QLatin1String("/outside link/victim.bin");
        const QByteArray before = readAll(victim);
        QVERIFY(before.size() > 0 && before != QByteArray("<cannot read>"));
        qInfo("the link's attributes: 0x%lx", static_cast<unsigned long>(GetFileAttributesW(w(root + QLatin1String("/outside link")).c_str())));
        const ProvenRemoveResult r = removeIfProven(root, victim, contentIs(before));
        qInfo("a folder resolved elsewhere: %s", qPrintable(r.why));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(victim), before);
    }

    void namesNotAscii()
    {
        const QString d = m_root + QString::fromUtf8("/Überlänge ñandú файл 文件夹");
        QVERIFY(QDir().mkpath(d));
        const QString empty = d + QString::fromUtf8("/leer ø 空.bin");
        const QString kept = d + QString::fromUtf8("/behalten Ω.bin");
        const QString gone = d + QString::fromUtf8("/weg ä.bin");
        QVERIFY(writeFile(empty, QByteArray()));
        QVERIFY(writeFile(kept, sample(1234)));
        QVERIFY(writeFile(gone, sample(4321)));
        ProvenRemoveResult r = removeIfProven(m_root, empty, contentIs(QByteArray()));
        QVERIFY2(r.removed, qPrintable(r.why));
        QVERIFY(!QFile::exists(empty));
        r = removeIfProven(m_root, kept, contentIs(sample(99)));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(kept), sample(1234));
        r = removeIfProven(m_root, gone, contentIs(sample(4321)));
        QVERIFY2(r.removed, qPrintable(r.why));
        QVERIFY(!QFile::exists(gone));
        // the save folder named with other case and backslashes
        const QString again = d + QString::fromUtf8("/nochmal.bin");
        QVERIFY(writeFile(again, QByteArray()));
        r = removeIfProven(QDir::toNativeSeparators(m_root).toUpper(), QDir::toNativeSeparators(again), always(true));
        QVERIFY2(r.removed, qPrintable(r.why));
    }

    // A path well over 260 characters. Under wine GetFinalPathNameByHandleW fails there (error 234, any buffer), so
    // the file stays (checked, bytes the same) and the row is skipped: long paths proven on Windows only
    void longPath()
    {
        QString d = m_root;
        const QString part = QString::fromUtf8("länger ") + QString(40, QLatin1Char('x'));
        while (d.size() < 400) d += QLatin1Char('/') + part;
        QVERIFY(QDir().mkpath(d));
        const QString kept = d + QLatin1String("/kept.bin");
        const QString gone = d + QLatin1String("/gone.bin");
        QVERIFY(writeFile(kept, sample(1234)));
        QVERIFY(writeFile(gone, sample(4321)));
        qInfo("path length %d", int(gone.size()));
        QVERIFY(gone.size() > 260);
        ProvenRemoveResult r = removeIfProven(m_root, kept, contentIs(sample(99)));
        QVERIFY(!r.removed);
        QCOMPARE(readAll(kept), sample(1234));
        r = removeIfProven(m_root, gone, contentIs(sample(4321)));
        qInfo("long path, the check says yes: %s", qPrintable(r.why));
        const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
        if (wine && !r.removed && r.why.contains(QLatin1String("error 234"))) {
            QCOMPARE(readAll(gone), sample(4321));
            QSKIP("wine: GetFinalPathNameByHandleW fails above 260 characters; the file stayed, unchanged. Not proven here");
        }
        QVERIFY2(r.removed, qPrintable(r.why));
        QVERIFY(!QFile::exists(gone));
    }
};

QTEST_GUILESS_MAIN(ProvenRemoveWinCheck)
#include "proven_remove_win_check.moc"
