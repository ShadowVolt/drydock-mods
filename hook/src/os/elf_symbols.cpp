// SPDX-License-Identifier: MIT
#include "elf_symbols.h"

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>

#include <cstring>
#include <memory>

#if defined(__linux__)
#include <elf.h>
#include <link.h>
#endif

namespace elf {

namespace {

#if defined(__linux__)
int baseCallback(struct dl_phdr_info* info, size_t /*size*/, void* data)
{
    if (!info->dlpi_name || info->dlpi_name[0] == '\0') {
        *static_cast<uintptr_t*>(data) = static_cast<uintptr_t>(info->dlpi_addr);
        return 1;
    }
    return 0;
}

bool readAt(QFile& f, qint64 offset, void* out, qint64 bytes)
{
    if (offset < 0 || bytes < 0 || !f.seek(offset))
        return false;
    return f.read(static_cast<char*>(out), bytes) == bytes;
}

QByteArray readSlice(QFile& f, qint64 offset, qint64 bytes, qint64 fileSize)
{
    if (offset < 0 || bytes <= 0 || offset > fileSize || bytes > fileSize - offset || bytes > (256ll * 1024ll * 1024ll))
        return {};
    if (!f.seek(offset))
        return {};
    QByteArray out = f.read(bytes);
    return out.size() == bytes ? out : QByteArray();
}

bool isValidElf64Header(const Elf64_Ehdr& ehdr)
{
    if (std::memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0)
        return false;
    if (ehdr.e_ident[EI_CLASS] != ELFCLASS64 || ehdr.e_ident[EI_DATA] != ELFDATA2LSB)
        return false;
    if (ehdr.e_shentsize < sizeof(Elf64_Shdr) || ehdr.e_shnum == 0)
        return false;
    return true;
}

bool parseNoteBuildId(const char* ptr, size_t size, QString* outHex)
{
    size_t pos = 0;
    while (pos + 12 <= size) {
        uint32_t namesz = 0, descsz = 0, type = 0;
        std::memcpy(&namesz, ptr + pos, 4);
        std::memcpy(&descsz, ptr + pos + 4, 4);
        std::memcpy(&type, ptr + pos + 8, 4);
        pos += 12;
        const size_t namePad = (size_t(namesz) + 3u) & ~size_t(3u);
        const size_t descPad = (size_t(descsz) + 3u) & ~size_t(3u);
        if (pos + namePad > size || pos + namePad + descPad > size)
            return false;
        if (type == NT_GNU_BUILD_ID && namesz == 4 && std::memcmp(ptr + pos, "GNU\0", 4) == 0 && descsz > 0) {
            *outHex = QString::fromLatin1(QByteArray(ptr + pos + namePad, int(descsz)).toHex());
            return true;
        }
        pos += namePad + descPad;
    }
    return false;
}

bool containsCold(const char* name, size_t len)
{
    static constexpr const char kCold[] = ".cold";
    static constexpr size_t kColdLen = sizeof(kCold) - 1;
    if (len < kColdLen)
        return false;
    for (size_t i = 0; i <= len - kColdLen; ++i) {
        if (std::memcmp(name + i, kCold, kColdLen) == 0)
            return true;
    }
    return false;
}

struct CachedElf
{
    qint64 fileSize = -1;
    qint64 mtimeMs = 0;
    bool valid = false;
    bool isPie = false;
    bool hasBuildId = false;
    QString buildId;
    QHash<QByteArray, SymbolInfo> symbols;
};

struct ElfCache
{
    QMutex lock;
    QHash<QString, std::shared_ptr<CachedElf>> entries;
    uint64_t loadCount = 0;
};

ElfCache& elfCache()
{
    static ElfCache cache;
    return cache;
}

void indexSymSection(QFile& f, qint64 fileSize, const QByteArray& shTable, const Elf64_Ehdr& ehdr,
                     const Elf64_Shdr& symSh, QHash<QByteArray, SymbolInfo>* symbols)
{
    if (symSh.sh_entsize < sizeof(Elf64_Sym) || symSh.sh_link >= ehdr.e_shnum)
        return;
    Elf64_Shdr strSh = {};
    const size_t strHdrOff = size_t(symSh.sh_link) * size_t(ehdr.e_shentsize);
    if (strHdrOff + sizeof(Elf64_Shdr) > size_t(shTable.size()))
        return;
    std::memcpy(&strSh, shTable.constData() + strHdrOff, sizeof(strSh));

    const QByteArray symBytes = readSlice(f, qint64(symSh.sh_offset), qint64(symSh.sh_size), fileSize);
    const QByteArray strBytes = readSlice(f, qint64(strSh.sh_offset), qint64(strSh.sh_size), fileSize);
    if (symBytes.isEmpty() || strBytes.isEmpty())
        return;

    const char* strTab = strBytes.constData();
    const size_t strSize = size_t(strBytes.size());
    const size_t symCount = size_t(symSh.sh_size / symSh.sh_entsize);
    symbols->reserve(symbols->size() + int(symCount));

    for (size_t i = 0; i < symCount; ++i) {
        const size_t symOff = i * size_t(symSh.sh_entsize);
        if (symOff + sizeof(Elf64_Sym) > size_t(symBytes.size()))
            break;
        Elf64_Sym sym = {};
        std::memcpy(&sym, symBytes.constData() + symOff, sizeof(sym));
        if (sym.st_value == 0 || sym.st_shndx == SHN_UNDEF || sym.st_name >= strSize)
            continue;
        const char* name = strTab + sym.st_name;
        const size_t maxLen = strSize - size_t(sym.st_name);
        const size_t nameLen = strnlen(name, maxLen);
        if (nameLen == 0 || containsCold(name, nameLen))
            continue;
        const QByteArray key(name, int(nameLen));
        if (!symbols->contains(key))
            symbols->insert(key, {static_cast<uintptr_t>(sym.st_value), static_cast<size_t>(sym.st_size)});
    }
}

std::shared_ptr<CachedElf> loadElf(const QString& exePath, qint64 fileSize, qint64 mtimeMs)
{
    auto entry = std::make_shared<CachedElf>();
    entry->fileSize = fileSize;
    entry->mtimeMs = mtimeMs;

    QFile f(exePath);
    if (!f.open(QIODevice::ReadOnly))
        return entry;
    const qint64 totalSize = f.size();
    entry->fileSize = totalSize;

    Elf64_Ehdr ehdr = {};
    if (!readAt(f, 0, &ehdr, sizeof(ehdr)) || !isValidElf64Header(ehdr))
        return entry;

    const qint64 shBytes = qint64(ehdr.e_shnum) * qint64(ehdr.e_shentsize);
    const QByteArray shTable = readSlice(f, qint64(ehdr.e_shoff), shBytes, totalSize);
    if (shTable.isEmpty())
        return entry;

    entry->valid = true;
    entry->isPie = (ehdr.e_type == ET_DYN);

    for (uint16_t i = 0; i < ehdr.e_shnum; ++i) {
        Elf64_Shdr sh = {};
        std::memcpy(&sh, shTable.constData() + size_t(i) * size_t(ehdr.e_shentsize), sizeof(sh));
        if (sh.sh_type != SHT_NOTE || sh.sh_size == 0)
            continue;
        const QByteArray note = readSlice(f, qint64(sh.sh_offset), qint64(sh.sh_size), totalSize);
        if (!note.isEmpty() && parseNoteBuildId(note.constData(), size_t(note.size()), &entry->buildId)) {
            entry->hasBuildId = true;
            break;
        }
    }
    if (!entry->hasBuildId && ehdr.e_phentsize >= sizeof(Elf64_Phdr) && ehdr.e_phnum > 0) {
        const qint64 phBytes = qint64(ehdr.e_phnum) * qint64(ehdr.e_phentsize);
        const QByteArray phTable = readSlice(f, qint64(ehdr.e_phoff), phBytes, totalSize);
        if (!phTable.isEmpty()) {
            for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
                Elf64_Phdr ph = {};
                std::memcpy(&ph, phTable.constData() + size_t(i) * size_t(ehdr.e_phentsize), sizeof(ph));
                if (ph.p_type != PT_NOTE || ph.p_filesz == 0)
                    continue;
                const QByteArray note = readSlice(f, qint64(ph.p_offset), qint64(ph.p_filesz), totalSize);
                if (!note.isEmpty() && parseNoteBuildId(note.constData(), size_t(note.size()), &entry->buildId)) {
                    entry->hasBuildId = true;
                    break;
                }
            }
        }
    }

    // SHT_SYMTAB takes precedence over SHT_DYNSYM, preserving prior lookup semantics.
    const uint32_t kinds[2] = {SHT_SYMTAB, SHT_DYNSYM};
    for (uint32_t kind : kinds) {
        for (uint16_t i = 0; i < ehdr.e_shnum; ++i) {
            Elf64_Shdr sh = {};
            std::memcpy(&sh, shTable.constData() + size_t(i) * size_t(ehdr.e_shentsize), sizeof(sh));
            if (sh.sh_type != kind)
                continue;
            indexSymSection(f, totalSize, shTable, ehdr, sh, &entry->symbols);
        }
    }

    return entry;
}

std::shared_ptr<CachedElf> getCachedElf(const QString& exePath)
{
    ElfCache& cache = elfCache();
    const bool isSelf = (exePath == QLatin1String("/proc/self/exe"));
    if (isSelf) {
        QMutexLocker locked(&cache.lock);
        const auto it = cache.entries.constFind(exePath);
        if (it != cache.entries.constEnd() && it.value())
            return it.value();
    }

    const QFileInfo fi(exePath);
    const qint64 size = fi.exists() ? fi.size() : -1;
    const qint64 mtimeMs = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0;

    if (!isSelf) {
        QMutexLocker locked(&cache.lock);
        const auto it = cache.entries.constFind(exePath);
        if (it != cache.entries.constEnd() && it.value() && it.value()->fileSize == size && it.value()->mtimeMs == mtimeMs)
            return it.value();
    }

    std::shared_ptr<CachedElf> loaded = loadElf(exePath, size, mtimeMs);
    QMutexLocker locked(&cache.lock);
    ++cache.loadCount;
    cache.entries.insert(exePath, loaded);
    return loaded;
}
#endif

} // namespace

uintptr_t mainExeBase()
{
#if defined(__linux__)
    uintptr_t base = 0;
    dl_iterate_phdr(baseCallback, &base);
    return base;
#else
    return 0;
#endif
}

bool readBuildId(const QString& exePath, QString* buildIdHex)
{
    if (buildIdHex)
        buildIdHex->clear();
#if defined(__linux__)
    const std::shared_ptr<CachedElf> entry = getCachedElf(exePath);
    if (!entry || !entry->valid || !entry->hasBuildId)
        return false;
    if (buildIdHex)
        *buildIdHex = entry->buildId;
    return true;
#else
    Q_UNUSED(exePath);
    return false;
#endif
}

bool findSymbolInfo(const QString& exePath, const char* mangledName, SymbolInfo* out)
{
    if (out)
        *out = {};
#if defined(__linux__)
    if (!mangledName || !mangledName[0] || !out)
        return false;
    const std::shared_ptr<CachedElf> entry = getCachedElf(exePath);
    if (!entry || !entry->valid)
        return false;

    const QByteArray key = QByteArray::fromRawData(mangledName, int(std::strlen(mangledName)));
    const auto it = entry->symbols.constFind(key);
    if (it == entry->symbols.constEnd())
        return false;

    const uintptr_t base = (entry->isPie && exePath == QLatin1String("/proc/self/exe")) ? mainExeBase() : 0;
    out->addr = base + it->addr;
    out->size = it->size;
    return true;
#else
    Q_UNUSED(exePath);
    Q_UNUSED(mangledName);
    return false;
#endif
}

uintptr_t findSymbol(const QString& exePath, const char* mangledName)
{
    SymbolInfo info;
    return findSymbolInfo(exePath, mangledName, &info) ? info.addr : 0;
}

void clearCache()
{
#if defined(__linux__)
    ElfCache& cache = elfCache();
    QMutexLocker locked(&cache.lock);
    cache.entries.clear();
    cache.loadCount = 0;
#endif
}

uint64_t cacheLoadCountForTest()
{
#if defined(__linux__)
    ElfCache& cache = elfCache();
    QMutexLocker locked(&cache.lock);
    return cache.loadCount;
#else
    return 0;
#endif
}

} // namespace elf
