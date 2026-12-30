// SPDX-License-Identifier: MIT
#include "stacksampler.h"

#include <QDir>
#include <QHash>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QThread>

#include <atomic>
#include <cstdint>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#include <psapi.h>

namespace perf {

namespace {

constexpr size_t kCopyMax = 256 * 1024; // most of the stack copied per sample (stacks are rarely deeper than 32 frames of this)

qint64 qpcNow()
{
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}

qint64 qpcFrequency()
{
    LARGE_INTEGER v;
    QueryPerformanceFrequency(&v);
    return v.QuadPart;
}

// The high end of a thread's stack, from its TEB (NT_TIB.StackBase).
bool stackBaseOf(HANDLE thread, quint64* base)
{
    using QueryFn = LONG(NTAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = ntdll ? reinterpret_cast<QueryFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryInformationThread"))) : nullptr;
    if (!query)
        return false;
    struct ThreadBasicInformation
    {
        LONG exitStatus;
        PVOID teb;
        PVOID processId;
        PVOID threadId;
        ULONG_PTR affinity;
        LONG priority;
        LONG basePriority;
    } info{};
    if (query(thread, 0 /* ThreadBasicInformation */, &info, sizeof info, nullptr) < 0 || !info.teb)
        return false;
    NT_TIB tib{};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), info.teb, &tib, sizeof tib, &got) || got != sizeof tib || !tib.StackBase)
        return false;
    *base = reinterpret_cast<quint64>(tib.StackBase);
    return true;
}

} // namespace

bool ModuleHolds::add(void* module)
{
    for (void* m : m_modules) {
        if (m == module) {
            FreeLibrary(static_cast<HMODULE>(module)); // already held: give this extra reference back
            return true;
        }
    }
    if (m_modules.size() >= 1024) {
        FreeLibrary(static_cast<HMODULE>(module));
        return false;
    }
    m_modules.push_back(module);
    return true;
}

void ModuleHolds::release()
{
    for (void* m : m_modules)
        FreeLibrary(static_cast<HMODULE>(m));
    m_modules.clear();
}

namespace {

// Reads the stack only through the copy: any address outside [lo, hi) fails, nothing is dereferenced.
struct StackReader
{
    quint64 lo, hi;
    const unsigned char* data;
    bool read(quint64 a, quint64* v) const
    {
        if (a < lo || a > hi || hi - a < 8)
            return false;
        std::memcpy(v, data + (a - lo), 8);
        return true;
    }
};

// One loaded image, as the walk sees it. All reads are inside [base, base + size) and of committed, readable pages.
struct Image
{
    quint64 base = 0;
    quint32 size = 0;

    bool read(quint64 rva, void* out, size_t n) const
    {
        if (rva > size || n > size - rva)
            return false;
        const void* p = reinterpret_cast<const void*>(base + rva);
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(p, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || mbi.Protect == 0)
            return false;
        if (reinterpret_cast<quint64>(p) + n > reinterpret_cast<quint64>(mbi.BaseAddress) + mbi.RegionSize)
            return false; // spans into another region: don't bother
        std::memcpy(out, p, n);
        return true;
    }
};

// Takes a loader reference on the module that contains `addr` and says whether `addr` is inside one of its
// code sections. The reference is what keeps the image (and its unwind data) mapped until the holds are released.
bool holdCode(quint64 addr, ModuleHolds* holds, Image* img)
{
    HMODULE h = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(addr), &h) || !h)
        return false;
    if (!holds->add(h))
        return false;
    img->base = reinterpret_cast<quint64>(h);
    IMAGE_DOS_HEADER dos;
    img->size = 0x1000; // headers only, to start with
    if (!img->read(0, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew > 0x1000)
        return false;
    IMAGE_NT_HEADERS64 nt;
    if (!img->read(quint32(dos.e_lfanew), &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.FileHeader.NumberOfSections > 96)
        return false;
    img->size = nt.OptionalHeader.SizeOfImage;
    if (addr < img->base || addr - img->base >= img->size)
        return false;
    const quint32 rva = quint32(addr - img->base);
    quint32 at = quint32(dos.e_lfanew) + 4 + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    for (int i = 0; i < nt.FileHeader.NumberOfSections; ++i, at += sizeof(IMAGE_SECTION_HEADER)) {
        IMAGE_SECTION_HEADER sec;
        if (!img->read(at, &sec, sizeof sec))
            return false;
        const quint32 len = qMax(sec.Misc.VirtualSize, sec.SizeOfRawData);
        if (rva >= sec.VirtualAddress && rva - sec.VirtualAddress < len)
            return (sec.Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE)) != 0;
    }
    return false;
}

struct Cpu
{
    quint64 rip = 0;
    quint64 r[16] = {}; // r[4] is rsp
};

// The part of a function's epilogue that is left at `pc` (adjust the stack, pop registers, return), if that
// is what the code there is. Frame 0 only: a later frame is always inside a call.
bool unwindEpilogue(const Image& img, quint32 begin, quint32 end, quint64 pc, Cpu* c, const StackReader& st)
{
    const quint64 rva = pc - img.base;
    if (rva < begin || rva >= end)
        return false;
    unsigned char b[16] = {};
    const size_t n = size_t(qMin<quint64>(sizeof b, end - rva));
    if (!img.read(rva, b, n))
        return false;
    size_t i = 0;
    quint64 rsp = c->r[4];
    if (n >= 4 && b[0] == 0x48 && b[1] == 0x8D && b[2] == 0x65) {            // lea rsp, [rbp + disp8]
        rsp = c->r[5] + quint64(qint64(qint8(b[3])));
        i = 4;
    } else if (n >= 7 && b[0] == 0x48 && b[1] == 0x8D && b[2] == 0xA5) {     // lea rsp, [rbp + disp32]
        qint32 d;
        std::memcpy(&d, b + 3, 4);
        rsp = c->r[5] + quint64(qint64(d));
        i = 7;
    } else if (n >= 4 && b[0] == 0x48 && b[1] == 0x83 && b[2] == 0xC4) {     // add rsp, imm8
        rsp += quint64(qint64(qint8(b[3])));
        i = 4;
    } else if (n >= 7 && b[0] == 0x48 && b[1] == 0x81 && b[2] == 0xC4) {     // add rsp, imm32
        qint32 d;
        std::memcpy(&d, b + 3, 4);
        rsp += quint64(qint64(d));
        i = 7;
    }
    int pops[8];
    int popCount = 0;
    while (i < n && popCount < 8) {
        int rex = 0;
        size_t j = i;
        if (b[j] == 0x41) {
            rex = 8;
            ++j;
        }
        if (j < n && b[j] >= 0x58 && b[j] <= 0x5F) {
            pops[popCount++] = rex + (b[j] - 0x58);
            i = j + 1;
        } else {
            break;
        }
    }
    const bool ret = i < n && (b[i] == 0xC3 || (b[i] == 0xF3 && i + 1 < n && b[i + 1] == 0xC3));
    if (!ret)
        return false;
    Cpu t = *c;
    for (int k = 0; k < popCount; ++k) {
        quint64 v;
        if (!st.read(rsp, &v))
            return false;
        t.r[pops[k]] = v;
        rsp += 8;
    }
    quint64 ra;
    if (!st.read(rsp, &ra))
        return false;
    t.rip = ra;
    t.r[4] = rsp + 8;
    *c = t;
    return true;
}

// Undoes one frame by the unwind codes (Windows x64 unwind info, version 1), reading the stack only through the
// copy. False if anything doesn't fit; `c` is then unusable.
bool unwindByCodes(const Image& img, quint32 begin, quint32 unwindRva, quint64 pc, Cpu* c, const StackReader& st)
{
    quint32 offset = quint32(pc - img.base) - begin; // how far into the function the thread is
    quint64& rsp = c->r[4];
    bool machFrame = false;
    for (int chain = 0; chain < 8; ++chain) {
        unsigned char hdr[4];
        if ((unwindRva & 3) || !img.read(unwindRva, hdr, 4))
            return false;
        const int version = hdr[0] & 7, flags = hdr[0] >> 3, count = hdr[2];
        const unsigned frameReg = hdr[3] & 15;
        const quint64 frameOffset = quint64(hdr[3] >> 4) * 16;
        if (version != 1)
            return false;
        quint16 codes[256] = {};
        if (count && !img.read(unwindRva + 4, codes, size_t(count) * 2))
            return false;
        for (int i = 0; i < count;) {
            const unsigned codeOffset = codes[i] & 0xFF, op = (codes[i] >> 8) & 0xF, info = codes[i] >> 12;
            int width;
            switch (op) {
            case 0: case 2: case 3: case 10: width = 1; break;
            case 1: width = info == 0 ? 2 : 3; break;
            case 4: case 8: width = 2; break;
            case 5: case 9: width = 3; break;
            default: return false; // epilog / spare codes (version 2) and anything unknown
            }
            if (i + width > count)
                return false;
            if (codeOffset <= offset) { // this part of the prologue has run
                quint64 v = 0;
                switch (op) {
                case 0: // push
                    if (info == 4 || !st.read(rsp, &v))
                        return false;
                    c->r[info] = v;
                    rsp += 8;
                    break;
                case 1: { // large alloc
                    const quint64 n = info == 0 ? quint64(codes[i + 1]) * 8 : quint64(codes[i + 1]) | (quint64(codes[i + 2]) << 16);
                    if (n > (quint64(1) << 28))
                        return false;
                    rsp += n;
                    break;
                }
                case 2:
                    rsp += quint64(info) * 8 + 8;
                    break;
                case 3: // frame register: the register must itself point into the copy, which the reads below check
                    if (frameReg == 0 || frameOffset > c->r[frameReg])
                        return false;
                    rsp = c->r[frameReg] - frameOffset;
                    break;
                case 4: case 5: {
                    const quint64 off = op == 4 ? quint64(codes[i + 1]) * 8 : quint64(codes[i + 1]) | (quint64(codes[i + 2]) << 16);
                    if (info == 4 || !st.read(rsp + off, &v))
                        return false;
                    c->r[info] = v;
                    break;
                }
                case 10: { // machine frame (interrupt, exception): rip and rsp come from the frame
                    const quint64 e = info ? 8 : 0;
                    quint64 ip, sp;
                    if (!st.read(rsp + e, &ip) || !st.read(rsp + e + 24, &sp))
                        return false;
                    c->rip = ip;
                    rsp = sp;
                    machFrame = true;
                    break;
                }
                default: // xmm saves: no effect on what we track
                    break;
                }
            }
            i += width;
        }
        if (!(flags & 4)) // UNW_FLAG_CHAININFO
            break;
        // The rest of the prologue belongs to the primary function: all of its codes have run.
        const quint32 at = unwindRva + 4 + ((quint32(count) + 1) & ~1u) * 2;
        quint32 chained[3];
        if (!img.read(at, chained, sizeof chained))
            return false;
        unwindRva = chained[2];
        offset = 0xFFFFFFFFu;
    }
    if (!machFrame) {
        quint64 ra;
        if (!st.read(rsp, &ra))
            return false;
        c->rip = ra;
        rsp += 8;
    }
    return true;
}

} // namespace

void unwindStack(const Regs& regs, const StackCopy& sc, Sample* out, ModuleHolds* holds)
{
    out->depth = 0;
    out->truncated = 1;
    std::memset(out->ip, 0, sizeof out->ip);
    std::memset(out->start, 0, sizeof out->start);
    if (!sc.data || sc.base + sc.size < sc.base)
        return;
    const StackReader st{sc.base, sc.base + sc.size, sc.data};
    Cpu c;
    c.rip = regs.rip;
    std::memcpy(c.r, regs.r, sizeof c.r);

    int d = 0;
    bool ended = false;
    while (d < kMaxDepth) {
        const quint64 ip = c.rip;
        if (ip == 0) {
            ended = true;
            break;
        }
        if (c.r[4] < st.lo || c.r[4] > st.hi || st.hi - c.r[4] < 8)
            break; // the copy ran out
        // A return address can be one past the end of the function that made the call (a call to a function
        // that never returns), so frames after the first are looked up and unwound at ip - 1.
        const quint64 pc = d == 0 ? ip : ip - 1;
        Image img;
        const bool inCode = holdCode(pc, holds, &img);
        if (!inCode && d > 0)
            break; // not a return address into any module's code
        out->ip[d++] = ip;

        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fn = inCode ? RtlLookupFunctionEntry(pc, &imageBase, nullptr) : nullptr;
        if (!fn || imageBase != img.base) {
            if (d != 1) {
                ended = fn == nullptr;
                break;
            }
            // Executing where there is no unwind data (generated code, a driver stub): perhaps a leaf function,
            // so the return address is on top of the stack. Only taken if it points into some module's code.
            quint64 ra;
            Image other;
            if (!st.read(c.r[4], &ra) || !holdCode(ra - 1, holds, &other))
                break;
            c.rip = ra;
            c.r[4] += 8;
            continue;
        }
        quint32 begin = fn->BeginAddress, end = fn->EndAddress;
        if (begin >= end || end > img.size || fn->UnwindData >= img.size)
            break;
        out->start[d - 1] = imageBase + begin;
        const quint64 before = c.r[4];
        Cpu next = c;
        bool ok = d == 1 && unwindEpilogue(img, begin, end, pc, &next, st);
        if (!ok) {
            next = c;
            ok = unwindByCodes(img, begin, fn->UnwindData, pc, &next, st);
        }
        if (!ok || next.r[4] <= before)
            break; // can't be undone from the copy, or no progress: stop rather than guess
        c = next;
    }
    out->depth = quint8(d);
    out->truncated = ended ? 0 : 1;
}

class LongFrameSampler::Impl : public QThread
{
public:
    Impl(const SamplerConfig& c, std::shared_ptr<volatile long> episodeCount) : cfg(c), episodes(std::move(episodeCount)) {}

    ~Impl() override
    {
        if (target)
            CloseHandle(target);
        if (stopEvent)
            CloseHandle(stopEvent);
        if (snap)
            VirtualFree(snap, 0, MEM_RELEASE);
        delete[] samples;
    }

    bool setup(QString* why)
    {
        freq = qpcFrequency();
        cfg.thresholdMs = qBound(10, cfg.thresholdMs, 10000);
        cfg.intervalMs = qBound(1, cfg.intervalMs, 100);
        cfg.maxSamples = qBound(100, cfg.maxSamples, 100000);
        cfg.maxFrameMs = qBound(1000, cfg.maxFrameMs, 60000);
        cfg.maxLogBytes = qMax<qint64>(cfg.maxLogBytes, 1024);
        if (!cfg.exeSymbols || cfg.exeBase == 0 || cfg.threadId == 0) {
            *why = QStringLiteral("no client symbols or no thread to watch");
            return false;
        }
        target = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, cfg.threadId);
        if (!target) {
            *why = QStringLiteral("can't open the render thread (error %1)").arg(GetLastError());
            return false;
        }
        if (!stackBaseOf(target, &stackBase)) {
            *why = QStringLiteral("can't read the render thread's stack limits");
            return false;
        }
        stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stopEvent) {
            *why = QStringLiteral("can't create an event");
            return false;
        }
        // Everything the capture touches is allocated and touched now, so it never page-faults or allocates
        // while the render thread is held.
        samples = new Sample[size_t(cfg.maxSamples)];
        std::memset(samples, 0, sizeof(Sample) * size_t(cfg.maxSamples));
        snap = static_cast<unsigned char*>(VirtualAlloc(nullptr, kCopyMax, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!snap) {
            *why = QStringLiteral("can't allocate the stack copy");
            return false;
        }
        std::memset(snap, 0, kCopyMax);
        std::memset(&ctx, 0, sizeof ctx);

        if (!QDir().mkpath(cfg.dir)) {
            *why = QStringLiteral("can't create %1").arg(cfg.dir);
            return false;
        }
        sessionStart = QDateTime::currentDateTimeUtc();
        const QString stem = QStringLiteral("longframes-") + sessionStart.toString(QStringLiteral("yyyyMMdd-HHmmss"));
        logFile = QDir(cfg.dir).filePath(stem + QStringLiteral(".txt"));
        summaryFile = QDir(cfg.dir).filePath(stem + QStringLiteral("-worst.txt"));
        if (!append(QStringLiteral("%1 long-frame sampler on: %2; a frame that runs longer than %3 ms is sampled\r\n\r\n")
                        .arg(utcStamp(sessionStart), cfg.header).arg(cfg.thresholdMs))) {
            *why = QStringLiteral("can't write %1").arg(logFile);
            return false;
        }
        return true;
    }

    void noteFrame()
    {
        const qint64 now = qpcNow();
        const qint64 before = lastSwap.load(std::memory_order_relaxed);
        // How long the view sat since its previous swap. Written before the stamp, so whoever sees the new stamp sees it.
        gapBefore.store(before == 0 ? INT64_MAX : now - before, std::memory_order_relaxed);
        lastSwap.store(now, std::memory_order_release);
    }
    void requestStop()
    {
        stopping.store(true, std::memory_order_release);
        if (stopEvent)
            SetEvent(stopEvent);
    }
    // After a stop() that timed out: from here on the thread uses nothing of the caller's (the log callback, the
    // client's symbols). Waits for a call that is in progress.
    void detach()
    {
        QMutexLocker lock(&shareMutex);
        detached = true;
    }
    bool isFailed() const { return failed.load(std::memory_order_acquire); }
    QString failureText() const
    {
        QMutexLocker lock(&shareMutex);
        return failureWhy;
    }

    SamplerConfig cfg;
    HANDLE target = nullptr;
    HANDLE stopEvent = nullptr;
    quint64 stackBase = 0;
    qint64 freq = 1;
    Sample* samples = nullptr;
    unsigned char* snap = nullptr;
    alignas(16) CONTEXT ctx;
    QString logFile, summaryFile;
    QDateTime sessionStart;
    WorstFrames worst{10};
    int frameNumber = 0;
    std::atomic<qint64> lastSwap{0};
    std::atomic<qint64> gapBefore{INT64_MAX};
    std::atomic<bool> active{false};
    std::atomic<bool> stopping{false};
    std::atomic<bool> failed{false};
    std::shared_ptr<volatile long> episodes; // frames written; shared with LongFrameSampler, which outlives a detached thread
    mutable QMutex shareMutex;               // guards the caller's callback and symbols against detach(), and failureWhy
    bool detached = false;
    QString failureWhy;

    // Output bookkeeping (sampler thread only).
    qint64 logBytes = 0;
    bool capReached = false;
    bool summaryDirty = false;
    qint64 lastSummaryTicks = 0;
    qint64 lastIdleNoteTicks = 0;
    int idleSinceNote = 0;

protected:
    void run() override
    {
        // Normal priority, except around the few microseconds a sample holds the render thread (capture()).
        qint64 handled = 0; // a frame stamp whose long frame was already sampled up to the cap
        qint64 busyEnd = 0;          // the swap that ended the last busy long frame that was recorded
        bool busyCapped = false;     // the last recorded busy long frame hit a cap, so its end swap isn't known
        qint64 busyCappedStart = 0;
        const qint64 idleGapTicks = qint64(cfg.viewIdleMs) * freq / 1000;
        while (!stopping.load(std::memory_order_acquire) && !failed.load(std::memory_order_acquire)) {
            const qint64 stamp = lastSwap.load(std::memory_order_acquire);
            if (stamp == 0 || stamp == handled || !active.load(std::memory_order_acquire)) {
                flushSummary(false);
                waitStop(100); // not drawing, or nothing new: nothing to do
                continue;
            }
            // A swap that came after the view sat idle (or the first swap) opens a pause, not a frame: a view that
            // redraws on demand would otherwise turn every pause into a long frame.
            // Not when the gap was itself a busy frame just recorded: a freeze that arrives in parts has long
            // gaps between its swaps, and every part is wanted.
            const bool afterBusy = (busyEnd != 0 && stamp == busyEnd) || (busyCapped && stamp != busyCappedStart);
            if (gapBefore.load(std::memory_order_relaxed) > idleGapTicks && !afterBusy) {
                handled = stamp;
                continue;
            }
            const qint64 elapsedMs = (qpcNow() - stamp) * 1000 / freq;
            if (elapsedMs < cfg.thresholdMs) {
                waitStop(int(cfg.thresholdMs - elapsedMs)); // sleep until this frame would turn long
                continue;
            }
            bool busy = false;
            qint64 endSwap = 0;
            const bool ended = sampleFrame(stamp, &busy, &endSwap);
            if (!ended)
                handled = stamp;
            busyEnd = busy && ended ? endSwap : 0;
            busyCapped = busy && !ended;
            busyCappedStart = stamp;
        }
        flushSummary(true);
    }

private:
    bool waitStop(int ms) { return WaitForSingleObject(stopEvent, DWORD(qMax(1, ms))) == WAIT_OBJECT_0; }

    bool append(const QString& text)
    {
        QFile f(logFile);
        if (!f.open(QIODevice::Append))
            return false;
        const QByteArray bytes = text.toUtf8();
        if (f.write(bytes) < 0)
            return false;
        logBytes += bytes.size();
        return true;
    }

    // hook.log, unless the owner has let go of this sampler (see detach()).
    void say(const QString& line)
    {
        QMutexLocker lock(&shareMutex);
        if (!detached && cfg.log)
            cfg.log(line);
    }

    void fail(const QString& why)
    {
        {
            QMutexLocker lock(&shareMutex);
            failureWhy = why;
        }
        failed.store(true, std::memory_order_release);
        append(QStringLiteral("%1 long-frame sampler turned itself off: %2\r\n").arg(utcStamp(QDateTime::currentDateTimeUtc()), why));
        say(QStringLiteral("longFrameSampler: turned itself off: %1").arg(why));
    }

    // One block, unless the session's size cap is reached: then one line says so, once, and later blocks are
    // dropped (the frames are still counted and the worst-frames file is still kept).
    bool appendBlock(const QString& text)
    {
        if (capReached)
            return true;
        if (logBytes + text.toUtf8().size() > cfg.maxLogBytes) {
            capReached = true;
            const qint64 mb = cfg.maxLogBytes / (1024 * 1024);
            const QString size = mb > 0 ? QStringLiteral("%1 MB").arg(mb) : QStringLiteral("%1 bytes").arg(cfg.maxLogBytes);
            say(QStringLiteral("longFrameSampler: the log reached its size cap (%1); it writes no more blocks this session").arg(size));
            return append(QStringLiteral("%1 log size cap reached (%2): no more long-frame blocks are written to this file. "
                                         "Long frames are still counted and the worst-frames file is still kept\r\n")
                              .arg(utcStamp(QDateTime::currentDateTimeUtc()), size));
        }
        return append(text);
    }

    // The worst-frames file is rewritten at most every few seconds, and once more when the thread ends.
    void flushSummary(bool force)
    {
        if (!summaryDirty)
            return;
        const qint64 now = qpcNow();
        if (!force && lastSummaryTicks != 0 && (now - lastSummaryTicks) * 1000 / freq < cfg.summaryEveryMs)
            return;
        QSaveFile summary(summaryFile);
        if (summary.open(QIODevice::WriteOnly)) {
            summary.write(worst.text(sessionStart).toUtf8());
            summary.commit();
        }
        lastSummaryTicks = now;
        summaryDirty = false;
    }

    // Milliseconds of CPU the sampled thread has used so far, or -1.
    double threadCpuMs() const
    {
        FILETIME created, exited, kernel, user;
        if (!GetThreadTimes(target, &created, &exited, &kernel, &user))
            return -1;
        auto ticks = [](const FILETIME& f) { return double((quint64(f.dwHighDateTime) << 32) | f.dwLowDateTime); };
        return (ticks(kernel) + ticks(user)) / 10000.0;
    }

    enum class Capture { Ok, Skipped, Fatal };

    // One sample. Between SuspendThread and ResumeThread only system calls on memory allocated in setup() run:
    // no new/delete, no Qt, no logging, no locks of ours. Whatever lock the render thread holds when it stops
    // (heap, loader, GL driver) is therefore never one this thread wants before it resumes it.
    Capture capture(quint64* rsp0, size_t* copied, int* holdUs, const char** fatal)
    {
        *copied = 0;
        // High priority only for the hold, so a stopped render thread doesn't wait for this one to get a core.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        const qint64 t0 = qpcNow();
        if (SuspendThread(target) == DWORD(-1)) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
            *fatal = "SuspendThread failed";
            return Capture::Fatal;
        }
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        const BOOL gotContext = GetThreadContext(target, &ctx);
        // Time box: if getting the registers was slow, don't also copy the stack; just let the thread go.
        const bool slow = (qpcNow() - t0) * 1000000 / freq > cfg.slowHoldUs;
        if (gotContext && !slow) {
            const quint64 rsp = ctx.Rsp;
            if (rsp >= 0x10000 && rsp < stackBase && stackBase - rsp <= (quint64(64) << 20)) {
                const size_t want = size_t(qMin<quint64>(stackBase - rsp, kCopyMax));
                SIZE_T got = 0;
                // Fails with an error code, not an exception, if the pages aren't there.
                ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(rsp), snap, want, &got);
                *copied = got;
            }
        }
        bool resumed = false;
        for (int i = 0; i < 20 && !resumed; ++i)
            resumed = ResumeThread(target) != DWORD(-1);
        *holdUs = int((qpcNow() - t0) * 1000000 / freq);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        if (!resumed) {
            *fatal = "ResumeThread failed; the client's render thread may stay stopped";
            return Capture::Fatal;
        }
        *rsp0 = ctx.Rsp;
        if (!gotContext) {
            *fatal = "GetThreadContext failed";
            return Capture::Skipped;
        }
        return *copied >= 64 && !slow ? Capture::Ok : Capture::Skipped;
    }

    // The render thread is running again while this happens: the walk only reads the copy (unwindStack).
    void unwind(Sample* out, quint64 rsp0, size_t copied, ModuleHolds* holds)
    {
        Regs r;
        r.rip = ctx.Rip;
        const DWORD64 v[16] = {ctx.Rax, ctx.Rcx, ctx.Rdx, ctx.Rbx, ctx.Rsp, ctx.Rbp, ctx.Rsi, ctx.Rdi,
                               ctx.R8, ctx.R9, ctx.R10, ctx.R11, ctx.R12, ctx.R13, ctx.R14, ctx.R15};
        for (int i = 0; i < 16; ++i)
            r.r[i] = v[i];
        StackCopy sc;
        sc.base = rsp0;
        sc.data = snap;
        sc.size = copied;
        unwindStack(r, sc, out, holds);
    }

    // Names addresses. `starts` maps a looked-up address to its function's start, taken during the walk while
    // the module was held; the modules are held until the caller is done with the resolver.
    AddressResolver makeResolver(const QHash<quint64, quint64>* starts) const
    {
        AddressResolver r;
        r.setExe(cfg.exeBase, cfg.exeSymbols);
        QVector<AddressResolver::Module> mods;
        HMODULE handles[1024];
        DWORD needed = 0;
        if (EnumProcessModules(GetCurrentProcess(), handles, sizeof handles, &needed)) {
            const int n = int(qMin<DWORD>(needed / sizeof(HMODULE), 1024));
            for (int i = 0; i < n; ++i) {
                MODULEINFO mi{};
                wchar_t path[MAX_PATH] = {};
                if (!GetModuleInformation(GetCurrentProcess(), handles[i], &mi, sizeof mi))
                    continue;
                const DWORD len = GetModuleFileNameW(handles[i], path, MAX_PATH);
                QString full = QString::fromWCharArray(path, int(len));
                AddressResolver::Module m;
                m.base = reinterpret_cast<quint64>(mi.lpBaseOfDll);
                m.size = mi.SizeOfImage;
                m.name = full.mid(full.lastIndexOf(QLatin1Char('\\')) + 1);
                mods.push_back(m);
            }
        }
        r.setModules(mods);
        r.setFuncStart([starts](quint64 addr) -> quint64 { return starts->value(addr, 0); });
        return r;
    }

    // Samples the frame that began at swap `s0` until it ends, caps out or the sampler stops.
    // Returns true if the frame ended (a new swap came), false if sampling stopped at a cap.
    bool sampleFrame(qint64 s0, bool* busy, qint64* endSwap)
    {
        *busy = false;
        *endSwap = 0;
        timeBeginPeriod(1);
        ModuleHolds holds; // every module a walk touched stays loaded until the names are written
        const qint64 begin = qpcNow();
        const double cpuBegin = threadCpuMs();
        const QDateTime wallBegin = QDateTime::currentDateTimeUtc();
        int n = 0, skipped = 0, maxHold = 0, slowHolds = 0, failStreak = 0;
        bool ended = false, capped = false;
        qint64 endStamp = 0;
        while (!stopping.load(std::memory_order_acquire)) {
            const qint64 now = lastSwap.load(std::memory_order_acquire);
            if (now != s0) {
                ended = true;
                endStamp = now;
                break;
            }
            if (n >= cfg.maxSamples || (qpcNow() - s0) * 1000 / freq >= cfg.maxFrameMs ||
                !active.load(std::memory_order_acquire)) {
                capped = true;
                break;
            }
            quint64 rsp0 = 0;
            size_t copied = 0;
            int holdUs = 0;
            const char* why = nullptr;
            const Capture r = capture(&rsp0, &copied, &holdUs, &why);
            // The render thread is running again from here on.
            if (r == Capture::Fatal && !why) why = "capture failed";
            if (r == Capture::Fatal) {
                fail(QString::fromLatin1(why));
                timeEndPeriod(1);
                return false;
            }
            maxHold = qMax(maxHold, holdUs);
            // A hold that lands in a kernel call (win32u, a driver) can legitimately take a while: drop the
            // sample and leave the thread alone for a bit. Only a hold far past that is treated as a fault.
            if (holdUs > cfg.abnormalHoldUs) {
                fail(QStringLiteral("the render thread was held for %1 us, more than the %2 us limit")
                         .arg(holdUs).arg(cfg.abnormalHoldUs));
                timeEndPeriod(1);
                return false;
            }
            if (holdUs > cfg.slowHoldUs) {
                ++slowHolds;
                ++skipped;
                waitStop(cfg.slowBackoffMs);
                continue;
            }
            if (r == Capture::Ok) {
                failStreak = 0;
                unwind(&samples[n], rsp0, copied, &holds);
                if (samples[n].depth > 0)
                    ++n;
                else
                    ++skipped;
            } else {
                ++skipped;
                if (why && ++failStreak >= 5) { // GetThreadContext keeps failing
                    fail(QString::fromLatin1(why) + QStringLiteral(" five times in a row"));
                    timeEndPeriod(1);
                    return false;
                }
            }
            waitStop(cfg.intervalMs);
        }
        timeEndPeriod(1);
        if (stopping.load(std::memory_order_acquire))
            return true;

        const qint64 nowTicks = qpcNow();
        const QDateTime wallNow = QDateTime::currentDateTimeUtc();
        const qint64 endTicks = ended ? endStamp : nowTicks;
        *endSwap = ended ? endStamp : 0;
        FrameInfo info;
        info.number = frameNumber + 1;
        info.thresholdMs = cfg.thresholdMs;
        info.skipped = skipped;
        info.maxSuspendUs = maxHold;
        info.slowHolds = slowHolds;
        info.capped = capped;
        info.frameMs = double(endTicks - s0) * 1000.0 / double(freq);
        info.start = wallBegin.addMSecs(-qint64((begin - s0) * 1000 / freq));
        info.end = wallNow.addMSecs(-qint64((nowTicks - endTicks) * 1000 / freq));

        if (cfg.testDelayAfterFrameMs > 0)
            ::Sleep(DWORD(cfg.testDelayAfterFrameMs)); // tests only: a thread that is slow to finish

        // A frame during which the thread hardly ran is a wait (an idle view, a view that redraws on demand, a
        // block on the GPU): there is no hot code to find, so it is noted in one line and not profiled.
        const double sampledMs = double(nowTicks - begin) * 1000.0 / double(freq);
        const double cpuMs = threadCpuMs() - cpuBegin;
        if (cpuBegin >= 0 && sampledMs >= 150 && cpuMs * 100.0 < sampledMs * cfg.idleCpuPercent) {
            noteIdleFrame(info.frameMs, cpuMs, sampledMs);
            return ended;
        }
        ++frameNumber;

        Profile profile;
        {
            QMutexLocker lock(&shareMutex); // uses the client's symbols: not after detach()
            if (detached)
                return ended;
            QHash<quint64, quint64> starts;
            for (int i = 0; i < n; ++i)
                for (int k = 0; k < samples[i].depth; ++k)
                    if (samples[i].start[k])
                        starts.insert(k == 0 ? samples[i].ip[0] : samples[i].ip[k] - 1, samples[i].start[k]);
            const AddressResolver resolver = makeResolver(&starts);
            profile = aggregate(samples, n, [&](quint64 ip, bool caller) { return resolver.name(ip, caller); });
        }
        holds.release(); // the names are written

        if (!appendBlock(formatBlock(info, profile))) {
            fail(QStringLiteral("can't write %1").arg(logFile));
            return false;
        }
        worst.add(info, profile);
        summaryDirty = true;
        flushSummary(false);
        InterlockedIncrement(episodes.get());
        *busy = true;
        return ended;
    }

    // At most one line every few seconds; the frames in between are counted into the next line.
    void noteIdleFrame(double frameMs, double cpuMs, double sampledMs)
    {
        ++idleSinceNote;
        const qint64 now = qpcNow();
        if (lastIdleNoteTicks != 0 && (now - lastIdleNoteTicks) * 1000 / freq < 5000)
            return;
        lastIdleNoteTicks = now;
        QString more;
        if (idleSinceNote > 1)
            more = QStringLiteral(" (and %1 earlier ones since the last note)").arg(idleSinceNote - 1);
        idleSinceNote = 0;
        append(QStringLiteral("%1 long frame of %2 ms not profiled%3: the render thread used %4 ms of CPU in the %5 ms it was sampled, "
                              "so it was mostly waiting (an idle view, or one that redraws on demand)\r\n")
                   .arg(utcStamp(QDateTime::currentDateTimeUtc())).arg(frameMs, 0, 'f', 0).arg(more)
                   .arg(cpuMs, 0, 'f', 0).arg(sampledMs, 0, 'f', 0));
    }
};

LongFrameSampler::LongFrameSampler() : m_episodes(std::make_shared<volatile long>(0)) {}

LongFrameSampler::~LongFrameSampler()
{
    stop();
}

bool LongFrameSampler::start(const SamplerConfig& config, QString* why)
{
    if (m_impl) {
        *why = QStringLiteral("already started");
        return false;
    }
    auto impl = std::make_unique<Impl>(config, m_episodes);
    if (!impl->setup(why))
        return false;
    m_impl = std::move(impl);
    m_impl->start();
    return true;
}

void LongFrameSampler::stop()
{
    if (!m_impl)
        return;
    m_impl->requestStop();
    if (m_impl->wait(ulong(qMax(0, m_impl->cfg.stopWaitMs)))) {
        m_impl.reset();
    } else {
        // Still busy (a slow disk). Leave the thread to end with the process rather than destroy a running one, but
        // make sure it never touches the caller's callback or symbols again.
        m_impl->detach();
        m_impl.release();
    }
}

void LongFrameSampler::noteFrame()
{
    if (m_impl)
        m_impl->noteFrame();
}

void LongFrameSampler::setActive(bool active)
{
    if (m_impl)
        m_impl->active.store(active, std::memory_order_release);
}

bool LongFrameSampler::running() const
{
    return m_impl && m_impl->isRunning() && !m_impl->isFailed();
}

QString LongFrameSampler::failure() const
{
    return m_impl ? m_impl->failureText() : QString();
}

QString LongFrameSampler::logPath() const
{
    return m_impl ? m_impl->logFile : QString();
}

QString LongFrameSampler::summaryPath() const
{
    return m_impl ? m_impl->summaryFile : QString();
}

volatile long* LongFrameSampler::episodeCounter()
{
    return m_episodes.get();
}

} // namespace perf
#elif defined(__linux__)
namespace perf {

bool ModuleHolds::add(void*) { return false; }
void ModuleHolds::release() { m_modules.clear(); }

void unwindStack(const Regs&, const StackCopy&, Sample* out, ModuleHolds*)
{
    out->depth = 0;
    out->truncated = 1;
    std::memset(out->ip, 0, sizeof out->ip);
    std::memset(out->start, 0, sizeof out->start);
}

class LongFrameSampler::Impl {};

LongFrameSampler::LongFrameSampler() : m_episodes(std::make_shared<volatile long>(0)) {}
LongFrameSampler::~LongFrameSampler() = default;

bool LongFrameSampler::start(const SamplerConfig&, QString* why)
{
    if (why)
        *why = QStringLiteral("longFrameSampler is Windows-only");
    return false;
}

void LongFrameSampler::stop() {}
void LongFrameSampler::noteFrame() {}
void LongFrameSampler::setActive(bool) {}
bool LongFrameSampler::running() const { return false; }
QString LongFrameSampler::failure() const { return QString(); }
QString LongFrameSampler::logPath() const { return QString(); }
QString LongFrameSampler::summaryPath() const { return QString(); }
volatile long* LongFrameSampler::episodeCounter() { return m_episodes.get(); }

} // namespace perf
#endif
