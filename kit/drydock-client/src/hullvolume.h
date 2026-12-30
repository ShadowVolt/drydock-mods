// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// AuScParts::HullVolume and the voxel loop of AuScHull::HullVolumeVoxels (data/designs/auscparts.cpp under the
// game source's src/lib), and the instruction bytes and addresses read from the shipped 2.0.9 client.
//
// hullVolumeFix: Blueprint > Refresh Obstructions and Finalize, fast, with the same hull volume.
//
// AuScParts::HullVolume (both overloads: with a QProgressDialog for Refresh Obstructions, without for Finalize and
// the design report) collects every 1 m point inside any hull part into a QMap<AuPoint, bool> and counts them.
// Each point costs a map lookup and AuScSilhouette3d::IsInside, which builds three matrices; a 1,600 m ship has
// hundreds of millions of points, so the client hangs for minutes on the UI thread and can use over 5 GB.
//
// The fix keeps every count identical. Three places change, in memory only:
// 1. Both HullVolume functions jump to the hook's port of them (hullVolume below). The port does what the
//    client does, in the same order: OldPlan, the parts in hash order, IsOmitted, each part's own
//    HullVolumeVoxels through its vtable, the progress dialog after each part, HullExtents, the same box
//    volume and the same choice of the smallest of three. The only difference: the QMap it hands to
//    HullVolumeVoxels is registered for this thread, with a bit set (hullvoxels::Voxels) beside it.
// 2. In AuScHull::HullVolumeVoxels, the triple loop's entry jumps to the hook. If the map is the registered one,
//    hullvoxels::collect does the loop into the bit set (version B: the client's own IsPointInSilhouette per
//    plane and its own IsInside for the points the tables can't settle) and the client resumes after the loop.
//    Any other map, or an error, runs the client's own loop as it was.
// 3. At the end the port adds every key the client did put in the map (a hull of a single point, or a loop the
//    hook passed back) to the bit set. The bit set's count is the client's voxels.size(): the same exact-double
//    keys, so the same points, double counting through rounding included.
// The client's thread, locks, progress dialog and return values are unchanged.
#pragma once

#include "guards.h"

namespace hullvoxels {
struct MatrixConstants;
}

struct HullVolumeLayout
{
    quint32 hullVolumeProgressRva; // AuScParts::HullVolume(QProgressDialog&) const
    quint32 hullVolumeRva;         // AuScParts::HullVolume() const
    quint32 voxelsRva;             // AuScHull::HullVolumeVoxels(quint16, AuScParts const&, QMap<AuPoint,bool>&, double)
    quint32 loopRva;               // its loop entry: mov eax,[rsp+0x28] (xvox) ... jle (no points)
    quint32 loopBodyRva;           // where the loop goes on when there are points (loopRva + 22)
    quint32 loopDoneRva;           // after the loop: the silhouette's QImage destructors
    quint32 isInsideRva;           // AuScSilhouette3d::IsInside(AuPoint const&) const
    quint32 isInsidePartRva;       // ... [clone .part.0], the body with the matrices
    quint32 pointInSilhouetteRva;  // AuScSilhouette3d::IsPointInSilhouette(AuPoint const&, QImage const&, AuMatrix4x4 const&)
    quint32 oldPlanRva;            // AuScParts::OldPlan() const
    quint32 hullExtentsRva;        // AuScParts::HullExtents(AuPoint&, AuPoint&) const
    quint32 mapDtorRva;            // QMap<AuPoint, bool>::~QMap()
    quint32 constantsRva;          // IsInside's matrix constants in .rdata (kHullConstantsSize bytes)
    quint32 feetRva;               // FeetPerMeter as HullVolume passes it (the voxel size, 1 m in feet)
    quint32 cubicRva;              // CubicMetersPerCubicFoot as HullVolume multiplies the box by it
    // SHA-256 (hex) of each function's bytes as shipped: HullVolume(progress), HullVolume(), HullVolumeVoxels,
    // IsInside [.part.0], IsInside, IsPointInSilhouette. Every offset, vtable slot and register the hook relies on
    // is in these bytes.
    const char* hashes[6];
    const char* loopSite;          // hex, the 22 bytes at loopRva
    const char* constants;         // hex, the constants block
    // hex, HullVolumeVoxels' unwind info as the exe's .pdata gives it (the 4-byte header and the unwind codes,
    // not the handler that follows). The loop stub's own unwind info is built from it (hullStubUnwind).
    const char* voxelsUnwind;
};
constexpr int kHullLoopSiteSize = 22;
constexpr int kHullConstantsSize = 0xc8;
constexpr int kHullHashedFunctions = 6;

// The client's vtable slots and fields the port uses (all inside the hashed HullVolume bytes, 2.0.9).
constexpr int kPartIsOmittedSlot = 0x538;      // AuScPart::IsOmitted() const
constexpr int kPartHullVolumeVoxelsSlot = 0x368; // AuScPart::HullVolumeVoxels(...)
constexpr int kOldPlanIsCompact = 0x160;       // AuScOldPlan::IsCompact(): a bool at +0x160
constexpr int kOldPlanHullVolume = 0x164;      // AuScOldPlan::HullVolume(): a quint32 at +0x164

// Which of the hashed functions (for messages and tests).
const char* hullHashedName(int i);

// The matrix constants from the pinned block (bytes as hex, kHullConstantsSize of them).
bool hullConstantsFromBlock(const QByteArray& block, hullvoxels::MatrixConstants* out);

// The unwind info (header and codes, as voxelsUnwind pins them) of the function at `functionRva` in the
// image at `base`, read from its exception directory: empty unless one entry starts there and covers `cover`.
QByteArray hullUnwindInfo(quintptr base, quint32 functionRva, quint32 cover);

// The loop stub's unwind info from HullVolumeVoxels' (`client`, as hullUnwindInfo gives it): the stub's own
// sub rsp,0x40 (4 bytes, at offset 0), then every one of the client's codes, made to apply from the stub's
// first byte, since the stub runs on HullVolumeVoxels' frame with its prolog long done. So a stack walk or an
// exception dispatched while the stub's call is under way (the hook's loop, or the client's IsInside and
// IsPointInSilhouette it calls) unwinds the stub and then HullVolumeVoxels' frame, to HullVolume and on. The
// client's handler isn't carried over: no C++ exception gets past hullLoopFromClient. False (and `out` empty)
// for unwind info the stub can't extend: not version 1, chained, with a frame register, or an unknown code.
bool hullStubUnwind(const QByteArray& client, QByteArray* out);

// What the hook's code does with the three places. `sizes` are the lengths of the six hashed functions (in the
// order of `hashes`), from the client's symbols; `voxelsUnwind` is hullUnwindInfo(base, l.voxelsRva, l.loopRva).
// Writes nothing unless every hash, the loop site, the constants, the voxel size and the unwind info match.
// Registers the stub's unwind data, then writes the loop site and the two entries; if a write fails, the ones
// already made are put back (if that fails too, the hook's code is kept and `why` says it is partially
// installed; the counters are reported as for a full install).
bool installHullVolumeFix(quintptr base, const HullVolumeLayout& l, const int sizes[kHullHashedFunctions],
                          const QByteArray& voxelsUnwind, GuardState* state,
                          PatchWriteFn write = codepatch::writeChecked);

namespace hullvolume {
volatile long* runsCounter();     // HullVolume calls the hook served
volatile long* hullsCounter();    // hull loops the hook did
volatile long* passedCounter();   // hull loops it handed back to the client (map not registered, or an error)
volatile long* doneCounter();     // HullVolume counts finished (or canceled) with a session, for the log

// Why the last loop went back to the client's own loop, in words (empty if none has).
enum PassReason { NotPassed = 0, NotRegistered = 1, OtherVoxelSize = 2, OutOfMemory = 3, Error = 4 };
QString passReasonText(int reason);

// The last finished HullVolume count, as published at its end (for the log line after each count).
struct LastRun
{
    quint32 result = 0;     // what HullVolume returned
    quint32 voxels = 0;     // the hull volume from the points, before the smallest-of-three
    long hulls = 0;         // hull loops the hook did in it
    long passed = 0;        // hull loops handed back to the client's own loop in it
    int passReason = 0;     // PassReason of the last one handed back in it
    bool canceled = false;
};
LastRun lastRun();
// status: the counters beyond `fired` (hull loops fast, handed back, and why the last one was).
QJsonObject statusDetails();

// The loop the stub calls (exposed for tests): 1 if done, 0 to run the client's own loop.
int hullLoopFromClient(const quint8* silhouette, const double* mymin, void* map, double voxelSize,
                                  int xvox, int yvox, int zvox);
} // namespace hullvolume
