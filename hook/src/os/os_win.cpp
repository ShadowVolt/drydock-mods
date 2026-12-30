// SPDX-License-Identifier: MIT
#include "os.h"

#ifdef _WIN32

#include "MinHook.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>

#include <csetjmp>
#include <cstring>
#include <windows.h>
#include <bcrypt.h>

namespace os {

namespace {

constexpr uintptr_t kReach = 0x70000000;
constexpr int kHalf = 32;

thread_local jmp_buf g_sehBuf;
thread_local volatile bool g_sehActive = false;
thread_local volatile unsigned long g_sehCode = 0;

LONG WINAPI vectoredSehHandler(EXCEPTION_POINTERS* info)
{
    if (!g_sehActive || !info || !info->ExceptionRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    // Catch synchronous hardware/runtime faults inside guarded mod calls.
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
        code == EXCEPTION_FLT_DIVIDE_BY_ZERO || code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED ||
        code == EXCEPTION_STACK_OVERFLOW) {
        g_sehCode = code;
        g_sehActive = false;
        longjmp(g_sehBuf, 1);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

bool runSeh(GuardedFn fn, void* ctx, unsigned long* code)
{
    PVOID handler = AddVectoredExceptionHandler(1, vectoredSehHandler);
    g_sehCode = 0;
    if (setjmp(g_sehBuf) != 0) {
        g_sehActive = false;
        if (handler)
            RemoveVectoredExceptionHandler(handler);
        if (code)
            *code = g_sehCode;
        return false;
    }
    g_sehActive = true;
    fn(ctx);
    g_sehActive = false;
    if (handler)
        RemoveVectoredExceptionHandler(handler);
    return true;
}

bool ensureMinHook()
{
    const MH_STATUS s = MH_Initialize();
    return s == MH_OK || s == MH_ERROR_ALREADY_INITIALIZED;
}

} // namespace

Module loadModule(const QString& path, bool onlyAlreadyLoaded)
{
    const QString native = QDir::toNativeSeparators(path);
    const auto* wide = reinterpret_cast<const wchar_t*>(native.utf16());
    if (onlyAlreadyLoaded)
        return static_cast<Module>(GetModuleHandleW(wide));
    DWORD before = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &before);
    HMODULE mod = LoadLibraryExW(wide, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetThreadErrorMode(before, nullptr);
    return static_cast<Module>(mod);
}

void* symbol(Module mod, const char* name)
{
    if (!mod || !name)
        return nullptr;
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(mod), name));
}

void closeModule(Module mod)
{
    if (mod)
        FreeLibrary(static_cast<HMODULE>(mod));
}

bool runGuarded(GuardedFn fn, void* ctx, QString* faultText)
{
    if (faultText)
        faultText->clear();
    if (!fn)
        return true;
    unsigned long code = 0;
    if (runSeh(fn, ctx, &code))
        return true;
    if (faultText)
        *faultText = QStringLiteral("SEH exception 0x%1").arg(qulonglong(code), 8, 16, QLatin1Char('0'));
    return false;
}

bool isInGuardedCall()
{
    return g_sehActive;
}

bool detourInstall(void* target, void* replacement, void** trampoline)
{
    if (!target || !replacement || !trampoline || !ensureMinHook())
        return false;
    *trampoline = nullptr;
    if (MH_CreateHook(target, replacement, trampoline) != MH_OK)
        return false;
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        *trampoline = nullptr;
        return false;
    }
    return true;
}

bool detourRemove(void* target)
{
    if (!target)
        return false;
    MH_DisableHook(target);
    return MH_RemoveHook(target) == MH_OK;
}

bool readBuildId(const QString& exePath, QString* md5Hex, QString* stampOrBuildId)
{
    if (md5Hex)
        md5Hex->clear();
    if (stampOrBuildId)
        stampOrBuildId->clear();
    QFile f(exePath);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray bytes = f.readAll();
    if (size_t(bytes.size()) < sizeof(IMAGE_DOS_HEADER))
        return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes.constData());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0)
        return false;
    if (size_t(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > size_t(bytes.size()))
        return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(bytes.constData() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return false;
    if (md5Hex)
        *md5Hex = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Md5).toHex());
    if (stampOrBuildId)
        *stampOrBuildId = QStringLiteral("0x%1").arg(qulonglong(nt->FileHeader.TimeDateStamp), 8, 16, QLatin1Char('0'));
    return true;
}

const char* managedPluginExt()
{
    return ".dll";
}

uint32_t currentThreadId()
{
    return uint32_t(GetCurrentThreadId());
}

bool verifyP256(const QByteArray& publicKey64, const QByteArray& data, const QByteArray& sig64)
{
    if (publicKey64.size() != 2 * kHalf || sig64.size() != 2 * kHalf)
        return false;
    struct
    {
        BCRYPT_ECCKEY_BLOB head;
        uint8_t at[2 * kHalf];
    } blob;
    static_assert(sizeof blob == sizeof(BCRYPT_ECCKEY_BLOB) + 2 * kHalf, "the key lies behind its head");
    blob.head = {BCRYPT_ECDSA_PUBLIC_P256_MAGIC, kHalf};
    std::memcpy(blob.at, publicKey64.constData(), sizeof blob.at);

    QByteArray sum = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
    QByteArray given = sig64;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    bool isRight = false;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptImportKeyPair(algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, reinterpret_cast<PUCHAR>(&blob), sizeof blob, 0) == 0) {
            isRight = BCryptVerifySignature(key, nullptr, reinterpret_cast<PUCHAR>(sum.data()), ULONG(sum.size()), reinterpret_cast<PUCHAR>(given.data()), ULONG(given.size()), 0) == 0;
            BCryptDestroyKey(key);
        }
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    return isRight;
}

bool writeCodeBytes(void* target, const void* bytes, size_t size, QString* why)
{
    DWORD old = 0;
    if (!VirtualProtect(target, size, PAGE_EXECUTE_READWRITE, &old)) {
        if (why)
            *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    std::memcpy(target, bytes, size);
    DWORD ignored = 0;
    const bool restored = VirtualProtect(target, size, old, &ignored) != 0;
    FlushInstructionCache(GetCurrentProcess(), target, size);
    if (!restored && why)
        *why = QStringLiteral("the patched code was written, but its page protection couldn't be put back");
    return true;
}

bool swapTablePointer(void* volatile* entry, void* expect, void* to, QString* why)
{
    MEMORY_BASIC_INFORMATION page;
    if (!VirtualQuery(const_cast<void**>(entry), &page, sizeof page)) {
        if (why)
            *why = QStringLiteral("the table's memory can't be asked about");
        return false;
    }
    const bool runs = page.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
    DWORD old = 0;
    if (!VirtualProtect(const_cast<void**>(entry), sizeof(void*), runs ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE, &old)) {
        if (why)
            *why = QStringLiteral("the table couldn't be made writable");
        return false;
    }
    const bool done = InterlockedCompareExchangePointer(entry, to, expect) == expect;
    DWORD ignored = 0;
    const bool restored = VirtualProtect(const_cast<void**>(entry), sizeof(void*), old, &ignored) != 0;
    if (!done && why)
        *why = QStringLiteral("the table entry changed just now");
    else if (!restored && why)
        *why = QStringLiteral("the entry is changed, but its page stayed writable");
    return done;
}

void* allocNearMemory(uintptr_t target, size_t size)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    const uintptr_t lo = target > kReach ? target - kReach : gran;
    const uintptr_t hi = target + kReach;
    for (uintptr_t a = (lo + gran - 1) & ~(gran - 1); a < hi; a += gran) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi) == 0)
            break;
        if (mbi.State != MEM_FREE) {
            const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (next > a)
                a = ((next + gran - 1) & ~(gran - 1)) - gran;
            continue;
        }
        void* p = VirtualAlloc(reinterpret_cast<void*>(a), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p)
            return p;
    }
    return nullptr;
}

bool makeExecutable(void* addr, size_t size)
{
    DWORD old = 0;
    if (!VirtualProtect(addr, size, PAGE_EXECUTE_READ, &old))
        return false;
    return FlushInstructionCache(GetCurrentProcess(), addr, size) != 0;
}

void freeMemory(void* addr, size_t /*size*/)
{
    if (addr)
        VirtualFree(addr, 0, MEM_RELEASE);
}

} // namespace os

#endif // _WIN32
