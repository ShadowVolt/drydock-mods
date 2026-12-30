// SPDX-License-Identifier: MIT
#include "elf_symbols.h"

#include <QFile>

#include <cstring>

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

template <class T> bool readPod(const QByteArray& bytes, size_t off, T* out)
{
    if (off > static_cast<size_t>(bytes.size()) || sizeof(T) > static_cast<size_t>(bytes.size()) - off)
        return false;
    std::memcpy(out, bytes.constData() + off, sizeof(T));
    return true;
}

bool isValidElf64(const QByteArray& data, Elf64_Ehdr* ehdr)
{
    if (!readPod(data, 0, ehdr))
        return false;
    if (std::memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0)
        return false;
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS64 || ehdr->e_ident[EI_DATA] != ELFDATA2LSB)
        return false;
    if (ehdr->e_shentsize < sizeof(Elf64_Shdr) || ehdr->e_shnum == 0)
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

bool findInSymSection(const QByteArray& data, const Elf64_Ehdr& ehdr, const Elf64_Shdr& symSh,
                      const char* mangledName, size_t wantedLen, SymbolInfo* out)
{
    const size_t total = static_cast<size_t>(data.size());
    if (symSh.sh_entsize < sizeof(Elf64_Sym) || symSh.sh_link >= ehdr.e_shnum)
        return false;
    if (symSh.sh_offset > total || symSh.sh_size > total - symSh.sh_offset)
        return false;

    Elf64_Shdr strSh = {};
    if (!readPod(data, size_t(ehdr.e_shoff) + size_t(symSh.sh_link) * ehdr.e_shentsize, &strSh))
        return false;
    if (strSh.sh_offset > total || strSh.sh_size > total - strSh.sh_offset)
        return false;

    const char* strTab = data.constData() + strSh.sh_offset;
    const size_t strSize = size_t(strSh.sh_size);
    const size_t symCount = size_t(symSh.sh_size / symSh.sh_entsize);

    for (size_t i = 0; i < symCount; ++i) {
        Elf64_Sym sym = {};
        if (!readPod(data, size_t(symSh.sh_offset) + i * symSh.sh_entsize, &sym))
            break;
        if (sym.st_value == 0 || sym.st_shndx == SHN_UNDEF || sym.st_name >= strSize)
            continue;
        const char* name = strTab + sym.st_name;
        const size_t maxLen = strSize - size_t(sym.st_name);
        const size_t nameLen = strnlen(name, maxLen);
        // Ignore GCC cold-path split clones (.cold, .cold.0, etc.).
        if (containsCold(name, nameLen))
            continue;
        if (nameLen == wantedLen && std::memcmp(name, mangledName, wantedLen) == 0) {
            out->addr = static_cast<uintptr_t>(sym.st_value);
            out->size = static_cast<size_t>(sym.st_size);
            return true;
        }
    }
    return false;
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
    QFile f(exePath);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray data = f.readAll();
    Elf64_Ehdr ehdr = {};
    if (!isValidElf64(data, &ehdr))
        return false;

    const size_t total = static_cast<size_t>(data.size());
    for (uint16_t i = 0; i < ehdr.e_shnum; ++i) {
        Elf64_Shdr sh = {};
        if (!readPod(data, size_t(ehdr.e_shoff) + size_t(i) * ehdr.e_shentsize, &sh))
            return false;
        if (sh.sh_type != SHT_NOTE)
            continue;
        if (sh.sh_offset > total || sh.sh_size > total - sh.sh_offset)
            continue;
        QString found;
        if (parseNoteBuildId(data.constData() + sh.sh_offset, size_t(sh.sh_size), &found)) {
            if (buildIdHex)
                *buildIdHex = found;
            return true;
        }
    }
    if (ehdr.e_phentsize >= sizeof(Elf64_Phdr)) {
        for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
            Elf64_Phdr ph = {};
            if (!readPod(data, size_t(ehdr.e_phoff) + size_t(i) * ehdr.e_phentsize, &ph))
                return false;
            if (ph.p_type != PT_NOTE)
                continue;
            if (ph.p_offset > total || ph.p_filesz > total - ph.p_offset)
                continue;
            QString found;
            if (parseNoteBuildId(data.constData() + ph.p_offset, size_t(ph.p_filesz), &found)) {
                if (buildIdHex)
                    *buildIdHex = found;
                return true;
            }
        }
    }
    return false;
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
    QFile f(exePath);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray data = f.readAll();
    Elf64_Ehdr ehdr = {};
    if (!isValidElf64(data, &ehdr))
        return false;

    const size_t wantedLen = std::strlen(mangledName);
    const uint32_t kinds[2] = {SHT_SYMTAB, SHT_DYNSYM};
    SymbolInfo found;
    bool ok = false;
    for (uint32_t kind : kinds) {
        for (uint16_t i = 0; i < ehdr.e_shnum; ++i) {
            Elf64_Shdr sh = {};
            if (!readPod(data, size_t(ehdr.e_shoff) + size_t(i) * ehdr.e_shentsize, &sh))
                return false;
            if (sh.sh_type != kind)
                continue;
            if (findInSymSection(data, ehdr, sh, mangledName, wantedLen, &found)) {
                ok = true;
                break;
            }
        }
        if (ok)
            break;
    }
    if (!ok)
        return false;

    const bool isPie = ehdr.e_type == ET_DYN;
    const uintptr_t base = (isPie && exePath == QLatin1String("/proc/self/exe")) ? mainExeBase() : 0;
    out->addr = base + found.addr;
    out->size = found.size;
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

} // namespace elf
