// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-13] No text that OctoMX did not write itself is interpreted: not as rich text (a picture, a link, a table,
// a big font), not as a resource to load (<img src> reads a local file, on Windows a //host/share source is an SMB
// connection), not as an accelerator ('&' in a menu entry, a button, a tab).
//
// The hostile texts reach the real widgets the way the network brings them: a real core with a fake eD2k network
// (search results, downloads) and a fake chat network (rooms, topics, nicknames, lines), the real main window; the
// dialogs that show a file name are opened with one. Every list of the program is hovered cell by cell (the tool
// tips); every widget of every window is read afterwards.
//
// How a resource load is seen: at Qt's file engine (QAbstractFileEngineHandler), where every QFile, QFileInfo,
// QImageReader and QDir of the process starts: every access to a source of the hostile texts (a local picture,
// //host/share or \\host\share, /dev/zero, a style sheet) is counted, whatever part of Qt makes it. A text that is
// shown plain makes none: the count must stay 0 in every walk. The sources at 192.0.2.7 and /dev/zero are never
// opened (the hook answers with an engine that fails); the local picture is opened when Qt asks (main shows it).
// The tray test runs on a private session bus (its own dbus-daemon, no service activation) with fake services.
//
// MX_ISS13_SHOTS=<dir>: pictures of ordinary tips, labels and boxes at 100 and 125 % (compared against main).
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QMutex>
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryDir>
#include <QtCore/private/qabstractfileengine_p.h>
#include <QtCore/private/qfsfileengine_p.h>
#include <QtGui/QImage>
#include <QtGui/QTextDocument>
#include <QtTest/QtTest>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QApplication>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QTableWidget>
#include <QtWidgets/QTextEdit>
#include <QtWidgets/QToolTip>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QWizard>

#include <csignal>
#include <optional>
#include <type_traits>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <utility>

#if defined(Q_OS_LINUX) && __has_include(<QtDBus/QDBusConnection>)
#define ISS13_DBUS 1
#include <QtDBus/QDBusAbstractAdaptor>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusConnectionInterface>
#include <QtDBus/QDBusContext>
#include <QtCore/QProcess>
#include <csignal>
#include <unistd.h>
#endif

#include "core/real_core.h"
#include "engine_fakes.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/browse_window.h"
#include "ui/dialogs/file_download_dialog.h"
#include "ui/dialogs/preview_dialog.h"
#include "ui/dialogs/rename_dialog.h"
#include "ui/dialogs/settings_binding.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/dialogs/settings_themes.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/dialogs/user_windows.h"
#include "ui/kit/colors.h"
#include "ui/kit/list_view.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/status_bar.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_file.h"
#include "ui/kit/theme_manager.h"
#include "ui/kit/tips.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/pages/chat_page.h"
#include "ui/pages/chat_view.h"

using namespace mx;
using namespace mx::ui;

namespace {

const QString kTok = QStringLiteral("Zorblat");   // every hostile text holds it

QString g_probePng;   // a local picture: main shows it in a tool tip

// every access of the process to a source of the hostile texts, at Qt's file engine: an open, an existence or
// size check (what reaches the OS: on Windows a //host/share name is an SMB connection). Names that only pass
// through (a QFileInfo made from a CSS url to see whether it is relative) are counted apart, for the report.
struct Accesses {
    QMutex lock;
    int count = 0;
    int names = 0;
    QStringList what;
} g_acc;

bool g_trap = false;

void accessed(const char *how, const QString &name)
{
#ifdef SIGTRAP
    if (g_trap)   // MX_ISS13_TRAP under a debugger: who asks
        raise(SIGTRAP);
#endif
    QMutexLocker l(&g_acc.lock);
    ++g_acc.count;
    if (g_acc.what.size() < 8)
        g_acc.what << QStringLiteral("%1 %2").arg(QLatin1String(how), name);
}

// 192.0.2.7 and /dev/zero: never touched (an open fails, the file does not exist)
class FailingEngine : public QAbstractFileEngine {
public:
    explicit FailingEngine(const QString &name) : m_name(name) {}
    bool open(QIODevice::OpenMode, std::optional<QFile::Permissions>) override
    {
        accessed("open", m_name);
        return false;
    }
    FileFlags fileFlags(FileFlags) const override
    {
        accessed("look up", m_name);
        return {};
    }
    qint64 size() const override
    {
        accessed("size", m_name);
        return 0;
    }

private:
    QString m_name;
};

// the local picture: the real file, every access counted
class CountingEngine : public QFSFileEngine {
public:
    explicit CountingEngine(const QString &name) : QFSFileEngine(name), m_name(name) {}
    bool open(QIODevice::OpenMode mode, std::optional<QFile::Permissions> p) override
    {
        accessed("open", m_name);
        return QFSFileEngine::open(mode, p);
    }
    FileFlags fileFlags(FileFlags type) const override
    {
        if (type & (ExistsFlag | FileType | DirectoryType | LinkType))
            accessed("look up", m_name);
        return QFSFileEngine::fileFlags(type);
    }
    qint64 size() const override
    {
        accessed("size", m_name);
        return QFSFileEngine::size();
    }

private:
    QString m_name;
};

class SourceWatch : public QAbstractFileEngineHandler {
public:
    std::unique_ptr<QAbstractFileEngine> create(const QString &name) const override
    {
        // a source of the hostile texts: its last part is zorblat.png / zorblat.css / zorblat-probe.png (also Qt's
        // @2x forms), or /dev/zero; a file name that only contains such a text ("<img src=...> x.avi") is not one
        if (!g_watching)
            return nullptr;
        const QString n = name.toLower();
        const QString last = n.section(QRegularExpression(QStringLiteral("[/\\\\]")), -1);
        static const QRegularExpression src(QStringLiteral("^zorblat(-probe)?(@[0-9.]+x)?\\.(png|css)$"));
        const bool zero = n.startsWith(QLatin1String("/dev/zero")) || n.contains(QLatin1String("file:///dev/zero"));
        if (!zero && !src.match(last).hasMatch())
            return nullptr;
        {
            QMutexLocker l(&g_acc.lock);
            ++g_acc.names;
        }
        if (zero || n.contains(QLatin1String("192.0.2.")))
            return std::make_unique<FailingEngine>(name);
        return std::make_unique<CountingEngine>(name);
    }
    static inline bool g_watching = false;   // off while the test writes its own picture
};

int accesses()
{
    QMutexLocker l(&g_acc.lock);
    return g_acc.count;
}

QString accessText()
{
    QMutexLocker l(&g_acc.lock);
    return QStringLiteral("%1 file accesses to the sources of the texts (%2 names seen): %3")
        .arg(QString::number(g_acc.count), QString::number(g_acc.names), g_acc.what.join(QStringLiteral(", ")));
}

void resetAccesses()
{
    QMutexLocker l(&g_acc.lock);
    g_acc.count = 0;
    g_acc.names = 0;
    g_acc.what.clear();
}

// the texts as they come from the network (the first 13 as in round 1, then style sheets and backgrounds)
QStringList hostileTexts()
{
    const QString png = g_probePng;
    return {
        QStringLiteral("<img src=\"%1\"> Zorblat picture.avi").arg(png),
        QStringLiteral("<img src=\"/dev/zero\"> Zorblat endless.avi"),   // main: std::bad_alloc (the review's proof)
        QStringLiteral("<img src=\"//192.0.2.7/share/zorblat.png\"> Zorblat unc.avi"),
        QStringLiteral("<img src=\"\\\\192.0.2.7\\share\\zorblat.png\"> Zorblat backslash.avi"),
        QStringLiteral("<a href=\"https://zorblat.example/\">Zorblat link</a>.avi"),
        QStringLiteral("Zorblat &lt;b&gt;entity&lt;/b&gt; &amp; &#169;.avi"),
        QStringLiteral("&Zorblat && &accel.avi"),
        QStringLiteral("Zorblat\ttab.avi"),
        QStringLiteral("Zorblat first line\n<b>second</b> <img src=\"%1\">.avi").arg(png),
        QStringLiteral("<b>Zorblat</b> <img src=\"%1\">\nsecond line.avi").arg(png),
        QStringLiteral("Zorblat \u202Eiva.exe"),
        QStringLiteral("<p style=\"font-size:80px\">Zorblat big</p><table border=1><tr><td>cell</td></tr></table>.avi"),
        QStringLiteral("<b>Zorblat</b>") + QString(100000, QLatin1Char('x')) + QStringLiteral(".avi"),
        QStringLiteral("<link rel=\"stylesheet\" type=\"text/css\" href=\"//192.0.2.7/share/zorblat.css\"><p>Zorblat sheet.avi</p>"),
        QStringLiteral("<table background=\"//192.0.2.7/share/zorblat.png\"><tr><td>Zorblat</td></tr></table>"
                       "<p style=\"background-image:url(%1)\">bg.avi</p>").arg(png),
    };
}

bool isRich(const QLabel *l)
{
    return l->textFormat() == Qt::RichText || l->textFormat() == Qt::MarkdownText ||
           (l->textFormat() == Qt::AutoText && Qt::mightBeRichText(l->text()));
}

QLabel *visibleTip()
{
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w->isVisible() && w->inherits("QTipLabel"))
            return qobject_cast<QLabel *>(w);
    return nullptr;
}

QString describe(const QWidget *w)
{
    return QStringLiteral("%1 (%2)").arg(w->objectName(), QString::fromLatin1(w->metaObject()->className()));
}

QString shortText(const QString &t) { return t.left(90).replace(QLatin1Char('\n'), QStringLiteral("\\n")); }

// every widget of every window that shows outside text so that it is interpreted
QStringList interpreted()
{
    QStringList out;
    for (QWidget *top : QApplication::topLevelWidgets()) {
        QWidgetList all = top->findChildren<QWidget *>();
        all << top;
        for (QWidget *w : all) {
            if (auto *l = qobject_cast<QLabel *>(w); l && l->text().contains(kTok) && isRich(l))
                out << QStringLiteral("rich label %1: %2").arg(describe(w), shortText(l->text()));
            if (auto *b = qobject_cast<QAbstractButton *>(w); b && b->text().contains(kTok) && !b->shortcut().isEmpty())
                out << QStringLiteral("accelerator %1 on button %2: %3").arg(b->shortcut().toString(), describe(w), shortText(b->text()));
            if (auto *e = qobject_cast<QTextEdit *>(w); e && e->toPlainText().contains(kTok) && e->toHtml().contains(QLatin1String("<img")))
                out << QStringLiteral("picture in text %1").arg(describe(w));
            if (auto *m = qobject_cast<QMenu *>(w))
                for (QAction *a : m->actions())
                    if (a->text().contains(kTok) && !QKeySequence::mnemonic(a->text()).isEmpty())
                        out << QStringLiteral("accelerator in menu %1: %2").arg(describe(w), shortText(a->text()));
        }
    }
    out.removeDuplicates();
    return out;
}

// whether a label type has QLabel's text setters (RichLabel must not)
template <class T, class = void> struct canSetText : std::false_type {};
template <class T> struct canSetText<T, std::void_t<decltype(std::declval<T &>().setText(QString()))>> : std::true_type {};
template <class T, class = void> struct canSetNum : std::false_type {};
template <class T> struct canSetNum<T, std::void_t<decltype(std::declval<T &>().setNum(1))>> : std::true_type {};
template <class T, class = void> struct canSetFormat : std::false_type {};
template <class T> struct canSetFormat<T, std::void_t<decltype(std::declval<T &>().setTextFormat(Qt::PlainText))>> : std::true_type {};

// hover one cell: the tip the program shows for it (empty: none); a rich tip with outside text is told
QString hover(QAbstractItemView *v, const QModelIndex &idx, QStringList *bad)
{
    v->scrollTo(idx);
    const QRect r = v->visualRect(idx);
    if (!r.isValid())
        return {};
    const QPoint p(r.left() + qMin(r.width() / 2, 20), r.center().y());
    QHelpEvent he(QEvent::ToolTip, p, v->viewport()->mapToGlobal(p));
    QApplication::sendEvent(v->viewport(), &he);
    QLabel *tip = visibleTip();
    const QString text = tip && tip->isVisible() ? tip->text() : QString();
    if (tip && text.contains(kTok) && isRich(tip))
        *bad << QStringLiteral("rich tip in %1 row %2 col %3: %4").arg(v->objectName(), QString::number(idx.row()), QString::number(idx.column()), shortText(text));
    return text;
}

// every cell of every row that holds outside text
int hoverAll(QAbstractItemView *v, QStringList *bad)
{
    int tips = 0;
    const QAbstractItemModel *m = v->model();
    for (int r = 0; r < m->rowCount(); ++r) {
        bool hostile = false;
        for (int c = 0; c < m->columnCount() && !hostile; ++c)
            hostile = m->index(r, c).data().toString().contains(kTok) || m->index(r, c).data(Qt::ToolTipRole).toString().contains(kTok);
        if (!hostile)
            continue;
        for (int c = 0; c < m->columnCount(); ++c)
            if (!hover(v, m->index(r, c), bad).isEmpty())
                ++tips;
    }
    QToolTip::hideText();
    return tips;
}

// a modal box: read it, then close it
// a zip of stored files (names in UTF-8), as a theme file is: for the hostile themes
QByteArray zipOf(const QList<QPair<QByteArray, QByteArray>> &files)
{
    auto le16 = [](quint16 v) {
        const char b[2] = {char(v & 0xff), char(v >> 8)};
        return QByteArray(b, 2);
    };
    auto le32 = [](quint32 v) {
        const char b[4] = {char(v & 0xff), char((v >> 8) & 0xff), char((v >> 16) & 0xff), char(v >> 24)};
        return QByteArray(b, 4);
    };
    auto crc32 = [](const QByteArray &d) {
        quint32 c = 0xffffffffu;
        for (const char ch : d) {
            c ^= uchar(ch);
            for (int k = 0; k < 8; ++k)
                c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
        return ~c;
    };
    QByteArray body, central;
    for (const auto &[name, d] : files) {
        const QByteArray common = le16(0x0800) + le16(0) + le16(0) + le16(0x21) + le32(crc32(d)) + le32(quint32(d.size())) +
                                  le32(quint32(d.size())) + le16(quint16(name.size())) + le16(0);
        central += le32(0x02014b50) + le16(0x031e) + le16(20) + common + le16(0) + le16(0) + le16(0) +
                   le32(quint32(0100644) << 16) + le32(quint32(body.size())) + name;
        body += le32(0x04034b50) + le16(20) + common + name + d;
    }
    return body + central + le32(0x06054b50) + le16(0) + le16(0) + le16(quint16(files.size())) + le16(quint16(files.size())) +
           le32(quint32(central.size())) + le32(quint32(body.size())) + le16(0);
}

bool writeFile(const QString &path, const QByteArray &d)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(d) == d.size();
}

// [mac-2] where a test function is: its step (set by step()), the elapsed time, a watchdog per function. A function
// that has not finished after 60 s is told so: the open modal windows and popups are closed (a nested event loop of
// Qt returns) and cleanup() fails the function naming the step; one that still has not returned 30 s later (a loop
// that Qt does not run, a native alert) ends the program with the same message instead of waiting for the alarm
std::mutex g_stepLock;
QString g_function, g_step, g_timedOut;
QElapsedTimer g_since;

void step(const QString &what)
{
    std::lock_guard<std::mutex> l(g_stepLock);
    g_step = what;
}

QString stepText()
{
    std::lock_guard<std::mutex> l(g_stepLock);
    return QStringLiteral("%1, step \"%2\" (%3 ms into the function)").arg(g_function, g_step, QString::number(g_since.elapsed()));
}

class Watchdog {
public:
    explicit Watchdog(int softMs = 60000, int hardMs = 90000) : m_thread([this, softMs, hardMs] { run(softMs, hardMs); }) {}
    ~Watchdog()
    {
        {
            std::lock_guard<std::mutex> l(m_lock);
            m_done = true;
        }
        m_cv.notify_all();
        m_thread.join();
    }

private:
    void run(int softMs, int hardMs)
    {
        std::unique_lock<std::mutex> l(m_lock);
        if (m_cv.wait_for(l, std::chrono::milliseconds(softMs), [this] { return m_done; }))
            return;
        const QString where = stepText();
        std::fprintf(stderr, "tst_iss13 watchdog: not finished after %d s: %s; closing its windows\n", softMs / 1000, qPrintable(where));
        std::fflush(stderr);
        QMetaObject::invokeMethod(qApp, [where] {
            {
                std::lock_guard<std::mutex> g(g_stepLock);
                g_timedOut = where;
            }
            QToolTip::hideText();
            for (int i = 0; i < 20; ++i) {
                QWidget *w = QApplication::activePopupWidget();
                if (!w)
                    w = QApplication::activeModalWidget();
                if (!w)
                    break;
                if (auto *d = qobject_cast<QDialog *>(w))
                    d->reject();
                else
                    w->close();
            }
        }, Qt::QueuedConnection);
        if (m_cv.wait_for(l, std::chrono::milliseconds(hardMs - softMs), [this] { return m_done; }))
            return;
        std::fprintf(stderr, "FAIL!  : TstIss13 watchdog: the function did not return after %d s: %s\n", hardMs / 1000, qPrintable(where));
        std::fflush(stdout);
        std::fflush(stderr);
        std::_Exit(3);
    }
    std::mutex m_lock;
    std::condition_variable m_cv;
    bool m_done = false;
    std::thread m_thread;
};

// answers the next modal window: f sees it, then it is closed. A native alert (macOS) is no widget: then there is
// none to answer; it is looked for for 5 s and the step says so
void whenModal(std::function<void(QWidget *)> f)
{
    auto *poll = new QTimer(qApp);
    poll->setInterval(200);
    QObject::connect(poll, &QTimer::timeout, qApp, [f, poll, tries = 0]() mutable {
        QWidget *m = QApplication::activeModalWidget();
        if (!m && ++tries < 25)
            return;
        poll->stop();
        poll->deleteLater();
        if (!m)
            qWarning("whenModal: no modal window to answer after 5 s (%s)", qPrintable(stepText()));
        f(m);
        if (auto *b = qobject_cast<QMessageBox *>(m))
            b->done(QMessageBox::Cancel);
        else if (auto *d = qobject_cast<QDialog *>(m))
            d->reject();
    });
    poll->start();
}

SearchHit hit(const QString &name, qint64 size, const QString &path = QString(), const QString &user = QStringLiteral("Quorvi"))
{
    SearchHit h = test::FakePlugin::makeHit(name, size, FileHashes(), Net::ED2K, user);
    h.path = path;
    h.hashes.ed2k = QCryptographicHash::hash((name + QString::number(size)).toUtf8(), QCryptographicHash::Md4);
    return h;
}

MxListView *searchList(MainWindow *mw)
{
    for (MxListView *v : mw->findChildren<MxListView *>(QStringLiteral("searchResults")))
        if (v->isVisible())
            return v;
    return nullptr;
}


#ifdef ISS13_DBUS
// ------------------------------------------------------------------ a private session bus with a fake desktop
bool g_privateBus = false;
pid_t g_busPid = 0;

// before the application: the test's own dbus-daemon (no service files, so nothing of the desktop is started); without
// one no session bus at all
void startPrivateBus(const QString &dir)
{
    QFile conf(dir + QStringLiteral("/bus.conf"));
    if (conf.open(QIODevice::WriteOnly))
        conf.write(QStringLiteral("<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" "
                                  "\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
                                  "<busconfig><type>session</type><listen>unix:dir=%1</listen><auth>EXTERNAL</auth>"
                                  "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/>"
                                  "<allow own=\"*\"/></policy></busconfig>\n").arg(dir).toUtf8());
    conf.close();
    const QByteArray cmd = "dbus-daemon --config-file='" + conf.fileName().toLocal8Bit() + "' --fork --print-address=1 --print-pid=1 2>/dev/null";
    if (FILE *f = popen(cmd.constData(), "r")) {
        char addr[512] = {0}, pid[64] = {0};
        if (fgets(addr, sizeof addr, f) && fgets(pid, sizeof pid, f)) {
            g_busPid = pid_t(QByteArray(pid).trimmed().toLong());
            qputenv("DBUS_SESSION_BUS_ADDRESS", QByteArray(addr).trimmed());
            g_privateBus = g_busPid > 0;
        }
        pclose(f);
    }
    if (!g_privateBus)
        qputenv("DBUS_SESSION_BUS_ADDRESS", "disabled:");
}

void stopPrivateBus()
{
    if (g_busPid > 0)
        kill(g_busPid, SIGTERM);
}
#endif

} // namespace

#ifdef ISS13_DBUS
// a notification service of the desktop: answers GetCapabilities with its list, or never (hung), and counts the
// questions; on its own connection and thread, so that the test can make it come, go and come back
class Iss13FakeNotifications : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")
public:
    QStringList m_caps;
    bool m_hung = false;
    QAtomicInt m_calls;
public slots:
    QStringList GetCapabilities()
    {
        m_calls.ref();
        if (m_hung)
            setDelayedReply(true);   // the answer never comes
        return m_caps;
    }
};

struct FakeNotices {
    QThread thread;
    Iss13FakeNotifications service;
    QString name;
    QDBusConnection bus;
    FakeNotices(const QString &connection, const QStringList &caps, bool hung = false)
        : name(connection), bus(QDBusConnection::connectToBus(QString::fromLocal8Bit(qgetenv("DBUS_SESSION_BUS_ADDRESS")), connection))
    {
        service.m_caps = caps;
        service.m_hung = hung;
        thread.start();
        service.moveToThread(&thread);
        bus.registerObject(QStringLiteral("/org/freedesktop/Notifications"), &service, QDBusConnection::ExportAllSlots);
    }
    ~FakeNotices()
    {
        down();
        bus.unregisterObject(QStringLiteral("/org/freedesktop/Notifications"));
        thread.quit();
        thread.wait();
        QDBusConnection::disconnectFromBus(name);
    }
    bool up() { return bus.registerService(QStringLiteral("org.freedesktop.Notifications")); }
    void down() { bus.unregisterService(QStringLiteral("org.freedesktop.Notifications")); }
    int calls() const { return service.m_calls.loadRelaxed(); }
};
#endif

class TstIss13 : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    RealCore *m_core = nullptr;
    MainWindow *m_mw = nullptr;
    etest::TestPlugin *m_net = nullptr;
    test::FakeChatPlugin *m_chat = nullptr;
    QString m_shots;
    std::optional<Watchdog> m_watchdog;

    void shot(QWidget *w, const QString &name)
    {
        if (m_shots.isEmpty() || !w)
            return;
        QDir().mkpath(m_shots);
        w->grab().save(QStringLiteral("%1/%2-%3.png").arg(m_shots, QString::number(qRound(uiScale() * 100)), name));
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_shots = qEnvironmentVariable("MX_ISS13_SHOTS");
        // the local picture of the proof: red
        QImage red(48, 24, QImage::Format_RGB32);
        red.fill(Qt::red);
        g_probePng = m_dir.filePath(QStringLiteral("zorblat-probe.png"));
        QVERIFY(red.save(g_probePng));
        SourceWatch::g_watching = true;
        m_net = new etest::TestPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanSearch);
        m_chat = new test::FakeChatPlugin;
        m_core = static_cast<RealCore *>(createRealCore(m_dir.filePath(QStringLiteral("profile")), {m_net, m_chat}));
        Settings *s = m_core->settings();
        s->setValue(keys::transfers::IncomingDir, m_dir.filePath(QStringLiteral("incoming")));
        s->setValue(keys::transfers::IncompleteDir, m_dir.filePath(QStringLiteral("incomplete")));
        s->setValue(keys::transfers::MinFreeSpaceMB, 0);
        s->setValue(keys::ui::ChatWarningDisabled, true);
        s->setValue(keys::chat::DefaultRoom, QString());
        Colors::instance()->attach(s);
        m_core->start();
        m_mw = new MainWindow(m_core);
        m_mw->resize(1024, 689);
        m_mw->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_mw));
        m_core->network()->connectAll();
    }
    void cleanupTestCase()
    {
        delete m_mw;
        m_core->shutdown();
        delete m_core;
        Colors::instance()->attach(nullptr);
    }
    void init()
    {
        resetAccesses();
        g_trap = qEnvironmentVariableIsSet("MX_ISS13_TRAP");
        {
            std::lock_guard<std::mutex> l(g_stepLock);
            g_function = QString::fromLatin1(QTest::currentTestFunction());
            g_step = QStringLiteral("start");
            g_timedOut.clear();
        }
        g_since.start();
        // MX_ISS13_WATCHDOG_MS: another time for the first stage (the second comes half of it later): to see it work
        const int soft = qEnvironmentVariableIntValue("MX_ISS13_WATCHDOG_MS");
        if (soft > 0)
            m_watchdog.emplace(soft, soft + soft / 2);
        else
            m_watchdog.emplace();
    }
    void cleanup()
    {
        m_watchdog.reset();
        QString late;
        {
            std::lock_guard<std::mutex> l(g_stepLock);
            late = g_timedOut;
        }
        QVERIFY2(late.isEmpty(), qPrintable(QStringLiteral("did not finish in time (the watchdog closed its windows): ") + late));
    }

    // the control: the counter sees what Qt does with a text it parses (a label set to rich text by hand, past the
    // program): the local picture is opened, the //host/share and \\host\share sources are looked up or opened
    void counterSeesLoads()
    {
        QWidget host;
        host.resize(300, 200);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        for (const QString &t : {hostileTexts().at(0), hostileTexts().at(2), hostileTexts().at(3), hostileTexts().at(13)}) {
            resetAccesses();
            QLabel l(&host);
            l.setTextFormat(Qt::RichText);
            l.setText(t);
            l.show();
            QCoreApplication::processEvents();
            (void)l.grab();
            qInfo("%s", qPrintable(accessText()));
            QVERIFY2(accesses() > 0, qPrintable(shortText(t)));
        }
    }

    // a bare label, box and tool tip of a new call site are plain without asking (the polish-time rule), also
    // with a UNC picture: no resource is requested at all
    void bareSinksArePlain()
    {
        QStringList bad;
        QWidget host;
        host.resize(300, 200);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        const QStringList texts = hostileTexts();
        for (int n = 0; n < texts.size(); ++n) {
            const QString &t = texts.at(n);
            // [mac-2] progress: where the time goes (one line per text), the step for the watchdog
            QElapsedTimer clock;
            clock.start();
            QStringList took;
            auto lap = [&](const QString &kind) {
                took << QStringLiteral("%1 %2 ms").arg(kind, QString::number(clock.restart()));
            };
            step(QStringLiteral("text %1: label").arg(n));
            {
                QLabel l(t, &host);
                l.show();
                QCoreApplication::processEvents();
                if (isRich(&l)) bad << QStringLiteral("label: ") + shortText(t);
            }
            lap(QStringLiteral("label"));
            step(QStringLiteral("text %1: message box").arg(n));
            {
                // a box with a parent, shown without exec(): Qt's own box, never the system's (on macOS a native
                // alert would run its own modal loop here and have no label to check)
                QMessageBox b(QMessageBox::Warning, QStringLiteral("OctoMX"), t, QMessageBox::Ok, &host);
                b.setInformativeText(t);
                if (!b.testOption(QMessageBox::Option::DontUseNativeDialog)) bad << QStringLiteral("box may be native: ") + shortText(t);
                b.show();
                QCoreApplication::processEvents();
                int labels = 0;
                for (QLabel *l : b.findChildren<QLabel *>()) {
                    if (!l->text().contains(kTok))
                        continue;
                    ++labels;
                    if (isRich(l)) bad << QStringLiteral("box: ") + shortText(t);
                }
                if (labels == 0) bad << QStringLiteral("box without a label to check: ") + shortText(t);
            }
            lap(QStringLiteral("box"));
            step(QStringLiteral("text %1: tool tip").arg(n));
            QToolTip::showText(host.mapToGlobal(QPoint(10, 10)), t, &host);
            QCoreApplication::processEvents();
            if (QLabel *tip = visibleTip(); tip && isRich(tip)) bad << QStringLiteral("tool tip: ") + shortText(t);
            lap(QStringLiteral("tool tip"));
            // a widget's own tip (setToolTip), shown on hover
            step(QStringLiteral("text %1: widget tip").arg(n));
            host.setToolTip(t);
            QHelpEvent he(QEvent::ToolTip, QPoint(10, 10), host.mapToGlobal(QPoint(10, 10)));
            QApplication::sendEvent(&host, &he);
            if (QLabel *tip = visibleTip(); tip && isRich(tip)) bad << QStringLiteral("widget tip: ") + shortText(t);
            QToolTip::hideText();
            lap(QStringLiteral("widget tip"));
            // a tip of an item of a Qt item view, of a header (they go through tips::show too)
            step(QStringLiteral("text %1: item and header tips").arg(n));
            {
                QTableWidget tw(1, 1, &host);
                tw.resize(280, 180);
                auto *it = new QTableWidgetItem(QStringLiteral("cell"));
                it->setToolTip(t);
                tw.setItem(0, 0, it);
                auto *h = new QTableWidgetItem(QStringLiteral("col"));
                h->setToolTip(t);
                tw.setHorizontalHeaderItem(0, h);
                tw.show();
                QCoreApplication::processEvents();
                const QPoint c = tw.visualItemRect(it).center();
                QHelpEvent ie(QEvent::ToolTip, c, tw.viewport()->mapToGlobal(c));
                QApplication::sendEvent(tw.viewport(), &ie);
                QLabel *tip = visibleTip();
                if (!tip || !tip->text().contains(kTok)) bad << QStringLiteral("no item tip: ") + shortText(t);
                else if (isRich(tip)) bad << QStringLiteral("item tip: ") + shortText(t);
                QHeaderView *hv = tw.horizontalHeader();
                const QPoint hp(hv->sectionViewportPosition(0) + 5, 5);
                QHelpEvent hev(QEvent::ToolTip, hp, hv->viewport()->mapToGlobal(hp));
                QApplication::sendEvent(hv->viewport(), &hev);
                tip = visibleTip();
                if (!tip || !tip->text().contains(kTok)) bad << QStringLiteral("no header tip: ") + shortText(t);
                else if (isRich(tip)) bad << QStringLiteral("header tip: ") + shortText(t);
                QToolTip::hideText();
            }
            lap(QStringLiteral("item and header tips"));
            qInfo("text %d (%d characters): %s", n, int(t.size()), qPrintable(took.join(QStringLiteral(", "))));
        }
        bad.removeDuplicates();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    // the worst case through the real program: a search result whose name is HTML, hovered
    void searchResultTips()
    {
        QList<SearchHit> hits;
        qint64 size = 1000;
        for (const QString &t : hostileTexts())
            hits << hit(t, ++size, QStringLiteral("Shared/") + t, QStringLiteral("<b>Zorblat</b> &user"));
        // a name with line breaks and other control characters (eD2k and Kad names may hold them): one line in the tip
        const QString broken = QStringLiteral("Zorblat line one\nline two\r\nthree\tfour\x01" "five.avi");
        hits << hit(broken, ++size, QStringLiteral("Shared/") + broken, QStringLiteral("Quorvi\nZorblat"));
        m_net->cannedHits = hits;
        m_mw->startSearch(QStringLiteral("zorblat"));
        MxListView *v = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((v = searchList(m_mw)) && v->model()->rowCount() >= 10, 10000);
        QStringList bad;
        const int tips = hoverAll(v, &bad);
        qInfo("search results: %d rows, %d tips shown", int(v->model()->rowCount()), tips);
        QVERIFY(tips > 10);
        // the proof picture: the tip of the row with the local picture
        for (int r = 0; r < v->model()->rowCount(); ++r)
            if (v->model()->index(r, 0).data().toString().contains(QLatin1String("Zorblat picture"))) {
                hover(v, v->model()->index(r, 0), &bad);
                shot(visibleTip(), QStringLiteral("proof-search-tip"));
            }
        int brokenRows = 0;
        for (int r = 0; r < v->model()->rowCount(); ++r)
            if (v->model()->index(r, 0).data().toString().startsWith(QLatin1String("Zorblat line one"))) {
                ++brokenRows;
                const QString tip = hover(v, v->model()->index(r, 0), &bad);
                // the name on its first line (a "Suspected fake" line of OctoMX may follow)
                QCOMPARE(tip.section(QLatin1Char('\n'), 0, 0), QStringLiteral("Shared/Zorblat line one line two  three four five.avi"));
            }
        QCOMPARE(brokenRows, 1);
        QToolTip::hideText();
        bad.removeDuplicates();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    // chat: room names and topics in the channel list, nicknames, lines, the room tabs
    void chatTexts()
    {
        const QStringList t = hostileTexts();
        const QStringList roomNames{t.at(0), t.at(5), t.at(3)};
        for (int i = 0; i < roomNames.size(); ++i) {
            ChatRoomInfo r;
            r.id = roomNames.at(i);
            r.name = roomNames.at(i);
            r.topic = t.at((i + 7) % t.size());
            r.users = 3;
            m_chat->rooms << r;
            m_chat->users.insert(r.id, {ChatUser{test::FakeChatPlugin::user(t.at(1)), 10, QStringLiteral("DSL"), 0},
                                        ChatUser{test::FakeChatPlugin::user(t.at(5)), 3, QStringLiteral("Cable"), 1}});
        }
        m_mw->showPage(QStringLiteral("chat"));
        auto *cp = qobject_cast<ChatPage *>(m_mw->page(QStringLiteral("chat")));
        QVERIFY(cp);
        cp->showChannelList();
        MxListView *list = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((list = cp->findChild<MxListView *>(QStringLiteral("channelList"))) && list->isVisible() &&
                                     list->model()->rowCount() >= 3, 10000);
        QStringList bad;
        int tips = hoverAll(list, &bad);
        // the proof pictures: a room name and a room topic with the local picture
        for (int r = 0; r < list->model()->rowCount(); ++r)
            for (int c = 0; c < list->model()->columnCount(); ++c)
                if (list->model()->index(r, c).data().toString().startsWith(QLatin1String("<img")) ||
                    list->model()->index(r, c).data(Qt::ToolTipRole).toString().startsWith(QLatin1String("<b>Zorblat</b> <img"))) {
                    hover(list, list->model()->index(r, c), &bad);
                    shot(visibleTip(), QStringLiteral("proof-chat-%1-%2").arg(r).arg(c));
                    QToolTip::hideText();
                }
        for (const QString &r : roomNames)
            m_core->chat()->setFavouriteRoom(r, true);
        if (auto *fav = cp->findChild<QAbstractButton *>(QStringLiteral("chatFavorites")))
            fav->click();
        QCoreApplication::processEvents();
        bad << interpreted();   // the Favorites menu is open now
        for (QMenu *m : cp->findChildren<QMenu *>(QStringLiteral("chatFavoritesMenu")))
            m->close();
        for (const QString &r : roomNames)
            cp->join(r);
        QTRY_VERIFY_WITH_TIMEOUT(cp->findChildren<ChatRoomView *>().size() >= 3, 10000);
        for (const QString &r : roomNames)
            for (const QString &line : t.mid(0, 11))
                m_chat->receive(r, test::FakeChatPlugin::user(t.at(5)), line);
        QCoreApplication::processEvents();
        for (ChatRoomView *rv : cp->findChildren<ChatRoomView *>()) {
            cp->join(rv->room().name);   // to the front
            QCoreApplication::processEvents();
            if (auto *users = rv->findChild<MxListView *>(QStringLiteral("chatUserList")); users && users->isVisible())
                tips += hoverAll(users, &bad);
        }
        // the room tabs: their tips
        for (QAbstractButton *b : cp->findChildren<QAbstractButton *>())
            if (b->property("roomTab").toBool() && b->isVisible()) {
                QHelpEvent he(QEvent::ToolTip, QPoint(5, 5), b->mapToGlobal(QPoint(5, 5)));
                QApplication::sendEvent(b, &he);
                if (QLabel *tip = visibleTip(); tip && tip->text().contains(kTok) && isRich(tip))
                    bad << QStringLiteral("rich room tab tip: ") + shortText(tip->text());
                ++tips;
            }
        QToolTip::hideText();
        qInfo("chat: %d tips shown", tips);
        bad << interpreted();
        bad.removeDuplicates();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    // the downloads of those results: the Transfers list
    void transferTexts()
    {
        int n = 0;
        for (const QString &t : hostileTexts())
            if (!m_core->transfers()->downloadHit(hit(t, 5000 + n++)).isEmpty()) {}
        m_mw->showPage(QStringLiteral("transfers"));
        QStringList bad;
        int tips = 0;
        QTRY_VERIFY_WITH_TIMEOUT(!m_core->transfers()->downloads().isEmpty(), 10000);
        QTest::qWait(500);
        for (MxListView *v : m_mw->page(QStringLiteral("transfers"))->findChildren<MxListView *>())
            if (v->isVisible()) tips += hoverAll(v, &bad);
        qInfo("transfers: %d downloads, %d tips shown", int(m_core->transfers()->downloads().size()), tips);
        bad << interpreted();
        bad.removeDuplicates();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    // Rename (iss-12): the window, its hint and note, the refusal box and the taken-name question show a name as it
    // was written (a torrent's name and the names inside it come from the network, the new name from the user or a
    // local program); no button gets an accelerator from a name; nothing is loaded
    void renameTextsShownAsWritten()
    {
        const QString png = g_probePng;
        const QString file = QStringLiteral("<img src=\"file://") + png + QStringLiteral("\"> Zorblat %1 %2 &x.avi");
        const QString folder = QStringLiteral("<a href=\"https://zorblat.example/\">Zorblat</a> &Folder %2");
        const QString known = QStringLiteral("Zorblat known\n<b>name</b> <img src=\"") + png + QStringLiteral("\"> %1");
        QStringList bad;
        QList<RenameDialog::Choice> choices{
            {RenameDialog::tr("The file \"%1\"").arg(file), folder + QLatin1Char('/') + file, file, QString()},
            {RenameDialog::tr("The folder \"%1\" (the whole download)").arg(folder), QString(), folder, QString()}};
        {
            step(QStringLiteral("the Rename window"));
            RenameDialog d(choices, known, QStringLiteral("Zorblat note"), m_mw);
            d.show();
            QVERIFY(QTest::qWaitForWindowExposed(&d));
            (void)d.grab();
            auto *label = d.findChild<QLabel *>(QStringLiteral("renameLabel"));
            auto *note = d.findChild<QLabel *>(QStringLiteral("renameNote"));
            auto *hint = d.findChild<QLabel *>(QStringLiteral("renameHint"));
            auto *what = d.findChild<QComboBox *>(QStringLiteral("renameWhat"));
            QVERIFY(label && note && hint && what);
            QCOMPARE(label->text(), RenameDialog::tr("New name for \"%1\":").arg(file));
            QCOMPARE(d.edit()->text(), file);
            QVERIFY2(note->text().endsWith(RenameDialog::tr("The networks know it as \"%1\".").arg(known)), qPrintable(note->text()));
            QCOMPARE(what->itemText(0), choices.at(0).label);
            what->setCurrentIndex(1);
            QCOMPARE(label->text(), RenameDialog::tr("New name for \"%1\":").arg(folder));
            // a typed name that must be repaired: the hint names it as it will be
            d.edit()->setText(QStringLiteral("<img src=zorblat.png> <b>Zorblat %1 &new.avi"));   // no "/": one name
            QVERIFY2(hint->text().contains(QLatin1String("Zorblat %1 &new.avi")), qPrintable(hint->text()));
            (void)d.grab();
            bad << interpreted();
        }
        // a download that cannot be renamed: the box quotes its name
        TransferInfo gone;
        gone.id = QStringLiteral("zorblat-no-such-download");
        gone.name = file;
        QString boxText;
        whenModal([&](QWidget *w) {
            if (auto *b = qobject_cast<QMessageBox *>(w)) {
                boxText = b->text();
                (void)b->grab();
                bad << interpreted();
            }
        });
        step(QStringLiteral("the refusal box"));
        QVERIFY(!rename::renameDownload(m_mw, m_core, gone));
        QVERIFY2(boxText.contains(QStringLiteral("\"%1\"").arg(file)), qPrintable(boxText));
        // the taken name: the question quotes both names, its button names the free one without an accelerator
        QString id;
        for (const TransferInfo &t : m_core->transfers()->downloads())
            if (m_core->transfers()->canRenameDownload(t.id))
                id = t.id;
        QVERIFY(!id.isEmpty());
        const QString dir = m_dir.filePath(QStringLiteral("rename"));
        QVERIFY(QDir().mkpath(dir));
        const QString taken = QStringLiteral("Zorblat &x %1.avi");
        const QString free = QStringLiteral("Zorblat &x %1 (2).avi");
        for (const QString &f : {QStringLiteral("Zorblat old.avi"), taken})
            QVERIFY(writeFile(dir + QLatin1Char('/') + f, QByteArray("x")));
        TransferInfo t = m_core->transfers()->transfer(id);
        t.name = QStringLiteral("Zorblat old.avi");
        t.savePath = dir + QLatin1Char('/') + t.name;
        int runs = 0;
        RenameDialog::s_execHook = [&](RenameDialog *d) {
            if (++runs > 1)
                return int(QDialog::Rejected);   // back from "Another Name...": no rename
            d->edit()->setText(taken);
            return int(QDialog::Accepted);
        };
        QString question, button;
        whenModal([&](QWidget *w) {
            if (auto *b = qobject_cast<QMessageBox *>(w)) {
                question = b->text();
                if (QAbstractButton *yes = b->button(QMessageBox::Yes))
                    button = yes->text();
                (void)b->grab();
                bad << interpreted();
            }
        });
        step(QStringLiteral("the taken-name question"));
        const bool renamed = rename::renameDownload(m_mw, m_core, t);
        RenameDialog::s_execHook = {};
        QVERIFY(!renamed);
        QCOMPARE(runs, 2);
        QVERIFY2(question.contains(QStringLiteral("\"%1\"").arg(taken)) && question.contains(QStringLiteral("\"%1\"").arg(free)), qPrintable(question));
        QVERIFY2(QKeySequence::mnemonic(button).isEmpty(), qPrintable(button));
        QCOMPARE(stripMnemonics(button), QStringLiteral("Use \"%1\"").arg(free));
        bad.removeDuplicates();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    // dialogs and boxes that show a file name, a bundle and its paths, a box of the settings
    void dialogsAndBoxes()
    {
        QStringList bad;
        const QStringList t = hostileTexts();
        for (int n = 0; n < t.size(); ++n) {
            const QString &name = t.at(n);
            QElapsedTimer clock;   // [mac-2] progress, one line per text
            clock.start();
            QStringList took;
            auto lap = [&](const QString &kind) {
                took << QStringLiteral("%1 %2 ms").arg(kind, QString::number(clock.restart()));
            };
            step(QStringLiteral("text %1: File Download").arg(n));
            {
                FileDownloadDialog d(hit(name, 777), {}, m_dir.filePath(QStringLiteral("incomplete")), m_mw, m_core->settings());
                d.show();
                QCoreApplication::processEvents();
                bad << interpreted();
            }
            lap(QStringLiteral("File Download"));
            step(QStringLiteral("text %1: Preview With").arg(n));
            {
                PreviewWithDialog d(name, QString(), QString(), m_mw);
                d.show();
                QCoreApplication::processEvents();
                bad << interpreted();
            }
            lap(QStringLiteral("Preview With"));
            step(QStringLiteral("text %1: Select Files").arg(n));
            {
                QList<BundleFile> files;
                for (int i = 0; i < 3; ++i) files << BundleFile{t.at((i + 1) % t.size()), 100, i};
                BundleFilesDialog d(name, files, {0, 1}, m_mw);
                d.show();
                QCoreApplication::processEvents();
                bad << interpreted();
            }
            lap(QStringLiteral("Select Files"));
            step(QStringLiteral("text %1: message box (exec)").arg(n));
            whenModal([&bad, &name](QWidget *m) {
                if (!qobject_cast<QMessageBox *>(m)) bad << QStringLiteral("no message box to check: ") + shortText(name);
                bad << interpreted();
            });
            SettingsBinder::message(m_mw, QStringLiteral("OctoMX"), QStringLiteral("%1\n\ncould not be read.").arg(name));
            lap(QStringLiteral("message box"));
            qInfo("text %d (%d characters): %s", n, int(name.size()), qPrintable(took.join(QStringLiteral(", "))));
        }
        bad.removeDuplicates();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    // OctoMX's own rich text is made of fixed pieces: whatever text goes into them (also a hostile one, also as a
    // link target), it is shown as its characters and makes Qt load nothing
    void ownRichTextLoadsNothing()
    {
        QWidget host;
        host.resize(400, 300);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        for (const QString &t : hostileTexts()) {
            RichText r;
            r.text(t).bold(t).italic(t).lineBreak().sized(t, 13, true).link(t, t).link(QStringLiteral("x"), QStringLiteral("https://192.0.2.7/zorblat.png"));
            auto *l = new RichLabel(r, &host);
            l->setWordWrap(true);
            l->resize(380, 280);
            l->show();
            QCoreApplication::processEvents();
            (void)l->grab();
            (void)l->heightForWidth(300);
            QCOMPARE(l->textFormat(), Qt::RichText);
            QTextDocument d;
            d.setHtml(l->text());
            // shown as its characters (white space collapses as in any HTML: a tab is a space)
            const QString plain = d.toPlainText().simplified();
            QVERIFY2(plain.startsWith(QString(t).simplified()), qPrintable(shortText(plain)));
            // no markup but the pieces' own tags
            static const QRegularExpression own(QStringLiteral("<(b|/b|i|/i|br|/span|/a|span style=\"font-size:[0-9]+px(; font-weight:bold)?\"|a href=\"[^\"<>]*\")>"));
            QVERIFY2(!QString(l->text()).remove(own).contains(QLatin1Char('<')), qPrintable(shortText(l->text())));
            delete l;
        }
        // a link goes to an https address or to an action word; anything else is plain text without a link
        QCOMPARE(RichText().link(QStringLiteral("Open"), QStringLiteral("page")).html(), QStringLiteral("<a href=\"page\">Open</a>"));
        QCOMPARE(RichText().link(QStringLiteral("Site"), QStringLiteral("https://octomx.example/a?b=1&c=2")).html(),
                 QStringLiteral("<a href=\"https://octomx.example/a?b=1&amp;c=2\">Site</a>"));
        for (const QString &target : {QStringLiteral("file:///dev/zero"), QStringLiteral("//192.0.2.7/share/zorblat.png"), QStringLiteral("javascript:x"),
                                      QStringLiteral("http://192.0.2.7/"), QStringLiteral("\"><img src=x>"), QStringLiteral("https://"),
                                      QStringLiteral("page\n"), QStringLiteral("page\r\n"), QStringLiteral("\npage"), QStringLiteral("pa ge"), QString()})
            QCOMPARE(RichText().link(QStringLiteral("Zorblat"), target).html(), QStringLiteral("Zorblat"));
        // a rich label gets its text only from a RichText: QLabel's setters are not there (this would not compile)
        static_assert(canSetText<QLabel>::value && !canSetText<RichLabel>::value, "RichLabel::setText must stay deleted");
        static_assert(canSetNum<QLabel>::value && !canSetNum<RichLabel>::value, "RichLabel::setNum must stay deleted");
        static_assert(canSetFormat<QLabel>::value && !canSetFormat<RichLabel>::value, "RichLabel::setTextFormat must stay deleted");
        {
            RichLabel l(RichText().text(QStringLiteral("one")));
            l.setRichText(RichText().bold(QStringLiteral("<two>")));
            QCOMPARE(l.text(), QStringLiteral("<b>&lt;two&gt;</b>"));
            QCOMPARE(l.textFormat(), Qt::RichText);
        }
        // the Setup Wizard's titles: a sized bold span of escaped text
        QCOMPARE(RichText().sized(QStringLiteral("<Welcome> & go"), 13, true).html(),
                 QStringLiteral("<span style=\"font-size:13px; font-weight:bold\">&lt;Welcome&gt; &amp; go</span>"));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    // the one text view that holds outside text (chat rooms, server messages): its lines are plain, and even markup
    // put into its document past the program (the last guard) loads no picture and no style sheet
    void chatViewLoadsNothing()
    {
        ChatOutput o;
        o.resize(400, 300);
        o.show();
        QVERIFY(QTest::qWaitForWindowExposed(&o));
        for (const QString &t : hostileTexts())
            o.appendLine(t, QColor(Qt::black));
        QCoreApplication::processEvents();
        (void)o.grab();
        QVERIFY(o.toPlainText().contains(hostileTexts().at(0)));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
        // past the program: HTML straight into the document
        QStringList loaded;
        for (const QString &t : hostileTexts()) {
            const int before = accesses();
            o.document()->setHtml(t);
            QCoreApplication::processEvents();
            (void)o.grab();
            if (accesses() > before)
                loaded << shortText(t);
        }
        QVERIFY2(loaded.isEmpty(), qPrintable(loaded.join(QLatin1Char('\n'))));
        o.clearView();
        o.document()->setHtml(hostileTexts().at(2));
        (void)o.grab();
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    // a tip is a few lines: a word longer than the line is broken inside, a long text is cut with "..."
    void tipsAreBounded()
    {
        QWidget host;
        host.resize(300, 200);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        const int xw = QFontMetrics(QToolTip::font()).horizontalAdvance(QLatin1Char('x'));
        const QString longWord = QString(300, QLatin1Char('x')) + QStringLiteral(".avi");
        const QString huge = QString(100000, QLatin1Char('x')) + QStringLiteral(".avi");
        const QString words = QStringLiteral("Open Movies/Blender Foundation/") + QString(40, QLatin1Char('y')) + QLatin1Char(' ') + QString(200, QLatin1Char('z'));
        for (const QString &t : {longWord, huge, words, hostileTexts().at(12)}) {
            QElapsedTimer et;
            et.start();
            tips::show(host.mapToGlobal(QPoint(5, 5)), t, &host);
            QCoreApplication::processEvents();
            QLabel *tip = visibleTip();
            QVERIFY(tip);
            const qint64 ms = et.elapsed();
            qInfo("%d characters: tip %dx%d, %d lines, %lld ms", int(t.size()), tip->width(), tip->height(), int(tip->text().count(QLatin1Char('\n')) + 1), ms);
            QVERIFY2(tip->width() <= tips::kTipLineChars * xw + 40, qPrintable(QString::number(tip->width())));
            QVERIFY(tip->text().size() <= tips::kTipMaxChars + 3 + 60);   // + "..." + the line breaks
            QVERIFY(!isRich(tip));
            QToolTip::hideText();
        }
        QCOMPARE(tips::bounded(longWord).remove(QLatin1Char('\n')), longWord);              // nothing lost, only broken
        QVERIFY(tips::bounded(huge).endsWith(QLatin1String("...")));
        QCOMPARE(tips::bounded(QStringLiteral("ubuntu-24.04-desktop-amd64.iso")), QStringLiteral("ubuntu-24.04-desktop-amd64.iso"));
        const QStringList lines = tips::bounded(words).split(QLatin1Char('\n'));
        QVERIFY(lines.size() >= 3);
        QCOMPARE(lines.first(), QStringLiteral("Open Movies/Blender Foundation/") + QString(40, QLatin1Char('y')));   // broken at the space
        // a path is broken after a folder when that is the last place that fits
        const QString path = QStringLiteral("Open Movies/Blender Foundation/") + QString(100, QLatin1Char('b')) + QStringLiteral(".mov");
        QCOMPARE(tips::bounded(path).section(QLatin1Char('\n'), 0, 0), QStringLiteral("Open Movies/Blender Foundation/"));
        // at most 25 lines (the reviewer's names of many line breaks: 1999 gave a tip 28,006 px high)
        const int lineH = QFontMetrics(QToolTip::font()).lineSpacing();
        for (const QString &t : {QString(1999, QLatin1Char('\n')) + QStringLiteral("x"), QStringLiteral("a\n").repeated(999),
                                 QString(30000, QLatin1Char('w'))}) {
            const QString b = tips::bounded(t);
            QCOMPARE(int(b.count(QLatin1Char('\n')) + 1), tips::kTipMaxLines);
            QVERIFY(b.endsWith(QLatin1String("...")));
            tips::show(host.mapToGlobal(QPoint(5, 5)), t, &host);
            QCoreApplication::processEvents();
            QLabel *tip = visibleTip();
            QVERIFY(tip);
            qInfo("%d characters, %d line breaks: tip %dx%d", int(t.size()), int(t.count(QLatin1Char('\n'))), tip->width(), tip->height());
            QVERIFY2(tip->height() <= tips::kTipMaxLines * lineH + 40, qPrintable(QString::number(tip->height())));
            QToolTip::hideText();
        }
        const QString lines25 = QStringLiteral("line\n").repeated(24) + QStringLiteral("line");
        QCOMPARE(tips::bounded(lines25), lines25);   // 25 lines: as they are
        // a name on one line: every control character is a space
        QCOMPARE(oneLine(QStringLiteral("a\nb\tc\r\x01" "d") + QChar(QChar::LineSeparator) + QStringLiteral("e\x7f" "f")), QStringLiteral("a b c  d e f"));
        QCOMPARE(oneLine(QStringLiteral("ubuntu-24.04 (1).iso")), QStringLiteral("ubuntu-24.04 (1).iso"));
    }

    // an entry or a tab named by outside text: '&' is a character, a tab a space; a "[*]" in a window title stays
    void accelsAndTitles()
    {
        QCOMPARE(literalMenuText(QStringLiteral("&Zorblat && x\ty")), QStringLiteral("&&Zorblat &&&& x y"));
        QCOMPARE(stripMnemonics(QStringLiteral("&&Zorblat &&&& x &y")), QStringLiteral("&Zorblat && x y"));
        QWidget w;
        w.setWindowTitle(literalTitle(QStringLiteral("Zorblat[*] - Private Message")));
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QCOMPARE(w.windowHandle()->title(), QStringLiteral("Zorblat[*] - Private Message"));   // what the title bar shows
        w.setWindowModified(true);
        QCOMPARE(w.windowHandle()->title(), QStringLiteral("Zorblat[*] - Private Message"));
        // the windows that put a nickname or a server name into their title
        UserRef u;
        u.net = Net::ED2K;
        u.name = QStringLiteral("Zorblat[*]");
        u.id = u.name;
        QVERIFY(BrowseWindow::windowTitleFor(u).contains(QLatin1String("Zorblat[*][*]")));
        QVERIFY(PrivateMessageWindow::windowTitleFor(u).contains(QLatin1String("Zorblat[*][*]")));
    }

    // a tray notice is plain everywhere: on Linux with a session bus the body goes out as it is only when the
    // notification service's current owner has said that it reads no markup; asked without waiting, once per owner
    void trayNoticeBodies()
    {
        const QString body = QStringLiteral("<img src=\"//192.0.2.7/share/zorblat.png\"> Tom & Zorblat.avi");
        const QString escaped = body.toHtmlEscaped();
#ifdef ISS13_DBUS
        if (!g_privateBus)
            QSKIP("no dbus-daemon here: the tray decision is not tested");
        // every notice returns at once (no question waits on the UI thread)
        qint64 slowest = 0;
        auto notice = [&slowest, &body]() {
            QElapsedTimer t;
            t.start();
            const QString out = trayNoticeBody(body);
            slowest = qMax(slowest, t.elapsed());
            return out;
        };
        forgetTrayBackend();
        // no service yet: escaped (nobody said it reads no markup)
        prepareTrayNotices();
        QCOMPARE(notice(), escaped);
        QTest::qWait(200);
        QCOMPARE(notice(), escaped);
        {
            // a hung service comes: asked once, never answers; every notice is escaped at once and asks nothing more
            FakeNotices hung(QStringLiteral("iss13hung"), {QStringLiteral("body")}, true);
            QVERIFY(hung.up());
            QTRY_COMPARE_WITH_TIMEOUT(hung.calls(), 1, 5000);
            for (int i = 0; i < 20; ++i) {
                QCOMPARE(notice(), escaped);
                QCoreApplication::processEvents();
            }
            QTest::qWait(300);
            QCOMPARE(notice(), escaped);
            QCOMPARE(hung.calls(), 1);
        }
        FakeNotices plain(QStringLiteral("iss13plain"), {QStringLiteral("body"), QStringLiteral("actions")});
        FakeNotices markup(QStringLiteral("iss13markup"), {QStringLiteral("body"), QStringLiteral("body-markup")});
        // a service that reads no markup comes later: once it has answered, the body goes as it is
        QVERIFY(plain.up());
        QTRY_COMPARE_WITH_TIMEOUT(notice(), body, 5000);
        for (int i = 0; i < 10; ++i)
            QCOMPARE(notice(), body);
        QCOMPARE(trayNoticeBody(QStringLiteral("Tom & Jerry")), QStringLiteral("Tom & Jerry"));
        QCOMPARE(plain.calls(), 1);
        // it goes: escaped again; a service that reads markup takes over: escaped, asked once
        plain.down();
        QTRY_COMPARE_WITH_TIMEOUT(notice(), escaped, 5000);
        QVERIFY(markup.up());
        QTRY_COMPARE_WITH_TIMEOUT(markup.calls(), 1, 5000);
        QTest::qWait(200);
        for (int i = 0; i < 10; ++i)
            QCOMPARE(notice(), escaped);
        QCOMPARE(trayNoticeBody(QStringLiteral("Tom & Jerry")), QStringLiteral("Tom &amp; Jerry"));
        QCOMPARE(markup.calls(), 1);
        // and back to the plain one: as it is once it has answered (one more question, to the new owner)
        markup.down();
        QVERIFY(plain.up());
        QTRY_COMPARE_WITH_TIMEOUT(notice(), body, 5000);
        QCOMPARE(plain.calls(), 2);
        QCOMPARE(markup.calls(), 1);
        // the tray icon made while a service is there: asked at once, as it is after the answer
        forgetTrayBackend();
        QCOMPARE(notice(), escaped);   // a new watch: not answered yet
        QTRY_COMPARE_WITH_TIMEOUT(notice(), body, 5000);
        QCOMPARE(plain.calls(), 3);
        plain.down();
        QTRY_COMPARE_WITH_TIMEOUT(notice(), escaped, 5000);
        forgetTrayBackend();
        qInfo("slowest notice: %lld ms", (long long)slowest);
        QVERIFY2(slowest < 50, qPrintable(QString::number(slowest)));
#else
        QCOMPARE(trayNoticeBody(body), body);   // the Windows balloon and the macOS notification show it plain
        Q_UNUSED(escaped);
#endif
    }

    // without a session bus Qt shows its own balloon (a plain label): the body as it is, at once (a second run of this
    // test program, with no bus)
    void trayNoticeWithoutBus()
    {
#ifdef ISS13_DBUS
        const QString body = QStringLiteral("<b>Tom</b> & Zorblat.avi");
        if (qEnvironmentVariableIntValue("MX_ISS13_NOBUS") == 1) {
            QVERIFY(!QDBusConnection::sessionBus().isConnected());
            QElapsedTimer t;
            t.start();
            prepareTrayNotices();
            QCOMPARE(trayNoticeBody(body), body);
            QVERIFY(t.elapsed() < 50);
            return;
        }
        QProcess p;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("MX_ISS13_NOBUS"), QStringLiteral("1"));
        env.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), QStringLiteral("disabled:"));
        env.remove(QStringLiteral("MX_ISS13_SHOTS"));
        p.setProcessEnvironment(env);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(QCoreApplication::applicationFilePath(), {QStringLiteral("trayNoticeWithoutBus")});
        QVERIFY(p.waitForFinished(120000));
        const QByteArray out = p.readAll();
        QVERIFY2(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0, out.constData());
        QVERIFY2(out.contains("PASS   : TstIss13::trayNoticeWithoutBus()"), out.constData());
#else
        QSKIP("Linux only (the D-Bus tray)");
#endif
    }

    // a new bare sink in the source fails here, with what to use instead (see docs/WORKER_GUIDE.md). Comments are
    // left out, but only outside string and character literals ("https://..." does not hide the rest of a line)
    // a hostile theme (iss-13 after theme-1): its name, author, description, version, a note and a file name inside
    // the archive hold markup, a style sheet link, %1 / %2, line separators and "&"; they reach the install and the
    // keep questions, the Themes page, both Theme menus, an error box and the status bar notice as written (line
    // breaks a space), and Qt opens none of the sources
    void hostileThemeShownAsWritten()
    {
        namespace th = mx::ui::themes;
        th::Manager *m = th::Manager::instance();
        m->setProfileDir(m_dir.filePath(QStringLiteral("theme-profile")));
        const QString name = QStringLiteral("<img src=\"zorblat.png\">&Zorblat %1 %2");
        const QString author = QStringLiteral("<link rel=stylesheet href=\"zorblat.css\">&Ann %2");
        const QString desc = QStringLiteral("<p style=\"background-image:url(zorblat.png)\">Zorblat</p> %1 & %2"
                                            "<img src=\"/dev/zero\"> <table background=\"//192.0.2.7/share/zorblat.png\">"
                                            "<tr><td>x</td></tr></table> end");
        const QString section = QStringLiteral("<img src=\"zorblat.png\">%1");
        auto ini = [&](const QString &id, const QString &shownName) {
            return (QStringLiteral("[theme]\nformat = 1\nid = ") + id + QStringLiteral("\nname = ") + shownName +
                    QStringLiteral("\nauthor = ") + author + QStringLiteral("\ndescription = ") + desc +
                    QStringLiteral("\nversion = <b>%1</b>\n[") + section + QStringLiteral("]\na = 1\n"))
                .toUtf8();
        };
        const QString file = m_dir.filePath(QStringLiteral("hostile.octotheme"));
        QVERIFY(writeFile(file, zipOf({{"theme.ini", ini(QStringLiteral("zorblat-one"), name)}})));
        QString shownDesc = desc;
        shownDesc.replace(QChar(0x2028), QLatin1Char(' ')).replace(QChar(0x2029), QLatin1Char(' '));
        QStringList bad;
        auto checkDialog = [&](QDialog *dlg, const QString &what) {
            if (!dlg) {
                bad << what + QStringLiteral(": no dialog");
                return;
            }
            (void)dlg->grab();
            bad << interpreted();
            auto text = [dlg](const char *n) {
                auto *l = dlg->findChild<QLabel *>(QLatin1String(n));
                return l ? l->text() : QStringLiteral("(none)");
            };
            if (text("themeQuestionName") != name) bad << what + QStringLiteral(" name: ") + text("themeQuestionName");
            if (text("themeQuestionAuthor") != QStringLiteral("by ") + author) bad << what + QStringLiteral(" author: ") + text("themeQuestionAuthor");
            if (text("themeQuestionDescription") != shownDesc) bad << what + QStringLiteral(" description: ") + text("themeQuestionDescription");
        };
        // the install question (with its note quoting the unknown section) and then Keep This Theme?, the real dialogs
        bool asked = false, kept = false;
        QTimer keepPoll;
        keepPoll.setInterval(50);
        int polls = 0;
        connect(&keepPoll, &QTimer::timeout, this, [&] {
            auto *keep = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if ((!keep || keep->windowTitle() != QLatin1String("Keep This Theme?")) && ++polls < 100)
                return;
            keepPoll.stop();
            checkDialog(keep, QStringLiteral("keep"));
            kept = keep;
            if (keep)
                keep->accept();
        });
        QTimer::singleShot(0, qApp, [&] {
            auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            checkDialog(dlg, QStringLiteral("install"));
            auto *notes = dlg ? dlg->findChild<QLabel *>(QStringLiteral("themeQuestionNotes")) : nullptr;
            if (!notes || !notes->text().contains(QStringLiteral("[") + section.toLower() + QStringLiteral("]")))
                bad << QStringLiteral("notes: ") + (notes ? notes->text() : QString());
            asked = dlg;
            keepPoll.start();   // the keep question comes after this one has closed: looked for by its title
            if (dlg)
                dlg->accept();
        });
        step(QStringLiteral("the install and keep questions"));
        QVERIFY(askInstallTheme(m_mw, file));
        QVERIFY(asked && kept);
        QCOMPARE(m->appliedId(), QStringLiteral("zorblat-one"));
        // the Themes page: the list row, the about text (description and version)
        m_mw->openSettings(QStringLiteral("appearance/themes"));
        auto *sd = m_mw->findChild<SettingsDialog *>();
        QVERIFY(sd);
        auto *list = sd->findChild<QTreeWidget *>(QStringLiteral("themeList"));
        QVERIFY(list);
        QTreeWidgetItem *row = nullptr;
        for (int i = 0; i < list->topLevelItemCount(); ++i)
            if (list->topLevelItem(i)->text(0).contains(kTok))
                row = list->topLevelItem(i);
        QVERIFY(row);
        list->setCurrentItem(row);
        QCoreApplication::processEvents();
        (void)sd->grab();
        QCOMPARE(row->text(0), name + QStringLiteral(" (in use)"));
        QCOMPARE(row->text(1), author);
        auto *about = sd->findChild<WrapLabel *>(QStringLiteral("themeAbout"));   // drawn with QPainter::drawText
        QVERIFY(about);
        QCOMPARE(about->text(), shownDesc + QStringLiteral("\nVersion <b>%1</b>"));
        bad << interpreted();
        sd->close();
        // both Theme menus (the tray's and the Settings button's): the name as written, "&" no shortcut mark
        (void)m_mw->settingsButtonMenu();   // made at the first click of the Settings button
        int menus = 0;
        for (QWidget *w : QApplication::allWidgets()) {
            auto *menu = qobject_cast<QMenu *>(w);
            if (!menu || menu->objectName() != QLatin1String("colorThemeMenu"))
                continue;
            emit menu->aboutToShow();
            ++menus;
            bool found = false;
            for (QAction *a : menu->actions()) {
                if (!a->text().contains(kTok))
                    continue;
                found = true;
                if (a->text() != literalMenuText(name + QStringLiteral(" (installed)")) || !QKeySequence::mnemonic(a->text()).isEmpty())
                    bad << QStringLiteral("menu: ") + a->text();
                QCOMPARE(stripMnemonics(a->text()), name + QStringLiteral(" (installed)"));
            }
            if (!found) bad << QStringLiteral("menu without the theme");
        }
        QVERIFY2(menus >= 2, qPrintable(QString::number(menus)));
        // an archive whose file name holds the markup: the error box quotes it as written
        const QByteArray archiveName = QStringLiteral("<img src=\"zorblat.png\"> &Zorblat %1\\x.png").toUtf8();
        const QString shownArchiveName = QStringLiteral("<img src=\"zorblat.png\"> &Zorblat %1\\x.png");
        const QString broken = m_dir.filePath(QStringLiteral("broken.octotheme"));
        QVERIFY(writeFile(broken, zipOf({{"theme.ini", ini(QStringLiteral("zorblat-two"), name)}, {archiveName, "x"}})));
        QString boxText;
        Qt::TextFormat boxFormat = Qt::AutoText;
        whenModal([&](QWidget *w) {
            if (auto *b = qobject_cast<QMessageBox *>(w)) {
                boxText = b->text();
                boxFormat = b->textFormat();
                (void)b->grab();
                bad << interpreted();
            }
        });
        step(QStringLiteral("the error box of a broken theme"));
        QVERIFY(!askInstallTheme(m_mw, broken));
        QVERIFY2(boxText.contains(shownArchiveName), qPrintable(boxText));
        QCOMPARE(boxFormat, Qt::PlainText);
        // the status bar notice: a theme in the menu whose file went bad before it was chosen
        QVERIFY(writeFile(m->themesDir() + QStringLiteral("/zorblat-three.octotheme"),
                          zipOf({{"theme.ini", ini(QStringLiteral("zorblat-three"), QStringLiteral("Zorblat three"))}})));
        QMenu *menu = m_mw->findChild<QMenu *>(QStringLiteral("colorThemeMenu"));
        QVERIFY(menu);
        emit menu->aboutToShow();
        QAction *three = nullptr;
        for (QAction *a : menu->actions())
            if (a->text().startsWith(QLatin1String("Zorblat three")))
                three = a;
        QVERIFY(three);
        QVERIFY(writeFile(m->themesDir() + QStringLiteral("/zorblat-three.octotheme"),
                          zipOf({{"theme.ini", ini(QStringLiteral("zorblat-three"), QStringLiteral("Zorblat three"))}, {archiveName, "y"}})));
        three->trigger();
        auto *status = m_mw->findChild<StatusBar *>();
        QVERIFY(status);
        QVERIFY2(!status->fields().isEmpty() && status->fields().constLast().contains(shownArchiveName), qPrintable(status->fields().join(QLatin1Char('|'))));
        (void)m_mw->grab();
        // back to Classic for the pictures
        QString why;
        QVERIFY(m->choose(th::classicId(), &why));
        QVERIFY(m->remove(QStringLiteral("zorblat-one"), &why));
        bad.removeDuplicates();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        QVERIFY2(accesses() == 0, qPrintable(accessText()));
    }

    void noBareSinksInTheSource()
    {
        const QString root = QStringLiteral(MX_SOURCE_DIR "/src");
        // pattern, files where it is allowed (with the reason in the comment), what to use instead, a pattern that makes
        // the line fine, files the rule is limited to (empty: every file)
        struct Rule { QRegularExpression re; QStringList allowed; const char *instead; QRegularExpression unless = {}; QStringList onlyIn = {}; };
        const QStringList chatView{QStringLiteral("ui/pages/chat_view.h"), QStringLiteral("ui/pages/chat_view.cpp")};
        const QString plainText = QStringLiteral("ui/kit/plain_text.cpp"), plainTextH = QStringLiteral("ui/kit/plain_text.h");
        const QString wizard = QStringLiteral("ui/dialogs/setup_wizard.cpp");
        const QList<Rule> rules{
            {QRegularExpression(QStringLiteral("QToolTip::showText")), {QStringLiteral("ui/kit/tips.cpp")},
             "mx::ui::tips::show() (the one function that shows a tool tip; plain text, bounded)"},
            // the Setup Wizard's page titles: a sized bold span made by RichText
            {QRegularExpression(QStringLiteral("Qt::RichText|Qt::MarkdownText")), {plainText, wizard},
             "mx::ui::RichLabel with a mx::ui::RichText made of its pieces; text from outside stays plain"},
            // a label's format: only Qt::PlainText, spelled so, on the same line (a value, a cast, a macro or a call
            // split over two lines is refused)
            {QRegularExpression(QStringLiteral("\\bset(Text|Title|SubTitle)Format\\s*\\((?!\\s*Qt::PlainText\\s*\\))")), {plainText, plainTextH, wizard},
             "setTextFormat(Qt::PlainText) or nothing (plain is the default of every label); own markup: mx::ui::RichLabel"},
            {QRegularExpression(QStringLiteral("Qt::AutoText|mightBeRichText|\\bQt::TextFormat\\b|setProperty\\(\\s*\"textFormat\"")), {plainText, plainTextH},
             "plain text (the default of every label, box and tip of OctoMX); for own markup mx::ui::RichLabel"},
            // QTextEdit / QTextBrowser read append() and setText() as rich text when it looks like it, no rule can change
            // that: the one view of outside text is ChatOutput (its interpreting calls are deleted there)
            {QRegularExpression(QStringLiteral("\\bQTextEdit\\b|\\bQTextBrowser\\b|setHtml\\(|insertHtml\\(|appendHtml\\(|setMarkdown\\(|fromHtml\\(|"
                                               "fromMarkdown\\(|QTextDocumentFragment|setSource\\(|\\bQTextDocument\\b(?!::)")),
             chatView, "QPlainTextEdit (setPlainText, appendPlainText) or ChatOutput::appendLine (plain text, links made by OctoMX)"},
            {QRegularExpression(QStringLiteral("setDefaultResourceProvider|setResourceProvider|setOpenExternalLinks\\(true|addSearchPath|setSearchPaths")), {},
             "nothing: no text of OctoMX names a resource, and ChatOutput loads none"},
            // QWizard sets the format it holds (Qt::AutoText unless told) on its title labels after the rule: the Setup
            // Wizard sets both (RichText pieces for the titles, plain sub titles)
            {QRegularExpression(QStringLiteral("\\bQWizard(Page)?\\b(?!::(FinishButton|NextButton|BackButton|CancelButton))")),
             {QStringLiteral("ui/dialogs/setup_wizard.h"), wizard},
             "the Setup Wizard's way: setTitleFormat(Qt::RichText) with RichText pieces, setSubTitleFormat(Qt::PlainText)"},
            // its titles are rich: a title is made of RichText pieces, on the same line
            {QRegularExpression(QStringLiteral("\\bsetTitle\\s*\\((?!RichText\\(\\))")), {}, "setTitle(RichText()...html()) (the titles are rich text)", {},
             {wizard}},
            {QRegularExpression(QStringLiteral("QWhatsThis|setWhatsThis|QErrorMessage")), {},
             "a tool tip (setToolTip) or a box: both are plain"},
            {QRegularExpression(QStringLiteral("\\bshowMessage\\b")), {plainText},
             "mx::ui::trayNotice() (escaped unless the notification service said it reads no markup)"},
            // a label measured before it is polished still guesses its format (Qt polishes in sizeHint, not here):
            // remove_dialogs, exist_dialogs and legal_notice measure WrapLabel (it draws plain text itself), the Hotlist
            // hint is made plain where it is created
            {QRegularExpression(QStringLiteral("(->|\\.)heightForWidth\\(")),
             {QStringLiteral("ui/dialogs/remove_dialogs.cpp"), QStringLiteral("ui/dialogs/exist_dialogs.cpp"), QStringLiteral("ui/dialogs/legal_notice.cpp"),
              QStringLiteral("ui/hotlist_pane.cpp")},
             "a layout (it polishes first), or setTextFormat(Qt::PlainText) where the label is made, then add the file here"},
            // a window title with a value: "[*]" in it would be taken as the place of the "modified" mark. The main
            // window, the remove boxes and the server dialog put only OctoMX's own words there
            {QRegularExpression(QStringLiteral("setWindowTitle\\((?!(tr|QObject::tr|QStringLiteral)\\(\"[^\"]*\"\\)\\))")),
             {QStringLiteral("ui/main_window.cpp"), QStringLiteral("ui/dialogs/remove_dialogs.cpp"), QStringLiteral("ui/dialogs/simple_dialogs.cpp")},
             "mx::ui::literalTitle() around a title with outside text", QRegularExpression(QStringLiteral("literalTitle\\(|windowTitleFor\\(|"
                                                                                      "\\?\\s*(QObject::)?tr\\(\"[^\"]*\"\\)\\s*:\\s*(QObject::)?tr\\(\"[^\"]*\"\\)\\);"))},
            {QRegularExpression(QStringLiteral("setWindowFilePath|setProperty\\(\\s*\"windowTitle\"")), {},
             "setWindowTitle(literalTitle(...))"},
            // the tip of an item comes from the model (tips::itemTip shows Qt::ToolTipRole, bounded and plain): a delegate's
            // own helpEvent would never be called
            {QRegularExpression(QStringLiteral("\\bhelpEvent\\b")), {}, "the model's Qt::ToolTipRole (shown by tips::show through installToolTipWrapper)"},
        };
        auto caught = [&rules](const QString &rel, const QString &code) -> const Rule * {
            for (const Rule &r : rules)
                if ((r.onlyIn.isEmpty() || r.onlyIn.contains(rel)) && code.contains(r.re) && !r.allowed.contains(rel) &&
                    (r.unless.pattern().isEmpty() || !code.contains(r.unless)))
                    return &r;
            return nullptr;
        };
        // a source without its comments, line by line: string and character literals (also raw strings) are kept as
        // they are, a "//" or "/*" inside one is not a comment
        auto codeLines = [](const QStringList &lines) {
            QStringList out;
            bool block = false;      // inside /* ... */
            QString rawEnd;          // inside a raw string: its end ")delim\""
            for (const QString &line : lines) {
                QString code;
                for (qsizetype i = 0; i < line.size();) {
                    if (block) {
                        const qsizetype e = line.indexOf(QLatin1String("*/"), i);
                        if (e < 0) { i = line.size(); break; }
                        block = false;
                        code += QLatin1Char(' ');
                        i = e + 2;
                        continue;
                    }
                    if (!rawEnd.isEmpty()) {
                        const qsizetype e = line.indexOf(rawEnd, i);
                        if (e < 0) { code += line.mid(i); i = line.size(); break; }
                        code += line.mid(i, e + rawEnd.size() - i);
                        i = e + rawEnd.size();
                        rawEnd.clear();
                        continue;
                    }
                    const QChar c = line.at(i);
                    const QChar prev = i > 0 ? line.at(i - 1) : QChar();
                    if (c == QLatin1Char('/') && line.mid(i, 2) == QLatin1String("//"))
                        break;
                    if (c == QLatin1Char('/') && line.mid(i, 2) == QLatin1String("/*")) {
                        block = true;
                        i += 2;
                        continue;
                    }
                    // a raw string: R"delim( ... )delim" (also u8R, uR, UR, LR)
                    if (c == QLatin1Char('"') && prev == QLatin1Char('R')) {
                        qsizetype t = i - 1;
                        while (t > 0 && (line.at(t - 1).isLetterOrNumber() || line.at(t - 1) == QLatin1Char('_')))
                            --t;
                        static const QStringList prefixes{QStringLiteral("R"), QStringLiteral("u8R"), QStringLiteral("uR"), QStringLiteral("UR"), QStringLiteral("LR")};
                        const qsizetype open = line.indexOf(QLatin1Char('('), i);
                        if (prefixes.contains(line.mid(t, i - t)) && open > i) {
                            rawEnd = QLatin1Char(')') + line.mid(i + 1, open - i - 1) + QLatin1Char('"');
                            code += line.mid(i, open + 1 - i);
                            i = open + 1;
                            continue;
                        }
                    }
                    // a string or a character literal ("'" after a digit or a letter is a digit separator or a suffix)
                    if (c == QLatin1Char('"') || (c == QLatin1Char('\'') && !(prev.isLetterOrNumber() || prev == QLatin1Char('_')))) {
                        qsizetype j = i + 1;
                        while (j < line.size() && line.at(j) != c)
                            j += line.at(j) == QLatin1Char('\\') ? 2 : 1;
                        code += line.mid(i, j + 1 - i);
                        i = j + 1;
                        continue;
                    }
                    code += c;
                    ++i;
                }
                out << code;
            }
            return out;
        };
        // the rules themselves: each of these lines in a new file is caught, each of the second list passes
        const QString sample = QStringLiteral("ui/pages/new_page.cpp");
        auto caughtIn = [&](const QStringList &lines) {
            for (const QString &l : codeLines(lines))
                if (caught(sample, l))
                    return true;
            return false;
        };
        for (const char *line : {"auto *v = new QTextBrowser(this);", "QTextEdit *m_log = nullptr;", "m_view->document()->setHtml(name);",
                                 "c.insertHtml(t);", "m_edit->appendHtml(t);", "auto f = QTextDocumentFragment::fromHtml(t);", "b->setSource(url);",
                                 "l->setTextFormat(Qt::TextFormat(1));", "l->setTextFormat(Qt::AutoText);", "QTextDocument doc;",
                                 "auto *d = new QTextDocument(this);", "icon->showMessage(title, body);", "const int h = l->heightForWidth(w);",
                                 "setWindowTitle(tr(\"%1 - Browse\").arg(name));", "setWindowTitle(name);", "QToolTip::showText(p, t);",
                                 "QWhatsThis::showText(p, t);", "auto *w = new QWizard(this);", "l->setTextFormat(Qt::RichText);",
                                 "QTextDocument::setDefaultResourceProvider(f);", "b->setOpenExternalLinks(true);",
                                 // the reviewer's evasions of round 2 (build/review/scripts/source_check_evasions.py)
                                 "l->setTextFormat(Qt::TextFormat::RichText);", "l->setTextFormat(static_cast<Qt::TextFormat>(1));",
                                 "l->setTextFormat(Qt::TextFormat{1});", "l->setProperty(\"textFormat\", 1);",
                                 "const auto u = QStringLiteral(\"https://x\"); l->setTextFormat(Qt::RichText);",
                                 "auto *v = new QWidget; auto h = QStringLiteral(\"http://a\"); auto *b = new QTextBrowser(v);",
                                 "QTextDocument *m_doc = nullptr;", "using QToolTip::showText; showText(p, name);", "l->setTextFormat(MX_RICH);",
                                 "auto f = &QSystemTrayIcon::showMessage; (icon->*f)(t, name, QSystemTrayIcon::Information, 5000);",
                                 "setWindowFilePath(name);", "setProperty(\"windowTitle\", name);",
                                 // more of the same kind
                                 "l->setTextFormat(fmt);", "x = QStringLiteral(\"a//b\"); y = '/'; b->setHtml(t);", "s = R\"(//)\"; b->setHtml(t);",
                                 "c = '\"'; QToolTip::showText(p, t);", "/* a */ QToolTip::showText(p, t); /* b */",
                                 "bool helpEvent(QHelpEvent *e, QAbstractItemView *v, const QStyleOptionViewItem &o, const QModelIndex &i) override;",
                                 "w->setSubTitleFormat(Qt::AutoText);"})
            QVERIFY2(caughtIn({QString::fromLatin1(line)}), line);
        // over two lines
        QVERIFY(caughtIn({QStringLiteral("l->setTextFormat(Qt::"), QStringLiteral("                  RichText);")}));
        QVERIFY(caughtIn({QStringLiteral("const char *s = \"/*\";"), QStringLiteral("auto *b = new QTextBrowser(this);")}));
        QVERIFY(caughtIn({QStringLiteral("auto s = R\"x(a \" /* b)x\";"), QStringLiteral("auto *b = new QTextBrowser(this);")}));
        for (const char *line : {"setWindowTitle(tr(\"Settings\"));", "m_text->appendPlainText(line);", "setWindowTitle(literalTitle(t));",
                                 "d->setWindowTitle(a ? tr(\"Add\") : tr(\"Change\"));", "auto *e = new QPlainTextEdit(this);",
                                 "l->setTextFormat(Qt::PlainText);", "list.append(x);", "if (QAbstractButton *f = wz->button(QWizard::FinishButton))",
                                 "auto u = QStringLiteral(\"https://x\"); // a QTextBrowser in a comment", "int a = 1'000'000; // QTextEdit",
                                 "/* QTextEdit */ int x = 0;", "x = 1; /* QToolTip::showText */ y = 2;", "auto *l = new RichLabel(RichText().text(t), this);"})
            QVERIFY2(!caughtIn({QString::fromLatin1(line)}), line);
        QVERIFY(!caughtIn({QStringLiteral("int a; /* the old QTextEdit"), QStringLiteral("   QToolTip::showText(p, t) is gone */ int b;")}));
        // the title rule is the Setup Wizard's only
        QVERIFY(caught(wizard, QStringLiteral("p->setTitle(name);")));
        QVERIFY(!caught(wizard, QStringLiteral("p->setTitle(RichText().sized(title, fontPx(13), true).html());")));
        QVERIFY(!caught(sample, QStringLiteral("box->setTitle(tr(\"Folders\"));")));
        QStringList bad;
        int files = 0;
        QDirIterator it(root, {QStringLiteral("*.cpp"), QStringLiteral("*.h"), QStringLiteral("*.mm")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            const QString rel = QDir(root).relativeFilePath(path);
            if (!rel.startsWith(QLatin1String("ui/")) && !rel.startsWith(QLatin1String("app/")))
                continue;
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadOnly));
            ++files;
            const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
            const QStringList code = codeLines(lines);
            for (int i = 0; i < code.size(); ++i)
                if (const Rule *r = caught(rel, code.at(i)))
                    bad << QStringLiteral("src/%1:%2: %3\n    use %4").arg(rel, QString::number(i + 1), lines.at(i).trimmed(), QString::fromLatin1(r->instead));
        }
        qInfo("%d files of src/ui and src/app read", files);
        QVERIFY(files > 100);
        QVERIFY2(bad.isEmpty(), qPrintable(QStringLiteral("text from outside must never be interpreted:\n") + bad.join(QLatin1Char('\n'))));
    }

    // the tips, labels and boxes of 5.15 for ordinary texts (pictures with MX_ISS13_SHOTS, compared against main)
    void ordinaryPictures()
    {
        if (m_shots.isEmpty())
            QSKIP("MX_ISS13_SHOTS not set");
        const double was = uiScale();
        const QString longName = QStringLiteral("big_buck_bunny_1080p_h264_surround_sound_open_movie_project_blender_foundation_2008_final_cut.mov");
        m_net->cannedHits = {hit(longName, 928670754, QStringLiteral("Open Movies/Blender Foundation/") + longName, QStringLiteral("Quorvi")),
                             hit(QStringLiteral("ubuntu-24.04-desktop-amd64.iso"), 6114656256LL, QString(), QStringLiteral("Quorvi"))};
        for (const double f : {1.0, 1.25}) {
            setUiScale(f);
            installClassicLook(qApp);
            auto *mw = new MainWindow(m_core);
            mw->resize(S(1024), S(689));
            mw->show();
            QVERIFY(QTest::qWaitForWindowExposed(mw));
            mw->startSearch(QStringLiteral("bunny"));
            MxListView *v = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT((v = searchList(mw)) && v->model()->rowCount() >= 2, 10000);
            QStringList bad;
            for (int r = 0; r < v->model()->rowCount(); ++r) {
                const QString name = v->model()->index(r, 0).data().toString();
                hover(v, v->model()->index(r, 0), &bad);
                shot(visibleTip(), name.startsWith(QLatin1String("big")) ? QStringLiteral("tip-long-name") : QStringLiteral("tip-short-name"));
                QToolTip::hideText();
                QTest::qWait(400);
            }
            // a long tip of a button: wrapped below it (several lines)
            if (auto *b = mw->findChild<QAbstractButton *>(QStringLiteral("btnSettings")); b && !b->toolTip().isEmpty()) {
                QHelpEvent he(QEvent::ToolTip, QPoint(5, 5), b->mapToGlobal(QPoint(5, 5)));
                QApplication::sendEvent(b, &he);
                shot(visibleTip(), QStringLiteral("tip-multiline"));
                QToolTip::hideText();
                QTest::qWait(400);
            }
            {
                FileDownloadDialog d(hit(QStringLiteral("ubuntu-24.04-desktop-amd64.iso"), 6114656256LL), {}, m_dir.filePath(QStringLiteral("incomplete")), mw,
                                     m_core->settings());
                d.show();
                QCoreApplication::processEvents();
                shot(&d, QStringLiteral("label-file-download"));
            }
            {
                QList<BundleFile> files{{QStringLiteral("Sintel/sintel-2048-surround.mp4"), 1000, 0}, {QStringLiteral("Sintel/sintel.srt"), 10, 1}};
                BundleFilesDialog d(QStringLiteral("Sintel (open movie)"), files, {0, 1}, mw);
                d.show();
                QCoreApplication::processEvents();
                shot(&d, QStringLiteral("label-bundle"));
            }
            step(QStringLiteral("pictures of the boxes"));
            whenModal([this](QWidget *m) { shot(m, QStringLiteral("box-message")); });
            SettingsBinder::message(mw, QStringLiteral("OctoMX"), QStringLiteral("The file debian-12.8.0-amd64-netinst.iso could not be read.\n\nCheck the folder."));
            whenModal([this](QWidget *m) { shot(m, QStringLiteral("box-question")); });
            SettingsBinder::ask(mw, QStringLiteral("OctoMX"), QStringLiteral("Delete ubuntu-24.04-desktop-amd64.iso from the disk?"),
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            shot(mw, QStringLiteral("main-window"));
            delete mw;
        }
        setUiScale(was);
        installClassicLook(qApp);
    }
};

int main(int argc, char **argv)
{
#ifdef ISS13_DBUS
    QTemporaryDir busDir;
    if (qEnvironmentVariableIntValue("MX_ISS13_NOBUS") == 1)
        qputenv("DBUS_SESSION_BUS_ADDRESS", "disabled:");   // trayNoticeWithoutBus: a run without any session bus
    else
        startPrivateBus(busDir.path());
#endif
    SourceWatch watch;
    // a first application object with the rule, gone before the test's own one is made at the same address: the
    // rule must still come to the second one (a check by address would skip it)
    std::optional<QApplication> app;
    app.emplace(argc, argv);
    installPlainTextRule(&*app);
    const void *first = &*app;
    app.reset();
    app.emplace(argc, argv);
    if (&*app != first)
        qWarning("the second application object is not at the address of the first");
    installClassicLook(&*app);
    int rc = 0;
    {
        TstIss13 t;
        rc = QTest::qExec(&t, argc, argv);
    }
    app.reset();
#ifdef ISS13_DBUS
    stopPrivateBus();
#endif
    return rc;
}

#include "tst_iss13.moc"
