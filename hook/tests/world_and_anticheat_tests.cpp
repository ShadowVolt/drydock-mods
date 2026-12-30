// SPDX-License-Identifier: MIT
// Unit tests for API 1.3 world/nav queries, ship/design metadata, building isolation,
// anti-cheat visibility gating, ambient-walker suppression predicate, and 3D spatial audio.
#include "check.h"
#include "core/binding.h"
#include "game/audio.h"
#include "game/building.h"
#include "game/design.h"
#include "game/server_actors.h"
#include "game/ship.h"
#include "game/world_nav.h"

#include <QByteArray>
#include <QDataStream>
#include <QImage>
#include <QIODevice>
#include <QSet>
#include <QString>
#include <QVector>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace {

bool nearF(float a, float b, float eps = 1e-3f)
{
    return std::fabs(a - b) <= eps;
}

QByteArray makeTestWav(uint32_t sampleRate = 22050, uint32_t frames = 22050)
{
    const uint32_t dataBytes = frames * 2u;
    const uint32_t riffSize = 36u + dataBytes;
    QByteArray out;
    out.resize(int(44u + dataBytes));
    std::memset(out.data(), 0, size_t(out.size()));
    char* p = out.data();
    std::memcpy(p + 0, "RIFF", 4);
    std::memcpy(p + 4, &riffSize, 4);
    std::memcpy(p + 8, "WAVEfmt ", 8);
    const uint32_t fmtLen = 16u;
    const uint16_t audioFmt = 1u;
    const uint16_t channels = 1u;
    const uint32_t byteRate = sampleRate * 2u;
    const uint16_t blockAlign = 2u;
    const uint16_t bits = 16u;
    std::memcpy(p + 16, &fmtLen, 4);
    std::memcpy(p + 20, &audioFmt, 2);
    std::memcpy(p + 22, &channels, 2);
    std::memcpy(p + 24, &sampleRate, 4);
    std::memcpy(p + 28, &byteRate, 4);
    std::memcpy(p + 32, &blockAlign, 2);
    std::memcpy(p + 34, &bits, 2);
    std::memcpy(p + 36, "data", 4);
    std::memcpy(p + 40, &dataBytes, 4);
    return out;
}

game::ServerActorSnapshot baseAmbientWorker()
{
    game::ServerActorSnapshot s;
    s.atomId = 5001;
    s.parentKind = OSM_FRAME_WORLD;
    s.parentHandle = 1;
    s.parentId = 77;
    s.pos[0] = 10.f;
    s.pos[1] = 20.f;
    s.pos[2] = 0.f;
    s.npcRole = 5;        // ROLE_Worker
    s.orderType = 8;      // ORDER_GoToTarget
    s.orderTarget = 77;   // parentId
    s.hasGear = false;
    s.hp = 100.f;
    s.maxHp = 100.f;
    s.alive = true;
    s.dying = false;
    s.inBuilding = false;
    s.inShip = false;
    s.stationId = 0;
    s.companionId = 0;
    s.assignedShip = 0;
    s.indestructible = false;
    s.speaking = false;
    s.inCombat = false;
    s.isPlayer = false;
    s.inFrustum = true;
    s.distanceFt = 15.f;
    return s;
}

void makeYaw90Matrix(double m[16], double tx = 0.0, double ty = 0.0, double tz = 0.0)
{
    // Column-major +90 deg CCW around +Z: (x, y, z) -> (-y + tx, x + ty, z + tz).
    std::memset(m, 0, 16 * sizeof(double));
    m[0] = 0.0;
    m[1] = 1.0;
    m[4] = -1.0;
    m[5] = 0.0;
    m[10] = 1.0;
    m[12] = tx;
    m[13] = ty;
    m[14] = tz;
    m[15] = 1.0;
}

void makeTranslateMatrix(double m[16], double tx, double ty, double tz)
{
    std::memset(m, 0, 16 * sizeof(double));
    m[0] = 1.0;
    m[5] = 1.0;
    m[10] = 1.0;
    m[12] = tx;
    m[13] = ty;
    m[14] = tz;
    m[15] = 1.0;
}

} // namespace

TEST(t4_ship_state_abi_and_landed_docked_where_rules)
{
    CHECK(sizeof(OsmShipState) == 600);
    CHECK(offsetof(OsmShipState, structure) == 20);
    CHECK(offsetof(OsmShipState, ship_structure) == 520);

    // Bay-docked in deep space: IsOnGround()==true, speed==0, !InAtmosphere, InSpacecraft==true.
    CHECK(!ship::isShipLanded(true, 0.0, false, true));
    CHECK(!ship::isShipLanded(true, 0.0, true, true));
    CHECK(ship::isShipLanded(true, 0.0, true, false));
    CHECK(!ship::isShipLanded(true, 5.0, true, false));
    CHECK(!ship::isShipLanded(false, 0.0, true, false));

    ship::ShipFlagInputs stationIn;
    stationIn.shipStructure = 4; // SC_Station
    stationIn.hasBar = true;
    stationIn.hasPantry = true;
    stationIn.hasGravLs = true;
    const uint32_t stFlags = ship::resolveShipFlags(stationIn);
    CHECK((stFlags & OSM_SHIP_IS_STATION) != 0);
    CHECK((stFlags & OSM_SHIP_HAS_BAR) != 0);
    CHECK((stFlags & OSM_SHIP_HAS_PANTRY) != 0);
    CHECK((stFlags & OSM_SHIP_HAS_GRAV_LS) != 0);
    CHECK((stFlags & OSM_SHIP_DOCKED_IN_BAY) == 0);

    ship::ShipFlagInputs dockedIn;
    dockedIn.shipStructure = 2; // SC_Spaceship
    dockedIn.onGround = true;
    dockedIn.inSpacecraft = true;
    dockedIn.directlyAboard = true;
    dockedIn.isPrivate = true;
    const uint32_t dkFlags = ship::resolveShipFlags(dockedIn);
    CHECK((dkFlags & OSM_SHIP_DOCKED_IN_BAY) != 0);
    CHECK((dkFlags & OSM_SHIP_DIRECTLY_ABOARD) != 0);
    CHECK((dkFlags & OSM_SHIP_IS_PRIVATE) != 0);
    CHECK((dkFlags & OSM_SHIP_IS_STATION) == 0);

    // Ships::where() prefers innermost OSM_SHIP_DIRECTLY_ABOARD child over ancestor station.
    Binding game;
    ship::Ships ships(game);

    ship::ShipCopy stationCopy;
    stationCopy.aboard = true;
    stationCopy.state.size = sizeof(OsmShipState);
    stationCopy.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    stationCopy.state.on = OSM_LIFE_SUPPORT;
    stationCopy.state.ship_structure = 4;
    stationCopy.state.ship_flags = OSM_SHIP_IS_STATION;
    ships.setSnapshotForTest(1, stationCopy);

    ship::ShipCopy shuttleCopy;
    shuttleCopy.aboard = true;
    shuttleCopy.state.size = sizeof(OsmShipState);
    shuttleCopy.state.has = OSM_HAS_ON | OSM_HAS_CREW_META;
    shuttleCopy.state.on = ship::isShipLanded(true, 0.0, false, true) ? uint32_t(OSM_LANDED) : 0u;
    shuttleCopy.state.ship_structure = 2;
    shuttleCopy.state.ship_flags = dkFlags;
    shuttleCopy.state.parent_ship = 1;
    ships.setSnapshotForTest(2, shuttleCopy);

    OsmWhere where = {};
    CHECK(ships.where(&where));
    CHECK(where.aboard == 2);
    CHECK(where.at == OSM_AT_SPACE); // NOT OSM_AT_PLANET for bay-docked ship in space
}

TEST(t4_design_room_part_type_and_runtime_hidden)
{
    CHECK(!ship::isRoomPartType(2));  // Part_DoorJig
    CHECK(!ship::isRoomPartType(3));  // Part_WindowJig
    CHECK(ship::isRoomPartType(5));   // Part_Room
    CHECK(ship::isRoomPartType(72));  // Part_RoomVoid
    CHECK(!ship::isRoomPartType(1));  // Part_Mesh
    CHECK(!ship::isRoomPartType(83)); // Part_CitizenPost

    QSet<QString> hiddenPrefixes;
    hiddenPrefixes.insert(QStringLiteral("#osm1-x-demo-zone"));
    CHECK(ship::isRuntimeHiddenPart(1, QStringLiteral("Bridge #osm1-x-sys-shields"), true, hiddenPrefixes));
    CHECK(!ship::isRuntimeHiddenPart(1, QStringLiteral("Bridge #osm1-x-sys-shields"), false, hiddenPrefixes));
    CHECK(ship::isRuntimeHiddenPart(1, QStringLiteral("Lounge #osm1-x-demo-zone-private"), false, hiddenPrefixes));
    CHECK(!ship::isRuntimeHiddenPart(1, QStringLiteral("Chair #osm1-x-demo-seat"), false, hiddenPrefixes));
}

TEST(t4_ambient_walker_truth_table_and_mode_owner_revert)
{
    const game::ServerActorSnapshot ok = baseAmbientWorker();
    CHECK(game::isClientSideAmbientWalker(ok));

    { auto s = ok; s.npcRole = 0; CHECK(!game::isClientSideAmbientWalker(s)); } // ROLE_Citizen
    { auto s = ok; s.npcRole = 8; CHECK(!game::isClientSideAmbientWalker(s)); } // ROLE_Troop
    { auto s = ok; s.npcRole = 7; CHECK(!game::isClientSideAmbientWalker(s)); } // ROLE_Crew
    { auto s = ok; s.inBuilding = true; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.inShip = true; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.orderType = 0; CHECK(!game::isClientSideAmbientWalker(s)); } // ORDER_Stay
    { auto s = ok; s.orderTarget = 999; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.hasGear = true; CHECK(!game::isClientSideAmbientWalker(s)); } // armed courier
    { auto s = ok; s.alive = false; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.dying = true; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.hp = 80.f; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.speaking = true; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.stationId = 12; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.companionId = 44; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.assignedShip = 3; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.inCombat = true; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.isPlayer = true; CHECK(!game::isClientSideAmbientWalker(s)); }
    { auto s = ok; s.indestructible = true; CHECK(!game::isClientSideAmbientWalker(s)); }

    // Walker mode ownership & automatic revert on stopMod(ownerMod).
    game::ServerActors sa;
    CHECK(sa.walkerMode() == OSM_WALKERS_OFF);
    CHECK(sa.setWalkerMode(QStringLiteral("mod-alpha"), 99) == 0);
    CHECK(sa.setWalkerMode(QStringLiteral("mod-alpha"), OSM_WALKERS_TAKEOVER) == 1);
    CHECK(sa.walkerMode() == OSM_WALKERS_TAKEOVER);

    // Stopping an unrelated mod does not revert walker mode.
    sa.stopMod(QStringLiteral("mod-beta"));
    CHECK(sa.walkerMode() == OSM_WALKERS_TAKEOVER);

    // Stopping the owning mod reverts cleanly to OSM_WALKERS_OFF.
    sa.stopMod(QStringLiteral("mod-alpha"));
    CHECK(sa.walkerMode() == OSM_WALKERS_OFF);

    // Unverified maxHp (0.f) and unbound readNpcSnapshot both fail closed so live Option 3 suppression
    // never hides wounded, speaking, or fighting NPCs.
    {
        auto unverified = ok;
        unverified.maxHp = 0.f;
        CHECK(!game::isClientSideAmbientWalker(unverified));
        game::ServerActorSnapshot liveSnap;
        const uintptr_t dummyObj = 0;
        CHECK(!sa.readNpcSnapshot(&dummyObj, &liveSnap));
        CHECK(!sa.isAmbientWalkerSuppressed(&dummyObj));
    }

    // Re-enable in HIDE mode, queue cue, stop owner -> resets both.
    CHECK(sa.setWalkerMode(QStringLiteral("mod-alpha"), OSM_WALKERS_HIDE) == 1);
    OsmActorCue cue = {};
    std::strcpy(cue.bubble_text, "Hello");
    cue.bubble_duration_s = 2.f;
    CHECK(sa.cue(QStringLiteral("mod-alpha"), 5001, &cue) == 1);
    sa.stopMod(QStringLiteral("mod-alpha"));
    CHECK(sa.walkerMode() == OSM_WALKERS_OFF);
    CHECK(!sa.takeCue(5001, &cue));

    // Verify AuId hidden-sret ABI callbacks receive non-null sret as arg 1 and never dereference sentinel `self`.
    {
        static const uint8_t kSentinel = 0xAB;
        const auto fakeOrderTarget = [](uint32_t* sret, const void* self) {
            CHECK(sret != nullptr);
            CHECK(self == &kSentinel);
            if (sret)
                *sret = 4242u;
        };
        const auto fakeEnclosure = [](uint32_t* sret, const void* self, const void* loc) {
            CHECK(sret != nullptr);
            CHECK(self == &kSentinel);
            CHECK(loc != nullptr);
            const auto* xyz = static_cast<const double*>(loc);
            if (sret)
                *sret = (xyz[0] == 1.0 && xyz[1] == 2.0 && xyz[2] == 3.0) ? 9001u : 0u;
        };
        CHECK(game::ServerActors::queryOrderTargetId(fakeOrderTarget, &kSentinel) == 4242u);
        const double pos[3] = {1.0, 2.0, 3.0};
        CHECK(game::WorldNav::queryEnclosureId(fakeEnclosure, &kSentinel, pos) == 9001u);
        CHECK(game::ServerActors::queryOrderTargetId(nullptr, &kSentinel) == 0u);
        CHECK(game::WorldNav::queryEnclosureId(nullptr, &kSentinel, pos) == 0u);
    }
}

TEST(t4_anticheat_server_actor_visibility_filter)
{
    game::VisibilityContext ctx;
    ctx.playerEmpireId = 10;
    ctx.aboardShip = 1;
    ctx.insideBuilding = 0;

    QVector<game::ServerActorSnapshot> raw;

    // 1. Visible ambient worker in frustum.
    auto visible = baseAmbientWorker();
    visible.atomId = 101;
    visible.empireId = 10;
    visible.inFrustum = true;
    visible.distanceFt = 120.f;
    raw.append(visible);

    // 2. Cloaked enemy player -> MUST be withheld.
    auto cloakedEnemy = baseAmbientWorker();
    cloakedEnemy.atomId = 102;
    cloakedEnemy.isPlayer = true;
    cloakedEnemy.empireId = 20;
    cloakedEnemy.cloaked = true;
    cloakedEnemy.inFrustum = true;
    cloakedEnemy.distanceFt = 10.f;
    raw.append(cloakedEnemy);

    // 3. Stealthed enemy -> MUST be withheld.
    auto stealthEnemy = baseAmbientWorker();
    stealthEnemy.atomId = 103;
    stealthEnemy.empireId = 20;
    stealthEnemy.stealthed = true;
    stealthEnemy.inFrustum = true;
    stealthEnemy.distanceFt = 8.f;
    raw.append(stealthEnemy);

    // 4. Non-aboard foreign ship occupant -> MUST be withheld.
    auto foreignShipOcc = baseAmbientWorker();
    foreignShipOcc.atomId = 104;
    foreignShipOcc.parentKind = OSM_FRAME_SHIP;
    foreignShipOcc.parentHandle = 9;
    foreignShipOcc.inShip = true;
    foreignShipOcc.empireId = 20;
    foreignShipOcc.inFrustum = true;
    foreignShipOcc.distanceFt = 12.f;
    raw.append(foreignShipOcc);

    // 5. Behind-camera 24 ft -> MUST be included (<= 25 ft corridor avoidance).
    auto behindNear = baseAmbientWorker();
    behindNear.atomId = 105;
    behindNear.inFrustum = false;
    behindNear.distanceFt = 24.f;
    raw.append(behindNear);

    // 6. Behind-camera 26 ft -> MUST be withheld (> 25 ft).
    auto behindFar = baseAmbientWorker();
    behindFar.atomId = 106;
    behindFar.inFrustum = false;
    behindFar.distanceFt = 26.f;
    raw.append(behindFar);

    // 7. Aboard ship occupant (own aboard handle 1) -> included.
    auto aboardOcc = baseAmbientWorker();
    aboardOcc.atomId = 107;
    aboardOcc.parentKind = OSM_FRAME_SHIP;
    aboardOcc.parentHandle = 1;
    aboardOcc.inShip = true;
    aboardOcc.inFrustum = true;
    raw.append(aboardOcc);

    // 8. Out-of-frustum with NaN / +Inf distance -> MUST be withheld.
    auto nanDist = baseAmbientWorker();
    nanDist.atomId = 108;
    nanDist.inFrustum = false;
    nanDist.distanceFt = std::numeric_limits<float>::quiet_NaN();
    raw.append(nanDist);

    auto infDist = baseAmbientWorker();
    infDist.atomId = 109;
    infDist.inFrustum = false;
    infDist.distanceFt = std::numeric_limits<float>::infinity();
    raw.append(infDist);

    const QVector<OsmServerActor> filtered = game::ServerActors::filterServerActors(raw, ctx);
    QSet<uint32_t> ids;
    for (const OsmServerActor& a : filtered)
        ids.insert(a.atom_id);

    CHECK(ids.contains(101));
    CHECK(!ids.contains(102));
    CHECK(!ids.contains(103));
    CHECK(!ids.contains(104));
    CHECK(ids.contains(105));
    CHECK(!ids.contains(106));
    CHECK(ids.contains(107));
    CHECK(!ids.contains(108));
    CHECK(!ids.contains(109));
    CHECK(filtered.size() == 3);

    // Outdoors (aboardShip == 0, insideBuilding == 0): parentHandle == 0 foreign ship/building MUST be withheld.
    game::VisibilityContext outdoorCtx;
    outdoorCtx.playerEmpireId = 10;
    outdoorCtx.aboardShip = 0;
    outdoorCtx.insideBuilding = 0;
    auto zeroHandleShip = baseAmbientWorker();
    zeroHandleShip.atomId = 110;
    zeroHandleShip.parentKind = OSM_FRAME_SHIP;
    zeroHandleShip.parentHandle = 0;
    zeroHandleShip.empireId = 20;
    auto zeroHandleBd = baseAmbientWorker();
    zeroHandleBd.atomId = 111;
    zeroHandleBd.parentKind = OSM_FRAME_BUILDING;
    zeroHandleBd.parentHandle = 0;
    zeroHandleBd.empireId = 20;
    const QVector<OsmServerActor> outdoorFiltered = game::ServerActors::filterServerActors({zeroHandleShip, zeroHandleBd}, outdoorCtx);
    CHECK(outdoorFiltered.isEmpty());

    // Verify ServerActors::list respects the exact same filter.
    game::ServerActors sa;
    sa.setActorsForTest(raw, ctx);
    OsmServerActor out[8] = {};
    const uint32_t count = sa.list(out, sizeof(OsmServerActor), 8);
    CHECK(count == 3);
}

TEST(t4_world_nav_anticheat_oldplan_city_buildings_roads_fences_and_surface)
{
    game::WorldNav nav;
    game::Buildings buildings;
    nav.setBuildings(&buildings);

    // Non-aboard hostile ship walk & roster MUST return 0; aboard/own-empire returns data.
    game::ShipWalkData hostShip;
    OsmWalkRoom r0 = {};
    r0.room_id = 1;
    r0.gravity_type = 1;
    r0.gravity_up[0] = 0.f;
    r0.gravity_up[1] = 0.7071f;
    r0.gravity_up[2] = 0.7071f;
    std::strcpy(r0.name, "Bridge");
    hostShip.rooms.append(r0);
    OsmWalkEdge e0 = {};
    e0.edge_id = 1;
    e0.lift_id = 7;
    e0.stop_index = 2;
    std::strcpy(e0.stop_name, "Deck 2");
    e0.gravity_up[0] = 1.f;
    e0.gravity_up[1] = 0.f;
    e0.gravity_up[2] = 0.f;
    hostShip.edges.append(e0);
    hostShip.spots.append(game::makeSpotForPart(1, 83, 1, {1.f, 2.f, 3.f}, {0.f, 1.f, 0.f})); // Part_CitizenPost
    hostShip.spots.append(game::makeSpotForPart(2, 85, 1, {4.f, 5.f, 6.f}, {1.f, 0.f, 0.f})); // Part_SpacecraftParkingSpot
    hostShip.spots.append(game::makeSpotForPart(3, 42, 1, {7.f, 8.f, 9.f}, {0.f, -1.f, 0.f})); // Part_TroopPost
    hostShip.spots.append(game::makeSpotForPart(4, 84, 1, {2.f, 3.f, 4.f}, {0.f, 1.f, 0.f})); // Part_LivestockPost
    hostShip.spots.append(game::makeSpotForPart(5, 86, 1, {5.f, 6.f, 7.f}, {0.f, 1.f, 0.f})); // Part_StationDesigner
    OsmRosterEntry ros = {};
    ros.berth_id = 11;
    ros.occ_id = 200;
    std::strcpy(ros.occ_name, "Capt. Vance");
    hostShip.roster.append(ros);
    hostShip.empireId = 99;
    hostShip.isOpenAccess = false;
    hostShip.isAboard = false;

    nav.setPlayerContextForTest(10, 0, 0);
    nav.setShipWalkForTest(42, hostShip);

    OsmWalkRoom rOut[4] = {};
    OsmWalkEdge eOut[4] = {};
    OsmWalkSpot sOut[8] = {};
    OsmRosterEntry roOut[4] = {};
    CHECK(nav.shipWalkRooms(42, rOut, sizeof(OsmWalkRoom), 4) == 0);
    CHECK(nav.shipWalkEdges(42, eOut, sizeof(OsmWalkEdge), 4) == 0);
    CHECK(nav.shipWalkSpots(42, sOut, sizeof(OsmWalkSpot), 8) == 0);
    CHECK(nav.shipRoster(42, roOut, sizeof(OsmRosterEntry), 4) == 0);

    // Grant aboard access -> all data visible with exact gravity_up and post kinds.
    hostShip.isAboard = true;
    nav.setShipWalkForTest(42, hostShip);
    CHECK(nav.shipWalkRooms(42, rOut, sizeof(OsmWalkRoom), 4) == 1);
    CHECK(nearF(rOut[0].gravity_up[1], 0.7071f) && nearF(rOut[0].gravity_up[2], 0.7071f));
    CHECK(nav.shipWalkEdges(42, eOut, sizeof(OsmWalkEdge), 4) == 1);
    CHECK(nearF(eOut[0].gravity_up[0], 1.f) && eOut[0].stop_index == 2);
    CHECK(nav.shipWalkSpots(42, sOut, sizeof(OsmWalkSpot), 8) == 5);
    CHECK(sOut[0].spot_kind == 83 && sOut[1].spot_kind == 85 && sOut[2].spot_kind == 42 && sOut[3].spot_kind == 84 && sOut[4].spot_kind == 86);
    CHECK(nav.shipRoster(42, roOut, sizeof(OsmRosterEntry), 4) == 1);

    // Compact AuScOldPlan synthetic rooms (0xF000 + i) & walkable cell graph.
    game::OldPlanInput oldIn;
    oldIn.rooms.append({QStringLiteral("Old Bridge"), 0, true, 1, {0.f, 0.f, 0.f}, {16.f, 16.f, 10.f}});
    oldIn.rooms.append({QStringLiteral("Old Corridor"), 0, false, 1, {16.f, 0.f, 0.f}, {32.f, 8.f, 10.f}});
    oldIn.edges.append({0, 1, {16.f, 4.f, 0.f}, {18.f, 4.f, 0.f}, true, false});
    QVector<OsmWalkRoom> opRooms;
    QVector<OsmWalkEdge> opEdges;
    game::WorldNav::extractOldPlan(oldIn, &opRooms, &opEdges);
    CHECK(opRooms.size() == 2);
    CHECK(opRooms[0].room_id == 0xF000u && opRooms[1].room_id == 0xF001u);
    CHECK(opRooms[0].sunlit == 1 && opRooms[1].sunlit == 0);
    CHECK(opEdges.size() == 1 && opEdges[0].from_room == 0xF000u && opEdges[0].to_room == 0xF001u);

    // Settlement classification (including m_CapitolId == 0 military base & outpost).
    CHECK(game::WorldNav::classifySettlement(1234, 123, false) == OSM_SETTLEMENT_CITY);
    CHECK(game::WorldNav::classifySettlement(0, 28, false) == OSM_SETTLEMENT_MILITARY_BASE); // IID_BaseHeadquarters
    CHECK(game::WorldNav::classifySettlement(0, 128, false) == OSM_SETTLEMENT_MILITARY_BASE); // IID_BaseGuardTower
    CHECK(game::WorldNav::classifySettlement(0, 114, true) == OSM_SETTLEMENT_MILITARY_BASE);
    CHECK(game::WorldNav::classifySettlement(0, 114, false) == OSM_SETTLEMENT_OUTPOST);

    // City info: foreign morale gated (has_morale == 0), null m_Wx fallback (clear/calm).
    game::CitySnapshot city;
    city.capitolId = 0;
    city.primaryIndustryId = 28;
    city.empireId = 99;
    city.name = QStringLiteral("Fort Orion");
    city.moraleX100 = 87.5f;
    city.hasWeather = false; // async m_Wx == nullptr
    city.wxCondition = 4;
    city.hazardKind = 2;
    city.windFps[0] = 50.f;
    nav.setCityForTest(city);
    OsmCityInfo ci = {};
    ci.size = sizeof(ci);
    CHECK(nav.cityInfo(&ci) == 1);
    CHECK(ci.settlement_kind == OSM_SETTLEMENT_MILITARY_BASE);
    CHECK(ci.has_morale == 0 && nearF(ci.morale_x100, 0.f));
    CHECK(ci.wx_condition == 0 && ci.hazard_kind == 0 && nearF(ci.wind_fps[0], 0.f));

    // Own-empire city exposes morale.
    city.empireId = 10;
    nav.setCityForTest(city);
    CHECK(nav.cityInfo(&ci) == 1);
    CHECK(ci.has_morale == 1 && nearF(ci.morale_x100, 87.5f));

    // Async LockDesign() == nullptr fallback preserves AuBdReport site/hull bounds, design_loaded == 0, entrance_count == 0.
    game::BuildingSnapshot bd;
    bd.handle = 1;
    bd.empireId = 10;
    bd.platformId = 55;
    bd.enclosureId = 7;
    bd.isMilitary = true;
    bd.isUndersea = false;
    bd.designLoaded = false;
    makeTranslateMatrix(bd.transform, 100.0, 200.0, 300.0);
    bd.siteMin[0] = -10.f; bd.siteMax[0] = 10.f;
    bd.hullMin[1] = -20.f; bd.hullMax[1] = 20.f;
    bd.localEntrances.append({0.f, -20.f, 0.f}); // ignored when !designLoaded
    nav.setBuildingsForTest({bd});
    OsmBuildingInfo biOut[2] = {};
    CHECK(nav.cityBuildings(biOut, sizeof(OsmBuildingInfo), 2) == 1);
    CHECK(biOut[0].design_loaded == 0 && biOut[0].entrance_count == 0);
    CHECK(biOut[0].platform_id == 55 && biOut[0].enclosure_id == 7 && biOut[0].is_military == 1);
    CHECK(nearF(biOut[0].transform[3], 100.f) && nearF(biOut[0].transform[7], 200.f) && nearF(biOut[0].transform[11], 300.f));
    CHECK(nearF(biOut[0].transform[0], 1.f) && nearF(biOut[0].transform[5], 1.f) && nearF(biOut[0].transform[10], 1.f));
    // Verify rotated 3x4 basis is strictly row-major: +90 deg CCW around +Z maps (1,0,0)->(0,1,0) and (0,1,0)->(-1,0,0).
    {
        game::BuildingSnapshot rotBd = bd;
        makeYaw90Matrix(rotBd.transform, 10.0, 20.0, 30.0);
        OsmBuildingInfo rbi = {};
        game::WorldNav::buildBuildingInfo(rotBd, &rbi);
        CHECK(nearF(rbi.transform[0], 0.f) && nearF(rbi.transform[1], -1.f) && nearF(rbi.transform[3], 10.f));
        CHECK(nearF(rbi.transform[4], 1.f) && nearF(rbi.transform[5], 0.f) && nearF(rbi.transform[7], 20.f));
        CHECK(nearF(rbi.transform[10], 1.f) && nearF(rbi.transform[11], 30.f));
    }
    CHECK(nearF(biOut[0].site_min[0], -10.f) && nearF(biOut[0].hull_max[1], 20.f));

    // Loaded building transforms ClosestEntrance to planet-local feet.
    bd.designLoaded = true;
    nav.setBuildingsForTest({bd});
    CHECK(nav.cityBuildings(biOut, sizeof(OsmBuildingInfo), 2) == 1);
    CHECK(biOut[0].design_loaded == 1 && biOut[0].entrance_count == 1);
    CHECK(nearF(biOut[0].entrances[0][0], 100.f) && nearF(biOut[0].entrances[0][1], 180.f) && nearF(biOut[0].entrances[0][2], 300.f));

    // World roads: legacy 11-13 AND AuRoadNet 20-25 in planet-local feet with Z altitude preserved.
    OsmRoadSegment r1 = {};
    r1.road_type = 11; // dirt road
    r1.start_alt_msl = 50.f;
    r1.end_alt_msl = 65.f;
    r1.start_xyz[0] = 10.f; r1.start_xyz[1] = 20.f; r1.start_xyz[2] = 50.f;
    r1.end_xyz[0] = 110.f; r1.end_xyz[1] = 20.f; r1.end_xyz[2] = 65.f;
    OsmRoadSegment r2 = {};
    r2.road_type = 22; // AuRoadNet AsphaltBridge
    r2.flags = 1;
    r2.start_alt_msl = 120.f;
    r2.end_alt_msl = 120.f;
    r2.start_xyz[0] = 10.f; r2.start_xyz[1] = 20.f; r2.start_xyz[2] = 120.f;
    r2.end_xyz[0] = 210.f; r2.end_xyz[1] = 20.f; r2.end_xyz[2] = 120.f;
    nav.setRoadsForTest({r1, r2});
    OsmRoadSegment roadsOut[4] = {};
    CHECK(nav.worldRoads(roadsOut, sizeof(OsmRoadSegment), 4) == 2);
    CHECK(roadsOut[0].road_type == 11 && nearF(roadsOut[0].end_xyz[2], 65.f));
    CHECK(roadsOut[1].road_type == 22 && nearF(roadsOut[1].start_xyz[2], 120.f));

    // City fences: building-local segment converted via 90-degree yaw + translation into planet-local feet.
    double yaw90[16];
    makeYaw90Matrix(yaw90, 100.0, 200.0, 50.0);
    const float localA[3] = {10.f, 0.f, 0.f};
    const float localB[3] = {10.f, 0.f, 8.f};
    const OsmFenceSegment converted = game::WorldNav::convertFenceSegmentToPlanetLocal(55, 7, 8.f, yaw90, localA, localB);
    CHECK(nearF(converted.start_xyz[0], 100.f) && nearF(converted.start_xyz[1], 210.f) && nearF(converted.start_xyz[2], 50.f));
    CHECK(nearF(converted.end_xyz[0], 100.f) && nearF(converted.end_xyz[1], 210.f) && nearF(converted.end_xyz[2], 58.f));
    nav.setFencesForTest({converted});
    OsmFenceSegment fenceOut[2] = {};
    CHECK(nav.cityFences(fenceOut, sizeof(OsmFenceSegment), 2) == 1);
    CHECK(nearF(fenceOut[0].end_xyz[2], 58.f));

    // Z-aware worldSurfaceSample: aerial platform (+100m), sea platform (+0.1ft), stacked bridge vs road, ringworld dais.
    const float sampleAt[3] = {10.f, 20.f, 328.084f};
    QVector<game::SurfaceCandidate> cands;
    // Terrain below at Z = 0.
    game::SurfaceCandidate terrain;
    terrain.kind = OSM_SURFACE_TERRAIN;
    terrain.altMsl = 0.f;
    terrain.xyz[0] = 10.f; terrain.xyz[1] = 20.f; terrain.xyz[2] = 0.f;
    terrain.up[2] = 1.f; terrain.north[1] = 1.f; terrain.east[0] = 1.f;
    terrain.normal[2] = 1.f;
    cands.append(terrain);

    // Aerial platform at +100m (328.084 ft).
    game::SurfaceCandidate aerial;
    aerial.kind = OSM_SURFACE_PLATFORM;
    aerial.platformId = 700;
    aerial.altMsl = 328.084f;
    aerial.xyz[0] = 10.f; aerial.xyz[1] = 20.f; aerial.xyz[2] = 328.084f;
    aerial.up[2] = 1.f; aerial.normal[2] = 1.f;
    cands.append(aerial);

    OsmSurfaceSample ss = {};
    ss.size = sizeof(ss);
    // WorldNav::worldSurfaceSample with no surface candidates / altitude query MUST return 0 (never echo refAltMsl).
    CHECK(nav.worldSurfaceSample(sampleAt, 328.084f, 0, &ss) == 0);
    CHECK(ss.has_surface == 0);

    CHECK(game::WorldNav::resolveSurfaceZ(sampleAt, 328.084f, 700, cands, &ss) == 1);
    CHECK(ss.surface_kind == OSM_SURFACE_PLATFORM && ss.platform_id == 700 && nearF(ss.alt_msl, 328.084f));

    // Falling actor far beneath aerial platform with platformHint == 700 MUST resolve terrain below, not snap upward.
    CHECK(game::WorldNav::resolveSurfaceZ(sampleAt, 10.f, 700, cands, &ss) == 1);
    CHECK(ss.surface_kind == OSM_SURFACE_TERRAIN && nearF(ss.alt_msl, 0.f));

    // Sea platform at +0.1 ft over ocean floor at -40 ft.
    QVector<game::SurfaceCandidate> seaCands;
    game::SurfaceCandidate floor = terrain;
    floor.kind = OSM_SURFACE_SEA_FLOOR;
    floor.altMsl = -40.f; floor.xyz[2] = -40.f; floor.seaDepthFt = 40.f;
    seaCands.append(floor);
    game::SurfaceCandidate seaPlat = aerial;
    seaPlat.platformId = 701;
    seaPlat.altMsl = 0.1f; seaPlat.xyz[2] = 0.1f;
    seaCands.append(seaPlat);
    const float seaAt[3] = {10.f, 20.f, 0.2f};
    CHECK(game::WorldNav::resolveSurfaceZ(seaAt, 0.1f, 701, seaCands, &ss) == 1);
    CHECK(ss.surface_kind == OSM_SURFACE_PLATFORM && nearF(ss.alt_msl, 0.1f));

    // Stacked bridge vs road resolves nearest ref_alt_msl.
    QVector<game::SurfaceCandidate> stackCands;
    game::SurfaceCandidate road = terrain;
    road.kind = OSM_SURFACE_ROAD_NET; road.altMsl = 10.f; road.xyz[2] = 10.f;
    stackCands.append(road);
    game::SurfaceCandidate bridge = terrain;
    bridge.kind = OSM_SURFACE_BRIDGE; bridge.altMsl = 50.f; bridge.xyz[2] = 50.f;
    stackCands.append(bridge);
    const float stackAt[3] = {10.f, 20.f, 0.f};
    CHECK(game::WorldNav::resolveSurfaceZ(stackAt, 48.f, 0, stackCands, &ss) == 1);
    CHECK(ss.surface_kind == OSM_SURFACE_BRIDGE && nearF(ss.alt_msl, 50.f));
    CHECK(game::WorldNav::resolveSurfaceZ(stackAt, 12.f, 0, stackCands, &ss) == 1);
    CHECK(ss.surface_kind == OSM_SURFACE_ROAD_NET && nearF(ss.alt_msl, 10.f));

    // Ringworld dais with non-Z-up tangent frame.
    QVector<game::SurfaceCandidate> ringCands;
    game::SurfaceCandidate dais = terrain;
    dais.altMsl = 250.f; dais.xyz[2] = 250.f;
    dais.up[0] = 0.f; dais.up[1] = 1.f; dais.up[2] = 0.f;
    dais.normal[0] = 0.f; dais.normal[1] = 1.f; dais.normal[2] = 0.f;
    ringCands.append(dais);
    CHECK(game::WorldNav::resolveSurfaceZ(stackAt, 249.f, 0, ringCands, &ss) == 1);
    CHECK(nearF(ss.alt_msl, 250.f) && nearF(ss.up[1], 1.f));

    // Building handle isolation: OSM_FRAME_BUILDING 1 vs OSM_FRAME_SHIP 1.
    OsmTaggedPart bdTag = {};
    bdTag.part = 7;
    bdTag.part_type = 5; // Part_Room
    bdTag.is_room = 1;
    std::strcpy(bdTag.group, "Lobby #osm1-x-demo-zone-quiet");
    buildings.setTaggedPartsForTest(1, {bdTag});
    buildings.setAboardForTest(1, true);
    OsmTaggedPart bdTagOut[2] = {};
    // Case-insensitive tag prefix matching (consistent with design.cpp).
    CHECK(nav.buildingPartsTagged(1, QStringLiteral("#OSM1-X-DEMO-ZONE"), bdTagOut, sizeof(OsmTaggedPart), 2) == 1);
    CHECK(bdTagOut[0].part == 7 && bdTagOut[0].is_room == 1);
    // m_insideBuilding grants access to building 5 even without buildings.setAboardForTest(5, true), denies building 6.
    buildings.setTaggedPartsForTest(5, {bdTag});
    buildings.setTaggedPartsForTest(6, {bdTag});
    nav.setPlayerContextForTest(0, 0, 5);
    CHECK(nav.buildingPartsTagged(5, QStringLiteral("#osm1-x-demo-zone"), bdTagOut, sizeof(OsmTaggedPart), 2) == 1);
    CHECK(nav.buildingPartsTagged(6, QStringLiteral("#osm1-x-demo-zone"), bdTagOut, sizeof(OsmTaggedPart), 2) == 0);
    // Ensure building 1 tag query does NOT bleed into ship 1 (which has no walk/tagged data registered on nav).
    CHECK(nav.shipWalkRooms(1, rOut, sizeof(OsmWalkRoom), 4) == 0);
}

TEST(t4_audio_spatial_transform_frame_isolation_and_pool_cap)
{
    game::Audio audio;
    const QByteArray wav = makeTestWav(22050, 44100); // 2 s mono

    const OsmSound chatter = audio.loadBytes(QStringLiteral("mod-a"), QStringLiteral("mod-a"), QStringLiteral("c.wav"), wav, OSM_AUDIO_CHATTER);
    const OsmSound ambient = audio.loadBytes(QStringLiteral("mod-a"), QStringLiteral("mod-a"), QStringLiteral("a.wav"), wav, OSM_AUDIO_AMBIENT);
    const OsmSound voice = audio.loadBytes(QStringLiteral("mod-a"), QStringLiteral("mod-a"), QStringLiteral("v.wav"), wav, OSM_AUDIO_VOICE);
    CHECK(chatter != 0 && ambient != 0 && voice != 0);

    // 90 deg yawed ship matrix for OSM_FRAME_SHIP handle 1: (10, 0, 0) -> (0, 10, 0).
    double shipMat[16];
    makeYaw90Matrix(shipMat, 0.0, 0.0, 0.0);
    audio.setFrameMatrix(OSM_FRAME_SHIP, 1, shipMat);

    // Distinct translated matrix for OSM_FRAME_BUILDING handle 1: (10, 0, 0) -> (60, 0, 0).
    double bdMat[16];
    makeTranslateMatrix(bdMat, 50.0, 0.0, 0.0);
    audio.setFrameMatrix(OSM_FRAME_BUILDING, 1, bdMat);

    const float local[3] = {10.f, 0.f, 0.f};
    const uint32_t vShip = audio.playIn(QStringLiteral("mod-a"), chatter, OSM_FRAME_SHIP, 1, local, 1.f, 1.f, 0);
    const uint32_t vBd = audio.playIn(QStringLiteral("mod-a"), ambient, OSM_FRAME_BUILDING, 1, local, 1.f, 1.f, 0);
    CHECK(vShip != 0 && vBd != 0);

    float posShip[3] = {}, posBd[3] = {};
    CHECK(audio.lastVoicePosition(vShip, posShip));
    CHECK(audio.lastVoicePosition(vBd, posBd));
    CHECK(nearF(posShip[0], 0.f) && nearF(posShip[1], 10.f) && nearF(posShip[2], 0.f));
    CHECK(nearF(posBd[0], 60.f) && nearF(posBd[1], 0.f) && nearF(posBd[2], 0.f));

    uint32_t fk = 0, fh = 0;
    CHECK(audio.voiceFrame(vShip, &fk, &fh) && fk == OSM_FRAME_SHIP && fh == 1);
    CHECK(audio.voiceFrame(vBd, &fk, &fh) && fk == OSM_FRAME_BUILDING && fh == 1);

    // OSM_AUDIO_CHATTER and OSM_AUDIO_AMBIENT MUST NOT trigger isVoiceActive() (zero music ducking).
    CHECK(!audio.isVoiceActive());

    // Fill remaining 14 pooled spatial slots (total 16 active across ambient + chatter).
    for (int i = 2; i < 16; ++i) {
        const uint32_t v = audio.playIn(QStringLiteral("mod-a"), (i % 2 == 0) ? chatter : ambient, OSM_FRAME_SHIP, 1, local, 0.5f, 1.f, 1u);
        CHECK(v != 0);
    }

    // 17th simultaneous chatter/ambient voice drops cleanly at cap 16.
    CHECK(audio.playIn(QStringLiteral("mod-a"), chatter, OSM_FRAME_SHIP, 1, local, 0.5f, 1.f, 1u) == 0);
    CHECK(audio.playIn(QStringLiteral("mod-a"), ambient, OSM_FRAME_BUILDING, 1, local, 0.5f, 1.f, 1u) == 0);

    // OSM_AUDIO_VOICE still plays independently without being blocked or evicted by ambient/chatter!
    const uint32_t vTalk = audio.play(QStringLiteral("mod-a"), voice, 1, local, 1.f, 1.f, 0);
    CHECK(vTalk != 0);
    CHECK(audio.isVoiceActive());
}

TEST(live_walk_part_pack_roster_and_road_helpers)
{
    auto beginPart = [](QByteArray* buf, quint8 type, const QString& group, quint8 flagBits = 0) -> QDataStream* {
        auto* ds = new QDataStream(buf, QIODevice::WriteOnly);
        ds->setVersion(QDataStream::Qt_4_1);
        *ds << type << quint8(0xf0u | flagBits) << quint8(0x11u) << quint32(7u) << QStringLiteral("Arch") << group;
        return ds;
    };

    // Part_RoomVoid (72) with non-default gravity_up and access = 2.
    {
        QByteArray buf;
        QDataStream* ds = beginPart(&buf, 72, QStringLiteral("Bridge"));
        *ds << quint32(0) << quint8(0x80) << quint16(42) << quint8(0x51)
            << double(0.0) << double(0.6) << double(0.8) << quint8(2);
        delete ds;
        ship::ParsedWalkPart p;
        CHECK(ship::parsePackedWalkPart(buf, &p));
        CHECK(p.type == 72 && p.version == 0x11 && p.group == QStringLiteral("Bridge"));
        CHECK(p.voidPartId == 42 && p.gravityType == 1 && p.access == 2);
        CHECK(nearF(p.gravityUp[1], 0.6f) && nearF(p.gravityUp[2], 0.8f));
    }

    // Part_PathWalk (73) and Part_PathLadder (74).
    {
        QByteArray walkBuf;
        QDataStream* ds = beginPart(&walkBuf, 73, QStringLiteral("DeckPath"));
        *ds << quint8(0x0fu) << quint16(3u) << quint16(9u)
            << double(1.0) << double(2.0) << double(3.0)
            << double(4.0) << double(5.0) << double(6.0)
            << QStringLiteral("S1") << QStringLiteral("S2")
            << quint8(0x80u) << quint16(77u);
        delete ds;
        ship::ParsedWalkPart wp;
        CHECK(ship::parsePackedWalkPart(walkBuf, &wp));
        CHECK(wp.type == 73 && wp.pathPartId == 77 && wp.pathSeg.cost == 3 && wp.pathSeg.liftId == 9);
        CHECK(wp.pathSeg.stop1 == QStringLiteral("S1") && wp.pathSeg.stop2 == QStringLiteral("S2"));
        CHECK(nearF(wp.pathSeg.p1[2], 6.f));

        QByteArray ladBuf;
        QDataStream* lds = beginPart(&ladBuf, 74, QStringLiteral("Ladder"));
        *lds << quint8(0x10u)
             << double(0.0) << double(0.0) << double(0.0)
             << double(0.0) << double(0.0) << double(10.0)
             << quint8(0x00u)
             << double(1.0) << double(0.0) << double(0.0);
        delete lds;
        ship::ParsedWalkPart lp;
        CHECK(ship::parsePackedWalkPart(ladBuf, &lp));
        CHECK(lp.type == 74 && lp.pathSeg.isLadder && nearF(lp.facing[0], 1.f));
    }

    // Part_Door (6) with empty silhouette and locked bit.
    {
        QByteArray doorBuf;
        QDataStream* ds = beginPart(&doorBuf, 6, QStringLiteral("Airlock"));
        const QImage nullImg;
        *ds << quint8(1) << quint8(0) // state=1 (open), stateCount=0
            << 0.f << 0.f << 0.f << nullImg
            << 0.f << 0.f << nullImg
            << 0.f << 0.f << nullImg
            << quint8(0x1du) << quint8(0x01u)
            << double(1.0) << double(2.0) << double(0.0)
            << double(1.0) << double(6.0) << double(0.0)
            << quint8(2u);
        delete ds;
        ship::ParsedWalkPart dp;
        CHECK(ship::parsePackedWalkPart(doorBuf, &dp));
        CHECK(dp.type == 6 && dp.doorState == 1 && dp.doorBits == 1 && dp.access == 2);
        CHECK(nearF(dp.opLoc2[1], 6.f));
        QVector<OsmWalkEdge> edges;
        uint32_t nextId = 1u;
        ship::appendWalkEdgesForPart(50, dp, false, nullptr, nullptr, &nextId, &edges);
        CHECK(edges.size() == 1 && edges[0].edge_kind == uint32_t(OSM_EDGE_DOOR) && edges[0].open == 1u && edges[0].locked == 1u);
    }

    // Part_Lift (9) at PART_SERIALIZE_VER 0x11 (NO settings byte after m_Stop).
    {
        QByteArray liftBuf;
        QDataStream* ds = beginPart(&liftBuf, 9, QStringLiteral("TurboLift"));
        *ds << quint8(0) << quint8(0) // state, stateCount=0
            << QStringLiteral("Deck 1")
            << quint8(0x22u)          // 2 stops, has paths (0x20), no custom gravity
            << QStringLiteral("Deck 1") << quint8(0x20u)
            << 1.0 << 0.0 << 0.0 << 0.0 << 1.0 << 0.0 << 0.0 << 0.0 << 1.0 << 0.0
            << QStringLiteral("Deck 2") << quint8(0x20u)
            << 1.0 << 0.0 << 0.0 << 0.0 << 1.0 << 0.0 << 0.0 << 0.0 << 1.0 << 12.0
            << quint16(1u) << quint8(0x0cu)
            << 0.0 << 0.0 << 0.0 << 0.0 << 0.0 << 12.0
            << QStringLiteral("Deck 1") << QStringLiteral("Deck 2");
        delete ds;
        ship::ParsedWalkPart lfp;
        CHECK(ship::parsePackedWalkPart(liftBuf, &lfp));
        CHECK(lfp.type == 9 && lfp.liftStops.size() == 2 && lfp.liftPaths.size() == 1);
        CHECK(nearF(float(lfp.liftStops[1].matrix[14]), 12.f));
        CHECK(lfp.liftPaths[0].stop2 == QStringLiteral("Deck 2"));
        QVector<OsmWalkEdge> edges;
        uint32_t nextId = 1u;
        ship::appendWalkEdgesForPart(88, lfp, false, nullptr, nullptr, &nextId, &edges);
        CHECK(edges.size() == 1 && edges[0].edge_kind == uint32_t(OSM_EDGE_LIFT) && edges[0].lift_id == 88u);
    }

    // smallestContainingRoomId selects innermost nested room bbox.
    QVector<OsmWalkRoom> rooms;
    OsmWalkRoom outer = {};
    outer.room_id = 1;
    outer.bbox_max[0] = 100.f; outer.bbox_max[1] = 100.f; outer.bbox_max[2] = 50.f;
    OsmWalkRoom inner = {};
    inner.room_id = 2;
    inner.bbox_min[0] = 10.f; inner.bbox_min[1] = 10.f; inner.bbox_min[2] = 0.f;
    inner.bbox_max[0] = 20.f; inner.bbox_max[1] = 20.f; inner.bbox_max[2] = 10.f;
    rooms.append(outer);
    rooms.append(inner);
    const float insideInner[3] = {15.f, 15.f, 5.f};
    const float insideOuterOnly[3] = {50.f, 50.f, 5.f};
    CHECK(ship::smallestContainingRoomId(rooms, insideInner) == 2u);
    CHECK(ship::smallestContainingRoomId(rooms, insideOuterOnly) == 1u);

    // AuRoster / AuRosterEntry decoding (Qt 5 QListData::Data layout).
    {
        struct FakeRosterEntry
        {
            quintptr vptr = 0;
            uint32_t berthId = 0;
            uint32_t occId = 0;
            QString occName;
            int type = 0;
            uint32_t pad = 0;
        };
        static_assert(offsetof(FakeRosterEntry, berthId) == 0x08, "berthId offset");
        static_assert(offsetof(FakeRosterEntry, occId) == 0x0c, "occId offset");
        static_assert(offsetof(FakeRosterEntry, occName) == 0x10, "occName offset");
        static_assert(offsetof(FakeRosterEntry, type) == 0x18, "type offset");
        struct FakeListData
        {
            int ref = 1;
            int alloc = 4;
            int begin = 0;
            int end = 2;
            void* array[2] = {};
        };
        struct FakeRoster
        {
            quintptr vptr = 0;
            FakeListData* d = nullptr;
        };
        FakeRosterEntry e0{0, 12u, 345u, QStringLiteral("Lt. Sato"), 3, 0};
        FakeRosterEntry e1{0, 13u, 678u, QStringLiteral("Ens. Cole"), 4, 0};
        FakeListData ld;
        ld.array[0] = &e0;
        ld.array[1] = &e1;
        FakeRoster roster{0, &ld};
        const QVector<OsmRosterEntry> decoded = game::WorldNav::decodeRosterEntries(&roster);
        CHECK(decoded.size() == 2);
        if (decoded.size() == 2) {
            CHECK(decoded[0].berth_id == 12u && decoded[0].occ_id == 345u && decoded[0].berth_type == 3u);
            CHECK(std::strcmp(decoded[0].occ_name, "Lt. Sato") == 0);
            CHECK(decoded[1].berth_id == 13u && decoded[1].occ_id == 678u && decoded[1].berth_type == 4u);
            CHECK(std::strcmp(decoded[1].occ_name, "Ens. Cole") == 0);
        }
        ld.end = 0;
        CHECK(game::WorldNav::decodeRosterEntries(&roster).isEmpty());
        ld.begin = 10;
        ld.end = 5;
        CHECK(game::WorldNav::decodeRosterEntries(&roster).isEmpty());
    }

    // AuGeoRoadGrade road classification covers all 9 types (11-13, 20-25) and rejects non-roads.
    {
        uint32_t flags = 0u;
        for (uint8_t t : {uint8_t(11), uint8_t(12), uint8_t(13), uint8_t(20), uint8_t(21), uint8_t(22), uint8_t(23), uint8_t(24), uint8_t(25)})
            CHECK(game::WorldNav::classifyRoadFeature(t, false, false, &flags));
        CHECK(game::WorldNav::classifyRoadFeature(22, true, false, &flags) && (flags & 1u) != 0 && (flags & 4u) != 0);
        CHECK(game::WorldNav::classifyRoadFeature(25, false, true, &flags) && (flags & 2u) != 0 && (flags & 8u) != 0);
        for (uint8_t bad : {uint8_t(0), uint8_t(10), uint8_t(14), uint8_t(19), uint8_t(26)})
            CHECK(!game::WorldNav::classifyRoadFeature(bad, false, false, &flags));
    }

    // Rigid planetLocalToLocal inverse matches yaw90 + translation.
    {
        double yaw90[16];
        makeYaw90Matrix(yaw90, 100.0, 200.0, 50.0);
        const float worldPt[3] = {100.f, 210.f, 58.f};
        float localOut[3] = {};
        game::WorldNav::planetLocalToLocal(yaw90, worldPt, localOut);
        CHECK(nearF(localOut[0], 10.f) && nearF(localOut[1], 0.f) && nearF(localOut[2], 8.f));
    }
}

TEST(frustum_gate_forget_ship_and_world_reset)
{
    // Identity VP maps cube [-1, 1]^3 into clip frustum; null VP MUST fail closed.
    const double idVp[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    const float inside[3] = {0.f, 0.5f, -0.5f};
    const float outX[3] = {1.5f, 0.f, 0.f};
    const float outZ[3] = {0.f, 0.f, 1.5f};
    const float nanPt[3] = {std::numeric_limits<float>::quiet_NaN(), 0.f, 0.f};
    CHECK(game::ServerActors::isPointInClipFrustum(idVp, inside));
    CHECK(!game::ServerActors::isPointInClipFrustum(idVp, outX));
    CHECK(!game::ServerActors::isPointInClipFrustum(idVp, outZ));
    CHECK(!game::ServerActors::isPointInClipFrustum(idVp, nanPt));
    CHECK(!game::ServerActors::isPointInClipFrustum(nullptr, inside));

    // Perspective-like VP with w = -z (OpenGL -Z forward): behind camera (z > 0 -> w <= 0) fails closed.
    const double perspVp[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, -1, -1,
        0, 0, -1, 0
    };
    const float inFront[3] = {0.f, 0.f, -5.f};
    const float behindCam[3] = {0.f, 0.f, 5.f};
    CHECK(game::ServerActors::isPointInClipFrustum(perspVp, inFront));
    CHECK(!game::ServerActors::isPointInClipFrustum(perspVp, behindCam));

    // WorldNav::forgetShip drops cached walk data so shipWalkRooms returns 0.
    game::WorldNav nav;
    game::ShipWalkData wd;
    OsmWalkRoom rm = {};
    rm.room_id = 1;
    wd.rooms.append(rm);
    wd.isAboard = true;
    nav.setShipWalkForTest(77, wd);
    OsmWalkRoom rOut[2] = {};
    CHECK(nav.shipWalkRooms(77, rOut, sizeof(OsmWalkRoom), 2) == 1);
    nav.forgetShip(77);
    CHECK(nav.shipWalkRooms(77, rOut, sizeof(OsmWalkRoom), 2) == 0);

    // Buildings::findHandle read-only lookup never inserts.
    game::Buildings bds;
    const uint8_t dummyBd = 0;
    CHECK(bds.findHandle(&dummyBd) == 0);
    const OsmBuilding bh = bds.handleFor(&dummyBd);
    CHECK(bh != 0 && bds.findHandle(&dummyBd) == bh);
    CHECK(!bds.hasCachedParts(bh) && !bds.hasRuntimeHidden(bh) && !bds.isRuntimeHidden(bh, 1));
    bds.forget(bh);
    CHECK(bds.findHandle(&dummyBd) == 0);

    // Non-world render passes update projection without wiping resolved world atom; null world clears it.
    const uint8_t dummyWorld = 0;
    OsmWorldFrame wf = {};
    wf.size = sizeof(wf);
    nav.onWorldFrame(&dummyWorld, idVp);
    CHECK(nav.worldFrame(&wf) == 1);
    nav.onWorldProjection(idVp);
    CHECK(nav.worldFrame(&wf) == 1);
    nav.onWorldFrame(nullptr, idVp);
    CHECK(nav.worldFrame(&wf) == 0);
    nav.onWorldProjection(idVp);
    CHECK(nav.worldFrame(&wf) == 0);

    // Southern-hemisphere polar Z must not dominate when worldSurfaceSample sanitizes NaN refAltMsl to queryAlt.
    const float southAt[3] = {0.f, 0.f, -10000000.f};
    game::SurfaceCandidate sTerrain;
    sTerrain.kind = OSM_SURFACE_TERRAIN;
    sTerrain.altMsl = 120.f;
    sTerrain.xyz[0] = 0.f; sTerrain.xyz[1] = 0.f; sTerrain.xyz[2] = -10000000.f;
    sTerrain.up[2] = 1.f; sTerrain.normal[2] = 1.f;
    game::SurfaceCandidate sBridge = sTerrain;
    sBridge.kind = OSM_SURFACE_BRIDGE;
    sBridge.altMsl = 180.f;
    QVector<game::SurfaceCandidate> southCands = {sTerrain, sBridge};
    OsmSurfaceSample southOut = {};
    southOut.size = sizeof(southOut);
    CHECK(game::WorldNav::resolveSurfaceZ(southAt, 120.f, 0, southCands, &southOut) == 1);
    CHECK(southOut.surface_kind == OSM_SURFACE_TERRAIN && nearF(southOut.alt_msl, 120.f));

    // Empire person name query honors override cleanly and NUL-terminates output.
    nav.setEmpireNameOverrideForTest(QStringLiteral("Tarin Voss"));
    char nameBuf[64] = {};
    CHECK(nav.empirePersonName(1u, 123u, 0u, nameBuf, sizeof(nameBuf)) == 10u);
    CHECK(std::strcmp(nameBuf, "Tarin Voss") == 0);
}
