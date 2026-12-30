// SPDX-License-Identifier: MIT
// Clean-room permissive x86_64 inline detour implementation (zero GPL/LGPL).
// Supports standard System V AMD64 function prologues using an instruction-length table,
// mprotect writable/executable transitions, RIP-relative disp32 relocation when near,
// and exact original-byte restoration on removeDetour.
#include "elf_detour.h"

#include <QHash>
#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace elf {

namespace {

// Decodes the length of a single x86_64 instruction. Returns 0 on unsupported/truncated encoding.
size_t decodeInsnLen(const uint8_t* p, size_t maxBytes)
{
    size_t i = 0;
    bool opSize = false;
    bool addrSize = false;
    uint8_t rex = 0;

    // Legacy prefixes.
    while (i < maxBytes) {
        const uint8_t b = p[i];
        if (b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x36 || b == 0x3E || b == 0x26 || b == 0x64 || b == 0x65) {
            ++i;
        } else if (b == 0x66) {
            opSize = true;
            ++i;
        } else if (b == 0x67) {
            addrSize = true;
            ++i;
        } else {
            break;
        }
    }
    // REX prefix (0x40..0x4F).
    if (i < maxBytes && (p[i] & 0xF0) == 0x40) {
        rex = p[i++];
    }
    if (i >= maxBytes)
        return 0;

    const bool rexW = (rex & 0x08) != 0;
    const uint8_t op = p[i++];

    auto decodeModRm = [&](bool hasSibOk) -> bool {
        if (i >= maxBytes)
            return false;
        const uint8_t modrm = p[i++];
        const uint8_t mod = (modrm >> 6) & 3u;
        const uint8_t rm = modrm & 7u;
        if (mod != 3u && rm == 4u && hasSibOk) {
            if (i >= maxBytes)
                return false;
            const uint8_t sib = p[i++];
            const uint8_t base = sib & 7u;
            if (mod == 0u && base == 5u) {
                if (i + 4 > maxBytes)
                    return false;
                i += 4;
            }
        }
        if (mod == 0u && rm == 5u) {
            if (i + 4 > maxBytes)
                return false;
            i += 4;
        } else if (mod == 1u) {
            if (i + 1 > maxBytes)
                return false;
            i += 1;
        } else if (mod == 2u) {
            if (i + 4 > maxBytes)
                return false;
            i += 4;
        }
        return true;
    };

    const size_t imm32Or16 = opSize && !rexW ? 2 : 4;
    const size_t imm64Or32 = rexW ? 8 : (opSize ? 2 : 4);
    (void)addrSize;

    // 2-byte escape 0x0F.
    if (op == 0x0F) {
        if (i >= maxBytes)
            return 0;
        const uint8_t op2 = p[i++];
        if (op2 == 0x1E || op2 == 0x1F) { // ENDBR64 / multi-byte NOP
            if (!decodeModRm(true))
                return 0;
            return i;
        }
        if (op2 >= 0x80 && op2 <= 0x8F) { // Jcc rel32
            return i + 4 <= maxBytes ? i + 4 : 0;
        }
        if (op2 >= 0x40 && op2 <= 0x4F) { // CMOVcc
            return decodeModRm(true) ? i : 0;
        }
        if (op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF || op2 == 0xAF || op2 == 0x10 || op2 == 0x11 || op2 == 0x28 || op2 == 0x29 || op2 == 0x2E || op2 == 0x2F || op2 == 0x57 || op2 == 0x6E || op2 == 0x7E || op2 == 0xD6 || op2 == 0xEF || op2 == 0x6F || op2 == 0x7F || op2 == 0x05) {
            if (op2 == 0x05)
                return i; // syscall
            return decodeModRm(true) ? i : 0;
        }
        if (op2 == 0xB8 || op2 == 0xBC || op2 == 0xBD) {
            return decodeModRm(true) ? i : 0;
        }
        if (op2 == 0xBA) { // BT/BTS/BTR/BTC imm8
            if (!decodeModRm(true) || i + 1 > maxBytes)
                return 0;
            return i + 1;
        }
        if (op2 == 0xA2 || op2 == 0x31)
            return i; // cpuid / rdtsc
        return 0;
    }

    // Single-byte no-operand / reg-encoded instructions.
    if (op == 0x90 || op == 0xC3 || op == 0xC9 || op == 0xCC || op == 0xF4 || op == 0x99 || op == 0x98 || op == 0xFC || op == 0xFD)
        return i;
    if ((op >= 0x50 && op <= 0x5F) || (op >= 0x91 && op <= 0x97)) // push/pop r64, xchg rax
        return i;
    if (op >= 0xB0 && op <= 0xB7) // mov r8, imm8
        return i + 1 <= maxBytes ? i + 1 : 0;
    if (op >= 0xB8 && op <= 0xBF) // mov r, imm16/32/64
        return i + imm64Or32 <= maxBytes ? i + imm64Or32 : 0;

    // Immediate ALU / jmp / call.
    if (op == 0x04 || op == 0x0C || op == 0x14 || op == 0x1C || op == 0x24 || op == 0x2C || op == 0x34 || op == 0x3C || op == 0xA8)
        return i + 1 <= maxBytes ? i + 1 : 0;
    if (op == 0x05 || op == 0x0D || op == 0x15 || op == 0x1D || op == 0x25 || op == 0x2D || op == 0x35 || op == 0x3D || op == 0xA9)
        return i + imm32Or16 <= maxBytes ? i + imm32Or16 : 0;
    if (op == 0x6A || op == 0xEB || (op >= 0x70 && op <= 0x7F))
        return i + 1 <= maxBytes ? i + 1 : 0;
    if (op == 0x68 || op == 0xE8 || op == 0xE9)
        return i + 4 <= maxBytes ? i + 4 : 0;
    if (op == 0xC2)
        return i + 2 <= maxBytes ? i + 2 : 0;

    // ModRM-only instructions.
    switch (op) {
    case 0x00: case 0x01: case 0x02: case 0x03:
    case 0x08: case 0x09: case 0x0A: case 0x0B:
    case 0x10: case 0x11: case 0x12: case 0x13:
    case 0x18: case 0x19: case 0x1A: case 0x1B:
    case 0x20: case 0x21: case 0x22: case 0x23:
    case 0x28: case 0x29: case 0x2A: case 0x2B:
    case 0x30: case 0x31: case 0x32: case 0x33:
    case 0x38: case 0x39: case 0x3A: case 0x3B:
    case 0x63: case 0x84: case 0x85: case 0x86: case 0x87:
    case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8C: case 0x8D: case 0x8E: case 0x8F:
    case 0xD1: case 0xD3: case 0xFF: case 0xFE:
        return decodeModRm(true) ? i : 0;
    case 0x80: case 0x82: case 0x83: case 0xC0: case 0xC1: case 0xC6:
        if (!decodeModRm(true) || i + 1 > maxBytes)
            return 0;
        return i + 1;
    case 0x81: case 0xC7:
        if (!decodeModRm(true) || i + imm32Or16 > maxBytes)
            return 0;
        return i + imm32Or16;
    case 0x69:
        if (!decodeModRm(true) || i + imm32Or16 > maxBytes)
            return 0;
        return i + imm32Or16;
    case 0x6B:
        if (!decodeModRm(true) || i + 1 > maxBytes)
            return 0;
        return i + 1;
    case 0xF6: {
        const size_t modPos = i;
        if (!decodeModRm(true))
            return 0;
        const uint8_t reg = (p[modPos] >> 3) & 7u;
        if (reg == 0u || reg == 1u) { // TEST r/m8, imm8
            if (i + 1 > maxBytes)
                return 0;
            i += 1;
        }
        return i;
    }
    case 0xF7: {
        const size_t modPos = i;
        if (!decodeModRm(true))
            return 0;
        const uint8_t reg = (p[modPos] >> 3) & 7u;
        if (reg == 0u || reg == 1u) { // TEST r/m, imm
            if (i + imm32Or16 > maxBytes)
                return 0;
            i += imm32Or16;
        }
        return i;
    }
    default:
        break;
    }
    return 0;
}

#if defined(__linux__)
constexpr size_t kAbsJmpSize = 14; // FF 25 00 00 00 00 <uint64 addr>

void writeAbsJump(uint8_t* dst, uint64_t addr)
{
    dst[0] = 0xFF;
    dst[1] = 0x25;
    dst[2] = 0x00;
    dst[3] = 0x00;
    dst[4] = 0x00;
    dst[5] = 0x00;
    std::memcpy(dst + 6, &addr, sizeof(addr));
}

bool setPageProt(void* addr, size_t len, int prot)
{
    const long pageSize = sysconf(_SC_PAGESIZE);
    const uintptr_t ps = pageSize > 0 ? uintptr_t(pageSize) : 4096u;
    const uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~(ps - 1u);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + len + ps - 1u) & ~(ps - 1u);
    return mprotect(reinterpret_cast<void*>(start), end - start, prot) == 0;
}

// Check if a copied instruction uses RIP-relative ModRM (mod=0, rm=5) and relocate its disp32 if possible.
bool relocateRipRelative(uint8_t* dst, const uint8_t* src, size_t len, uintptr_t oldEnd, uintptr_t newEnd)
{
    size_t i = 0;
    while (i < len && (src[i] == 0xF0 || src[i] == 0xF2 || src[i] == 0xF3 || src[i] == 0x2E || src[i] == 0x36 || src[i] == 0x3E || src[i] == 0x26 || src[i] == 0x64 || src[i] == 0x65 || src[i] == 0x66 || src[i] == 0x67))
        ++i;
    if (i < len && (src[i] & 0xF0) == 0x40)
        ++i;
    if (i >= len)
        return true;
    const uint8_t op = src[i++];
    if (op == 0xE8 || op == 0xE9 || (op == 0x0F && i < len && src[i] >= 0x80 && src[i] <= 0x8F)) {
        const size_t dispOff = (op == 0x0F) ? i + 1 : i;
        if (dispOff + 4 > len)
            return false;
        int32_t oldDisp = 0;
        std::memcpy(&oldDisp, src + dispOff, 4);
        const intptr_t absTarget = intptr_t(oldEnd) + intptr_t(oldDisp);
        const intptr_t newDisp = absTarget - intptr_t(newEnd);
        if (newDisp < INT32_MIN || newDisp > INT32_MAX)
            return false;
        const int32_t d = int32_t(newDisp);
        std::memcpy(dst + dispOff, &d, 4);
        return true;
    }
    if (op == 0xEB || (op >= 0x70 && op <= 0x7F))
        return false; // short relative jump in prologue unsupported
    if (op == 0x0F) {
        if (i >= len)
            return true;
        const uint8_t op2 = src[i++];
        if (op2 == 0x1E || op2 == 0x1F || (op2 >= 0x40 && op2 <= 0x4F) || op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF || op2 == 0xAF || op2 == 0x10 || op2 == 0x11 || op2 == 0x28 || op2 == 0x29 || op2 == 0x2E || op2 == 0x2F || op2 == 0x57 || op2 == 0x6E || op2 == 0x7E || op2 == 0xD6 || op2 == 0xEF || op2 == 0x6F || op2 == 0x7F || op2 == 0xBA) {
            if (i < len && ((src[i] >> 6) & 3u) == 0u && (src[i] & 7u) == 5u && i + 5 <= len) {
                int32_t oldDisp = 0;
                std::memcpy(&oldDisp, src + i + 1, 4);
                const intptr_t absTarget = intptr_t(oldEnd) + intptr_t(oldDisp);
                const intptr_t newDisp = absTarget - intptr_t(newEnd);
                if (newDisp < INT32_MIN || newDisp > INT32_MAX)
                    return false;
                const int32_t d = int32_t(newDisp);
                std::memcpy(dst + i + 1, &d, 4);
            }
        }
        return true;
    }
    // Check ModRM for RIP-relative addressing.
    const bool hasModRm = (op <= 0x3B && (op & 7u) <= 3u) || op == 0x63 || (op >= 0x80 && op <= 0x8F) || op == 0xC0 || op == 0xC1 || op == 0xC6 || op == 0xC7 || op == 0xD1 || op == 0xD3 || op == 0xF6 || op == 0xF7 || op == 0xFE || op == 0xFF;
    if (hasModRm && i < len && ((src[i] >> 6) & 3u) == 0u && (src[i] & 7u) == 5u && i + 5 <= len) {
        int32_t oldDisp = 0;
        std::memcpy(&oldDisp, src + i + 1, 4);
        const intptr_t absTarget = intptr_t(oldEnd) + intptr_t(oldDisp);
        const intptr_t newDisp = absTarget - intptr_t(newEnd);
        if (newDisp < INT32_MIN || newDisp > INT32_MAX)
            return false;
        const int32_t d = int32_t(newDisp);
        std::memcpy(dst + i + 1, &d, 4);
    }
    return true;
}

void* allocNearPage(uintptr_t target, size_t size)
{
    constexpr uintptr_t kGran = 0x10000;
    constexpr uintptr_t kReach = 0x60000000;
    const uintptr_t lo = target > kReach ? (target - kReach) & ~(kGran - 1u) : kGran;
    const uintptr_t hi = target + kReach;
    for (uintptr_t hint = (target & ~(kGran - 1u)); hint < hi; hint += kGran * 16) {
        void* p = mmap(reinterpret_cast<void*>(hint), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
            continue;
        const intptr_t diff = intptr_t(reinterpret_cast<uintptr_t>(p)) - intptr_t(target);
        if (diff >= -0x78000000 && diff <= 0x78000000)
            return p;
        munmap(p, size);
    }
    for (uintptr_t hint = (target & ~(kGran - 1u)); hint > lo; hint -= kGran * 16) {
        void* p = mmap(reinterpret_cast<void*>(hint), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
            continue;
        const intptr_t diff = intptr_t(reinterpret_cast<uintptr_t>(p)) - intptr_t(target);
        if (diff >= -0x78000000 && diff <= 0x78000000)
            return p;
        munmap(p, size);
    }
    return mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

struct DetourRecord
{
    std::vector<uint8_t> original;
    void* tramp = nullptr;
    size_t trampSize = 0;
};

QMutex& detourMutex()
{
    static QMutex m;
    return m;
}

QHash<uintptr_t, DetourRecord>& detourMap()
{
    static QHash<uintptr_t, DetourRecord> map;
    return map;
}
#endif

} // namespace

size_t measurePrologue(const void* code, size_t minBytes)
{
    if (!code || minBytes == 0)
        return 0;
    const uint8_t* p = static_cast<const uint8_t*>(code);
    size_t total = 0;
    while (total < minBytes) {
        const size_t n = decodeInsnLen(p + total, 64);
        if (n == 0)
            return 0;
        total += n;
    }
    return total;
}

bool installDetour(void* target, void* replacement, void** trampoline)
{
#if defined(__linux__)
    if (!target || !replacement || !trampoline)
        return false;
    *trampoline = nullptr;

    const uintptr_t key = reinterpret_cast<uintptr_t>(target);
    QMutexLocker locked(&detourMutex());
    if (detourMap().contains(key))
        return false;

    const size_t patchLen = measurePrologue(target, kAbsJmpSize);
    if (patchLen < kAbsJmpSize || patchLen > 64)
        return false;

    const long pageSize = sysconf(_SC_PAGESIZE);
    const size_t trampSize = pageSize > 0 ? size_t(pageSize) : 4096u;
    void* trampMem = allocNearPage(key, trampSize);
    if (!trampMem || trampMem == MAP_FAILED)
        return false;

    uint8_t* tramp = static_cast<uint8_t*>(trampMem);
    const uint8_t* src = static_cast<const uint8_t*>(target);
    std::memcpy(tramp, src, patchLen);

    // Relocate any RIP-relative instructions in the copied prologue.
    size_t off = 0;
    while (off < patchLen) {
        const size_t insnLen = decodeInsnLen(src + off, patchLen - off);
        if (!insnLen || !relocateRipRelative(tramp + off, src + off, insnLen, key + off + insnLen, reinterpret_cast<uintptr_t>(tramp) + off + insnLen)) {
            munmap(trampMem, trampSize);
            return false;
        }
        off += insnLen;
    }
    writeAbsJump(tramp + patchLen, uint64_t(key + patchLen));
    if (mprotect(trampMem, trampSize, PROT_READ | PROT_EXEC) != 0) {
        munmap(trampMem, trampSize);
        return false;
    }
    __builtin___clear_cache(reinterpret_cast<char*>(trampMem), reinterpret_cast<char*>(trampMem) + patchLen + kAbsJmpSize);

    DetourRecord rec;
    rec.original.assign(src, src + patchLen);
    rec.tramp = trampMem;
    rec.trampSize = trampSize;

    if (!setPageProt(target, patchLen, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        munmap(trampMem, trampSize);
        return false;
    }
    uint8_t patch[64];
    std::memset(patch, 0x90, patchLen);
    writeAbsJump(patch, uint64_t(reinterpret_cast<uintptr_t>(replacement)));
    std::memcpy(target, patch, patchLen);
    setPageProt(target, patchLen, PROT_READ | PROT_EXEC);
    __builtin___clear_cache(static_cast<char*>(target), static_cast<char*>(target) + patchLen);

    detourMap().insert(key, std::move(rec));
    *trampoline = trampMem;
    return true;
#else
    Q_UNUSED(target);
    Q_UNUSED(replacement);
    Q_UNUSED(trampoline);
    return false;
#endif
}

bool removeDetour(void* target)
{
#if defined(__linux__)
    if (!target)
        return false;
    const uintptr_t key = reinterpret_cast<uintptr_t>(target);
    QMutexLocker locked(&detourMutex());
    const auto it = detourMap().find(key);
    if (it == detourMap().end())
        return false;

    const DetourRecord rec = std::move(it.value());
    detourMap().erase(it);

    if (!setPageProt(target, rec.original.size(), PROT_READ | PROT_WRITE | PROT_EXEC)) {
        munmap(rec.tramp, rec.trampSize);
        return false;
    }
    std::memcpy(target, rec.original.data(), rec.original.size());
    setPageProt(target, rec.original.size(), PROT_READ | PROT_EXEC);
    __builtin___clear_cache(static_cast<char*>(target), static_cast<char*>(target) + rec.original.size());
    munmap(rec.tramp, rec.trampSize);
    return true;
#else
    Q_UNUSED(target);
    return false;
#endif
}

} // namespace elf
