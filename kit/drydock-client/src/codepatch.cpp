// SPDX-License-Identifier: MIT
#include "codepatch.h"

#ifdef DRYDOCK_AS_MOD
#include "osm_native.h"
#endif

#include <cstring>
#include <climits>
#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <fstream>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace codepatch {

namespace {
constexpr quintptr kPage = 0x1000;
constexpr quintptr kReach = 0x70000000; // well inside a rel32's +-2 GB
} // namespace

NearBlock allocNear(quintptr target)
{
    NearBlock b;
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const quintptr gran = si.dwAllocationGranularity;
    const quintptr lo = target > kReach ? target - kReach : gran;
    const quintptr hi = target + kReach;
    // Try free regions going up from the low end, then take two pages in the first one that works.
    for (quintptr a = (lo + gran - 1) & ~(gran - 1); a < hi; a += gran) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi) == 0)
            break;
        if (mbi.State != MEM_FREE) {
            const quintptr next = reinterpret_cast<quintptr>(mbi.BaseAddress) + mbi.RegionSize;
            if (next > a)
                a = ((next + gran - 1) & ~(gran - 1)) - gran;
            continue;
        }
        void* p = VirtualAlloc(reinterpret_cast<void*>(a), 2 * kPage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p)
            continue;
        b.code = static_cast<quint8*>(p);
        b.data = b.code + kPage;
        std::memset(b.code, 0xcc, kPage); // int3 anywhere the guard doesn't write
        return b;
    }
#elif defined(__linux__)
    const long ps = sysconf(_SC_PAGESIZE);
    const quintptr page = ps > 0 ? quintptr(ps) : kPage;
    const quintptr need = 2 * page;
    const quintptr lo = target > kReach ? target - kReach : 0x10000u;
    const quintptr hi = target + kReach;
    std::ifstream maps("/proc/self/maps");
    std::string line;
    quintptr prevEnd = 0x10000u;
    auto tryMap = [&](quintptr gapStart, quintptr gapEnd) -> bool {
        if (gapEnd <= gapStart)
            return false;
        const quintptr a = std::max(gapStart, lo);
        const quintptr z = std::min(gapEnd, hi);
        const quintptr aligned = (a + page - 1) & ~(page - 1);
        if (aligned + need > z || aligned + need < aligned)
            return false;
        void* p = mmap(reinterpret_cast<void*>(aligned), need, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
            return false;
        const quintptr got = reinterpret_cast<quintptr>(p);
        const qint64 d = got > target ? qint64(got - target) : qint64(target - got);
        if (d >= qint64(kReach)) {
            munmap(p, need);
            return false;
        }
        b.code = static_cast<quint8*>(p);
        b.data = b.code + page;
        std::memset(b.code, 0xcc, page);
        return true;
    };
    while (std::getline(maps, line)) {
        std::istringstream iss(line);
        std::string range;
        if (!(iss >> range))
            continue;
        const size_t dash = range.find('-');
        if (dash == std::string::npos)
            continue;
        const quintptr start = std::stoull(range.substr(0, dash), nullptr, 16);
        const quintptr end = std::stoull(range.substr(dash + 1), nullptr, 16);
        if (tryMap(prevEnd, start))
            return b;
        if (end > prevEnd)
            prevEnd = end;
    }
    tryMap(prevEnd, hi);
#endif
    return b;
}

bool finishCode(const NearBlock& b)
{
#ifdef _WIN32
    DWORD old = 0;
    if (!VirtualProtect(b.code, kPage, PAGE_EXECUTE_READ, &old))
        return false;
    return FlushInstructionCache(GetCurrentProcess(), b.code, kPage) != 0;
#elif defined(__linux__)
    const long ps = sysconf(_SC_PAGESIZE);
    const size_t page = ps > 0 ? size_t(ps) : size_t(kPage);
    if (mprotect(b.code, page, PROT_READ | PROT_EXEC) != 0)
        return false;
    __builtin___clear_cache(reinterpret_cast<char*>(b.code), reinterpret_cast<char*>(b.code + page));
    return true;
#else
    (void)b;
    return false;
#endif
}

void freeNear(const NearBlock& b)
{
    if (!b.code)
        return;
#ifdef _WIN32
    VirtualFree(b.code, 0, MEM_RELEASE);
#elif defined(__linux__)
    const long ps = sysconf(_SC_PAGESIZE);
    const size_t page = ps > 0 ? size_t(ps) : size_t(kPage);
    munmap(b.code, 2 * page);
#endif
}

bool rel32(quintptr from, int len, quintptr to, qint32* out)
{
    const qint64 d = qint64(to) - qint64(from + len);
    if (d < INT32_MIN || d > INT32_MAX)
        return false;
    *out = qint32(d);
    return true;
}

bool writeChecked(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    if (expect.size() != bytes.size()) {
        if (why)
            *why = QStringLiteral("patch and original differ in length");
        return false;
    }
#ifdef DRYDOCK_AS_MOD
    if (!osm_native) {
        if (why)
            *why = QStringLiteral("no mod host patch interface");
        return false;
    }
    if (!osm_patch(uintptr_t(at), reinterpret_cast<const uint8_t*>(expect.constData()),
                   reinterpret_cast<const uint8_t*>(bytes.constData()), uint32_t(bytes.size()))) {
        if (why)
            *why = QStringLiteral("the core refused the patch (code changed, or overlaps another)");
        return false;
    }
    return true;
#else
    if (std::memcmp(reinterpret_cast<const void*>(at), expect.constData(), size_t(expect.size())) != 0) {
        if (why)
            *why = QStringLiteral("the code at the patch site isn't what was checked");
        return false;
    }
#ifdef _WIN32
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), size_t(bytes.size()), PAGE_EXECUTE_READWRITE, &old)) {
        if (why)
            *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(at), bytes.constData(), size_t(bytes.size()));
    DWORD ignored = 0;
    const bool restored = VirtualProtect(reinterpret_cast<void*>(at), size_t(bytes.size()), old, &ignored) != 0;
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), size_t(bytes.size()));
    // The bytes are in either way, so this is still a success; the note says what was left.
    if (!restored && why)
        *why = QStringLiteral("the patched code was written, but its page protection couldn't be put back");
    return true;
#elif defined(__linux__)
    const long ps = sysconf(_SC_PAGESIZE);
    const quintptr page = ps > 0 ? quintptr(ps) : kPage;
    const quintptr start = at & ~(page - 1);
    const quintptr end = (at + size_t(bytes.size()) + page - 1) & ~(page - 1);
    if (mprotect(reinterpret_cast<void*>(start), end - start, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        if (why)
            *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(at), bytes.constData(), size_t(bytes.size()));
    const bool restored = mprotect(reinterpret_cast<void*>(start), end - start, PROT_READ | PROT_EXEC) == 0;
    __builtin___clear_cache(reinterpret_cast<char*>(at), reinterpret_cast<char*>(at + size_t(bytes.size())));
    if (!restored && why)
        *why = QStringLiteral("the patched code was written, but its page protection couldn't be put back");
    return true;
#else
    if (why)
        *why = QStringLiteral("unsupported platform");
    return false;
#endif
#endif
}

} // namespace codepatch
