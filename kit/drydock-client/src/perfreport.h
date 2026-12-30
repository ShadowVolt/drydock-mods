// SPDX-License-Identifier: MIT
// The long-frame sampler's bookkeeping that doesn't touch a thread: naming an address, counting samples into
// a per-frame profile, and writing the profile as text. Kept apart from stacksampler.cpp so the unit tests can
// feed it synthetic address lists and a small COFF table.
#pragma once

#include "coffsymbols.h"

#include <QDateTime>
#include <QString>
#include <QVector>

#include <functional>

namespace perf {

constexpr int kMaxDepth = 32; // frames kept per sample

// One stack sample: return addresses, innermost (where the thread was executing) first.
struct Sample
{
    quint64 ip[kMaxDepth];
    quint64 start[kMaxDepth]; // start of the function each frame is in, taken while its module was held; 0 = unknown
    quint8 depth;     // 0 = the walk found nothing usable
    quint8 truncated; // the walk stopped before the outermost frame (depth cap or the stack copy ran out)
};

// Names an address. `caller` is true for every frame but the innermost: those are return addresses, which can
// point one byte past the end of the function that made the call, so the lookup uses ip - 1.
using NameFn = std::function<QString(quint64 ip, bool caller)>;

struct Counted
{
    QString name; // a function name, or a folded stack ("outermost;...;innermost")
    int count = 0;
};

struct Profile
{
    int samples = 0; // samples given
    int usable = 0;  // samples with at least one frame; the percentages are of this
    int truncatedStacks = 0;
    QVector<Counted> exclusive; // the innermost function of the sample
    QVector<Counted> inclusive; // the function anywhere on the stack (counted once per sample)
    QVector<Counted> stacks;    // whole stacks, folded outermost first; "..." first when the walk was cut short
};

// Counts `n` samples. Keeps the `topFunctions` most frequent in each function list and the `topStacks` most
// frequent whole stacks. Ties are broken by name so the output is the same every run.
Profile aggregate(const Sample* samples, int n, const NameFn& name, int topFunctions = 25, int topStacks = 10);

// What one long frame was.
struct FrameInfo
{
    int number = 0;
    QDateTime start; // UTC
    QDateTime end;   // UTC
    double frameMs = 0;    // from the previous swap to the swap that ended it (or to when sampling stopped)
    int thresholdMs = 0;
    int skipped = 0;       // sample attempts that gave no stack (time-boxed, or the stack wasn't readable)
    int slowHolds = 0;     // samples dropped because the hold ran past the slow limit
    int maxSuspendUs = 0;  // the longest the thread was held still
    bool capped = false;   // sampling stopped at its cap while the frame was still running
};

// UTC like the game's soh.txt: 2026-12-03T14:22:11Z.
QString utcStamp(const QDateTime& when);

// The text block for one long frame (ends with a blank line).
QString formatBlock(const FrameInfo& info, const Profile& profile);

// Cuts a demangled C++ name down to Class::function: drops the parameter list and anything after it.
QString shortName(const QString& demangled);
// Demangles an Itanium-mangled name (_Z...). Anything else, or a name the demangler rejects, comes back as is.
QString demangle(const QByteArray& mangled);

// The session's worst frames, longest first, written as a small summary.
class WorstFrames
{
public:
    explicit WorstFrames(int keep = 10) : m_keep(keep) {}
    void add(const FrameInfo& info, const Profile& profile);
    int longFrames() const { return m_count; }
    QString text(const QDateTime& sessionStart) const;
    int kept() const { return m_entries.size(); }
    double worstMs() const { return m_entries.isEmpty() ? 0 : m_entries.first().info.frameMs; }

private:
    struct Entry
    {
        FrameInfo info;
        int usable = 0;
        QVector<Counted> exclusive; // first three
        QVector<Counted> inclusive; // first five
    };
    int m_keep;
    int m_count = 0;
    double m_totalMs = 0;
    QVector<Entry> m_entries;
};

// Turns an address into "Class::function" (exe, from its COFF symbols) or "module+0xoffset" (DLLs, and exe
// addresses with no symbol), or "?0xaddress" when no module holds it. `funcStart` gives the first address of
// the function that holds an address (the .pdata entry's start) or 0; with it, the name of a function is one
// string however far into the function the address is, which is what the counts need.
class AddressResolver
{
public:
    struct Module
    {
        quint64 base = 0;
        quint64 size = 0;
        QString name; // file name, no folder
    };
    using FuncStartFn = std::function<quint64(quint64 addr)>;

    // `exeSymbols` (must outlive the resolver) belong to the module that starts at `exeBase`.
    void setExe(quint64 exeBase, const CoffSymbols* exeSymbols);
    void setModules(const QVector<Module>& modules); // any order
    void setFuncStart(FuncStartFn fn) { m_funcStart = std::move(fn); }
    QString name(quint64 ip, bool caller) const;

private:
    QVector<Module> m_modules; // sorted by base
    quint64 m_exeBase = 0;
    const CoffSymbols* m_exe = nullptr;
    FuncStartFn m_funcStart;
};

} // namespace perf
