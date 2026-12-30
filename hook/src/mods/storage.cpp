// SPDX-License-Identifier: MIT
#include "storage.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QStringList>
#include <QThread>
#include <QWaitCondition>

#include <algorithm>
#include <cstring>
#include <deque>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace mods {

namespace {

constexpr uint8_t kMagic[4] = {'O', 'S', 'M', 'K'};
constexpr int kHeaderBytes = 12; // magic(4) + keyLen(u32 LE) + valLen(u32 LE)

uint32_t readU32Le(const uint8_t* p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

void writeU32Le(uint8_t* p, uint32_t v)
{
    p[0] = uint8_t(v & 0xFFu);
    p[1] = uint8_t((v >> 8) & 0xFFu);
    p[2] = uint8_t((v >> 16) & 0xFFu);
    p[3] = uint8_t((v >> 24) & 0xFFu);
}

bool isReservedDeviceName(const QString& name)
{
    const QString upper = name.toUpper();
    if (upper == QLatin1String("CON") || upper == QLatin1String("PRN") ||
        upper == QLatin1String("AUX") || upper == QLatin1String("NUL")) {
        return true;
    }
    if (upper.size() == 4) {
        const QString pfx = upper.left(3);
        const QChar d = upper.at(3);
        if ((pfx == QLatin1String("COM") || pfx == QLatin1String("LPT")) &&
            d >= QLatin1Char('1') && d <= QLatin1Char('9')) {
            return true;
        }
    }
    return false;
}

bool isSymlinkOrReparse(const QFileInfo& fi, const QString& path)
{
    if (fi.isSymLink())
        return true;
#ifdef _WIN32
    const DWORD attrs = GetFileAttributesW(reinterpret_cast<const wchar_t*>(path.utf16()));
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return true;
#else
    Q_UNUSED(path);
#endif
    return false;
}

bool isInsideCanonicalRoot(const QString& canonRoot, const QString& canonCandidate)
{
    if (canonRoot.isEmpty() || canonCandidate.isEmpty())
        return false;
    const QString prefix = canonRoot.endsWith(QLatin1Char('/')) ? canonRoot : (canonRoot + QLatin1Char('/'));
#ifdef _WIN32
    return canonCandidate.startsWith(prefix, Qt::CaseInsensitive);
#else
    return canonCandidate.startsWith(prefix, Qt::CaseSensitive);
#endif
}

QString keyFileName(const QString& key)
{
    const QByteArray hash = QCryptographicHash::hash(key.toLatin1(), QCryptographicHash::Sha256).toHex();
    return QStringLiteral("k_") + QString::fromLatin1(hash) + QStringLiteral(".kv");
}

struct WriteOp
{
    QString rootPath;
    QString modId;
    QString key;
    QByteArray value;
    bool isDelete = false;
};

struct ModState
{
    bool loaded = false;
    QHash<QString, QByteArray> entries;
    uint64_t totalBytes = 0;
};

bool ensureSafeModDir(const QString& rootPath, const QString& modId, bool create, QString* outModDir)
{
    if (rootPath.isEmpty() || !Storage::isValidModId(modId))
        return false;

    const QFileInfo rootBefore(rootPath);
    if (rootBefore.exists()) {
        if (!rootBefore.isDir() || isSymlinkOrReparse(rootBefore, rootPath))
            return false;
    } else if (!create) {
        return false;
    }

    const QDir rootDir(rootPath);
    const QString modDirPath = rootDir.filePath(modId);
    const QFileInfo modBefore(modDirPath);
    if (modBefore.exists()) {
        if (!modBefore.isDir() || isSymlinkOrReparse(modBefore, modDirPath))
            return false;
    } else {
        if (!create)
            return false;
        if (!QDir().mkpath(modDirPath))
            return false;
    }

    const QFileInfo rootAfter(rootPath);
    const QFileInfo modAfter(modDirPath);
    if (!rootAfter.exists() || !rootAfter.isDir() || isSymlinkOrReparse(rootAfter, rootPath))
        return false;
    if (!modAfter.exists() || !modAfter.isDir() || isSymlinkOrReparse(modAfter, modDirPath))
        return false;
    if (!isInsideCanonicalRoot(rootAfter.canonicalFilePath(), modAfter.canonicalFilePath()))
        return false;

    *outModDir = modAfter.canonicalFilePath();
    return true;
}

void executeWriteOp(const WriteOp& op)
{
    QString modDir;
    if (!ensureSafeModDir(op.rootPath, op.modId, !op.isDelete, &modDir))
        return;

    const QString fileName = keyFileName(op.key);
    const QString targetPath = QDir(modDir).filePath(fileName);
    const QFileInfo existing(targetPath);
    if (existing.exists() && (isSymlinkOrReparse(existing, targetPath) || !existing.isFile()))
        return;

    if (op.isDelete) {
        if (existing.exists())
            QFile::remove(targetPath);
        return;
    }

    const QByteArray keyBytes = op.key.toLatin1();
    if (keyBytes.isEmpty() || uint32_t(keyBytes.size()) > Storage::kMaxKeyLen)
        return;
    if (uint32_t(op.value.size()) > Storage::kMaxKeyBytes)
        return;

    uint8_t header[kHeaderBytes];
    std::memcpy(header, kMagic, 4);
    writeU32Le(header + 4, uint32_t(keyBytes.size()));
    writeU32Le(header + 8, uint32_t(op.value.size()));

    QSaveFile save(targetPath);
    save.setDirectWriteFallback(false);
    if (!save.open(QIODevice::WriteOnly))
        return;
    const bool ok = save.write(reinterpret_cast<const char*>(header), kHeaderBytes) == kHeaderBytes &&
                    save.write(keyBytes) == keyBytes.size() &&
                    (op.value.isEmpty() || save.write(op.value) == op.value.size());
    if (!ok) {
        save.cancelWriting();
        return;
    }
    (void)save.commit();
}

} // namespace

struct Storage::Impl
{
    Impl(QString root, bool hasRootInit) : rootPath(std::move(root)), hasRoot(hasRootInit) {}

    ~Impl()
    {
        stopWriter();
    }

    void ensureWriterLocked()
    {
        if (writer || stopping)
            return;
        writer.reset(new Writer(*this));
        writer->start();
    }

    void stopWriter()
    {
        std::unique_ptr<QThread> toJoin;
        {
            QMutexLocker lk(&writeLock);
            stopping = true;
            queueCv.wakeAll();
            toJoin = std::move(writer);
        }
        if (toJoin)
            toJoin->wait();
    }

    void loadModLocked(const QString& modId, ModState& st) const
    {
        if (st.loaded)
            return;
        st.loaded = true;
        st.entries.clear();
        st.totalBytes = 0;
        if (!hasRoot)
            return;

        QString modDirPath;
        if (!ensureSafeModDir(rootPath, modId, false, &modDirPath))
            return;

        const QDir modDir(modDirPath);
        const QFileInfoList files = modDir.entryInfoList(QStringList{QStringLiteral("k_*.kv")}, QDir::Files | QDir::NoSymLinks, QDir::Name);
        for (const QFileInfo& fi : files) {
            if (uint32_t(st.entries.size()) >= kMaxKeys)
                break;
            const QString fullPath = fi.absoluteFilePath();
            if (isSymlinkOrReparse(fi, fullPath) || !fi.isFile())
                continue;
            const qint64 diskSize = fi.size();
            if (diskSize < kHeaderBytes + 1 || uint64_t(diskSize) > uint64_t(kHeaderBytes) + kMaxKeyLen + kMaxKeyBytes)
                continue;

            QFile f(fullPath);
            if (!f.open(QIODevice::ReadOnly))
                continue;
            uint8_t header[kHeaderBytes];
            if (f.read(reinterpret_cast<char*>(header), kHeaderBytes) != kHeaderBytes)
                continue;
            if (std::memcmp(header, kMagic, 4) != 0)
                continue;
            const uint32_t keyLen = readU32Le(header + 4);
            const uint32_t valLen = readU32Le(header + 8);
            if (keyLen < 1 || keyLen > kMaxKeyLen || valLen > kMaxKeyBytes)
                continue;
            if (uint64_t(kHeaderBytes) + keyLen + valLen != uint64_t(diskSize))
                continue;

            const QByteArray keyBytes = f.read(qint64(keyLen));
            if (uint32_t(keyBytes.size()) != keyLen)
                continue;
            const QString key = QString::fromLatin1(keyBytes);
            if (!Storage::isValidKey(key) || keyFileName(key) != fi.fileName())
                continue;
            if (st.entries.contains(key))
                continue;
            if (st.totalBytes + valLen > kMaxTotalBytes)
                continue;

            QByteArray value;
            if (valLen > 0) {
                value = f.read(qint64(valLen));
                if (uint32_t(value.size()) != valLen)
                    continue;
            }
            st.totalBytes += valLen;
            st.entries.insert(key, std::move(value));
        }
    }

    void enqueueOp(WriteOp&& op)
    {
        QMutexLocker lk(&writeLock);
        queue.push_back(std::move(op));
        ensureWriterLocked();
        queueCv.wakeOne();
    }

    bool hasPendingForLocked(const QString& modId) const
    {
        if (inFlight && inFlightMod == modId)
            return true;
        for (const WriteOp& op : queue) {
            if (op.modId == modId)
                return true;
        }
        return false;
    }

    void flushMod(const QString& modId)
    {
        QMutexLocker lk(&writeLock);
        while (hasPendingForLocked(modId))
            doneCv.wait(&writeLock);
    }

    void flushAll()
    {
        QMutexLocker lk(&writeLock);
        while (inFlight || !queue.empty())
            doneCv.wait(&writeLock);
    }

    class Writer final : public QThread
    {
    public:
        explicit Writer(Impl& owner) : m_owner(owner) {}

    protected:
        void run() override
        {
            for (;;) {
                WriteOp op;
                {
                    QMutexLocker lk(&m_owner.writeLock);
                    while (m_owner.queue.empty() && !m_owner.stopping)
                        m_owner.queueCv.wait(&m_owner.writeLock);
                    if (m_owner.queue.empty() && m_owner.stopping)
                        return;
                    op = std::move(m_owner.queue.front());
                    m_owner.queue.pop_front();
                    m_owner.inFlight = true;
                    m_owner.inFlightMod = op.modId;
                }

                executeWriteOp(op);

                {
                    QMutexLocker lk(&m_owner.writeLock);
                    m_owner.inFlight = false;
                    m_owner.inFlightMod.clear();
                    m_owner.doneCv.wakeAll();
                }
            }
        }

    private:
        Impl& m_owner;
    };

    mutable QMutex dataLock;
    QString rootPath;
    bool hasRoot = false;
    mutable QHash<QString, ModState> mods;

    QMutex writeLock;
    QWaitCondition queueCv;
    QWaitCondition doneCv;
    std::deque<WriteOp> queue;
    bool inFlight = false;
    QString inFlightMod;
    bool stopping = false;
    std::unique_ptr<QThread> writer;
};

bool Storage::isValidModId(const QString& modId)
{
    // Matches manifest ID form: ^[a-z][a-z0-9-]{1,39}$ (prevents NTFS case aliasing).
    const int n = modId.size();
    if (n < 2 || n > 40)
        return false;
    const ushort f = modId.at(0).unicode();
    if (f < 'a' || f > 'z')
        return false;
    for (const QChar c : modId) {
        const ushort u = c.unicode();
        const bool ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-';
        if (!ok)
            return false;
    }
    return !isReservedDeviceName(modId);
}

bool Storage::isValidKey(const QString& key)
{
    const int n = key.size();
    if (n < 1 || n > int(kMaxKeyLen))
        return false;
    if (key.contains(QStringLiteral("..")))
        return false;
    for (const QChar c : key) {
        const ushort u = c.unicode();
        const bool ok = (u >= 'A' && u <= 'Z') ||
                        (u >= 'a' && u <= 'z') ||
                        (u >= '0' && u <= '9') ||
                        u == '_' || u == '.' || u == ':' || u == '-';
        if (!ok)
            return false;
    }
    return true;
}

Storage::Storage() : m_impl(std::make_unique<Impl>(QString(), false)) {}

Storage::Storage(const QDir& root) : m_impl(std::make_unique<Impl>(QDir::cleanPath(root.absolutePath()), true)) {}

Storage::~Storage() = default;

void Storage::setRoot(const QDir& root)
{
    m_impl->flushAll();
    QMutexLocker lk(&m_impl->dataLock);
    m_impl->rootPath = QDir::cleanPath(root.absolutePath());
    m_impl->hasRoot = true;
    m_impl->mods.clear();
}

uint32_t Storage::get(const QString& modId, const QString& key, uint8_t* out, uint32_t most) const
{
    if (!isValidModId(modId) || !isValidKey(key))
        return 0;
    QMutexLocker lk(&m_impl->dataLock);
    ModState& st = m_impl->mods[modId];
    m_impl->loadModLocked(modId, st);
    const auto it = st.entries.constFind(key);
    if (it == st.entries.constEnd())
        return 0;
    const QByteArray& val = it.value();
    if (!out)
        return uint32_t(val.size());
    const uint32_t copyN = std::min(uint32_t(val.size()), most);
    if (copyN > 0)
        std::memcpy(out, val.constData(), copyN);
    return copyN;
}

uint32_t Storage::set(const QString& modId, const QString& key, const uint8_t* data, uint32_t len)
{
    if (!isValidModId(modId) || !isValidKey(key))
        return 0;
    if (len > kMaxKeyBytes || (len > 0 && !data))
        return 0;

    WriteOp op;
    {
        QMutexLocker lk(&m_impl->dataLock);
        if (!m_impl->hasRoot)
            return 0;
        ModState& st = m_impl->mods[modId];
        m_impl->loadModLocked(modId, st);
        const auto it = st.entries.constFind(key);
        const bool exists = (it != st.entries.constEnd());
        if (!exists && uint32_t(st.entries.size()) >= kMaxKeys)
            return 0;
        const uint64_t oldBytes = exists ? uint64_t(it.value().size()) : 0ull;
        const uint64_t nextTotal = st.totalBytes - oldBytes + uint64_t(len);
        if (nextTotal > kMaxTotalBytes)
            return 0;

        QByteArray value(len > 0 ? reinterpret_cast<const char*>(data) : "", int(len));
        st.totalBytes = nextTotal;
        st.entries.insert(key, value);

        op.rootPath = m_impl->rootPath;
        op.modId = modId;
        op.key = key;
        op.value = std::move(value);
        op.isDelete = false;
        m_impl->enqueueOp(std::move(op));
    }
    return 1;
}

uint32_t Storage::del(const QString& modId, const QString& key)
{
    if (!isValidModId(modId) || !isValidKey(key))
        return 0;

    WriteOp op;
    {
        QMutexLocker lk(&m_impl->dataLock);
        if (!m_impl->hasRoot)
            return 0;
        ModState& st = m_impl->mods[modId];
        m_impl->loadModLocked(modId, st);
        const auto it = st.entries.find(key);
        if (it == st.entries.end())
            return 0;
        st.totalBytes -= uint64_t(it.value().size());
        st.entries.erase(it);

        op.rootPath = m_impl->rootPath;
        op.modId = modId;
        op.key = key;
        op.isDelete = true;
        m_impl->enqueueOp(std::move(op));
    }
    return 1;
}

uint32_t Storage::list(const QString& modId, const QString& prefix, char* out, uint32_t stride, uint32_t most) const
{
    if (!isValidModId(modId) || prefix.contains(QLatin1Char('\0')))
        return 0;
    QStringList matched;
    {
        QMutexLocker lk(&m_impl->dataLock);
        ModState& st = m_impl->mods[modId];
        m_impl->loadModLocked(modId, st);
        for (auto it = st.entries.cbegin(); it != st.entries.cend(); ++it) {
            if (prefix.isEmpty() || it.key().startsWith(prefix))
                matched.append(it.key());
        }
    }
    matched.sort();
    const uint32_t total = uint32_t(matched.size());
    if (out && stride > 0 && most > 0) {
        const uint32_t copyN = std::min(total, most);
        for (uint32_t i = 0; i < copyN; ++i) {
            const QByteArray bytes = matched.at(int(i)).toLatin1();
            const uint32_t n = std::min(uint32_t(bytes.size()), stride - 1u);
            char* dst = out + size_t(i) * size_t(stride);
            if (n > 0)
                std::memcpy(dst, bytes.constData(), n);
            dst[n] = '\0';
        }
    }
    return total;
}

void Storage::flush(const QString& modId)
{
    m_impl->flushMod(modId);
}

void Storage::flushAll()
{
    m_impl->flushAll();
}

void Storage::stopMod(const QString& modId)
{
    m_impl->flushMod(modId);
    QMutexLocker lk(&m_impl->dataLock);
    m_impl->mods.remove(modId);
}

} // namespace mods
