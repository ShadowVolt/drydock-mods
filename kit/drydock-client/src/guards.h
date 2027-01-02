// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the instruction pattern of the inlined AuGLVAO::DeleteGL (graphics/auglsl.h:313-331 under the game source's
// src/lib) as the shipped client compiles it in DaWorldGlobe::DeleteFloraDeviceObjects.
//
// Crash guards and safety nets for the stock client. Each one is a plain bug fix (docs/upstream/ has the
// same fix as a patch to the public source), is switched by options.json in the hook folder, logs when it
// acts, and stays off unless the build is one the hook knows and its own code checks pass.
#pragma once

#include "codepatch.h"

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

class QImage;
class QWidget;

// --- options.json ---------------------------------------------------------------------------------------
// {"floraGuard": true, "buildingScanFix": true, "memoryLogHitch": true, "skipCloudNoise": true,
//  "smoothStarShafts": true, "starShaftPercent": 45, "starStreakPercent": 0,
//  "starCrossPercent": 100, "starShaftSoftness": 35, "steadyStarHalo": true, "steadyDustWisps": true, "lateNebula": true, "keepDesignerOnline": true, "trashAll": true, "autosaveOnFocusLoss": false, "hullVolumeFix": true,
//  "offlinePaletteFullSize": true, "paletteFullSizeServers": [], "paletteFullSizeLive": true,
//  "cloakPanelFix": true, "longFrameSampler": false, "longFrameMs": 50, "waylandMouseLook": true}
// A missing file or key keeps the default; anything that isn't a JSON object is ignored with a note.
struct HookOptions
{
    bool floraGuard = true;          // null flora VAO in DaWorldGlobe::DeleteFloraDeviceObjects
    bool buildingScanFix = true;     // DaWorldGlobe::BuildingChanged scans at the 20 m spacing its comment intends
    bool memoryLogHitch = true;      // the "memory:" log line's thread count is taken off the render thread
    bool skipCloudNoise = true;      // the volumetric cloud noise is built when a pass first reads it, not at setup
    bool smoothStarShafts = true;    // -exp graphics: the star light shafts without their per-pixel noise
    int starShaftPercent = 45;       // ... how strong, in percent of the game's (0 to 200)
    int starStreakPercent = 0;       // -exp graphics: the bloom's screen-wide plus, in percent of the game's (0 to 200)
    int starCrossPercent = 100;      // ... the hook's own thin cross in its place (0 to 400; part of smoothStarShafts)
    int starShaftSoftness = 35;      // ... how soft a hull's shadow in the shafts is (0 sharp, 100 nearly gone)
    bool steadyStarHalo = true;      // -exp graphics: the bloom round a star doesn't wiggle as the view turns
    bool steadyDustWisps = true;     // -exp graphics: the space dust's wisps aren't cut by the view's far limit
    bool lateNebula = true;          // the sky gets its nebula when the nebula's sector arrives after the sky was built
    bool keepDesignerOnline = true;  // single player: the avatar stays online while the client is in the background
    bool trashAll = true;            // the Trash All button in the building window
    bool autosaveOnFocusLoss = false; // single player or online: save the studio's design when the client loses focus
    bool hullVolumeFix = true;       // hullvolume.h: Refresh Obstructions and Finalize count the hull volume fast, same count
    bool offlinePaletteFullSize = true; // single player: palette images over 256 px aren't scaled down (2.0.9.1 on)
    QStringList paletteFullSizeServers; // ... and online on these private-address servers of our own (IPv4 literals)
    bool paletteFullSizeLive = true; // online on any server, the live one included: the repo's 2048 px limit in
                                     // place of the client's 256 px one, until a client build has it
    bool cloakPanelFix = true;       // DaVessel copy ctor keeps cloak state so the Shield Station panel updates
    bool longFrameSampler = false;   // stacksampler.h: sample the render thread while a frame runs long
    int longFrameMs = 50;            // how long a frame runs before it is sampled (10 to 10000)
    bool waylandMouseLook = true;    // Linux Wayland: native pointer lock and relative motion in designer view
    QJsonObject toJson() const;
};
constexpr int kLongFrameMsMin = 10;
constexpr int kLongFrameMsMax = 10000;
HookOptions parseOptions(const QByteArray& json, QString* note);
HookOptions loadOptions(const QString& path, QString* note);

// --- the flora guard ------------------------------------------------------------------------------------
// The two inlined DeleteGL loops in DeleteFloraDeviceObjects read vao->m_GLf (+0x10) and call through it
// without checking it (auglsl.h:313-331; the source's own Q_ASSERT(m_GLf) is commented out). A VAO slot
// made with `new AuGLVAO` but never created (daworldglobe.cpp:8600-8604, 8666-8669) has m_GLf == 0, and the
// teardown after a reconnect (AuModel::ConnectionEstablished -> AtomsCleared -> DaWorldGlobe::DeleteDeviceObjects,
// daworldglobe.cpp:4796) crashes reading 0x38. Both crash dumps on the user's machine fault there
// (DeleteFloraDeviceObjects+0x14b and +0x22b, rax = 0).
//
// The guard: at each loop, `mov rax,[rsi+0x10]; mov ecx,[rsi]` becomes a jump to a few bytes of our own that
// skip the VAO when m_GLf is null (as `if(!m_GLf) return;` at the top of DeleteGL would), count it, and jump
// back. A VAO that was never created has no GL objects to delete, so skipping it is all the upstream fix does.
struct LoopSite
{
    int offset = 0;     // of the pattern in the function
    quintptr patchAt;   // `mov rax,[rsi+0x10]`
    quintptr resumeAt;  // `mov rdx,[rsi+0x8]`
    quintptr skipTo;    // the loop's own "no VAO here" target
};
// The loop body pattern: mov rsi,[r14+rdi*8]; test rsi,rsi; je ??; mov rax,[rsi+0x10]; mov ecx,[rsi];
// mov rdx,[rsi+0x8]; mov rax,[rax+0x38]; call [rax+0x58].
QByteArray nullVaoPattern();
QByteArray nullVaoMask();
// Finds the sites in `code` (the function's bytes, first byte at address `start`). Each site's skip target
// must land inside the function.
QVector<LoopSite> findNullVaoSites(const QByteArray& code, quintptr start);

struct GuardState
{
    QString name;
    bool enabled = false;
    bool installed = false;
    QString why;                     // why it isn't installed
    volatile long* fired = nullptr;  // times it acted (the patch's counter), if it is a patch
    QJsonObject (*details)() = nullptr; // more counters for status, if the patch has them
    long reported = 0;               // what the log has already said
    QJsonObject toJson() const;
};

// Installs the flora guard on the function at `start`, `size` bytes long, if exactly `expectedSites` loop
// sites are there. Writes nothing unless every site checks out.
// If writing a later site fails, the sites already written are put back. If one of those can't be put back
// (it still jumps into the guard's code), the guard's code is kept, never freed, and the result is
// "installed" with `why` saying it is partially installed.
// `write` is codepatch::writeChecked; the tests pass one that fails on purpose.
using PatchWriteFn = bool (*)(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why);
bool installNullVaoGuard(quintptr start, int size, int expectedSites, GuardState* state,
                         PatchWriteFn write = codepatch::writeChecked);

// --- the building scan fix -------------------------------------------------------------------------------
// DaWorldGlobe::BuildingChanged (DaWorldGlobe, daworldglobe.cpp:12265-12346 in the public source) works out
//     int radits = (radius / 20*FeetPerMeter()) + 1;   // Number of 20m radii increments
// which C++ reads as radius/20 * 3.2808: about 10.8 times more rings of terrain test points than the 20 m
// spacing the comment means (radius / (20*FeetPerMeter())). Every building added or removed runs the scan over
// every detailed terrain triangle, so it is a large part of a planet load-in (about 2.3 s of 13 s measured).
// The shipped code is, from `movsd xmm0,[rsp+0x230]`:
//     divsd xmm0,[20.0]; mulsd xmm0,[FeetPerMeter]; addsd xmm0,[1.0]
// Two 4-byte RIP-relative displacements are rewritten so it reads
//     divsd xmm0,[20*FeetPerMeter = 65.6168]; mulsd xmm0,[1.0]; addsd xmm0,[1.0]
// which is radius/(20*FeetPerMeter)+1 exactly; both constants already sit in the client's .rdata (the 65.6168
// one is used elsewhere in this same function). No code is added, nothing on disk changes, and the patch is
// undone by not starting the hook. The addresses are RVAs of one known build (knownbuilds.cpp).
struct BuildingScanLayout
{
    quint32 funcRva;   // DaWorldGlobe::BuildingChanged
    quint32 seqRva;    // the `movsd xmm0,[rsp+0x230]` that starts the 33-byte sequence
    quint32 c20;       // 20.0
    quint32 cFeet;     // FeetPerMeter, 3.28084 (as a double)
    quint32 cOne;      // 1.0 (the addsd's constant, which the mulsd is pointed at)
    quint32 cScaled;   // 20 * FeetPerMeter, 65.6168
};
// The values for each known build are in knownbuilds.cpp.
constexpr int kBuildingScanSeqSize = 33;
// The sequence's bytes with the displacements the layout implies. patched == false is what the shipped client
// has; true is what the fix writes.
QByteArray buildingScanSequence(const BuildingScanLayout& l, bool patched);
// Installs the fix for the function at base+l.funcRva, `funcSize` bytes long. Writes nothing unless the 33
// bytes are exactly as pinned, occur once in the function, and the four constants hold the expected doubles.
// If the second displacement can't be written the first is put back; if even that fails `why` says it is
// partially installed (state->installed stays true, as the flora guard does).
bool installBuildingScanFix(quintptr base, const BuildingScanLayout& l, int funcSize, GuardState* state,
                            PatchWriteFn write = codepatch::writeChecked);

// --- the memory log line's thread count ------------------------------------------------------------------
// While Render Counters is on, paintGL writes a "memory:" line to soh.txt every 10 s (AuWorldMemory::LogLine,
// live-only; AuWorldMemory::FrameTurn arms it only when AuRenderCounters::s_On is set, so with the counters off
// none of this runs). The line's "threads %7" field is AuWorldMemory::ThreadCount(), called once, from LogLine,
// on the render thread:
//     CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); Thread32First/Next over every thread on the machine,
//     counting those whose owner is this process; -1 if the snapshot fails.
// Each Thread32Next maps and unmaps the snapshot section, so the call takes 50-100 ms: a hitch every 10 s while
// the counters are on (load-in-profile.md, frames #81-#83). The fix rewrites the 4-byte operand of that one
// `call ThreadCount` so it calls a jump to threadcount::fromHook() instead, which returns the count taken on a
// Windows pool thread at the previous line (the same Toolhelp count, so the same number) and asks for a fresh
// one for the next line. The field keeps its format; its value is at most one line (10 s) old, and -1 until the
// first background count is in (the value the game writes when its snapshot fails). Nothing else in the line
// or in the game changes. ThreadCount itself is left as it is and has no other caller.
struct MemoryLogLayout
{
    quint32 logLineRva;     // AuWorldMemory::LogLine(AuOpenGLFunctions&, int)
    quint32 callRva;        // its `call AuWorldMemory::ThreadCount()` (e8 rel32)
    quint32 threadCountRva; // AuWorldMemory::ThreadCount()
    const char* before;      // hex, the 11 bytes before the call (2.0.7: mov [rsp+0xd8],r14; call r14)
    const char* after;       // hex, the 8 bytes after it (2.0.7: lea rsi,[rsp+0x140])
    const char* threadCount; // hex, ThreadCount's 146 bytes as this build has them
};
// The values for each known build are in knownbuilds.cpp.
constexpr int kMemoryLogSiteBefore = 11; // bytes pinned before the call
constexpr int kMemoryLogSiteSize = 24;   // ... the call, then the 8 bytes after it
// The pinned bytes around the call, with the call's operand pointing at `target` (ThreadCount for the shipped
// code). Empty if the layout's byte strings aren't 11 and 8 bytes.
QByteArray memoryLogCallSite(const MemoryLogLayout& l, quint32 target);
// AuWorldMemory::ThreadCount's 146 bytes in the layout's build (its calls and IAT loads are RIP-relative, so
// they only mean something at that build's address; the check compares them as they are).
QByteArray threadCountCode(const MemoryLogLayout& l);

namespace threadcount {
// The game's count, the same way it takes it: the threads whose owner is this process in a Toolhelp snapshot;
// 0 if the snapshot is empty, -1 if it can't be taken.
int countNow();
// The last count a pool thread took, -1 before the first. Doesn't block.
int cached();
// Asks a pool thread for a fresh count, unless one is already on its way. Doesn't block.
void refresh();
// What the patched call runs: cached(), then refresh(). Counts how often it ran in *callCounter().
int fromHook();
volatile long* callCounter();
} // namespace threadcount

// Installs the fix on LogLine at base+l.logLineRva (`logLineSize` bytes). Writes nothing unless the call site's
// 24 bytes are as pinned, LogLine calls ThreadCount exactly once, and ThreadCount's bytes equal
// `threadCountCode`. The only write is the call's 4-byte operand; if it fails, the hook's jump is freed and the
// client's code is unchanged.
bool installMemoryLogFix(quintptr base, const MemoryLogLayout& l, int logLineSize, const QByteArray& threadCountCode,
                         GuardState* state, PatchWriteFn write = codepatch::writeChecked);

// --- the volumetric cloud noise, built when a pass first needs it ---------------------------------------
// AuVolClouds::Ready() (live-only) sets up the "New" render modes the first time any of them draws: it links the
// volumetric programs, then calls CreateCloudNoise() (a 96x96x96 RGBA 3D noise texture computed on the CPU, about
// 1 s on the render thread) and CreateBlueNoise(). Ready runs for the atmosphere scatter (DrawAtmosphere) too, so
// the noise is built at session start even with Clouds/Weather set to Old (CloudMode 0): load-in-profile.md, #2.
// The noise texture's GL name sits at AuVolClouds+0x640 and is read in exactly three places (live disassembly):
// SetCommon (every volumetric cloud pass binds it as texCloudNoise; its callers run only when the volumetric
// clouds are on, CloudMode 1 with any Clouds level), DrawNebulaFog and DrawWormhole (NebulaMode / WormholeMode,
// default 1). Besides those it is only zeroed by the constructor and deleted by the destructor.
// The fix moves the build to the first read:
// - Ready's `call CreateCloudNoise` calls cloudnoise::owed instead, which remembers that this object's noise is
//   owed (keyed by the object and the GL name Ready generated at +0x648 just before; a new object at the same
//   address has another name or none) and builds nothing.
// - Each of the three reads becomes a call to a few bytes of the hook's: if the name at +0x640 is 0, they call
//   cloudnoise::ensure, which builds the noise with the game's own CreateCloudNoise if, and only if, it is owed,
//   keeping the GL state it touches (the active unit's 3D texture binding, GL_UNPACK_ALIGNMENT) as it was; then
//   the original instructions run as before.
// So every read sees a noise texture exactly when the unpatched game would have one; with the volumetric
// clouds off and no volumetric nebula or wormhole in view, the noise is never built. The three reads sit right
// after a call, where no volatile register is live, so the hook's code needs to keep none.
struct CloudNoiseLayout
{
    quint32 readyRva;       // AuVolClouds::Ready()
    quint32 readyCallRva;   // its `call CreateCloudNoise` (e8 rel32)
    quint32 createNoiseRva; // AuVolClouds::CreateCloudNoise()
    quint32 createBlueRva;  // AuVolClouds::CreateBlueNoise(), called right after
    quint32 setCommonRva;   // AuVolClouds::SetCommon(AuGLSLVolCloud&, AuVolCloudWorld const&)
    quint32 setCommonSiteRva;
    quint32 nebulaRva;      // AuVolClouds::DrawNebulaFog(...)
    quint32 nebulaSiteRva;
    quint32 wormholeRva;    // AuVolClouds::DrawWormhole(...)
    quint32 wormholeSiteRva;
    // hex: the call that ends right at each read, pinned as shipped (the rel32 differs between builds)
    const char* setCommonBefore;
    const char* nebulaBefore;
    const char* wormholeBefore;
};
// The values for each known build are in knownbuilds.cpp.
constexpr int kVolNoiseTexOffset = 0x640; // AuVolClouds: the cloud noise texture's GL name
constexpr int kVolGateNameOffset = 0x648; // AuVolClouds: the GL name Ready generates just before the noise
constexpr int kCloudNoiseReadyBefore = 29;   // pinned bytes before the call (from the glGen of +0x648)
constexpr int kCloudNoiseReadySiteSize = 42; // ... through `call CreateBlueNoise`
// Ready's pinned bytes, with the first call's operand pointing at `noiseTarget` (CreateCloudNoise as shipped).
QByteArray cloudNoiseReadySite(const CloudNoiseLayout& l, quint32 noiseTarget);
enum class VolReg { Rsi, Rbx, R12 };
struct CloudNoiseRead
{
    const char* name;
    quint32 funcRva;
    quint32 siteRva;
    QByteArray before;   // the call that ends right at the site (pinned as shipped)
    QByteArray original; // the instructions the patch moves into the hook's code, ending with the +0x640 load
    VolReg self;         // the register holding the AuVolClouds*
};
QVector<CloudNoiseRead> cloudNoiseReads(const CloudNoiseLayout& l);
// CreateCloudNoise's `lea rdx,[rbx+0x640]` (glGenTextures(1, &this->+0x640)): pinned once in the function.
QByteArray cloudNoiseCreateMark();

// glGetIntegerv, glBindTexture, glPixelStorei. openGl32Functions() takes them from opengl32.dll; the tests pass
// stand-ins.
struct CloudNoiseGl
{
    void (*getIntegerv)(unsigned, int*) = nullptr;
    void (*bindTexture)(unsigned, unsigned) = nullptr;
    void (*pixelStorei)(unsigned, int) = nullptr;
};
CloudNoiseGl openGl32Functions();

namespace cloudnoise {
void owed(void* self);   // what Ready's call runs instead of CreateCloudNoise
void ensure(void* self); // what a read runs when the noise isn't there
volatile long* skippedCounter(); // times Ready left the noise for later
volatile long* builtCounter();   // times a read needed it and the hook built it
} // namespace cloudnoise

// Installs the fix. `sizes` are the lengths of Ready, CreateCloudNoise, CreateBlueNoise, SetCommon,
// DrawNebulaFog and DrawWormhole (GameBinding::cloudNoiseTargets). Writes nothing unless Ready's 42 bytes are as
// pinned and it calls CreateCloudNoise once, CreateCloudNoise holds the +0x640 mark once, each read's bytes (and
// the call before them) are as pinned and occur once in their function, and the GL functions are there. The
// three reads are written first and Ready's operand last; if a write fails, the ones already made are put back
// (if that fails too, the hook's code is kept and `why` says it is partially installed).
bool installCloudNoiseSkip(quintptr base, const CloudNoiseLayout& l, const int sizes[6], const CloudNoiseGl& gl,
                           GuardState* state, PatchWriteFn write = codepatch::writeChecked);

// --- the star light shafts of the -exp graphics, without the grain ---------------------------------------
// ExpShafts.f.glsl (2.0.9, started with -exp) blurs the bright sky toward the sun: 40 samples on the line from
// the pixel to the sun, starting at a random offset per pixel, in a quarter-size picture. A distant sun is a pixel
// or two wide there, so the offset decides whether a sample hits it at all, and nothing filters the result: the
// shafts look like coarse grain. The fix replaces that shader's main() before the game compiles it (kShaftMain in
// guards.cpp says what differs). Taking more samples is not enough: without the grain the sun shows as a square
// that pulses as it moves, and evenly spread light looks far brighter than the same light in specks.
// Nothing else in the post pass changes.
// AuExpPost::Ready() calls AuGLSLHoldSource(true), which unpacks every shader into s_GLSLProgramSrc
// (QHash<QString, QByteArray>, qCompress'd text), builds its programs from it and drops it again. The fix points
// that one call at shafts::hold, which runs the game's function and then edits the one entry.
struct ShaftLayout
{
    quint32 readyRva;   // AuExpPost::Ready()
    quint32 callRva;    // its `call AuGLSLHoldSource` with ecx = 1 (e8 rel32)
    quint32 holdRva;    // AuGLSLHoldSource(bool)
    quint32 sourcesRva; // s_GLSLProgramSrc
};
// The values for each known build are in knownbuilds.cpp; zeros for a build without the -exp graphics.
constexpr int kShaftSiteBefore = 5; // mov ecx,1
constexpr int kShaftSiteSize = 14;  // ... the call, then lea rdx,[rbx+0x10]
QByteArray shaftCallSite(const ShaftLayout& l, quint32 target);
// The shader's text with the new main(). Empty, with a reason, unless it is the shader the fix was written for.
QByteArray smoothShaftSource(const QByteArray& source, int percent, int crossPercent, int softness, QString* why);

// The plus round a bright star: ExpPsfUp.f.glsl adds a horizontal and a vertical streak of the brightest spots
// to the bloom (streakGain). A style choice of the game's, so this is a setting, not a fix. The game has no switch
// for it apart from all bloom. The shader is built by the same AuExpPost::Ready call, so it needs no patch of its own.
// The text with the streaks at `percent`; empty, with a reason, unless their line is there exactly once.
QByteArray streakSource(const QByteArray& source, int percent, QString* why);

// The bloom round a bright star wiggles as the view turns: it is made from ever smaller copies of the picture, and two
// of its steps depend on where the star falls on their pixels (guards.cpp, kHaloA to kHaloUp). The text of one of
// the three shaders with those steps replaced; empty, with a reason, unless each is there exactly once.
QByteArray steadyHaloSource(const QString& shader, const QByteArray& source, QString* why);

// What to change when AuExpPost::Ready loads its shaders.
struct ShaftOptions
{
    bool smooth = true;       // replace the shaft shader's main()
    int shaftPercent = 45;
    int streakPercent = 100;  // 100 leaves ExpPsfUp.f.glsl alone
    int crossPercent = 100;
    bool steadyHalo = false;
    int softness = 35;
};

namespace shafts {
void hold(bool load);      // what Ready's call runs instead of AuGLSLHoldSource
volatile long* smoothedCounter(); // times the shader was changed
volatile long* leftCounter();     // times it was left as the game has it (leftWhy says why)
QString leftWhy();
volatile long* streakCounter();     // the same three for the streaks
volatile long* streakLeftCounter();
QString streakLeftWhy();
volatile long* haloCounter();       // and for the halo's three shaders together
volatile long* haloLeftCounter();
QString haloLeftWhy();
} // namespace shafts

// Installs the fix on AuExpPost::Ready (`readySize` bytes). Writes nothing unless the 14 bytes around the call
// are as pinned and occur once. The only write is the call's 4-byte operand.
bool installShaftSmoothing(quintptr base, const ShaftLayout& l, int readySize, const ShaftOptions& options,
                           GuardState* state, PatchWriteFn write = codepatch::writeChecked);

// --- the space dust's wisps, cut by the far clip plane ----------------------------------------------------
// The -exp space dust (AuExpParticles) draws wisps: camera-facing quads 300,000 to 900,000 feet across, up to
// 9,000,000 feet away, past the view's far clip plane (m_rFarClip in the source). A 32-bit depth that far out is so
// coarse that a quad's corners fall on different sides of the plane, so as the view turns a wisp is cut
// along a straight line for a frame or two, then is gone. The dust specks' shader has a farOnly switch for this;
// the wisps' has none. The fix adds one line to ExpWisp.v.glsl: the depth stops at the far plane.
// It is put in as the shaft shader is, at AuExpParticles::Draw's AuGLSLHoldSource(true) call.
struct WispLayout
{
    quint32 drawRva; // AuExpParticles::Draw(...)
    quint32 callRva; // its first `call AuGLSLHoldSource` (e8 rel32), ecx = 1
};
constexpr int kWispSiteBefore = 18; // mov ecx,1; mov [rsp+0x48],rax; mov [rsp+0x1b0],rbx
constexpr int kWispSiteSize = 31;   // ... the call, then lea rax,[rsp+0x1b0]
QByteArray wispCallSite(const WispLayout& l, quint32 target);
// The shader's text with the line added. Empty, with a reason, unless its gl_Position line is there exactly once.
QByteArray steadyWispSource(const QByteArray& source, QString* why);

namespace wisps {
void hold(bool load);
volatile long* steadiedCounter(); // times the shader was changed
volatile long* leftCounter();     // times it was left as the game has it (leftWhy says why)
QString leftWhy();
} // namespace wisps

// Installs the fix on AuExpParticles::Draw (`drawSize` bytes); `l` gives AuGLSLHoldSource and s_GLSLProgramSrc.
// Writes nothing unless the 31 bytes around the call are as pinned and occur once.
bool installWispFix(quintptr base, const WispLayout& w, const ShaftLayout& l, int drawSize, GuardState* state,
                    PatchWriteFn write = codepatch::writeChecked);

// --- the nebula that missed the sky ----------------------------------------------------------------------
// DaSector::RenderEnvironment builds a sector's sky once (atom/entities/celestial/dasector.cpp, the neighbor loops
// under "Check neighbors"). It has a nebula if one of the 27 sectors round it has all three coordinates (location
// over 10) divisible by 3, which is true of exactly one of them, and that sector's first dice roll is a 2. A sector
// the client hasn't received yet counts as no nebula, and nothing looks again, so after some logins the nebula is
// missing. With the -exp graphics the star light shafts go with it: they only run in a sky with a nebula.
// The hook looks again every few seconds. Once that sector is there and has a nebula the sky lacks, it marks the
// sky (auNebula) as built for another nebula mode, and the game's own check at the top of RenderEnvironment deletes
// and rebuilds it, as it does when the player changes the nebula setting. No code is patched.
struct NebulaLayout
{
    quint32 sectorSky;  // DaSector: auNebula* m_Nebula
    quint32 particles;  // auNebula: int m_iParticles, 0 in a sky without a nebula
    quint32 bakedMode;  // auNebula: int m_BakedNebulaMode
};
// The location of the one sector whose nebula shows in the sky of the sector at `loc`.
void nebulaSectorFor(const double loc[3], double out[3]);
// Whether a sector with this seed has a nebula: AuDice::Roll(1, 2) == 2 right after Seed.
bool seedHasNebula(quint32 seed);
constexpr int kLateNebulaIntervalMs = 5000;
constexpr int kLateNebulaTries = 3; // rebuilds per sector, in case the game and the hook ever disagree

// --- single player: the avatar kept online in the designer ----------------------------------------------
// In single player only AuModel::run keeps the avatar online (client/core/aumodel.cpp:102-111), and only
// while the view drains the sync queue (the gate at aumodel.cpp:75: fewer than 100 items). The view drains it
// only when it paints (AuDesignerView::RenderScene -> SyncScene, designer/core/audesignerview.cpp:2169-2175,
// 15100). A minimized or hidden client doesn't paint, so after 30 s (c_SecsToOffLine,
// atom/entities/actors/daperson.cpp:59, 7671-7719) the avatar goes offline, and its next Tock takes it out of
// the design environment (7822-7823, DesignEnvironmentExit 17790-17805): the "spat out onto a planet" the
// user sees after an alt-tab. The guard refreshes the online stamp as AuModel would, every few seconds, while
// the client is in the background in single player and the avatar is in a designer.
bool shouldKeepOnline(int runMode, bool appActive, bool inDesigner);
// AuModel::run stamps nothing while the atom the avatar controls (ParentControlAtom, the wormhole/deadhead
// case) exists and isn't in the Normal state (client/core/aumodel.cpp:93-100). The hook makes the same call.
// `state` is DaAtom::m_State; Normal is 0 (atom/entities/base/daatom.h:678).
bool controlBlocksKeepOnline(bool hasControl, int state);
// The AuModel::run facts the guard relies on, checked on the function's code (first byte at `codeRva`, the
// whole function). True when all hold; otherwise false and *why names the one that didn't:
// - one call to SyncAtomCount, and `cmp eax,0x63` (the gate at aumodel.cpp:75);
// - one call to SetOnLine, and the time stored at rsp+0x98 (aumodel.cpp:102-111);
// - exactly one ParentControlAtom call followed at once by `mov [rsp+0x60],rax; test rax,rax; je +0x0b;
//   mov edx,[rax+0x1c]; test edx,edx; jne rel32`, the jne landing inside the function (aumodel.cpp:93-100:
//   DaAtom::m_State, Normal = 0). The function has a second ParentControlAtom call (aumodel.cpp:162, online
//   only, `je` on eax), which this tail doesn't match.
bool checkModelRunForKeepOnline(const QByteArray& code, quint32 codeRva, quint32 syncAtomCountRva,
                                quint32 setOnLineRva, quint32 parentControlRva, QString* why);
constexpr int kKeepOnlineIntervalMs = 5000; // well inside the game's 30 s

// Single player: block DaPerson::Tock's automatic DesignEnvironmentExit call.
// AuApp::InitDesignerMode registers the new offline avatar (m_AccountOnLine = ACCT_Count) with ether.TickTock()
// and unlocks the ether before AuModel::run starts or AuApp::SetAvatarId runs, so a DtTock worker can Tock the
// avatar first and eject it straight onto the homeworld ("forbidden forest") before the first frame paints.
// A foreground freeze over 30 s (e.g. a long Finalize) hits the same DaPerson::Tock call because the UI thread
// stops draining the sync queue and a GUI timer cannot run while it is blocked. Explicit user exits go through
// AuAtomInterface::DesignerClose, not DaPerson::Tock, so redirecting only DaPerson::Tock's call in single
// player (run state 5 Solitaire or 6 Designer) stops every timeout/load-in ejection without affecting explicit
// exit or online play.
struct DesignerExitTarget
{
    quint32 tockRva = 0; // DaPerson::Tock
    int tockSize = 0;
    quint32 exitRva = 0; // DaPerson::DesignEnvironmentExit
};
// True for single-user run states (5 Solitaire, 6 Designer).
bool designerExitBlocked(int runState);
namespace designerExit {
void gate(void* person);
void configure(bool live, const volatile int* runState, void (*exitFn)(void*));
bool live();
volatile long* blockedCounter();
volatile long* passedCounter();
} // namespace designerExit
// Redirects DaPerson::Tock's single `e8 rel32` call to DaPerson::DesignEnvironmentExit through designerExit::gate.
// Writes nothing unless DaPerson::Tock contains exactly one call to exitRva and no jmp to it, and runState is set.
// Goes live only after the write succeeds; a failed or dry-run write leaves the gate off and frees its near block.
bool installDesignerExitGate(quintptr base, const DesignerExitTarget& t, const volatile int* runState,
                             GuardState* state, PatchWriteFn write = codepatch::writeChecked);

// True for the client's 3D scene/designer view classes (AuDesignerView and its subclass AuClientView).
// Preview QOpenGLWidgets like AuBodyRenderWidget (character dialog), AuDNAView, AuItemView, AuStarMapGL and
// AuContrailSample return false so longFrameSampler only watches the real 3D view.
bool isSamplerViewClass(const char* className);

// --- Shield Station cloak indicator fix -----------------------------------------------------------------
// DaVessel::DaVessel(const DaVessel& rhs) (atom/entities/vehicles/davessel.cpp:253-264) copies m_CloakView and
// m_CloakLook but zeroes m_Cloaked, m_CloakCooldownEndMs, m_DecloakMs, m_CloakRefusedEndMs and leaves
// m_CloakStrain default-initialized. When AuModel syncs a ship to the render thread via DaSc::Clone() ->
// DaSc::DaSc(const DaSc&) -> DaVessel::DaVessel(const DaVessel&) -> DaVessel::Refresh(), those zeroed fields
// overwrite the render-thread vessel's cloak state, leaving DpStationShield::CloakPanelState() stuck on
// CLOAKPANEL_Ready. Redirecting DaSc::DaSc(const DaSc&)'s single call to DaVessel::DaVessel(const DaVessel&)
// copies the missing POD cloak fields right after the original copy constructor finishes.
struct CloakPanelTarget
{
    quint32 scCopyRva = 0;       // DaSc::DaSc(const DaSc&)
    int scCopySize = 0;
    quint32 vesselCopyRva = 0;   // DaVessel::DaVessel(const DaVessel&)
    int vesselCopySize = 0;
    quint32 vesselRefreshRva = 0; // DaVessel::Refresh(DaAtom*, AuAtomRenderInfo*)
    int vesselRefreshSize = 0;
    quint32 cloakedOffset = 0xc58;      // bool m_Cloaked (1 byte)
    quint32 strainOffset = 0xc60;       // AuCloakStrain m_CloakStrain (float + QElapsedTimer = 24 bytes)
    quint32 cooldownOffset = 0xc78;     // qint64 m_CloakCooldownEndMs (8 bytes)
    quint32 decloakOffset = 0xc80;      // qint64 m_DecloakMs (8 bytes)
    quint32 refusedOffset = 0xc88;      // qint64 m_CloakRefusedEndMs (8 bytes)
};
namespace cloakPanel {
void copyCtor(void* self, const void* rhs);
void configure(bool live, void (*orig)(void*, const void*), const CloakPanelTarget& offsets);
bool live();
volatile long* copiedCounter();
} // namespace cloakPanel
// Installs the DaVessel copy-ctor wrapper on DaSc::DaSc(const DaSc&). Writes nothing unless DaSc::DaSc calls
// DaVessel::DaVessel exactly once (and never jumps to it), DaVessel::Refresh pins the cloak field offsets, and
// DaVessel::DaVessel still zeroes m_Cloaked/m_CloakCooldownEndMs/m_CloakRefusedEndMs.
bool installCloakPanelFix(quintptr base, const CloakPanelTarget& t, GuardState* state,
                          PatchWriteFn write = codepatch::writeChecked);

// --- autosave on focus loss (option, off by default) ----------------------------------------------------
// <name>-<yyyyMMdd-HHmmss>.SoH with the name made safe for a file name.
QString autosaveFileName(const QString& designName, const QDateTime& when);
// True for a name autosaveFileName makes: anything, then -yyyyMMdd-HHmmss.SoH.
bool isAutosaveFileName(const QString& fileName);
// Deletes all but the newest `keep` autosave files (by isAutosaveFileName) in `dir`; other files, including
// other .SoH files, are never touched. Returns how many it deleted.
int pruneAutosaves(const QString& dir, int keep);
constexpr int kAutosaveKeep = 10;

// --- single player: texture palette images kept at full size (option, on by default) --------------------
// From 2.0.9.1 the client runs AuDesign::RepairTexturePalette when a file is loaded into the studio and at
// finalize (OpenShoresMain@ae5f268 auapp.cpp:5376, auatominterface.cpp:457, dadesigner.cpp:1866,
// auscdesign.cpp:2806 and 2819, aubddesign.cpp:2324 and 2337, auatominterface.cpp:6879 and 8063). It scales a
// palette image over 256 px down to 256 (and gives a bad library texture its default), because the server
// refuses larger images. In single player there is no server, so with this option the hook points those nine
// calls at its own gate: in single player (AuApp run state 5 Solitaire or 6 Designer, read at the moment of
// the call) the gate returns 0 (nothing repaired) and the design keeps its images; in any other state it runs
// the game's function. Online nothing changes.
// The designer's palette dialog shrinks images too, through AuDesignTex::RepairPalette (the per-slot repair
// RepairTexturePalette itself uses): AuApp::DesignerSetTexturePalette (auapp.cpp:6668) and
// AuAtomInterface::DesignerSetTexturePalette (auatominterface.cpp:1196), the same code as 2.0.9 had there.
// Those two calls go to a second gate with the same rule (paletteSlotGate). RepairTexturePalette's own call
// to RepairPalette is left alone: in single player the outer gate already skips it, online it must run.
constexpr int kPaletteRepairSites = 9;
constexpr int kPaletteSlotSites = 2;
// sizes[] for the install: the nine callers, the two palette-dialog callers, then RepairTexturePalette.
constexpr int kPaletteSizes = kPaletteRepairSites + kPaletteSlotSites + 1;
struct PaletteRepairLayout
{
    quint32 repairRva; // AuDesign::RepairTexturePalette(); 0: the build has no repair, the option isn't needed
    // Each caller (paletteRepairCaller(i)) and its one `call RepairTexturePalette` (e8 rel32).
    quint32 callerRva[kPaletteRepairSites];
    quint32 callRva[kPaletteRepairSites];
    quint32 slotRepairRva; // AuDesignTex::RepairPalette(AuDesignTex*)
    // Each palette-dialog caller (paletteSlotCaller(i)) and its one `call RepairPalette`.
    quint32 slotCallerRva[kPaletteSlotSites];
    quint32 slotCallRva[kPaletteSlotSites];
    quint32 innerCallRva; // RepairTexturePalette's own call to RepairPalette, pinned and left alone
    // paletteFullSizeServers: AuApp::m_SceneUdpSocket (QUdpSocket) as an offset in AuApp (qApp), pinned by
    // AuApp::ConnectUdp's `lea r12,[rcx+off]` before its connectToHost. 0: the server mode stays off.
    quint32 appSceneSocket;
    // paletteFullSizeLive's 2048 px rule writes the palette itself, so it needs the palette's layout, each value
    // pinned by an instruction of the game's own repair (checked by paletteCapPinned; zeros: the rule stays off):
    // AuDesign::m_TexturePalette's offset (RepairTexturePalette's `lea rcx,[rcx+off]`), an AuDesignTex's size
    // (RepairPalette's `add rbx,size`), AuDesignTex::m_TexLib's offset (`movzx r15d,word [rbx+off]`) and the
    // slot count (the two `lea` that bound RepairPalette's defaults[] loop, rsi at its start and rbp at its end,
    // 2 bytes a slot). AuDesignTex::m_Image is at +0 (RepairPalette hands rbx to QImage::isNull as is).
    quint32 paletteOffset, texSize, texLibOffset, texCount;
    quint32 pinPaletteLea, pinTexSize, pinTexLib, pinSlotsStart, pinSlotsEnd;
};
// The mangled name of caller i, in the layout's order.
const char* paletteRepairCaller(int i);
const char* paletteSlotCaller(int i);
// Run states in which the gate skips the repair: AuApp::Solitaire (5) and AuApp::Designer (6), auapp.h:55-64.
bool paletteRepairSkipped(bool optionOn, int runState);

// --- paletteFullSizeServers: the same gates online, on a listed private server --------------------------
// What the hook can read of the client's connection, on the GUI thread, at the moment of a repair call:
// the game's own scene socket (AuApp::m_SceneUdpSocket; connected to g_Au.SceneServer(), auapp.cpp:1821) and
// the process's established TCP connections from Windows (the chat connection that carries designs goes to the
// same server, dtclientchat.cpp:62).
struct ServerModeInput
{
    bool socketReadable = false;   // the scene socket is a QUdpSocket the hook could ask
    bool socketConnected = false;  // ... in ConnectedState
    quint32 socketPeer = 0;        // ... its peer as IPv4 (host order), 0 if it isn't one
    bool tcpReadable = false;      // Windows gave this process's TCP tables (IPv4 and IPv6)
    QVector<quint32> tcpRemotes;   // remote IPv4 addresses of this process's connections (any state but listening,
                                   // closed or gone), loopback left out
    bool tcpOtherFamily = false;   // an established IPv6 connection to anything but ::1
};
// 10/8, 172.16/12 and 192.168/16 (host order). Not loopback: a server there is most likely a tunnel elsewhere.
bool isPrivateIPv4(quint32 a);
QString ipv4Text(quint32 a);
// The listed servers kept: IPv4 literals in a private range. Anything else is dropped with a note (names are
// never looked up).
QVector<quint32> parsePaletteServers(const QStringList& entries, QStringList* notes);
// True only if every check passes: something is listed; the scene socket is readable, connected and its
// peer is a listed private IPv4 address; the TCP tables are readable, hold no IPv6 connection, hold at least
// one connection, and every connection goes to that same peer. *why says which check failed.
// `anyServer` (paletteFullSizeLive) lifts only the list checks: nothing listed, a public peer and an unlisted
// peer all pass; every other check stays as it is.
bool serverModeSkips(const QVector<quint32>& listed, const ServerModeInput& in, QString* why,
                     bool anyServer = false);
// Reads the live state from the scene socket and Windows. GUI thread only (the socket lives there).
ServerModeInput readServerState(const QObject* sceneSocket);

// --- paletteFullSizeLive: the repo's 2048 px rule online, on any server ----------------------------------
// The 2.0.9.1 client scales a palette image down when a side is over 256 px: AuDesignTex::MaxImageDimension
// is `mov eax,0x100` (0x14160e280), and IsValid (0x14160e210) and RepairPalette (0x141619420, cmp eax,0x100
// and the QSize(256,256) at 0x142743f30) use 256 inline. The repo raised it to 2048
// (OpenShoresMain@1c4a45c audesign.cpp:56-59, "2k res blueprint images"). With the switch on, online, the
// gates run the repo's RepairPalette (audesign.cpp:61-79) with 2048 in place of the client's: an image with a
// side over 2048 px is scaled to fit 2048 x 2048, aspect kept, Qt::SmoothTransformation; one at 2048 px or
// below keeps its size. A slot without an image goes through the game's own RepairPalette on a copy holding
// only its library texture, so a bad library texture gets the game's default, as both versions do.
constexpr int kRepoMaxImageDimension = 2048;
// One image, by the repo's rule: true if it was scaled.
bool capPaletteImage(QImage* image, int limit = kRepoMaxImageDimension);
// The whole palette (texCount slots of texSize bytes, QImage at +0, the library texture id at texLibOffset).
// `gameRepair` is the game's RepairPalette, used only for the slots without an image. Returns the slots
// repaired; *scaled (if given) gets how many images were scaled.
int capPalette(void* palette, const PaletteRepairLayout& l, int (*gameRepair)(void*), int* scaled = nullptr);
// The pins of the palette layout, checked against the client's .text. *why says which one failed.
bool paletteCapPinned(const QByteArray& text, quint32 textRva, const PaletteRepairLayout& l, QString* why);

namespace palette {
// What the gates do with a repair now: the game's own (Game), nothing, so images keep their size (Keep: single
// player, or a listed private server), or the repo's 2048 px rule (Cap: paletteFullSizeLive, online on a
// server that isn't listed). *why: why the server mode isn't active, when it isn't.
enum class Mode { Game, Keep, Cap };
Mode modeNow(QString* why = nullptr);
// Whether the gate is live and would skip a repair now (Keep). The library exchange's own copy of the repair
// (GameBinding::normalizeAsStudioLoad) asks modeNow too, so its copy and the studio's always agree.
bool skipsNow();
// The repo's rule on a design's palette (Cap), as the gate runs it; the library exchange's copy uses it.
int capDesign(void* design);
// The server mode: the listed servers, the game's scene socket and the GUI thread. Off when `listed` is empty
// and `cap` is null. `cap` (paletteFullSizeLive, with its layout pinned): on any other scene server the
// repo's 2048 px rule runs (Mode::Cap). Each repair call reads the connection again (no cache), so a reconnect
// or a server change counts at once. Off the GUI thread it never skips or caps online: the game's repair runs.
void setServerMode(const QVector<quint32>& listed, const QObject* sceneSocket, quint32 guiThreadId,
                   const PaletteRepairLayout* cap = nullptr);
bool liveSwitchSet(); // paletteFullSizeLive is in the server mode
// offlinePaletteFullSize: whether single player keeps the images' size (Keep) or runs the game's repair (Game).
// The gates go in for either switch; this is on unless options.json switches offlinePaletteFullSize off.
void setSinglePlayerKeep(bool keep);
// For the tests: where the connection state comes from (default readServerState).
void setServerReader(ServerModeInput (*reader)(const QObject*));
// Whether the server mode is active now (Keep or Cap online), and why not (for the log); false in single player.
// *mode (if given) gets which.
bool serverModeNow(QString* why = nullptr, Mode* mode = nullptr);
volatile long* serverSkippedCounter(); // repairs (both kinds) skipped online on a listed server
volatile long* liveCappedCounter();    // repairs (both kinds) run by the repo's 2048 px rule (paletteFullSizeLive)
volatile long* liveScaledCounter();    // ... images it scaled down to 2048 px
quint32 lastServer();                  // the server of the last such skip
volatile long* skippedCounter(); // repairs skipped
volatile long* passedCounter();  // repairs handed to the game (not single player)
volatile long* slotSkippedCounter(); // palette-dialog repairs skipped
// The gates (the nine calls land in gate, the palette dialog's two in slotGate), and their settings: live,
// the run state field, the game's two repairs.
int gate(void* design);
int slotGate(void* palette);
void configure(bool live, const volatile int* runState, int (*repair)(void*), int (*slotRepair)(void*) = nullptr);
} // namespace palette

// Installs both gates. `sizes` (kPaletteSizes) are the callers' sizes in bytes, `text`/`textRva` the client's
// whole .text and `data` the image's other sections. Writes nothing unless each repair is its pinned RVA,
// every call is an e8 to it inside its pinned caller, each caller calls it once, and nothing else reaches
// either function: no other rel32 in .text (call, jmp, jcc, RIP-relative lea or mov), no short jump, and no
// 8-byte pointer to it in the data. So .text holds exactly those calls (nine to RepairTexturePalette; the two
// dialog calls and RepairTexturePalette's own to RepairPalette). `runState` is AuApp's run state field (read on each call). If a later
// write fails the earlier ones are put back; the gates go live only once all eleven are in, so a partial
// install still repairs everywhere, exactly as the game does.
bool installPaletteGate(quintptr base, const PaletteRepairLayout& l, const int sizes[kPaletteSizes],
                        const QByteArray& text, quint32 textRva, const QVector<QByteArray>& data,
                        const volatile int* runState, GuardState* state,
                        PatchWriteFn write = codepatch::writeChecked);

// --- Linux native Wayland mouse-look ---------------------------------------------------------------------
// Patches AuRawMouse::{IsActive,Take}, AuDesignerView::{GrabMouse,ReleaseMouse,SetCursor(DaPerson*)}, and
// AuDesignerView::ProcessControls() [clone .part.0] so native Wayland pointer locking and relative motion
// drive mouse-look without off-thread QCursor::pos()/setPos()/rect()/mapToGlobal() calls.
// All RVAs and offsets are measured on OpenShores 2.0.9.6 Linux x86_64 and checked byte-for-byte before writing.
namespace wayland_mouse {
class Controller;
}

struct WaylandMouseLayout
{
    quint32 rawIsActiveRva = 0;      // AuRawMouse::IsActive()
    quint32 rawTakeRva = 0;          // AuRawMouse::Take()
    quint32 rawActiveVarRva = 0;     // s_RawActive (int32)
    quint32 rawXVarRva = 0;          // s_RawX (int32)
    quint32 rawYVarRva = 0;          // s_RawY (int32)
    quint32 grabMouseRva = 0;        // AuDesignerView::GrabMouse()
    quint32 releaseMouseRva = 0;     // AuDesignerView::ReleaseMouse()
    quint32 setCursorRva = 0;        // AuDesignerView::SetCursor(DaPerson*)
    quint32 setCursorBlankRva = 0;   // `lea gp_AuGlobal(%rip),%rax` in SetCursor's blank-cursor branch
    quint32 gpAuGlobalRva = 0;       // gp_AuGlobal
    quint32 isSceneConnectedRva = 0; // AuApp::IsSceneConnected() const
    quint32 isInTransitionRva = 0;   // DaAtom::IsInTransition() const
    quint32 processPart0Rva = 0;     // AuDesignerView::ProcessControls() [clone .part.0]
    quint32 processGrabRva = 0;      // `mov 0x28(%rdi),%rax; lea 0x18(%rsp),%rsi` in .part.0
    quint32 processUiRva = 0;        // ProcessUIControls() call site right after m_ControlLock.unlock()
    quint32 freeMouseOffset = 0;     // AuDesignerView::m_bFreeMouse (bool)
    quint32 mouseGrabbedOffset = 0;  // AuDesignerView::m_MouseGrabbed (bool)
    quint32 sceneRenderedOffset = 0; // AuDesignerView::m_SceneRendered (bool)
    quint32 controlLockOffset = 0;   // AuDesignerView::m_ControlLock (QMutex)
    quint32 mouseVecAtomOffset = 0;  // AuDesignerView::m_MouseVecAtom (QPoint)
};

namespace waylandMouseHook {
struct StateOps
{
    bool (*isLocked)(wayland_mouse::Controller*) = nullptr;
    void (*takeDelta)(wayland_mouse::Controller*, int*, int*) = nullptr;
    bool (*lockForWidget)(wayland_mouse::Controller*, QWidget*) = nullptr;
    void (*unlock)(wayland_mouse::Controller*) = nullptr;
    bool (*hasFocus)(QWidget*) = nullptr;
};
// For tests: override how hooks query/control lock state (null restores Controller calls).
void setStateOps(const StateOps* ops);
void applyDeltaToView(void* view, int dx, int dy, const WaylandMouseLayout& l);
bool onProcessControlsLocked(void* view);
bool rawMouseIsActive();
quint64 rawMouseTake();
void onGrabMouse(void* view);
void onReleaseMouse();
void onSetCursorBlank(void* view, void* sceneAtom);
volatile long* processControlsCounter();
volatile long* rawTakeCounter();
volatile long* lockRequestCounter();
int inFlightCount();
} // namespace waylandMouseHook

bool checkWaylandMouseLayout(quintptr base, const WaylandMouseLayout& l, QString* why);
bool installWaylandMouseLook(quintptr base, const WaylandMouseLayout& l, wayland_mouse::Controller* ctrl,
                             GuardState* state, PatchWriteFn write = codepatch::writeChecked);
void uninstallWaylandMouseLook(PatchWriteFn write = codepatch::writeChecked);
