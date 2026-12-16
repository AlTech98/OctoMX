// SPDX-License-Identifier: GPL-3.0-or-later
// [del-611] mx::trash::listTree / removeTree, the safe walk that replaces QDir::removeRecursively() for OctoMX's own
// folders (stream caches, previews, stages of the update): a link, a junction, a mount point or another drive below the
// top is never entered, never followed and never removed, and what it leads to stays. Mounts need a mount namespace
// (unshare -rnm): without one those rows are skipped, saying so.
#include "mx/trash.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QProcess>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#ifdef Q_OS_LINUX
#include <sys/mount.h>
#endif
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace mx;

namespace {
bool file(const QString &p, const QByteArray &b = QByteArrayLiteral("x"))
{
    QDir().mkpath(QFileInfo(p).absolutePath());
    QFile f(p);
    return f.open(QIODevice::WriteOnly) && f.write(b) == b.size();
}

bool dirLink(const QString &target, const QString &at)
{
#ifdef Q_OS_WIN
    QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), QDir::toNativeSeparators(at),
                                             QDir::toNativeSeparators(target)});
    return QFileInfo(at).isJunction() || QFileInfo(at).isSymbolicLink();
#else
    return ::symlink(QFile::encodeName(target).constData(), QFile::encodeName(at).constData()) == 0;
#endif
}

bool fileLink(const QString &target, const QString &at)
{
#ifdef Q_OS_WIN
    return CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(at).utf16()),
                               reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(target).utf16()), 0x2 /* unprivileged */);
#else
    return ::symlink(QFile::encodeName(target).constData(), QFile::encodeName(at).constData()) == 0;
#endif
}

bool isLink(const QString &p)
{
    const QFileInfo fi(p);
    return fi.isSymbolicLink() || fi.isJunction();
}
} // namespace

class TstSafeTree : public QObject {
    Q_OBJECT
    QTemporaryDir m_tmp;
    QString fresh(const char *name)
    {
        const QString d = m_tmp.path() + QLatin1Char('/') + QLatin1String(name);
        QDir(d).removeRecursively();   // (the test's own folder, never with a link in it here)
        QDir().mkpath(d);
        return d;
    }
private slots:
    void plainTree()
    {
        const QString base = fresh("plain"), top = base + QStringLiteral("/top");
        QVERIFY(file(top + QStringLiteral("/a.bin")));
        QVERIFY(file(top + QStringLiteral("/sub/b.bin")));
        QVERIFY(file(top + QStringLiteral("/sub/deeper/c.bin")));
        QVERIFY(QDir().mkpath(top + QStringLiteral("/empty")));
        const trash::TreeListing l = trash::listTree(top);
        QVERIFY(l.ok);
        QCOMPARE(l.entries.size(), 6);
        QCOMPARE(l.notEntered, 0);
        const trash::TreeOutcome o = trash::removeTree(top);
        QCOMPARE(o.removed, 3);
        QCOMPARE(o.kept, 0);
        QVERIFY(o.topRemoved);
        QVERIFY(!QFileInfo::exists(top));
        QVERIFY(QFileInfo::exists(base));
    }

    void linksStay()
    {
        const QString base = fresh("links"), top = base + QStringLiteral("/top"), outside = base + QStringLiteral("/outside");
        QVERIFY(file(outside + QStringLiteral("/keep.txt")));
        QVERIFY(file(outside + QStringLiteral("/deep/keep2.txt")));
        QVERIFY(file(top + QStringLiteral("/own.bin")));
        QVERIFY(QDir().mkpath(top + QStringLiteral("/sub")));
        if (!dirLink(outside, top + QStringLiteral("/sub/inner"))) QSKIP("no link to a folder can be made here");
        const trash::TreeListing l = trash::listTree(top);
        QVERIFY(l.ok);
        QCOMPARE(l.notEntered, 1);
        bool sawLink = false;
        for (const trash::TreeEntry &e : l.entries) {
            QVERIFY2(!e.rel.contains(QLatin1String("keep")), qPrintable(e.rel));   // never listed through the link
            if (e.rel == QLatin1String("sub/inner")) sawLink = e.link && e.foreign && !e.dir;
        }
        QVERIFY(sawLink);
        const trash::TreeOutcome o = trash::removeTree(top);
        QCOMPARE(o.removed, 1);
        QVERIFY(!o.topRemoved);
        QVERIFY(QFileInfo::exists(outside + QStringLiteral("/keep.txt")));
        QVERIFY(QFileInfo::exists(outside + QStringLiteral("/deep/keep2.txt")));
        QVERIFY(isLink(top + QStringLiteral("/sub/inner")));
        QVERIFY(!QFileInfo::exists(top + QStringLiteral("/own.bin")));
        // a link to a file: the link goes when it is accepted, never the file it leads to
        const QString t2 = base + QStringLiteral("/top2");
        QVERIFY(QDir().mkpath(t2));
        if (!fileLink(outside + QStringLiteral("/keep.txt"), t2 + QStringLiteral("/to-a-file"))) QSKIP("no link to a file can be made here");
        QVERIFY(trash::removeTree(t2, [](const trash::TreeEntry &e) { return !e.link; }).kept == 1);
        QVERIFY(isLink(t2 + QStringLiteral("/to-a-file")));
        const trash::TreeOutcome o2 = trash::removeTree(t2);
        QVERIFY(o2.topRemoved);
        QVERIFY(QFileInfo::exists(outside + QStringLiteral("/keep.txt")));
    }

    void topIsALink()
    {
        const QString base = fresh("toplink"), outside = base + QStringLiteral("/outside");
        QVERIFY(file(outside + QStringLiteral("/keep.txt")));
        if (!dirLink(outside, base + QStringLiteral("/top"))) QSKIP("no link to a folder can be made here");
        QVERIFY(!trash::listTree(base + QStringLiteral("/top")).ok);
        const trash::TreeOutcome o = trash::removeTree(base + QStringLiteral("/top"));
        QCOMPARE(o.removed, 0);
        QVERIFY(QFileInfo::exists(outside + QStringLiteral("/keep.txt")));
        QVERIFY(isLink(base + QStringLiteral("/top")));
    }

    void acceptDecides()
    {
        const QString top = fresh("accept") + QStringLiteral("/top");
        QVERIFY(file(top + QStringLiteral("/mine.part")));
        QVERIFY(file(top + QStringLiteral("/users.txt")));
        QVERIFY(file(top + QStringLiteral("/d/mine2.part")));
        QVERIFY(file(top + QStringLiteral("/e/users2.txt")));
        const trash::TreeOutcome o = trash::removeTree(top, [](const trash::TreeEntry &e) { return e.dir || e.rel.endsWith(QLatin1String(".part")); });
        QCOMPARE(o.removed, 2);
        QCOMPARE(o.kept, 2);
        QVERIFY(QFileInfo::exists(top + QStringLiteral("/users.txt")));
        QVERIFY(QFileInfo::exists(top + QStringLiteral("/e/users2.txt")));
        QVERIFY(!QFileInfo::exists(top + QStringLiteral("/d")));   // empty afterwards: it went
        // a folder accept does not take stays, also empty
        QVERIFY(QDir().mkpath(top + QStringLiteral("/kept-empty")));
        trash::removeTree(top, [](const trash::TreeEntry &e) { return !e.dir; }, false);
        QVERIFY(QFileInfo::exists(top + QStringLiteral("/kept-empty")));
    }

#ifndef Q_OS_WIN
    void specialStays()
    {
        const QString top = fresh("special") + QStringLiteral("/top");
        QVERIFY(QDir().mkpath(top));
        QCOMPARE(::mkfifo(QFile::encodeName(top + QStringLiteral("/pipe")).constData(), 0600), 0);
        const trash::TreeOutcome o = trash::removeTree(top);
        QCOMPARE(o.kept, 1);
        QVERIFY(QFileInfo(top + QStringLiteral("/pipe")).exists());
    }

#ifdef Q_OS_LINUX   // bind mounts and mount namespaces: Linux only
    // a bind mount and another file system below the top: never entered (needs a mount namespace)
    void mountsStay()
    {
        const QString base = fresh("mounts"), top = base + QStringLiteral("/top"), outside = base + QStringLiteral("/outside");
        QVERIFY(file(outside + QStringLiteral("/keep.txt")));
        QVERIFY(file(top + QStringLiteral("/own.bin")));
        QVERIFY(QDir().mkpath(top + QStringLiteral("/bound")));
        QVERIFY(QDir().mkpath(top + QStringLiteral("/other")));
        if (::mount(QFile::encodeName(outside).constData(), QFile::encodeName(top + QStringLiteral("/bound")).constData(), nullptr, MS_BIND, nullptr) != 0)
            QSKIP("no mount namespace (run it under unshare -rnm)");
        QVERIFY(::mount("none", QFile::encodeName(top + QStringLiteral("/other")).constData(), "tmpfs", 0, nullptr) == 0);
        QVERIFY(file(top + QStringLiteral("/other/on-tmpfs.txt")));
        const trash::TreeListing l = trash::listTree(top);
        QCOMPARE(l.notEntered, 2);
        const trash::TreeOutcome o = trash::removeTree(top);
        QVERIFY(!o.topRemoved);
        QVERIFY(QFileInfo::exists(outside + QStringLiteral("/keep.txt")));
        QVERIFY(QFileInfo::exists(top + QStringLiteral("/bound/keep.txt")));
        QVERIFY(QFileInfo::exists(top + QStringLiteral("/other/on-tmpfs.txt")));
        QVERIFY(!QFileInfo::exists(top + QStringLiteral("/own.bin")));
        ::umount(QFile::encodeName(top + QStringLiteral("/bound")).constData());
        ::umount(QFile::encodeName(top + QStringLiteral("/other")).constData());
    }
#endif
#endif
};

QTEST_MAIN(TstSafeTree)
#include "tst_safe_tree.moc"
