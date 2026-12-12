// SPDX-License-Identifier: GPL-3.0-or-later
// [crash-1] The crash file of programs that really crash (crash_victim), and the real program: killed
// by SIGSEGV, the next start shows the notice with the report (Linux and macOS).
#include <QtTest/QtTest>

#include "mx/crash_handler.h"
#include "mx/problem_report.h"

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <csignal>
#include <sys/resource.h>
#endif

class TstCrash : public QObject {
    Q_OBJECT
private slots:
    void crash_data();
    void crash();
    void cleanEndLeavesNothing();
    void realProgram();
    void scriptBesideTheOwner();   // [iss-11] L-b edge

private:
    QTemporaryDir m_dir;
    static QString victim()
    {
#ifdef Q_OS_WIN
        return QCoreApplication::applicationDirPath() + QStringLiteral("/crash_victim.exe");   // also when the tests were packaged
#else
        return QStringLiteral(MX_CRASH_VICTIM);
#endif
    }
    static QString read(const QString &path)
    {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    }
};

void TstCrash::crash_data()
{
    QTest::addColumn<int>("signal");
    QTest::addColumn<QString>("reason");             // Linux and macOS; Windows below
    QTest::addColumn<QString>("windowsReason");
    QTest::addColumn<bool>("inStack");               // the crashing function must be in the stack
    QTest::newRow("null") << 11 << "SIGSEGV" << "access violation 0xc0000005, address 0x0" << true;
    QTest::newRow("thread") << 11 << "SIGSEGV" << "access violation" << true;
    QTest::newRow("both") << 11 << "SIGSEGV" << "access violation" << true;
    QTest::newRow("call") << 11 << "SIGSEGV" << "access violation" << true;
    QTest::newRow("overflow") << 11 << "SIG" << "stack overflow" << true;
    QTest::newRow("thread-overflow") << 11 << "SIG" << "stack overflow" << true;   // [iss-11] #37
    QTest::newRow("abort") << 6 << "SIGABRT" << "abort" << true;
    QTest::newRow("throw") << 6 << "SIGABRT" << "abort" << true;
    QTest::newRow("fatal") << 6 << "SIGABRT" << "" << true;
#ifndef Q_OS_WIN
    QTest::newRow("sent") << 11 << "SIGSEGV" << "" << false;
    QTest::newRow("no-files") << 11 << "SIGSEGV" << "" << true;   // [iss-11] #37
#endif
}

void TstCrash::crash()
{
    QFETCH(int, signal);
    QFETCH(QString, reason);
    QFETCH(QString, windowsReason);
    QFETCH(bool, inStack);
    const QString how = QString::fromLatin1(QTest::currentDataTag());
    const QString dir = m_dir.filePath(how);
    QVERIFY(QDir().mkpath(dir));
    QElapsedTimer clock;
    clock.start();
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(victim(), {dir, how});
    QVERIFY(p.waitForStarted(20000));
    QVERIFY2(p.waitForFinished(60000), "the crashed program hangs");
    qInfo("%s: %lld ms, exit status %d, code %x", qPrintable(how), clock.elapsed(), int(p.exitStatus()), unsigned(p.exitCode()));
#ifdef Q_OS_WIN
    if (how.endsWith(QLatin1String("overflow")) && GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
        if (how == QLatin1String("overflow")) QVERIFY(p.exitCode() != 0);   // a worker thread's: wine ends that thread only
        QSKIP("the program ended; no crash file: wine ends the thread after a stack overflow, no program's handler is called");
    }
#endif

    const QStringList where = read(dir + "/where.txt").trimmed().split(' ');
    QCOMPARE(where.value(1), QString("installed"));
    const QString text = read(dir + "/crash-new.txt");
#ifdef Q_OS_WIN
    Q_UNUSED(signal) Q_UNUSED(reason)
    if (how != QLatin1String("abort") && how != QLatin1String("throw")) QVERIFY(p.exitCode() != 0);
    const QString want = how == QLatin1String("fatal") ? QStringLiteral("qFatal") : windowsReason;
#else
    // as without a handler: ended by the same signal
    QCOMPARE(p.exitStatus(), QProcess::CrashExit);
    if (!how.endsWith(QLatin1String("overflow"))) QCOMPARE(p.exitCode(), signal);   // macOS: SIGBUS or SIGSEGV
    Q_UNUSED(windowsReason)
    const QString want = reason;
#endif
    QVERIFY2(text.startsWith("OctoMX crash file 1\n"), qPrintable(text));
    QVERIFY2(text.endsWith("end\n"), qPrintable(text));
    QCOMPARE(text.count("OctoMX crash file"), 1);
    QVERIFY2(QRegularExpression("^reason: .*(" + want + ")", QRegularExpression::MultilineOption).match(text).hasMatch(), qPrintable(text));
    QCOMPARE(text.contains("thread: other"), how == QLatin1String("thread") || how == QLatin1String("both") || how == QLatin1String("thread-overflow"));
    QVERIFY2(!text.contains("personal") && !text.contains(m_dir.path()) && !text.contains('/'), qPrintable(text));
    if (how == QLatin1String("throw")) QVERIFY2(text.contains("exception type: ") && text.contains("runtime_error"), qPrintable(text));
    // the report keeps every line of it
    QCOMPARE(mx::report::crashText(text), text);
    const QDateTime when = mx::crash::crashTime(text);
    QVERIFY(qAbs(when.secsTo(QDateTime::currentDateTime())) < 120);
    QVERIFY2(text.contains(when.toUTC().toString("'time: 'yyyy-MM-dd HH:mm:ss' UTC'")), qPrintable(text));

    if (inStack) {
        const qulonglong start = where.value(0).toULongLong(nullptr, 16);
        bool found = false;
        static const QRegularExpression frame("^[ \\d]\\d[ ~] octomx \\+0x([0-9a-f]+)$", QRegularExpression::MultilineOption);
        for (auto it = frame.globalMatch(text); it.hasNext();) {
            const qulonglong a = it.next().captured(1).toULongLong(nullptr, 16);
            found = found || (a >= start && a <= start + 300);
        }
        QVERIFY2(found, qPrintable("function at " + where.value(0) + "\n" + text));
    }

    // the next start finds it, the one after that does not
    QProcess next;
    next.start(victim(), {dir, "none"});
    QVERIFY(next.waitForFinished(30000));
    QVERIFY(read(dir + "/where.txt").contains("crashed-before"));
    QCOMPARE(read(mx::crash::crashFile(dir)), text);
    next.start(victim(), {dir, "none"});
    QVERIFY(next.waitForFinished(30000));
    QVERIFY(read(dir + "/where.txt").contains("fine-before"));
}

void TstCrash::cleanEndLeavesNothing()
{
    const QString dir = m_dir.filePath("clean");
    QVERIFY(QDir().mkpath(dir));
    QProcess p;
    p.start(victim(), {dir, "none"});
    QVERIFY(p.waitForFinished(30000));
    QCOMPARE(p.exitCode(), 0);
    QCOMPARE(QDir(dir).entryList(QDir::Files), QStringList{"where.txt"});
}

void TstCrash::realProgram()
{
#if defined(Q_OS_WIN) || !defined(MX_OCTOMX_EXE)
    QSKIP("signals: Linux and macOS, with the program built");
#else
    const rlimit noCore = {1, 1};
    setrlimit(RLIMIT_CORE, &noCore);
    const QString profile = m_dir.filePath("app");
    QVERIFY(QDir().mkpath(profile));
    auto write = [](const QString &path, const QByteArray &b) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(b) == b.size();
    };
    QVERIFY(write(profile + "/settings.json",
                  R"({ "bt/enabled": false, "ed2k/enabled": false, "kad/enabled": false, "gnutella/enabled": false, "http/enabled": false,
  "overlay/enabled": false, "web/enabled": false, "rats/enabled": false, "connection/upnp": false, "connection/natpmp": false,
  "api/token": "hidden-token-123", "identity/screenName": "PrivateName77", "internal/wizardDone": true, "internal/termsAccepted": 1 })"));
    QVERIFY(write(profile + "/wait.script", "wait 600000\n"));
    const QString shots = qEnvironmentVariable("MX_CRASH_SHOTS", profile);
    QVERIFY(write(profile + "/report.script", "wait 700\nshot " + shots.toUtf8() + "/notice.png\nclick uncleanStopReport\nwait 300\nclick reportLog\nwait 200\n"
                  "shot " + shots.toUtf8() + "/report.png\nclick reportGitHub\nwait 100\nquit\n"));
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("QT_QPA_PLATFORM", "offscreen");
    env.insert("MX_OVERLAY_DISCOVERY", "0");
    env.insert("HOME", profile + "/home");
    env.insert("XDG_CONFIG_HOME", profile + "/home/.config");
    env.insert("XDG_DATA_HOME", profile + "/home/.local/share");
    env.insert("MX_SCRIPT_UNCLEAN_NOTICE", "1");
    QProcess a;
    a.setProcessEnvironment(env);
    a.setProcessChannelMode(QProcess::MergedChannels);
    a.setStandardOutputFile(profile + "/stdout.txt");
    a.start(QStringLiteral(MX_OCTOMX_EXE), {"--profile", profile, "--script", profile + "/wait.script"});
    QVERIFY(a.waitForStarted(10000));
    QTRY_VERIFY_WITH_TIMEOUT(read(profile + "/logs/octomx.log").contains("starting, profile"), 30000);
    QTest::qWait(1500);
    QCOMPARE(a.state(), QProcess::Running);
    QElapsedTimer clock;
    clock.start();
    ::kill(pid_t(a.processId()), SIGSEGV);
    QVERIFY(a.waitForFinished(30000));
    qInfo("the program ended %lld ms after the signal", clock.elapsed());
    QVERIFY(clock.elapsed() < 9000);                  // by the signal, not by the 10 s limit behind it
    QCOMPARE(a.exitStatus(), QProcess::CrashExit);
    QCOMPARE(a.exitCode(), SIGSEGV);
    const QString text = read(profile + "/crash-new.txt");
    QVERIFY2(text.endsWith("end\n") && text.contains("octomx +0x"), qPrintable(text));
    qInfo("%s", qPrintable(text));

    QProcess b;
    b.setProcessEnvironment(env);
    b.setProcessChannelMode(QProcess::MergedChannels);
    b.start(QStringLiteral(MX_OCTOMX_EXE), {"--profile", profile, "--script", profile + "/report.script"});
    QVERIFY(b.waitForFinished(60000));
    const QString out = QString::fromUtf8(b.readAll());
    QVERIFY2(b.exitStatus() == QProcess::NormalExit && b.exitCode() == 0, qPrintable(out));
    QVERIFY2(out.contains("would open https://github.com/robtacconelli/OctoMX/issues/new?title="), qPrintable(out));
#endif
}

// [iss-11] L-b edge: a script run started on a profile another OctoMX is using leaves that one's crash file alone
// (it does not remove the empty file, nor unlink the path when it ends), and the owner's crash is still reported
void TstCrash::scriptBesideTheOwner()
{
#if defined(Q_OS_WIN) || !defined(MX_OCTOMX_EXE)
    QSKIP("signals: Linux and macOS, with the program built");
#else
    const rlimit noCore = {1, 1};
    setrlimit(RLIMIT_CORE, &noCore);
    const QString profile = m_dir.filePath("owner");
    QVERIFY(QDir().mkpath(profile));
    auto write = [](const QString &path, const QByteArray &b) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(b) == b.size();
    };
    QVERIFY(write(profile + "/settings.json",
                  R"({ "bt/enabled": false, "ed2k/enabled": false, "kad/enabled": false, "gnutella/enabled": false, "http/enabled": false,
  "overlay/enabled": false, "web/enabled": false, "rats/enabled": false, "connection/upnp": false, "connection/natpmp": false,
  "internal/wizardDone": true, "internal/termsAccepted": 1 })"));
    QVERIFY(write(profile + "/wait.script", "wait 600000\n"));
    QVERIFY(write(profile + "/quit.script", "wait 300\nquit\n"));
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("QT_QPA_PLATFORM", "offscreen");
    env.insert("MX_OVERLAY_DISCOVERY", "0");
    env.insert("HOME", profile + "/home");
    env.insert("XDG_CONFIG_HOME", profile + "/home/.config");
    env.insert("XDG_DATA_HOME", profile + "/home/.local/share");
    QProcess owner;
    owner.setProcessEnvironment(env);
    owner.setProcessChannelMode(QProcess::MergedChannels);
    owner.setStandardOutputFile(profile + "/owner-stdout.txt");
    owner.start(QStringLiteral(MX_OCTOMX_EXE), {"--profile", profile, "--script", profile + "/wait.script"});
    QVERIFY(owner.waitForStarted(10000));
    QTRY_VERIFY_WITH_TIMEOUT(read(profile + "/logs/octomx.log").contains("starting, profile"), 30000);
    QVERIFY(QFileInfo::exists(profile + "/crash-new.txt"));   // the owner's, open from its start
    QProcess beside;
    beside.setProcessEnvironment(env);
    beside.setProcessChannelMode(QProcess::MergedChannels);
    beside.start(QStringLiteral(MX_OCTOMX_EXE), {"--profile", profile, "--script", profile + "/quit.script"});
    QVERIFY(beside.waitForFinished(60000));
    const QString out = QString::fromUtf8(beside.readAll());
    QVERIFY2(beside.exitStatus() == QProcess::NormalExit && beside.exitCode() == 0, qPrintable(out));
    QVERIFY2(out.contains("another OctoMX is using this profile"), qPrintable(out));
    QVERIFY(QFileInfo::exists(profile + "/crash-new.txt"));   // still there after the script run ended
    QVERIFY(!QFileInfo::exists(profile + "/crash.txt"));     // and not taken as a previous crash
    QCOMPARE(owner.state(), QProcess::Running);
    ::kill(pid_t(owner.processId()), SIGSEGV);
    QVERIFY(owner.waitForFinished(30000));
    const QString text = read(profile + "/crash-new.txt");
    QVERIFY2(text.endsWith("end\n") && text.contains("reason: SIGSEGV"), qPrintable(text));
#endif
}

QTEST_GUILESS_MAIN(TstCrash)
#include "tst_crash.moc"
