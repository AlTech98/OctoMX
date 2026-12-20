// SPDX-License-Identifier: GPL-3.0-or-later
// [hash-612] What the system says about a disk, this process's own traffic and memory (mx/disk_load.h).
// Everything here is read without rights; where a part is missing (an old kernel, counters turned off by a
// policy, a file system on a network) it says so and the controller falls back to the read time.
#include "mx/disk_load.h"

#include <QtCore/QByteArray>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QHash>

#include <mutex>

#if defined(Q_OS_WIN)
#include <qt_windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <winioctl.h>
#include <vector>
#elif defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <libproc.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>
#elif defined(Q_OS_LINUX)
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <cstdio>
#include <cstring>
#endif

namespace mx {

namespace {

#if defined(Q_OS_LINUX)
QByteArray readSmall(const char *path)
{
    // procfs and sysfs files: one read; QFile is too slow for the few hundred bytes read twice a second
    FILE *f = std::fopen(path, "re");
    if (!f) return {};
    char buf[16384];
    const size_t n = std::fread(buf, 1, sizeof buf, f);
    std::fclose(f);
    return QByteArray(buf, qsizetype(n));
}

QByteArray sysText(const QString &path)
{
    return readSmall(QFile::encodeName(path).constData()).trimmed();
}

class LinuxDisks final : public DiskSystem {
public:
    Disk diskOf(const QString &path) override
    {
        struct stat st {};
        if (::stat(QFile::encodeName(path).constData(), &st) != 0) return unknown(QStringLiteral("?"));
        std::lock_guard<std::mutex> l(m_mutex);
        const auto it = m_byDev.constFind(quint64(st.st_dev));
        if (it != m_byDev.cend()) return it.value();
        Disk d = map(path, st.st_dev);
        m_byDev.insert(quint64(st.st_dev), d);
        return d;
    }

    bool counters(const Disk &disk, DiskCounters *out) override
    {
        if (!disk.counters) return false;
        // "   8       0 sda 1234 ..." : major minor name, then reads, merged, sectors read, ms, writes, merged,
        // sectors written, ms ... (sectors of 512 bytes whatever the disk's own size)
        const QByteArray all = readSmall("/proc/diskstats");
        unsigned maj = 0, min = 0;
        if (std::sscanf(disk.key.toLatin1().constData(), "%u:%u", &maj, &min) != 2) return false;
        for (const QByteArray &line : all.split('\n')) {
            unsigned a = 0, b = 0;
            char name[64];
            unsigned long long rd = 0, rm = 0, rs = 0, rt = 0, wr = 0, wm = 0, ws = 0;
            if (std::sscanf(line.constData(), " %u %u %63s %llu %llu %llu %llu %llu %llu %llu", &a, &b, name, &rd, &rm, &rs, &rt, &wr,
                            &wm, &ws) != 10)
                continue;
            if (a != maj || b != min) continue;
            out->readOps = rd;
            out->readBytes = quint64(rs) * 512;
            out->writeOps = wr;
            out->writeBytes = quint64(ws) * 512;
            return true;
        }
        return false;   // the disk was taken away
    }

    bool ownBytes(quint64 *read, quint64 *written) override
    {
        // bytes that reached the storage layer for this process (all threads): read when asked for, written when
        // a page became dirty. Missing without the kernel's task I/O accounting
        const QByteArray io = readSmall("/proc/self/io");
        qint64 r = -1, w = -1, cancelled = 0;
        for (const QByteArray &line : io.split('\n')) {
            if (line.startsWith("read_bytes:")) r = line.mid(11).trimmed().toLongLong();
            else if (line.startsWith("write_bytes:")) w = line.mid(12).trimmed().toLongLong();
            else if (line.startsWith("cancelled_write_bytes:")) cancelled = line.mid(22).trimmed().toLongLong();
        }
        if (r < 0 || w < 0) return false;
        *read = quint64(r);
        *written = quint64(qMax<qint64>(0, w - cancelled));
        return true;
    }

    bool memoryShort() override
    {
        // the share of time some task waited for memory in the last 10 s, where the kernel counts it. Not the pages
        // waiting to be written: on a computer with much memory gigabytes of them are normal (4 GB measured here
        // beside builds), and others' writing shows in the disk's counters anyway
        const QByteArray psi = readSmall("/proc/pressure/memory");
        const int at = psi.indexOf("avg10=");
        if (at >= 0) return psi.mid(at + 6, 8).split(' ').value(0).toDouble() > 10.0;
        // a kernel without it (psi=0): less than 5 % of the memory is available
        qint64 total = 0, available = -1;
        for (const QByteArray &line : readSmall("/proc/meminfo").split('\n')) {
            if (line.startsWith("MemTotal:")) total = line.simplified().split(' ').value(1).toLongLong();
            else if (line.startsWith("MemAvailable:")) available = line.simplified().split(' ').value(1).toLongLong();
        }
        return total > 0 && available >= 0 && available * 20 < total;
    }

private:
    static Disk unknown(const QString &key, const QString &kind = QStringLiteral("unknown"))
    {
        Disk d;
        d.key = key;
        d.kind = kind;
        return d;
    }

    // /sys/dev/block/M:m of a partition, dm-crypt or one-disk LVM: down to the whole disk below. Several disks
    // below (RAID, a pool): empty
    static QString wholeDisk(QString sys)
    {
        for (int depth = 0; depth < 6; ++depth) {
            if (QFileInfo::exists(sys + QStringLiteral("/partition"))) {
                sys = QFileInfo(sys).absolutePath();
                continue;
            }
            const QStringList slaves = QDir(sys + QStringLiteral("/slaves")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
            if (slaves.isEmpty()) return sys;
            if (slaves.size() > 1) return QString();
            sys = QFileInfo(sys + QStringLiteral("/slaves/") + slaves.first()).canonicalFilePath();
            if (sys.isEmpty()) return QString();
        }
        return QString();
    }

    // the device a file system lies on where st_dev is not one (btrfs, and every file system without a block
    // device of its own): the source of the mount the path is in, when it is a block device
    static bool deviceOfMount(const QString &path, dev_t *dev, QString *fsType)
    {
        const QString canon = QFileInfo(path).canonicalFilePath();
        if (canon.isEmpty()) return false;
        int best = -1;
        QByteArray source;
        for (const QByteArray &line : readSmall("/proc/self/mountinfo").split('\n')) {
            // 36 35 0:45 /sub /mnt/point rw,... shared:1 - btrfs /dev/sdb1 rw,...
            const QList<QByteArray> f = line.split(' ');
            const int dash = f.indexOf("-");
            if (f.size() < 5 || dash < 0 || dash + 2 >= f.size()) continue;
            QString point = QString::fromUtf8(f[4]);
            point.replace(QLatin1String("\\040"), QLatin1String(" "));
            const bool inside = canon == point || canon.startsWith(point.endsWith(QLatin1Char('/')) ? point : point + QLatin1Char('/'));
            if (!inside || point.size() <= best) continue;
            best = int(point.size());
            *fsType = QString::fromUtf8(f[dash + 1]);
            source = f[dash + 2];
        }
        struct stat st {};
        if (best < 0 || !source.startsWith("/dev/") || ::stat(source.constData(), &st) != 0 || !S_ISBLK(st.st_mode)) return false;
        *dev = st.st_rdev;
        return true;
    }

    static Disk map(const QString &path, dev_t dev)
    {
        const QString own = QStringLiteral("%1:%2").arg(major(dev)).arg(minor(dev));
        QString fsType;
        if (major(dev) == 0 && !deviceOfMount(path, &dev, &fsType)) {
            static const QStringList net = {QStringLiteral("nfs"), QStringLiteral("nfs4"), QStringLiteral("cifs"), QStringLiteral("smb3"),
                                            QStringLiteral("smbfs"), QStringLiteral("9p"), QStringLiteral("afs"), QStringLiteral("ceph"),
                                            QStringLiteral("sshfs"), QStringLiteral("fuse.sshfs"), QStringLiteral("davfs")};
            return unknown(QStringLiteral("fs:") + own, net.contains(fsType) ? QStringLiteral("network") : QStringLiteral("unknown"));
        }
        const QString sys = wholeDisk(QFileInfo(QStringLiteral("/sys/dev/block/%1:%2").arg(major(dev)).arg(minor(dev))).canonicalFilePath());
        const QString devText = sysText(sys + QStringLiteral("/dev"));
        if (sys.isEmpty() || devText.isEmpty()) return unknown(QStringLiteral("fs:") + own);
        Disk d;
        d.key = devText;   // "8:0" of the whole disk
        const QString name = QFileInfo(sys).fileName();
        if (sys.contains(QLatin1String("/usb"))) d.kind = QStringLiteral("usb");
        else if (sysText(sys + QStringLiteral("/queue/rotational")) == "1") d.kind = QStringLiteral("hdd");
        else if (name.startsWith(QLatin1String("nvme"))) d.kind = QStringLiteral("nvme");
        else if (name.startsWith(QLatin1String("sd")) || name.startsWith(QLatin1String("mmcblk")) || name.startsWith(QLatin1String("vd")))
            d.kind = QStringLiteral("ssd");
        else d.kind = QStringLiteral("unknown");   // loop, zram, a virtual disk of some layer
        // "mq-deadline [none] kyber": the one in brackets
        const QByteArray sched = sysText(sys + QStringLiteral("/queue/scheduler"));
        const int open = sched.indexOf('['), close = sched.indexOf(']');
        d.scheduler = open >= 0 && close > open ? QString::fromLatin1(sched.mid(open + 1, close - open - 1))
                                                : QString::fromLatin1(sched.split(' ').value(0));
        d.counters = true;
        return d;
    }

    std::mutex m_mutex;
    QHash<quint64, Disk> m_byDev;   // a disk is looked up once per file system
};
#endif

#if defined(Q_OS_WIN)
// The PhysicalDisk counters by their English names, which every language of Windows knows
// (PdhAddEnglishCounterW); their raw values are running totals. Turned off by a policy or a broken registry:
// the query fails and the controller uses the read time.
// [hash-613] pdh.dll is loaded from the system folder at the first use of the counters (only while hashing by the
// disk is on), never at the program's start; not there or not loadable: no counters, the read time decides. It was
// a load-time import before: every start loaded it, and a Windows without it would not have started the program.
class WinDisks final : public DiskSystem {
public:
    explicit WinDisks(std::wstring pdhName = L"pdh.dll") : m_pdhName(std::move(pdhName)) {}
    ~WinDisks() override
    {
        if (m_query) m_pdh.closeQuery(m_query);
    }

    Disk diskOf(const QString &path) override
    {
        Disk d;
        d.kind = QStringLiteral("unknown");
        wchar_t volPath[MAX_PATH] = {};
        const std::wstring p = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdWString();
        if (!GetVolumePathNameW(p.c_str(), volPath, MAX_PATH)) {
            d.key = QStringLiteral("?");
            return d;
        }
        d.key = QStringLiteral("vol:") + QString::fromWCharArray(volPath);
        if (GetDriveTypeW(volPath) == DRIVE_REMOTE) {
            d.kind = QStringLiteral("network");
            return d;
        }
        {
            std::lock_guard<std::mutex> l(m_mutex);
            const auto it = m_byVolume.constFind(d.key);
            if (it != m_byVolume.cend()) return it.value();
        }
        wchar_t volName[MAX_PATH] = {};
        int number = -1;
        if (GetVolumeNameForVolumeMountPointW(volPath, volName, MAX_PATH)) {
            std::wstring v(volName);
            if (!v.empty() && v.back() == L'\\') v.pop_back();   // the volume itself, not its root folder
            HANDLE h = CreateFileW(v.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                std::vector<char> buf(sizeof(VOLUME_DISK_EXTENTS) + 8 * sizeof(DISK_EXTENT));
                DWORD got = 0;
                if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf.data(), DWORD(buf.size()), &got, nullptr)) {
                    const auto *e = reinterpret_cast<const VOLUME_DISK_EXTENTS *>(buf.data());
                    if (e->NumberOfDiskExtents == 1) number = int(e->Extents[0].DiskNumber);   // a volume over several disks: none
                }
                CloseHandle(h);
            }
        }
        if (number >= 0) {
            d.key = QString::number(number);
            d.counters = true;
            const std::wstring drive = L"\\\\.\\PhysicalDrive" + std::to_wstring(number);
            HANDLE h = CreateFileW(drive.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                STORAGE_PROPERTY_QUERY q {};
                q.PropertyId = StorageDeviceSeekPenaltyProperty;
                q.QueryType = PropertyStandardQuery;
                DEVICE_SEEK_PENALTY_DESCRIPTOR seek {};
                DWORD got = 0;
                const bool knowsSeek = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &seek, sizeof seek, &got, nullptr)
                                       && got >= sizeof seek;
                q.PropertyId = StorageDeviceProperty;
                char buf[1024] = {};
                const bool knowsBus = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf, &got, nullptr)
                                      && got >= sizeof(STORAGE_DEVICE_DESCRIPTOR);
                const STORAGE_BUS_TYPE bus = knowsBus ? reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR *>(buf)->BusType : BusTypeUnknown;
                if (bus == BusTypeUsb) d.kind = QStringLiteral("usb");
                else if (knowsSeek && seek.IncursSeekPenalty) d.kind = QStringLiteral("hdd");
                else if (bus == BusTypeNvme) d.kind = QStringLiteral("nvme");
                else if (knowsSeek) d.kind = QStringLiteral("ssd");
                CloseHandle(h);
            }
        }
        std::lock_guard<std::mutex> l(m_mutex);
        m_byVolume.insert(QStringLiteral("vol:") + QString::fromWCharArray(volPath), d);
        return d;
    }

    bool counters(const Disk &disk, DiskCounters *out) override
    {
        if (!disk.counters) return false;
        std::lock_guard<std::mutex> l(m_mutex);
        if (!m_query && !m_failed) {
            m_failed = !loadPdh()
                       || m_pdh.openQuery(nullptr, 0, &m_query) != ERROR_SUCCESS
                       || m_pdh.addEnglishCounter(m_query, L"\\PhysicalDisk(*)\\Disk Read Bytes/sec", 0, &m_c[0]) != ERROR_SUCCESS
                       || m_pdh.addEnglishCounter(m_query, L"\\PhysicalDisk(*)\\Disk Write Bytes/sec", 0, &m_c[1]) != ERROR_SUCCESS
                       || m_pdh.addEnglishCounter(m_query, L"\\PhysicalDisk(*)\\Disk Reads/sec", 0, &m_c[2]) != ERROR_SUCCESS
                       || m_pdh.addEnglishCounter(m_query, L"\\PhysicalDisk(*)\\Disk Writes/sec", 0, &m_c[3]) != ERROR_SUCCESS;
            if (m_failed && m_query) {
                m_pdh.closeQuery(m_query);
                m_query = nullptr;
            }
        }
        if (!m_query || m_pdh.collectQueryData(m_query) != ERROR_SUCCESS) return false;
        // instances are "0 C:", "1 D: E:", "_Total": the disk's number first
        const std::wstring prefix = disk.key.toStdWString();
        quint64 v[4] = {};
        for (int i = 0; i < 4; ++i) {
            DWORD size = 0, count = 0;
            if (m_pdh.getRawCounterArray(m_c[i], &size, &count, nullptr) != PDH_STATUS(PDH_MORE_DATA) || size == 0) return false;
            std::vector<char> buf(size);
            auto *items = reinterpret_cast<PDH_RAW_COUNTER_ITEM_W *>(buf.data());
            if (m_pdh.getRawCounterArray(m_c[i], &size, &count, items) != ERROR_SUCCESS) return false;
            bool found = false;
            for (DWORD k = 0; k < count && !found; ++k) {
                const std::wstring name = items[k].szName ? items[k].szName : L"";
                if (name.compare(0, prefix.size(), prefix) == 0 && (name.size() == prefix.size() || name[prefix.size()] == L' ')) {
                    v[i] = quint64(items[k].RawValue.FirstValue);
                    found = true;
                }
            }
            if (!found) return false;   // the disk was taken away
        }
        out->readBytes = v[0];
        out->writeBytes = v[1];
        out->readOps = v[2];
        out->writeOps = v[3];
        return true;
    }

    bool ownBytes(quint64 *read, quint64 *written) override
    {
        // every read and write of the process: also those the cache answered, also its sockets (so others' use of
        // the disk is rather underestimated by what this program moves, never overestimated)
        IO_COUNTERS io {};
        if (!GetProcessIoCounters(GetCurrentProcess(), &io)) return false;
        *read = io.ReadTransferCount;
        *written = io.WriteTransferCount;
        return true;
    }

    bool memoryShort() override
    {
        MEMORYSTATUSEX m {};
        m.dwLength = sizeof m;
        return GlobalMemoryStatusEx(&m) && m.dwMemoryLoad >= 90;
    }

private:
    template <typename F>
    static bool resolve(HMODULE dll, const char *name, F *out)
    {
        *out = reinterpret_cast<F>(reinterpret_cast<void *>(GetProcAddress(dll, name)));
        return *out != nullptr;
    }

    // under m_mutex; once: a failure is kept (m_failed), the library stays loaded for the process's life
    bool loadPdh()
    {
        HMODULE dll = LoadLibraryExW(m_pdhName.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return false;
        if (!resolve(dll, "PdhOpenQueryW", &m_pdh.openQuery) || !resolve(dll, "PdhAddEnglishCounterW", &m_pdh.addEnglishCounter)
            || !resolve(dll, "PdhCollectQueryData", &m_pdh.collectQueryData)
            || !resolve(dll, "PdhGetRawCounterArrayW", &m_pdh.getRawCounterArray) || !resolve(dll, "PdhCloseQuery", &m_pdh.closeQuery)) {
            FreeLibrary(dll);
            m_pdh = {};
            return false;
        }
        return true;
    }

    struct Pdh {
        decltype(&PdhOpenQueryW) openQuery = nullptr;
        decltype(&PdhAddEnglishCounterW) addEnglishCounter = nullptr;
        decltype(&PdhCollectQueryData) collectQueryData = nullptr;
        decltype(&PdhGetRawCounterArrayW) getRawCounterArray = nullptr;
        decltype(&PdhCloseQuery) closeQuery = nullptr;
    };

    const std::wstring m_pdhName;
    Pdh m_pdh;
    std::mutex m_mutex;
    QHash<QString, Disk> m_byVolume;
    PDH_HQUERY m_query = nullptr;
    PDH_HCOUNTER m_c[4] = {};
    bool m_failed = false;
};
#endif

#if defined(Q_OS_MACOS)
QString cfString(CFTypeRef v)
{
    if (!v || CFGetTypeID(v) != CFStringGetTypeID()) return {};
    char buf[256] = {};
    return CFStringGetCString(CFStringRef(v), buf, sizeof buf, kCFStringEncodingUTF8) ? QString::fromUtf8(buf) : QString();
}

quint64 cfNumber(CFDictionaryRef d, const char *key)
{
    CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    const void *v = CFDictionaryGetValue(d, k);
    CFRelease(k);
    SInt64 n = 0;
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue(CFNumberRef(v), kCFNumberSInt64Type, &n);
    return quint64(n);
}

// The statistics iostat reads: of the IOBlockStorageDriver below the volume's media (APFS volumes lie on a
// container on a partition on the disk: up the service plane until there is one)
class MacDisks final : public DiskSystem {
public:
    Disk diskOf(const QString &path) override
    {
        Disk d;
        d.kind = QStringLiteral("unknown");
        struct statfs fs {};
        if (::statfs(QFile::encodeName(path).constData(), &fs) != 0) {
            d.key = QStringLiteral("?");
            return d;
        }
        const QByteArray from(fs.f_mntfromname);
        d.key = QStringLiteral("fs:") + QString::number(quint64(fs.f_fsid.val[0])) + QLatin1Char(':') + QString::number(quint64(fs.f_fsid.val[1]));
        if (!from.startsWith("/dev/")) {
            if (!(fs.f_flags & MNT_LOCAL)) d.kind = QStringLiteral("network");
            return d;
        }
        {
            std::lock_guard<std::mutex> l(m_mutex);
            const auto it = m_byFs.constFind(d.key);
            if (it != m_byFs.cend()) return it.value();
        }
        const QString fsKey = d.key;
        io_service_t media = IOServiceGetMatchingService(MACH_PORT_NULL, IOBSDNameMatching(MACH_PORT_NULL, 0, from.constData() + 5));
        io_registry_entry_t e = media;
        if (e) IOObjectRetain(e);
        for (int depth = 0; e && depth < 32; ++depth) {
            if (IOObjectConformsTo(e, "IOBlockStorageDriver")) {
                uint64_t id = 0;
                if (IORegistryEntryGetRegistryEntryID(e, &id) == KERN_SUCCESS) {
                    d.key = QStringLiteral("io:") + QString::number(quint64(id));
                    d.counters = true;
                    if (CFTypeRef dc = IORegistryEntrySearchCFProperty(e, kIOServicePlane, CFSTR(kIOPropertyDeviceCharacteristicsKey),
                                                                       kCFAllocatorDefault, kIORegistryIterateRecursively | kIORegistryIterateParents)) {
                        if (CFGetTypeID(dc) == CFDictionaryGetTypeID()) {
                            const QString medium = cfString(CFDictionaryGetValue(CFDictionaryRef(dc), CFSTR(kIOPropertyMediumTypeKey)));
                            if (medium == QLatin1String(kIOPropertyMediumTypeSolidStateKey)) d.kind = QStringLiteral("ssd");
                            else if (medium == QLatin1String(kIOPropertyMediumTypeRotationalKey)) d.kind = QStringLiteral("hdd");
                        }
                        CFRelease(dc);
                    }
                    if (CFTypeRef pc = IORegistryEntrySearchCFProperty(e, kIOServicePlane, CFSTR(kIOPropertyProtocolCharacteristicsKey),
                                                                       kCFAllocatorDefault, kIORegistryIterateRecursively | kIORegistryIterateParents)) {
                        if (CFGetTypeID(pc) == CFDictionaryGetTypeID()) {
                            const QString bus = cfString(CFDictionaryGetValue(CFDictionaryRef(pc), CFSTR(kIOPropertyPhysicalInterconnectTypeKey)));
                            if (bus == QLatin1String("USB")) d.kind = QStringLiteral("usb");
                            else if (bus.contains(QLatin1String("PCI")) && d.kind != QLatin1String("hdd")) d.kind = QStringLiteral("nvme");
                        }
                        CFRelease(pc);
                    }
                }
                IOObjectRelease(e);
                e = 0;
                break;
            }
            io_registry_entry_t parent = 0;
            const kern_return_t r = IORegistryEntryGetParentEntry(e, kIOServicePlane, &parent);
            IOObjectRelease(e);
            e = r == KERN_SUCCESS ? parent : 0;
        }
        if (e) IOObjectRelease(e);
        if (media) IOObjectRelease(media);
        std::lock_guard<std::mutex> l(m_mutex);
        m_byFs.insert(fsKey, d);
        return d;
    }

    bool counters(const Disk &disk, DiskCounters *out) override
    {
        if (!disk.counters || !disk.key.startsWith(QLatin1String("io:"))) return false;
        const uint64_t id = disk.key.mid(3).toULongLong();
        io_service_t s = IOServiceGetMatchingService(MACH_PORT_NULL, IORegistryEntryIDMatching(id));
        if (!s) return false;   // the disk was taken away
        bool ok = false;
        if (CFTypeRef st = IORegistryEntryCreateCFProperty(s, CFSTR(kIOBlockStorageDriverStatisticsKey), kCFAllocatorDefault, 0)) {
            if (CFGetTypeID(st) == CFDictionaryGetTypeID()) {
                const auto dict = CFDictionaryRef(st);
                out->readBytes = cfNumber(dict, kIOBlockStorageDriverStatisticsBytesReadKey);
                out->writeBytes = cfNumber(dict, kIOBlockStorageDriverStatisticsBytesWrittenKey);
                out->readOps = cfNumber(dict, kIOBlockStorageDriverStatisticsReadsKey);
                out->writeOps = cfNumber(dict, kIOBlockStorageDriverStatisticsWritesKey);
                ok = true;
            }
            CFRelease(st);
        }
        IOObjectRelease(s);
        return ok;
    }

    bool ownBytes(quint64 *read, quint64 *written) override
    {
        rusage_info_v2 ri {};
        if (proc_pid_rusage(getpid(), RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t *>(&ri)) != 0) return false;
        *read = ri.ri_diskio_bytesread;
        *written = ri.ri_diskio_byteswritten;
        return true;
    }

    bool memoryShort() override
    {
        int level = 0;   // 1 normal, 2 warn, 4 critical
        size_t len = sizeof level;
        return sysctlbyname("kern.memorystatus_vm_pressure_level", &level, &len, nullptr, 0) == 0 && level >= 2;
    }

private:
    std::mutex m_mutex;
    QHash<QString, Disk> m_byFs;
};
#endif

#if !defined(Q_OS_LINUX) && !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
// Other systems: nothing is known; the read time decides
class NoDisks final : public DiskSystem {
public:
    Disk diskOf(const QString &path) override
    {
        Disk d;
        d.key = QFileInfo(path).absolutePath().isEmpty() ? QStringLiteral("?") : QStringLiteral("one");
        d.kind = QStringLiteral("unknown");
        return d;
    }
    bool counters(const Disk &, DiskCounters *) override { return false; }
    bool ownBytes(quint64 *, quint64 *) override { return false; }
    bool memoryShort() override { return false; }
};
#endif

} // namespace

std::shared_ptr<DiskSystem> DiskSystem::real()
{
#if defined(Q_OS_LINUX)
    static const auto one = std::make_shared<LinuxDisks>();
#elif defined(Q_OS_WIN)
    static const auto one = std::make_shared<WinDisks>();
#elif defined(Q_OS_MACOS)
    static const auto one = std::make_shared<MacDisks>();
#else
    static const auto one = std::make_shared<NoDisks>();
#endif
    return one;
}

#if defined(MX_DISK_TEST_HOOKS) && defined(Q_OS_WIN)
std::shared_ptr<DiskSystem> DiskSystem::realForTest(const wchar_t *pdhName)
{
    return std::make_shared<WinDisks>(pdhName);
}
#endif

} // namespace mx
