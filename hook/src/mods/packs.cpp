// SPDX-License-Identifier: MIT
#include "packs.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>

#include <algorithm>

namespace mods {

namespace {

constexpr int kMaxPackFiles = 512;

bool isAllowedModAsset(const QString& name)
{
    return name.endsWith(QStringLiteral(".wav"), Qt::CaseInsensitive) ||
           name.endsWith(QStringLiteral(".ogg"), Qt::CaseInsensitive) ||
           name.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive) ||
           name.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive) ||
           name.endsWith(QStringLiteral(".osmm"), Qt::CaseInsensitive) ||
           name.endsWith(QStringLiteral(".osma"), Qt::CaseInsensitive);
}

} // namespace

bool Packs::isSafeFileName(const QString& file)
{
    if (file.isEmpty() || file.size() > 100)
        return false;
    if (file.contains(QLatin1Char('\0')) || file.contains(QLatin1Char('/')) || file.contains(QLatin1Char('\\')))
        return false;
    if (file.contains(QStringLiteral("..")))
        return false;
    const QChar first = file.at(0);
    if (!first.isLetterOrNumber() && first != QLatin1Char('_'))
        return false;
    for (const QChar c : file) {
        if (!((c >= QLatin1Char('A') && c <= QLatin1Char('Z')) ||
              (c >= QLatin1Char('a') && c <= QLatin1Char('z')) ||
              (c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
              c == QLatin1Char('_') || c == QLatin1Char('.') || c == QLatin1Char('-'))) {
            return false;
        }
    }
    return true;
}

bool Packs::registerPack(const QString& packId, const QString& packType, const QDir& folder, bool isSigned, const QHash<QString, QByteArray>& files)
{
    if (packId.isEmpty() || packType.isEmpty() || files.isEmpty() || files.size() > kMaxPackFiles)
        return false;
    uint64_t total = 0;
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        if (!isSafeFileName(it.key()))
            return false;
        const QFileInfo fi(folder.filePath(it.key()));
        if (!fi.exists() || !fi.isFile() || fi.isSymLink())
            return false;
        const uint64_t sz = uint64_t(std::max<qint64>(0, fi.size()));
        if (sz > kMaxFileBytes)
            return false;
        total += sz;
        if (total > kMaxPackBytes)
            return false;
    }
    Entry e;
    e.id = packId;
    e.type = packType;
    e.folder = folder;
    e.isSigned = isSigned;
    e.files = files;
    e.totalBytes = total;
    QMutexLocker locked(&m_lock);
    m_packs.insert(packId, std::move(e));
    return true;
}

bool Packs::registerModFolder(const QString& modId, const QDir& folder, bool isSigned, const QHash<QString, QByteArray>& files)
{
    if (modId.isEmpty() || !folder.exists())
        return false;
    QHash<QString, QByteArray> allowed;
    uint64_t total = 0;
    QStringList names = files.keys();
    names.sort();
    for (const QString& name : names) {
        if (allowed.size() >= kMaxPackFiles)
            break;
        if (name == QStringLiteral("mod.json") || !isSafeFileName(name) || !isAllowedModAsset(name))
            continue;
        const QFileInfo fi(folder.filePath(name));
        if (!fi.exists() || !fi.isFile() || fi.isSymLink())
            continue;
        const uint64_t sz = uint64_t(std::max<qint64>(0, fi.size()));
        if (sz > kMaxFileBytes || total + sz > kMaxPackBytes)
            continue;
        total += sz;
        allowed.insert(name, files.value(name));
    }
    if (!isSigned) {
        // Unsigned dev builds may ship synthesized assets not yet listed in mod.json's `files`.
        const QStringList entries = folder.entryList(QDir::Files | QDir::NoSymLinks);
        for (const QString& name : entries) {
            if (allowed.size() >= kMaxPackFiles)
                break;
            if (name == QStringLiteral("mod.json") || allowed.contains(name) || !isSafeFileName(name) || !isAllowedModAsset(name))
                continue;
            const QFileInfo fi(folder.filePath(name));
            const uint64_t sz = uint64_t(std::max<qint64>(0, fi.size()));
            if (sz > kMaxFileBytes || total + sz > kMaxPackBytes)
                continue;
            total += sz;
            allowed.insert(name, QByteArray());
        }
    }
    if (allowed.isEmpty())
        return false;
    Entry e;
    e.id = modId;
    e.folder = folder;
    e.isSigned = isSigned;
    e.files = std::move(allowed);
    e.totalBytes = total;
    QMutexLocker locked(&m_lock);
    m_modFolders.insert(modId, std::move(e));
    return true;
}

void Packs::clear()
{
    QMutexLocker locked(&m_lock);
    m_packs.clear();
    m_modFolders.clear();
}

QStringList Packs::list(const QString& packType) const
{
    QMutexLocker locked(&m_lock);
    QStringList ids;
    for (auto it = m_packs.cbegin(); it != m_packs.cend(); ++it) {
        if (packType.isEmpty() || it->type == packType)
            ids << it->id;
    }
    ids.sort();
    return ids;
}

QByteArray Packs::readFromEntry(const Entry& e, const QString& file, uint32_t maxBytes) const
{
    if (!e.files.contains(file))
        return QByteArray();

    const QString fullPath = e.folder.filePath(file);
    const QFileInfo fi(fullPath);
    if (!fi.exists() || !fi.isFile() || fi.isSymLink())
        return QByteArray();

    const uint32_t cap = std::min<uint32_t>(kMaxFileBytes, maxBytes ? maxBytes : kMaxFileBytes);
    if (uint64_t(std::max<qint64>(0, fi.size())) > cap)
        return QByteArray();

    QFile f(fullPath);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    const QByteArray data = f.read(qint64(cap) + 1);
    if (uint32_t(data.size()) > cap)
        return QByteArray();

    const QByteArray expectedSha = e.files.value(file);
    if (e.isSigned && expectedSha.isEmpty())
        return QByteArray();
    if (!expectedSha.isEmpty()) {
        const QByteArray actualSha = QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
        if (actualSha != expectedSha)
            return QByteArray();
    }
    return data;
}

QByteArray Packs::readFile(const QString& packId, const QString& file, uint32_t maxBytes) const
{
    if (!isSafeFileName(file))
        return QByteArray();
    Entry e;
    {
        QMutexLocker locked(&m_lock);
        const auto it = m_packs.constFind(packId);
        if (it == m_packs.constEnd())
            return QByteArray();
        e = it.value();
    }
    return readFromEntry(e, file, maxBytes);
}

QByteArray Packs::readFileForMod(const QString& modId, const QString& packId, const QString& file, uint32_t maxBytes) const
{
    if (!isSafeFileName(file))
        return QByteArray();
    Entry e;
    bool found = false;
    {
        QMutexLocker locked(&m_lock);
        if (packId.isEmpty() || packId == modId) {
            const auto mit = m_modFolders.constFind(modId);
            if (mit != m_modFolders.constEnd() && mit->files.contains(file)) {
                e = mit.value();
                found = true;
            } else if (packId == modId) {
                const auto pit = m_packs.constFind(packId);
                if (pit != m_packs.constEnd()) {
                    e = pit.value();
                    found = true;
                }
            }
        } else {
            const auto pit = m_packs.constFind(packId);
            if (pit != m_packs.constEnd()) {
                e = pit.value();
                found = true;
            }
        }
    }
    return found ? readFromEntry(e, file, maxBytes) : QByteArray();
}

} // namespace mods
