// SPDX-License-Identifier: MIT
#include "viewscreen.h"

#include "core/binding.h"
#include "os/os.h"

#include <QMutexLocker>
#include <QVector>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <GL/gl.h>
#else
#include <GL/gl.h>
#include <dlfcn.h>
#ifndef APIENTRY
#define APIENTRY
#endif
#endif

#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#endif
#ifndef GL_RENDERBUFFER
#define GL_RENDERBUFFER 0x8D41
#endif
#ifndef GL_FRAMEBUFFER_BINDING
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_RENDERBUFFER_BINDING
#define GL_RENDERBUFFER_BINDING 0x8CA7
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_DEPTH_STENCIL_ATTACHMENT
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#endif
#ifndef GL_DEPTH24_STENCIL8
#define GL_DEPTH24_STENCIL8 0x88F0
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_STENCIL_BUFFER_BIT
#define GL_STENCIL_BUFFER_BIT 0x00000400
#endif

namespace draw {

namespace {

// Verified OpenShores 2.0.9.1 mangled signatures (ref_hook.cpp:2525-2528).
constexpr const char* kSolarRenderEnv =
    "_ZN13DaSolarSystem17RenderEnvironmentERK11AuMatrix4x4S2_S2_R16AuAtomRenderInfoP8DaPerson";
constexpr const char* kArenaRenderEnv =
    "_ZN7DaArena17RenderEnvironmentERK11AuMatrix4x4S2_S2_R16AuAtomRenderInfoP8DaPerson";
constexpr const char* kRenderEnvObject =
    "_ZN4DaSc23RenderEnvironmentObjectERK11AuMatrix4x4R16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR15AuRenderLastMap10RENDERPASSR10DaAtomListSE_SE_SE_SE_SE_";

using FnGenFramebuffers = void(APIENTRY*)(GLsizei, GLuint*);
using FnDeleteFramebuffers = void(APIENTRY*)(GLsizei, const GLuint*);
using FnBindFramebuffer = void(APIENTRY*)(GLenum, GLuint);
using FnFramebufferTexture2D = void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint, GLint);
using FnFramebufferRenderbuffer = void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint);
using FnCheckFramebufferStatus = GLenum(APIENTRY*)(GLenum);
using FnGenRenderbuffers = void(APIENTRY*)(GLsizei, GLuint*);
using FnDeleteRenderbuffers = void(APIENTRY*)(GLsizei, const GLuint*);
using FnBindRenderbuffer = void(APIENTRY*)(GLenum, GLuint);
using FnRenderbufferStorage = void(APIENTRY*)(GLenum, GLenum, GLsizei, GLsizei);

double monotonicSeconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool hasCurrentGlContext()
{
#ifdef _WIN32
    return wglGetCurrentContext() != nullptr;
#else
    using FnGlxGetCurrentContext = void* (*)();
    static FnGlxGetCurrentContext fn = reinterpret_cast<FnGlxGetCurrentContext>(dlsym(RTLD_DEFAULT, "glXGetCurrentContext"));
    return fn && fn() != nullptr;
#endif
}

struct FboProcs
{
    FnGenFramebuffers genFramebuffers = nullptr;
    FnDeleteFramebuffers deleteFramebuffers = nullptr;
    FnBindFramebuffer bindFramebuffer = nullptr;
    FnFramebufferTexture2D framebufferTexture2D = nullptr;
    FnFramebufferRenderbuffer framebufferRenderbuffer = nullptr;
    FnCheckFramebufferStatus checkFramebufferStatus = nullptr;
    FnGenRenderbuffers genRenderbuffers = nullptr;
    FnDeleteRenderbuffers deleteRenderbuffers = nullptr;
    FnBindRenderbuffer bindRenderbuffer = nullptr;
    FnRenderbufferStorage renderbufferStorage = nullptr;

    static void* procAddress(const char* name)
    {
#ifdef _WIN32
        void* p = reinterpret_cast<void*>(wglGetProcAddress(name));
        if (!p) {
            HMODULE gl = GetModuleHandleW(L"opengl32.dll");
            if (gl)
                p = reinterpret_cast<void*>(GetProcAddress(gl, name));
        }
        return p;
#else
        using FnGlxGetProc = void* (*)(const GLubyte*);
        static FnGlxGetProc glxGetProc = nullptr;
        static bool probed = false;
        if (!probed) {
            probed = true;
            glxGetProc = reinterpret_cast<FnGlxGetProc>(dlsym(RTLD_DEFAULT, "glXGetProcAddressARB"));
            if (!glxGetProc)
                glxGetProc = reinterpret_cast<FnGlxGetProc>(dlsym(RTLD_DEFAULT, "glXGetProcAddress"));
        }
        return glxGetProc ? glxGetProc(reinterpret_cast<const GLubyte*>(name)) : nullptr;
#endif
    }

    bool resolve()
    {
        if (!hasCurrentGlContext())
            return false;
        genFramebuffers = reinterpret_cast<FnGenFramebuffers>(procAddress("glGenFramebuffers"));
        deleteFramebuffers = reinterpret_cast<FnDeleteFramebuffers>(procAddress("glDeleteFramebuffers"));
        bindFramebuffer = reinterpret_cast<FnBindFramebuffer>(procAddress("glBindFramebuffer"));
        framebufferTexture2D = reinterpret_cast<FnFramebufferTexture2D>(procAddress("glFramebufferTexture2D"));
        framebufferRenderbuffer = reinterpret_cast<FnFramebufferRenderbuffer>(procAddress("glFramebufferRenderbuffer"));
        checkFramebufferStatus = reinterpret_cast<FnCheckFramebufferStatus>(procAddress("glCheckFramebufferStatus"));
        genRenderbuffers = reinterpret_cast<FnGenRenderbuffers>(procAddress("glGenRenderbuffers"));
        deleteRenderbuffers = reinterpret_cast<FnDeleteRenderbuffers>(procAddress("glDeleteRenderbuffers"));
        bindRenderbuffer = reinterpret_cast<FnBindRenderbuffer>(procAddress("glBindRenderbuffer"));
        renderbufferStorage = reinterpret_cast<FnRenderbufferStorage>(procAddress("glRenderbufferStorage"));
        return genFramebuffers && deleteFramebuffers && bindFramebuffer && framebufferTexture2D &&
               framebufferRenderbuffer && checkFramebufferStatus && genRenderbuffers && deleteRenderbuffers &&
               bindRenderbuffer && renderbufferStorage;
    }
};

void deleteGlObjects(const FboProcs& procs, unsigned int* fbo, unsigned int* rbo, unsigned int* tex)
{
    if (fbo && *fbo) {
        if (procs.deleteFramebuffers) {
            const GLuint id = *fbo;
            procs.deleteFramebuffers(1, &id);
        }
        *fbo = 0;
    }
    if (rbo && *rbo) {
        if (procs.deleteRenderbuffers) {
            const GLuint id = *rbo;
            procs.deleteRenderbuffers(1, &id);
        }
        *rbo = 0;
    }
    if (tex && *tex) {
        const GLuint id = *tex;
        glDeleteTextures(1, &id);
        *tex = 0;
    }
}

bool ensureTarget(const FboProcs& procs, uint32_t px, unsigned int* fbo, unsigned int* rbo, unsigned int* tex, uint32_t* allocatedPx)
{
    const GLsizei dim = GLsizei(std::clamp(px, Viewscreen::kMinPx, Viewscreen::kMaxPx));
    if (*fbo && *rbo && *tex && *allocatedPx == uint32_t(dim))
        return true;

    GLint prevTex = 0, prevRbo = 0, prevFbo = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &prevRbo);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);

    if (!*fbo) {
        GLuint id = 0;
        procs.genFramebuffers(1, &id);
        *fbo = id;
    }
    if (!*tex) {
        GLuint id = 0;
        glGenTextures(1, &id);
        *tex = id;
    }
    if (!*rbo) {
        GLuint id = 0;
        procs.genRenderbuffers(1, &id);
        *rbo = id;
    }
    if (!*fbo || !*tex || !*rbo) {
        procs.bindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
        procs.bindRenderbuffer(GL_RENDERBUFFER, GLuint(prevRbo));
        glBindTexture(GL_TEXTURE_2D, GLuint(prevTex));
        deleteGlObjects(procs, fbo, rbo, tex);
        *allocatedPx = 0;
        return false;
    }

    glBindTexture(GL_TEXTURE_2D, GLuint(*tex));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, dim, dim, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    procs.bindRenderbuffer(GL_RENDERBUFFER, GLuint(*rbo));
    procs.renderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, dim, dim);

    procs.bindFramebuffer(GL_FRAMEBUFFER, GLuint(*fbo));
    procs.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, GLuint(*tex), 0);
    procs.framebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, GLuint(*rbo));

    const bool complete = procs.checkFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;

    procs.bindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    procs.bindRenderbuffer(GL_RENDERBUFFER, GLuint(prevRbo));
    glBindTexture(GL_TEXTURE_2D, GLuint(prevTex));

    if (!complete) {
        deleteGlObjects(procs, fbo, rbo, tex);
        *allocatedPx = 0;
        return false;
    }

    *allocatedPx = uint32_t(dim);
    return true;
}

// Minimal global state for installed environment detours (no heap allocation in draw path).
Viewscreen* g_activeViewscreen = nullptr;
using EnvRenderFn = void (*)(void*, const void*, const void*, const void*, void*, void*);
using EnvObjectFn = void (*)(void*, const void*, void*, void*, const void*, void*, int, void*, void*, void*, void*, void*, void*);
EnvRenderFn g_origSolarEnv = nullptr;
EnvRenderFn g_origArenaEnv = nullptr;
EnvObjectFn g_origEnvObject = nullptr;
thread_local int t_envDepth = 0;

} // namespace

void detourSolarEnvImpl(void* self, const void* proj, const void* farProj, const void* model, void* ari, void* person)
{
    if (!g_origSolarEnv)
        return;

    Viewscreen* const vs = g_activeViewscreen;
    if (vs && t_envDepth == 0 && !vs->inRenderPass() && hasCurrentGlContext()) {
        FboProcs procs;
        Viewscreen::EnvPassTarget target;
        if (procs.resolve() && vs->prepareRenderPass(&target)) {
            bool ok = ensureTarget(procs, target.px, &target.fbo, &target.rbo, &target.tex, &target.allocatedPx);
            if (ok) {
                GLint prevViewport[4] = {};
                GLint prevFbo = 0;
                GLfloat prevClear[4] = {};
                GLboolean prevDepthMask = GL_TRUE;
                glGetIntegerv(GL_VIEWPORT, prevViewport);
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
                glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClear);
                glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);

                const GLsizei dim = GLsizei(target.allocatedPx);
                procs.bindFramebuffer(GL_FRAMEBUFFER, GLuint(target.fbo));
                glViewport(0, 0, dim, dim);
                glDepthMask(GL_TRUE);
                glClearColor(0.f, 0.f, 0.f, 1.f);
                glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
                glDepthMask(prevDepthMask);

                if (vs->beginRenderPass()) {
                    ++t_envDepth;
                    g_origSolarEnv(self, proj, farProj, model, ari, person);
                    --t_envDepth;
                    vs->endRenderPass();
                } else {
                    ok = false;
                }

                procs.bindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
                glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
                glClearColor(prevClear[0], prevClear[1], prevClear[2], prevClear[3]);
                glDepthMask(prevDepthMask);
            }
            vs->finishRenderPass(target, ok);
        }
    }

    ++t_envDepth;
    g_origSolarEnv(self, proj, farProj, model, ari, person);
    --t_envDepth;
}

void detourArenaEnvImpl(void* self, const void* proj, const void* farProj, const void* model, void* ari, void* person)
{
    if (!g_origArenaEnv)
        return;

    Viewscreen* const vs = g_activeViewscreen;
    if (vs && t_envDepth == 0 && !vs->inRenderPass() && hasCurrentGlContext()) {
        FboProcs procs;
        Viewscreen::EnvPassTarget target;
        if (procs.resolve() && vs->prepareRenderPass(&target)) {
            bool ok = ensureTarget(procs, target.px, &target.fbo, &target.rbo, &target.tex, &target.allocatedPx);
            if (ok) {
                GLint prevViewport[4] = {};
                GLint prevFbo = 0;
                GLfloat prevClear[4] = {};
                GLboolean prevDepthMask = GL_TRUE;
                glGetIntegerv(GL_VIEWPORT, prevViewport);
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
                glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClear);
                glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);

                const GLsizei dim = GLsizei(target.allocatedPx);
                procs.bindFramebuffer(GL_FRAMEBUFFER, GLuint(target.fbo));
                glViewport(0, 0, dim, dim);
                glDepthMask(GL_TRUE);
                glClearColor(0.f, 0.f, 0.f, 1.f);
                glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
                glDepthMask(prevDepthMask);

                if (vs->beginRenderPass()) {
                    ++t_envDepth;
                    g_origArenaEnv(self, proj, farProj, model, ari, person);
                    --t_envDepth;
                    vs->endRenderPass();
                } else {
                    ok = false;
                }

                procs.bindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
                glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
                glClearColor(prevClear[0], prevClear[1], prevClear[2], prevClear[3]);
                glDepthMask(prevDepthMask);
            }
            vs->finishRenderPass(target, ok);
        }
    }

    ++t_envDepth;
    g_origArenaEnv(self, proj, farProj, model, ari, person);
    --t_envDepth;
}

void detourEnvObjectImpl(void* self, const void* proj, void* ari, void* rmod, const void* person, void* last, int pass,
                         void* a, void* b, void* c, void* d, void* e, void* f)
{
    Viewscreen* const vs = g_activeViewscreen;
    if (vs && vs->inRenderPass() && vs->shouldSkipEnvObject(self))
        return;
    if (g_origEnvObject)
        g_origEnvObject(self, proj, ari, rmod, person, last, pass, a, b, c, d, e, f);
}

Viewscreen::~Viewscreen()
{
    cleanup();
}

void Viewscreen::bind(const Binding& game)
{
    removeDetours();
    m_solarEnvFn = game.fn(kSolarRenderEnv);
    m_arenaEnvFn = game.fn(kArenaRenderEnv);
    m_envObjFn = game.fn(kRenderEnvObject);
    m_atomIdOffset = game.at().atomId;
}

void Viewscreen::installDetours(QStringList* hooked, QStringList* skipped)
{
    g_activeViewscreen = this;

    auto installOne = [&](quintptr fn, void* repl, bool* flag, void** targetOut, void** origOut, auto* globalOrig, const char* name) {
        if (fn && !*flag) {
            void* target = reinterpret_cast<void*>(fn);
            void* orig = nullptr;
            if (os::detourInstall(target, repl, &orig)) {
                *targetOut = target;
                *origOut = orig;
                *globalOrig = reinterpret_cast<std::remove_reference_t<decltype(*globalOrig)>>(orig);
                *flag = true;
                if (hooked)
                    hooked->append(QString::fromLatin1(name));
            } else if (skipped) {
                skipped->append(QString::fromLatin1(name));
            }
        } else if (!fn && skipped) {
            skipped->append(QString::fromLatin1(name));
        }
    };

    installOne(m_solarEnvFn, reinterpret_cast<void*>(&detourSolarEnvImpl), &m_solarHooked, &m_solarEnvTarget, &m_solarEnvOrig,
               &g_origSolarEnv, kSolarRenderEnv);
    installOne(m_arenaEnvFn, reinterpret_cast<void*>(&detourArenaEnvImpl), &m_arenaHooked, &m_arenaEnvTarget, &m_arenaEnvOrig,
               &g_origArenaEnv, kArenaRenderEnv);
    installOne(m_envObjFn, reinterpret_cast<void*>(&detourEnvObjectImpl), &m_envObjHooked, &m_envObjTarget, &m_envObjOrig,
               &g_origEnvObject, kRenderEnvObject);
}

void Viewscreen::removeDetours()
{
    auto removeOne = [](bool* flag, void** target, void** orig, auto* globalOrig) {
        if (*flag && *target) {
            os::detourRemove(*target);
            *flag = false;
            *target = nullptr;
            *orig = nullptr;
            *globalOrig = nullptr;
        }
    };

    removeOne(&m_solarHooked, &m_solarEnvTarget, &m_solarEnvOrig, &g_origSolarEnv);
    removeOne(&m_arenaHooked, &m_arenaEnvTarget, &m_arenaEnvOrig, &g_origArenaEnv);
    removeOne(&m_envObjHooked, &m_envObjTarget, &m_envObjOrig, &g_origEnvObject);

    if (g_activeViewscreen == this)
        g_activeViewscreen = nullptr;
}

bool Viewscreen::request(OsmDisplay display, OsmShip ship, const float at[3], const float fwd[3], uint32_t px)
{
    if (!display || !ship || !at || !fwd)
        return false;
    if (m_inRenderPass.load())
        return false;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(at[i]) || !std::isfinite(fwd[i]))
            return false;
    }
    const float fwdLen = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
    if (!(fwdLen > 1e-6f))
        return false;

    const uint32_t clampedPx = std::clamp(px, kMinPx, kMaxPx);

    QMutexLocker locker(&m_lock);
    auto existing = m_entries.find(display);
    if (existing == m_entries.end()) {
        if (m_countsByShip.value(ship) >= kMaxActive)
            return false;
        Entry e;
        e.display = display;
        e.ship = ship;
        e.at[0] = at[0];
        e.at[1] = at[1];
        e.at[2] = at[2];
        e.fwd[0] = fwd[0] / fwdLen;
        e.fwd[1] = fwd[1] / fwdLen;
        e.fwd[2] = fwd[2] / fwdLen;
        e.px = clampedPx;
        m_entries.insert(display, e);
        m_countsByShip[ship] += 1;
        return true;
    }

    if (existing.value().ship != ship) {
        if (m_countsByShip.value(ship) >= kMaxActive)
            return false;
        const OsmShip oldShip = existing.value().ship;
        const int oldCount = m_countsByShip.value(oldShip) - 1;
        if (oldCount <= 0)
            m_countsByShip.remove(oldShip);
        else
            m_countsByShip[oldShip] = oldCount;
        m_countsByShip[ship] += 1;
        existing.value().ship = ship;
    }
    existing.value().at[0] = at[0];
    existing.value().at[1] = at[1];
    existing.value().at[2] = at[2];
    existing.value().fwd[0] = fwd[0] / fwdLen;
    existing.value().fwd[1] = fwd[1] / fwdLen;
    existing.value().fwd[2] = fwd[2] / fwdLen;
    existing.value().px = clampedPx;
    return true;
}

void Viewscreen::setBoardedShip(OsmShip ship, uint32_t atomId)
{
    m_boardedShip.store(ship, std::memory_order_relaxed);
    m_boardedAtomId.store(atomId, std::memory_order_relaxed);
}

OsmShip Viewscreen::boardedShip() const
{
    return m_boardedShip.load(std::memory_order_relaxed);
}

bool Viewscreen::prepareRenderPass(EnvPassTarget* outTarget)
{
    if (!outTarget)
        return false;
    const double now = monotonicSeconds();
    const double minInterval = 1.0 / double(kMaxFps);
    const OsmShip boarded = m_boardedShip.load(std::memory_order_relaxed);

    QMutexLocker locker(&m_lock);
    if (m_entries.isEmpty())
        return false;
    if (m_lastRenderSec >= 0.0 && (now - m_lastRenderSec) < minInterval)
        return false;

    const Entry* chosen = nullptr;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
        if (boarded != 0 && it.value().ship != boarded)
            continue;
        chosen = &it.value();
        break;
    }
    if (!chosen)
        return false;

    m_lastRenderSec = now;
    outTarget->display = chosen->display;
    outTarget->px = chosen->px;
    outTarget->fbo = chosen->fbo;
    outTarget->rbo = chosen->rbo;
    outTarget->tex = chosen->tex;
    outTarget->allocatedPx = chosen->allocatedPx;
    return true;
}

void Viewscreen::finishRenderPass(const EnvPassTarget& target, bool ok)
{
    Entry stale;
    bool releaseStale = false;
    {
        QMutexLocker locker(&m_lock);
        auto it = m_entries.find(target.display);
        if (it != m_entries.end()) {
            it.value().fbo = ok ? target.fbo : 0u;
            it.value().rbo = ok ? target.rbo : 0u;
            it.value().tex = ok ? target.tex : 0u;
            it.value().allocatedPx = ok ? target.allocatedPx : 0u;
        } else if (target.fbo || target.rbo || target.tex) {
            stale.fbo = target.fbo;
            stale.rbo = target.rbo;
            stale.tex = target.tex;
            releaseStale = true;
        }
    }
    if (releaseStale)
        releaseGlEntry(&stale);
}

bool Viewscreen::shouldSkipEnvObject(const void* self) const
{
    if (!self || m_atomIdOffset <= 0)
        return false;
    const uint32_t boardedAtom = m_boardedAtomId.load(std::memory_order_relaxed);
    if (!boardedAtom)
        return false;
    uint32_t atomId = 0;
    std::memcpy(&atomId, static_cast<const char*>(self) + m_atomIdOffset, sizeof(atomId));
    return atomId == boardedAtom;
}

bool Viewscreen::beginRenderPass()
{
    bool expected = false;
    return m_inRenderPass.compare_exchange_strong(expected, true);
}

void Viewscreen::endRenderPass()
{
    m_inRenderPass.store(false);
}

bool Viewscreen::inRenderPass() const
{
    return m_inRenderPass.load();
}

void Viewscreen::setInRenderPass(bool inPass)
{
    m_inRenderPass.store(inPass);
}

unsigned int Viewscreen::textureFor(OsmDisplay display) const
{
    if (!display)
        return 0;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(display);
    return it != m_entries.constEnd() ? it.value().tex : 0u;
}

void Viewscreen::releaseGlEntry(Entry* entry)
{
    if (!entry)
        return;
    if (!entry->fbo && !entry->rbo && !entry->tex)
        return;

    if (!hasCurrentGlContext()) {
        entry->fbo = 0;
        entry->rbo = 0;
        entry->tex = 0;
        entry->allocatedPx = 0;
        return;
    }

    FboProcs procs;
    procs.resolve();
    deleteGlObjects(procs, &entry->fbo, &entry->rbo, &entry->tex);
    entry->allocatedPx = 0;
}

void Viewscreen::removeDisplayLocked(OsmDisplay display, QVector<Entry>* toRelease)
{
    auto it = m_entries.find(display);
    if (it == m_entries.end())
        return;
    const OsmShip ship = it.value().ship;
    const int next = m_countsByShip.value(ship) - 1;
    if (next <= 0)
        m_countsByShip.remove(ship);
    else
        m_countsByShip[ship] = next;
    if (toRelease && (it.value().fbo || it.value().rbo || it.value().tex))
        toRelease->append(it.value());
    m_entries.erase(it);
}

void Viewscreen::forgetDisplay(OsmDisplay display)
{
    if (!display)
        return;
    QVector<Entry> toRelease;
    {
        QMutexLocker locker(&m_lock);
        removeDisplayLocked(display, &toRelease);
    }
    for (Entry& e : toRelease)
        releaseGlEntry(&e);
}

void Viewscreen::forgetShip(OsmShip ship)
{
    if (!ship)
        return;
    QVector<Entry> toRelease;
    {
        QMutexLocker locker(&m_lock);
        QVector<OsmDisplay> displays;
        for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
            if (it.value().ship == ship)
                displays.append(it.key());
        }
        for (OsmDisplay d : displays)
            removeDisplayLocked(d, &toRelease);
    }
    for (Entry& e : toRelease)
        releaseGlEntry(&e);
}

void Viewscreen::cleanup()
{
    removeDetours();
    m_inRenderPass.store(false);

    QVector<Entry> toRelease;
    {
        QMutexLocker locker(&m_lock);
        m_lastRenderSec = -1.0;
        for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
            if (it.value().fbo || it.value().rbo || it.value().tex)
                toRelease.append(it.value());
        }
        m_entries.clear();
        m_countsByShip.clear();
    }
    for (Entry& e : toRelease)
        releaseGlEntry(&e);
}

} // namespace draw
