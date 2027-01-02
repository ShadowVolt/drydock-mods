// SPDX-License-Identifier: MIT
#include "server_actors.h"

#include "calls.h"
#include "core/binding.h"
#include "names.h"
#include "os/os.h"
#include "world_nav.h"

#include <QList>
#include <QMutexLocker>
#include <QReadLocker>
#include <QReadWriteLock>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#ifdef __linux__
#include <dlfcn.h>
#endif

namespace game {

namespace {

constexpr uint32_t kNpcRoleWorker = 5u;      // AuDef::ROLE_Worker
constexpr uint32_t kOrderGoToTarget = 8u;    // AuDef::ORDER_GoToTarget

std::atomic<ServerActors*> g_suppressionOwner{nullptr};

using NpcRenderEnvFn = void (*)(void*, const void*, void*, void*, const void*, void*, int, void*, void*, void*, void*, void*, void*);
using CreatureShadowFn = void (*)(void*, void*, void*, const void*, void*);
using CreatureLastFn = void (*)(void*, const void*, void*, void*, const void*, void*, void*, void*, void*, void*, void*);

std::atomic<NpcRenderEnvFn> g_origNpcRenderEnv{nullptr};
std::atomic<CreatureShadowFn> g_origCreatureShadow{nullptr};
std::atomic<CreatureLastFn> g_origCreatureLast{nullptr};

void hookNpcRenderEnv(void* npc, const void* proj, void* ari, void* rmod, const void* sceneAtom, void* renderLast, int pass,
                      void* s1, void* s2, void* s3, void* s4, void* s5, void* s6)
{
    ServerActors* active = g_suppressionOwner.load(std::memory_order_acquire);
    if (active && active->walkerMode() != OSM_WALKERS_OFF && active->isAmbientWalkerSuppressed(npc))
        return;
    if (const NpcRenderEnvFn orig = g_origNpcRenderEnv.load(std::memory_order_acquire))
        orig(npc, proj, ari, rmod, sceneAtom, renderLast, pass, s1, s2, s3, s4, s5, s6);
}

void hookCreatureShadow(void* creature, void* ari, void* rmod, const void* sceneAtom, void* passData)
{
    ServerActors* active = g_suppressionOwner.load(std::memory_order_acquire);
    if (active && active->walkerMode() != OSM_WALKERS_OFF && active->isAmbientWalkerSuppressed(creature))
        return;
    if (const CreatureShadowFn orig = g_origCreatureShadow.load(std::memory_order_acquire))
        orig(creature, ari, rmod, sceneAtom, passData);
}

void hookCreatureLast(void* creature, const void* proj, void* ari, void* rmod, const void* sceneAtom,
                      void* s1, void* s2, void* s3, void* s4, void* s5, void* s6)
{
    ServerActors* active = g_suppressionOwner.load(std::memory_order_acquire);
    if (active && active->walkerMode() != OSM_WALKERS_OFF && active->isAmbientWalkerSuppressed(creature))
        return;
    if (const CreatureLastFn orig = g_origCreatureLast.load(std::memory_order_acquire))
        orig(creature, proj, ari, rmod, sceneAtom, s1, s2, s3, s4, s5, s6);
}

bool isQtListNonEmpty(const void* qlistPtr)
{
    // Fail closed (report "has gear") on null/corrupt list headers so unknown NPCs are never suppressed.
    if (!qlistPtr)
        return true;
    const char* d = ship::readAt<const char*>(qlistPtr, 0);
    if (!d)
        return true;
    const int begin = ship::readAt<int>(d, 8);
    const int end = ship::readAt<int>(d, 12);
    if (begin < 0 || end < begin || (end - begin) >= 4096)
        return true;
    return end > begin;
}

bool probeNpcVptrGuarded(const void* npc, quintptr expectedVtbl)
{
    if (!npc || !expectedVtbl)
        return false;
    struct ProbeCtx
    {
        const void* npc;
        quintptr expected;
        bool matched;
    } ctx{npc, expectedVtbl, false};
    QString fault;
    const bool ok = os::runGuarded([](void* raw) {
        auto* c = static_cast<ProbeCtx*>(raw);
        c->matched = (*reinterpret_cast<const quintptr*>(c->npc) == c->expected);
    }, &ctx, &fault);
    return ok && ctx.matched;
}

struct QStringSretActor
{
    alignas(QString) uint8_t storage[sizeof(QString)] = {};
    QString take()
    {
        const QString* s = reinterpret_cast<const QString*>(storage);
        QString copy(*s);
        s->~QString();
        return copy;
    }
    QString* ptr() { return reinterpret_cast<QString*>(storage); }
};

} // namespace

bool isClientSideAmbientWalker(const ServerActorSnapshot& snap)
{
    if (snap.isPlayer || snap.inBuilding || snap.inShip)
        return false;
    if (snap.npcRole != kNpcRoleWorker)
        return false;
    if (snap.orderType != kOrderGoToTarget || snap.parentId == 0 || snap.orderTarget != snap.parentId)
        return false;
    if (snap.hasGear)
        return false;
    if (!snap.alive || snap.dying || !(snap.maxHp > 0.f) || snap.hp < snap.maxHp)
        return false;
    if (snap.stationId != 0 || snap.companionId != 0 || snap.assignedShip != 0)
        return false;
    if (snap.indestructible || snap.speaking || snap.inCombat)
        return false;
    return true;
}

ServerActors::~ServerActors()
{
    removeSuppressionDetours();
}

void ServerActors::bind(const Binding& game)
{
    removeSuppressionDetours();
    m_game = &game;
    m_npcRoleFn = reinterpret_cast<int (*)(const void*)>(game.fn(names::kNpcRole));
    m_curHpFn = reinterpret_cast<short int (*)(const void*)>(game.fn(names::kCreatureCurrentHitPoints));
    m_maxHpFn = reinterpret_cast<short int (*)(const void*)>(game.fn(names::kCreatureMaxHitPoints));
    m_isDeadFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kCreatureIsBodyDead));
    m_isDyingFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kCreatureIsBodyDying));
    m_speciesNameFn = reinterpret_cast<void (*)(QString*, const void*)>(game.fn(names::kCreatureSpeciesName));
    m_isAlertFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kSentientIsAlert));
    m_spokeRecentlyFn = reinterpret_cast<bool (*)(const void*, int)>(game.fn(names::kSentientSpokeRecently));
    m_isInvisibleOffLineFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kPersonIsInvisibleOffLine));
    m_isCrouchedFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kCreatureIsCrouched));
    m_isProneFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kCreatureIsProne));
    m_isSwimmingFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kCreatureIsSwimming));
    m_isFlyingFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kCreatureIsFlying));
    m_isInBerthFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kCreatureIsInBerth));
    m_isClimbingLadderFn = reinterpret_cast<bool (*)(const void*)>(game.fn(names::kCreatureIsClimbingLadder));
    m_speedFn = reinterpret_cast<double (*)(const void*)>(game.fn(names::kSpeed));
    m_empireIdFn = reinterpret_cast<uint32_t (*)(const void*)>(game.fn(names::kEmpireId));
    m_atomLocationFn = reinterpret_cast<void (*)(void*, const void*)>(game.fn(names::kAtomLocation));
    m_atomRotationFn = reinterpret_cast<void (*)(void*, const void*)>(game.fn(names::kAtomRotation));
    m_listSubatomsFn = reinterpret_cast<void (*)(const void*, void*)>(game.fn(names::kListSubatoms));
    m_sphereLocOfLLFn = reinterpret_cast<LocOfLLFn>(game.fn(names::kSphereLocOfLL));
    m_ringLocOfLLFn = reinterpret_cast<LocOfLLFn>(game.fn(names::kRingLocOfLL));
#ifdef __linux__
    m_dynamicCastFn = reinterpret_cast<DynamicCastFn>(dlsym(RTLD_DEFAULT, "__dynamic_cast"));
#else
    m_dynamicCastFn = reinterpret_cast<DynamicCastFn>(game.fn(names::kDynamicCast));
#endif
    m_atomTypeInfo = reinterpret_cast<const void*>(game.fn(names::kAtomType));
    m_personTypeInfo = reinterpret_cast<const void*>(game.fn(names::kPersonType));
    m_orderFn = reinterpret_cast<int (*)(const void*)>(game.fn(names::kSentientOrder));
    m_orderTargetFn = reinterpret_cast<void (*)(uint32_t*, const void*)>(game.fn(names::kSentientOrderTarget));
    m_parentFn = reinterpret_cast<const void* (*)(const void*)>(game.fn(names::kAtomParent));
    m_lockGearFn = reinterpret_cast<const void* (*)(const void*)>(game.fn(names::kCitizenLockGearForRead));
    m_unlockGearFn = reinterpret_cast<void (*)(const void*)>(game.fn(names::kCitizenUnlockGear));
    m_npcVtbl = game.table(names::kNpcTable);
    m_worldGlobeVtbl = game.table(names::kWorldGlobeTable);
    m_worldRingVtbl = game.table(names::kWorldRingSectionTable);
    m_worldGasVtbl = game.table(names::kWorldGasGiantTable);
    m_bdVtbl = game.table(names::kBdTable);
    m_scVtbl = game.table(game::kScTable);
}

QVector<OsmServerActor> ServerActors::filterServerActors(const QVector<ServerActorSnapshot>& all, const VisibilityContext& ctx)
{
    QVector<OsmServerActor> out;
    out.reserve(std::min<int>(all.size(), int(kMaxActors)));
    for (const ServerActorSnapshot& s : all) {
        if (uint32_t(out.size()) >= kMaxActors)
            break;
        const bool sameEmpire = (ctx.playerEmpireId != 0 && s.empireId == ctx.playerEmpireId);
        // Hide cloaked/stealthed players and enemies unconditionally unless self or same empire.
        if ((s.cloaked || s.stealthed) && !s.isSelf && !sameEmpire)
            continue;
        // Exclude occupants of non-aboard foreign ships and buildings (parentHandle == 0 outdoors never matches 0).
        if (s.parentKind == OSM_FRAME_SHIP && (ctx.aboardShip == 0 || s.parentHandle != ctx.aboardShip) && !sameEmpire && !s.openAccessParent)
            continue;
        if (s.parentKind == OSM_FRAME_BUILDING && (ctx.insideBuilding == 0 || s.parentHandle != ctx.insideBuilding) && !sameEmpire && !s.openAccessParent)
            continue;
        // Cap out-of-frustum proximity strictly to [0, kOutOfFrustumRadiusFt] (reject NaN/Inf/negative).
        if (!s.inFrustum && !(std::isfinite(s.distanceFt) && s.distanceFt >= 0.f && s.distanceFt <= kOutOfFrustumRadiusFt))
            continue;

        OsmServerActor a = {};
        a.atom_id = s.atomId;
        a.parent_kind = s.parentKind;
        a.parent_handle = s.parentHandle;
        a.pos[0] = std::isfinite(s.pos[0]) ? s.pos[0] : 0.f;
        a.pos[1] = std::isfinite(s.pos[1]) ? s.pos[1] : 0.f;
        a.pos[2] = std::isfinite(s.pos[2]) ? s.pos[2] : 0.f;
        a.yaw = std::isfinite(s.yaw) ? s.yaw : 0.f;
        a.speed = std::isfinite(s.speed) ? s.speed : 0.f;
        a.npc_role = s.npcRole;
        a.station_id = s.stationId;
        a.posture = s.posture;
        ship::putText(a.species_key, s.speciesKey);
        a.chroma = s.chroma;
        if (s.isPlayer)
            a.flags |= OSM_SA_IS_PLAYER;
        if (s.alive && !s.dying)
            a.flags |= OSM_SA_IS_ALIVE;
        if (s.inCombat)
            a.flags |= OSM_SA_IN_COMBAT;
        if (s.speaking)
            a.flags |= OSM_SA_SPEAKING;
        if (s.hasGear)
            a.flags |= OSM_SA_HAS_GEAR;
        if (isClientSideAmbientWalker(s))
            a.flags |= OSM_SA_AMBIENT_WALKER;
        out.append(a);
    }
    return out;
}

bool ServerActors::isPointInClipFrustum(const double* vpColMajor, const float pos[3])
{
    if (!vpColMajor || !pos)
        return false;
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]))
        return false;
    const double x = double(pos[0]);
    const double y = double(pos[1]);
    const double z = double(pos[2]);
    const double cx = vpColMajor[0] * x + vpColMajor[4] * y + vpColMajor[8] * z + vpColMajor[12];
    const double cy = vpColMajor[1] * x + vpColMajor[5] * y + vpColMajor[9] * z + vpColMajor[13];
    const double cz = vpColMajor[2] * x + vpColMajor[6] * y + vpColMajor[10] * z + vpColMajor[14];
    const double cw = vpColMajor[3] * x + vpColMajor[7] * y + vpColMajor[11] * z + vpColMajor[15];
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz) || !std::isfinite(cw) || cw <= 0.0)
        return false;
    return std::fabs(cx) <= cw && std::fabs(cy) <= cw && std::fabs(cz) <= cw;
}

float ServerActors::yawAbout(const WorldShape& shape, const double place[3], const double forward[3])
{
    double north[3], east[3], up[3];
    shape.compass(place, north, east, up);
    double toEast = 0.0, toNorth = 0.0;
    for (int i = 0; i < 3; ++i) {
        toEast += forward[i] * east[i];
        toNorth += forward[i] * north[i];
    }
    const double yaw = std::atan2(-toEast, toNorth);
    return std::isfinite(yaw) ? float(yaw) : 0.f;
}

uint32_t ServerActors::queryOrderTargetId(void (*orderTargetFn)(uint32_t* sret, const void* self), const void* npc)
{
    if (!orderTargetFn || !npc)
        return 0u;
    uint32_t targetId = 0u;
    orderTargetFn(&targetId, npc);
    return targetId;
}

bool ServerActors::installSuppressionDetours(const Binding& game)
{
    if (!m_game)
        bind(game);
    ServerActors* expected = nullptr;
    if (!g_suppressionOwner.compare_exchange_strong(expected, this, std::memory_order_acq_rel) && expected != this)
        return false;
    bool anyInstalled = false;

    const auto install = [](const Binding& b, const char* sym, void* replacement, void** slot, auto* origAtomic) -> bool {
        if (*slot)
            return true;
        void* target = reinterpret_cast<void*>(b.fn(sym));
        if (!target)
            return false;
        void* tramp = nullptr;
        if (os::detourInstall(target, replacement, &tramp) && tramp) {
            using Fn = decltype(origAtomic->load());
            origAtomic->store(reinterpret_cast<Fn>(tramp), std::memory_order_release);
            *slot = target;
            return true;
        }
        return false;
    };

    anyInstalled |= install(game, names::kNpcRenderEnvObj, reinterpret_cast<void*>(&hookNpcRenderEnv), &m_detourNpcEnv, &g_origNpcRenderEnv);
    anyInstalled |= install(game, names::kCreatureRenderSunShadowDepth, reinterpret_cast<void*>(&hookCreatureShadow), &m_detourCreatureShadow, &g_origCreatureShadow);
    anyInstalled |= install(game, names::kCreatureRenderLast, reinterpret_cast<void*>(&hookCreatureLast), &m_detourCreatureLast, &g_origCreatureLast);
    if (!anyInstalled) {
        ServerActors* selfExpected = this;
        g_suppressionOwner.compare_exchange_strong(selfExpected, nullptr, std::memory_order_acq_rel);
    }
    return anyInstalled;
}

void ServerActors::removeSuppressionDetours()
{
    ServerActors* expected = this;
    g_suppressionOwner.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    // Keep atomic g_orig* trampolines intact while any in-flight hook thread may still be returning through them.
    if (m_detourNpcEnv) {
        os::detourRemove(m_detourNpcEnv);
        m_detourNpcEnv = nullptr;
    }
    if (m_detourCreatureShadow) {
        os::detourRemove(m_detourCreatureShadow);
        m_detourCreatureShadow = nullptr;
    }
    if (m_detourCreatureLast) {
        os::detourRemove(m_detourCreatureLast);
        m_detourCreatureLast = nullptr;
    }
}

uint32_t ServerActors::list(OsmServerActor* out, uint32_t stride, uint32_t most) const
{
    QVector<ServerActorSnapshot> copyActors;
    VisibilityContext copyCtx;
    {
        QMutexLocker locker(&m_lock);
        copyActors = m_actors;
        copyCtx = m_ctx;
    }
    const QVector<OsmServerActor> filtered = filterServerActors(copyActors, copyCtx);
    const uint32_t total = uint32_t(filtered.size());
    if (out && stride > 0) {
        const uint32_t n = std::min(total, most);
        const size_t bytes = std::min<size_t>(stride, sizeof(OsmServerActor));
        for (uint32_t i = 0; i < n; ++i)
            std::memcpy(reinterpret_cast<char*>(out) + size_t(i) * stride, &filtered[int(i)], bytes);
    }
    return total;
}

uint32_t ServerActors::cue(const QString& modId, uint32_t atomId, const OsmActorCue* c)
{
    if (modId.isEmpty() || !atomId || !c)
        return 0;
    QMutexLocker locker(&m_lock);
    CueRecord rec;
    rec.modId = modId;
    rec.cue = *c;
    m_cues.insert(atomId, rec);
    return 1;
}

uint32_t ServerActors::setWalkerMode(const QString& modId, uint32_t mode)
{
    if (mode > OSM_WALKERS_HIDE)
        return 0;
    QMutexLocker locker(&m_lock);
    m_walkerMode.store(mode, std::memory_order_release);
    m_walkerOwnerMod = (mode == OSM_WALKERS_OFF) ? QString() : modId;
    return 1;
}

uint32_t ServerActors::walkerMode() const
{
    return m_walkerMode.load(std::memory_order_acquire);
}

bool ServerActors::readNpcSnapshot(const void* npc, ServerActorSnapshot* out) const
{
    if (!npc || !out || !m_game || !m_game->build())
        return false;
    // Validate exact DaNpc vptr inside runGuarded BEFORE touching any QReadLocker (keeps RAII intact).
    if (!probeNpcVptrGuarded(npc, m_npcVtbl))
        return false;

    const Offsets& at = m_game->at();
    ServerActorSnapshot s;

    s.atomId = at.atomId ? ship::readAt<uint32_t>(npc, at.atomId) : 0u;
    s.parentId = at.atomParentId ? ship::readAt<uint32_t>(npc, at.atomParentId) : 0u;
    if (m_parentFn) {
        const void* parent = m_parentFn(npc);
        if (!parent) {
            s.inBuilding = true; // conservative: never suppress without confirmed outdoor parent
        } else {
            const quintptr vptr = *reinterpret_cast<const quintptr*>(parent);
            const bool isWorld = (m_worldGlobeVtbl && vptr == m_worldGlobeVtbl) ||
                                 (m_worldRingVtbl && vptr == m_worldRingVtbl) ||
                                 (m_worldGasVtbl && vptr == m_worldGasVtbl);
            if (m_bdVtbl && vptr == m_bdVtbl)
                s.inBuilding = true;
            else if (m_scVtbl && vptr == m_scVtbl)
                s.inShip = true;
            else if (!isWorld)
                s.inBuilding = true;
            if (!s.parentId && at.atomId)
                s.parentId = ship::readAt<uint32_t>(parent, at.atomId);
        }
    } else {
        s.inBuilding = true;
    }

    if (m_npcRoleFn)
        s.npcRole = uint32_t(std::max(0, m_npcRoleFn(npc)));
    else if (at.npcRole)
        s.npcRole = uint32_t(ship::readAt<quint8>(npc, at.npcRole));
    else
        return false;

    if (m_orderFn && m_orderTargetFn) {
        s.orderType = uint32_t(std::max(0, m_orderFn(npc)));
        s.orderTarget = queryOrderTargetId(m_orderTargetFn, npc);
    } else {
        return false;
    }

    if (at.npcIndestructible)
        s.indestructible = ship::readAt<quint8>(npc, at.npcIndestructible) != 0;
    if (at.creatureStationLock && at.creatureStationId) {
        auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(npc) + at.creatureStationLock));
        QReadLocker locker(lock);
        s.stationId = uint32_t(ship::readAt<quint16>(npc, at.creatureStationId));
    }
    if (at.npcLock && at.npcCompanion) {
        auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(npc) + at.npcLock));
        QReadLocker locker(lock);
        s.companionId = ship::readAt<uint32_t>(npc, at.npcCompanion);
    }
    if (at.citizenAssignedShip)
        s.assignedShip = ship::readAt<uint32_t>(npc, at.citizenAssignedShip);

    if (m_lockGearFn && m_unlockGearFn) {
        struct GearUnlockGuard
        {
            void (*unlock)(const void*) = nullptr;
            const void* ptr = nullptr;
            ~GearUnlockGuard()
            {
                if (unlock && ptr)
                    unlock(ptr);
            }
        } guard{m_unlockGearFn, npc};
        const void* gear = m_lockGearFn(npc);
        s.hasGear = isQtListNonEmpty(gear);
    } else if (at.citizenGearLock && at.citizenGear) {
        auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(npc) + at.citizenGearLock));
        QReadLocker locker(lock);
        s.hasGear = isQtListNonEmpty(static_cast<const char*>(npc) + at.citizenGear);
    } else {
        s.hasGear = true; // conservative when gear offset unavailable
    }

    s.alive = m_isDeadFn ? !m_isDeadFn(npc) : false;
    s.dying = m_isDyingFn ? m_isDyingFn(npc) : true;
    if (m_curHpFn)
        s.hp = float(m_curHpFn(npc));
    // Live DaCreature::MaxHitPoints(), speaking-state, and combat-state getters (fail closed if any symbol is absent).
    s.maxHp = m_maxHpFn ? float(m_maxHpFn(npc)) : 0.f;
    s.speaking = m_spokeRecentlyFn ? m_spokeRecentlyFn(npc, 5) : true;
    s.inCombat = m_isAlertFn ? m_isAlertFn(npc) : true;
    *out = s;
    return true;
}

void ServerActors::refreshLive(const void* containerAtom, uint32_t parentKind, uint32_t parentHandle,
                               const void* sceneAtom, const VisibilityContext& ctx, double nowSec,
                               const double* vpColMajor, const float* eyeLocal)
{
    if (!containerAtom || !m_game || !m_game->build() || !m_listSubatomsFn)
        return;
    const uint64_t ckey = (uint64_t(parentKind) << 32) | uint64_t(parentHandle);
    {
        QMutexLocker locker(&m_lock);
        if (m_hasTestActors)
            return;
        if (ckey == m_lastContainerKey && m_lastRefreshSec >= 0.0 && nowSec >= m_lastRefreshSec && (nowSec - m_lastRefreshSec) < 0.1)
            return;
    }

    // Never hold m_lock across OpenShores calls. The view holds its scene lock while it draws: nothing it shows is deleted meanwhile.
    const Offsets& at = m_game->at();
    const uint32_t parentAtomId = at.atomId ? ship::readAt<uint32_t>(containerAtom, at.atomId) : 0u;

    auto readActorPos = [&](const void* actor, float outPos[3]) -> bool {
        if (!actor || !outPos)
            return false;
        if (at.atomPosLock && at.atomPosMatrix) {
            auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(actor) + at.atomPosLock));
            double c16[16] = {};
            {
                QReadLocker locker(lock);
                std::memcpy(c16, static_cast<const char*>(actor) + at.atomPosMatrix, sizeof(c16));
            }
            if (std::isfinite(c16[12]) && std::isfinite(c16[13]) && std::isfinite(c16[14])) {
                outPos[0] = float(c16[12]);
                outPos[1] = float(c16[13]);
                outPos[2] = float(c16[14]);
                return true;
            }
        } else if (m_atomLocationFn) {
            ship::Point loc = {};
            m_atomLocationFn(&loc, actor);
            if (std::isfinite(loc.x) && std::isfinite(loc.y) && std::isfinite(loc.z)) {
                outPos[0] = float(loc.x);
                outPos[1] = float(loc.y);
                outPos[2] = float(loc.z);
                return true;
            }
        }
        return false;
    };

    WorldShape shape; // flat in a ship and in a building
    if (parentKind == OSM_FRAME_WORLD) {
        const quintptr table = *static_cast<const quintptr*>(containerAtom);
        shape = worldShapeOf(containerAtom, table == m_worldGlobeVtbl ? 1u : table == m_worldRingVtbl ? 2u : table == m_worldGasVtbl ? 3u : 0u,
                             m_sphereLocOfLLFn, m_ringLocOfLLFn);
    }

    float refPos[3] = {};
    bool hasRefPos = false;
    if (eyeLocal && std::isfinite(eyeLocal[0]) && std::isfinite(eyeLocal[1]) && std::isfinite(eyeLocal[2])) {
        std::memcpy(refPos, eyeLocal, sizeof(refPos));
        hasRefPos = true;
    } else if (sceneAtom && at.atomParentId && parentAtomId != 0u &&
               ship::readAt<uint32_t>(sceneAtom, at.atomParentId) == parentAtomId) {
        hasRefPos = readActorPos(sceneAtom, refPos);
    }

    QList<void*> children;
    m_listSubatomsFn(containerAtom, &children);

    QVector<ServerActorSnapshot> collected;
    collected.reserve(std::min<int>(children.size(), int(kMaxActors)));

    auto fillCommonActorFields = [&](const void* actor, ServerActorSnapshot* s) {
        if (m_empireIdFn)
            s->empireId = m_empireIdFn(actor);
        if (m_speedFn) {
            const double spd = m_speedFn(actor);
            if (std::isfinite(spd))
                s->speed = float(spd);
        }
        if (m_speciesNameFn) {
            QStringSretActor buf;
            m_speciesNameFn(buf.ptr(), actor);
            s->speciesKey = buf.take();
        }
        uint32_t posture = 0u;
        if (m_isCrouchedFn && m_isCrouchedFn(actor)) posture |= 1u;
        if (m_isProneFn && m_isProneFn(actor)) posture |= 2u;
        if (m_isSwimmingFn && m_isSwimmingFn(actor)) posture |= 4u;
        if (m_isFlyingFn && m_isFlyingFn(actor)) posture |= 8u;
        if (m_isInBerthFn && m_isInBerthFn(actor)) posture |= 16u;
        if (m_isClimbingLadderFn && m_isClimbingLadderFn(actor)) posture |= 32u;
        s->posture = posture;
        if (at.atomPosLock && at.atomPosMatrix) {
            auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(actor) + at.atomPosLock));
            double c16[16] = {};
            {
                QReadLocker locker(lock);
                std::memcpy(c16, static_cast<const char*>(actor) + at.atomPosMatrix, sizeof(c16));
            }
            if (std::isfinite(c16[12]) && std::isfinite(c16[13]) && std::isfinite(c16[14])) {
                s->pos[0] = float(c16[12]);
                s->pos[1] = float(c16[13]);
                s->pos[2] = float(c16[14]);
            }
            s->yaw = yawAbout(shape, c16 + 12, c16 + 4);
        } else if (m_atomLocationFn) {
            ship::Point loc = {};
            m_atomLocationFn(&loc, actor);
            if (std::isfinite(loc.x) && std::isfinite(loc.y) && std::isfinite(loc.z)) {
                s->pos[0] = float(loc.x);
                s->pos[1] = float(loc.y);
                s->pos[2] = float(loc.z);
            }
            if (m_atomRotationFn) {
                ship::Point rot = {};
                m_atomRotationFn(&rot, actor);
                if (std::isfinite(rot.z))
                    s->yaw = float(rot.z);
            }
        }
        if (hasRefPos) {
            const float dx = s->pos[0] - refPos[0];
            const float dy = s->pos[1] - refPos[1];
            const float dz = s->pos[2] - refPos[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            s->distanceFt = std::isfinite(dist) ? dist : std::numeric_limits<float>::infinity();
        } else {
            s->distanceFt = std::numeric_limits<float>::infinity();
        }
    };

    for (void* child : qAsConst(children)) {
        if (uint32_t(collected.size()) >= kMaxActors)
            break;
        if (!child)
            continue;
        const quintptr table = *static_cast<const quintptr*>(child);
        const bool isNpc = m_npcVtbl && table == m_npcVtbl;
        // A city has hundreds of buildings and people of a few classes: each class is asked once whether it is a person.
        const auto known = m_isPersonClass.constFind(table);
        bool isPerson = known != m_isPersonClass.constEnd() && known.value();
        if (!isNpc && known == m_isPersonClass.constEnd() && m_dynamicCastFn && m_atomTypeInfo && m_personTypeInfo) {
            struct CastCtx
            {
                DynamicCastFn fn;
                const void* obj;
                const void* srcTi;
                const void* dstTi;
                const void* out;
            } cctx{m_dynamicCastFn, child, m_atomTypeInfo, m_personTypeInfo, nullptr};
            QString fault;
            if (os::runGuarded([](void* raw) {
                    auto* c = static_cast<CastCtx*>(raw);
                    c->out = c->fn(c->obj, c->srcTi, c->dstTi, -1);
                }, &cctx, &fault)) {
                isPerson = (cctx.out != nullptr);
            }
            m_isPersonClass.insert(table, isPerson);
        }
        if (!isNpc && !isPerson)
            continue;

        ServerActorSnapshot s;
        if (isNpc && readNpcSnapshot(child, &s)) {
            fillCommonActorFields(child, &s);
            s.parentKind = parentKind;
            s.parentHandle = parentHandle;
            if (!s.parentId)
                s.parentId = parentAtomId;
            s.inBuilding = (parentKind == OSM_FRAME_BUILDING);
            s.inShip = (parentKind == OSM_FRAME_SHIP);
            s.isPlayer = false;
            s.isSelf = false;
            s.inFrustum = isPointInClipFrustum(vpColMajor, s.pos);
            collected.append(std::move(s));
        } else if (isPerson) {
            s.atomId = at.atomId ? ship::readAt<uint32_t>(child, at.atomId) : 0u;
            s.parentKind = parentKind;
            s.parentHandle = parentHandle;
            s.parentId = parentAtomId;
            s.inBuilding = (parentKind == OSM_FRAME_BUILDING);
            s.inShip = (parentKind == OSM_FRAME_SHIP);
            s.isPlayer = true;
            s.isSelf = (child == sceneAtom);
            s.stealthed = m_isInvisibleOffLineFn ? m_isInvisibleOffLineFn(child) : true;
            s.alive = m_isDeadFn ? !m_isDeadFn(child) : false;
            s.dying = m_isDyingFn ? m_isDyingFn(child) : true;
            s.hp = m_curHpFn ? float(m_curHpFn(child)) : 0.f;
            s.maxHp = m_maxHpFn ? float(m_maxHpFn(child)) : 0.f;
            s.inCombat = m_isAlertFn ? m_isAlertFn(child) : false;
            s.speaking = m_spokeRecentlyFn ? m_spokeRecentlyFn(child, 5) : false;
            fillCommonActorFields(child, &s);
            s.inFrustum = isPointInClipFrustum(vpColMajor, s.pos);
            collected.append(std::move(s));
        }
    }

    QMutexLocker locker(&m_lock);
    if (m_hasTestActors)
        return;
    m_actors = std::move(collected);
    m_ctx = ctx;
    m_lastContainerKey = ckey;
    m_lastRefreshSec = nowSec;
}

bool ServerActors::isAmbientWalkerSuppressed(const void* npc) const
{
    if (m_walkerMode.load(std::memory_order_acquire) == OSM_WALKERS_OFF || !npc)
        return false;
    ServerActorSnapshot snap;
    if (!readNpcSnapshot(npc, &snap))
        return false;
    return isClientSideAmbientWalker(snap);
}

void ServerActors::setActorsForTest(const QVector<ServerActorSnapshot>& actors, const VisibilityContext& ctx)
{
    QMutexLocker locker(&m_lock);
    m_actors = actors;
    m_ctx = ctx;
    m_hasTestActors = true;
}

bool ServerActors::takeCue(uint32_t atomId, OsmActorCue* out) const
{
    QMutexLocker locker(&m_lock);
    const auto it = m_cues.constFind(atomId);
    if (it == m_cues.constEnd())
        return false;
    if (out)
        *out = it.value().cue;
    return true;
}

void ServerActors::stopMod(const QString& modId)
{
    QMutexLocker locker(&m_lock);
    if (!modId.isEmpty() && m_walkerOwnerMod == modId) {
        m_walkerMode.store(OSM_WALKERS_OFF, std::memory_order_release);
        m_walkerOwnerMod.clear();
    }
    for (auto it = m_cues.begin(); it != m_cues.end();) {
        if (it.value().modId == modId)
            it = m_cues.erase(it);
        else
            ++it;
    }
}

} // namespace game
