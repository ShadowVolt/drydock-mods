// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// see guards.h.
#include "guards.h"

#include "patterns.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUdpSocket>
#include <QRegularExpression>

#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#elif defined(__linux__)
#include "wayland_mouse.h"
#include <QCoreApplication>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QThread>
#include <QWidget>
#include <arpa/inet.h>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
#endif

namespace {

inline void atomicInc(volatile long* p)
{
#ifdef _WIN32
    InterlockedIncrement(p);
#else
    __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST);
#endif
}

inline void atomicAdd(volatile long* p, long n)
{
#ifdef _WIN32
    InterlockedExchangeAdd(p, n);
#else
    __atomic_add_fetch(p, n, __ATOMIC_SEQ_CST);
#endif
}

inline quint32 currentThreadIdU32()
{
#ifdef _WIN32
    return quint32(GetCurrentThreadId());
#else
    return quint32(quintptr(QThread::currentThreadId()));
#endif
}

void readBool(const QJsonObject& o, const char* key, bool* into, QStringList* notes)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isUndefined())
        return;
    if (!v.isBool()) {
        notes->append(QStringLiteral("%1 isn't true or false; kept %2").arg(QLatin1String(key))
                          .arg(*into ? QStringLiteral("true") : QStringLiteral("false")));
        return;
    }
    *into = v.toBool();
}

void readInt(const QJsonObject& o, const char* key, int lo, int hi, int* into, QStringList* notes)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isUndefined())
        return;
    const double d = v.toDouble(-1);
    if (!v.isDouble() || d != int(d) || d < lo || d > hi) {
        notes->append(QStringLiteral("%1 isn't a whole number from %2 to %3; kept %4")
                          .arg(QLatin1String(key)).arg(lo).arg(hi).arg(*into));
        return;
    }
    *into = int(d);
}

void put32(QByteArray& b, qint32 v)
{
    b.append(reinterpret_cast<const char*>(&v), 4);
}

} // namespace

QJsonObject HookOptions::toJson() const
{
    return QJsonObject{{QStringLiteral("floraGuard"), floraGuard},
                       {QStringLiteral("buildingScanFix"), buildingScanFix},
                       {QStringLiteral("memoryLogHitch"), memoryLogHitch},
                       {QStringLiteral("skipCloudNoise"), skipCloudNoise},
                       {QStringLiteral("smoothStarShafts"), smoothStarShafts},
                       {QStringLiteral("starShaftPercent"), starShaftPercent},
                       {QStringLiteral("starStreakPercent"), starStreakPercent},
                       {QStringLiteral("starCrossPercent"), starCrossPercent},
                       {QStringLiteral("starShaftSoftness"), starShaftSoftness},
                       {QStringLiteral("steadyStarHalo"), steadyStarHalo},
                       {QStringLiteral("steadyDustWisps"), steadyDustWisps},
                       {QStringLiteral("lateNebula"), lateNebula},
                       {QStringLiteral("keepDesignerOnline"), keepDesignerOnline},
                       {QStringLiteral("trashAll"), trashAll},
                       {QStringLiteral("autosaveOnFocusLoss"), autosaveOnFocusLoss},
                       {QStringLiteral("hullVolumeFix"), hullVolumeFix},
                       {QStringLiteral("offlinePaletteFullSize"), offlinePaletteFullSize},
                       {QStringLiteral("paletteFullSizeServers"), QJsonArray::fromStringList(paletteFullSizeServers)},
                       {QStringLiteral("paletteFullSizeLive"), paletteFullSizeLive},
                       {QStringLiteral("cloakPanelFix"), cloakPanelFix},
                       {QStringLiteral("longFrameSampler"), longFrameSampler},
                       {QStringLiteral("longFrameMs"), longFrameMs},
                       {QStringLiteral("waylandMouseLook"), waylandMouseLook}};
}

HookOptions parseOptions(const QByteArray& json, QString* note)
{
    HookOptions o;
    QStringList notes;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (note)
            *note = QStringLiteral("options.json isn't a JSON object; using the defaults");
        return o;
    }
    const QJsonObject j = doc.object();
    readBool(j, "floraGuard", &o.floraGuard, &notes);
    readBool(j, "buildingScanFix", &o.buildingScanFix, &notes);
    readBool(j, "memoryLogHitch", &o.memoryLogHitch, &notes);
    readBool(j, "skipCloudNoise", &o.skipCloudNoise, &notes);
    readBool(j, "smoothStarShafts", &o.smoothStarShafts, &notes);
    readBool(j, "steadyStarHalo", &o.steadyStarHalo, &notes);
    readBool(j, "steadyDustWisps", &o.steadyDustWisps, &notes);
    readInt(j, "starShaftPercent", 0, 200, &o.starShaftPercent, &notes);
    readInt(j, "starStreakPercent", 0, 200, &o.starStreakPercent, &notes);
    readInt(j, "starCrossPercent", 0, 400, &o.starCrossPercent, &notes);
    readInt(j, "starShaftSoftness", 0, 100, &o.starShaftSoftness, &notes);
    readBool(j, "lateNebula", &o.lateNebula, &notes);
    readBool(j, "keepDesignerOnline", &o.keepDesignerOnline, &notes);
    readBool(j, "trashAll", &o.trashAll, &notes);
    readBool(j, "autosaveOnFocusLoss", &o.autosaveOnFocusLoss, &notes);
    readBool(j, "hullVolumeFix", &o.hullVolumeFix, &notes);
    readBool(j, "offlinePaletteFullSize", &o.offlinePaletteFullSize, &notes);
    {
        const QJsonValue v = j.value(QLatin1String("paletteFullSizeServers"));
        if (v.isArray()) {
            for (const QJsonValue& e : v.toArray())
                if (e.isString())
                    o.paletteFullSizeServers.append(e.toString().trimmed());
                else
                    notes.append(QStringLiteral("paletteFullSizeServers holds something that isn't text; ignored it"));
        } else if (!v.isUndefined()) {
            notes.append(QStringLiteral("paletteFullSizeServers isn't a list; kept none"));
        }
    }
    readBool(j, "paletteFullSizeLive", &o.paletteFullSizeLive, &notes);
    readBool(j, "cloakPanelFix", &o.cloakPanelFix, &notes);
    readBool(j, "longFrameSampler", &o.longFrameSampler, &notes);
    readInt(j, "longFrameMs", kLongFrameMsMin, kLongFrameMsMax, &o.longFrameMs, &notes);
    readBool(j, "waylandMouseLook", &o.waylandMouseLook, &notes);
    if (note)
        *note = notes.join(QStringLiteral("; "));
    return o;
}

HookOptions loadOptions(const QString& path, QString* note)
{
    QFile f(path);
    if (!f.exists())
        return HookOptions();
    if (!f.open(QIODevice::ReadOnly)) {
        if (note)
            *note = QStringLiteral("couldn't read options.json; using the defaults");
        return HookOptions();
    }
    return parseOptions(f.read(1 << 16), note);
}

QJsonObject GuardState::toJson() const
{
    QJsonObject o{{QStringLiteral("enabled"), enabled}, {QStringLiteral("installed"), installed}};
    if (!why.isEmpty())
        o[QStringLiteral("why")] = why;
    if (fired)
        o[QStringLiteral("fired")] = int(*fired);
    if (details) {
        const QJsonObject more = details();
        for (auto it = more.begin(); it != more.end(); ++it)
            o[it.key()] = it.value();
    }
    return o;
}

QByteArray nullVaoPattern()
{
    return QByteArray::fromHex("498b34fe4885f67400488b46108b0e488b5608488b4038ff5058");
}

QByteArray nullVaoMask()
{
    QByteArray m(nullVaoPattern().size(), 'x');
    m[8] = '?'; // the je's rel8
    return m;
}

QVector<LoopSite> findNullVaoSites(const QByteArray& code, quintptr start)
{
    QVector<LoopSite> sites;
    for (int at : findMasked(code, nullVaoPattern(), nullVaoMask())) {
        LoopSite s;
        s.offset = at;
        s.patchAt = start + quintptr(at) + 9;
        s.resumeAt = start + quintptr(at) + 15;
        s.skipTo = start + quintptr(at) + 9 + quintptr(qint64(qint8(code.at(at + 8))));
        if (s.skipTo <= start || s.skipTo >= start + quintptr(code.size()))
            continue; // not a loop of this function: leave it out, so the count check refuses
        sites.append(s);
    }
    return sites;
}

bool installNullVaoGuard(quintptr start, int size, int expectedSites, GuardState* state, PatchWriteFn write)
{
    state->installed = false;
    if (size <= 0 || size > 0x10000) {
        state->why = QStringLiteral("can't size the function");
        return false;
    }
    const QByteArray code(reinterpret_cast<const char*>(start), size);
    const QVector<LoopSite> sites = findNullVaoSites(code, start);
    if (sites.size() != expectedSites) {
        state->why = QStringLiteral("expected %1 DeleteGL loops, found %2").arg(expectedSites).arg(sites.size());
        return false;
    }
    const codepatch::NearBlock block = codepatch::allocNear(start);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for the guard");
        return false;
    }
    auto* counter = reinterpret_cast<volatile long*>(block.data);
    *counter = 0;

    // Build every site's stub first; write nothing into the client unless all of them can be built.
    QVector<QByteArray> jumps;
    quintptr at = reinterpret_cast<quintptr>(block.code);
    for (const LoopSite& s : sites) {
        QByteArray stub = QByteArray::fromHex("488b4610"   // mov rax,[rsi+0x10]   (the instruction we replace)
                                              "4885c0"     // test rax,rax
                                              "7407"       // jz null
                                              "8b0e");     // mov ecx,[rsi]        (the other one we replace)
        qint32 r = 0;
        bool ok = true;
        stub.append(char(0xe9)); // jmp resume
        ok = ok && codepatch::rel32(at + quintptr(stub.size()) - 1, 5, s.resumeAt, &r);
        put32(stub, r);
        // null: lock inc dword [rip+counter]; jmp skip
        stub.append(QByteArray::fromHex("f0ff05"));
        ok = ok && codepatch::rel32(at + quintptr(stub.size()) - 3, 7, reinterpret_cast<quintptr>(counter), &r);
        put32(stub, r);
        stub.append(char(0xe9));
        ok = ok && codepatch::rel32(at + quintptr(stub.size()) - 1, 5, s.skipTo, &r);
        put32(stub, r);
        QByteArray jump(1, char(0xe9));
        ok = ok && codepatch::rel32(s.patchAt, 5, at, &r);
        put32(jump, r);
        jump.append(char(0x90)); // the 6th byte, the rest of `mov ecx,[rsi]`
        if (!ok) {
            codepatch::freeNear(block);
            state->why = QStringLiteral("the guard's code is out of jump range");
            return false;
        }
        std::memcpy(reinterpret_cast<void*>(at), stub.constData(), size_t(stub.size()));
        jumps.append(jump);
        at += quintptr((stub.size() + 15) & ~15);
    }
    if (!codepatch::finishCode(block)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make the guard's code executable");
        return false;
    }
    const QByteArray original = QByteArray::fromHex("488b46108b0e");
    QStringList notes; // things that went wrong but left the client's code in a known state
    for (int i = 0; i < sites.size(); ++i) {
        QString why;
        if (write(sites[i].patchAt, original, jumps[i], &why)) {
            if (!why.isEmpty())
                notes.append(why); // written, but the page's protection wasn't put back
            continue;
        }
        // Undo the sites already written, so the function is never half guarded.
        bool allUndone = true;
        for (int k = 0; k < i; ++k) {
            QString undoWhy;
            if (!write(sites[k].patchAt, jumps[k], original, &undoWhy))
                allUndone = false;
        }
        if (allUndone) {
            codepatch::freeNear(block);
            state->why = why;
            return false;
        }
        // A patched site still jumps into the block: never free code a patched site can reach.
        state->fired = counter;
        state->installed = true;
        state->why = QStringLiteral("partially installed: %1, and an earlier site couldn't be put back, so the "
                                    "guard's code is kept").arg(why);
        return true;
    }
    state->fired = counter;
    state->installed = true;
    state->why = notes.join(QStringLiteral("; "));
    return true;
}

QByteArray buildingScanSequence(const BuildingScanLayout& l, bool patched)
{
    // RIP-relative: the displacement is from the end of the instruction (seq+17, +25, +33) to the constant.
    auto disp = [&](int instrEnd, quint32 target) { return qint32(qint64(target) - qint64(l.seqRva + quint32(instrEnd))); };
    QByteArray b = QByteArray::fromHex("f20f10842430020000"); // movsd xmm0,[rsp+0x230]
    b.append(QByteArray::fromHex("f20f5e05"));                 // divsd xmm0,[rip+d]
    put32(b, disp(17, patched ? l.cScaled : l.c20));
    b.append(QByteArray::fromHex("f20f5905"));                 // mulsd xmm0,[rip+d]
    put32(b, disp(25, patched ? l.cOne : l.cFeet));
    b.append(QByteArray::fromHex("f20f5805"));                 // addsd xmm0,[rip+d]
    put32(b, disp(33, l.cOne));
    return b;
}

bool installBuildingScanFix(quintptr base, const BuildingScanLayout& l, int funcSize, GuardState* state,
                            PatchWriteFn write)
{
    state->installed = false;
    const int seqAt = int(l.seqRva) - int(l.funcRva);
    if (funcSize <= 0 || funcSize > 0x10000 || seqAt < 0 || seqAt + kBuildingScanSeqSize > funcSize) {
        state->why = QStringLiteral("can't size the function, or the pinned code isn't inside it");
        return false;
    }
    const QByteArray code(reinterpret_cast<const char*>(base + l.funcRva), funcSize);
    const QByteArray original = buildingScanSequence(l, false);
    const QByteArray fixed = buildingScanSequence(l, true);
    if (code.mid(seqAt, kBuildingScanSeqSize) != original) {
        state->why = QStringLiteral("the radits arithmetic in BuildingChanged isn't the pinned instructions "
                                    "(already patched, or another build)");
        return false;
    }
    if (countBytes(code, original) != 1) {
        state->why = QStringLiteral("the pinned instructions occur %1 times in BuildingChanged, expected 1")
                         .arg(countBytes(code, original));
        return false;
    }
    auto dbl = [&](quint32 rva) {
        double d;
        std::memcpy(&d, reinterpret_cast<const void*>(base + rva), sizeof d);
        return d;
    };
    const double feet = dbl(l.cFeet);
    if (dbl(l.c20) != 20.0 || dbl(l.cOne) != 1.0 || !(feet > 3.2808 && feet < 3.2809) ||
        !(std::fabs(dbl(l.cScaled) - 20.0 * feet) < 1e-9)) {
        state->why = QStringLiteral("the constants (20, FeetPerMeter, 1, 20*FeetPerMeter) aren't what was checked");
        return false;
    }
    // Two displacement writes: the divsd's at seq+13, the mulsd's at seq+21.
    const quintptr at1 = base + l.seqRva + 13, at2 = base + l.seqRva + 21;
    const QByteArray o1 = original.mid(13, 4), n1 = fixed.mid(13, 4), o2 = original.mid(21, 4), n2 = fixed.mid(21, 4);
    QString why1, why2;
    if (!write(at1, o1, n1, &why1)) {
        state->why = why1;
        return false;
    }
    QStringList notes;
    if (!why1.isEmpty())
        notes.append(why1);
    if (!write(at2, o2, n2, &why2)) {
        QString undoWhy;
        if (write(at1, n1, o1, &undoWhy)) {
            state->why = why2;
            return false;
        }
        state->installed = true; // half done: the divsd is patched and couldn't be put back
        state->why = QStringLiteral("partially installed: %1, and the first change couldn't be put back").arg(why2);
        return true;
    }
    if (!why2.isEmpty())
        notes.append(why2);
    state->installed = true;
    state->why = notes.join(QStringLiteral("; "));
    return true;
}

QByteArray memoryLogCallSite(const MemoryLogLayout& l, quint32 target)
{
    const QByteArray before = QByteArray::fromHex(l.before ? l.before : ""); // 2.0.7: mov [rsp+0xd8],r14; call r14
    const QByteArray after = QByteArray::fromHex(l.after ? l.after : "");    // 2.0.7: lea rsi,[rsp+0x140]
    if (before.size() != kMemoryLogSiteBefore || after.size() != kMemoryLogSiteSize - kMemoryLogSiteBefore - 5)
        return QByteArray();
    QByteArray b = before;
    b.append(char(0xe8)); // call ThreadCount
    put32(b, qint32(qint64(target) - qint64(l.callRva + 5)));
    b.append(after);
    return b;
}

QByteArray threadCountCode(const MemoryLogLayout& l)
{
    // push r13/r12/rsi/rbx; sub rsp,0x48; CreateToolhelp32Snapshot(4, 0); GetCurrentProcessId; Thread32First;
    // loop counting th32OwnerProcessID == pid over Thread32Next; CloseHandle; -1 if the snapshot failed.
    return QByteArray::fromHex(l.threadCount ? l.threadCount : "");
}

namespace threadcount {
#ifdef _WIN32
namespace {
std::atomic<int> s_cached{-1};
std::atomic<bool> s_busy{false};
volatile long s_calls = 0;

void CALLBACK countOnPool(PTP_CALLBACK_INSTANCE, void*)
{
    s_cached.store(countNow());
    s_busy.store(false);
}
} // namespace

int countNow()
{
    // As AuWorldMemory::ThreadCount does it (the live disassembly): a snapshot of every thread, counting this
    // process's; a failed Thread32First counts 0, a failed snapshot is -1.
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return -1;
    const DWORD pid = GetCurrentProcessId();
    THREADENTRY32 te;
    std::memset(&te, 0, sizeof te);
    te.dwSize = sizeof te;
    int n = 0;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid)
                ++n;
            te.dwSize = sizeof te;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return n;
}

int cached()
{
    return s_cached.load();
}

void refresh()
{
    if (s_busy.exchange(true))
        return; // one is on its way
    if (!TrySubmitThreadpoolCallback(countOnPool, nullptr, nullptr))
        s_busy.store(false);
}

int fromHook()
{
    atomicInc(&s_calls);
    const int n = s_cached.load();
    refresh();
    return n;
}

volatile long* callCounter()
{
    return &s_calls;
}
#else
static volatile long s_calls = 0;
int countNow() { return -1; }
int cached() { return -1; }
void refresh() {}
int fromHook() { atomicInc(&s_calls); return -1; }
volatile long* callCounter() { return &s_calls; }
#endif
} // namespace threadcount

namespace {
int callsTo(const QByteArray& code, quint32 codeRva, quint32 target)
{
    int n = 0;
    for (int i = 0; i + 5 <= code.size(); ++i) {
        if (quint8(code.at(i)) != 0xe8)
            continue;
        qint32 r;
        std::memcpy(&r, code.constData() + i + 1, 4);
        if (qint64(codeRva) + i + 5 + r == qint64(target))
            ++n;
    }
    return n;
}
} // namespace

bool installMemoryLogFix(quintptr base, const MemoryLogLayout& l, int logLineSize, const QByteArray& threadCountCode,
                         GuardState* state, PatchWriteFn write)
{
#ifndef _WIN32
    Q_UNUSED(base);
    Q_UNUSED(l);
    Q_UNUSED(logLineSize);
    Q_UNUSED(threadCountCode);
    Q_UNUSED(write);
    state->installed = false;
    state->why = QStringLiteral("memoryLogHitch is Windows-only");
    return false;
#else
    state->installed = false;
    const int siteAt = int(l.callRva) - kMemoryLogSiteBefore - int(l.logLineRva);
    if (logLineSize <= 0 || logLineSize > 0x10000 || siteAt < 0 || siteAt + kMemoryLogSiteSize > logLineSize) {
        state->why = QStringLiteral("can't size LogLine, or the pinned call isn't inside it");
        return false;
    }
    const QByteArray code(reinterpret_cast<const char*>(base + l.logLineRva), logLineSize);
    if (code.mid(siteAt, kMemoryLogSiteSize) != memoryLogCallSite(l, l.threadCountRva)) {
        state->why = QStringLiteral("the ThreadCount call in LogLine isn't the pinned instructions (already patched, "
                                    "or another build)");
        return false;
    }
    if (callsTo(code, l.logLineRva, l.threadCountRva) != 1) {
        state->why = QStringLiteral("LogLine calls ThreadCount %1 times, expected 1")
                         .arg(callsTo(code, l.logLineRva, l.threadCountRva));
        return false;
    }
    if (threadCountCode.isEmpty() ||
        std::memcmp(reinterpret_cast<const void*>(base + l.threadCountRva), threadCountCode.constData(),
                    size_t(threadCountCode.size())) != 0) {
        state->why = QStringLiteral("ThreadCount isn't the pinned Toolhelp count");
        return false;
    }
    const quintptr callAt = base + l.callRva;
    const codepatch::NearBlock block = codepatch::allocNear(callAt);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for the jump");
        return false;
    }
    // jmp [rip+0]; dq threadcount::fromHook
    QByteArray thunk = QByteArray::fromHex("ff2500000000");
    const quint64 fn = quint64(reinterpret_cast<quintptr>(&threadcount::fromHook));
    thunk.append(reinterpret_cast<const char*>(&fn), 8);
    std::memcpy(block.code, thunk.constData(), size_t(thunk.size()));
    qint32 rel = 0;
    if (!codepatch::rel32(callAt, 5, reinterpret_cast<quintptr>(block.code), &rel)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("the hook's jump is out of call range");
        return false;
    }
    if (!codepatch::finishCode(block)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make the hook's jump executable");
        return false;
    }
    threadcount::refresh(); // so the first line already has a count
    const QByteArray oldOp = code.mid(siteAt + kMemoryLogSiteBefore + 1, 4);
    QByteArray newOp;
    put32(newOp, rel);
    QString why;
    if (!write(callAt + 1, oldOp, newOp, &why)) {
        codepatch::freeNear(block);
        state->why = why;
        return false;
    }
    state->installed = true;
    state->why = why; // empty, or the note that the page protection wasn't put back
    return true;
#endif
}

QByteArray shaftCallSite(const ShaftLayout& l, quint32 target)
{
#ifdef _WIN32
    QByteArray b = QByteArray::fromHex("b901000000"); // mov ecx,1
    b.append(char(0xe8));                             // call AuGLSLHoldSource
    put32(b, qint32(qint64(target) - qint64(l.callRva + 5)));
    b.append(QByteArray::fromHex("488d5310"));        // lea rdx,[rbx+0x10]
    return b;
#else
    QByteArray b = QByteArray::fromHex("bf01000000"); // mov edi,1
    b.append(char(0xe8));                             // call AuGLSLHoldSource
    put32(b, qint32(qint64(target) - qint64(l.callRva + 5)));
    return b;
#endif
}

// The shaft pass's main(), in place of the game's. Same inputs, same falloffs; what differs:
// - smoothSrc reads the quarter-size picture through a cubic B-spline (four bilinear reads), so a star a few
//   pixels wide is a round spot that moves smoothly, not a block that jumps from pixel to pixel;
// - light counts by its share of the brightest spot near the star, where the game counts any pixel the star touches in
//   full: that made the star, and the glow with it, swell and shrink as it crossed the picture's pixels. The 2.2 lets the
//   soft aura the game draws round a star (2.5 times its width) still feed the shafts. Every star is traced, however
//   small: a glow worked out from the star's size alone is steadier, but it knows nothing of a hull in the way;
// - the samples aim a little to either side of the star (SHAFT_SOFTNESS, starShaftSoftness in options.json), which
//   softens the edge of a shadow in the shafts as a wider star would;
// - 96 samples over the last .36 of the way to the sun (exp(-40*q*q) is under 1% beyond that), packed toward the
//   sun. Each pixel shifts them by an even pattern: without it the sun's edge leaves faint rings that crawl as the
//   view turns, with it the error is about a third of one display level;
// - the star counts as visible while any of it shows near its middle (brightest), where the game looks at the middle
//   alone and drops the shafts all at once when a hull reaches it. They still fade with the part that shows;
// - SHAFT_STRENGTH (options.json, starShaftPercent) and a faster falloff from the sun (2.4 for the game's 1.6), since
//   even light looks brighter than the same light in specks;
// - SetOccluders draws a planet as a circle round its projected centre, which is far off for a close planet at the
//   side of the view: its edge crosses the sky as a straight line. Circles that big are faded out.
// starCross is the hook's own: one thin cross on the star, in place of the game's screen-wide plus (streakSource).
// The game stretches the brightest spots of a blurred picture, so its plus doubles, strays from the star and outlasts
// it behind a hull. Here the place is the star's own, the size follows its disc, and the strength falls with
// how much of it shows (on four rings round its middle, the lit part against the brightest part), to nothing once
// its middle is covered.
static const char* const kShaftMain = R"GLSL(vec3 smoothSrc(vec2 p)
{
	vec2 size = vec2(textureSize(src, 0));
	vec2 x = (srcRegion.xy + clamp(p, 0., 1.)*srcRegion.zw)*size - .5;
	vec2 f = fract(x);
	x -= f;
	vec2 w1 = (4. + f*f*(3.*f - 6.))/6., w3 = f*f*f/6.;
	vec2 g0 = (1. - f)*(1. - f)*(1. - f)/6. + w1, g1 = 1. - g0;
	vec2 lo = srcRegion.xy, hi = srcRegion.xy + srcRegion.zw;
	vec2 a = clamp((x - .5 + w1/g0)/size, lo, hi), b = clamp((x + 1.5 + w3/g1)/size, lo, hi);
	return (texture(src, a).rgb*g0.x + texture(src, vec2(b.x, a.y)).rgb*g1.x)*g0.y
		+ (texture(src, vec2(a.x, b.y)).rgb*g0.x + texture(src, b).rgb*g1.x)*g1.y;
}
float occluderUse(int j)
{
	return 1. - smoothstep(.3, .7, occ[j].z);
}
float brightest(vec2 p)
{
	const vec3 lum = vec3(.2126, .7152, .0722);
	const float ring[7] = float[7](.008, .016, .024, .032, .04, .06, .09);
	float most = dot(smoothSrc(p), lum);
	for(int i=0; i<7; i++)
		for(int j=0; j<12; j++)
		{
			float a = (float(j) + .5*float(i & 1))*.5235988;
			vec2 q = clamp(p + vec2(cos(a), sin(a))*ring[i]/vec2(aspect, 1.), 0., 1.);
			most = max(most, dot(texture(src, srcRegion.xy + q*srcRegion.zw).rgb, lum));
		}
	return most;
}
vec4 smallStar(vec2 p, float lit)
{
	const vec3 lum = vec3(.2126, .7152, .0722);
	vec2 size = vec2(textureSize(src, 0));
	vec2 at = (srcRegion.xy + p*srcRegion.zw)*size;
	ivec2 lo = ivec2(srcRegion.xy*size), hi = ivec2((srcRegion.xy + srcRegion.zw)*size);
	float sum = 0.;
	vec3 hue = vec3(0.);
	for(int y=-3; y<=3; y++)
		for(int x=-3; x<=3; x++)
		{
			ivec2 i = ivec2(floor(at)) + ivec2(x, y);
			if(any(lessThan(i, lo)) || any(greaterThan(i, hi)))
				continue;
			vec3 c = texelFetch(src, i, 0).rgb;
			float l = dot(c, lum);
			l *= smoothstep(1.5, 6., l);
			sum += l;
			hue += c*l;
		}
	return vec4(hue/max(dot(hue, lum), 1e-4), sqrt(sum/(3.1416*lit)));
}
vec3 starCross(vec4 star, vec2 o, float most)
{
	const vec3 lum = vec3(.2126, .7152, .0722);
	float texel = 1./(srcRegion.w*float(textureSize(src, 0).y));
	vec2 off = abs(o)/(.7*texel);
	vec2 arm = exp(-.5*off.yx*off.yx);
	if(max(arm.x, arm.y) < .002 || max(abs(o.x), abs(o.y)) > .32)
		return vec3(0.);
	const float ring[4] = float[4](.003, .011, .025, .045);
	const float area[4] = float[4](.000064, .00026, .0009, .0018);
	float lit = 0., whole = 0.;
	vec3 hue = vec3(0.);
	for(int i=0; i<4; i++)
	{
		float sum = 0., most = 0.;
		for(int j=0; j<12; j++)
		{
			float a = (float(j) + .5*float(i & 1))*.5235988;
			vec3 c = smoothSrc(star.xy + vec2(cos(a), sin(a))*ring[i]/vec2(aspect, 1.));
			float lc = dot(c, lum);
			float w = min(lc/max(most, 100.*star.z), 1.)*smoothstep(1.5, 6., lc);
			sum += w;
			most += w*w;
			hue += c/max(lc, 1e-4)*w*area[i];
		}
		lit += sum/12.*area[i];
		whole += most/max(sum, 1e-6)*area[i];
	}
	if(whole <= 0.)
		return vec3(0.);
	float shown = smoothstep(.5, .88, lit/whole);
	float small = smallStar(star.xy, 400.*star.z).a;
	float disc = small*texel;
	whole = mix(whole, 3.1416*disc*disc, 1. - smoothstep(1.6, 2.4, small));
	float len = min(.07 + 4.*sqrt(whole), .3);
	vec2 reach = pow(max(1. - abs(o)/len, 0.), vec2(2.5));
	float seen = whole/(whole + .00003);
	return hue/max(dot(hue, lum), 1e-9)*star.z*seen*shown*dot(arm, reach)*CROSS_STRENGTH;
}
void main()
{
	const vec3 lum = vec3(.2126, .7152, .0722);
	const int steps = 96;
	float shift = fract(52.9829189*fract(dot(gl_FragCoord.xy, vec2(.06711056, .00583715))));
	vec3 acc = vec3(0.);
	for(int k=0; k<2; k++)
	{
		if(sun[k].z <= 0.)
			continue;
		float most = brightest(sun[k].xy);
		float vis = smoothstep(visLevel.x, visLevel.y, most);
		if(vis <= 0.)
			continue;
		vec2 o = (vertUV - sun[k].xy)*vec2(aspect, 1.);
		float far = length(o);
		float span = min(1., .36/max(far, 1e-4));
		float full = max(most, 100.*sun[k].z);
		vec3 s = vec3(0.);
		vec2 side = vec2(-o.y, o.x)/max(far, 1e-4)*2.*min(SHAFT_SOFTNESS, far)/vec2(aspect, 1.);
		for(int i=0; i<steps; i++)
		{
			float u = (float(i) + shift)/float(steps);
			float t = 1. - span*u*u;
			vec2 p = mix(vertUV, sun[k].xy + side*(fract(float(i)*.618034 + shift) - .5), t);
			vec3 c = smoothSrc(p);
			float lc = dot(c, lum);
			vec2 q = (p - sun[k].xy)*vec2(aspect, 1.);
			float open = 1.;
			for(int j=0; j<4; j++)
			{
				if(j >= occCount)
					break;
				vec2 e = (p - occ[j].xy)*vec2(aspect, 1.);
				if(dot(e, e) < occ[j].w)
					open *= 1. - occluderUse(j);
			}
			s += 2.*u*open*c/max(lc, 1e-4)*min(2.2*lc/full, 1.)*smoothstep(1.5, 6., lc)*pow(.965, 40.*t)*exp(-dot(q, q)*sun[k].w);
		}
		s *= span/float(steps);
		acc += s*clampL*sun[k].z*vis*exp(-far*2.4)*SHAFT_STRENGTH;
	}
	for(int j=0; j<4; j++)
	{
		if(j >= occCount)
			break;
		vec2 o = (vertUV - occ[j].xy)*vec2(aspect, 1.);
		acc *= mix(1., smoothstep(occ[j].z*.97, occ[j].z*1.03, length(o)), occluderUse(j));
	}
	for(int k=0; k<2; k++)
	{
		if(sun[k].z > 0.)
			acc += starCross(sun[k], (vertUV - sun[k].xy)*vec2(aspect, 1.), brightest(sun[k].xy));
	}
	fragColor = vec4(acc, 1.);
}
)GLSL";

QByteArray smoothShaftSource(const QByteArray& source, int percent, int crossPercent, int softness, QString* why)
{
    // What the new main() relies on, and what the one it replaces is known by.
    static const char* const kOnce[] = {
        "uniform sampler2D", "sun[2];", "aspect;", "srcRegion;", "clampL;", "visLevel;", "occ[4];", "occCount;",
        "in vec2", "out vec4", "void main()", "(sun[k].xy - vertUV)/40.;",
        "fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233)))*43758.5453)", "i<40;", "decay *= .965;", "s/40.*",
    };
    for (const char* s : kOnce) {
        const int n = source.count(s);
        if (n != 1) {
            *why = QStringLiteral("the shader has \"%1\" %2 times, expected 1").arg(QLatin1String(s)).arg(n);
            return QByteArray();
        }
    }
    return source.left(source.indexOf("void main()")) +
           QByteArray(kShaftMain)
               .replace("SHAFT_STRENGTH", QByteArray::number(percent / 100.0, 'f', 2))
               .replace("SHAFT_SOFTNESS", QByteArray::number(softness * 0.00012, 'f', 5))
               .replace("CROSS_STRENGTH", QByteArray::number(crossPercent / 25.0, 'f', 2));
}

// The halo: the bloom's grid-bound steps replaced, at the same brightness. Each shader has its own edits.
struct TextEdit
{
    const char* from;
    const char* to;
};
// ExpPsfA.f.glsl and ExpPsfB.f.glsl shrink the picture by averaging blocks that don't overlap, so a star's light
// changes step as it crosses from one block into the next; here the blocks overlap (a tent twice as wide).
static const TextEdit kHaloA[] = {
        {"\tfloat o = float(n) - 1.;\n"
             "\tfor(int y=0; y<n; y++)\n"
             "\t\tfor(int x=0; x<n; x++)\n"
             "\t\t\tr += tx(q + (vec2(float(x), float(y))*2. - o)*t);\n"
             "\treturn r/float(n*n);",
         "\tfloat m = float(2*n), sum = 0.;\n"
             "\tfor(int y=0; y<2*n; y++)\n"
             "\t\tfor(int x=0; x<2*n; x++)\n"
             "\t\t{\n"
             "\t\t\tvec2 a = vec2(float(x), float(y))*2. - m + 1.;\n"
             "\t\t\tvec2 k = m - abs(a);\n"
             "\t\t\tr += tx(q + a*t)*k.x*k.y;\n"
             "\t\t\tsum += k.x*k.y;\n"
             "\t\t}\n"
             "\treturn r/sum;"}};
static const TextEdit kHaloB[] = {
        {"\t\t\tfloat o = float(n) - 1.;\n"
             "\t\t\tfor(int y=0; y<n; y++)\n"
             "\t\t\t\tfor(int x=0; x<n; x++)\n"
             "\t\t\t\t\tr += fetch(p + vec2(float(x), float(y))*2. - o, inv);\n"
             "\t\t\tr /= float(n*n);",
         "\t\t\tfloat m = float(2*n), sum = 0.;\n"
             "\t\t\tfor(int y=0; y<2*n; y++)\n"
             "\t\t\t\tfor(int x=0; x<2*n; x++)\n"
             "\t\t\t\t{\n"
             "\t\t\t\t\tvec2 a = vec2(float(x), float(y))*2. - m + 1.;\n"
             "\t\t\t\t\tvec2 k = m - abs(a);\n"
             "\t\t\t\t\tr += fetch(p + a, inv)*k.x*k.y;\n"
             "\t\t\t\t\tsum += k.x*k.y;\n"
             "\t\t\t\t}\n"
             "\t\t\tr /= sum;"}};
// ExpPsfUp.f.glsl stretches the eighth-size sum to half size with plain bilinear reads; here a cubic B-spline.
static const TextEdit kHaloUp[] = {
        {"void main()\n"
             "{\n"
             ,
         "vec3 smoothSrc(vec2 p)\n"
             "{\n"
             "\tvec2 size = vec2(textureSize(src, 0));\n"
             "\tvec2 x = p*size - .5;\n"
             "\tvec2 f = fract(x);\n"
             "\tx -= f;\n"
             "\tvec2 w1 = (4. + f*f*(3.*f - 6.))/6., w3 = f*f*f/6.;\n"
             "\tvec2 g0 = (1. - f)*(1. - f)*(1. - f)/6. + w1, g1 = 1. - g0;\n"
             "\tvec2 a = (x - .5 + w1/g0)/size, b = (x + 1.5 + w3/g1)/size;\n"
             "\treturn (texture(src, a).rgb*g0.x + texture(src, vec2(b.x, a.y)).rgb*g1.x)*g0.y\n"
             "\t\t+ (texture(src, vec2(a.x, b.y)).rgb*g0.x + texture(src, b).rgb*g1.x)*g1.y;\n"
             "}\n"
             "void main()\n"
             "{\n"
             },
        {"\tvec3 r = texture(src, vertUV).rgb*gain.y;",
         "\tvec3 r = smoothSrc(vertUV)*gain.y;"}};

template <int N>
static QByteArray editText(const QByteArray& source, const TextEdit (&edits)[N], QString* why)
{
    QByteArray out = source;
    for (const TextEdit& e : edits) {
        const int n = out.count(e.from);
        if (n != 1) {
            *why = QStringLiteral("the shader has \"%1\" %2 times, expected 1")
                       .arg(QString::fromLatin1(e.from).simplified().left(60)).arg(n);
            return QByteArray();
        }
        out.replace(e.from, e.to);
    }
    return out;
}

QByteArray steadyHaloSource(const QString& shader, const QByteArray& source, QString* why)
{
    if (shader == QLatin1String("ExpPsfA.f.glsl"))
        return editText(source, kHaloA, why);
    if (shader == QLatin1String("ExpPsfB.f.glsl"))
        return editText(source, kHaloB, why);
    if (shader == QLatin1String("ExpPsfUp.f.glsl"))
        return editText(source, kHaloUp, why);
    *why = shader + QStringLiteral(" isn't one of the halo's shaders");
    return QByteArray();
}

QByteArray streakSource(const QByteArray& source, int percent, QString* why)
{
    const QByteArray end = ")*streakGain;";
    const int n = source.count(end);
    if (n != 1) {
        *why = QStringLiteral("the shader has \"%1\" %2 times, expected 1").arg(QString::fromLatin1(end)).arg(n);
        return QByteArray();
    }
    return QByteArray(source).replace(end, ")*(streakGain*" + QByteArray::number(percent / 100.0, 'f', 2) + ");");
}

QByteArray wispCallSite(const WispLayout& l, quint32 target)
{
    QByteArray b = QByteArray::fromHex("b901000000"        // mov ecx,1
                                       "4889442448"       // mov [rsp+0x48],rax
                                       "48899c24b0010000"); // mov [rsp+0x1b0],rbx
    b.append(char(0xe8));                                   // call AuGLSLHoldSource
    put32(b, qint32(qint64(target) - qint64(l.callRva + 5)));
    b.append(QByteArray::fromHex("488d8424b0010000"));      // lea rax,[rsp+0x1b0]
    return b;
}

QByteArray steadyWispSource(const QByteArray& source, QString* why)
{
    const QByteArray line = "gl_Position = pmv*vec4(w, 1.);";
    const int n = source.count(line);
    if (n != 1) {
        *why = QStringLiteral("the shader has \"%1\" %2 times, expected 1").arg(QString::fromLatin1(line)).arg(n);
        return QByteArray();
    }
    return QByteArray(source).replace(line, line + "\n\tgl_Position.z = min(gl_Position.z, gl_Position.w);");
}

namespace {
// The shader table and the game's function that fills it; the same two for every redirected call.
void (*s_gameHold)(bool) = nullptr;
QHash<QString, QByteArray>* s_sources = nullptr;

// What became of one shader. The render thread is the GUI thread, so the log reads `why` where it is written.
struct ShaderEdit
{
    volatile long changed = 0;
    volatile long left = 0;
    QString why;
};

// After the game has loaded the table: replaces its `name` with edit(its text).
template <class Edit>
void editShader(const QString& name, ShaderEdit* s, Edit&& edit)
{
    bool ok = false;
    try {
        auto it = s_sources->find(name);
        if (it == s_sources->end()) {
            s->why = name + QStringLiteral(" isn't among the game's shaders");
        } else {
            const QByteArray text = edit(qUncompress(*it), &s->why);
            if (!text.isEmpty()) {
                *it = qCompress(text);
                ok = true;
            }
        }
    } catch (...) { // out of memory: the entry is still the game's
    }
    atomicInc(ok ? &s->changed : &s->left);
}

// Points the pinned `call AuGLSLHoldSource` at base+callRva to `target`, through a jump near the client's code.
// `site` is the pinned bytes, `before` of them ahead of the call.
bool redirectHold(quintptr base, quint32 funcRva, int funcSize, quint32 callRva, int before, const QByteArray& site,
                  const ShaftLayout& l, void (*target)(bool), const char* name, GuardState* state, PatchWriteFn write)
{
    state->installed = false;
    const int siteAt = int(callRva) - before - int(funcRva);
    if (funcSize <= 0 || funcSize > 0x10000 || siteAt < 0 || siteAt + site.size() > funcSize) {
        state->why = QStringLiteral("can't size %1, or the pinned call isn't inside it").arg(QLatin1String(name));
        return false;
    }
    const QByteArray code(reinterpret_cast<const char*>(base + funcRva), funcSize);
    if (code.mid(siteAt, site.size()) != site || code.count(site) != 1) {
        state->why = QStringLiteral("the AuGLSLHoldSource call in %1 isn't the pinned instructions "
                                    "(already patched, or another build)").arg(QLatin1String(name));
        return false;
    }
    const quintptr callAt = base + callRva;
    const codepatch::NearBlock block = codepatch::allocNear(callAt);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for the jump");
        return false;
    }
    QByteArray thunk = QByteArray::fromHex("ff2500000000"); // jmp [rip+0]; dq target
    const quint64 fn = quint64(reinterpret_cast<quintptr>(target));
    thunk.append(reinterpret_cast<const char*>(&fn), 8);
    std::memcpy(block.code, thunk.constData(), size_t(thunk.size()));
    qint32 rel = 0;
    if (!codepatch::rel32(callAt, 5, reinterpret_cast<quintptr>(block.code), &rel)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("the hook's jump is out of call range");
        return false;
    }
    if (!codepatch::finishCode(block)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make the hook's jump executable");
        return false;
    }
    s_gameHold = reinterpret_cast<void (*)(bool)>(base + l.holdRva);
    s_sources = reinterpret_cast<QHash<QString, QByteArray>*>(base + l.sourcesRva);
    QByteArray newOp;
    put32(newOp, rel);
    QString why;
    if (!write(callAt + 1, site.mid(before + 1, 4), newOp, &why)) {
        codepatch::freeNear(block);
        state->why = why;
        return false;
    }
    state->installed = true;
    state->why = why; // empty, or the note that the page protection wasn't put back
    return true;
}
} // namespace

namespace shafts {
namespace {
ShaderEdit s_edit, s_streaks, s_halo;
ShaftOptions s_options;
} // namespace

void hold(bool load)
{
    s_gameHold(load);
    if (!load)
        return;
    if (s_options.smooth)
        editShader(QStringLiteral("ExpShafts.f.glsl"), &s_edit, [](const QByteArray& text, QString* why) {
            return smoothShaftSource(text, s_options.shaftPercent, s_options.crossPercent, s_options.softness, why);
        });
    if (s_options.streakPercent != 100)
        editShader(QStringLiteral("ExpPsfUp.f.glsl"), &s_streaks, [](const QByteArray& text, QString* why) {
            return streakSource(text, s_options.streakPercent, why);
        });
    if (s_options.steadyHalo)
        for (const char* name : {"ExpPsfA.f.glsl", "ExpPsfB.f.glsl", "ExpPsfUp.f.glsl"})
            editShader(QLatin1String(name), &s_halo, [name](const QByteArray& text, QString* why) {
                return steadyHaloSource(QLatin1String(name), text, why);
            });
}

volatile long* smoothedCounter()
{
    return &s_edit.changed;
}

volatile long* leftCounter()
{
    return &s_edit.left;
}

QString leftWhy()
{
    return s_edit.why;
}

volatile long* streakCounter()
{
    return &s_streaks.changed;
}

volatile long* streakLeftCounter()
{
    return &s_streaks.left;
}

QString streakLeftWhy()
{
    return s_streaks.why;
}

volatile long* haloCounter()
{
    return &s_halo.changed;
}

volatile long* haloLeftCounter()
{
    return &s_halo.left;
}

QString haloLeftWhy()
{
    return s_halo.why;
}
} // namespace shafts

bool installShaftSmoothing(quintptr base, const ShaftLayout& l, int readySize, const ShaftOptions& options,
                           GuardState* state, PatchWriteFn write)
{
    shafts::s_options = options;
#ifdef __linux__
    if (l.callRva == 0) {
        if (readySize <= 0 || readySize > 0x10000) {
            state->installed = false;
            state->why = QStringLiteral("can't size AuExpPost::Ready");
            return false;
        }
        const QByteArray code(reinterpret_cast<const char*>(base + l.readyRva), readySize);
        const QByteArray movTrue = QByteArray::fromHex("bf01000000");
        QVector<int> matches;
        for (int i = 0; i + 5 <= code.size(); ++i) {
            if (quint8(code.at(i)) != 0xe8)
                continue;
            qint32 rel = 0;
            std::memcpy(&rel, code.constData() + i + 1, 4);
            if (qint64(l.readyRva) + i + 5 + rel != qint64(l.holdRva))
                continue;
            if (i >= 5 && code.mid(i - 5, 5) == movTrue)
                matches.append(i);
        }
        if (matches.size() != 1) {
            state->installed = false;
            state->why = QStringLiteral("found %1 AuGLSLHoldSource(true) call(s) in AuExpPost::Ready, expected 1")
                             .arg(matches.size());
            return false;
        }
        const int off = matches.first();
        ShaftLayout resolved = l;
        resolved.callRva = l.readyRva + quint32(off);
        return redirectHold(base, resolved.readyRva, readySize, resolved.callRva, 5, code.mid(off - 5, 10),
                            resolved, &shafts::hold, "AuExpPost::Ready", state, write);
    }
    return redirectHold(base, l.readyRva, readySize, l.callRva, 5, shaftCallSite(l, l.holdRva), l,
                        &shafts::hold, "AuExpPost::Ready", state, write);
#else
    return redirectHold(base, l.readyRva, readySize, l.callRva, kShaftSiteBefore, shaftCallSite(l, l.holdRva), l,
                        &shafts::hold, "AuExpPost::Ready", state, write);
#endif
}

namespace wisps {
namespace {
ShaderEdit s_edit;
} // namespace

void hold(bool load)
{
    s_gameHold(load);
    if (load)
        editShader(QStringLiteral("ExpWisp.v.glsl"), &s_edit, steadyWispSource);
}

volatile long* steadiedCounter()
{
    return &s_edit.changed;
}

volatile long* leftCounter()
{
    return &s_edit.left;
}

QString leftWhy()
{
    return s_edit.why;
}
} // namespace wisps

bool installWispFix(quintptr base, const WispLayout& w, const ShaftLayout& l, int drawSize, GuardState* state,
                    PatchWriteFn write)
{
#ifdef __linux__
    if (w.callRva == 0) {
        if (drawSize <= 0 || drawSize > 0x10000) {
            state->installed = false;
            state->why = QStringLiteral("can't size AuExpParticles::Draw");
            return false;
        }
        const QByteArray code(reinterpret_cast<const char*>(base + w.drawRva), drawSize);
        const QByteArray movTrue = QByteArray::fromHex("bf01000000");
        const QByteArray xorEdi = QByteArray::fromHex("31ff");
        QVector<QPair<int, int>> matches; // (callOff, movTrueOff)
        for (int i = 0; i + 5 <= code.size(); ++i) {
            if (quint8(code.at(i)) != 0xe8)
                continue;
            qint32 rel = 0;
            std::memcpy(&rel, code.constData() + i + 1, 4);
            if (qint64(w.drawRva) + i + 5 + rel != qint64(l.holdRva))
                continue;
            const int lo = qMax(0, i - 36);
            int found = -1;
            for (int k = i - 5; k >= lo; --k) {
                if (code.mid(k, 2) == xorEdi)
                    break;
                if (code.mid(k, 5) == movTrue) {
                    found = k;
                    break;
                }
            }
            if (found >= 0) {
                const QByteArray between = code.mid(found + 5, i - (found + 5));
                if (!between.contains(char(0xe8)) && !between.contains(char(0xc3)))
                    matches.append({i, found});
            }
        }
        if (matches.size() != 1) {
            state->installed = false;
            state->why = QStringLiteral("found %1 AuGLSLHoldSource(true) call(s) in AuExpParticles::Draw, expected 1")
                             .arg(matches.size());
            return false;
        }
        const int off = matches.first().first;
        const int before = off - matches.first().second;
        return redirectHold(base, w.drawRva, drawSize, w.drawRva + quint32(off), before,
                            code.mid(matches.first().second, before + 5), l, &wisps::hold, "AuExpParticles::Draw",
                            state, write);
    }
    QByteArray expect(1, char(0xe8));
    put32(expect, qint32(qint64(l.holdRva) - qint64(w.callRva + 5)));
    return redirectHold(base, w.drawRva, drawSize, w.callRva, 0, expect, l, &wisps::hold, "AuExpParticles::Draw",
                        state, write);
#else
    return redirectHold(base, w.drawRva, drawSize, w.callRva, kWispSiteBefore, wispCallSite(w, l.holdRva), l,
                        &wisps::hold, "AuExpParticles::Draw", state, write);
#endif
}

QByteArray cloudNoiseReadySite(const CloudNoiseLayout& l, quint32 noiseTarget)
{
    QByteArray b = QByteArray::fromHex("488b8328010000"   // mov rax,[rbx+0x128]
                                       "488d9348060000"   // lea rdx,[rbx+0x648]
                                       "b901000000"       // mov ecx,1
                                       "488b4050"         // mov rax,[rax+0x50]
                                       "ff5018"           // call [rax+0x18]      (glGen*(1, &this->+0x648))
                                       "4889d9");         // mov rcx,rbx
    b.append(char(0xe8));                                 // call CreateCloudNoise
    put32(b, qint32(qint64(noiseTarget) - qint64(l.readyCallRva + 5)));
    b.append(QByteArray::fromHex("4889d9"));              // mov rcx,rbx
    b.append(char(0xe8));                                 // call CreateBlueNoise
    put32(b, qint32(qint64(l.createBlueRva) - qint64(l.readyCallRva + 13)));
    return b;
}

QVector<CloudNoiseRead> cloudNoiseReads(const CloudNoiseLayout& l)
{
    return {
        // SetCommon: glUniform1i(texWx2, 11) returns; then mov rax,[rsi+0x128]; mov ecx,GL_TEXTURE12;
        // mov r13d,[rsi+0x640]; the glActiveTexture and glBindTexture(GL_TEXTURE_3D, r13d) follow.
        {"SetCommon", l.setCommonRva, l.setCommonSiteRva, QByteArray::fromHex(l.setCommonBefore),
         QByteArray::fromHex("488b8628010000" "b9cc840000" "448bae40060000"), VolReg::Rsi},
        // DrawNebulaFog: BindTexture(...) returns; then mov eax,[r12+0x640].
        {"DrawNebulaFog", l.nebulaRva, l.nebulaSiteRva, QByteArray::fromHex(l.nebulaBefore),
         QByteArray::fromHex("418b842440060000"), VolReg::R12},
        // DrawWormhole: BindTexture(...) returns; then mov rax,[rbx+0x128]; mov r14d,[rbx+0x640].
        {"DrawWormhole", l.wormholeRva, l.wormholeSiteRva, QByteArray::fromHex(l.wormholeBefore),
         QByteArray::fromHex("488b8328010000" "448bb340060000"), VolReg::Rbx},
    };
}

QByteArray cloudNoiseCreateMark()
{
    return QByteArray::fromHex("488d9340060000");
}

CloudNoiseGl openGl32Functions()
{
    CloudNoiseGl gl;
#ifdef _WIN32
    HMODULE m = LoadLibraryW(L"opengl32.dll"); // the system's; the client loads it for its own GL anyway
    if (!m)
        return gl;
    gl.getIntegerv = reinterpret_cast<void (*)(unsigned, int*)>(reinterpret_cast<void*>(GetProcAddress(m, "glGetIntegerv")));
    gl.bindTexture = reinterpret_cast<void (*)(unsigned, unsigned)>(reinterpret_cast<void*>(GetProcAddress(m, "glBindTexture")));
    gl.pixelStorei = reinterpret_cast<void (*)(unsigned, int)>(reinterpret_cast<void*>(GetProcAddress(m, "glPixelStorei")));
#endif
    return gl;
}

namespace cloudnoise {
namespace {
// Objects whose Ready reached the noise and left it for later. Only the render thread touches this (Ready and
// the three reads all run inside paintGL).
struct Owed
{
    quintptr self = 0;
    quint32 gate = 0; // the object's +0x648 name when Ready reached the noise
};
Owed s_owed[8];
void (*s_create)(void*) = nullptr;
CloudNoiseGl s_gl;
volatile long s_skipped = 0;
volatile long s_built = 0;

quint32 rd32(const void* p)
{
    quint32 v;
    std::memcpy(&v, p, 4);
    return v;
}

int slotOf(quintptr self)
{
    for (int i = 0; i < 8; ++i)
        if (s_owed[i].self == self)
            return i;
    return -1;
}

#ifdef _WIN32
void reset(void (*create)(void*), const CloudNoiseGl& gl)
{
    for (Owed& o : s_owed)
        o = Owed();
    s_create = create;
    s_gl = gl;
}
#endif
} // namespace

void owed(void* self)
{
    const quintptr p = reinterpret_cast<quintptr>(self);
    const quint32 gate = rd32(reinterpret_cast<const quint8*>(self) + kVolGateNameOffset);
    int slot = slotOf(p);
    if (slot < 0)
        slot = slotOf(0);
    if (gate == 0 || slot < 0) {
        s_create(self); // can't tell this object apart later: build it now, as the game does
        return;
    }
    s_owed[slot].self = p;
    s_owed[slot].gate = gate;
    atomicInc(&s_skipped);
}

void ensure(void* self)
{
    const auto* p = reinterpret_cast<const quint8*>(self);
    if (rd32(p + kVolNoiseTexOffset) != 0)
        return;
    const int slot = slotOf(reinterpret_cast<quintptr>(self));
    if (slot < 0)
        return; // Ready never reached the noise for this object: the game would read 0 here too
    const quint32 gate = rd32(p + kVolGateNameOffset);
    const bool same = gate != 0 && gate == s_owed[slot].gate;
    s_owed[slot] = Owed();
    if (!same)
        return; // a new object at a freed one's address, whose own Ready hasn't reached the noise
    // CreateCloudNoise binds its texture to GL_TEXTURE_3D on the active unit and sets GL_UNPACK_ALIGNMENT to 1;
    // inside Ready the game put the binding back itself. Here the hook keeps both as they were.
    int tex3d = 0, align = 4;
    s_gl.getIntegerv(0x806a, &tex3d); // GL_TEXTURE_BINDING_3D
    s_gl.getIntegerv(0x0cf5, &align); // GL_UNPACK_ALIGNMENT
    s_create(self);
    s_gl.bindTexture(0x806f, unsigned(tex3d)); // GL_TEXTURE_3D
    s_gl.pixelStorei(0x0cf5, align);
    atomicInc(&s_built);
}

volatile long* skippedCounter()
{
    return &s_skipped;
}

volatile long* builtCounter()
{
    return &s_built;
}
} // namespace cloudnoise

#ifdef _WIN32
namespace {
QByteArray nops(int n)
{
    static const char* const k[] = {"", "90", "6690", "0f1f00", "0f1f4000", "0f1f440000", "660f1f440000",
                                    "0f1f8000000000", "0f1f840000000000", "660f1f840000000000"};
    QByteArray b;
    while (n > 0) {
        const int take = n > 9 ? 9 : n;
        b.append(QByteArray::fromHex(k[take]));
        n -= take;
    }
    return b;
}

// The unwind data for each read's slow path (push rbp; mov rbp,rsp; then a frame on rbp), so an exception or a
// crash report inside CreateCloudNoise walks the stack as it would through Ready. Version 1, prolog 4 bytes,
// 2 codes, frame register rbp at offset 0: SET_FPREG at 4, PUSH_NONVOL rbp at 1.
const quint8 kSlowUnwind[8] = {0x01, 0x04, 0x02, 0x05, 0x04, 0x03, 0x01, 0x50};
} // namespace
#endif

bool installCloudNoiseSkip(quintptr base, const CloudNoiseLayout& l, const int sizes[6], const CloudNoiseGl& gl,
                           GuardState* state, PatchWriteFn write)
{
#ifndef _WIN32
    Q_UNUSED(base);
    Q_UNUSED(l);
    Q_UNUSED(sizes);
    Q_UNUSED(gl);
    Q_UNUSED(write);
    state->installed = false;
    state->why = QStringLiteral("skipCloudNoise is Windows-only");
    return false;
#else
    state->installed = false;
    for (int i = 0; i < 6; ++i)
        if (sizes[i] <= 0 || sizes[i] > 0x10000) {
            state->why = QStringLiteral("can't size the AuVolClouds functions");
            return false;
        }
    if (!gl.getIntegerv || !gl.bindTexture || !gl.pixelStorei) {
        state->why = QStringLiteral("opengl32.dll's glGetIntegerv, glBindTexture or glPixelStorei isn't there");
        return false;
    }
    auto bytes = [&](quint32 rva, int n) { return QByteArray(reinterpret_cast<const char*>(base + rva), n); };

    // Ready: the pinned bytes, the only call to CreateCloudNoise.
    const int readyAt = int(l.readyCallRva) - kCloudNoiseReadyBefore - int(l.readyRva);
    if (readyAt < 0 || readyAt + kCloudNoiseReadySiteSize > sizes[0]) {
        state->why = QStringLiteral("the pinned call isn't inside AuVolClouds::Ready");
        return false;
    }
    const QByteArray ready = bytes(l.readyRva, sizes[0]);
    if (ready.mid(readyAt, kCloudNoiseReadySiteSize) != cloudNoiseReadySite(l, l.createNoiseRva)) {
        state->why = QStringLiteral("the CreateCloudNoise call in Ready isn't the pinned instructions (already patched, "
                                    "or another build)");
        return false;
    }
    if (callsTo(ready, l.readyRva, l.createNoiseRva) != 1) {
        state->why = QStringLiteral("Ready calls CreateCloudNoise %1 times, expected 1")
                         .arg(callsTo(ready, l.readyRva, l.createNoiseRva));
        return false;
    }
    if (countBytes(bytes(l.createNoiseRva, sizes[1]), cloudNoiseCreateMark()) != 1) {
        state->why = QStringLiteral("CreateCloudNoise doesn't name the texture at +0x640 once");
        return false;
    }
    // The three reads.
    const QVector<CloudNoiseRead> reads = cloudNoiseReads(l);
    const int funcSize[3] = {sizes[3], sizes[4], sizes[5]};
    for (int i = 0; i < reads.size(); ++i) {
        const CloudNoiseRead& r = reads[i];
        const int at = int(r.siteRva) - int(r.funcRva);
        if (r.before.isEmpty() || at - r.before.size() < 0 || at + r.original.size() > funcSize[i]) {
            state->why = QStringLiteral("the pinned read isn't inside %1").arg(QLatin1String(r.name));
            return false;
        }
        const QByteArray fn = bytes(r.funcRva, funcSize[i]);
        if (fn.mid(at - r.before.size(), r.before.size() + r.original.size()) != r.before + r.original) {
            state->why = QStringLiteral("the noise read in %1 isn't the pinned instructions (already patched, or "
                                        "another build)").arg(QLatin1String(r.name));
            return false;
        }
        if (countBytes(fn, r.original) != 1) {
            state->why = QStringLiteral("the noise read occurs %1 times in %2, expected 1")
                             .arg(countBytes(fn, r.original)).arg(QLatin1String(r.name));
            return false;
        }
    }

    const quintptr readyCall = base + l.readyCallRva;
    const codepatch::NearBlock block = codepatch::allocNear(readyCall);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for the fix");
        return false;
    }
    const quintptr code = reinterpret_cast<quintptr>(block.code);
    bool ok = true;
    auto rel = [&](QByteArray& b, quintptr from, int len, quintptr to) {
        qint32 r = 0;
        ok = ok && codepatch::rel32(from, len, to, &r);
        put32(b, r);
    };
    auto abs64 = [](QByteArray& b, const void* p) {
        const quint64 v = quint64(reinterpret_cast<quintptr>(p));
        b.append(reinterpret_cast<const char*>(&v), 8);
    };

    // Ready's call goes to: jmp [rip+0]; dq cloudnoise::owed (rcx is still the object).
    QByteArray thunk = QByteArray::fromHex("ff2500000000");
    abs64(thunk, reinterpret_cast<const void*>(&cloudnoise::owed));
    std::memcpy(block.code, thunk.constData(), size_t(thunk.size()));
    QByteArray readyNew;
    rel(readyNew, readyCall, 5, code);
    const QByteArray readyOld = ready.mid(readyAt + kCloudNoiseReadyBefore + 1, 4);

    // Each read: fast: cmp dword [self+0x640],0; je slow; replay: <original>; ret
    //            slow: push rbp; mov rbp,rsp; and rsp,-16; sub rsp,0x20; mov rcx,self; mov rax,ensure; call rax;
    //                  mov rsp,rbp; pop rbp; jmp replay
    struct Built
    {
        quintptr at;
        QByteArray oldBytes, newBytes;
    };
    QVector<Built> sites;
    auto* table = reinterpret_cast<RUNTIME_FUNCTION*>(block.data);
    std::memcpy(block.data + 0x80, kSlowUnwind, sizeof kSlowUnwind);
    quintptr at = code + 0x10;
    for (int i = 0; i < reads.size(); ++i) {
        const CloudNoiseRead& r = reads[i];
        const char* cmp = r.self == VolReg::Rsi ? "83be4006000000" : r.self == VolReg::Rbx ? "83bb4006000000"
                                                                                           : "4183bc244006000000";
        const char* movRcx = r.self == VolReg::Rsi ? "4889f1" : r.self == VolReg::Rbx ? "4889d9" : "4c89e1";
        QByteArray stub = QByteArray::fromHex(cmp);
        const int jeAt = stub.size();
        stub.append(QByteArray::fromHex("0f8400000000"));
        const int replayAt = stub.size();
        stub.append(r.original);
        stub.append(char(0xc3));
        const int slowAt = stub.size();
        stub.append(QByteArray::fromHex("554889e54883e4f04883ec20"));
        stub.append(QByteArray::fromHex(movRcx));
        stub.append(QByteArray::fromHex("48b8"));
        abs64(stub, reinterpret_cast<const void*>(&cloudnoise::ensure));
        stub.append(QByteArray::fromHex("ffd04889ec5d"));
        stub.append(char(0xe9));
        rel(stub, at + quintptr(stub.size()) - 1, 5, at + quintptr(replayAt));
        const int slowEnd = stub.size();
        QByteArray je;
        rel(je, at + quintptr(jeAt), 6, at + quintptr(slowAt));
        stub.replace(jeAt + 2, 4, je);
        std::memcpy(reinterpret_cast<void*>(at), stub.constData(), size_t(stub.size()));
        table[i].BeginAddress = DWORD(at + quintptr(slowAt) - code);
        table[i].EndAddress = DWORD(at + quintptr(slowEnd) - code);
        table[i].UnwindData = DWORD(0x1000 + 0x80);

        Built b;
        b.at = base + r.siteRva;
        b.oldBytes = r.original;
        b.newBytes = QByteArray(1, char(0xe8));
        rel(b.newBytes, b.at, 5, at);
        b.newBytes.append(nops(r.original.size() - 5));
        sites.append(b);
        at += quintptr((stub.size() + 15) & ~15);
    }
    if (!ok) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("the fix's code is out of jump range");
        return false;
    }
    if (!RtlAddFunctionTable(table, DWORD(reads.size()), DWORD64(code))) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't register the fix's unwind data");
        return false;
    }
    if (!codepatch::finishCode(block)) {
        RtlDeleteFunctionTable(table);
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make the fix's code executable");
        return false;
    }
    cloudnoise::reset(reinterpret_cast<void (*)(void*)>(base + l.createNoiseRva), gl);

    // The reads first (harmless alone: the noise is still built in Ready), Ready's call last.
    sites.append(Built{readyCall + 1, readyOld, readyNew});
    QStringList notes;
    for (int i = 0; i < sites.size(); ++i) {
        QString why;
        if (write(sites[i].at, sites[i].oldBytes, sites[i].newBytes, &why)) {
            if (!why.isEmpty())
                notes.append(why);
            continue;
        }
        bool allUndone = true;
        for (int k = 0; k < i; ++k) {
            QString undoWhy;
            if (!write(sites[k].at, sites[k].newBytes, sites[k].oldBytes, &undoWhy))
                allUndone = false;
        }
        if (allUndone) {
            RtlDeleteFunctionTable(table);
            codepatch::freeNear(block);
            state->why = why;
            return false;
        }
        state->fired = cloudnoise::skippedCounter();
        state->installed = true;
        state->why = QStringLiteral("partially installed: %1, and an earlier site couldn't be put back, so the "
                                    "fix's code is kept").arg(why);
        return true;
    }
    state->fired = cloudnoise::skippedCounter();
    state->installed = true;
    state->why = notes.join(QStringLiteral("; "));
    return true;
#endif
}

void nebulaSectorFor(const double loc[3], double out[3])
{
    for (int axis = 0; axis < 3; ++axis) {
        out[axis] = loc[axis];
        for (int step = -10; step <= 10; step += 10)
            if (int((loc[axis] + step) / 10.) % 3 == 0)
                out[axis] = loc[axis] + step;
    }
}

bool seedHasNebula(quint32 seed)
{
    const quint32 next = seed * 0x41c64e6du + 0x3039u; // AuDice's generator
    return next >= 0x80000000u;                        // 1 + int(2 * next / 2^32) == 2
}

bool shouldKeepOnline(int runMode, bool appActive, bool inDesigner)
{
    // 5 single-user, 6 single-user designer (AuApp +0x40); online the scene server keeps you online.
    return (runMode == 5 || runMode == 6) && !appActive && inDesigner;
}

bool controlBlocksKeepOnline(bool hasControl, int state)
{
    return hasControl && state != 0;
}

bool checkModelRunForKeepOnline(const QByteArray& code, quint32 codeRva, quint32 syncAtomCountRva,
                                quint32 setOnLineRva, quint32 parentControlRva, QString* why)
{
    if (countCallsTo(code, codeRva, syncAtomCountRva) != 1 || countBytes(code, QByteArray::fromHex("83f863")) < 1) {
        *why = QStringLiteral("AuModel::run's SyncAtomCount gate isn't as checked");
        return false;
    }
#ifdef __linux__
    const QByteArray timeStore = QByteArray::fromHex("4889442458"); // mov [rsp+0x58],rax
    const QByteArray tail = QByteArray::fromHex("4889442438" "4885c0" "740b" "8b501c" "85d2" "0f85");
#else
    const QByteArray timeStore = QByteArray::fromHex("4889842498000000"); // mov [rsp+0x98],rax
    // mov [rsp+0x60],rax; test rax,rax; je +0x0b; mov edx,[rax+0x1c]; test edx,edx; jne rel32
    const QByteArray tail = QByteArray::fromHex("4889442460" "4885c0" "740b" "8b501c" "85d2" "0f85");
#endif
    if (countCallsTo(code, codeRva, setOnLineRva) != 1 || countBytes(code, timeStore) < 1) {
        *why = QStringLiteral("AuModel::run's SetOnLine call isn't as checked");
        return false;
    }
    const QVector<int> sites = callSitesFollowedBy(code, codeRva, parentControlRva, tail);
    bool ok = sites.size() == 1;
    if (ok) {
        const int relAt = sites[0] + 5 + tail.size();
        ok = relAt + 4 <= code.size();
        if (ok) {
            qint32 rel;
            std::memcpy(&rel, code.constData() + relAt, 4);
            const qint64 target = qint64(relAt) + 4 + rel; // offset into the function
            ok = target >= 0 && target < code.size();
        }
    }
    if (!ok) {
        *why = QStringLiteral("AuModel::run's ParentControlAtom state test isn't as checked");
        return false;
    }
    why->clear();
    return true;
}

bool designerExitBlocked(int runState)
{
    return runState == 5 || runState == 6;
}

bool isSamplerViewClass(const char* className)
{
    if (!className)
        return false;
    return std::strcmp(className, "AuDesignerView") == 0 || std::strcmp(className, "AuClientView") == 0;
}

namespace designerExit {
namespace {
std::atomic<bool> s_live{false};
const volatile int* s_runState = nullptr;
void (*s_exit)(void*) = nullptr;
volatile long s_blocked = 0;
volatile long s_passed = 0;
} // namespace

void gate(void* person)
{
    const volatile int* rs = s_runState;
    if (s_live.load(std::memory_order_acquire) && rs && designerExitBlocked(*rs)) {
        atomicInc(&s_blocked);
        return;
    }
    atomicInc(&s_passed);
    if (s_exit)
        s_exit(person);
}

void configure(bool live, const volatile int* runState, void (*exitFn)(void*))
{
    s_live.store(false, std::memory_order_release);
    s_runState = runState;
    s_exit = exitFn;
    s_live.store(live, std::memory_order_release);
}

bool live()
{
    return s_live.load(std::memory_order_acquire);
}

volatile long* blockedCounter() { return &s_blocked; }
volatile long* passedCounter() { return &s_passed; }
} // namespace designerExit

bool installDesignerExitGate(quintptr base, const DesignerExitTarget& t, const volatile int* runState,
                             GuardState* state, PatchWriteFn write)
{
    state->installed = false;
    if (!t.tockRva || !t.exitRva || t.tockSize <= 0 || t.tockSize > 0x10000) {
        state->why = QStringLiteral("DaPerson::Tock or DesignEnvironmentExit target isn't valid");
        return false;
    }
    if (!runState) {
        state->why = QStringLiteral("can't read the game's run state");
        return false;
    }
    const QByteArray fn(reinterpret_cast<const char*>(base + t.tockRva), t.tockSize);
    QVector<int> callOffsets;
    int jmpCount = 0;
    for (int i = 0; i + 5 <= fn.size(); ++i) {
        const quint8 op = quint8(fn.at(i));
        if (op != 0xe8 && op != 0xe9)
            continue;
        qint32 rel = 0;
        std::memcpy(&rel, fn.constData() + i + 1, 4);
        if (qint64(t.tockRva) + i + 5 + rel == qint64(t.exitRva)) {
            if (op == 0xe8)
                callOffsets.append(i);
            else
                ++jmpCount;
        }
    }
    if (callOffsets.size() != 1 || jmpCount != 0) {
        state->why = QStringLiteral("DaPerson::Tock reaches DesignEnvironmentExit via %1 call(s) and %2 jmp(s), "
                                    "expected 1 call and 0 jmps")
                         .arg(callOffsets.size()).arg(jmpCount);
        return false;
    }
    const quintptr callAt = base + t.tockRva + quintptr(callOffsets.first());
    const codepatch::NearBlock block = codepatch::allocNear(callAt);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for the jump");
        return false;
    }
    QByteArray thunk = QByteArray::fromHex("ff2500000000");
    const quint64 gateAddr = quint64(reinterpret_cast<quintptr>(&designerExit::gate));
    thunk.append(reinterpret_cast<const char*>(&gateAddr), 8);
    std::memcpy(block.code, thunk.constData(), size_t(thunk.size()));
    qint32 rel = 0;
    if (!codepatch::rel32(callAt, 5, reinterpret_cast<quintptr>(block.code), &rel)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("the hook's jump is out of call range");
        return false;
    }
    if (!codepatch::finishCode(block)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make the hook's jump executable");
        return false;
    }
    const QByteArray oldOp(reinterpret_cast<const char*>(callAt + 1), 4);
    QByteArray newOp;
    put32(newOp, rel);
    auto* origExit = reinterpret_cast<void (*)(void*)>(base + t.exitRva);
    designerExit::configure(false, runState, origExit);
    QString why;
    if (!write(callAt + 1, oldOp, newOp, &why)) {
        codepatch::freeNear(block);
        state->why = why;
        return false;
    }
    designerExit::configure(true, runState, origExit);
    state->fired = designerExit::blockedCounter();
    state->installed = true;
    state->why = why;
    return true;
}

namespace cloakPanel {
namespace {
std::atomic<bool> s_live{false};
void (*s_orig)(void*, const void*) = nullptr;
CloakPanelTarget s_off{};
volatile long s_copied = 0;
} // namespace

void copyCtor(void* self, const void* rhs)
{
    if (s_orig)
        s_orig(self, rhs);
    if (!s_live.load(std::memory_order_acquire) || !self || !rhs)
        return;
    auto* dst = static_cast<quint8*>(self);
    const auto* src = static_cast<const quint8*>(rhs);
    dst[s_off.cloakedOffset] = src[s_off.cloakedOffset];
    std::memcpy(dst + s_off.strainOffset, src + s_off.strainOffset, 24); // float m_Level + pad + QElapsedTimer m_Time
    std::memcpy(dst + s_off.cooldownOffset, src + s_off.cooldownOffset, 8);
    std::memcpy(dst + s_off.decloakOffset, src + s_off.decloakOffset, 8);
    std::memcpy(dst + s_off.refusedOffset, src + s_off.refusedOffset, 8);
    atomicInc(&s_copied);
}

void configure(bool live, void (*orig)(void*, const void*), const CloakPanelTarget& offsets)
{
    s_live.store(false, std::memory_order_release);
    s_orig = orig;
    s_off = offsets;
    s_live.store(live, std::memory_order_release);
}

bool live()
{
    return s_live.load(std::memory_order_acquire);
}

volatile long* copiedCounter() { return &s_copied; }
} // namespace cloakPanel

bool installCloakPanelFix(quintptr base, const CloakPanelTarget& t, GuardState* state, PatchWriteFn write)
{
    state->installed = false;
    if (!t.scCopyRva || !t.vesselCopyRva || !t.vesselRefreshRva ||
        t.scCopySize <= 0 || t.scCopySize > 0x10000 ||
        t.vesselCopySize <= 0 || t.vesselCopySize > 0x10000 ||
        t.vesselRefreshSize <= 0 || t.vesselRefreshSize > 0x10000) {
        state->why = QStringLiteral("DaSc/DaVessel copy or Refresh target isn't valid");
        return false;
    }
    if (!t.cloakedOffset || !t.strainOffset || !t.cooldownOffset || !t.decloakOffset || !t.refusedOffset) {
        state->why = QStringLiteral("cloak field offsets aren't set");
        return false;
    }
    auto disp32 = [](const char* hexPrefix, quint32 off, const char* hexSuffix = "") {
        QByteArray b = QByteArray::fromHex(hexPrefix);
        put32(b, qint32(off));
        if (*hexSuffix)
            b.append(QByteArray::fromHex(hexSuffix));
        return b;
    };

    // Pin the cloak field offsets against DaVessel::Refresh(DaAtom*, AuAtomRenderInfo*).
    const QByteArray refreshFn(reinterpret_cast<const char*>(base + t.vesselRefreshRva), t.vesselRefreshSize);
#ifdef __linux__
    if (countBytes(refreshFn, disp32("0fb685", t.cloakedOffset)) < 1 ||
        countBytes(refreshFn, disp32("8883", t.cloakedOffset)) < 1) {
        state->why = QStringLiteral("DaVessel::Refresh doesn't copy m_Cloaked at +0x%1").arg(t.cloakedOffset, 0, 16);
        return false;
    }
    if (countBytes(refreshFn, disp32("f30f1085", t.strainOffset)) < 1 ||
        countBytes(refreshFn, disp32("f30f1183", t.strainOffset)) < 1 ||
        countBytes(refreshFn, disp32("4c8da5", t.strainOffset + 8)) < 1 ||
        countBytes(refreshFn, disp32("488dbb", t.strainOffset + 8)) < 1) {
        state->why = QStringLiteral("DaVessel::Refresh doesn't copy m_CloakStrain at +0x%1").arg(t.strainOffset, 0, 16);
        return false;
    }
    if (countBytes(refreshFn, disp32("488b85", t.cooldownOffset)) < 1 ||
        countBytes(refreshFn, disp32("488983", t.cooldownOffset)) < 1) {
        state->why = QStringLiteral("DaVessel::Refresh doesn't copy m_CloakCooldownEndMs at +0x%1")
                         .arg(t.cooldownOffset, 0, 16);
        return false;
    }
    if (countBytes(refreshFn, disp32("488b85", t.refusedOffset)) < 1 ||
        countBytes(refreshFn, disp32("488983", t.refusedOffset)) < 1) {
        state->why = QStringLiteral("DaVessel::Refresh doesn't copy m_CloakRefusedEndMs at +0x%1")
                         .arg(t.refusedOffset, 0, 16);
        return false;
    }

    // Confirm DaVessel::DaVessel(const DaVessel&) still zeroes the cloak fields (auto-refuses once upstream fixes it).
    const QByteArray copyFn(reinterpret_cast<const char*>(base + t.vesselCopyRva), t.vesselCopySize);
    if (countBytes(copyFn, disp32("c685", t.cloakedOffset, "00")) < 1 ||
        countBytes(copyFn, disp32("0f1185", t.cooldownOffset)) < 1 ||
        countBytes(copyFn, disp32("48c785", t.refusedOffset, "00000000")) < 1) {
        state->why = QStringLiteral("DaVessel::DaVessel(const DaVessel&) doesn't zero cloak fields as expected "
                                    "(already fixed, or another build)");
        return false;
    }
#else
    if (countBytes(refreshFn, disp32("0fb686", t.cloakedOffset)) < 1 ||
        countBytes(refreshFn, disp32("8883", t.cloakedOffset)) < 1) {
        state->why = QStringLiteral("DaVessel::Refresh doesn't copy m_Cloaked at +0x%1").arg(t.cloakedOffset, 0, 16);
        return false;
    }
    if (countBytes(refreshFn, disp32("f30f1086", t.strainOffset)) < 1 ||
        countBytes(refreshFn, disp32("f30f1183", t.strainOffset)) < 1 ||
        countBytes(refreshFn, disp32("4c8da6", t.strainOffset + 8)) < 1 ||
        countBytes(refreshFn, disp32("488d8b", t.strainOffset + 8)) < 1) {
        state->why = QStringLiteral("DaVessel::Refresh doesn't copy m_CloakStrain at +0x%1").arg(t.strainOffset, 0, 16);
        return false;
    }
    if (countBytes(refreshFn, disp32("488b86", t.cooldownOffset)) < 1 ||
        countBytes(refreshFn, disp32("488983", t.cooldownOffset)) < 1) {
        state->why = QStringLiteral("DaVessel::Refresh doesn't copy m_CloakCooldownEndMs at +0x%1")
                         .arg(t.cooldownOffset, 0, 16);
        return false;
    }
    if (countBytes(refreshFn, disp32("488b86", t.refusedOffset)) < 1 ||
        countBytes(refreshFn, disp32("488983", t.refusedOffset)) < 1) {
        state->why = QStringLiteral("DaVessel::Refresh doesn't copy m_CloakRefusedEndMs at +0x%1")
                         .arg(t.refusedOffset, 0, 16);
        return false;
    }

    // Confirm DaVessel::DaVessel(const DaVessel&) still zeroes the cloak fields (auto-refuses once upstream fixes it).
    const QByteArray copyFn(reinterpret_cast<const char*>(base + t.vesselCopyRva), t.vesselCopySize);
    if (countBytes(copyFn, disp32("41c68424", t.cloakedOffset, "00")) < 1 ||
        countBytes(copyFn, disp32("410f118424", t.cooldownOffset)) < 1 ||
        countBytes(copyFn, disp32("49c78424", t.refusedOffset, "00000000")) < 1) {
        state->why = QStringLiteral("DaVessel::DaVessel(const DaVessel&) doesn't zero cloak fields as expected "
                                    "(already fixed, or another build)");
        return false;
    }
#endif

    // Locate the single call from DaSc::DaSc(const DaSc&) to DaVessel::DaVessel(const DaVessel&).
    const QByteArray scFn(reinterpret_cast<const char*>(base + t.scCopyRva), t.scCopySize);
    QVector<int> callOffsets;
    int jmpCount = 0;
    for (int i = 0; i + 5 <= scFn.size(); ++i) {
        const quint8 op = quint8(scFn.at(i));
        if (op != 0xe8 && op != 0xe9)
            continue;
        qint32 rel = 0;
        std::memcpy(&rel, scFn.constData() + i + 1, 4);
        if (qint64(t.scCopyRva) + i + 5 + rel == qint64(t.vesselCopyRva)) {
            if (op == 0xe8)
                callOffsets.append(i);
            else
                ++jmpCount;
        }
    }
    if (callOffsets.size() != 1 || jmpCount != 0) {
        state->why = QStringLiteral("DaSc::DaSc(const DaSc&) reaches DaVessel copy ctor via %1 call(s) and %2 jmp(s), "
                                    "expected 1 call and 0 jmps")
                         .arg(callOffsets.size()).arg(jmpCount);
        return false;
    }
    const quintptr callAt = base + t.scCopyRva + quintptr(callOffsets.first());
    const codepatch::NearBlock block = codepatch::allocNear(callAt);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for the jump");
        return false;
    }
    QByteArray thunk = QByteArray::fromHex("ff2500000000");
    const quint64 fnAddr = quint64(reinterpret_cast<quintptr>(&cloakPanel::copyCtor));
    thunk.append(reinterpret_cast<const char*>(&fnAddr), 8);
    std::memcpy(block.code, thunk.constData(), size_t(thunk.size()));
    qint32 rel = 0;
    if (!codepatch::rel32(callAt, 5, reinterpret_cast<quintptr>(block.code), &rel)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("the hook's jump is out of call range");
        return false;
    }
    if (!codepatch::finishCode(block)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make the hook's jump executable");
        return false;
    }
    const QByteArray oldOp(reinterpret_cast<const char*>(callAt + 1), 4);
    QByteArray newOp;
    put32(newOp, rel);
    auto* origCtor = reinterpret_cast<void (*)(void*, const void*)>(base + t.vesselCopyRva);
    cloakPanel::configure(false, origCtor, t);
    QString why;
    if (!write(callAt + 1, oldOp, newOp, &why)) {
        codepatch::freeNear(block);
        state->why = why;
        return false;
    }
    cloakPanel::configure(true, origCtor, t);
    state->fired = cloakPanel::copiedCounter();
    state->installed = true;
    state->why = why;
    return true;
}

QString autosaveFileName(const QString& designName, const QDateTime& when)
{
    QString n = designName.simplified();
    n.replace(QRegularExpression(QStringLiteral("[<>:\"/\\\\|?*\\x00-\\x1f]")), QStringLiteral("_"));
    while (n.endsWith(QLatin1Char('.')) || n.endsWith(QLatin1Char(' ')))
        n.chop(1);
    if (n.isEmpty())
        n = QStringLiteral("design");
    if (n.size() > 80)
        n.truncate(80);
    return QStringLiteral("%1-%2.SoH").arg(n, when.toString(QStringLiteral("yyyyMMdd-HHmmss")));
}

bool isAutosaveFileName(const QString& fileName)
{
    static const QRegularExpression re(QStringLiteral("^.+-\\d{8}-\\d{6}\\.SoH$"));
    return re.match(fileName).hasMatch();
}

int pruneAutosaves(const QString& dir, int keep)
{
    const QFileInfoList all =
        QDir(dir).entryInfoList({QStringLiteral("*.SoH")}, QDir::Files, QDir::Time); // newest first
    QFileInfoList files;
    for (const QFileInfo& f : all)
        if (isAutosaveFileName(f.fileName()))
            files.append(f);
    int removed = 0;
    for (int i = keep; i < files.size(); ++i)
        if (QFile::remove(files[i].filePath()))
            ++removed;
    return removed;
}

// --- single player: texture palette images kept at full size -------------------------------------------

const char* paletteRepairCaller(int i)
{
    static const char* const kCallers[kPaletteRepairSites] = {
        "_ZN5AuApp22DesignerLoadedFromFileER8AuDesign",                            // load, client side
        "_ZN15AuAtomInterface22DesignerLoadedFromFileER8AuDesign",                 // load, single player's own side
        "_ZN10DaDesigner14LoadedFromFileERK8AuDesign",                             // load, the studio's copy
        "_ZN10AuScDesign14FinalizeDesignER11QStringListR15QProgressDialog",        // finalize, spacecraft
        "_ZN10AuScDesign16FinalizeAssemblyER11QStringList",                        // finalize assembly, spacecraft
        "_ZN10AuBdDesign14FinalizeDesignER11QStringListR15QProgressDialog",        // finalize, building
        "_ZN10AuBdDesign16FinalizeAssemblyER11QStringList",                        // finalize assembly, building
        "_ZN15AuAtomInterface33DesignerArchitectFinalizeScDesignER10AuScDesignj",   // library add, spacecraft
        "_ZN15AuAtomInterface33DesignerArchitectFinalizeBdDesignER10AuBdDesignR4QSetIjEj", // library add, building
    };
    return i >= 0 && i < kPaletteRepairSites ? kCallers[i] : nullptr;
}

const char* paletteSlotCaller(int i)
{
    static const char* const kCallers[kPaletteSlotSites] = {
        "_ZN5AuApp25DesignerSetTexturePaletteEPK11AuDesignTex",            // the palette dialog, client side
        "_ZN15AuAtomInterface25DesignerSetTexturePaletteEPK11AuDesignTex", // ... single player's own side
    };
    return i >= 0 && i < kPaletteSlotSites ? kCallers[i] : nullptr;
}

bool isPrivateIPv4(quint32 a)
{
    return (a >> 24) == 10 || (a >> 20) == (0xac10u >> 4) || (a >> 16) == 0xc0a8u;
}

QString ipv4Text(quint32 a)
{
    return QStringLiteral("%1.%2.%3.%4").arg(a >> 24).arg((a >> 16) & 0xff).arg((a >> 8) & 0xff).arg(a & 0xff);
}

QVector<quint32> parsePaletteServers(const QStringList& entries, QStringList* notes)
{
    QVector<quint32> out;
    for (const QString& e : entries) {
        const QHostAddress h(e);
        bool ok = false;
        const quint32 v4 = h.isNull() ? 0 : h.toIPv4Address(&ok);
        if (!ok || e.contains(QLatin1Char(':'))) {
            notes->append(QStringLiteral("paletteFullSizeServers: %1 isn't an IPv4 address; ignored it").arg(e));
            continue;
        }
        if (!isPrivateIPv4(v4)) {
            notes->append(QStringLiteral("paletteFullSizeServers: %1 isn't a private address, so it never counts").arg(e));
            continue;
        }
        if (!out.contains(v4))
            out.append(v4);
    }
    return out;
}

bool serverModeSkips(const QVector<quint32>& listed, const ServerModeInput& in, QString* why, bool anyServer)
{
    auto no = [&](const QString& w) {
        if (why)
            *why = w;
        return false;
    };
    if (listed.isEmpty() && !anyServer)
        return no(QStringLiteral("no servers listed"));
    if (!in.socketReadable)
        return no(QStringLiteral("can't read the game's scene connection"));
    if (!in.socketConnected)
        return no(QStringLiteral("the game isn't connected to a scene server"));
    if (!in.socketPeer)
        return no(QStringLiteral("the scene server's address isn't an IPv4 address"));
    const QString peer = ipv4Text(in.socketPeer);
    // paletteFullSizeLive lifts these two checks, and only these.
    if (!anyServer && !isPrivateIPv4(in.socketPeer))
        return no(QStringLiteral("the scene server %1 isn't a private address").arg(peer));
    if (!anyServer && !listed.contains(in.socketPeer))
        return no(QStringLiteral("the scene server %1 isn't in paletteFullSizeServers").arg(peer));
    if (!in.tcpReadable)
        return no(QStringLiteral("can't read the client's connections from Windows"));
    if (in.tcpOtherFamily)
        return no(QStringLiteral("the client has an IPv6 connection the hook can't check"));
    if (in.tcpRemotes.isEmpty())
        return no(QStringLiteral("the client has no connection to %1").arg(peer));
    for (quint32 r : in.tcpRemotes)
        if (r != in.socketPeer)
            return no(QStringLiteral("the client is also connected to %1").arg(ipv4Text(r)));
    if (why)
        why->clear();
    return true;
}

namespace {
#ifdef _WIN32
// Any connection on its way up, open or half closed counts (only listening, closed and fully gone ones don't),
// so a connection opening or closing to another host also keeps the server mode off.
bool countsAsConnection(DWORD state)
{
    return state != MIB_TCP_STATE_LISTEN && state != MIB_TCP_STATE_TIME_WAIT && state != MIB_TCP_STATE_CLOSED &&
           state != MIB_TCP_STATE_DELETE_TCB;
}
#endif
} // namespace

ServerModeInput readServerState(const QObject* sceneSocket)
{
    ServerModeInput in;
    const auto* s = qobject_cast<const QUdpSocket*>(sceneSocket);
    if (!s)
        return in;
    in.socketReadable = true;
    in.socketConnected = s->state() == QAbstractSocket::ConnectedState;
    bool ok = false;
    const quint32 v4 = s->peerAddress().toIPv4Address(&ok);
    in.socketPeer = ok ? v4 : 0;

#ifdef _WIN32
    const DWORD pid = GetCurrentProcessId();
    auto table = [](ULONG family, QByteArray* buf) {
        for (int tries = 0; tries < 4; ++tries) {
            DWORD size = DWORD(buf->size());
            const DWORD rc = GetExtendedTcpTable(buf->isEmpty() ? nullptr : buf->data(), &size, FALSE, family,
                                                 TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
            if (rc == NO_ERROR)
                return true;
            if (rc != ERROR_INSUFFICIENT_BUFFER)
                return false;
            buf->resize(int(size) + 4096);
        }
        return false;
    };
    QByteArray b4, b6;
    if (!table(AF_INET, &b4) || !table(AF_INET6, &b6))
        return in;
    const auto* t4 = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(b4.constData());
    for (DWORD i = 0; i < t4->dwNumEntries; ++i) {
        const MIB_TCPROW_OWNER_PID& r = t4->table[i];
        if (r.dwOwningPid != pid || !countsAsConnection(r.dwState))
            continue;
        const quint32 remote = ntohl(r.dwRemoteAddr);
        if ((remote >> 24) != 127)
            in.tcpRemotes.append(remote);
    }
    const auto* t6 = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(b6.constData());
    static const UCHAR kLoop6[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    for (DWORD i = 0; i < t6->dwNumEntries; ++i) {
        const MIB_TCP6ROW_OWNER_PID& r = t6->table[i];
        if (r.dwOwningPid == pid && countsAsConnection(r.dwState) && std::memcmp(r.ucRemoteAddr, kLoop6, 16) != 0)
            in.tcpOtherFamily = true;
    }
    in.tcpReadable = true;
#elif defined(__linux__)
    QSet<quint64> fds;
    DIR* dir = opendir("/proc/self/fd");
    if (!dir)
        return in;
    while (dirent* ent = readdir(dir)) {
        if (ent->d_name[0] == '.')
            continue;
        char full[320];
        std::snprintf(full, sizeof full, "/proc/self/fd/%s", ent->d_name);
        char target[128];
        const ssize_t n = readlink(full, target, sizeof(target) - 1);
        if (n <= 8)
            continue;
        target[n] = '\0';
        if (std::strncmp(target, "socket:[", 8) == 0 && target[n - 1] == ']') {
            bool parsed = false;
            const quint64 inode = QByteArray(target + 8, int(n - 9)).toULongLong(&parsed);
            if (parsed && inode != 0)
                fds.insert(inode);
        }
    }
    closedir(dir);

    auto scanProcNet = [&](const char* path, bool ipv6) -> bool {
        std::ifstream f(path);
        if (!f.is_open())
            return false;
        std::string line;
        if (!std::getline(f, line)) // header
            return true;
        while (std::getline(f, line)) {
            std::istringstream iss(line);
            std::string sl, local, rem, st, txrx, trtm, retrans, uid, timeout, inodeStr;
            if (!(iss >> sl >> local >> rem >> st >> txrx >> trtm >> retrans >> uid >> timeout >> inodeStr))
                continue;
            const unsigned long long inode = std::strtoull(inodeStr.c_str(), nullptr, 10);
            if (!fds.contains(quint64(inode)))
                continue;
            const unsigned long state = std::strtoul(st.c_str(), nullptr, 16);
            // Skip TCP_LISTEN (0x0A), TCP_TIME_WAIT (0x06), TCP_CLOSE (0x07).
            if (state == 0x0A || state == 0x06 || state == 0x07)
                continue;
            const size_t colon = rem.find(':');
            if (colon == std::string::npos)
                continue;
            const std::string addrHex = rem.substr(0, colon);
            if (!ipv6) {
                if (addrHex.size() != 8)
                    continue;
                const quint32 raw = quint32(std::strtoul(addrHex.c_str(), nullptr, 16));
                const quint32 remote = ntohl(raw);
                if ((remote >> 24) != 127)
                    in.tcpRemotes.append(remote);
            } else {
                if (addrHex != "00000000000000000000000001000000")
                    in.tcpOtherFamily = true;
            }
        }
        return true;
    };
    if (!scanProcNet("/proc/net/tcp", false) || !scanProcNet("/proc/net/tcp6", true))
        return in;
    in.tcpReadable = true;
#endif
    return in;
}

bool paletteRepairSkipped(bool optionOn, int runState)
{
    return optionOn && (runState == 5 || runState == 6);
}

// The repo's RepairPalette (OpenShoresMain@1c4a45c audesign.cpp:61-79) with MaxImageDimension 2048 (:56-59):
// an image fails IsValid (:47-53) when a side is over the limit, and is then scaled into limit x limit.
bool capPaletteImage(QImage* image, int limit)
{
    if (!image || image->isNull() || (image->width() <= limit && image->height() <= limit))
        return false;
    *image = image->scaled(limit, limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return true;
}

int capPalette(void* palette, const PaletteRepairLayout& l, int (*gameRepair)(void*), int* scaled)
{
    if (scaled)
        *scaled = 0;
    if (!palette || !l.texSize || !l.texCount || l.texSize < sizeof(QImage) || l.texLibOffset < sizeof(QImage) ||
        l.texLibOffset + 2 > l.texSize)
        return 0;
    auto* base = static_cast<quint8*>(palette);
    auto image = [&](quint8* at, quint32 i) { return reinterpret_cast<QImage*>(at + i * l.texSize); };
    auto texLib = [&](quint8* at, quint32 i) { return reinterpret_cast<quint16*>(at + i * l.texSize + l.texLibOffset); };
    int repaired = 0;
    // Slots with an image: the repo's rule.
    for (quint32 i = 0; i < l.texCount; ++i)
        if (capPaletteImage(image(base, i))) {
            ++repaired;
            if (scaled)
                ++*scaled;
        }
    // Slots without one: the game's own repair on a copy holding only null images and the library texture ids,
    // so it can only check and reset the ids (it never scales a null image). The ids it gives back are copied
    // into the slots that have no image; the others keep theirs.
    if (gameRepair) {
        QByteArray copy(int(l.texCount * l.texSize), '\0');
        auto* c = reinterpret_cast<quint8*>(copy.data());
        for (quint32 i = 0; i < l.texCount; ++i) {
            new (image(c, i)) QImage();
            *texLib(c, i) = *texLib(base, i);
        }
        gameRepair(c);
        for (quint32 i = 0; i < l.texCount; ++i) {
            if (image(base, i)->isNull() && *texLib(c, i) != *texLib(base, i)) {
                *texLib(base, i) = *texLib(c, i);
                ++repaired;
            }
            image(c, i)->~QImage();
        }
    }
    return repaired;
}

bool paletteCapPinned(const QByteArray& text, quint32 textRva, const PaletteRepairLayout& l, QString* why)
{
    auto no = [&](const QString& w) {
        if (why)
            *why = w;
        return false;
    };
    if (!l.paletteOffset || !l.texSize || !l.texLibOffset || !l.texCount)
        return no(QStringLiteral("the palette's layout isn't pinned for this build"));
    if (l.paletteOffset > 0x7f || l.texSize > 0x7f || l.texLibOffset > 0x7f)
        return no(QStringLiteral("the palette's layout doesn't fit its pins"));
    // Each pin inside its function: the palette's lea in RepairTexturePalette before its call to RepairPalette,
    // the others in RepairPalette's first 0x140 bytes.
    auto inside = [](quint32 pin, quint32 fn, quint32 span) { return fn && pin >= fn && pin < fn + span; };
    if (!inside(l.pinPaletteLea, l.repairRva, l.innerCallRva > l.repairRva ? l.innerCallRva - l.repairRva : 0) ||
        !inside(l.pinTexSize, l.slotRepairRva, 0x140) || !inside(l.pinTexLib, l.slotRepairRva, 0x140) ||
        !inside(l.pinSlotsStart, l.slotRepairRva, 0x140) || !inside(l.pinSlotsEnd, l.slotRepairRva, 0x140))
        return no(QStringLiteral("a pin of the palette's layout isn't inside the game's repair"));
    auto at = [&](quint32 rva, const QByteArray& expect) {
        const qint64 off = qint64(rva) - qint64(textRva);
        return rva && off >= 0 && off + expect.size() <= text.size() && text.mid(int(off), expect.size()) == expect;
    };
    auto hex = [](const char* h, quint32 b) {
        QByteArray x = QByteArray::fromHex(h);
        x.append(char(b));
        return x;
    };
#ifdef __linux__
    if (!at(l.pinPaletteLea, hex("4883c7", l.paletteOffset)))
        return no(QStringLiteral("RepairTexturePalette doesn't take the palette at +0x%1").arg(l.paletteOffset, 0, 16));
    if (!at(l.pinTexSize, hex("4883c3", l.texSize)))
        return no(QStringLiteral("RepairPalette doesn't step 0x%1 bytes a slot").arg(l.texSize, 0, 16));
    if (!at(l.pinTexLib, hex("668943", l.texLibOffset)))
        return no(QStringLiteral("RepairPalette doesn't write the library texture at +0x%1").arg(l.texLibOffset, 0, 16));
    const qint64 s0 = qint64(l.pinSlotsStart) - qint64(textRva), s1 = qint64(l.pinSlotsEnd) - qint64(textRva);
    if (!at(l.pinSlotsStart, QByteArray::fromHex("488d6c24")) || !at(l.pinSlotsEnd, QByteArray::fromHex("4c8d6c24")) ||
        s0 + 5 > text.size() || s1 + 5 > text.size() ||
        quint8(text.at(int(s1 + 4))) - quint8(text.at(int(s0 + 4))) != int(2 * l.texCount))
        return no(QStringLiteral("RepairPalette doesn't loop over %1 slots").arg(l.texCount));
#else
    if (!at(l.pinPaletteLea, hex("488d49", l.paletteOffset)))
        return no(QStringLiteral("RepairTexturePalette doesn't take the palette at +0x%1").arg(l.paletteOffset, 0, 16));
    if (!at(l.pinTexSize, hex("4883c3", l.texSize)))
        return no(QStringLiteral("RepairPalette doesn't step 0x%1 bytes a slot").arg(l.texSize, 0, 16));
    if (!at(l.pinTexLib, hex("440fb77b", l.texLibOffset)))
        return no(QStringLiteral("RepairPalette doesn't read the library texture at +0x%1").arg(l.texLibOffset, 0, 16));
    const qint64 s0 = qint64(l.pinSlotsStart) - qint64(textRva), s1 = qint64(l.pinSlotsEnd) - qint64(textRva);
    if (!at(l.pinSlotsStart, QByteArray::fromHex("488d7424")) || !at(l.pinSlotsEnd, QByteArray::fromHex("488d6c24")) ||
        s0 + 5 > text.size() || s1 + 5 > text.size() ||
        quint8(text.at(int(s1 + 4))) - quint8(text.at(int(s0 + 4))) != int(2 * l.texCount))
        return no(QStringLiteral("RepairPalette doesn't loop over %1 slots").arg(l.texCount));
#endif
    if (why)
        why->clear();
    return true;
}

namespace palette {
namespace {
std::atomic<bool> s_live{false};
const volatile int* s_runState = nullptr;
int (*s_repair)(void*) = nullptr;
int (*s_slotRepair)(void*) = nullptr;
QVector<quint32> s_servers;
const QObject* s_sceneSocket = nullptr;
quint32 s_guiThread = 0;
ServerModeInput (*s_reader)(const QObject*) = readServerState;
volatile long s_serverSkipped = 0;
volatile long s_liveCapped = 0;
volatile long s_liveScaled = 0;
std::atomic<quint32> s_lastServer{0};
bool s_cap = false;         // paletteFullSizeLive, with its layout pinned
std::atomic<bool> s_singlePlayerKeep{true}; // offlinePaletteFullSize
PaletteRepairLayout s_capLayout{};
// Online skips count separately from single player's.
void countSkip(volatile long* singlePlayer)
{
    const volatile int* rs = s_runState;
    if (rs && paletteRepairSkipped(true, *rs)) {
        atomicInc(singlePlayer);
    } else {
        atomicInc(&s_serverSkipped);
    }
}
volatile long s_slotSkipped = 0;
volatile long s_skipped = 0;
volatile long s_passed = 0;
// The repo's rule on one palette, counted.
int capCounted(void* palette)
{
    int scaled = 0;
    const int n = capPalette(palette, s_capLayout, s_slotRepair, &scaled);
    atomicInc(&s_liveCapped);
    if (scaled)
        atomicAdd(&s_liveScaled, scaled);
    return n;
}
} // namespace

Mode modeNow(QString* why)
{
    QString dummy;
    QString& w = why ? *why : dummy;
    const volatile int* rs = s_runState;
    if (!s_live.load() || !rs) {
        w = QStringLiteral("the palette gates aren't live");
        return Mode::Game;
    }
    if (paletteRepairSkipped(true, *rs)) {
        w = QStringLiteral("single player");
        return s_singlePlayerKeep.load() ? Mode::Keep : Mode::Game;
    }
    if (currentThreadIdU32() != s_guiThread) {
        w = QStringLiteral("asked off the client's main thread");
        return Mode::Game;
    }
    if (s_servers.isEmpty() && !s_cap) {
        w = QStringLiteral("no servers listed");
        return Mode::Game;
    }
    if (!s_sceneSocket || !s_reader) {
        w = QStringLiteral("can't read the game's scene connection");
        return Mode::Game;
    }
    const ServerModeInput in = s_reader(s_sceneSocket);
    // A listed private server keeps the list's own rule (images keep their size), switch or not.
    if (!s_servers.isEmpty() && serverModeSkips(s_servers, in, &w)) {
        s_lastServer = in.socketPeer;
        return Mode::Keep;
    }
    if (s_cap && serverModeSkips(s_servers, in, &w, true)) {
        s_lastServer = in.socketPeer;
        return Mode::Cap;
    }
    return Mode::Game;
}

bool serverModeNow(QString* why, Mode* mode)
{
    QString dummy;
    QString& w = why ? *why : dummy;
    if (mode)
        *mode = Mode::Game;
    const volatile int* rs = s_runState;
    if (!rs || paletteRepairSkipped(true, *rs)) {
        w = QStringLiteral("single player");
        return false;
    }
    const Mode m = modeNow(&w);
    if (mode)
        *mode = m;
    if (m != Mode::Game)
        w.clear();
    return m != Mode::Game;
}

bool skipsNow()
{
    return modeNow() == Mode::Keep;
}

int capDesign(void* design)
{
    if (!design || !s_cap)
        return 0;
    int scaled = 0;
    return capPalette(static_cast<quint8*>(design) + s_capLayout.paletteOffset, s_capLayout, s_slotRepair, &scaled);
}

void setServerMode(const QVector<quint32>& listed, const QObject* sceneSocket, quint32 guiThreadId,
                   const PaletteRepairLayout* cap)
{
    s_cap = cap != nullptr;
    s_capLayout = cap ? *cap : PaletteRepairLayout{};
    s_servers = listed;
    s_sceneSocket = sceneSocket;
    s_guiThread = guiThreadId;
}

void setServerReader(ServerModeInput (*reader)(const QObject*))
{
    s_reader = reader ? reader : readServerState;
}

volatile long* serverSkippedCounter() { return &s_serverSkipped; }
volatile long* liveCappedCounter() { return &s_liveCapped; }
volatile long* liveScaledCounter() { return &s_liveScaled; }
bool liveSwitchSet() { return s_cap; }
void setSinglePlayerKeep(bool keep) { s_singlePlayerKeep = keep; }
quint32 lastServer() { return s_lastServer.load(); }

int gate(void* design)
{
    const Mode m = modeNow();
    if (m == Mode::Keep) {
        countSkip(&s_skipped);
        return 0; // nothing repaired; no caller reads the count (checked in 2.0.9.1)
    }
    if (m == Mode::Cap && design) // RepairTexturePalette's own work is RepairPalette on m_TexturePalette
        return capCounted(static_cast<quint8*>(design) + s_capLayout.paletteOffset);
    atomicInc(&s_passed);
    return s_repair ? s_repair(design) : 0;
}

int slotGate(void* palette)
{
    const Mode m = modeNow();
    if (m == Mode::Keep) {
        countSkip(&s_slotSkipped);
        return 0; // nothing repaired; neither dialog caller reads the count (checked in 2.0.9.1)
    }
    if (m == Mode::Cap && palette)
        return capCounted(palette);
    atomicInc(&s_passed);
    return s_slotRepair ? s_slotRepair(palette) : 0;
}

volatile long* skippedCounter() { return &s_skipped; }
volatile long* passedCounter() { return &s_passed; }
volatile long* slotSkippedCounter() { return &s_slotSkipped; }

void configure(bool live, const volatile int* runState, int (*repair)(void*), int (*slotRepair)(void*))
{
    s_live = false;
    s_runState = runState;
    s_repair = repair;
    s_slotRepair = slotRepair;
    s_live = live;
}
} // namespace palette

namespace {
// e8 or e9 rel32 (by byte, so it can overcount, never undercount) landing on `target`.
// Every place in `code` that can reach `target` (RVAs): any 4 bytes read as a rel32 that ends where the
// instruction would (call, jmp, jcc, and a RIP-relative lea or mov without an immediate), and any short jump or
// loop (eb, 70-7f, e0-e3). Read byte by byte, so it can find more than the code has, never fewer. A rel32 of 0
// is left out: that is the four bytes right before the function (padding), never a reference to it.
QVector<quint32> codeRefsTo(const QByteArray& code, quint32 codeRva, quint32 target, int* shortJumps)
{
    QVector<quint32> at;
    for (int i = 0; i + 4 <= code.size(); ++i) {
        qint32 r;
        std::memcpy(&r, code.constData() + i, 4);
        if (r != 0 && qint64(codeRva) + i + 4 + r == qint64(target))
            at.append(codeRva + quint32(i));
    }
    *shortJumps = 0;
    for (int i = 0; i + 2 <= code.size(); ++i) {
        const quint8 op = quint8(code.at(i));
        if (op == 0xeb || (op >= 0x70 && op <= 0x7f) || (op >= 0xe0 && op <= 0xe3))
            if (qint64(codeRva) + i + 2 + qint8(code.at(i + 1)) == qint64(target))
                ++*shortJumps;
    }
    return at;
}

} // namespace

bool installPaletteGate(quintptr base, const PaletteRepairLayout& l, const int sizes[kPaletteSizes],
                        const QByteArray& text, quint32 textRva, const QVector<QByteArray>& data,
                        const volatile int* runState, GuardState* state, PatchWriteFn write)
{
    state->installed = false;
    if (!l.repairRva) {
        state->why = QStringLiteral("this build doesn't scale palette images, so there is nothing to keep");
        return false;
    }
    if (!l.slotRepairRva) {
        state->why = QStringLiteral("the palette dialog's repair isn't pinned for this build");
        return false;
    }
    if (!runState) {
        state->why = QStringLiteral("can't read the game's run state");
        return false;
    }
    // Every redirected call: its caller, the call, which repair it goes to and which gate it will go to.
    struct Site
    {
        const char* caller;
        quint32 callerRva, callRva, target;
        int size;
        bool slot;
    };
    QVector<Site> sites;
    for (int i = 0; i < kPaletteRepairSites; ++i)
        sites.append({paletteRepairCaller(i), l.callerRva[i], l.callRva[i], l.repairRva, sizes[i], false});
    for (int i = 0; i < kPaletteSlotSites; ++i)
        sites.append({paletteSlotCaller(i), l.slotCallerRva[i], l.slotCallRva[i], l.slotRepairRva,
                      sizes[kPaletteRepairSites + i], true});
    // RepairTexturePalette's own call to RepairPalette: checked like the others, never redirected.
    const Site inner{"_ZN8AuDesign20RepairTexturePaletteEv", l.repairRva, l.innerCallRva, l.slotRepairRva,
                     sizes[kPaletteSizes - 1], true};
    QVector<Site> checked = sites;
    checked.append(inner);
    for (const Site& c : checked) {
        const int at = int(c.callRva) - int(c.callerRva);
        if (!c.callerRva || c.size <= 0 || c.size > 0x10000 || at < 0 || at + 5 > c.size) {
            state->why = QStringLiteral("the pinned call isn't inside %1").arg(QLatin1String(c.caller));
            return false;
        }
        const QByteArray fn(reinterpret_cast<const char*>(base + c.callerRva), c.size);
        QByteArray expect(1, char(0xe8));
        put32(expect, qint32(qint64(c.target) - qint64(c.callRva + 5)));
        const char* what = c.slot ? "RepairPalette" : "RepairTexturePalette";
        if (fn.mid(at, 5) != expect) {
            state->why = QStringLiteral("the %1 call in %2 isn't the pinned instruction (already patched, or "
                                        "another build)").arg(QLatin1String(what), QLatin1String(c.caller));
            return false;
        }
        if (callsTo(fn, c.callerRva, c.target) != 1) {
            state->why = QStringLiteral("%1 calls %2 %3 times, expected 1")
                             .arg(QLatin1String(c.caller), QLatin1String(what))
                             .arg(callsTo(fn, c.callerRva, c.target));
            return false;
        }
    }
    // Every reference to either function, in the code and in the data: exactly the pinned calls, nothing else.
    for (int f = 0; f < 2; ++f) {
        const quint32 target = f == 0 ? l.repairRva : l.slotRepairRva;
        const QString name = f == 0 ? QStringLiteral("RepairTexturePalette") : QStringLiteral("RepairPalette");
        QVector<quint32> expected;
        for (const Site& c : checked)
            if (c.target == target)
                expected.append(c.callRva + 1);
        int shortJumps = 0;
        const QVector<quint32> refs = codeRefsTo(text, textRva, target, &shortJumps);
        QVector<quint32> extra;
        for (quint32 r : refs)
            if (!expected.contains(r))
                extra.append(r);
        int missing = 0;
        for (quint32 e : expected)
            missing += refs.contains(e) ? 0 : 1;
        if (!extra.isEmpty() || shortJumps || missing) {
            state->why = QStringLiteral("%1 is reached from %2 place(s) besides its %3 pinned calls%4")
                             .arg(name).arg(extra.size() + shortJumps).arg(expected.size())
                             .arg(extra.isEmpty() ? QString()
                                                  : QStringLiteral(" (the first at RVA 0x%1)").arg(extra.first(), 0, 16));
            return false;
        }
        const quint64 abs = quint64(base) + target;
        const QByteArray pointer(reinterpret_cast<const char*>(&abs), 8);
        for (const QByteArray& d : data)
            if (d.contains(pointer)) {
                state->why = QStringLiteral("the client's data holds a pointer to %1").arg(name);
                return false;
            }
    }

    const codepatch::NearBlock block = codepatch::allocNear(base + l.callRva[0]);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for the jump");
        return false;
    }
    // Two jumps, 16 bytes apart: jmp [rip+0]; dq palette::gate, then the same to palette::slotGate (rcx is
    // still the design or the palette).
    auto thunk = [](const void* fn) {
        QByteArray t = QByteArray::fromHex("ff2500000000");
        const quint64 v = quint64(reinterpret_cast<quintptr>(fn));
        t.append(reinterpret_cast<const char*>(&v), 8);
        return t;
    };
    const QByteArray t0 = thunk(reinterpret_cast<const void*>(&palette::gate));
    const QByteArray t1 = thunk(reinterpret_cast<const void*>(&palette::slotGate));
    std::memcpy(block.code, t0.constData(), size_t(t0.size()));
    std::memcpy(block.code + 0x10, t1.constData(), size_t(t1.size()));
    QVector<QByteArray> oldOps, newOps;
    for (const Site& c : sites) {
        const quintptr callAt = base + c.callRva;
        qint32 rel = 0;
        if (!codepatch::rel32(callAt, 5, reinterpret_cast<quintptr>(block.code) + (c.slot ? 0x10 : 0), &rel)) {
            codepatch::freeNear(block);
            state->why = QStringLiteral("the hook's jump is out of call range");
            return false;
        }
        oldOps.append(QByteArray(reinterpret_cast<const char*>(callAt + 1), 4));
        QByteArray op;
        put32(op, rel);
        newOps.append(op);
    }
    if (!codepatch::finishCode(block)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make the hook's jump executable");
        return false;
    }
    auto* repair = reinterpret_cast<int (*)(void*)>(base + l.repairRva);
    auto* slotRepair = reinterpret_cast<int (*)(void*)>(base + l.slotRepairRva);
    // Not live until every call is in: until then the gates run the game's repairs every time.
    palette::configure(false, runState, repair, slotRepair);
    QStringList notes;
    for (int i = 0; i < sites.size(); ++i) {
        QString why;
        if (write(base + sites[i].callRva + 1, oldOps[i], newOps[i], &why)) {
            if (!why.isEmpty())
                notes.append(why);
            continue;
        }
        bool allUndone = true;
        for (int k = 0; k < i; ++k) {
            QString undoWhy;
            if (!write(base + sites[k].callRva + 1, newOps[k], oldOps[k], &undoWhy))
                allUndone = false;
        }
        if (allUndone) {
            codepatch::freeNear(block);
            state->why = why;
            return false;
        }
        // Some calls still go through a gate, which isn't live: the game's repairs run everywhere, as stock.
        state->fired = palette::skippedCounter();
        state->installed = true;
        state->why = QStringLiteral("partially installed: %1, and an earlier call couldn't be put back; the hook "
                                    "keeps its jump but always runs the game's repair").arg(why);
        return true;
    }
    palette::configure(true, runState, repair, slotRepair);
    state->fired = palette::skippedCounter();
    state->installed = true;
    state->why = notes.join(QStringLiteral("; "));
    return true;
}

// --- Linux native Wayland mouse-look hooks --------------------------------------------------------------

#ifdef __linux__
namespace waylandMouseHook {
namespace {

struct SavedPatchSite
{
    quintptr at = 0;
    QByteArray expect;
    QByteArray patch;
};

std::atomic<bool> s_active{false};
std::atomic<int> s_inFlight{0};
std::atomic<wayland_mouse::Controller*> s_wayland{nullptr};
std::atomic<const StateOps*> s_stateOps{nullptr};
WaylandMouseLayout s_layout{};
quintptr s_base = 0;
volatile qint32* s_rawActivePtr = nullptr;
volatile qint32* s_rawXPtr = nullptr;
volatile qint32* s_rawYPtr = nullptr;
bool (*s_isSceneConnected)(const void*) = nullptr;
bool (*s_isInTransition)(const void*) = nullptr;
volatile long s_processControlsCount = 0;
volatile long s_rawTakeCount = 0;
volatile long s_lockRequestCount = 0;
codepatch::NearBlock s_block{};
QVector<codepatch::NearBlock> s_retiredBlocks;
QVector<SavedPatchSite> s_savedSites;
thread_local bool t_keepLockAcrossRelease = false;

struct InFlightGuard
{
    InFlightGuard() { s_inFlight.fetch_add(1, std::memory_order_seq_cst); }
    ~InFlightGuard() { s_inFlight.fetch_sub(1, std::memory_order_release); }
};

bool queryLocked(wayland_mouse::Controller* w)
{
    const StateOps* ops = s_stateOps.load(std::memory_order_acquire);
    return (ops && ops->isLocked) ? ops->isLocked(w) : w->isLocked();
}

void queryTakeDelta(wayland_mouse::Controller* w, int* dx, int* dy)
{
    const StateOps* ops = s_stateOps.load(std::memory_order_acquire);
    if (ops && ops->takeDelta)
        ops->takeDelta(w, dx, dy);
    else
        w->takeDelta(dx, dy);
}

bool callLockForWidget(wayland_mouse::Controller* w, QWidget* widget)
{
    const StateOps* ops = s_stateOps.load(std::memory_order_acquire);
    return (ops && ops->lockForWidget) ? ops->lockForWidget(w, widget) : w->lockForWidget(widget);
}

void callUnlock(wayland_mouse::Controller* w)
{
    const StateOps* ops = s_stateOps.load(std::memory_order_acquire);
    if (ops && ops->unlock)
        ops->unlock(w);
    else
        w->unlock();
}

bool queryHasFocus(QWidget* widget)
{
    const StateOps* ops = s_stateOps.load(std::memory_order_acquire);
    return (ops && ops->hasFocus) ? ops->hasFocus(widget) : widget->hasFocus();
}

QByteArray expectedIsActivePatch(const WaylandMouseLayout& l)
{
    QByteArray b = QByteArray::fromHex("8b05"); // mov s_RawActive(%rip),%eax
    put32(b, qint32(qint64(l.rawActiveVarRva) - qint64(l.rawIsActiveRva + 10)));
    return b;
}

QByteArray expectedTakePatch(const WaylandMouseLayout& l)
{
    QByteArray b = QByteArray::fromHex("31d289d08705"); // xor %edx,%edx; mov %edx,%eax; xchg %eax,s_RawX(%rip)
    put32(b, qint32(qint64(l.rawXVarRva) - qint64(l.rawTakeRva + 14)));
    return b;
}

QByteArray expectedGrabPatch(const WaylandMouseLayout& l)
{
    QByteArray b = QByteArray::fromHex("80bf"); // cmpb $0,mouseGrabbedOffset(%rdi)
    put32(b, qint32(l.mouseGrabbedOffset));
    b.append(char(0x00));
    return b;
}

QByteArray expectedReleasePatch()
{
    return QByteArray::fromHex("4154534883ec08"); // push %r12; push %rbx; sub $8,%rsp
}

QByteArray expectedSetCursorBlankPatch(const WaylandMouseLayout& l)
{
    QByteArray b = QByteArray::fromHex("488d05"); // lea gp_AuGlobal(%rip),%rax
    put32(b, qint32(qint64(l.gpAuGlobalRva) - qint64(l.setCursorBlankRva + 7)));
    return b;
}

QByteArray expectedProcessGrabPatch()
{
    return QByteArray::fromHex("488b4728488d742418"); // mov 0x28(%rdi),%rax; lea 0x18(%rsp),%rsi
}

void appendU64(QByteArray& b, quint64 v)
{
    b.append(reinterpret_cast<const char*>(&v), 8);
}

bool appendRel32Jmp(QByteArray& b, quintptr stubStart, quintptr target)
{
    qint32 rel = 0;
    if (!codepatch::rel32(stubStart + quintptr(b.size()), 5, target, &rel))
        return false;
    b.append(char(0xe9));
    put32(b, rel);
    return true;
}

QByteArray makeAbsJmp(quintptr patchAt, quintptr target, int siteLen, bool* ok)
{
    qint32 rel = 0;
    if (siteLen < 5 || !codepatch::rel32(patchAt, 5, target, &rel)) {
        *ok = false;
        return QByteArray();
    }
    QByteArray j(1, char(0xe9));
    put32(j, rel);
    while (j.size() < siteLen)
        j.append(char(0x90));
    return j;
}

bool hasEndbr64(quintptr addr)
{
    return std::memcmp(reinterpret_cast<const void*>(addr), "\xf3\x0f\x1e\xfa", 4) == 0;
}

QJsonObject statusDetails()
{
    InFlightGuard flight;
    wayland_mouse::Controller* w = s_wayland.load(std::memory_order_acquire);
    return QJsonObject{{QStringLiteral("active"), s_active.load(std::memory_order_seq_cst)},
                       {QStringLiteral("locked"), w ? queryLocked(w) : false},
                       {QStringLiteral("processControls"), int(__atomic_load_n(&s_processControlsCount, __ATOMIC_RELAXED))},
                       {QStringLiteral("rawTakes"), int(__atomic_load_n(&s_rawTakeCount, __ATOMIC_RELAXED))},
                       {QStringLiteral("lockRequests"), int(__atomic_load_n(&s_lockRequestCount, __ATOMIC_RELAXED))}};
}

} // namespace

void setStateOps(const StateOps* ops)
{
    s_stateOps.store(ops, std::memory_order_release);
}

void applyDeltaToView(void* view, int dx, int dy, const WaylandMouseLayout& l)
{
    if (!view || (dx == 0 && dy == 0))
        return;
    auto* bytes = static_cast<quint8*>(view);
    QMutex* lock = reinterpret_cast<QMutex*>(bytes + l.controlLockOffset);
    QMutexLocker guard(lock);
    auto* vecX = reinterpret_cast<qint32*>(bytes + l.mouseVecAtomOffset);
    auto* vecY = reinterpret_cast<qint32*>(bytes + l.mouseVecAtomOffset + 4);
    *vecX += dx;
    *vecY += dy;
}

bool onProcessControlsLocked(void* view)
{
    InFlightGuard flight;
    if (!s_active.load(std::memory_order_seq_cst))
        return false;
    wayland_mouse::Controller* w = s_wayland.load(std::memory_order_acquire);
    if (!w || !queryLocked(w) || !view)
        return false;
    int dx = 0, dy = 0;
    queryTakeDelta(w, &dx, &dy);
    applyDeltaToView(view, dx, dy, s_layout);
    atomicInc(&s_processControlsCount);
    return true;
}

bool rawMouseIsActive()
{
    InFlightGuard flight;
    if (s_active.load(std::memory_order_seq_cst)) {
        wayland_mouse::Controller* w = s_wayland.load(std::memory_order_acquire);
        if (w && queryLocked(w))
            return true;
    }
    return s_rawActivePtr && __atomic_load_n(s_rawActivePtr, __ATOMIC_ACQUIRE) != 0;
}

quint64 rawMouseTake()
{
    InFlightGuard flight;
    int dx = 0;
    int dy = 0;
    if (s_active.load(std::memory_order_seq_cst)) {
        wayland_mouse::Controller* w = s_wayland.load(std::memory_order_acquire);
        if (w && queryLocked(w)) {
            queryTakeDelta(w, &dx, &dy);
            atomicInc(&s_rawTakeCount);
            return quint64(quint32(dx)) | (quint64(quint32(dy)) << 32);
        }
    }
    if (s_rawXPtr)
        dx = __atomic_exchange_n(s_rawXPtr, 0, __ATOMIC_SEQ_CST);
    if (s_rawYPtr)
        dy = __atomic_exchange_n(s_rawYPtr, 0, __ATOMIC_SEQ_CST);
    return quint64(quint32(dx)) | (quint64(quint32(dy)) << 32);
}

void onGrabMouse(void* view)
{
    InFlightGuard flight;
    const bool fromSetCursor = t_keepLockAcrossRelease;
    t_keepLockAcrossRelease = false;
    if (!s_active.load(std::memory_order_seq_cst))
        return;
    wayland_mouse::Controller* w = s_wayland.load(std::memory_order_acquire);
    if (!w || !view)
        return;
    const auto* bytes = static_cast<const quint8*>(view);
    const bool freeMouse = bytes[s_layout.freeMouseOffset] != 0;
    const bool sceneRendered = bytes[s_layout.sceneRenderedOffset] != 0;
    auto* widget = reinterpret_cast<QWidget*>(view);
    if (!freeMouse && sceneRendered && queryHasFocus(widget)) {
        if (callLockForWidget(w, widget) && !fromSetCursor)
            atomicInc(&s_lockRequestCount);
    }
}

void onReleaseMouse()
{
    InFlightGuard flight;
    if (t_keepLockAcrossRelease) {
        t_keepLockAcrossRelease = false;
        return;
    }
    if (!s_active.load(std::memory_order_seq_cst))
        return;
    wayland_mouse::Controller* w = s_wayland.load(std::memory_order_acquire);
    if (w)
        callUnlock(w);
}

void onSetCursorBlank(void* view, void* sceneAtom)
{
    InFlightGuard flight;
    t_keepLockAcrossRelease = false;
    if (!s_active.load(std::memory_order_seq_cst))
        return;
    wayland_mouse::Controller* w = s_wayland.load(std::memory_order_acquire);
    if (!w || !view)
        return;
    const auto* bytes = static_cast<const quint8*>(view);
    const bool freeMouse = bytes[s_layout.freeMouseOffset] != 0;
    const bool sceneRendered = bytes[s_layout.sceneRenderedOffset] != 0;
    auto* widget = reinterpret_cast<QWidget*>(view);
    QCoreApplication* app = QCoreApplication::instance();
    const bool connected = app && s_isSceneConnected && s_isSceneConnected(app);
    const bool inTransition = sceneAtom && s_isInTransition && s_isInTransition(sceneAtom);
    // Lock in blank-cursor character-look mode whenever focused, even if MouseGrab is false.
    // OpenShores 2.0.9.6 AuDesignerView::SetCursor(DaPerson*) (0xa89324..0xa893a7) exits every
    // branch after setCursorBlankRva via 0xa89288 -> ReleaseMouse() or 0xa893a7 -> GrabMouse(),
    // and both clear t_keepLockAcrossRelease immediately.
    if (!freeMouse && sceneRendered && sceneAtom && !inTransition && connected && queryHasFocus(widget)) {
        if (callLockForWidget(w, widget)) {
            t_keepLockAcrossRelease = true;
            atomicInc(&s_lockRequestCount);
            return;
        }
    }
    callUnlock(w);
}

volatile long* processControlsCounter() { return &s_processControlsCount; }
volatile long* rawTakeCounter() { return &s_rawTakeCount; }
volatile long* lockRequestCounter() { return &s_lockRequestCount; }
int inFlightCount() { return s_inFlight.load(std::memory_order_acquire); }

} // namespace waylandMouseHook

bool checkWaylandMouseLayout(quintptr base, const WaylandMouseLayout& l, QString* why)
{
    using waylandMouseHook::hasEndbr64;
    auto fail = [&](const QString& msg) {
        if (why)
            *why = msg;
        return false;
    };
    if (!base || !l.rawIsActiveRva || !l.rawTakeRva || !l.rawActiveVarRva || !l.rawXVarRva || !l.rawYVarRva ||
        !l.grabMouseRva || !l.releaseMouseRva || !l.setCursorRva || !l.setCursorBlankRva || !l.gpAuGlobalRva ||
        !l.isSceneConnectedRva || !l.isInTransitionRva || !l.processPart0Rva || !l.processGrabRva ||
        !l.processUiRva || !l.freeMouseOffset || !l.mouseGrabbedOffset || !l.sceneRenderedOffset ||
        !l.mouseVecAtomOffset || !l.controlLockOffset) {
        return fail(QStringLiteral("Wayland mouse-look layout is incomplete for this build"));
    }
    if (!hasEndbr64(base + l.rawIsActiveRva))
        return fail(QStringLiteral("AuRawMouse::IsActive prologue mismatch"));
    if (!hasEndbr64(base + l.rawTakeRva))
        return fail(QStringLiteral("AuRawMouse::Take prologue mismatch"));
    if (!hasEndbr64(base + l.grabMouseRva))
        return fail(QStringLiteral("AuDesignerView::GrabMouse prologue mismatch"));
    if (!hasEndbr64(base + l.releaseMouseRva))
        return fail(QStringLiteral("AuDesignerView::ReleaseMouse prologue mismatch"));

    auto matchAt = [&](quint32 rva, const QByteArray& expect, const char* name) {
        if (std::memcmp(reinterpret_cast<const void*>(base + rva), expect.constData(), size_t(expect.size())) != 0)
            return fail(QStringLiteral("%1 bytes do not match this build").arg(QLatin1String(name)));
        return true;
    };
    if (!matchAt(l.rawIsActiveRva + 4, waylandMouseHook::expectedIsActivePatch(l), "AuRawMouse::IsActive"))
        return false;
    if (!matchAt(l.rawTakeRva + 4, waylandMouseHook::expectedTakePatch(l), "AuRawMouse::Take"))
        return false;
    if (!matchAt(l.grabMouseRva + 4, waylandMouseHook::expectedGrabPatch(l), "AuDesignerView::GrabMouse"))
        return false;
    if (!matchAt(l.releaseMouseRva + 4, waylandMouseHook::expectedReleasePatch(), "AuDesignerView::ReleaseMouse"))
        return false;
    if (!matchAt(l.setCursorBlankRva, waylandMouseHook::expectedSetCursorBlankPatch(l),
                 "AuDesignerView::SetCursor(DaPerson*)"))
        return false;
    if (!matchAt(l.processGrabRva, waylandMouseHook::expectedProcessGrabPatch(),
                 "AuDesignerView::ProcessControls() [clone .part.0]"))
        return false;
    if (why)
        why->clear();
    return true;
}

bool installWaylandMouseLook(quintptr base, const WaylandMouseLayout& l, wayland_mouse::Controller* ctrl,
                             GuardState* state, PatchWriteFn write)
{
    using namespace waylandMouseHook;
    state->installed = false;
    if (!ctrl) {
        state->why = QStringLiteral("no Wayland mouse controller");
        return false;
    }
    if (!checkWaylandMouseLayout(base, l, &state->why))
        return false;
    if (s_block.code) {
        state->why = QStringLiteral("Wayland mouse-look hooks are already installed");
        return false;
    }

    const codepatch::NearBlock block = codepatch::allocNear(base + l.processGrabRva);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for Wayland mouse-look stubs");
        return false;
    }

    // Build all 6 stubs inside block.code (16-byte aligned between stubs).
    quintptr cursor = reinterpret_cast<quintptr>(block.code);
    auto placeStub = [&](const QByteArray& stub) -> quintptr {
        const quintptr start = cursor;
        std::memcpy(reinterpret_cast<void*>(start), stub.constData(), size_t(stub.size()));
        cursor += quintptr((stub.size() + 15) & ~15);
        return start;
    };

    bool ok = true;
    QVector<SavedPatchSite> sites;

    // 1. AuRawMouse::IsActive()+4 -> movabs rax, rawMouseIsActive; jmp rax
    {
        QByteArray stub = QByteArray::fromHex("48b8");
        appendU64(stub, quint64(reinterpret_cast<quintptr>(&rawMouseIsActive)));
        stub.append(QByteArray::fromHex("ffe0"));
        const quintptr target = placeStub(stub);
        const quintptr patchAt = base + l.rawIsActiveRva + 4;
        const QByteArray expect = expectedIsActivePatch(l);
        sites.append({patchAt, expect, makeAbsJmp(patchAt, target, expect.size(), &ok)});
    }
    // 2. AuRawMouse::Take()+4 -> movabs rax, rawMouseTake; jmp rax
    {
        QByteArray stub = QByteArray::fromHex("48b8");
        appendU64(stub, quint64(reinterpret_cast<quintptr>(&rawMouseTake)));
        stub.append(QByteArray::fromHex("ffe0"));
        const quintptr target = placeStub(stub);
        const quintptr patchAt = base + l.rawTakeRva + 4;
        const QByteArray expect = expectedTakePatch(l);
        sites.append({patchAt, expect, makeAbsJmp(patchAt, target, expect.size(), &ok)});
    }
    // 3. AuDesignerView::GrabMouse()+4 -> push rdi; call onGrabMouse; pop rdi; cmpb $0,off(rdi); jmp resume
    {
        const quintptr start = cursor;
        QByteArray stub = QByteArray::fromHex("5748b8");
        appendU64(stub, quint64(reinterpret_cast<quintptr>(&onGrabMouse)));
        stub.append(QByteArray::fromHex("ffd05f"));
        stub.append(expectedGrabPatch(l));
        ok = ok && appendRel32Jmp(stub, start, base + l.grabMouseRva + 11);
        placeStub(stub);
        const quintptr patchAt = base + l.grabMouseRva + 4;
        const QByteArray expect = expectedGrabPatch(l);
        sites.append({patchAt, expect, makeAbsJmp(patchAt, start, expect.size(), &ok)});
    }
    // 4. AuDesignerView::ReleaseMouse()+4 -> push rdi; call onReleaseMouse; pop rdi; push r12; push rbx; sub $8,rsp; jmp resume
    {
        const quintptr start = cursor;
        QByteArray stub = QByteArray::fromHex("5748b8");
        appendU64(stub, quint64(reinterpret_cast<quintptr>(&onReleaseMouse)));
        stub.append(QByteArray::fromHex("ffd05f"));
        stub.append(expectedReleasePatch());
        ok = ok && appendRel32Jmp(stub, start, base + l.releaseMouseRva + 11);
        placeStub(stub);
        const quintptr patchAt = base + l.releaseMouseRva + 4;
        const QByteArray expect = expectedReleasePatch();
        sites.append({patchAt, expect, makeAbsJmp(patchAt, start, expect.size(), &ok)});
    }
    // 5. AuDesignerView::SetCursor(DaPerson*) blank-cursor branch -> save caller-saved, call onSetCursorBlank(rbp, r12), load gp_AuGlobal, jmp resume
    {
        const quintptr start = cursor;
        QByteArray stub = QByteArray::fromHex("515256574150415141524153" // push rcx,rdx,rsi,rdi,r8,r9,r10,r11
                                              "4889ef4c89e6"             // mov rdi,rbp; mov rsi,r12
                                              "48b8");
        appendU64(stub, quint64(reinterpret_cast<quintptr>(&onSetCursorBlank)));
        stub.append(QByteArray::fromHex("ffd0"
                                        "415b415a415941585f5e5a59" // pop r11,r10,r9,r8,rdi,rsi,rdx,rcx
                                        "48b8"));
        appendU64(stub, quint64(base + l.gpAuGlobalRva));
        ok = ok && appendRel32Jmp(stub, start, base + l.setCursorBlankRva + 7);
        placeStub(stub);
        const quintptr patchAt = base + l.setCursorBlankRva;
        const QByteArray expect = expectedSetCursorBlankPatch(l);
        sites.append({patchAt, expect, makeAbsJmp(patchAt, start, expect.size(), &ok)});
    }
    // 6. AuDesignerView::ProcessControls() [clone .part.0] grab block -> call onProcessControlsLocked(rbp); if true jmp processUiRva; else orig+resume
    {
        const quintptr start = cursor;
        QByteArray stub = QByteArray::fromHex("4889ef48b8"); // mov rdi,rbp; movabs rax,...
        appendU64(stub, quint64(reinterpret_cast<quintptr>(&onProcessControlsLocked)));
        stub.append(QByteArray::fromHex("ffd084c07405")); // call rax; test al,al; jz +5
        ok = ok && appendRel32Jmp(stub, start, base + l.processUiRva);
        stub.append(QByteArray::fromHex("4889ef")); // mov rdi,rbp
        stub.append(expectedProcessGrabPatch());
        ok = ok && appendRel32Jmp(stub, start, base + l.processGrabRva + 9);
        placeStub(stub);
        const quintptr patchAt = base + l.processGrabRva;
        const QByteArray expect = expectedProcessGrabPatch();
        sites.append({patchAt, expect, makeAbsJmp(patchAt, start, expect.size(), &ok)});
    }

    if (!ok) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("Wayland mouse-look stubs are out of rel32 jump range");
        return false;
    }
    if (!codepatch::finishCode(block)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make Wayland mouse-look stubs executable");
        return false;
    }

    s_active.store(false, std::memory_order_release);
    s_layout = l;
    s_base = base;
    s_rawActivePtr = reinterpret_cast<volatile qint32*>(base + l.rawActiveVarRva);
    s_rawXPtr = reinterpret_cast<volatile qint32*>(base + l.rawXVarRva);
    s_rawYPtr = reinterpret_cast<volatile qint32*>(base + l.rawYVarRva);
    s_isSceneConnected = l.isSceneConnectedRva ? reinterpret_cast<bool (*)(const void*)>(base + l.isSceneConnectedRva) : nullptr;
    s_isInTransition = l.isInTransitionRva ? reinterpret_cast<bool (*)(const void*)>(base + l.isInTransitionRva) : nullptr;
    s_wayland.store(ctrl, std::memory_order_release);

    QStringList notes;
    for (int i = 0; i < sites.size(); ++i) {
        QString why;
        if (write(sites[i].at, sites[i].expect, sites[i].patch, &why)) {
            if (!why.isEmpty())
                notes.append(why);
            continue;
        }
        bool allUndone = true;
        for (int k = i - 1; k >= 0; --k) {
            QString undoWhy;
            if (!write(sites[k].at, sites[k].patch, sites[k].expect, &undoWhy))
                allUndone = false;
        }
        while (s_inFlight.load(std::memory_order_seq_cst) != 0)
            QThread::yieldCurrentThread();
        t_keepLockAcrossRelease = false;
        s_wayland.store(nullptr, std::memory_order_release);
        if (allUndone && i == 0) {
            codepatch::freeNear(block);
            state->why = why;
            return false;
        }
        if (allUndone) {
            // Earlier sites were briefly live before rollback: keep the stub page mapped.
            s_retiredBlocks.append(block);
            state->why = why;
            return false;
        }
        s_block = block;
        s_savedSites = sites;
        state->installed = true;
        state->why = QStringLiteral("partially installed: %1, and an earlier site couldn't be restored; stubs stay inert").arg(why);
        return true;
    }

    s_block = block;
    s_savedSites = sites;
    s_active.store(true, std::memory_order_release);
    state->fired = processControlsCounter();
    state->details = statusDetails;
    state->installed = true;
    state->why = notes.join(QStringLiteral("; "));
    return true;
}

void uninstallWaylandMouseLook(PatchWriteFn write)
{
    using namespace waylandMouseHook;
    // Dekker pair with InFlightGuard::ctor (seq_cst fetch_add) and s_active.load(seq_cst) so no
    // reader can miss s_active=false while uninstall skips waiting for that reader's s_inFlight bump.
    s_active.store(false, std::memory_order_seq_cst);
    t_keepLockAcrossRelease = false;

    for (int i = s_savedSites.size() - 1; i >= 0; --i) {
        QString why;
        write(s_savedSites[i].at, s_savedSites[i].patch, s_savedSites[i].expect, &why);
    }
    s_savedSites.clear();

    // Drain any thread already inside a C++ hook before clearing s_wayland so the caller can
    // safely destroy the wayland_mouse::Controller right after this returns.
    while (s_inFlight.load(std::memory_order_seq_cst) != 0)
        QThread::yieldCurrentThread();
    s_wayland.store(nullptr, std::memory_order_release);

    // Keep the stub page mapped for process lifetime so an AuModel thread that jumped into the
    // 5-byte entry right before restore can finish its inert fallback without hitting unmapped code.
    if (s_block.code) {
        s_retiredBlocks.append(s_block);
        s_block = codepatch::NearBlock{};
    }
}

#else // !__linux__

namespace waylandMouseHook {
void setStateOps(const StateOps*) {}
void applyDeltaToView(void*, int, int, const WaylandMouseLayout&) {}
bool onProcessControlsLocked(void*) { return false; }
bool rawMouseIsActive() { return false; }
quint64 rawMouseTake() { return 0; }
void onGrabMouse(void*) {}
void onReleaseMouse() {}
void onSetCursorBlank(void*, void*) {}
static volatile long s_zero = 0;
volatile long* processControlsCounter() { return &s_zero; }
volatile long* rawTakeCounter() { return &s_zero; }
volatile long* lockRequestCounter() { return &s_zero; }
int inFlightCount() { return 0; }
} // namespace waylandMouseHook

bool checkWaylandMouseLayout(quintptr, const WaylandMouseLayout&, QString* why)
{
    if (why)
        *why = QStringLiteral("Linux Wayland only");
    return false;
}

bool installWaylandMouseLook(quintptr, const WaylandMouseLayout&, wayland_mouse::Controller*, GuardState* state,
                             PatchWriteFn)
{
    state->installed = false;
    state->why = QStringLiteral("Linux Wayland only");
    return false;
}

void uninstallWaylandMouseLook(PatchWriteFn) {}

#endif // __linux__
