// SPDX-License-Identifier: MIT
// The long-frame sampler (hook option "longFrameSampler", off by default).
//
// A helper thread watches the time since the render thread's last frame swap. While a frame has been running
// longer than a threshold it samples that thread's stack about every millisecond, and when the frame ends it
// writes where the time went to <hook-dir>/perf/. Outside a long frame the thread only wakes a few times a
// second to look at one number. It reads the client and changes nothing in it.
//
// Taking a sample (stacksampler.cpp, LongFrameSampler::Impl::capture) is built so it can't deadlock the
// client: between SuspendThread and ResumeThread the sampler thread makes only system calls on memory it set
// up earlier. It copies the thread's registers and the top of its stack, resumes it, and only then walks the
// copy with RtlLookupFunctionEntry / RtlVirtualUnwind. No allocation, no lock, no logging and no Qt call
// happens while the thread is held, so a thread stopped inside the heap or loader lock can't block us. The
// hold is time-boxed, and any failure turns the sampler off with a line in hook.log.
#pragma once

#include "coffsymbols.h"
#include "perfreport.h"

#include <QString>

#include <functional>
#include <memory>
#include <vector>

namespace perf {

// The registers of a stopped thread, in hardware order (rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8 .. r15).
struct Regs
{
    quint64 rip = 0;
    quint64 r[16] = {};
};

// A copy of the top of a thread's stack: `size` bytes that were at address `base` (the thread's rsp at the stop).
struct StackCopy
{
    quint64 base = 0;
    const unsigned char* data = nullptr;
    size_t size = 0;
};

// Loader references on the modules a walk touched. A module that is held can't be unloaded, so the walk and the
// later naming of its addresses never see it go away. Take one per module, however many samples touch it.
class ModuleHolds
{
public:
    ModuleHolds() = default;
    ~ModuleHolds() { release(); }
    ModuleHolds(const ModuleHolds&) = delete;
    ModuleHolds& operator=(const ModuleHolds&) = delete;
    // Takes ownership of one reference (a handle from GetModuleHandleExW); drops it again if the module is held
    // already or the set is full. False if the set is full.
    bool add(void* module);
    void release(); // gives every reference back
    size_t size() const { return m_modules.size(); }

private:
    std::vector<void*> m_modules;
};

// Walks the stack copy from `regs` and fills `out` (ips, function starts, depth, truncated). Every read of the
// stack goes through the copy and is range-checked, so nothing outside it is touched; the unwind data is read
// from modules that are held in `holds`; a return address counts only if it is inside the code section of a
// loaded module, otherwise the walk stops there. Safe to call with any register values.
void unwindStack(const Regs& regs, const StackCopy& stack, Sample* out, ModuleHolds* holds);

struct SamplerConfig
{
    QString dir;                   // <hook-dir>/perf, created if missing
    QString header;                // first line of the log file (client build, pid)
    unsigned long threadId = 0;    // the render (GUI) thread
    const CoffSymbols* exeSymbols = nullptr; // the client's, for naming functions; must outlive the sampler
    quint64 exeBase = 0;           // where the client is loaded
    int thresholdMs = 50;          // a frame running longer than this is sampled
    int intervalMs = 1;            // wait between samples
    int maxSamples = 10000;        // per long frame
    int maxFrameMs = 10000;        // sampling stops this long into one frame
    int slowHoldUs = 2000;         // a hold longer than this is slow: the sample is dropped and sampling backs off ...
    int slowBackoffMs = 50;        // ... for this long (counted per frame, never a reason to stop)
    int abnormalHoldUs = 1000000;  // a single hold longer than this (1 s) turns the sampler off; an ordinary win32u kernel call can hold for tens of ms, so this is set far above it (ResumeThread failing turns it off too)
    std::function<void(const QString&)> log; // for hook.log; called from the sampler thread, never while the thread is held
    qint64 maxLogBytes = 20 * 1024 * 1024; // per session; after this no more blocks are written (one line says so)
    int summaryEveryMs = 3000;     // the worst-frames file is rewritten at most this often (and when the sampler stops)
    int viewIdleMs = 2000;         // a swap after this long without one (or the first swap) opens a pause, not a frame
    int idleCpuPercent = 10;       // a long frame in which the thread used less CPU than this is a wait: noted, not profiled
    int stopWaitMs = 5000;         // stop() waits this long for the thread; then it lets the thread go (see stop())
    int testDelayAfterFrameMs = 0; // tests only: a pause after a frame ends, before it is written
};

class LongFrameSampler
{
public:
    LongFrameSampler();
    ~LongFrameSampler();
    LongFrameSampler(const LongFrameSampler&) = delete;
    LongFrameSampler& operator=(const LongFrameSampler&) = delete;

    // Opens the target thread, sets up the buffers and the log file and starts the thread. False, with why,
    // if any of that fails; nothing keeps running then.
    bool start(const SamplerConfig& config, QString* why);
    // Asks the thread to end and waits stopWaitMs. If it is still busy (a slow disk) it is let go: it is never
    // destroyed while running, and from then on it uses neither the log callback nor the client's symbols.
    void stop();

    // A frame was swapped. Any thread; a clock read and one atomic store.
    void noteFrame();
    // Sampling only happens while the client is the active application (a minimized client draws no frames).
    void setActive(bool active);

    bool running() const;
    QString failure() const; // why it turned itself off, or empty
    QString logPath() const;
    QString summaryPath() const;
    volatile long* episodeCounter(); // long frames written, for the guard status; valid for the sampler's whole life

private:
    class Impl;
    std::shared_ptr<volatile long> m_episodes; // the thread holds it too, so it can't outlive the count
    std::unique_ptr<Impl> m_impl;
};

} // namespace perf
