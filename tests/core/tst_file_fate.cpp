// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [seed-611]: mx::fileFate, deleted or only away. A record that lives as long as its file may go when the file
// is deleted or changed, never when its drive is only away, and on doubt it is away.
#include "mx/file_fate.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QStorageInfo>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

using mx::FateProbe;
using mx::FileFate;

namespace {
struct Noted {
    QString path, root;
    qint64 size = -1, mtimeMs = 0;
};

Noted make(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
        qFatal("cannot write %s", qPrintable(path));
    f.close();
    const QFileInfo fi(path);
    return {fi.absoluteFilePath(), mx::storageRootOf(fi.absoluteFilePath()), fi.size(), fi.lastModified().toMSecsSinceEpoch()};
}

FileFate fate(const Noted &n) { return mx::fileFate(n.path, n.size, n.mtimeMs, n.root); }

FateProbe probe(FateProbe::Root state, const QString &rootOfAll, QStringList *asked = nullptr, const QString &identityNow = QString())
{
    FateProbe p;
    p.root = [state, asked](const QString &r) {
        if (asked) asked->append(r);
        return state;
    };
    p.rootOf = [rootOfAll](const QString &) { return rootOfAll; };
    p.identity = [identityNow](const QString &) { return identityNow; };
    return p;
}

bool privileged()
{
#ifdef Q_OS_WIN
    return false;
#else
    // root (also inside "unshare -r") looks into any folder, unless its capabilities were dropped: asked, not assumed
    if (geteuid() != 0)
        return false;
    QTemporaryDir t;
    const QString p = t.filePath(QStringLiteral("probe"));
    QFile w(p);
    if (!w.open(QIODevice::WriteOnly))
        return true;
    w.close();
    QFile::setPermissions(p, QFileDevice::Permissions());
    QFile r(p);
    return r.open(QIODevice::ReadOnly);
#endif
}
} // namespace

class TstFileFate : public QObject {
    Q_OBJECT
private slots:
    void sameAndChanged()
    {
        QTemporaryDir t;
        QVERIFY(t.isValid());
        const Noted n = make(t.filePath(QStringLiteral("one.bin")), "first content");
        QVERIFY(!n.root.isEmpty());
        QCOMPARE(fate(n), FileFate::Same);
        {
            QFile f(n.path);
            QVERIFY(f.open(QIODevice::Append));
            f.write(" and more");
        }
        QCOMPARE(fate(n), FileFate::Changed);
        Noted older = n;
        older.mtimeMs -= 5000;
        older.size = QFileInfo(n.path).size();
        QCOMPARE(fate(older), FileFate::Changed);   // the same size, another time
    }

    void deletedFile()
    {
        QTemporaryDir t;
        const Noted n = make(t.filePath(QStringLiteral("folder/two.bin")), "content");
        QVERIFY(QFile::remove(n.path));
        QCOMPARE(fate(n), FileFate::Deleted);
    }

    void deletedFolder()
    {
        QTemporaryDir t;
        const Noted n = make(t.filePath(QStringLiteral("outer/inner/three.bin")), "content");
        QVERIFY(QDir(t.filePath(QStringLiteral("outer"))).removeRecursively());
        QCOMPARE(fate(n), FileFate::Deleted);
    }

    void driveNotMounted()
    {
        // an invented mount point: nothing there, nothing mounted
        const QString root = QStringLiteral("/seed611-no-such-mount");
        QVERIFY(!QFileInfo::exists(root));
        QCOMPARE(mx::fileFate(root + QStringLiteral("/music/four.bin"), 10, 0, root), FileFate::Away);
        // a mount point that stayed while its drive went: the folder above is there, on another drive
        QTemporaryDir t;
        const Noted n = make(t.filePath(QStringLiteral("disk/folder/five.bin")), "content");
        QVERIFY(QDir(t.filePath(QStringLiteral("disk/folder"))).removeRecursively());
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, t.filePath(QStringLiteral("disk"))), FileFate::Away);
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, n.root, probe(FateProbe::Root::NotMounted, n.root)), FileFate::Away);
#ifdef Q_OS_WIN
        // a drive letter that no volume has now (a stick that was taken out)
        QString free;
        for (char c = 'Z'; c >= 'D' && free.isEmpty(); --c) {
            const QString l = QString(QLatin1Char(c)) + QStringLiteral(":/");
            if (!QStorageInfo(l).isValid() && !QFileInfo::exists(l))
                free = l;
        }
        QVERIFY(!free.isEmpty());
        QCOMPARE(mx::fileFate(free + QStringLiteral("music/four.bin"), 10, 0, free.toLower() + QStringLiteral("|guid:\\\\?\\Volume{cccc}\\")),
                 FileFate::Away);
#endif
        // no root noted: cannot tell
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, QString()), FileFate::Away);
    }

    void folderWithoutPermission()
    {
#ifdef Q_OS_WIN
        QSKIP("folder permissions are not changed this way on Windows");
#else
        if (privileged())
            QSKIP("root looks into any folder (run outside unshare -r)");
        QTemporaryDir t;
        const Noted n = make(t.filePath(QStringLiteral("locked/six.bin")), "content");
        const Noted deep = make(t.filePath(QStringLiteral("locked/sub/seven.bin")), "content");
        const QString locked = t.filePath(QStringLiteral("locked"));
        QVERIFY(QFile::setPermissions(locked, QFileDevice::Permissions()));
        const FileFate a = fate(n), b = fate(deep);
        QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        QCOMPARE(a, FileFate::Away);
        QCOMPARE(b, FileFate::Away);
        QCOMPARE(fate(n), FileFate::Same);
#endif
    }

    void networkDriveAnswersEmpty()
    {
        // a network drive whose server is gone may still be "mounted" and list nothing: not a deletion
        QTemporaryDir t;
        const Noted n = make(t.filePath(QStringLiteral("share/eight.bin")), "content");
        QVERIFY(QDir(t.filePath(QStringLiteral("share"))).removeRecursively());
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, n.root, probe(FateProbe::Root::Empty, n.root)), FileFate::Away);
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, n.root, probe(FateProbe::Root::Answers, n.root, nullptr, mx::volumeIdentityOf(n.root))),
                 FileFate::Deleted);
        // the real probe on an empty folder taken for a root
        QTemporaryDir empty;
        QCOMPARE(mx::fileFate(empty.filePath(QStringLiteral("x/nine.bin")), 1, 0, empty.path()), FileFate::Away);
    }

    void windowsDriveLetters()
    {
        QCOMPARE(mx::normalizedRoot(QStringLiteral("e:")), QStringLiteral("E:/"));
        QCOMPARE(mx::normalizedRoot(QStringLiteral("e:\\")), QStringLiteral("E:/"));
        QCOMPARE(mx::normalizedRoot(QStringLiteral("E:/")), QStringLiteral("E:/"));
        QCOMPARE(mx::normalizedRoot(QStringLiteral("\\\\server\\share\\")), QStringLiteral("//server/share"));
        QCOMPARE(mx::normalizedRoot(QStringLiteral("/media/user/disk/")), QStringLiteral("/media/user/disk"));
        QCOMPARE(mx::normalizedRoot(QStringLiteral("/")), QStringLiteral("/"));
        QCOMPARE(mx::normalizedRoot(QStringLiteral("e:\\|guid:\\\\?\\Volume{1}\\")), QStringLiteral("E:/"));
        QCOMPARE(mx::volumeIdentityOf(QStringLiteral("e:\\|guid:\\\\?\\Volume{1}\\")), QStringLiteral("guid:\\\\?\\Volume{1}\\"));
        // a root with a "|" of its own and no identity after it stays whole
        QCOMPARE(mx::normalizedRoot(QStringLiteral("/media/user/A|B")), QStringLiteral("/media/user/A|B"));
        QCOMPARE(mx::volumeIdentityOf(QStringLiteral("/media/user/A|B")), QString());
        // a drive letter noted in another spelling is asked for in one
        QStringList asked;
        QCOMPARE(mx::fileFate(QStringLiteral("E:/music/ten.bin"), 1, 0, QStringLiteral("e:\\"),
                              probe(FateProbe::Root::NotMounted, QStringLiteral("E:/"), &asked)),
                 FileFate::Away);
        QCOMPARE(asked, QStringList{QStringLiteral("E:/")});
        // a drive letter that is there, its folder gone: deleted (the folders above are this test's own)
        QTemporaryDir t;
        const Noted n = make(t.filePath(QStringLiteral("letter/eleven.bin")), "content");
        QVERIFY(QDir(t.filePath(QStringLiteral("letter"))).removeRecursively());
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, QStringLiteral("e:"), probe(FateProbe::Root::Answers, QStringLiteral("E:/"))),
                 FileFate::Deleted);
        // the folder above lies on another drive than the one noted: away
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, QStringLiteral("e:"), probe(FateProbe::Root::Answers, QStringLiteral("C:/"))),
                 FileFate::Away);
    }

    // another drive at the noted place: Windows gives the letter to the next stick; two disks of one label mount at
    // the same folder on Linux and the Mac. The identity tells them apart; a share without one goes by its root
    void anotherDriveAtTheSamePlace()
    {
        QTemporaryDir t;
        const Noted n = make(t.filePath(QStringLiteral("stick/twelve.bin")), "content");
        QVERIFY(QDir(t.filePath(QStringLiteral("stick"))).removeRecursively());
        const QString guidA = QStringLiteral("guid:\\\\?\\Volume{aaaa}\\"), guidB = QStringLiteral("guid:\\\\?\\Volume{bbbb}\\");
        const QString notedE = QStringLiteral("E:/|") + guidA;
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, notedE, probe(FateProbe::Root::Answers, QStringLiteral("E:/"), nullptr, guidB)),
                 FileFate::Away);
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, notedE, probe(FateProbe::Root::Answers, QStringLiteral("E:/"), nullptr, guidA)),
                 FileFate::Deleted);
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, notedE, probe(FateProbe::Root::Answers, QStringLiteral("E:/"), nullptr, QString())),
                 FileFate::Away);   // noted with an identity, none to be had now: doubt
        const QString disk = QStringLiteral("/media/user/DISK");
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, disk + QStringLiteral("|uuid:1111-AAAA"),
                              probe(FateProbe::Root::Answers, disk, nullptr, QStringLiteral("uuid:2222-BBBB"))),
                 FileFate::Away);
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, disk + QStringLiteral("|uuid:1111-AAAA"),
                              probe(FateProbe::Root::Answers, disk, nullptr, QStringLiteral("uuid:1111-AAAA"))),
                 FileFate::Deleted);
        // noted before 6.11 (no identity), or a network share: by its root alone, as before
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, disk, probe(FateProbe::Root::Answers, disk, nullptr, QStringLiteral("uuid:2222-BBBB"))),
                 FileFate::Deleted);
        QCOMPARE(mx::fileFate(n.path, n.size, n.mtimeMs, QStringLiteral("//server/share"),
                              probe(FateProbe::Root::Answers, QStringLiteral("//server/share"))),
                 FileFate::Deleted);
        // the drive this test runs on: noted with what it is now, it is the same drive
        const QString here = mx::storageRootOf(t.path());
        QVERIFY(!here.isEmpty());
        QCOMPARE(here, mx::storageRootOf(t.filePath(QStringLiteral("another.bin"))));
        qInfo("this drive is noted as %s", qPrintable(here));
    }

    // links: a file link or a folder link on the path whose target is not there may point to a drive that is away
    void linksWhoseTargetIsAway()
    {
#ifdef Q_OS_WIN
        QSKIP("QFile::link makes a shortcut on Windows, no link the file system follows");
#else
        QTemporaryDir t;
        make(t.filePath(QStringLiteral("elsewhere/target.bin")), "content");
        make(t.filePath(QStringLiteral("elsewhere/dir/sub/inner.bin")), "content");
        QDir().mkpath(t.filePath(QStringLiteral("here")));
        QVERIFY(QFile::link(t.filePath(QStringLiteral("elsewhere/target.bin")), t.filePath(QStringLiteral("here/link.bin"))));
        QVERIFY(QFile::link(t.filePath(QStringLiteral("elsewhere/dir")), t.filePath(QStringLiteral("here/dirlink"))));
        const QFileInfo a(t.filePath(QStringLiteral("here/link.bin"))), b(t.filePath(QStringLiteral("here/dirlink/sub/inner.bin")));
        const QString root = mx::storageRootOf(t.path());
        const qint64 aTime = a.lastModified().toMSecsSinceEpoch(), bTime = b.lastModified().toMSecsSinceEpoch();
        QCOMPARE(mx::fileFate(a.filePath(), a.size(), aTime, root), FileFate::Same);
        QCOMPARE(mx::fileFate(b.filePath(), b.size(), bTime, root), FileFate::Same);
        QVERIFY(QDir(t.filePath(QStringLiteral("elsewhere"))).removeRecursively());   // the targets' drive went
        QCOMPARE(mx::fileFate(a.filePath(), 7, aTime, root), FileFate::Away);
        QCOMPARE(mx::fileFate(b.filePath(), 7, bTime, root), FileFate::Away);
        // the links themselves deleted: the folder is there, the file is not
        QVERIFY(QFile::remove(a.filePath()));
        QCOMPARE(mx::fileFate(a.filePath(), 7, aTime, root), FileFate::Deleted);
#endif
    }

    // rev2-611: "could not be read" is never "not there". readWhole() says Absent only when the folder was listed and
    // does not name the file
    void unreadableIsNotAbsent()
    {
        QTemporaryDir t;
        const Noted n = make(t.filePath(QStringLiteral("records/one.json")), "{}");
        mx::ReadState st = mx::ReadState::Absent;
        QCOMPARE(mx::readWhole(n.path, &st), QByteArray("{}"));
        QCOMPARE(int(st), int(mx::ReadState::Read));
        mx::readWhole(t.filePath(QStringLiteral("records/two.json")), &st);
        QCOMPARE(int(st), int(mx::ReadState::Absent));
        make(t.filePath(QStringLiteral("records/empty.json")), QByteArray());
        QVERIFY(mx::readWhole(t.filePath(QStringLiteral("records/empty.json")), &st).isEmpty());
        QCOMPARE(int(st), int(mx::ReadState::Read));   // empty and opened: read (a write a power cut left empty)
        QSet<QString> names;
        QVERIFY(mx::folderNames(t.filePath(QStringLiteral("records")), &names));
        QCOMPARE(names, (QSet<QString>{QStringLiteral("one.json"), QStringLiteral("empty.json")}));
        QVERIFY(!mx::folderNames(t.filePath(QStringLiteral("no-such-folder")), &names));
        if (privileged())
            QSKIP("root reads every file and looks into every folder");
#ifdef Q_OS_WIN
        QSKIP("[small-611] a file cannot be made unreadable this way on Windows (QFile::setPermissions sets the read-only attribute)");
#endif
        QVERIFY(QFile::setPermissions(n.path, QFileDevice::Permissions()));
        mx::readWhole(n.path, &st);
        QCOMPARE(int(st), int(mx::ReadState::Unreadable));   // there, and cannot be opened
        QFile::setPermissions(n.path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const QString dir = t.filePath(QStringLiteral("records"));
        QVERIFY(QFile::setPermissions(dir, QFileDevice::ExeOwner));   // cannot be listed
        mx::readWhole(t.filePath(QStringLiteral("records/two.json")), &st);
        QCOMPARE(int(st), int(mx::ReadState::Unreadable));
        QVERIFY(!mx::folderNames(dir, &names));
        QFile::setPermissions(dir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
};

QTEST_GUILESS_MAIN(TstFileFate)
#include "tst_file_fate.moc"
