// SPDX-License-Identifier: MIT
// Offscreen live viewscreen FBO management and recursion-guarded environment detours (API 1.2, D4).
#pragma once

#include "osm.h"

#include <QHash>
#include <QMutex>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

#include <atomic>
#include <cstdint>

class Binding;

namespace draw {

class Viewscreen
{
public:
    static constexpr int kMaxActive = 4;
    static constexpr uint32_t kMinPx = 128;
    static constexpr uint32_t kMaxPx = 1024;
    static constexpr uint32_t kMaxFps = 30;

    Viewscreen() = default;
    ~Viewscreen();
    Viewscreen(const Viewscreen&) = delete;
    Viewscreen& operator=(const Viewscreen&) = delete;

    // Safely looks up DaSolarSystem::RenderEnvironment and DaArena::RenderEnvironment if present.
    void bind(const Binding& game);

    void installDetours(QStringList* hooked, QStringList* skipped);
    void removeDetours();

    // Clamps px to [kMinPx, kMaxPx], enforces max kMaxActive viewscreens per ship,
    // rejects building displays (ship == 0), and rejects while inside a viewscreen render pass.
    bool request(OsmDisplay display, OsmShip ship, const float at[3], const float fwd[3], uint32_t px);

    // Tracks the currently boarded ship so offscreen viewscreen passes skip own-ship geometry.
    void setBoardedShip(OsmShip ship, uint32_t atomId = 0);
    OsmShip boardedShip() const;

    // Recursion guard: beginRenderPass() returns false if already inside a viewscreen pass.
    bool beginRenderPass();
    void endRenderPass();
    bool inRenderPass() const;
    void setInRenderPass(bool inPass);

    // Returns the OpenGL FBO color texture handle for the display, or 0 when none.
    unsigned int textureFor(OsmDisplay display) const;

    void forgetDisplay(OsmDisplay display);
    void forgetShip(OsmShip ship);
    void cleanup();

private:
    struct Entry
    {
        OsmDisplay display = 0;
        OsmShip ship = 0;
        float at[3] = {};
        float fwd[3] = {};
        uint32_t px = kMinPx;
        uint32_t allocatedPx = 0;
        unsigned int fbo = 0;
        unsigned int rbo = 0;
        unsigned int tex = 0;
    };

    struct EnvPassTarget
    {
        OsmDisplay display = 0;
        uint32_t px = 0;
        unsigned int fbo = 0;
        unsigned int rbo = 0;
        unsigned int tex = 0;
        uint32_t allocatedPx = 0;
    };

    bool prepareRenderPass(EnvPassTarget* outTarget);
    void finishRenderPass(const EnvPassTarget& target, bool ok);
    bool shouldSkipEnvObject(const void* self) const;
    void releaseGlEntry(Entry* entry);
    void removeDisplayLocked(OsmDisplay display, QVector<Entry>* toRelease);

    quintptr m_solarEnvFn = 0;
    quintptr m_arenaEnvFn = 0;
    quintptr m_envObjFn = 0;
    int m_atomIdOffset = 0;
    void* m_solarEnvTarget = nullptr;
    void* m_arenaEnvTarget = nullptr;
    void* m_envObjTarget = nullptr;
    void* m_solarEnvOrig = nullptr;
    void* m_arenaEnvOrig = nullptr;
    void* m_envObjOrig = nullptr;
    bool m_solarHooked = false;
    bool m_arenaHooked = false;
    bool m_envObjHooked = false;

    std::atomic<bool> m_inRenderPass{false};
    std::atomic<OsmShip> m_boardedShip{0};
    std::atomic<uint32_t> m_boardedAtomId{0};
    mutable QMutex m_lock;
    double m_lastRenderSec = -1.0;
    QHash<OsmDisplay, Entry> m_entries;
    QHash<OsmShip, int> m_countsByShip;

    friend void detourSolarEnvImpl(void* self, const void* proj, const void* farProj, const void* model, void* ari, void* person);
    friend void detourArenaEnvImpl(void* self, const void* proj, const void* farProj, const void* model, void* ari, void* person);
    friend void detourEnvObjectImpl(void* self, const void* proj, void* ari, void* rmod, const void* person, void* last, int pass,
                                    void* a, void* b, void* c, void* d, void* e, void* f);
};

} // namespace draw
