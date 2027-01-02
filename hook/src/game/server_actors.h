// SPDX-License-Identifier: MIT
// Real server actor queries, cosmetic cues, anti-cheat visibility filtering, and ambient city-walker suppression
// (OSM API 1.3, uses: "actors").
#pragma once

#include "osm.h"

#include <QHash>
#include <QMutex>
#include <QString>
#include <QVector>

#include <atomic>
#include <cstdint>

class Binding;

namespace game {

struct WorldShape;

struct ServerActorSnapshot
{
    uint32_t atomId = 0;
    uint32_t parentKind = OSM_FRAME_WORLD; // OSM_FRAME_*
    uint32_t parentHandle = 0;
    uint32_t parentId = 0;
    uint32_t empireId = 0;
    float pos[3] = {};
    float yaw = 0.f;
    float speed = 0.f;
    uint32_t npcRole = 0;       // AuDef::NPC_ROLE (ROLE_Worker == 5)
    uint32_t orderType = 0;     // AuDef::CITIZEN_ORDER (ORDER_GoToTarget == 8, ORDER_Stay == 0)
    uint32_t orderTarget = 0;
    uint32_t stationId = 0;
    uint32_t companionId = 0;
    uint32_t assignedShip = 0;
    uint32_t posture = 0;
    uint32_t chroma = 0;
    QString speciesKey;
    float hp = 0.f;
    float maxHp = 0.f;
    bool alive = false;
    bool dying = false;
    bool hasGear = false;
    bool inBuilding = false;
    bool inShip = false;
    bool indestructible = false;
    bool speaking = false;
    bool inCombat = false;
    bool isPlayer = false;
    bool isSelf = false;
    bool cloaked = false;
    bool stealthed = false;
    bool openAccessParent = false;
    bool inFrustum = true;
    float distanceFt = 0.f;
};

struct VisibilityContext
{
    uint32_t playerEmpireId = 0;
    OsmShip aboardShip = 0;
    OsmBuilding insideBuilding = 0;
};

// Pure-data predicate: true iff this actor is a safe-to-replace outdoor ambient city walker.
// Accepts outdoor ROLE_Worker with ORDER_GoToTarget -> parentId, empty gear, full HP, alive, no station/companion/ship.
bool isClientSideAmbientWalker(const ServerActorSnapshot& snap);

class ServerActors
{
public:
    static constexpr float kOutOfFrustumRadiusFt = 25.f;
    static constexpr uint32_t kMaxActors = 256;

    ServerActors() = default;
    ~ServerActors();
    ServerActors(const ServerActors&) = delete;
    ServerActors& operator=(const ServerActors&) = delete;

    void bind(const Binding& game);

    // Anti-cheat visibility filter applied to every osm_server_actors snapshot.
    static QVector<OsmServerActor> filterServerActors(const QVector<ServerActorSnapshot>& all, const VisibilityContext& ctx);
    // Clip-space frustum test against a 16-element column-major VP matrix; fails closed when vpColMajor is null.
    static bool isPointInClipFrustum(const double* vpColMajor, const float pos[3]);
    // The turn about the local up of somebody at `place` who faces `forward`: forward = -sin(yaw) * east + cos(yaw) * north.
    static float yawAbout(const WorldShape& shape, const double place[3], const double forward[3]);
    // Calls an AuId-returning getter using Itanium C++ ABI hidden first sret pointer.
    static uint32_t queryOrderTargetId(void (*orderTargetFn)(uint32_t* sret, const void* self), const void* npc);

    // Installs/removes detours guarding DaNpc::RenderEnvironmentObject, DaCreature::RenderSunShadowDepth,
    // and DaCreature::RenderLast when walkerMode() != 0 && isClientSideAmbientWalker(snap).
    bool installSuppressionDetours(const Binding& game);
    void removeSuppressionDetours();

    uint32_t list(OsmServerActor* out, uint32_t stride, uint32_t most) const;
    uint32_t cue(const QString& modId, uint32_t atomId, const OsmActorCue* cue);
    uint32_t setWalkerMode(const QString& modId, uint32_t mode);
    uint32_t walkerMode() const;

    bool isAmbientWalkerSuppressed(const void* npc) const;
    bool readNpcSnapshot(const void* npc, ServerActorSnapshot* out) const;
    void refreshLive(const void* containerAtom, uint32_t parentKind, uint32_t parentHandle,
                     const void* sceneAtom, const VisibilityContext& ctx, double nowSec,
                     const double* vpColMajor = nullptr, const float* eyeLocal = nullptr);
    void setActorsForTest(const QVector<ServerActorSnapshot>& actors, const VisibilityContext& ctx);
    bool takeCue(uint32_t atomId, OsmActorCue* out) const;
    void stopMod(const QString& modId);

private:
    struct CueRecord
    {
        QString modId;
        OsmActorCue cue = {};
    };

    const Binding* m_game = nullptr;
    using DynamicCastFn = const void* (*)(const void*, const void*, const void*, ptrdiff_t);
    int (*m_npcRoleFn)(const void*) = nullptr;
    short int (*m_curHpFn)(const void*) = nullptr;
    short int (*m_maxHpFn)(const void*) = nullptr;
    bool (*m_isDeadFn)(const void*) = nullptr;
    bool (*m_isDyingFn)(const void*) = nullptr;
    void (*m_speciesNameFn)(QString* sret, const void* self) = nullptr;
    bool (*m_isAlertFn)(const void*) = nullptr;
    bool (*m_spokeRecentlyFn)(const void*, int) = nullptr;
    bool (*m_isInvisibleOffLineFn)(const void*) = nullptr;
    bool (*m_isCrouchedFn)(const void*) = nullptr;
    bool (*m_isProneFn)(const void*) = nullptr;
    bool (*m_isSwimmingFn)(const void*) = nullptr;
    bool (*m_isFlyingFn)(const void*) = nullptr;
    bool (*m_isInBerthFn)(const void*) = nullptr;
    bool (*m_isClimbingLadderFn)(const void*) = nullptr;
    double (*m_speedFn)(const void*) = nullptr;
    uint32_t (*m_empireIdFn)(const void*) = nullptr;
    void (*m_atomLocationFn)(void* sretPoint, const void* self) = nullptr;
    void (*m_atomRotationFn)(void* sretPoint, const void* self) = nullptr;
    void (*m_listSubatomsFn)(const void* self, void* atomList) = nullptr;
    void (*m_sphereLocOfLLFn)(void* sretPoint, const void* world, const void* ll) = nullptr;
    void (*m_ringLocOfLLFn)(void* sretPoint, const void* world, const void* ll) = nullptr;
    QHash<quintptr, bool> m_isPersonClass; // by table of virtual functions; of the drawing thread alone
    DynamicCastFn m_dynamicCastFn = nullptr;
    const void* m_atomTypeInfo = nullptr;
    const void* m_personTypeInfo = nullptr;
    int (*m_orderFn)(const void*) = nullptr;
    // AuId has a user-defined ~AuId() destructor, so Itanium C++ ABI passes a hidden first sret pointer.
    void (*m_orderTargetFn)(uint32_t* sret, const void* self) = nullptr;
    const void* (*m_parentFn)(const void*) = nullptr;
    const void* (*m_lockGearFn)(const void*) = nullptr;
    void (*m_unlockGearFn)(const void*) = nullptr;
    quintptr m_npcVtbl = 0;
    quintptr m_worldGlobeVtbl = 0;
    quintptr m_worldRingVtbl = 0;
    quintptr m_worldGasVtbl = 0;
    quintptr m_bdVtbl = 0;
    quintptr m_scVtbl = 0;

    void* m_detourNpcEnv = nullptr;
    void* m_detourCreatureShadow = nullptr;
    void* m_detourCreatureLast = nullptr;

    mutable QMutex m_lock;
    std::atomic<uint32_t> m_walkerMode{OSM_WALKERS_OFF};
    QString m_walkerOwnerMod;
    bool m_hasTestActors = false;
    uint64_t m_lastContainerKey = 0;
    double m_lastRefreshSec = -1.0;
    QVector<ServerActorSnapshot> m_actors;
    VisibilityContext m_ctx;
    QHash<uint32_t, CueRecord> m_cues;
};

} // namespace game
