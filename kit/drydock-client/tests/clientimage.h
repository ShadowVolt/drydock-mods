// SPDX-License-Identifier: MIT
// Test helper: maps a client exe file so a test can run a few of its functions. Headers and sections go to
// their RVAs in fresh read/write/execute memory, the base relocations are applied for that address, and every
// import slot is filled by `resolve` (dll name, function name), or with a stand-in that stops the test if the
// client's code ever calls it. Nothing of the client starts: no entry point, no TLS callbacks, no constructors.
// Only for functions that need nothing but their own code, .rdata and the imports the test gives them.
#pragma once

#include <QByteArray>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <windows.h>

namespace clientimage {

inline void unresolvedImport()
{
    std::fprintf(stderr, "FATAL: the mapped client called an import the test didn't provide\n");
    std::abort();
}

using Resolver = std::function<void*(const char* dll, const char* name)>;

// Base address of the mapping, or null. The memory is never freed (tests may keep pointers into it).
inline quint8* map(const QByteArray& f, const Resolver& resolve)
{
    auto u16 = [&](qint64 at) { quint16 v = 0; if (at >= 0 && at + 2 <= f.size()) std::memcpy(&v, f.constData() + at, 2); return v; };
    auto u32 = [&](qint64 at) { quint32 v = 0; if (at >= 0 && at + 4 <= f.size()) std::memcpy(&v, f.constData() + at, 4); return v; };
    const qint64 pe = u32(0x3c);
    const qint64 opt = pe + 24;
    const int nSec = u16(pe + 6);
    const qint64 sec0 = opt + u16(pe + 20);
    if (pe <= 0 || u16(opt) != 0x20b)
        return nullptr;
    quint64 imageBase = 0;
    std::memcpy(&imageBase, f.constData() + opt + 24, 8);
    const quint32 sizeOfImage = u32(opt + 56), sizeOfHeaders = u32(opt + 60);
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, sizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!mem || sizeOfHeaders > quint32(f.size()))
        return nullptr;
    std::memcpy(mem, f.constData(), sizeOfHeaders);
    for (int i = 0; i < nSec; ++i) {
        const qint64 s = sec0 + i * 40;
        const quint32 vsize = u32(s + 8), va = u32(s + 12), rawSize = u32(s + 16), raw = u32(s + 20);
        const quint32 n = qMin(vsize ? vsize : rawSize, rawSize);
        if (va + n > sizeOfImage || qint64(raw) + n > f.size())
            return nullptr;
        std::memcpy(mem + va, f.constData() + raw, n);
    }
    // Base relocations (directory 5): DIR64 entries.
    const quint32 relVa = u32(opt + 112 + 5 * 8), relSize = u32(opt + 112 + 5 * 8 + 4);
    const quint64 delta = quint64(reinterpret_cast<quintptr>(mem)) - imageBase;
    for (quint32 at = 0; at + 8 <= relSize;) {
        quint32 page, size;
        std::memcpy(&page, mem + relVa + at, 4);
        std::memcpy(&size, mem + relVa + at + 4, 4);
        if (size < 8)
            break;
        for (quint32 e = 8; e + 2 <= size; e += 2) {
            quint16 entry;
            std::memcpy(&entry, mem + relVa + at + e, 2);
            if ((entry >> 12) == 10) {
                quint64 v;
                std::memcpy(&v, mem + page + (entry & 0xfff), 8);
                v += delta;
                std::memcpy(mem + page + (entry & 0xfff), &v, 8);
            }
        }
        at += size;
    }
    // Imports (directory 1): 20-byte descriptors {lookup table, stamp, chain, name, address table}.
    const quint32 impVa = u32(opt + 112 + 1 * 8);
    for (quint32 d = impVa; impVa; d += 20) {
        quint32 ilt, nameRva, iat;
        std::memcpy(&ilt, mem + d, 4);
        std::memcpy(&nameRva, mem + d + 12, 4);
        std::memcpy(&iat, mem + d + 16, 4);
        if (!nameRva && !iat)
            break;
        const char* dll = reinterpret_cast<const char*>(mem + nameRva);
        for (quint32 k = 0;; k += 8) {
            quint64 entry;
            std::memcpy(&entry, mem + (ilt ? ilt : iat) + k, 8);
            if (!entry)
                break;
            void* fn = nullptr;
            if (!(entry >> 63))
                fn = resolve(dll, reinterpret_cast<const char*>(mem + quint32(entry) + 2));
            if (!fn)
                fn = reinterpret_cast<void*>(&unresolvedImport);
            const quint64 v = quint64(reinterpret_cast<quintptr>(fn));
            std::memcpy(mem + iat + k, &v, 8);
        }
    }
    FlushInstructionCache(GetCurrentProcess(), mem, sizeOfImage);
    return mem;
}

} // namespace clientimage
