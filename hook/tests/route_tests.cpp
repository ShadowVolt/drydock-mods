// SPDX-License-Identifier: MIT
// Route, ScenePlace, RouteLog/RouteChange, to_parent, crew_capacity, Parts::beginDraw, Audio frame-tracking, and ELF symbol cache tests.
#include "check.h"
#include "core/binding.h"
#include "draw/actors.h"
#include "draw/npc_hud.h"
#include "draw/parts.h"
#include "game/audio.h"
#include "game/player_input.h"
#include "game/scene_place.h"
#include "game/ship.h"
#include "game/world_nav.h"
#include "mods/host.h"
#include "mods/loader.h"
#include "mods/route_log.h"
#include "os/elf_symbols.h"

#include <QDir>
#include <QHash>
#include <QReadWriteLock>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace ship {
bool readCrewCapacity(const void* ship, unsigned (*const crewBerths[4])(const void*), uint32_t* outCapacity);
bool readShipToParent(const void* ship, bool inSpacecraft, const game::AtomTypes& types,
                      const void* (*parentFn)(const void*), int atomIdOffset, int posLockOffset, int posMatrixOffset,
                      float outToParent[12], uint32_t* outParentAtom);
} // namespace ship

namespace {

bool nearD(double a, double b, double eps = 1e-5)
{
    return std::fabs(a - b) <= eps;
}

bool nearF(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

struct FakeAtom
{
    uintptr_t vtable = 0;
    uint32_t id = 0;
    const FakeAtom* parent = nullptr;
    QReadWriteLock posLock;
    double pose[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
};

const void* fakeParent(const void* atom)
{
    return atom ? static_cast<const FakeAtom*>(atom)->parent : nullptr;
}

void setTranslateCol(double m[16], double tx, double ty, double tz)
{
    std::memset(m, 0, 16 * sizeof(double));
    m[0] = m[5] = m[10] = m[15] = 1.0;
    m[12] = tx;
    m[13] = ty;
    m[14] = tz;
}

void setYaw90Col(double m[16], double tx, double ty, double tz)
{
    std::memset(m, 0, 16 * sizeof(double));
    // +90 deg about Z: col0=(0,1,0), col1=(-1,0,0), col2=(0,0,1)
    m[1] = 1.0;
    m[4] = -1.0;
    m[10] = 1.0;
    m[12] = tx;
    m[13] = ty;
    m[14] = tz;
    m[15] = 1.0;
}

const double kIdentity16[16] = {
    1, 0, 0, 0,
    0, 1, 0, 0,
    0, 0, 1, 0,
    0, 0, 0, 1,
};

struct FakeMatrixHash
{
    QHash<uint32_t, std::array<double, 16>> byId;
};

const double* fakeMatrixLookup(const void* matrices, const void* atomIdPtr)
{
    if (!matrices || !atomIdPtr)
        return kIdentity16;
    uint32_t id = 0;
    std::memcpy(&id, atomIdPtr, sizeof id);
    const auto* map = static_cast<const FakeMatrixHash*>(matrices);
    const auto it = map->byId.constFind(id);
    return it == map->byId.constEnd() ? kIdentity16 : it->data();
}

const double* fakeIdentityMatrix()
{
    return kIdentity16;
}

game::AtomTypes makeFakeTypes()
{
    game::AtomTypes t;
    t.parent = fakeParent;
    t.ship = 0x1001u;
    t.building = 0x1002u;
    t.worlds[0] = 0x2001u; // globe
    t.worlds[1] = 0x2002u; // ring section
    t.worlds[2] = 0x2003u; // gas giant
    t.posLock = int(offsetof(FakeAtom, posLock));
    t.posMatrix = int(offsetof(FakeAtom, pose));
    return t;
}

const Binding& noGameBinding()
{
    static const Binding b;
    return b;
}

QByteArray makeTestWav(int frames = 2205)
{
    const uint32_t sr = 22050u;
    const uint32_t dataBytes = uint32_t(frames) * 2u;
    const uint32_t riffSize = 36u + dataBytes;
    const uint32_t fmtLen = 16u;
    const uint16_t audioFmt = 1u;
    const uint16_t channels = 1u;
    const uint32_t byteRate = sr * 2u;
    const uint16_t blockAlign = 2u;
    const uint16_t bits = 16u;
    QByteArray out(int(44u + dataBytes), '\0');
    char* p = out.data();
    std::memcpy(p + 0, "RIFF", 4);
    std::memcpy(p + 4, &riffSize, 4);
    std::memcpy(p + 8, "WAVEfmt ", 8);
    std::memcpy(p + 16, &fmtLen, 4);
    std::memcpy(p + 20, &audioFmt, 2);
    std::memcpy(p + 22, &channels, 2);
    std::memcpy(p + 24, &sr, 4);
    std::memcpy(p + 28, &byteRate, 4);
    std::memcpy(p + 32, &blockAlign, 2);
    std::memcpy(p + 34, &bits, 2);
    std::memcpy(p + 36, "data", 4);
    std::memcpy(p + 40, &dataBytes, 4);
    return out;
}

struct FakeBerthShip
{
    unsigned captain = 0;
    unsigned officer = 0;
    unsigned crew = 0;
    unsigned troop = 0;
    unsigned cryo = 0;
};

unsigned getCaptain(const void* p) { return static_cast<const FakeBerthShip*>(p)->captain; }
unsigned getOfficer(const void* p) { return static_cast<const FakeBerthShip*>(p)->officer; }
unsigned getCrew(const void* p) { return static_cast<const FakeBerthShip*>(p)->crew; }
unsigned getTroop(const void* p) { return static_cast<const FakeBerthShip*>(p)->troop; }

// Synthetic mod harness for Loader ship-with-berths-and-no-marks & Parts::beginDraw tests.
struct BerthModCtx
{
    mods::Loader* loader = nullptr;
    OsmArchetype arch = 0;
    OsmMesh mesh = 0;
    int drawCalls = 0;
    uint32_t lastRoomCount = 0;
    uint32_t lastBerthCount = 0;
    uint32_t lastMarkCount = 0;
    bool submitCrew = true;
    bool emitMesh = true;
};

BerthModCtx* g_berthCtx = nullptr;
BerthModCtx* g_otherCtx = nullptr;

int noopStart() { return 1; }
void noopStop() {}
void noopOpen(OsmDisplay, const OsmDisplayInfo*) {}
void noopClose(OsmDisplay) {}
void noopDraw(OsmDisplay, double) {}
void noopEvent(OsmShip, const OsmEvent*) {}

void berthShipDraw(OsmShip ship, double)
{
    if (!g_berthCtx || !g_berthCtx->loader)
        return;
    ++g_berthCtx->drawCalls;
    game::WorldNav* nav = g_berthCtx->loader->worldNav();
    draw::Parts* parts = g_berthCtx->loader->parts();
    draw::Actors* actors = g_berthCtx->loader->actors();

    g_berthCtx->lastRoomCount = nav->shipWalkRooms(ship, nullptr, 0, 0);
    QVector<OsmWalkSpot> spots(int(nav->shipWalkSpots(ship, nullptr, 0, 0)));
    nav->shipWalkSpots(ship, spots.data(), sizeof(OsmWalkSpot), uint32_t(spots.size()));
    uint32_t berths = 0;
    for (const OsmWalkSpot& sp : qAsConst(spots))
        if (sp.spot_kind == OSM_SPOT_BERTH)
            ++berths;
    g_berthCtx->lastBerthCount = berths;
    g_berthCtx->lastMarkCount = parts->tagged(ship, QStringLiteral("#osm1-x-immersive-npcs"), nullptr, 0, 0);

    if (g_berthCtx->submitCrew && g_berthCtx->lastRoomCount > 0 && berths > 0) {
        QVector<OsmActorInstance> batch;
        for (uint32_t i = 0; i < berths; ++i) {
            OsmActorInstance inst = {};
            inst.actor_id = 100u + i;
            inst.archetype = g_berthCtx->arch;
            inst.xform[0] = inst.xform[5] = inst.xform[10] = 1.f;
            inst.xform[3] = float(i) * 4.f;
            batch.append(inst);
        }
        actors->submit(QStringLiteral("berth-npc"), OSM_FRAME_SHIP, ship, batch.constData(), sizeof(OsmActorInstance), uint32_t(batch.size()));
    } else {
        actors->submit(QStringLiteral("berth-npc"), OSM_FRAME_SHIP, ship, nullptr, 0, 0);
    }

    if (g_berthCtx->emitMesh && g_berthCtx->mesh) {
        const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        parts->drawMesh(QStringLiteral("berth-npc"), ship, g_berthCtx->mesh, id, 0xffffffffu, 0.f);
    }
}

void otherShipDraw(OsmShip ship, double)
{
    if (!g_otherCtx || !g_otherCtx->loader || !g_otherCtx->mesh)
        return;
    ++g_otherCtx->drawCalls;
    const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    g_otherCtx->loader->parts()->drawMesh(QStringLiteral("other-fx"), ship, g_otherCtx->mesh, id, 0xffffffffu, 0.f);
}

} // namespace

TEST(route_scene_place_and_player_input_set_place)
{
    const game::AtomTypes types = makeFakeTypes();

    FakeAtom solarSystem;
    solarSystem.vtable = 0x9999u;
    solarSystem.id = 10u;

    FakeAtom ring;
    ring.vtable = types.worlds[1];
    ring.id = 200u;
    ring.parent = &solarSystem;

    FakeAtom globe;
    globe.vtable = types.worlds[0];
    globe.id = 201u;
    globe.parent = &solarSystem;

    FakeAtom gas;
    gas.vtable = types.worlds[2];
    gas.id = 202u;
    gas.parent = &solarSystem;

    FakeAtom building;
    building.vtable = types.building;
    building.id = 300u;
    building.parent = &ring;

    FakeAtom landedShip;
    landedShip.vtable = types.ship;
    landedShip.id = 400u;
    landedShip.parent = &ring;

    FakeAtom spaceShip;
    spaceShip.vtable = types.ship;
    spaceShip.id = 401u;
    spaceShip.parent = &solarSystem;

    FakeAtom vehicle;
    vehicle.vtable = 0x7777u; // not a ship, building, or world
    vehicle.id = 500u;
    vehicle.parent = &ring;
    setYaw90Col(vehicle.pose, 100.0, 200.0, 10.0);

    // 1. Player standing directly on a ring section.
    FakeAtom player;
    player.vtable = 0x8888u;
    player.id = 900u;
    player.parent = &ring;
    setTranslateCol(player.pose, 12.0, 34.0, 56.0);
    {
        const game::ScenePlace p = game::placeOf(types, &player);
        CHECK(p.world == &ring);
        CHECK(p.frameKind == OSM_FRAME_WORLD);
        CHECK(p.frameAtom == &ring);
        CHECK(p.hasPose);
        CHECK(nearD(p.pose[12], 12.0) && nearD(p.pose[13], 34.0) && nearD(p.pose[14], 56.0));
    }

    // 2. Globe and gas giant are also recognized as worlds.
    player.parent = &globe;
    CHECK(game::placeOf(types, &player).world == &globe);
    player.parent = &gas;
    CHECK(game::placeOf(types, &player).world == &gas);

    // 3. Player inside a building on a ring section: frame is building, world is still found.
    player.parent = &building;
    setTranslateCol(player.pose, 3.0, 4.0, 5.0);
    {
        const game::ScenePlace p = game::placeOf(types, &player);
        CHECK(p.world == &ring);
        CHECK(p.frameKind == OSM_FRAME_BUILDING);
        CHECK(p.frameAtom == &building);
        CHECK(p.hasPose);
        CHECK(nearD(p.pose[12], 3.0) && nearD(p.pose[13], 4.0) && nearD(p.pose[14], 5.0));
    }

    // 4. Player aboard a landed ship on a ring section: frame is ship, world is still found.
    player.parent = &landedShip;
    {
        const game::ScenePlace p = game::placeOf(types, &player);
        CHECK(p.world == &ring);
        CHECK(p.frameKind == OSM_FRAME_SHIP);
        CHECK(p.frameAtom == &landedShip);
        CHECK(p.hasPose);
    }

    // 5. Player seated in a vehicle on a ring section: pose composes vehicle * player into world frame!
    player.parent = &vehicle;
    setTranslateCol(player.pose, 2.0, 5.0, 1.0);
    {
        const game::ScenePlace p = game::placeOf(types, &player);
        CHECK(p.world == &ring);
        CHECK(p.frameKind == OSM_FRAME_WORLD);
        CHECK(p.frameAtom == &ring);
        CHECK(p.hasPose);
        // Yaw +90 about Z maps (2, 5, 1) -> (-5, 2, 1), then + (100, 200, 10) = (95, 202, 11).
        CHECK(nearD(p.pose[12], 95.0) && nearD(p.pose[13], 202.0) && nearD(p.pose[14], 11.0));
    }

    // 6. Player aboard a ship in open space: frame is ship, world is null.
    player.parent = &spaceShip;
    setTranslateCol(player.pose, 7.0, 8.0, 9.0);
    {
        const game::ScenePlace p = game::placeOf(types, &player);
        CHECK(p.world == nullptr);
        CHECK(p.frameKind == OSM_FRAME_SHIP);
        CHECK(p.frameAtom == &spaceShip);
        CHECK(p.hasPose);
    }

    // 7. Player floating in open space: no frame, no world, no pose.
    player.parent = &solarSystem;
    {
        const game::ScenePlace p = game::placeOf(types, &player);
        CHECK(p.world == nullptr);
        CHECK(p.frameKind == 0u);
        CHECK(p.frameAtom == nullptr);
        CHECK(!p.hasPose);
    }

    // 8. Non-finite pose is rejected cleanly.
    player.parent = &ring;
    player.pose[12] = std::numeric_limits<double>::quiet_NaN();
    {
        const game::ScenePlace p = game::placeOf(types, &player);
        CHECK(p.world == &ring);
        CHECK(p.frameKind == OSM_FRAME_WORLD);
        CHECK(!p.hasPose);
    }

    // 9. PlayerInput::setPlace sets parent_kind, parent_handle (0 for world!), pos, eye (+up*5.2), look.
    game::PlayerInput input;
    double pose[16];
    setYaw90Col(pose, 10.0, 20.0, 30.0);
    input.setPlace(OSM_FRAME_WORLD, 0u, pose);
    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    CHECK(input.playerView(&pv) == 1u);
    CHECK(pv.parent_kind == OSM_FRAME_WORLD && pv.parent_handle == 0u);
    CHECK(nearF(pv.pos[0], 10.f) && nearF(pv.pos[1], 20.f) && nearF(pv.pos[2], 30.f));
    CHECK(nearF(pv.eye[0], 10.f) && nearF(pv.eye[1], 20.f) && nearF(pv.eye[2], 30.f + float(game::PlayerInput::kEyeHeightFt)));
    // Column 1 of +90 yaw is (-1, 0, 0).
    CHECK(nearF(pv.look[0], -1.f) && nearF(pv.look[1], 0.f) && nearF(pv.look[2], 0.f));

    // Clearing when in open space.
    input.setPlace(0u, 0u, nullptr);
    CHECK(input.playerView(&pv) == 0u);
}

TEST(route_solar_system_root_to_world_matrix_and_batch)
{
    // Mirrors the live route: DaAtom::RenderSc runs on the solar system, NOT on the world.
    // ScenePlace walks up from the player to the ring section; its matrix (not the solar system's)
    // is resolved from AuModelMatrixHash, actors are submitted to (OSM_FRAME_WORLD, 0), and an empty submit clears them.
    const game::AtomTypes types = makeFakeTypes();

    FakeAtom solarSystem;
    solarSystem.vtable = 0x9999u;
    solarSystem.id = 11u;

    FakeAtom ring;
    ring.vtable = types.worlds[1];
    ring.id = 222u;
    ring.parent = &solarSystem;

    FakeAtom building;
    building.vtable = types.building;
    building.id = 333u;
    building.parent = &ring;

    FakeAtom player;
    player.vtable = 0x8888u;
    player.id = 901u;
    player.parent = &ring;
    setTranslateCol(player.pose, 50.0, 60.0, 5.0);

    FakeMatrixHash matrices;
    std::array<double, 16> sysMat = {};
    setTranslateCol(sysMat.data(), 999999.0, 0.0, 0.0);
    matrices.byId.insert(solarSystem.id, sysMat);

    std::array<double, 16> ringMat = {};
    setTranslateCol(ringMat.data(), -50.0, -60.0, -5.0);
    matrices.byId.insert(ring.id, ringMat);

    std::array<double, 16> bdMat = {};
    setTranslateCol(bdMat.data(), -10.0, -20.0, -3.0);
    matrices.byId.insert(building.id, bdMat);

    // Solar system itself is NOT a world; placeOf starting from player finds ring.
    CHECK(!types.isWorld(&solarSystem));
    const game::ScenePlace place = game::placeOf(types, &player);
    CHECK(place.world == &ring && place.frameKind == OSM_FRAME_WORLD);

    draw::Actors actors;
    draw::NpcHud hud;
    actors.setMatrixHooksForTest(fakeMatrixLookup, fakeIdentityMatrix, int(offsetof(FakeAtom, id)));
    actors.setFrameContext(&matrices, &player);

    // World matrix resolves to ring's matrix, never the solar system's.
    double resolvedWorld[16] = {};
    CHECK(actors.resolveAtomModelMatrixForTest(place.world, resolvedWorld));
    CHECK(nearD(resolvedWorld[12], -50.0) && nearD(resolvedWorld[13], -60.0) && nearD(resolvedWorld[14], -5.0));

    // Host submits a world batch (handle 0) and a building batch (with setFrameAtom).
    mods::Manifest m;
    m.id = QStringLiteral("route-mod");
    m.uses = mods::UseActors | mods::UseUi;
    mods::Host::Needs needs;
    needs.actors = &actors;
    needs.npcHud = &hud;
    mods::Host host(m, std::move(needs));
    const OsmHost& api = *host.table();

    OsmArchetypeDesc ad = {};
    std::strcpy(ad.species_key, "human");
    const OsmArchetype arch = api.archetype_from_species(api.self, &ad);
    CHECK(arch != 0u);

    OsmActorInstance inst = {};
    inst.actor_id = 701u;
    inst.archetype = arch;
    inst.xform[0] = inst.xform[5] = inst.xform[10] = 1.f;
    inst.xform[3] = 52.f;
    inst.xform[7] = 61.f;
    inst.xform[11] = 5.f;
    CHECK(api.actors_submit(api.self, OSM_FRAME_WORLD, 0u, &inst, sizeof(inst), 1u) == 1u);
    CHECK(actors.queuedCount(OSM_FRAME_WORLD, 0u) == 1u);
    CHECK(host.submittedTo(OSM_FRAME_WORLD, 0u) == 1u);

    // Anchor and bubble exist in world frame "3:0".
    CHECK(hud.speechBubble(m.id, 701u, QStringLiteral("Hello city"), 5.f, 0u) != 0u);
    CHECK(hud.liveBubbles().size() == 1);

    // Empty submit (count 0) clears the mod's world batch AND drops its HUD anchors/bubbles!
    CHECK(api.actors_submit(api.self, OSM_FRAME_WORLD, 0u, nullptr, 0u, 0u) == 0u);
    CHECK(actors.queuedCount(OSM_FRAME_WORLD, 0u) == 0u);
    CHECK(host.submittedTo(OSM_FRAME_WORLD, 0u) == 0u);
    CHECK(hud.liveBubbles().isEmpty());

    // Building frame atom mapping & Host::forgetFrame.
    actors.setFrameAtom(OSM_FRAME_BUILDING, 7u, building.id);
    double resolvedBd[16] = {};
    CHECK(actors.resolveAtomModelMatrixForTest(&building, resolvedBd));
    CHECK(nearD(resolvedBd[12], -10.0) && nearD(resolvedBd[13], -20.0) && nearD(resolvedBd[14], -3.0));
    CHECK(api.actors_submit(api.self, OSM_FRAME_BUILDING, 7u, &inst, sizeof(inst), 1u) == 1u);
    CHECK(actors.queuedCount(OSM_FRAME_BUILDING, 7u) == 1u);
    host.forgetFrame(OSM_FRAME_BUILDING, 7u);
    CHECK(actors.queuedCount(OSM_FRAME_BUILDING, 7u) == 0u);
    CHECK(host.submittedTo(OSM_FRAME_BUILDING, 7u) == 0u);
}

TEST(route_log_change_and_line_formatting)
{
    // World lines
    {
        mods::RouteState w;
        w.place = 500u;
        w.what = QStringLiteral("ring section, 143 buildings, city found, 32000 residents");
        w.npcs = 61u;
        w.drawn = 12u;
        CHECK(mods::routeLine(w) == QStringLiteral("world found: ring section, 143 buildings, city found, 32000 residents, 61 NPCs, 12 drawn"));
        w.npcs = 0u;
        w.drawn = 0u;
        CHECK(mods::routeLine(w) == QStringLiteral("world found: ring section, 143 buildings, city found, 32000 residents; no NPCs: the mods sent none"));
        w.place = 0u;
        CHECK(mods::routeLine(w) == QStringLiteral("no longer on a world"));
    }

    // Ship lines (plural/singular and diagnostic reasons)
    {
        mods::RouteState s;
        s.isShip = true;
        s.place = 1u;
        s.what = QStringLiteral("Enterprise");
        CHECK(mods::routeLine(s) == QStringLiteral("aboard Enterprise: 0 rooms, 0 berths; no NPCs: no rooms read on this ship"));
        s.rooms = 3u;
        CHECK(mods::routeLine(s) == QStringLiteral("aboard Enterprise: 3 rooms, 0 berths; no NPCs: no berths on this ship"));
        s.berths = 4u;
        CHECK(mods::routeLine(s) == QStringLiteral("aboard Enterprise: 3 rooms, 4 berths; no NPCs: the mods sent none"));
        s.rooms = 1u;
        s.berths = 1u;
        s.npcs = 1u;
        s.drawn = 1u;
        CHECK(mods::routeLine(s) == QStringLiteral("aboard Enterprise: 1 room, 1 berth, 1 NPC, 1 drawn"));
        s.place = 0u;
        CHECK(mods::routeLine(s) == QStringLiteral("no longer aboard a ship"));
    }

    // RouteChange debounce and hadNpcs/wasDrawn latch.
    mods::RouteChange rc;
    mods::RouteState st;
    st.place = 42u;
    st.isShip = true;
    st.rooms = 2u;
    st.berths = 3u;
    st.npcs = 5u;
    st.drawn = 4u;
    CHECK(!rc.step(st, 10.0));
    CHECK(!rc.step(st, 12.5));
    CHECK(rc.step(st, 13.0));  // stands for 3.0s -> writes once
    CHECK(!rc.step(st, 20.0)); // unchanged -> silent

    // Looking away drops drawn to 0: latched on same place -> stays silent!
    st.drawn = 0u;
    CHECK(!rc.step(st, 25.0));
    CHECK(!rc.step(st, 30.0));

    // Moving to a different ship resets the latch and reports after 3.0s.
    st.place = 43u;
    st.npcs = 0u;
    st.drawn = 0u;
    CHECK(!rc.step(st, 31.0));
    CHECK(!rc.step(st, 33.9));
    CHECK(rc.step(st, 34.0));
}

TEST(route_ship_to_parent_and_crew_capacity)
{
    // 1. crew_capacity sums captain + officer + crew + troop berths and excludes cryo berths.
    FakeBerthShip fb;
    fb.captain = 1u;
    fb.officer = 2u;
    fb.crew = 6u;
    fb.troop = 4u;
    fb.cryo = 50u; // must NEVER be counted
    unsigned (*const allFour[4])(const void*) = {getCaptain, getOfficer, getCrew, getTroop};
    uint32_t cap = 0;
    CHECK(ship::readCrewCapacity(&fb, allFour, &cap));
    CHECK(cap == 13u);

    unsigned (*const none[4])(const void*) = {nullptr, nullptr, nullptr, nullptr};
    CHECK(!ship::readCrewCapacity(&fb, none, &cap));
    CHECK(cap == 0u);

    // 2. to_parent: world parent vs ship parent vs open space.
    const game::AtomTypes types = makeFakeTypes();

    FakeAtom solarSystem;
    solarSystem.vtable = 0x9999u;
    solarSystem.id = 1u;

    FakeAtom ring;
    ring.vtable = types.worlds[1];
    ring.id = 200u;
    ring.parent = &solarSystem;

    FakeAtom carrier;
    carrier.vtable = types.ship;
    carrier.id = 300u;
    carrier.parent = &solarSystem;

    FakeAtom shuttle;
    shuttle.vtable = types.ship;
    shuttle.id = 400u;
    setYaw90Col(shuttle.pose, 15.0, 25.0, 35.0);

    // 2a. Parent is a world (inSpacecraft == false): to_parent filled row-major 3x4, parentAtom == 0.
    shuttle.parent = &ring;
    float toParent[12] = {};
    uint32_t parentAtom = 99u;
    CHECK(ship::readShipToParent(&shuttle, false, types, fakeParent,
                                 int(offsetof(FakeAtom, id)), int(offsetof(FakeAtom, posLock)), int(offsetof(FakeAtom, pose)),
                                 toParent, &parentAtom));
    CHECK(parentAtom == 0u);
    // Row 0: (0, -1, 0, 15), Row 1: (1, 0, 0, 25), Row 2: (0, 0, 1, 35).
    CHECK(nearF(toParent[0], 0.f) && nearF(toParent[1], -1.f) && nearF(toParent[2], 0.f) && nearF(toParent[3], 15.f));
    CHECK(nearF(toParent[4], 1.f) && nearF(toParent[5], 0.f) && nearF(toParent[6], 0.f) && nearF(toParent[7], 25.f));
    CHECK(nearF(toParent[8], 0.f) && nearF(toParent[9], 0.f) && nearF(toParent[10], 1.f) && nearF(toParent[11], 35.f));

    // 2b. Parent is another ship (inSpacecraft == true): to_parent filled AND parentAtom == carrier.id.
    shuttle.parent = &carrier;
    std::memset(toParent, 0, sizeof(toParent));
    CHECK(ship::readShipToParent(&shuttle, true, types, fakeParent,
                                 int(offsetof(FakeAtom, id)), int(offsetof(FakeAtom, posLock)), int(offsetof(FakeAtom, pose)),
                                 toParent, &parentAtom));
    CHECK(parentAtom == carrier.id);
    CHECK(nearF(toParent[3], 15.f) && nearF(toParent[7], 25.f) && nearF(toParent[11], 35.f));

    // 2c. Open space (parent is solar system, inSpacecraft == false): returns false, to_parent stays all zero.
    shuttle.parent = &solarSystem;
    std::memset(toParent, 0, sizeof(toParent));
    parentAtom = 99u;
    CHECK(!ship::readShipToParent(&shuttle, false, types, fakeParent,
                                  int(offsetof(FakeAtom, id)), int(offsetof(FakeAtom, posLock)), int(offsetof(FakeAtom, pose)),
                                  toParent, &parentAtom));
    CHECK(parentAtom == 0u);
    for (float f : toParent)
        CHECK(f == 0.f);
}

TEST(route_ship_with_berths_no_marks_and_parts_begin_draw)
{
    QTemporaryDir tmp;
    mods::Loader loader(noGameBinding(), QDir(tmp.path()), [](const QString&) {});

    const OsmShip shipH = 1u;

    // Populate a ship with 2 rooms, 3 berths (captain/crew/troop -> OSM_SPOT_BERTH), and ZERO NPC marks.
    game::ShipWalkData walk;
    walk.isAboard = true;
    walk.empireId = 7u;
    OsmWalkRoom r1 = {};
    r1.room_id = 10u;
    std::strcpy(r1.name, "Bridge");
    OsmWalkRoom r2 = {};
    r2.room_id = 11u;
    std::strcpy(r2.name, "Berthing");
    walk.rooms = {r1, r2};
    walk.spots = {
        game::makeSpotForPart(1u, 46u, 11u, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, 101u), // Part_BerthCapt
        game::makeSpotForPart(2u, 47u, 11u, {4.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, 102u), // Part_BerthCrew
        game::makeSpotForPart(3u, 50u, 11u, {7.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, 103u), // Part_BerthTroop
    };
    loader.worldNav()->setPlayerContextForTest(7u, shipH, 0u);
    loader.worldNav()->setShipWalkForTest(shipH, walk);
    // Explicitly zero tagged parts (no NPC marks at all).
    loader.parts()->registerShipParts(shipH, {});

    // Create simple meshes for two mods so we verify Parts::beginDraw drops only the redrawing mod's draws.
    const float pos[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const uint32_t idx[3] = {0, 1, 2};
    OsmMeshDesc md = {};
    md.positions = pos;
    md.vertex_count = 3;
    md.indices = idx;
    md.index_count = 3;
    const OsmMesh meshA = loader.parts()->meshCreate(QStringLiteral("berth-npc"), &md);
    const OsmMesh meshB = loader.parts()->meshCreate(QStringLiteral("other-fx"), &md);
    CHECK(meshA != 0u && meshB != 0u);

    OsmArchetypeDesc ad = {};
    std::strcpy(ad.species_key, "human");
    const OsmArchetype arch = loader.actors()->archetypeFromSpecies(QStringLiteral("berth-npc"), &ad);
    CHECK(arch != 0u);

    BerthModCtx ctxA{&loader, arch, meshA, 0, 0, 0, 0, true, true};
    BerthModCtx ctxB{&loader, 0u, meshB, 0, 0, 0, 0, false, true};
    g_berthCtx = &ctxA;
    g_otherCtx = &ctxB;

    OsmMod callsA = {};
    callsA.size = sizeof(callsA);
    callsA.start = noopStart;
    callsA.stop = noopStop;
    callsA.display_open = noopOpen;
    callsA.display_close = noopClose;
    callsA.display_draw = noopDraw;
    callsA.event = noopEvent;
    callsA.ship_draw = berthShipDraw;

    mods::Manifest mA;
    mA.id = QStringLiteral("berth-npc");
    mA.uses = mods::UseActors | mods::UseWorld | mods::UseParts;
    loader.registerModForTest(mA, callsA);

    OsmMod callsB = callsA;
    callsB.ship_draw = otherShipDraw;
    mods::Manifest mB;
    mB.id = QStringLiteral("other-fx");
    mB.uses = mods::UseParts; // UseParts alone MUST still trigger ship_draw!
    loader.registerModForTest(mB, callsB);

    // First draw: ship has 2 rooms, 3 berths, 0 marks -> mod submits 3 crew actors and 1 mesh; other-fx submits 1 mesh.
    loader.shipDraw(shipH, 1.0, true, false);
    CHECK(ctxA.drawCalls == 1 && ctxB.drawCalls == 1);
    CHECK(ctxA.lastRoomCount == 2u && ctxA.lastBerthCount == 3u && ctxA.lastMarkCount == 0u);
    CHECK(loader.actors()->queuedCount(OSM_FRAME_SHIP, shipH) == 3u);
    CHECK(loader.parts()->hasQueuedDraws(shipH));

    // RouteLog::look counts OSM_SPOT_BERTH properly (regression test: must report "2 rooms, 3 berths", never "0 berths").
    mods::RouteLog rlog;
    CHECK(rlog.look(loader, 0u, shipH, 1.0).isEmpty());
    const QStringList lines = rlog.look(loader, 0u, shipH, 4.5);
    CHECK(lines.size() == 1);
    if (lines.size() == 1) {
        CHECK(lines[0].contains(QStringLiteral("2 rooms, 3 berths")));
        CHECK(!lines[0].contains(QStringLiteral("no berths")));
    }

    // Second draw with berth-npc emitting NO mesh: Parts::beginDraw drops berth-npc's old draw while keeping other-fx's!
    ctxA.emitMesh = false;
    loader.shipDraw(shipH, 2.0, true, false);
    CHECK(ctxA.drawCalls == 2 && ctxB.drawCalls == 2);
    const QVector<draw::QueuedMeshDraw> remaining = loader.parts()->takeDrawQueue(shipH);
    CHECK(remaining.size() == 1 && remaining[0].modId == QStringLiteral("other-fx"));

    // Stopping a mod drops its queued part draws and actor batches.
    ctxA.emitMesh = true;
    loader.shipDraw(shipH, 3.0, true, false);
    CHECK(loader.actors()->queuedCount(OSM_FRAME_SHIP, shipH) == 3u);
    loader.stopMod(QStringLiteral("berth-npc"));
    CHECK(loader.actors()->queuedCount(OSM_FRAME_SHIP, shipH) == 0u);
    const QVector<draw::QueuedMeshDraw> afterStop = loader.parts()->takeDrawQueue(shipH);
    CHECK(afterStop.size() == 1 && afterStop[0].modId == QStringLiteral("other-fx"));

    g_berthCtx = nullptr;
    g_otherCtx = nullptr;
    loader.stop();
}

TEST(route_audio_tracks_frame_matrix_and_distance_constants)
{
    CHECK(nearF(game::Audio::kRefDistanceFt, 10.f));
    CHECK(nearF(game::Audio::kMaxDistanceFt, 500.f));
    CHECK(nearF(game::Audio::kRolloffFactor, 1.f));

    game::Audio audio;
    const QByteArray wav = makeTestWav(4410);
    const OsmSound chatter = audio.loadBytes(QStringLiteral("npc"), QStringLiteral("npc"), QStringLiteral("c.wav"), wav, OSM_AUDIO_CHATTER);
    const OsmSound ambient = audio.loadBytes(QStringLiteral("npc"), QStringLiteral("npc"), QStringLiteral("a.wav"), wav, OSM_AUDIO_AMBIENT);
    const OsmSound sfx = audio.loadBytes(QStringLiteral("npc"), QStringLiteral("npc"), QStringLiteral("s.wav"), wav, OSM_AUDIO_SFX);
    CHECK(chatter && ambient && sfx);

    double mat1[16];
    setTranslateCol(mat1, 10.0, 0.0, 0.0);
    audio.setFrameMatrix(OSM_FRAME_WORLD, 0u, mat1);

    const float local[3] = {5.f, 0.f, 0.f};
    const uint32_t vChatter = audio.playIn(QStringLiteral("npc"), chatter, OSM_FRAME_WORLD, 0u, local, 1.f, 1.f, 0u);
    // Non-positional ambient bed (at == nullptr) stays at (0, 0, 0) regardless of frame movement.
    const uint32_t vBed = audio.playIn(QStringLiteral("npc"), ambient, OSM_FRAME_WORLD, 0u, nullptr, 0.5f, 1.f, 1u);
    CHECK(vChatter != 0u && vBed != 0u);

    float pos[3] = {};
    CHECK(audio.lastVoicePosition(vChatter, pos) && nearF(pos[0], 15.f) && nearF(pos[1], 0.f) && nearF(pos[2], 0.f));
    CHECK(audio.lastVoicePosition(vBed, pos) && nearF(pos[0], 0.f) && nearF(pos[1], 0.f) && nearF(pos[2], 0.f));

    // Player turns 90 deg and moves: setFrameMatrix updates positional voice to follow its frame, while non-positional bed stays at origin!
    double mat2[16];
    setYaw90Col(mat2, -20.0, 30.0, 0.0);
    audio.setFrameMatrix(OSM_FRAME_WORLD, 0u, mat2);
    // Yaw +90 on (5, 0, 0) -> (0, 5, 0), + (-20, 30, 0) = (-20, 35, 0).
    CHECK(audio.lastVoicePosition(vChatter, pos) && nearF(pos[0], -20.f) && nearF(pos[1], 35.f) && nearF(pos[2], 0.f));
    CHECK(audio.lastVoicePosition(vBed, pos) && nearF(pos[0], 0.f) && nearF(pos[1], 0.f) && nearF(pos[2], 0.f));

    // Ship-frame Audio::play also tracks its ship's frame matrix when ship != 0.
    double shipMat1[16];
    setTranslateCol(shipMat1, 100.0, 0.0, 0.0);
    audio.setFrameMatrix(OSM_FRAME_SHIP, 5u, shipMat1);
    const uint32_t vSfx = audio.play(QStringLiteral("npc"), sfx, 5u, local, 1.f, 1.f, 0u);
    CHECK(vSfx != 0u && audio.lastVoicePosition(vSfx, pos) && nearF(pos[0], 105.f));
    double shipMat2[16];
    setTranslateCol(shipMat2, 200.0, 0.0, 0.0);
    audio.setFrameMatrix(OSM_FRAME_SHIP, 5u, shipMat2);
    CHECK(audio.lastVoicePosition(vSfx, pos) && nearF(pos[0], 205.f));
}

TEST(live_fix4_building_draw_throttle_and_occ_query_target)
{
    // 1. GL_ANY_SAMPLES_PASSED selected on GL >= 3.3, GL_SAMPLES_PASSED on GL 3.2.
    CHECK(draw::Actors::occlusionQueryTargetForGlVersion(3, 2) == 0x8914u);
    CHECK(draw::Actors::occlusionQueryTargetForGlVersion(3, 3) == 0x8C2Fu);
    CHECK(draw::Actors::occlusionQueryTargetForGlVersion(4, 6) == 0x8C2Fu);

    // 2. Loader::buildingDraw throttles off-building calls to 4 Hz (0.25s), runs every frame when aboard,
    //    and buildingDrawn on a zero-display building keeps the throttle intact.
    static int bdDrawCalls = 0;
    bdDrawCalls = 0;
    QTemporaryDir tmp;
    mods::Loader loader(noGameBinding(), QDir(tmp.path()), [](const QString&) {});

    OsmMod calls = {};
    calls.size = sizeof(calls);
    calls.start = noopStart;
    calls.stop = noopStop;
    calls.display_open = noopOpen;
    calls.display_close = noopClose;
    calls.display_draw = noopDraw;
    calls.event = noopEvent;
    calls.building_draw = [](OsmBuilding, double) { ++bdDrawCalls; };

    mods::Manifest mf;
    mf.id = QStringLiteral("bd-pace-mod");
    mf.uses = mods::UseActors | mods::UseWorld;
    loader.registerModForTest(mf, calls);

    uint8_t fakeBd = 0;
    const OsmBuilding h = loader.buildings()->handleFor(&fakeBd);
    CHECK(h != 0u);
    loader.buildings()->setAboardForTest(h, false);

    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    // Calls through buildingDrawn with empty packedParts (no displays) must still honor 4 Hz off-building pacing!
    loader.buildingDrawn(&fakeBd, nullptr, id, {}, 1.000, 10u);
    loader.buildingDrawn(&fakeBd, nullptr, id, {}, 1.016, 10u);
    loader.buildingDrawn(&fakeBd, nullptr, id, {}, 1.100, 10u);
    loader.buildingDrawn(&fakeBd, nullptr, id, {}, 1.240, 10u);
    CHECK(bdDrawCalls == 1);
    loader.buildingDrawn(&fakeBd, nullptr, id, {}, 1.250, 10u);
    CHECK(bdDrawCalls == 2);

    // Entering the building removes the throttle: every frame dispatches immediately.
    loader.buildings()->setAboardForTest(h, true);
    loader.buildingDraw(h, 1.260);
    loader.buildingDraw(h, 1.276);
    loader.buildingDraw(h, 1.292);
    CHECK(bdDrawCalls == 5);

    loader.stop();
}

#if defined(__linux__)
TEST(route_linux_elf_symbol_cache)
{
    elf::clearCache();
    CHECK(elf::cacheLoadCountForTest() == 0u);

    const QString self = QStringLiteral("/proc/self/exe");
    elf::SymbolInfo info = {};
    // Lookup a known symbol in this test binary (`main`), plus a missing symbol, repeated many times.
    CHECK(elf::findSymbolInfo(self, "main", &info));
    CHECK(info.addr != 0u);
    CHECK(elf::cacheLoadCountForTest() == 1u);

    for (int i = 0; i < 50; ++i) {
        elf::SymbolInfo again = {};
        CHECK(elf::findSymbolInfo(self, "main", &again));
        CHECK(again.addr == info.addr && again.size == info.size);
        elf::SymbolInfo missing = {};
        CHECK(!elf::findSymbolInfo(self, "_ZN12DefinitelyNotAValidSymbolName99Ev", &missing));
    }
    // Build-ID read also hits the exact same cache entry without re-parsing the binary.
    QString buildId;
    (void)elf::readBuildId(self, &buildId);
    CHECK(elf::cacheLoadCountForTest() == 1u);
}
#endif
