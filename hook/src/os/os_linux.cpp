// SPDX-License-Identifier: MIT
#include "os.h"

#if defined(__linux__)

#include "elf_detour.h"
#include "elf_symbols.h"

#include <QCryptographicHash>
#include <QFile>

#include <csetjmp>
#include <csignal>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <pthread.h>
#include <string>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace os {

namespace {

thread_local sigjmp_buf g_jumpBuf;
thread_local volatile sig_atomic_t g_guardActive = 0;
thread_local volatile sig_atomic_t g_faultSig = 0;

struct sigaction g_prevSegv = {};
struct sigaction g_prevBus = {};
struct sigaction g_prevIll = {};
struct sigaction g_prevFpe = {};

void faultHandler(int sig, siginfo_t* info, void* ctx)
{
    if (g_guardActive) {
        g_faultSig = sig;
        siglongjmp(g_jumpBuf, sig);
    }
    const struct sigaction* prev = nullptr;
    if (sig == SIGSEGV) prev = &g_prevSegv;
    else if (sig == SIGBUS) prev = &g_prevBus;
    else if (sig == SIGILL) prev = &g_prevIll;
    else if (sig == SIGFPE) prev = &g_prevFpe;
    if (prev && (prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction) {
        prev->sa_sigaction(sig, info, ctx);
        return;
    }
    if (prev && prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
        prev->sa_handler(sig);
        return;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void installSignalHandlers()
{
    static const bool installed = [] {
        struct sigaction sa = {};
        sa.sa_sigaction = faultHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigaction(SIGSEGV, &sa, &g_prevSegv);
        sigaction(SIGBUS, &sa, &g_prevBus);
        sigaction(SIGILL, &sa, &g_prevIll);
        sigaction(SIGFPE, &sa, &g_prevFpe);
        return true;
    }();
    (void)installed;
}

bool setProt(void* addr, size_t len, int prot)
{
    const long pageSize = sysconf(_SC_PAGESIZE);
    const uintptr_t ps = pageSize > 0 ? uintptr_t(pageSize) : 4096u;
    const uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~(ps - 1u);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + len + ps - 1u) & ~(ps - 1u);
    return mprotect(reinterpret_cast<void*>(start), end - start, prot) == 0;
}

// Encode raw r (32 bytes) + s (32 bytes) into DER ECDSA-Sig-Value for OpenSSL.
QByteArray encodeDerSig(const QByteArray& sig64)
{
    auto encInt = [](const uint8_t* p, int len) -> QByteArray {
        while (len > 1 && p[0] == 0) {
            ++p;
            --len;
        }
        QByteArray out;
        out.append(char(0x02));
        const bool pad = (p[0] & 0x80) != 0;
        out.append(char(len + (pad ? 1 : 0)));
        if (pad)
            out.append(char(0));
        out.append(reinterpret_cast<const char*>(p), len);
        return out;
    };
    const QByteArray r = encInt(reinterpret_cast<const uint8_t*>(sig64.constData()), 32);
    const QByteArray s = encInt(reinterpret_cast<const uint8_t*>(sig64.constData()) + 32, 32);
    QByteArray seq;
    seq.append(char(0x30));
    seq.append(char(r.size() + s.size()));
    seq.append(r);
    seq.append(s);
    return seq;
}

// Minimal DER SubjectPublicKeyInfo wrapper for uncompressed P-256 point (0x04 || x || y).
QByteArray encodeP256Spki(const QByteArray& pub64)
{
    static const uint8_t kPrefix[] = {
        0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01,
        0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04,
    };
    QByteArray out(reinterpret_cast<const char*>(kPrefix), sizeof(kPrefix));
    out.append(pub64);
    return out;
}

} // namespace

Module loadModule(const QString& path, bool onlyAlreadyLoaded)
{
    const QByteArray utf8 = path.toUtf8();
    const int flags = onlyAlreadyLoaded ? (RTLD_NOLOAD | RTLD_NOW) : RTLD_NOW;
    return dlopen(utf8.constData(), flags);
}

void* symbol(Module mod, const char* name)
{
    if (!mod || !name)
        return nullptr;
    return dlsym(mod, name);
}

void closeModule(Module mod)
{
    if (mod)
        dlclose(mod);
}

bool runGuarded(GuardedFn fn, void* ctx, QString* faultText)
{
    if (faultText)
        faultText->clear();
    if (!fn)
        return true;
    installSignalHandlers();
    g_faultSig = 0;
    const int sig = sigsetjmp(g_jumpBuf, 1);
    if (sig != 0) {
        g_guardActive = 0;
        if (faultText)
            *faultText = QStringLiteral("signal %1").arg(sig);
        return false;
    }
    g_guardActive = 1;
    fn(ctx);
    g_guardActive = 0;
    return true;
}

bool isInGuardedCall()
{
    return g_guardActive != 0;
}

bool detourInstall(void* target, void* replacement, void** trampoline)
{
    return elf::installDetour(target, replacement, trampoline);
}

bool detourRemove(void* target)
{
    return elf::removeDetour(target);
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
    if (md5Hex)
        *md5Hex = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Md5).toHex());
    return elf::readBuildId(exePath, stampOrBuildId);
}

const char* managedPluginExt()
{
    return ".so";
}

uint32_t currentThreadId()
{
    return static_cast<uint32_t>(syscall(SYS_gettid));
}

bool verifyP256(const QByteArray& publicKey64, const QByteArray& data, const QByteArray& sig64)
{
    if (publicKey64.size() != 64 || sig64.size() != 64)
        return false;
    Module crypto = loadModule(QStringLiteral("libcrypto.so.3"), false);
    if (!crypto)
        crypto = loadModule(QStringLiteral("libcrypto.so.1.1"), false);
    if (!crypto)
        crypto = loadModule(QStringLiteral("libcrypto.so"), false);
    if (!crypto)
        return false;

    using D2iPubkeyFn = void* (*)(void**, const unsigned char**, long);
    using FreePkeyFn = void (*)(void*);
    using MdCtxNewFn = void* (*)();
    using MdCtxFreeFn = void (*)(void*);
    using Sha256Fn = const void* (*)();
    using InitFn = int (*)(void*, void*, const void*, void*, void*);
    using UpdateFn = int (*)(void*, const void*, size_t);
    using FinalFn = int (*)(void*, const unsigned char*, size_t);

    const auto d2iPubkey = reinterpret_cast<D2iPubkeyFn>(symbol(crypto, "d2i_PUBKEY"));
    const auto freePkey = reinterpret_cast<FreePkeyFn>(symbol(crypto, "EVP_PKEY_free"));
    auto mdCtxNew = reinterpret_cast<MdCtxNewFn>(symbol(crypto, "EVP_MD_CTX_new"));
    if (!mdCtxNew)
        mdCtxNew = reinterpret_cast<MdCtxNewFn>(symbol(crypto, "EVP_MD_CTX_create"));
    auto mdCtxFree = reinterpret_cast<MdCtxFreeFn>(symbol(crypto, "EVP_MD_CTX_free"));
    if (!mdCtxFree)
        mdCtxFree = reinterpret_cast<MdCtxFreeFn>(symbol(crypto, "EVP_MD_CTX_destroy"));
    const auto sha256 = reinterpret_cast<Sha256Fn>(symbol(crypto, "EVP_sha256"));
    const auto verifyInit = reinterpret_cast<InitFn>(symbol(crypto, "EVP_DigestVerifyInit"));
    const auto verifyUpdate = reinterpret_cast<UpdateFn>(symbol(crypto, "EVP_DigestVerifyUpdate"));
    const auto verifyFinal = reinterpret_cast<FinalFn>(symbol(crypto, "EVP_DigestVerifyFinal"));

    bool ok = false;
    if (d2iPubkey && freePkey && mdCtxNew && mdCtxFree && sha256 && verifyInit && verifyUpdate && verifyFinal) {
        const QByteArray spki = encodeP256Spki(publicKey64);
        const QByteArray derSig = encodeDerSig(sig64);
        const unsigned char* spkiPtr = reinterpret_cast<const unsigned char*>(spki.constData());
        void* pkey = d2iPubkey(nullptr, &spkiPtr, long(spki.size()));
        if (pkey) {
            void* ctx = mdCtxNew();
            if (ctx) {
                if (verifyInit(ctx, nullptr, sha256(), nullptr, pkey) == 1 &&
                    verifyUpdate(ctx, data.constData(), size_t(data.size())) == 1 &&
                    verifyFinal(ctx, reinterpret_cast<const unsigned char*>(derSig.constData()), size_t(derSig.size())) == 1) {
                    ok = true;
                }
                mdCtxFree(ctx);
            }
            freePkey(pkey);
        }
    }
    closeModule(crypto);
    return ok;
}

bool writeCodeBytes(void* target, const void* bytes, size_t size, QString* why)
{
    if (!setProt(target, size, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        if (why)
            *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    std::memcpy(target, bytes, size);
    const bool restored = setProt(target, size, PROT_READ | PROT_EXEC);
    __builtin___clear_cache(static_cast<char*>(target), static_cast<char*>(target) + size);
    if (!restored && why)
        *why = QStringLiteral("the patched code was written, but its page protection couldn't be put back");
    return true;
}

int readPageProt(uintptr_t addr)
{
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line)) {
        unsigned long long lo = 0, hi = 0;
        char perms[8] = {};
        if (std::sscanf(line.c_str(), "%llx-%llx %7s", &lo, &hi, perms) == 3 && addr >= lo && addr < hi) {
            int prot = 0;
            if (perms[0] == 'r') prot |= PROT_READ;
            if (perms[1] == 'w') prot |= PROT_WRITE;
            if (perms[2] == 'x') prot |= PROT_EXEC;
            return prot;
        }
    }
    return -1;
}

bool swapTablePointer(void* volatile* entry, void* expect, void* to, QString* why)
{
    const int origProt = readPageProt(reinterpret_cast<uintptr_t>(entry));
    const int restoreProt = origProt >= 0 ? origProt : PROT_READ;
    if (!setProt(const_cast<void**>(entry), sizeof(void*), restoreProt | PROT_WRITE)) {
        if (why)
            *why = QStringLiteral("the table couldn't be made writable");
        return false;
    }
    const bool done = __sync_bool_compare_and_swap(entry, expect, to);
    const bool restored = setProt(const_cast<void**>(entry), sizeof(void*), restoreProt);
    if (!done && why)
        *why = QStringLiteral("the table entry changed just now");
    else if (!restored && why)
        *why = QStringLiteral("the entry is changed, but its page protection couldn't be put back");
    return done;
}

void* allocNearMemory(uintptr_t /*target*/, size_t size)
{
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

bool makeExecutable(void* addr, size_t size)
{
    return setProt(addr, size, PROT_READ | PROT_EXEC);
}

void freeMemory(void* addr, size_t size)
{
    if (addr)
        munmap(addr, size);
}

} // namespace os

#endif // __linux__
