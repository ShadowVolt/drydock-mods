// SPDX-License-Identifier: MIT
#include "crashnote.h"

#include <QFile>

#include <atomic>
#include <cstring>
#include <utility>
#ifdef _WIN32
#include <windows.h>
#else
#include "os/os.h"
#include <csignal>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>
#endif

namespace mods {

namespace {

constexpr int kIdBytes = 48; // an id has 40 letters at the most
constexpr int kFiles = 4;    // clients at the same time that are noted
constexpr int kLibraries = 256;

struct Page // the file
{
    char head[8];
    char running[kIdBytes];
    char crashed[kIdBytes];
    quint32 thread; // that called the mod in `running`
};
const char kHead[8] = {'O', 'S', 'M', 'N', 'O', 'T', 'E', '1'};

struct Library
{
    quintptr base;
    quint32 size;
    char id[kIdBytes];
};

// What the handler needs. It makes no memory and takes no lock: the program may be in any state.
std::atomic<Page*> g_page{nullptr};
Library g_libraries[kLibraries];
std::atomic<int> g_count{0};
std::atomic<bool> g_isIn{false};
#ifdef _WIN32
LPTOP_LEVEL_EXCEPTION_FILTER g_before = nullptr;
#else
struct sigaction g_prevSegv = {};
struct sigaction g_prevBus = {};
struct sigaction g_prevIll = {};
#endif

// The first letter last, so that a name is there whole or not at all.
void put(char (&to)[kIdBytes], const char* id)
{
    volatile char* const out = to;
    out[0] = 0;
    int n = 0;
    while (n < kIdBytes - 1 && id[n])
        n++;
    out[n] = 0;
    for (int i = n - 1; i >= 0; --i)
        out[i] = id[i];
}

const Library* holding(quintptr at)
{
    const int count = g_count.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i)
        if (at >= g_libraries[i].base && at - g_libraries[i].base < g_libraries[i].size)
            return &g_libraries[i];
    return nullptr;
}

#ifdef _WIN32
// Goes back over the calls from where the fault was.
const Library* onStack(const CONTEXT& fault)
{
    CONTEXT c = fault;
    const auto* thread = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const auto low = reinterpret_cast<quintptr>(thread->StackLimit), high = reinterpret_cast<quintptr>(thread->StackBase);
    for (int i = 0; i < 200; ++i) {
        if (const Library* l = holding(c.Rip))
            return l;
        if (c.Rsp < low || c.Rsp + sizeof(DWORD64) > high || c.Rsp % sizeof(DWORD64))
            return nullptr;
        DWORD64 base = 0;
        const DWORD64 before = c.Rsp;
        if (const PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) {
            void* data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, nullptr);
        } else { // a function that has no frame, or a call to nowhere: the way back is on top
            c.Rip = *reinterpret_cast<const DWORD64*>(c.Rsp);
            c.Rsp += sizeof(DWORD64);
        }
        if (!c.Rip || c.Rsp <= before)
            return nullptr;
    }
    return nullptr;
}

LONG WINAPI lastHandler(EXCEPTION_POINTERS* e)
{
    Page* const page = g_page.load();
    if (page && !g_isIn.exchange(true)) { // a fault in here comes back here, and goes on to the client's
        const Library* l = holding(reinterpret_cast<quintptr>(e->ExceptionRecord->ExceptionAddress));
        if (!l)
            l = onStack(*e->ContextRecord);
        if (l)
            put(page->crashed, l->id);
        else if (page->thread != GetCurrentThreadId())
            put(page->running, ""); // a mod was at work on another thread, by chance
        g_isIn = false;
    }
    return g_before ? g_before(e) : EXCEPTION_CONTINUE_SEARCH;
}
#else
void linuxFaultHandler(int sig, siginfo_t* info, void* ctx)
{
    Page* const page = g_page.load();
    if (!os::isInGuardedCall() && page && !g_isIn.exchange(true)) {
        const quintptr faultIp = ctx ? static_cast<quintptr>(static_cast<ucontext_t*>(ctx)->uc_mcontext.gregs[REG_RIP]) : 0;
        const quintptr faultAddr = info ? reinterpret_cast<quintptr>(info->si_addr) : 0;
        const Library* l = holding(faultIp);
        if (!l && faultAddr)
            l = holding(faultAddr);
        if (l)
            put(page->crashed, l->id);
        else if (page->thread != os::currentThreadId())
            put(page->running, "");
        g_isIn = false;
    }
    const struct sigaction* prev = sig == SIGSEGV ? &g_prevSegv : (sig == SIGBUS ? &g_prevBus : &g_prevIll);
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
#endif

QString idIn(const char (&from)[kIdBytes])
{
    return QString::fromLatin1(from, int(qstrnlen(from, kIdBytes)));
}

} // namespace

struct CrashNote::Mapped
{
#ifdef _WIN32
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE map = nullptr;
    Page* page = nullptr;

    // Alone: another client that has it makes this fail.
    bool open(const QString& path)
    {
        file = CreateFileW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(path).utf16()), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return false;
        map = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, sizeof(Page), nullptr);
        page = map ? static_cast<Page*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Page))) : nullptr;
        if (!page)
            return false;
        if (std::memcmp(page->head, kHead, sizeof kHead) != 0) {
            std::memset(page, 0, sizeof *page);
            std::memcpy(page->head, kHead, sizeof kHead);
        }
        return true;
    }

    ~Mapped()
    {
        if (page)
            UnmapViewOfFile(page);
        if (map)
            CloseHandle(map);
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
    }
#else
    int fd = -1;
    Page* page = nullptr;

    bool open(const QString& path)
    {
        const QByteArray p = QFile::encodeName(path);
        fd = ::open(p.constData(), O_RDWR | O_CREAT, 0600);
        if (fd < 0)
            return false;
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd);
            fd = -1;
            return false;
        }
        if (::ftruncate(fd, off_t(sizeof(Page))) != 0) {
            ::close(fd);
            fd = -1;
            return false;
        }
        void* m = ::mmap(nullptr, sizeof(Page), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) {
            ::close(fd);
            fd = -1;
            return false;
        }
        page = static_cast<Page*>(m);
        if (std::memcmp(page->head, kHead, sizeof kHead) != 0) {
            std::memset(page, 0, sizeof *page);
            std::memcpy(page->head, kHead, sizeof kHead);
        }
        return true;
    }

    ~Mapped()
    {
        if (page)
            ::munmap(page, sizeof(Page));
        if (fd >= 0)
            ::close(fd);
    }
#endif
};

CrashNote::CrashNote(const QDir& hookFolder)
{
    for (int i = 1; i <= kFiles; ++i) {
        const QString path = hookFolder.filePath(i == 1 ? QStringLiteral("running.bin") : QStringLiteral("running%1.bin").arg(i));
        if (m_mapped && !QFile::exists(path))
            continue;
        auto one = std::make_unique<Mapped>();
        if (!one->open(path))
            continue;
        const QString crashed = idIn(one->page->crashed), running = idIn(one->page->running);
        const QString last = crashed.isEmpty() ? running : crashed;
        if (!last.isEmpty() && !m_last.contains(last))
            m_last << last;
        put(one->page->crashed, "");
        put(one->page->running, "");
        if (!m_mapped)
            m_mapped = std::move(one);
    }
}

CrashNote::~CrashNote()
{
    Page* mine = m_mapped ? m_mapped->page : nullptr;
    if (mine)
        g_page.compare_exchange_strong(mine, nullptr);
}

bool CrashNote::isKept() const
{
    return m_mapped != nullptr;
}

QStringList CrashNote::takeLast()
{
    return std::exchange(m_last, QStringList());
}

void CrashNote::loaded(const QString& mod, quintptr base, quint32 size)
{
    const int n = g_count.load();
    if (n >= kLibraries)
        return;
    g_libraries[n].base = base;
    g_libraries[n].size = size;
    put(g_libraries[n].id, mod.toLatin1().constData());
    g_count.store(n + 1, std::memory_order_release);
}

void CrashNote::installHandler()
{
    if (!m_mapped)
        return;
    g_page = m_mapped->page;
#ifdef _WIN32
    static const bool isIn = [] {
        g_before = SetUnhandledExceptionFilter(lastHandler);
        return true;
    }();
    (void)isIn;
#else
    static const bool isIn = [] {
        // Install an alternate signal stack so stack overflows can still be recorded.
        static unsigned char altMem[65536];
        stack_t ss = {};
        ss.ss_sp = altMem;
        ss.ss_size = sizeof(altMem);
        ss.ss_flags = 0;
        sigaltstack(&ss, nullptr);

        struct sigaction sa = {};
        sa.sa_sigaction = linuxFaultHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
        sigaction(SIGSEGV, &sa, &g_prevSegv);
        sigaction(SIGBUS, &sa, &g_prevBus);
        sigaction(SIGILL, &sa, &g_prevIll);
        return true;
    }();
    (void)isIn;
#endif
}

CrashNote::Running::Running(CrashNote& note, const QString& mod) : m_note(note)
{
    if (!note.m_mapped)
        return;
    Page* const page = note.m_mapped->page;
    std::memcpy(m_before, page->running, sizeof m_before);
    m_threadBefore = page->thread;
#ifdef _WIN32
    page->thread = GetCurrentThreadId();
#else
    page->thread = os::currentThreadId();
#endif
    put(page->running, mod.toLatin1().constData());
}

CrashNote::Running::~Running()
{
    if (!m_note.m_mapped)
        return;
    Page* const page = m_note.m_mapped->page;
    page->thread = m_threadBefore;
    put(page->running, m_before);
}

} // namespace mods
