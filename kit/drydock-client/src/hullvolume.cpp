// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// see hullvolume.h and the citation above each function.
#include "hullvolume.h"

#include "hullvoxels.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonObject>
#include <QImage>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QProgressDialog>

#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <new>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

struct Point3
{
    double x = 0, y = 0, z = 0; // AuPoint: three doubles (math/aupoint.h)
};

using OldPlanFn = const quint8* (*)(const void* parts);
using HullExtentsFn = void (*)(const void* parts, Point3* min, Point3* max);
using MapDtorFn = void (*)(void* map);
using IsOmittedFn = bool (*)(const void* part);
using HullVolumeVoxelsFn = quint32 (*)(const void* part, quint16 partId, const void* parts, void* map, double voxelSize);

// What install found. Set once, before the first write, and never changed after.
struct Bound
{
    hullvoxels::MatrixConstants constants{};
    hullvoxels::GameFns fns;
    double voxelSize = 0;
    double cubic = 0;
    OldPlanFn oldPlan = nullptr;
    HullExtentsFn hullExtents = nullptr;
    MapDtorFn mapDtor = nullptr;
};
Bound g_bound;

volatile long s_runs = 0;
volatile long s_hulls = 0;
volatile long s_passed = 0;
volatile long s_passReason = 0; // hullvolume::PassReason of the last loop handed back
volatile long s_done = 0;

// The last finished count (hullvolume::lastRun). Written by the thread that ran it, under the lock, at its end.
QMutex s_lastLock;
hullvolume::LastRun s_last;

inline void hvInc(volatile long* p)
{
#ifdef _WIN32
    InterlockedIncrement(p);
#else
    __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST);
#endif
}

inline void hvSet(volatile long* p, long v)
{
#ifdef _WIN32
    InterlockedExchange(p, v);
#else
    __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
#endif
}

// One HullVolume call on this thread: the QMap the client's HullVolumeVoxels gets, and the bit set beside it.
struct Session
{
    void* map; // a QMap<AuPoint, bool>: its d pointer, starting as QMapDataBase::shared_null
    hullvoxels::Voxels voxels;
    Session* outer;
    hullvolume::LastRun run; // what this count did, published when it ends
    Session();
    ~Session();
};
thread_local Session* t_session = nullptr;

Session::Session()
    : map(const_cast<QMapDataBase*>(&QMapDataBase::shared_null)), outer(t_session)
{
    t_session = this;
}

Session::~Session()
{
    t_session = outer;
    g_bound.mapDtor(&map); // the client's own ~QMap, as HullVolume ends
    {
        QMutexLocker lock(&s_lastLock);
        s_last = run;
    }
    hvInc(&s_done);
}

// QMapNode<AuPoint, bool>: QMapNodeBase (p, left, right), then the key's x, y, z (QMapData<AuPoint,bool>::findNode,
// 2.0.9 RVA 0x1d7b690, reads them at +0x18, +0x20, +0x28). The header is at d+8, so the root (header.left) is
// at d+0x10.
void addMapKeys(void* map, hullvoxels::Voxels& out)
{
    const quint8* d = static_cast<const quint8*>(map);
    const quint8* root = *reinterpret_cast<const quint8* const*>(d + 0x10);
    QVector<const quint8*> todo;
    if (root)
        todo.append(root);
    while (!todo.isEmpty()) {
        const quint8* n = todo.takeLast();
        double k[3];
        std::memcpy(k, n + 0x18, sizeof k);
        out.insert(k[0], k[1], k[2]);
        for (int child : {0x8, 0x10})
            if (const quint8* c = *reinterpret_cast<const quint8* const*>(n + child))
                todo.append(c);
    }
}

template <class Fn>
Fn slot(const void* object, int offset)
{
    const quint8* vtable = *static_cast<const quint8* const*>(object);
    return *reinterpret_cast<const Fn*>(vtable + offset);
}

// AuScParts::HullVolume() and HullVolume(QProgressDialog&), OpenShoresMain@1c3109d
// src/lib/data/designs/auscparts.cpp:5252-5284 and 5287-5321, checked against 2.0.9 (RVAs 0x1687070 and
// 0x1686e20; the code's bytes are pinned by hash). Every step is the client's, in the client's order; only the
// voxel set is the hook's (hullvolume.h).
// The header says: "This is a gruesome function. Cache the result, please." (OpenShoresMain@1c3109d
// src/lib/data/designs/auscparts.h:669). Measured, 1,574 m ship, 2.0.9 client's own code on an i7-10750H: the
// voxel loop took 249 s at a 5.7 GB peak; this one takes 4.3 s at a 0.28 GB peak (whole test process).
#ifdef _WIN32
quint32 hullVolume(const void* parts, QProgressDialog* progress)
{
    hvInc(&s_runs);
    const quint8* plan = g_bound.oldPlan(parts);
    if (plan && plan[kOldPlanIsCompact])
        return *reinterpret_cast<const quint32*>(plan + kOldPlanHullVolume);
    Session s;
    const double voxelSize = g_bound.voxelSize;
    quint64 sumHullVol = 0;
    // The parts hash (AuScParts is a QHash<quint16, AuScPart*>), walked as the client's inlined
    // const_iterator does: the first bucket that isn't the end marker, then QHashData::nextNode until it
    // returns the hash's d pointer (read again each time, as the client does).
    QHashData* const* dp = static_cast<QHashData* const*>(parts);
    QHashData* d = *dp;
    QHashData::Node* n = nullptr;
    for (int i = 0; i < d->numBuckets; ++i)
        if (d->buckets[i] != reinterpret_cast<QHashData::Node*>(d)) {
            n = d->buckets[i];
            break;
        }
    while (n) {
        const quint8* node = reinterpret_cast<const quint8*>(n);
        const void* part = *reinterpret_cast<void* const*>(node + 0x10);
        const quint16 key = *reinterpret_cast<const quint16*>(node + 0xc);
        if (!slot<IsOmittedFn>(part, kPartIsOmittedSlot)(part))
            sumHullVol += slot<HullVolumeVoxelsFn>(part, kPartHullVolumeVoxelsSlot)(part, key, parts, &s.map, voxelSize);
        if (progress) {
            progress->setValue(progress->value() + 1);
            if (progress->wasCanceled()) {
                s.run.canceled = true;
                return 0;
            }
        }
        n = QHashData::nextNode(n);
        if (n == reinterpret_cast<QHashData::Node*>(*dp))
            break;
    }
    // voxels.size(): the hook's points and any the client put in the map itself.
    addMapKeys(s.map, s.voxels);
    const quint32 voxVol = s.voxels.count();
    s.run.voxels = voxVol;

    Point3 min, max;
    g_bound.hullExtents(parts, &min, &max);
    // As 2.0.9 computes it: (dy * dx) * dz, times CubicMetersPerCubicFoot, ceil, then cvttsd2si to 64 bits and
    // the low 32 bits.
    const double extVol = ((max.y - min.y) * (max.x - min.x)) * (max.z - min.z) * g_bound.cubic;
    const quint32 boxVol = quint32(_mm_cvttsd_si64(_mm_set_sd(std::ceil(extVol))));
    if (boxVol < voxVol && boxVol < sumHullVol)
        s.run.result = boxVol;
    else if (voxVol < sumHullVol)
        s.run.result = voxVol;
    else
        s.run.result = quint32(sumHullVol);
    return s.run.result;
}

quint32 hullVolumePlain(const void* parts)
{
    return hullVolume(parts, nullptr);
}

quint32 hullVolumeProgress(const void* parts, QProgressDialog* progress)
{
    return hullVolume(parts, progress);
}

bool imageIsNull(const void* image)
{
    return static_cast<const QImage*>(image)->isNull();
}

void put32(QByteArray& b, qint32 v)
{
    b.append(reinterpret_cast<const char*>(&v), 4);
}

void put64(QByteArray& b, quint64 v)
{
    b.append(reinterpret_cast<const char*>(&v), 8);
}

int callsTo(const quint8* code, int size, quint32 codeRva, quint32 target)
{
    int n = 0;
    for (int i = 0; i + 5 <= size; ++i) {
        if (code[i] != 0xe8)
            continue;
        qint32 r;
        std::memcpy(&r, code + i + 1, 4);
        if (qint64(codeRva) + i + 5 + r == qint64(target))
            ++n;
    }
    return n;
}

double readDouble(quintptr at)
{
    double d;
    std::memcpy(&d, reinterpret_cast<const void*>(at), sizeof d);
    return d;
}
#endif

} // namespace

const char* hullHashedName(int i)
{
    static const char* const names[kHullHashedFunctions] = {
        "AuScParts::HullVolume(QProgressDialog&)", "AuScParts::HullVolume()", "AuScHull::HullVolumeVoxels",
        "AuScSilhouette3d::IsInside [clone .part.0]", "AuScSilhouette3d::IsInside",
        "AuScSilhouette3d::IsPointInSilhouette"};
    return i >= 0 && i < kHullHashedFunctions ? names[i] : "?";
}

bool hullConstantsFromBlock(const QByteArray& block, hullvoxels::MatrixConstants* out)
{
    if (block.size() != kHullConstantsSize)
        return false;
    // The block starts at 0x1429789d0 in 2.0.9; IsInside reads: +0x10 1.0, +0x20..+0x58 XZ, +0x60..+0x88 YZ (and
    // +0x50 again for the YZ diagonal), +0xc0 0.5. The sign mask at +0 is what its negations use.
    auto at = [&](int off) {
        double d;
        std::memcpy(&d, block.constData() + off, sizeof d);
        return d;
    };
    out->one = at(0x10);
    out->c30 = at(0x20);
    out->c38 = at(0x28);
    out->c40 = at(0x30);
    out->c50 = at(0x40);
    out->c58 = at(0x48);
    out->c60 = at(0x50);
    out->c70 = at(0x60);
    out->c78 = at(0x68);
    out->c80 = at(0x70);
    out->c88 = at(0x78);
    out->c90 = at(0x80);
    out->c98 = at(0x88);
    out->half = at(0xc0);
    quint64 sign;
    std::memcpy(&sign, block.constData(), 8);
    return sign == 0x8000000000000000ull && out->one == 1.0 && out->half == 0.5;
}

QByteArray hullUnwindInfo(quintptr base, quint32 functionRva, quint32 cover)
{
#ifdef _WIN32
    // The loaded image's headers: e_lfanew, then the optional header's exception directory (entry 3).
    const quint8* img = reinterpret_cast<const quint8*>(base);
    if (img[0] != 'M' || img[1] != 'Z')
        return {};
    quint32 pe, excRva, excSize;
    std::memcpy(&pe, img + 0x3c, 4);
    if (std::memcmp(img + pe, "PE\0\0", 4) != 0)
        return {};
    std::memcpy(&excRva, img + pe + 24 + 112 + 3 * 8, 4);
    std::memcpy(&excSize, img + pe + 24 + 112 + 3 * 8 + 4, 4);
    for (quint32 at = 0; excRva && at + 12 <= excSize; at += 12) {
        quint32 e[3];
        std::memcpy(e, img + excRva + at, 12);
        if (e[0] != functionRva)
            continue;
        if (cover < e[0] || cover >= e[1] || (e[2] & 3))
            return {};
        const quint8* info = img + e[2];
        return QByteArray(reinterpret_cast<const char*>(info), 4 + 2 * info[2]);
    }
#else
    Q_UNUSED(base);
    Q_UNUSED(functionRva);
    Q_UNUSED(cover);
#endif
    return {};
}

bool hullStubUnwind(const QByteArray& client, QByteArray* out)
{
    out->clear();
    const auto* u = reinterpret_cast<const quint8*>(client.constData());
    if (client.size() < 4 || (u[0] & 7) != 1 || ((u[0] >> 3) & 4) /* UNW_FLAG_CHAININFO */ || (u[3] & 0x0f) != 0 ||
        client.size() != 4 + 2 * u[2] || u[2] + 1 > 255)
        return false;
    QByteArray codes = client.mid(4);
    for (int i = 0; i < codes.size(); i += 2) {
        const int op = quint8(codes[i + 1]) & 0x0f, info = quint8(codes[i + 1]) >> 4;
        int n;
        switch (op) {
        case 0: // UWOP_PUSH_NONVOL
        case 2: // UWOP_ALLOC_SMALL
            n = 1;
            break;
        case 1: // UWOP_ALLOC_LARGE
            n = info == 0 ? 2 : info == 1 ? 3 : 0;
            break;
        case 4: // UWOP_SAVE_NONVOL
        case 8: // UWOP_SAVE_XMM128
            n = 2;
            break;
        case 5: // UWOP_SAVE_NONVOL_FAR
        case 9: // UWOP_SAVE_XMM128_FAR
            n = 3;
            break;
        default: // SET_FPREG (no frame register here), PUSH_MACHFRAME, or unknown
            n = 0;
        }
        if (!n || i + 2 * n > codes.size())
            return false;
        codes[i] = 0; // applies from the stub's first byte: the client's prolog is done when the stub runs
        i += 2 * (n - 1);
    }
    const int count = u[2] + 1;
    out->append(char(0x01));       // version 1, no flags
    out->append(char(0x04));       // prolog: sub rsp,0x40 (4 bytes)
    out->append(char(count));
    out->append(char(0x00));       // no frame register
    out->append(char(0x04));       // at offset 4:
    out->append(char(0x72));       // UWOP_ALLOC_SMALL, (0x40 - 8) / 8 = 7
    out->append(codes);
    if (count & 1)
        out->append(2, char(0));   // the code array is padded to an even count
    return true;
}

bool installHullVolumeFix(quintptr base, const HullVolumeLayout& l, const int sizes[kHullHashedFunctions],
                          const QByteArray& voxelsUnwind, GuardState* state, PatchWriteFn write)
{
#ifndef _WIN32
    Q_UNUSED(base);
    Q_UNUSED(l);
    Q_UNUSED(sizes);
    Q_UNUSED(voxelsUnwind);
    Q_UNUSED(write);
    state->installed = false;
    state->why = QStringLiteral("hullVolumeFix isn't ported to Linux SysV ABI yet");
    return false;
#else
    state->installed = false;
    if (!l.hullVolumeRva || !l.hullVolumeProgressRva || !l.voxelsRva) {
        state->why = QStringLiteral("this build's hull volume code hasn't been checked");
        return false;
    }
    const quint32 rvas[kHullHashedFunctions] = {l.hullVolumeProgressRva, l.hullVolumeRva, l.voxelsRva,
                                                l.isInsidePartRva, l.isInsideRva, l.pointInSilhouetteRva};
    for (int i = 0; i < kHullHashedFunctions; ++i) {
        if (sizes[i] <= 0 || sizes[i] > 0x10000 || !l.hashes[i]) {
            state->why = QStringLiteral("can't size %1").arg(QLatin1String(hullHashedName(i)));
            return false;
        }
        const QByteArray code = QByteArray::fromRawData(reinterpret_cast<const char*>(base + rvas[i]), sizes[i]);
        if (QCryptographicHash::hash(code, QCryptographicHash::Sha256).toHex() != QByteArray(l.hashes[i])) {
            state->why = QStringLiteral("%1 isn't the pinned code (already patched, or another build)")
                             .arg(QLatin1String(hullHashedName(i)));
            return false;
        }
    }
    // The loop site: inside HullVolumeVoxels, as pinned, its jle going to loopDoneRva.
    const QByteArray site = QByteArray::fromHex(l.loopSite ? l.loopSite : "");
    const int siteAt = int(l.loopRva) - int(l.voxelsRva);
    if (site.size() != kHullLoopSiteSize || siteAt < 0 || siteAt + kHullLoopSiteSize > sizes[2] ||
        l.loopBodyRva != l.loopRva + kHullLoopSiteSize ||
        std::memcmp(reinterpret_cast<const void*>(base + l.loopRva), site.constData(), size_t(site.size())) != 0) {
        state->why = QStringLiteral("the loop in HullVolumeVoxels isn't the pinned instructions");
        return false;
    }
    qint32 jle;
    std::memcpy(&jle, site.constData() + kHullLoopSiteSize - 4, 4);
    if (quint8(site.at(kHullLoopSiteSize - 6)) != 0x0f || quint8(site.at(kHullLoopSiteSize - 5)) != 0x8e ||
        qint64(l.loopRva) + kHullLoopSiteSize + jle != qint64(l.loopDoneRva)) {
        state->why = QStringLiteral("the loop's exit isn't where it was pinned");
        return false;
    }
    // The functions the port calls are the ones the client's HullVolume calls.
    const quint8* hvp = reinterpret_cast<const quint8*>(base + l.hullVolumeProgressRva);
    const quint8* hv = reinterpret_cast<const quint8*>(base + l.hullVolumeRva);
    const quint8* vox = reinterpret_cast<const quint8*>(base + l.voxelsRva);
    if (callsTo(hvp, sizes[0], l.hullVolumeProgressRva, l.oldPlanRva) != 1 ||
        callsTo(hv, sizes[1], l.hullVolumeRva, l.oldPlanRva) != 1 ||
        callsTo(hvp, sizes[0], l.hullVolumeProgressRva, l.hullExtentsRva) != 1 ||
        callsTo(hv, sizes[1], l.hullVolumeRva, l.hullExtentsRva) != 1 ||
        callsTo(hvp, sizes[0], l.hullVolumeProgressRva, l.mapDtorRva) < 1 ||
        callsTo(vox, sizes[2], l.voxelsRva, l.isInsideRva) != 3 ||
        callsTo(reinterpret_cast<const quint8*>(base + l.isInsidePartRva), sizes[3], l.isInsidePartRva,
                l.pointInSilhouetteRva) != 3) {
        state->why = QStringLiteral("HullVolume or IsInside doesn't call the pinned functions");
        return false;
    }
    const QByteArray consts = QByteArray::fromHex(l.constants ? l.constants : "");
    hullvoxels::MatrixConstants c{};
    if (consts.size() != kHullConstantsSize ||
        std::memcmp(reinterpret_cast<const void*>(base + l.constantsRva), consts.constData(), size_t(consts.size())) != 0 ||
        !hullConstantsFromBlock(consts, &c)) {
        state->why = QStringLiteral("IsInside's matrix constants aren't the pinned values");
        return false;
    }
    const double voxelSize = readDouble(base + l.feetRva);
    const double cubic = readDouble(base + l.cubicRva);
    if (voxelSize != 3.28083989501312 || cubic != 0.0283168466) {
        state->why = QStringLiteral("the voxel size or the cubic meter factor isn't the pinned value");
        return false;
    }
    QByteArray stubUnwind;
    if (voxelsUnwind.isEmpty() || voxelsUnwind.toHex() != QByteArray(l.voxelsUnwind ? l.voxelsUnwind : "") ||
        !hullStubUnwind(voxelsUnwind, &stubUnwind)) {
        state->why = QStringLiteral("HullVolumeVoxels' unwind data isn't the pinned bytes");
        return false;
    }

    const quintptr siteAddr = base + l.loopRva;
    const codepatch::NearBlock block = codepatch::allocNear(siteAddr);
    if (!block.code) {
        state->why = QStringLiteral("no memory near the client's code for the jumps");
        return false;
    }
    // The loop stub. At the site rsp is 16-aligned (8 pushes and sub rsp,0x258 after the call) and the loop's
    // inputs are: [rsp+0x28] xvox, r13d yvox, edi zvox, [rsp+0x70] mymin (three doubles), xmm7 the voxel size,
    // r12 the map, r15 the silhouette. Only volatile registers are used; none is live at the site.
    QByteArray code = QByteArray::fromHex(
        "4883ec40"              // sub rsp,0x40
        "8b442468"              // mov eax,[rsp+0x68]      xvox
        "89442420"              // mov [rsp+0x20],eax
        "44896c2428"            // mov [rsp+0x28],r13d     yvox
        "897c2430"              // mov [rsp+0x30],edi      zvox
        "4c89f9"                // mov rcx,r15             silhouette
        "488d9424b0000000"      // lea rdx,[rsp+0xb0]      mymin
        "4d89e0"                // mov r8,r12              map
        "660f28df"              // movapd xmm3,xmm7        voxel size
        "48b8");                // mov rax,imm64
    put64(code, quint64(reinterpret_cast<quintptr>(&hullvolume::hullLoopFromClient)));
    code.append(QByteArray::fromHex("ffd0"         // call rax
                                    "4883c440"));  // add rsp,0x40
    // The unwind data covers the stub up to here: from the sub to the add (the call's return address) the stack
    // is the stub's 0x40 bytes on HullVolumeVoxels' frame. The rest only tests, jumps and replays four
    // register/stack instructions, and calls nothing.
    const int unwoundEnd = code.size();
    code.append(QByteArray::fromHex("85c0"         // test eax,eax
                                    "7406"         // je the client's loop
                                    "ff25"));      // jmp [done]
    const int doneRef1 = code.size();
    put32(code, 0);
    code.append(site.left(kHullLoopSiteSize - 6)); // the client's own first four instructions
    code.append(QByteArray::fromHex("7e06" "ff25")); // jle -> jmp [done]; else jmp [body]
    const int bodyRef = code.size();
    put32(code, 0);
    code.append(QByteArray::fromHex("ff25"));
    const int doneRef2 = code.size();
    put32(code, 0);
    // The two HullVolume thunks: jmp [rip+0]; dq fn.
    const int thunkProgress = code.size();
    code.append(QByteArray::fromHex("ff2500000000"));
    put64(code, quint64(reinterpret_cast<quintptr>(&hullVolumeProgress)));
    const int thunkPlain = code.size();
    code.append(QByteArray::fromHex("ff2500000000"));
    put64(code, quint64(reinterpret_cast<quintptr>(&hullVolumePlain)));
    // Absolute targets for the stub.
    const int doneSlot = code.size();
    put64(code, quint64(base + l.loopDoneRva));
    const int bodySlot = code.size();
    put64(code, quint64(base + l.loopBodyRva));
    auto fixRip = [&](int ref, int slotAt) {
        const qint32 rel = qint32(slotAt - (ref + 4));
        std::memcpy(code.data() + ref, &rel, 4);
    };
    fixRip(doneRef1, doneSlot);
    fixRip(bodyRef, bodySlot);
    fixRip(doneRef2, doneSlot);
    std::memcpy(block.code, code.constData(), size_t(code.size()));
    // The stub's RUNTIME_FUNCTION at the start of the data page, its unwind info right after (DWORD-aligned).
    auto* table = reinterpret_cast<RUNTIME_FUNCTION*>(block.data);
    const DWORD dataRva = DWORD(block.data - block.code);
    std::memcpy(block.data + 0x10, stubUnwind.constData(), size_t(stubUnwind.size()));
    table->BeginAddress = 0;
    table->EndAddress = DWORD(unwoundEnd);
    table->UnwindData = dataRva + 0x10;

    struct Write
    {
        quintptr at;
        QByteArray expect, bytes;
    };
    QVector<Write> writes;
    auto jmpTo = [&](quintptr at, quintptr to, Write* w) {
        qint32 rel = 0;
        if (!codepatch::rel32(at, 5, to, &rel))
            return false;
        w->at = at;
        w->expect = QByteArray(reinterpret_cast<const char*>(at), 5);
        w->bytes = QByteArray(1, char(0xe9));
        put32(w->bytes, rel);
        return true;
    };
    Write w1, w2, w3;
    const quintptr codeAt = reinterpret_cast<quintptr>(block.code);
    if (!jmpTo(siteAddr, codeAt, &w1) || !jmpTo(base + l.hullVolumeProgressRva, codeAt + thunkProgress, &w2) ||
        !jmpTo(base + l.hullVolumeRva, codeAt + thunkPlain, &w3)) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("the hook's code is out of jump range");
        return false;
    }
    writes << w1 << w2 << w3;
    if (!RtlAddFunctionTable(table, 1, DWORD64(codeAt))) {
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't register the loop stub's unwind data");
        return false;
    }
    if (!codepatch::finishCode(block)) {
        RtlDeleteFunctionTable(table);
        codepatch::freeNear(block);
        state->why = QStringLiteral("couldn't make the hook's code executable");
        return false;
    }

    g_bound.constants = c;
    g_bound.fns.pointInSilhouette =
        reinterpret_cast<bool (*)(const double*, const void*, const hullvoxels::Matrix*)>(base + l.pointInSilhouetteRva);
    g_bound.fns.isInside = reinterpret_cast<bool (*)(const void*, const double*)>(base + l.isInsideRva);
    g_bound.fns.imageIsNull = &imageIsNull;
    g_bound.voxelSize = voxelSize;
    g_bound.cubic = cubic;
    g_bound.oldPlan = reinterpret_cast<OldPlanFn>(base + l.oldPlanRva);
    g_bound.hullExtents = reinterpret_cast<HullExtentsFn>(base + l.hullExtentsRva);
    g_bound.mapDtor = reinterpret_cast<MapDtorFn>(base + l.mapDtorRva);

    QString notes;
    for (int i = 0; i < writes.size(); ++i) {
        QString why;
        if (!write(writes[i].at, writes[i].expect, writes[i].bytes, &why)) {
            // Put back what was written; the loop site first written is harmless alone (it hands every map back).
            bool undone = true;
            for (int j = i - 1; j >= 0; --j) {
                QString ignored;
                if (!write(writes[j].at, writes[j].bytes, writes[j].expect, &ignored))
                    undone = false;
            }
            if (undone) {
                RtlDeleteFunctionTable(table);
                codepatch::freeNear(block);
                state->why = why;
                return false;
            }
            state->installed = true; // the hook's code stays: a patched place still jumps into it
            state->why = QStringLiteral("partially installed: %1, and an earlier change couldn't be put back").arg(why);
            state->fired = &s_runs; // whatever still jumps into the hook is counted and reported
            state->details = &hullvolume::statusDetails;
            return true;
        }
        if (!why.isEmpty())
            notes = why;
    }
    state->installed = true;
    state->why = notes;
    state->fired = &s_runs;
    state->details = &hullvolume::statusDetails;
    return true;
#endif
}

namespace hullvolume {

volatile long* runsCounter()
{
    return &s_runs;
}

volatile long* hullsCounter()
{
    return &s_hulls;
}

volatile long* passedCounter()
{
    return &s_passed;
}

volatile long* doneCounter()
{
    return &s_done;
}

QString passReasonText(int reason)
{
    switch (reason) {
    case NotRegistered:
        return QStringLiteral("the call didn't come through the hook's HullVolume on this thread");
    case OtherVoxelSize:
        return QStringLiteral("the voxel size wasn't the pinned 1 m");
    case OutOfMemory:
        return QStringLiteral("the hook's loop ran out of memory");
    case Error:
        return QStringLiteral("the hook's loop failed");
    default:
        return QString();
    }
}

LastRun lastRun()
{
    QMutexLocker lock(&s_lastLock);
    return s_last;
}

QJsonObject statusDetails()
{
    QJsonObject o{{QStringLiteral("hullLoopsFast"), int(s_hulls)}, {QStringLiteral("hullLoopsHandedBack"), int(s_passed)}};
    if (s_passed)
        o[QStringLiteral("handedBackWhy")] = passReasonText(int(s_passReason));
    return o;
}

namespace {
void passBack(Session* s, PassReason why)
{
    hvInc(&s_passed);
    hvSet(&s_passReason, why);
    if (s) {
        ++s->run.passed;
        s->run.passReason = why;
    }
}
} // namespace

// Called by the stub at the loop entry of AuScHull::HullVolumeVoxels. Never lets an exception out: the stub's
// unwind data has no handler, and the client's frame under it would see one in mid-loop. On any error the client runs its own loop, into the same map, and the port counts those
// points too, so the count stays the same.
int hullLoopFromClient(const quint8* silhouette, const double* mymin, void* map, double voxelSize, int xvox,
                       int yvox, int zvox)
{
    Session* s = t_session;
    if (!s || map != &s->map) {
        passBack(nullptr, NotRegistered);
        return 0;
    }
    if (voxelSize != g_bound.voxelSize) {
        passBack(s, OtherVoxelSize);
        return 0;
    }
    try {
        hullvoxels::Grid g;
        g.min[0] = mymin[0];
        g.min[1] = mymin[1];
        g.min[2] = mymin[2];
        g.size = voxelSize;
        g.n[0] = xvox;
        g.n[1] = yvox;
        g.n[2] = zvox;
        hullvoxels::collect(silhouette, g, g_bound.constants, g_bound.fns, s->voxels);
        hvInc(&s_hulls);
        ++s->run.hulls;
        return 1;
    } catch (const std::bad_alloc&) {
        passBack(s, OutOfMemory);
        return 0;
    } catch (...) {
        passBack(s, Error);
        return 0;
    }
}

} // namespace hullvolume
