// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX core: SQLite database <profile>/octomx.db (winmx.db in a legacy profile; QtSql, WAL, foreign keys, migrations).
//
// Threading model: the Database object and its main connection live on the main thread; every
// DAO (core/dao.h) uses that connection. Statements are small and indexed (WAL, synchronous=NORMAL),
// so they take well under a millisecond. Frequent writes (download progress, statistics, hash
// results) go through deferWrite(): they are queued and executed ~200 ms later, [freeze-611] in slices of about
// 8 ms of the main thread, one transaction each, in their order (all at once on flush()/close()). Worker threads that need to READ (e.g. the library
// scanner looking up the hash cache) open their own connection with openThreadConnection().
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QTimer>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlQuery>

#include "mx/profile_clock.h"

#include <functional>

namespace mx {

class Database : public QObject {
    Q_OBJECT
public:
    explicit Database(QObject *parent = nullptr);
    ~Database() override;

    // creates + migrates. [safe-1] A damaged file (a torn write, a disk that lied, the file is not a
    // database) is kept aside as <path>.bad and the last good copy (<path>.bak, written by every
    // close()) is taken instead, else a new database: recovered() says what happened.
    bool open(const QString &path, QString *error = nullptr);
    void close();                                               // flushes deferred writes; [safe-1] refreshes <path>.bak
    enum Recovery { NotNeeded = 0, FromBackup = 1, Fresh = 2 };
    Recovery recovered() const { return m_recovered; }
    bool isOpen() const;
    QString path() const { return m_path; }
    QSqlDatabase db() const;                                    // main-thread connection

    int schemaVersion() const;                                  // PRAGMA user_version
    static int latestSchemaVersion();

    // Run fn inside a transaction (commit if it returns true, roll back otherwise).
    bool transaction(const std::function<bool(QSqlDatabase &)> &fn);
    // Queue a write; the queued writes run 200 ms later, in slices (see above).
    void deferWrite(const std::function<void(QSqlDatabase &)> &fn);
    void flush();                                               // run queued writes now (all of them)
    static constexpr int kSliceMs = 8;                          // [freeze-611] a slice of the timer's flush
    // [freeze-611] While busy() says so, the timer's slices wait, each queue at most kWaitMaxMs: the window sets it to
    // "a menu or popup is open" (on X11 an open menu holds the pointer and keyboard of the whole desktop, so a wait for
    // the disk then freezes every program). flush() and close() do not wait.
    void setWaitWhile(std::function<bool()> busy) { m_waitWhile = std::move(busy); }
    static constexpr int kWaitMaxMs = 10000;
    // [audit-611] the clock of this profile (mx/profile_clock.h): kept in kv "profileClock", written every hour and
    // at the close
    const ProfileClock &clock() const { return m_clock; }
    void saveClock();

    // Prepare + bind positional values + exec on the main connection. Logs failures.
    QSqlQuery exec(const QString &sql, const QVariantList &binds = {}, bool *ok = nullptr) const;

    // A separate connection for the calling (worker) thread. Close it with closeThreadConnection()
    // before the thread ends. Returns an invalid QSqlDatabase on failure.
    static QSqlDatabase openThreadConnection(const QString &dbPath, const QString &connectionName);
    static void closeThreadConnection(const QString &connectionName);

signals:
    void opened();

private:
    bool migrate(QString *error);
    bool openOnce(const QString &path, QString *error);   // [safe-1]
    bool healthy(QString *why);
    void closeConnection(bool backup);
    void flushSome(int sliceMs);   // [freeze-611] < 0: everything
    void onFlushTimer();           // [freeze-611]
    Recovery m_recovered = NotNeeded;
    QString m_path;
    QString m_conn;
    QList<std::function<void(QSqlDatabase &)>> m_pending;
    QTimer m_flushTimer;
    std::function<bool()> m_waitWhile;   // [freeze-611]
    QElapsedTimer m_waitingSince;
    bool m_waitLogged = false;
    ProfileClock m_clock;        // [audit-611]
    QTimer m_clockTimer;
};

} // namespace mx
