// SPDX-License-Identifier: GPL-3.0-or-later
// [freeze-611] the real program on a disk whose every sync takes 1.5 s (durable_file.cpp's seam):
//   menuAtQuit     a menu is open when the quit comes (the tray menu): it closes at once, before anything waits for
//                  the disk. Under X11 an open menu holds the pointer and the keyboard of the whole desktop; before,
//                  it stayed open while the settings were synced (2 syncs on the main thread).
//   sigtermInModal SIGTERM while a dialog runs its own loop: the dialog is closed (rejected) at once and the quit
//                  waits in the main loop; before, the whole quit ran inside the dialog's loop and the dialog's exec()
//                  returned only after the core had shut down.
// Linux and macOS (SIGTERM).
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QProcess>
#include <QtCore/QRegularExpression>
#include <QtTest/QTest>

#ifndef Q_OS_WIN
#include <csignal>
#endif

namespace {
QString root()
{
    const QString d = QCoreApplication::applicationDirPath() + QStringLiteral("/quit-ui-data");
    QDir().mkpath(d);
    return d;
}

QString readAll(const QString &p)
{
    QFile f(p);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}
} // namespace

class TstQuitUi : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
#ifdef Q_OS_WIN
        QSKIP("SIGTERM: Linux and macOS");
#endif
        QVERIFY(QFileInfo::exists(QStringLiteral(MX_OCTOMX_EXE)));
        QDir(root()).removeRecursively();
    }
    void cleanupTestCase()
    {
        if (!qEnvironmentVariableIsSet("MX_QUIT_UI_KEEP")) QDir(root()).removeRecursively();
    }

    void menuAtQuit()
    {
        const QString profile = start(QStringLiteral("menu"), {QStringLiteral("wait 1500"), QStringLiteral("tray-menu"), QStringLiteral("wait 300"),
                                                               QStringLiteral("quit")});
        QVERIFY(m_p.waitForFinished(120000));
        QCOMPARE(m_p.exitCode(), 0);
        const QString text = log(profile);
        const QRegularExpressionMatch m = QRegularExpression(QStringLiteral("the open menu (\\S*) closed (\\d+) ms after the quit")).match(text);
        QVERIFY2(m.hasMatch(), qPrintable(text.right(3000)));
        QCOMPARE(m.captured(1), QStringLiteral("trayMenu"));
        QVERIFY2(m.captured(2).toInt() < 500, qPrintable(QStringLiteral("the menu stayed open %1 ms after the quit").arg(m.captured(2))));
        QVERIFY(text.contains(QLatin1String("core shut down")));
    }

    void sigtermInModal()
    {
        const QString profile = start(QStringLiteral("modal"), {QStringLiteral("wait 1500"), QStringLiteral("modal-probe"), QStringLiteral("wait 600000")});
        QVERIFY2(QTest::qWaitFor([&] { return log(profile).contains(QLatin1String("modal probe open")); }, 60000), qPrintable(log(profile).right(2000)));
        QTest::qWait(300);
        ::kill(pid_t(m_p.processId()), SIGTERM);   // the program this test started
        QVERIFY(m_p.waitForFinished(120000));
        QCOMPARE(m_p.exitStatus(), QProcess::NormalExit);
        QCOMPARE(m_p.exitCode(), 0);
        const QString text = log(profile);
        const qsizetype ended = text.indexOf(QLatin1String("modal probe ended (rejected)"));
        const qsizetype down = text.indexOf(QLatin1String("core shut down"));
        QVERIFY2(ended >= 0 && down >= 0, qPrintable(text.right(3000)));
        QVERIFY2(ended < down, "the dialog's loop ran until the core had shut down");
        QVERIFY(!QFileInfo::exists(profile + QStringLiteral("/octomx.running")));
    }

private:
    QString log(const QString &profile) const
    {
        return readAll(profile + QStringLiteral("/logs/octomx.log")) + readAll(profile + QStringLiteral("/stdout.txt"));
    }

    QString start(const QString &name, const QStringList &script)
    {
        const QString profile = root() + QLatin1Char('/') + name;
        QDir(profile).removeRecursively();
        QDir().mkpath(profile);
        QFile f(profile + QStringLiteral("/settings.json"));
        if (f.open(QIODevice::WriteOnly))
            f.write(QStringLiteral(R"({ "bt/enabled": false, "ed2k/enabled": false, "kad/enabled": false, "gnutella/enabled": false,
  "http/enabled": false, "overlay/enabled": false, "web/enabled": false, "rats/enabled": false, "soulseek/enabled": false,
  "ed3k/enabled": false, "i2p/enabled": false, "connection/upnp": false, "connection/natpmp": false, "misc/logLevel": "debug",
  "transfers/incomingDir": "%1/incoming", "transfers/incompleteDir": "%1/incomplete",
  "internal/wizardDone": true, "internal/termsAccepted": 1 })").arg(profile).toUtf8());
        f.close();
        QFile s(profile + QStringLiteral("/run.script"));
        if (s.open(QIODevice::WriteOnly)) s.write(script.join(QLatin1Char('\n')).toUtf8() + '\n');
        s.close();
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.insert(QStringLiteral("MX_OVERLAY_DISCOVERY"), QStringLiteral("0"));
        env.insert(QStringLiteral("MX_FAKE_TRAY"), QStringLiteral("1"));
        env.insert(QStringLiteral("MX_TEST_SLOW_SYNC_MS"), QStringLiteral("1500"));   // every sync: a busy disk
        env.insert(QStringLiteral("HOME"), profile + QStringLiteral("/home"));
        env.insert(QStringLiteral("XDG_CONFIG_HOME"), profile + QStringLiteral("/home/.config"));
        env.insert(QStringLiteral("XDG_DATA_HOME"), profile + QStringLiteral("/home/.local/share"));
        m_p.setProcessEnvironment(env);
        m_p.setProcessChannelMode(QProcess::MergedChannels);
        m_p.setStandardOutputFile(profile + QStringLiteral("/stdout.txt"), QIODevice::Append);
        m_p.start(QStringLiteral(MX_OCTOMX_EXE), {QStringLiteral("--profile"), profile, QStringLiteral("--script"), profile + QStringLiteral("/run.script")});
        if (!m_p.waitForStarted(10000)) qWarning("could not start the program");
        return profile;
    }

    QProcess m_p;
};

QTEST_GUILESS_MAIN(TstQuitUi)
#include "tst_quit_ui.moc"
