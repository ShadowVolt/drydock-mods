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
#include "mods/host.h"

#include <QByteArray>
#include <QDataStream>
#include <QDateTime>
#include <QImage>
#include <QIODevice>
#include <QPointF>
#include <QReadWriteLock>
#include <QSet>
#include <QString>
#include <QVector>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <vector>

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
    CHECK(sOut[0].spot_kind == OSM_SPOT_CITIZEN_POST && sOut[1].spot_kind == OSM_SPOT_PARKING_SPOT && sOut[2].spot_kind == OSM_SPOT_TROOP_POST &&
          sOut[3].spot_kind == OSM_SPOT_LIVESTOCK_POST && sOut[4].spot_kind == OSM_SPOT_STATION_DESIGNER);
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

    // Loaded building transforms ClosestEntrance to planet-local feet (up to OSM_BUILDING_MAX_ENTRANCES = 16).
    bd.designLoaded = true;
    for (int gi = 1; gi < 8; ++gi)
        bd.localEntrances.append({float(gi) * 10.f, 20.f, 0.f});
    nav.setBuildingsForTest({bd});
    CHECK(nav.cityBuildings(biOut, sizeof(OsmBuildingInfo), 2) == 1);
    CHECK(biOut[0].design_loaded == 1 && biOut[0].entrance_count == 8);
    CHECK(nearF(biOut[0].entrances[0][0], 100.f) && nearF(biOut[0].entrances[0][1], 180.f) && nearF(biOut[0].entrances[0][2], 300.f));
    CHECK(nearF(biOut[0].entrances[7][0], 170.f) && nearF(biOut[0].entrances[7][1], 220.f) && nearF(biOut[0].entrances[7][2], 300.f));
    // Backward-compat stride (196 bytes = 4 entrances, 1.1.0-1.1.2) clamps entrance_count to 4.
    {
        alignas(OsmBuildingInfo) unsigned char legacyBuf[196] = {};
        CHECK(nav.cityBuildings(reinterpret_cast<OsmBuildingInfo*>(legacyBuf), 196u, 1u) == 1u);
        uint32_t legacyCount = 0;
        std::memcpy(&legacyCount, legacyBuf + offsetof(OsmBuildingInfo, entrance_count), sizeof(legacyCount));
        CHECK(legacyCount == 4u);
    }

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

// A game of our own for the live queries: a world, its buildings and a person on it, laid out as the client's objects are.
namespace fake {

constexpr double kPi = 3.14159265358979323846;
constexpr double kAu = 2818897.64;           // util/audef.h:1359
constexpr double kSection = 2 * kPi / 64;
constexpr double kWidthFt = 200000.0;
quintptr tables[5] = {};                     // ring, globe, gas giant, building, ship
struct Point { double x, y, z; };

struct Atom
{
    alignas(16) char bytes[0x1100] = {};
    QVector<int> rwLocks;
    int airHashAt = 0;
    template <class T> T& at(int offset) { return *reinterpret_cast<T*>(bytes + offset); }
    ~Atom()
    {
        if (airHashAt)
            reinterpret_cast<QHash<QString, quint8>*>(bytes + airHashAt)->~QHash();
        for (int off : qAsConst(rwLocks))
            reinterpret_cast<QReadWriteLock*>(bytes + off)->~QReadWriteLock();
    }
};

const Offsets& places()
{
    int n = 0;
    const Build* all = builds(&n);
    for (int i = 0; i < n; ++i)
        if (all[i].timestamp == 0x6B2B0B16u)
            return all[i].at;
    return all[0].at;
}

struct Town
{
    std::vector<std::unique_ptr<Atom>> atoms;
    QHash<uint32_t, const void*> ids;
    QHash<const void*, const void*> parents;
    QList<void*> children;
    double terrain = 50.0;
    double deck = 0.0; // building-local height the floor test finds
    int floorAsks = 0;
    double roadRef = -1.0;
    bool breathable = true;
    const void* blockedFor = nullptr;
    bool pathHit = false;
};
Town* town = nullptr;

Atom* make(int table, uint32_t id, const void* parent, const double m[16])
{
    const Offsets& o = places();
    town->atoms.push_back(std::make_unique<Atom>());
    Atom* a = town->atoms.back().get();
    a->at<quintptr>(0) = quintptr(&tables[table]);
    a->at<uint32_t>(o.atomId) = id;
    const auto addLock = [a](int off) {
        new (a->bytes + off) QReadWriteLock;
        a->rwLocks.append(off);
    };
    addLock(o.atomPosLock);
    std::memcpy(a->bytes + o.atomPosMatrix, m, 16 * sizeof(double));
    if (table <= 2)
        addLock(o.worldGeologyLock);
    if (table == 3)
        for (int lock : {o.bdLock, o.bdConstructionLock, o.bdDesignLock})
            addLock(lock);
    if (table == 4) {
        addLock(o.vesselRosterLock);
        addLock(o.scAirLock);
        new (a->bytes + o.scAirPressures) QHash<QString, quint8>;
        a->airHashAt = o.scAirPressures;
    }
    town->ids.insert(id, a);
    town->parents.insert(a, parent);
    return a;
}

void ringLoc(void* out, const void*, const void* llAt)
{
    const auto* ll = static_cast<const game::WorldNav::AuGlobeLL*>(llAt);
    const double a = ll->lon / kPi * kSection / 2;
    *static_cast<Point*>(out) = {kAu * std::sin(a), ll->lat / (kPi / 2) * kWidthFt / 2, kAu - kAu * std::cos(a)};
}
bool ringLl(const void*, game::WorldNav::AuGlobeLL* ll, const void* at)
{
    const Point& p = *static_cast<const Point*>(at);
    ll->lat = p.y / (kWidthFt / 2) * kPi / 2;
    ll->lon = std::atan2(p.x, kAu - p.z) / (kSection / 2) * kPi;
    return std::fabs(ll->lat) <= kPi / 2 && std::fabs(ll->lon) <= kPi;
}
void globeLoc(void* out, const void*, const void* llAt)
{
    const auto* ll = static_cast<const game::WorldNav::AuGlobeLL*>(llAt);
    *static_cast<Point*>(out) = {20997.0 * std::cos(ll->lat) * std::cos(ll->lon), 20997.0 * std::cos(ll->lat) * std::sin(ll->lon), 20997.0 * std::sin(ll->lat)};
}

game::WorldNav::Game game()
{
    game::WorldNav::Game g;
    g.bound = true;
    g.at = places();
    g.ringVtbl = quintptr(&tables[0]);
    g.globeVtbl = quintptr(&tables[1]);
    g.gasVtbl = quintptr(&tables[2]);
    g.bdVtbl = quintptr(&tables[3]);
    g.scVtbl = quintptr(&tables[4]);
    g.atomParent = [](const void* a) { return town->parents.value(a); };
    g.findIdRecursive = [](const void*, const void* id) { return town->ids.value(*static_cast<const uint32_t*>(id)); };
    g.findEnvironment = [](const void*) -> const void* { return town; };
    g.listSubatoms = [](const void*, void* list) { *static_cast<QList<void*>*>(list) = town->children; };
    g.ringLocOfLL = ringLoc;
    g.sphereLocOfLL = globeLoc;
    g.ringLLOfLoc = ringLl;
    g.sphereLLOfLoc = [](const void*, game::WorldNav::AuGlobeLL* ll, const void* at) {
        const Point& p = *static_cast<const Point*>(at);
        *ll = {std::atan2(p.z, std::hypot(p.x, p.y)), std::atan2(p.y, p.x)};
        return true;
    };
    g.ringBreathable = [](const void*) { return true; };
    g.globeBreathable = [](const void*) { return town->breathable; };
    g.setRoadRef = [](bool on, double msl) { town->roadRef = on ? msl : -1.0; };
    g.roadRef = [](double* msl) { *msl = town->roadRef; return town->roadRef >= 0.0; };
    g.worldTerrainAltMslPave = [](const void*, const game::WorldNav::AuGlobeLL*, bool*, int*, bool*, bool*, int* pave, uint32_t*, double*, uint32_t*, double*) {
        *pave = 28; // WORLDTEX_Count
        return town->roadRef >= 0.0 ? town->terrain : town->terrain + 40.0; // without the altitude: the bridge overhead
    };
    g.bdLockDesign = [](const void*) -> const void* { return town; };
    g.bdUnlockDesign = [](const void*) {};
    g.bdFloorHt = [](const void*, const void* from, const void*, double* height, bool*, bool*, void* normal, bool, const void* who) {
        ++town->floorAsks;
        CHECK(who != nullptr);
        const double z = static_cast<const Point*>(from)->z;
        static_cast<Point*>(normal)->z = 1.0;
        *height = z - town->deck;
        return z > town->deck;
    };
    return g;
}

// A building `x` feet along the ring and `y` across it, upright, `alt` above sea level.
Atom* building(const void* world, uint32_t id, double x, double y, double alt, uint32_t industry, uint32_t residents, double top)
{
    const Offsets& o = places();
    const double a = x / kAu, r = kAu - alt;
    const double m[16] = {std::cos(a), 0, std::sin(a), 0, 0, 1, 0, 0, -std::sin(a), 0, std::cos(a), 0, r * std::sin(a), y, kAu - r * std::cos(a), 1};
    Atom* b = make(3, id, world, m);
    b->at<uint32_t>(o.bdIndustryType) = industry;
    b->at<uint32_t>(o.bdCapitolId) = 9000;
    b->at<quint16>(o.bdResidents) = quint16(residents);
    const int report = 0xa18; // AuBdReport of a building, where DaBd::FloorHt finds the top of the hull at 0xa78
    b->at<Point>(report + 0x50) = {30, 30, top};
    b->at<Point>(report + 0x68) = {-30, -30, 0};
    b->at<Point>(report + 0x80) = {40, 40, top};
    b->at<Point>(report + 0x98) = {-40, -40, 0};
    town->children.append(b);
    return b;
}

} // namespace fake

TEST(h2_world_shapes_up_altitude_and_yaw)
{
    const double R = 20997.0;
    for (uint32_t kind : {1u, 2u, 3u}) {
        const game::WorldShape w{kind, kind == 2u ? fake::kAu : R};
        const double globe[][3] = {{R + 100, 0, 0}, {0, 0, R + 100}, {0, 0, -R - 100}, {(R + 100) * 0.6, 0, -(R + 100) * 0.8}, {-(R + 100) * 0.48, (R + 100) * 0.64, (R + 100) * 0.6}};
        const double a = 0.01, r = fake::kAu - 100;
        const double ring[][3] = {{0, 500, 100}, {r * std::sin(a), -9000, fake::kAu - r * std::cos(a)}, {-r * std::sin(a), 0, fake::kAu - r * std::cos(a)}};
        for (int i = 0; i < (kind == 2u ? 3 : 5); ++i) {
            const double* p = kind == 2u ? ring[i] : globe[i];
            double n[3], e[3], u[3];
            w.compass(p, n, e, u);
            CHECK(std::fabs(w.altitudeMsl(p) - 100.0) < 1e-6);
            const auto dot = [](const double x[3], const double y[3]) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
            CHECK(std::fabs(dot(u, u) - 1) < 1e-9 && std::fabs(dot(n, n) - 1) < 1e-9 && std::fabs(dot(e, e) - 1) < 1e-9);
            CHECK(std::fabs(dot(u, n)) < 1e-9 && std::fabs(dot(u, e)) < 1e-9 && std::fabs(dot(n, e)) < 1e-9);
            CHECK(std::fabs(n[1] * u[2] - n[2] * u[1] - e[0]) < 1e-9); // east = north x up
            const double higher[3] = {p[0] + u[0] * 7, p[1] + u[1] * 7, p[2] + u[2] * 7};
            CHECK(std::fabs(w.altitudeMsl(higher) - 107.0) < 1e-6);
            for (double yaw : {0.0, 0.7, -2.5}) {
                double f[3];
                for (int k = 0; k < 3; ++k)
                    f[k] = -std::sin(yaw) * e[k] + std::cos(yaw) * n[k];
                CHECK(nearF(game::ServerActors::yawAbout(w, p, f), float(yaw), 1e-4f));
            }
            const game::SurfaceCandidate c = game::WorldNav::surfaceAt(w, p, 20.0, OSM_SURFACE_TERRAIN);
            const double on[3] = {double(c.xyz[0]), double(c.xyz[1]), double(c.xyz[2])};
            CHECK(nearF(c.altMsl, 20.f) && std::fabs(w.altitudeMsl(on) - 20.0) < 0.3);
        }
    }
    float lifted[3];
    const double sea[3] = {0, 50, 0};
    game::WorldNav::raisedTo({2u, fake::kAu}, sea, 120.0, lifted); // a road end on a ring
    CHECK(nearF(lifted[0], 0.f) && nearF(lifted[1], 50.f) && nearF(lifted[2], 120.f));
}

TEST(h2_ring_city_larger_than_the_cap_from_the_scene_to_the_surface)
{
    fake::Town t;
    fake::town = &t;
    const Offsets& o = fake::places();
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    fake::Atom* world = fake::make(0, 77, nullptr, id);
    for (int i = 0; i < 300; ++i) // street lights right beside the player
        fake::building(world, 20000u + uint32_t(i), double(i % 20), double(i / 20), 50, 13, 0, 12);
    for (int i = 639; i >= 0; --i) // the farthest first, as the game's list may have them
        fake::building(world, 1000u + uint32_t(i), 100.0 + 90.0 * i, 0, 50, 1, 50, 40);
    fake::building(world, 9000, 30000, 300, 50, 123, 0, 40)->at<qint8>(o.bdMorale) = -7;
    fake::Atom* deck = fake::building(world, 500, 0, 400, 50, 36, 0, 330);
    t.deck = 300;
    const double stand[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 51, 1};
    fake::Atom* person = fake::make(4, 3, world, stand);

    game::WorldNav nav;
    game::Buildings bds;
    nav.setBuildings(&bds);
    nav.setGameForTest(fake::game());
    nav.setFrameContext(&t, person);
    for (int frame = 0; frame < 4000; ++frame)
        nav.refreshWorldLive(world, person, frame * 0.016);
    nav.onWorldFrame(world, id);

    OsmCityInfo ci = {};
    ci.size = sizeof ci;
    CHECK(nav.cityInfo(&ci) == 1);
    CHECK(ci.capitol_id == 9000 && ci.residents == 32000);
    CHECK(ci.has_air == 1); // every building says 0
    CHECK(nav.summary() == QStringLiteral("ring section, 940 buildings, city found, 32000 residents"));
    QVector<OsmBuildingInfo> out(256);
    CHECK(nav.cityBuildings(out.data(), sizeof(OsmBuildingInfo), 256) == 256);
    int lights = 0, close = 0, decks = 0;
    for (const OsmBuildingInfo& b : qAsConst(out)) {
        lights += b.industry_type == 13;
        close += b.industry_type == 1 && b.transform[3] < 100.f + 90.f * 255.f;
        if (b.industry_type == 36) {
            ++decks;
            CHECK(b.platform_id == 500 && b.handle == bds.findHandle(deck) && b.handle != 0);
        }
        CHECK(nearF(b.hull_min[0], -30.f) && nearF(b.hull_max[1], 30.f) && nearF(b.site_max[0], 40.f));
    }
    CHECK(lights == 0 && decks == 1 && close >= 254);

    OsmWorldFrame wf = {};
    wf.size = sizeof wf;
    CHECK(nav.worldFrame(&wf) == 1 && wf.world_kind == 2 && wf.world_id == 77 && std::fabs(wf.radius_ft - fake::kAu) < 2.0);

    // The ground, asked from 20 ft above it: the place on it, not the place asked from; and not the bridge 40 ft up.
    OsmSurfaceSample ss = {};
    ss.size = sizeof ss;
    const float above[3] = {5000.f, 3000.f, 70.f};
    CHECK(nav.worldSurfaceSample(above, 51.f, 0, &ss) == 1);
    CHECK(nearF(ss.alt_msl, 50.f) && ss.surface_kind == OSM_SURFACE_TERRAIN && ss.platform_id == 0);
    const double on[3] = {double(ss.surface_xyz[0]), double(ss.surface_xyz[1]), double(ss.surface_xyz[2])};
    CHECK(std::fabs(game::WorldShape{2u, fake::kAu}.altitudeMsl(on) - 50.0) < 0.3);
    CHECK(t.floorAsks == 0); // no building's faces are searched for a place beside them all

    // The deck of a platform, from its own altitude and with its id.
    const float onDeck[3] = {0.f, 400.f, 350.f};
    CHECK(nav.worldSurfaceSample(onDeck, 350.f, 500, &ss) == 1);
    CHECK(nearF(ss.alt_msl, 350.f, 0.05f) && ss.surface_kind == OSM_SURFACE_PLATFORM && ss.platform_id == 500);

    // A building deleted since the last list is left alone.
    t.ids.remove(500);
    t.floorAsks = 0;
    CHECK(nav.worldSurfaceSample(onDeck, 350.f, 0, &ss) == 1 && t.floorAsks == 0 && nearF(ss.alt_msl, 50.f));

    // Outside the drawing of a scene nothing of the game is asked; without a world nothing is left of it.
    nav.setFrameContext(nullptr, nullptr);
    CHECK(nav.worldSurfaceSample(onDeck, 350.f, 0, &ss) == 0);
    nav.refreshWorldLive(nullptr, person, 100.0);
    CHECK(nav.cityInfo(&ci) == 0 && nav.cityBuildings(nullptr, 0, 0) == 0 && nav.summary().isEmpty());
    fake::town = nullptr;
}

TEST(h2_outdoor_air_is_the_worlds)
{
    for (bool breathable : {true, false}) {
        fake::Town t;
        fake::town = &t;
        t.breathable = breathable;
        const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const double stand[16] = {0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 21000, 0, 0, 1};
        for (int kind : {1, 2}) { // a globe, a gas giant
            t.children.clear();
            fake::Atom* world = fake::make(kind, 77u + uint32_t(kind), nullptr, id);
            fake::Atom* bd = fake::building(world, 9000, 0, 0, 0, 123, 5, 40);
            std::memcpy(bd->bytes + fake::places().atomPosMatrix, stand, sizeof stand);
            bd->at<quint8>(fake::places().bdHasAir) = breathable ? 0 : 1; // the city's store of air
            fake::Atom* person = fake::make(4, 3, world, stand);
            game::WorldNav nav;
            nav.setGameForTest(fake::game());
            nav.setFrameContext(&t, person);
            nav.refreshWorldLive(world, person, 1.0);
            OsmCityInfo ci = {};
            ci.size = sizeof ci;
            CHECK(nav.cityInfo(&ci) == 1);
            CHECK(ci.has_air == (kind == 1 && breathable ? 1u : 0u));
        }
        fake::town = nullptr;
    }
}

TEST(h2_city_is_the_one_around_the_player)
{
    const auto b = [](uint32_t id, uint32_t capitol, uint32_t industry, double dist, uint32_t people, bool military = false) {
        game::CityMember m;
        m.atomId = id;
        m.capitolId = capitol;
        m.industry = industry;
        m.distFt = dist;
        m.population = people;
        m.military = military;
        return m;
    };
    // Another city's capitol earlier in the list, a guard tower at hand.
    const game::CityPick here = game::WorldNav::pickCity({b(1, 1, 123, 90000, 700), b(5, 0, 128, 10, 0, true), b(2, 2, 123, 4000, 1), b(3, 2, 1, 60, 30)});
    CHECK(here.capitolId == 2 && here.anchor == 2 && here.residents == 31);
    const game::CityPick base = game::WorldNav::pickCity({b(3, 2, 1, 4000, 30), b(5, 0, 128, 10, 2, true), b(6, 0, 28, 900, 8, true)});
    CHECK(base.capitolId == 0 && base.anchor == 2 && base.residents == 10 && base.military);
    CHECK(game::WorldNav::pickCity({b(3, 2, 1, 6000, 30)}).anchor == -1);
}

TEST(h2_ship_floor_walker_rooms_and_spots)
{
    fake::Town t;
    fake::town = &t;
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    fake::Atom* ship = fake::make(4, 40, nullptr, id);
    game::WorldNav::Game g = fake::game();
    static QHash<quint16, const void*> parts;
    g.scLockDesign = [](const void*) -> const void* { return fake::town; };
    g.scUnlockDesign = [](const void*) {};
    g.scDesignParts = [](const void*) -> const void* { return &parts; };
    g.scPartsRoomVoidContainingLoc = [](const void*, const void*) { return quint16(0); };
    g.scFloorHt = [](const void*, const void* at, const void*, double* height, bool*, bool*, void* n, bool, const void*) {
        *height = static_cast<const fake::Point*>(at)->z - 2.0;
        static_cast<fake::Point*>(n)->z = 1.0;
        return true;
    };
    g.scIsPathBlocked = [](const void*, const void*, const void*, void*, void*, const void* who) {
        fake::town->blockedFor = who;
        return fake::town->pathHit;
    };
    game::WorldNav nav;
    nav.setGameForTest(g);
    nav.setFrameContext(&t, ship);
    nav.refreshShipLive(7, ship, true, 0, 1.0);
    OsmFloorSample fs = {};
    fs.size = sizeof fs;
    const float at[3] = {1.f, 1.f, 5.f}, up[3] = {0.f, 0.f, 1.f};
    CHECK(nav.shipFloorSample(7, at, up, &fs) == 1);
    CHECK(nearF(fs.floor_z, 2.f) && t.blockedFor == ship);
    t.pathHit = true;
    CHECK(nav.shipFloorSample(7, at, up, &fs) == 0);
    nav.refreshShipLive(7, ship, false, 0, 2.0); // gone ashore: nothing of a foreign ship is told any more
    CHECK(nav.shipFloorSample(7, at, up, &fs) == 0);

    for (int berth : {46, 47, 48, 49, 50}) {
        const OsmWalkSpot s = game::makeSpotForPart(1, uint32_t(berth), 0, {0, 0, 0}, {0, 1, 0});
        CHECK(s.spot_kind == OSM_SPOT_BERTH && s.berth_type == uint32_t(berth));
    }
    for (int station : {20, 39, 57})
        CHECK(game::spotKindForPart(station) == OSM_SPOT_STATION);
    CHECK(game::spotKindForPart(1) == OSM_SPOT_GENERIC && game::spotKindForPart(92) == OSM_SPOT_ITEM && game::spotKindForPart(76) == OSM_SPOT_VEHICLE_BAY);
    fake::town = nullptr;
}

TEST(h2_building_handles_go_by_atom_and_road_kinds_by_structure)
{
    uint32_t flags = 0u;
    CHECK(game::WorldNav::classifyRoadFeature(23, false, false, &flags) && flags == 1u); // concrete bridge
    CHECK(game::WorldNav::classifyRoadFeature(24, false, false, &flags) && flags == 2u); // asphalt tunnel
    CHECK(!game::WorldNav::isPavement(28) && game::WorldNav::isPavement(0));
}

TEST(h2_off_thread_and_stale_atom_guard)
{
    fake::Town t;
    fake::town = &t;
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    fake::Atom* ship = fake::make(4, 41, nullptr, id);
    fake::Atom* world = fake::make(0, 78, nullptr, id);
    const double stand[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 51, 1};
    fake::Atom* person = fake::make(4, 4, world, stand);
    fake::building(world, 501, 0, 400, 50, 36, 0, 330);

    static int scFloorCalls = 0;
    static int terrainCalls = 0;
    scFloorCalls = 0;
    terrainCalls = 0;
    static QHash<quint16, const void*> parts;

    game::WorldNav::Game g = fake::game();
    g.scLockDesign = [](const void*) -> const void* { return fake::town; };
    g.scUnlockDesign = [](const void*) {};
    g.scDesignParts = [](const void*) -> const void* { return &parts; };
    g.scFloorHt = [](const void*, const void* at, const void*, double* height, bool*, bool*, void* n, bool, const void*) {
        ++scFloorCalls;
        *height = static_cast<const fake::Point*>(at)->z - 2.0;
        static_cast<fake::Point*>(n)->z = 1.0;
        return true;
    };
    g.worldTerrainAltMslPave = [](const void*, const game::WorldNav::AuGlobeLL*, bool*, int*, bool*, bool*, int* pave, uint32_t*, double*, uint32_t*, double*) {
        ++terrainCalls;
        *pave = 28;
        return 50.0;
    };

    game::WorldNav nav;
    nav.setGameForTest(g);
    nav.setFrameContext(&t, ship);
    nav.refreshShipLive(8, ship, true, 0, 1.0);
    nav.setFrameContext(&t, person);
    nav.refreshWorldLive(world, person, 1.0);

    OsmFloorSample fs = {};
    fs.size = sizeof fs;
    OsmSurfaceSample ss = {};
    ss.size = sizeof ss;
    const float atShip[3] = {1.f, 1.f, 5.f}, up[3] = {0.f, 0.f, 1.f};
    const float atWorld[3] = {0.f, 400.f, 60.f};

    // Off-frame / off-thread (setFrameContext(nullptr, nullptr)): neither live ship nor world queries may dereference game atoms.
    nav.setFrameContext(nullptr, nullptr);
    CHECK(nav.shipFloorSample(8, atShip, up, &fs) == 0);
    CHECK(nav.worldSurfaceSample(atWorld, 51.f, 0, &ss) == 0);
    CHECK(scFloorCalls == 0 && terrainCalls == 0 && t.floorAsks == 0);

    // Even inside a frame, a ship atom removed from FindIdRecursive is never dereferenced.
    nav.setFrameContext(&t, ship);
    t.ids.remove(41);
    CHECK(nav.shipFloorSample(8, atShip, up, &fs) == 0);
    CHECK(scFloorCalls == 0);

    fake::town = nullptr;
}

TEST(h2_world_sunlight_sun_state_fog_and_coordinated_time)
{
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    // 1. Globe sun elevation & phase at equator (player at +X, up = +X, east = +Y).
    const game::WorldShape globe{1u, 20997.0, 0};
    const double eq[3] = {20997.0, 0.0, 0.0};
    double starMat[16] = {};
    float elev = 0.f, phase = 0.f;
    // Noon: sun at +X (overhead).
    makeTranslateMatrix(starMat, 1e8, 0.0, 0.0);
    game::WorldNav::computeSunState(globe, eq, id, starMat, 0.0, &elev, &phase);
    CHECK(nearF(elev, float(fake::kPi * 0.5), 1e-3f) && nearF(phase, 0.5f, 1e-3f));
    // Sunrise: sun at +Y (east).
    makeTranslateMatrix(starMat, 0.0, 1e8, 0.0);
    game::WorldNav::computeSunState(globe, eq, id, starMat, 0.0, &elev, &phase);
    CHECK(nearF(elev, 0.f, 1e-3f) && nearF(phase, 0.25f, 1e-3f));
    // Sunset: sun at -Y (west).
    makeTranslateMatrix(starMat, 0.0, -1e8, 0.0);
    game::WorldNav::computeSunState(globe, eq, id, starMat, 0.0, &elev, &phase);
    CHECK(nearF(elev, 0.f, 1e-3f) && nearF(phase, 0.75f, 1e-3f));
    // Midnight: sun at -X (nadir).
    makeTranslateMatrix(starMat, -1e8, 0.0, 0.0);
    game::WorldNav::computeSunState(globe, eq, id, starMat, 0.0, &elev, &phase);
    CHECK(nearF(elev, float(-fake::kPi * 0.5), 1e-3f) && phase <= 0.002f && phase > 0.f);

    // 2. Ring section shadow-panel cycle: 64 sections, section at angle 0 (star at (0, 0, kAu) in ring-local coords).
    const game::WorldShape ring{2u, fake::kAu, 64};
    const double ringOrigin[3] = {0.0, 0.0, 0.0};
    // Ring section origin is at (kAu, 0, 0) in star space, star at (0, 0, 0).
    // World-to-sys matrix: col0 = (0, 1, 0), col1 = (0, 0, 1), col2 = (-1, 0, 0), t = (kAu, 0, 0).
    // Then sunLocal = R^T * (-kAu, 0, 0) = (0, 0, kAu), orgx = kAu, orgy = 0 -> angleToSection = 0.
    const double ringWorldEnv[16] = {0, 1, 0, 0,  0, 0, 1, 0,  -1, 0, 0, 0,  fake::kAu, 0, 0, 1};
    const double secAng = (2.0 * fake::kPi) / 64.0;
    // shadowAngle = ringRot + 0 + secAng/4; theta = -shadowAngle * 64.
    // Noon (theta = -3*pi/2 ≡ +pi/2): ringRot = +secAng/2 -> shadowAngle = 3*secAng/4 -> theta = -3*pi/2 -> sin = +1, phase = 0.5.
    game::WorldNav::computeSunState(ring, ringOrigin, ringWorldEnv, id, secAng * 0.5, &elev, &phase);
    CHECK(elev > 1.5f && nearF(phase, 0.5f, 1e-3f));
    // Midnight (theta = -pi/2): ringRot = 0 -> shadowAngle = secAng/4 -> theta = -pi/2 -> sin = -1, phase = ~0.001.
    game::WorldNav::computeSunState(ring, ringOrigin, ringWorldEnv, id, 0.0, &elev, &phase);
    CHECK(elev < -1.5f && phase <= 0.002f && phase > 0.f);

    // 3. Live refreshWorldLive exposes worldSunlight(), fog/ambient in OsmWorldFrame, and uses CoordinatedTime skew for wxHazardAt.
    fake::Town t;
    fake::town = &t;
    fake::Atom* world = fake::make(0, 79, nullptr, id);
    fake::building(world, 9001, 0, 0, 50, 123, 10, 40);
    const double stand[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 51, 1};
    fake::Atom* person = fake::make(4, 5, world, stand);

    alignas(16) static char fakeAuGlobal[0x300] = {};
    const qint64 skewMs = 123456789LL;
    std::memcpy(fakeAuGlobal + fake::places().auGlobalServerSkew, &skewMs, sizeof skewMs);
    static const void* auGlobalPtrVal = fakeAuGlobal;
    static qint64 seenHazardMs = 0;
    static float testSun = 0.35f;
    static double testRingRot = 0.0;
    seenHazardMs = 0;
    testSun = 0.35f;
    testRingRot = secAng * 0.5;

    game::WorldNav::Game g = fake::game();
    g.auGlobalPtr = &auGlobalPtrVal;
    g.ringQuerySunlight = [](const void*, const void*) { return testSun; };
    g.findStar = [](const void*) -> const void* { return &auGlobalPtrVal; };
    g.envTransform = [](void* sret, const void* atom) {
        std::memset(sret, 0, 264);
        if (atom == &auGlobalPtrVal) {
            const double ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            std::memcpy(sret, ident, sizeof ident);
        } else {
            const double rw[16] = {0, 1, 0, 0,  0, 0, 1, 0,  -1, 0, 0, 0,  fake::kAu, 0, 0, 1};
            std::memcpy(sret, rw, sizeof rw);
        }
    };
    g.ringCalcAngleOfRotation = [](const void*) { return testRingRot; };
    g.worldSceneRenderParams = [](const void*, const void*, float* ar, float* ag, float* ab, float* fd, float* fr, float* fg, float* fb, bool, bool* sb) {
        *ar = 0.2f; *ag = 0.25f; *ab = 0.3f;
        *fd = 0.004f; *fr = 0.5f; *fg = 0.6f; *fb = 0.7f;
        *sb = false;
    };
    g.wxHazardAt = [](const void*, qint64 nowMs, float* intensity, bool* active) {
        seenHazardMs = nowMs;
        *intensity = 0.8f;
        *active = true;
        return 3;
    };

    game::WorldNav nav;
    nav.setGameForTest(g);
    nav.setFrameContext(&t, person);
    CHECK(nearF(nav.worldSunlight(), 1.f)); // default before entering world
    const qint64 beforeMs = QDateTime::currentMSecsSinceEpoch();
    nav.refreshWorldLive(world, person, 1.0);
    nav.onWorldFrame(world, id);
    const qint64 afterMs = QDateTime::currentMSecsSinceEpoch();

    CHECK(nearF(nav.worldSunlight(), 0.35f));
    CHECK(seenHazardMs >= beforeMs + skewMs - 500 && seenHazardMs <= afterMs + skewMs + 500);

    OsmWorldFrame wf = {};
    wf.size = sizeof wf;
    CHECK(nav.worldFrame(&wf) == 1);
    CHECK(wf.utc_s > 0.f && wf.utc_s < 86400.f);
    CHECK(nearF(wf.sun_phase, 0.5f, 1e-3f));
    CHECK(nearF(wf.ambient_rgb[0], 0.2f) && nearF(wf.ambient_rgb[1], 0.25f) && nearF(wf.ambient_rgb[2], 0.3f));
    CHECK(nearF(wf.fog_density, 0.004f) && nearF(wf.fog_rgb[0], 0.5f) && nearF(wf.fog_rgb[1], 0.6f) && nearF(wf.fog_rgb[2], 0.7f));

    OsmCityInfo ci = {};
    ci.size = sizeof ci;
    CHECK(nav.cityInfo(&ci) == 1);
    CHECK(nearF(ci.sun_level, 0.35f) && ci.sun_elev_rad > 1.5f && ci.hazard_kind == 3u);

    // Leaving world resets sunlight to 1.0.
    nav.refreshWorldLive(nullptr, person, 2.0);
    CHECK(nearF(nav.worldSunlight(), 1.f));
    fake::town = nullptr;
}

TEST(lane_a_scene_lights_extraction_sorting_and_clamping)
{
    struct TestSceneSun
    {
        float dirEye[3] = {0.f, 0.f, 1.f};
        float color[3] = {1.f, 1.f, 1.f};
    };
    struct TestSceneLight
    {
        float posEye[3] = {0.f, 0.f, 0.f};
        float color[3] = {1.f, 1.f, 1.f};
        float kL = 0.01f;
        float kQ = 0.001f;
        float dirEye[3] = {0.f, 1.f, 0.f};
        float cosInner = -2.f;
        float cosOuter = -2.f;
    };
    struct TestSceneLights
    {
        bool valid = false;
        float ambient = 0.1f;
        uint32_t sunCount = 0;
        TestSceneSun suns[3];
        uint32_t lightCount = 0;
        TestSceneLight lights[8];
    };

    // Null lists with NaN ambient clamp cleanly and mark valid.
    TestSceneLights out;
    game::extractSceneLights(nullptr, nullptr, std::numeric_limits<float>::quiet_NaN(), &out);
    CHECK(out.valid && nearF(out.ambient, 0.1f) && out.sunCount == 0u && out.lightCount == 0u);

    // Build fake Qt 5 QList<AuGLSunRaw> and QList<AuGLLightRaw>.
    auto makeListData = [](const std::vector<void*>& ptrs) {
        std::vector<char> buf(offsetof(game::RawQListDataHeader, array) + ptrs.size() * sizeof(void*), 0);
        auto* h = reinterpret_cast<game::RawQListDataHeader*>(buf.data());
        h->ref = 1;
        h->alloc = int(ptrs.size());
        h->begin = 0;
        h->end = int(ptrs.size());
        if (!ptrs.empty())
            std::memcpy(h->array, ptrs.data(), ptrs.size() * sizeof(void*));
        return buf;
    };

    game::AuGLSunRaw sunDisabled = {};
    sunDisabled.enabled = 0;
    sunDisabled.attenuation = 1e-22f;
    sunDisabled.r = 1.f;
    sunDisabled.locX = 1e11f;

    // Real astronomical star: dist = 5e11 ft, atten = 8e-24 -> denom = 8e-24 * 2.5e23 = 2.0 -> irr = 0.5.
    game::AuGLSunRaw sunAstro = {};
    sunAstro.enabled = 1;
    sunAstro.attenuation = 8e-24f;
    sunAstro.r = 1.0f; sunAstro.g = 0.8f; sunAstro.b = 0.6f;
    sunAstro.locX = 3e11f; sunAstro.locY = 4e11f; sunAstro.locZ = 0.f;

    // Bright star exceeding 1.2 irradiance -> capped at 1.2 (DaStar::SunMaxLight()) preserving chromaticity.
    game::AuGLSunRaw sunBright = {};
    sunBright.enabled = 1;
    sunBright.attenuation = 0.25f;
    sunBright.r = 1.0f; sunBright.g = 0.5f; sunBright.b = 0.25f;
    sunBright.locZ = 1.0f; // denom = 0.25 -> raw irr = 4.0 -> capped 1.2

    // Zero-attenuation sun skipped.
    game::AuGLSunRaw sunZeroAtten = sunBright;
    sunZeroAtten.attenuation = 0.f;

    auto sunData = makeListData({&sunDisabled, &sunAstro, &sunZeroAtten, &sunBright});
    const void* sunListPtr = sunData.data();

    std::vector<game::AuGLLightRaw> rawLights(14);
    for (size_t i = 0; i < 12; ++i) {
        auto& l = rawLights[i];
        l.enabled = 1;
        l.kL = 0.05f;
        l.kQ = 0.002f;
        l.r = 0.9f; l.g = 0.7f; l.b = 0.4f;
        l.pos[0] = double(120 - int(i) * 10); // distances 120, 110, ..., 10
        l.dir[0] = 3.0; l.dir[1] = 4.0; l.dir[2] = 0.0;
        l.cosInner = 0.8f;
        l.cosOuter = 0.5f;
    }
    rawLights[12].enabled = 1; // zero color -> rejected
    rawLights[12].kL = 0.1f;
    rawLights[12].pos[0] = 1.0;
    rawLights[13].enabled = 1; // zero attenuation -> rejected
    rawLights[13].r = 1.0f;
    rawLights[13].pos[0] = 0.5;

    std::vector<void*> lightPtrs;
    for (auto& l : rawLights)
        lightPtrs.push_back(&l);
    auto lightData = makeListData(lightPtrs);
    const void* lightListPtr = lightData.data();

    game::extractSceneLights(&sunListPtr, &lightListPtr, 1.8f, &out);
    CHECK(out.valid && nearF(out.ambient, 1.0f));
    CHECK(out.sunCount == 2u);
    CHECK(nearF(out.suns[0].dirEye[0], 0.6f) && nearF(out.suns[0].dirEye[1], 0.8f) && nearF(out.suns[0].dirEye[2], 0.f));
    CHECK(nearF(out.suns[0].color[0], 0.5f) && nearF(out.suns[0].color[1], 0.4f) && nearF(out.suns[0].color[2], 0.3f));
    CHECK(nearF(out.suns[1].dirEye[2], 1.f));
    CHECK(nearF(out.suns[1].color[0], 1.2f) && nearF(out.suns[1].color[1], 0.6f) && nearF(out.suns[1].color[2], 0.3f));

    CHECK(out.lightCount == 8u);
    // Closest 8 lights should be posX = 10, 20, ..., 80 with normalized spot direction (0.6, 0.8, 0.0).
    for (uint32_t i = 0; i < out.lightCount; ++i) {
        CHECK(nearF(out.lights[i].posEye[0], float((i + 1u) * 10u)));
        CHECK(nearF(out.lights[i].dirEye[0], 0.6f) && nearF(out.lights[i].dirEye[1], 0.8f));
        CHECK(nearF(out.lights[i].cosInner, 0.8f) && nearF(out.lights[i].cosOuter, 0.5f));
    }
}

TEST(lane_a_multispecies_city_and_dhdna_cache)
{
    // 1. DhDNA_ key decoding (28 bytes = 4-byte BE length 0x18 + 24 raw bytes).
    QByteArray rawDna(24, '\0');
    for (int i = 0; i < 24; ++i)
        rawDna[i] = char(i + 1);
    QByteArray validKey;
    validKey.append("\x00\x00\x00\x18", 4);
    validKey.append(rawDna);
    CHECK(game::WorldNav::extractDhDnaFromSpeciesKey(validKey) == rawDna);

    QByteArray badPrefix = validKey;
    badPrefix[3] = char(0x20);
    CHECK(game::WorldNav::extractDhDnaFromSpeciesKey(badPrefix).isEmpty());
    CHECK(game::WorldNav::extractDhDnaFromSpeciesKey(rawDna).isEmpty());

    // 2. Resident species weighting & 63-byte truncation safety.
    CHECK(game::WorldNav::formatResidentSpeciesWeights({}).isEmpty());
    CHECK(game::WorldNav::formatResidentSpeciesWeights({{QStringLiteral("Human"), 500u}}) == QStringLiteral("Human"));
    CHECK(game::WorldNav::formatResidentSpeciesWeights({
              {QStringLiteral("Beta"), 300u},
              {QStringLiteral("Alpha"), 700u},
          }) == QStringLiteral("Alpha=70;Beta=30"));
    CHECK(game::WorldNav::formatResidentSpeciesWeights({
              {QStringLiteral("Alpha"), 1u},
              {QStringLiteral("Beta"), 1u},
              {QStringLiteral("Gamma"), 1u},
          }) == QStringLiteral("Alpha=34;Beta=33;Gamma=33"));
    // Duplicate entries merged cleanly.
    CHECK(game::WorldNav::formatResidentSpeciesWeights({
              {QStringLiteral("Alpha"), 40u},
              {QStringLiteral("Beta"), 40u},
              {QStringLiteral("Alpha"), 20u},
          }) == QStringLiteral("Alpha=60;Beta=40"));
    // Long names exceeding 63 bytes with =NN fall back to unweighted "Name1;Name2" without splitting mid-word.
    const QString longA(30, QLatin1Char('A'));
    const QString longB(30, QLatin1Char('B'));
    const QString fallback = game::WorldNav::formatResidentSpeciesWeights({{longA, 70u}, {longB, 30u}});
    CHECK(fallback == longA + QLatin1Char(';') + longB);
    CHECK(fallback.toUtf8().size() <= 63);

    // 3. Live multi-species city scan & DhDNA cache lookup (cleared on leaving world).
    struct FakeAuSpecies
    {
        quintptr vptr = 0;
        QByteArray key;
    };
    static_assert(sizeof(FakeAuSpecies) == 16, "AuSpecies size mismatch");
    static_assert(offsetof(FakeAuSpecies, key) == 8, "AuSpecies::m_Key offset mismatch");

    fake::Town t;
    fake::town = &t;
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    fake::Atom* world = fake::make(0, 88, nullptr, id);
    fake::Atom* bCap = fake::building(world, 9000, 0, 0, 50, 123, 0, 40);
    fake::Atom* bA = fake::building(world, 9001, 40, 0, 50, 1, 700, 40);
    fake::Atom* bB = fake::building(world, 9002, 80, 0, 50, 1, 200, 40);
    fake::Atom* bC = fake::building(world, 9003, 120, 0, 50, 1, 100, 40);
    const double stand[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 51, 1};
    fake::Atom* person = fake::make(4, 9, world, stand);

    static QByteArray dnaA(24, '\x11');
    static QByteArray dnaB(24, '\x22');
    static QByteArray keyA, keyB, keyBad;
    keyA = QByteArray("\x00\x00\x00\x18", 4) + dnaA;
    keyB = QByteArray("\x00\x00\x00\x18", 4) + dnaB;
    keyBad = QByteArray("bad");
    static const void* sCap = bCap;
    static const void* sA = bA;
    static const void* sB = bB;
    static const void* sC = bC;
    (void)sCap;

    game::WorldNav::Game g = fake::game();
    g.bdResidentSpecies = [](void* sret, const void* bd) {
        auto* sp = new (sret) FakeAuSpecies();
        if (bd == sA)
            sp->key = keyA;
        else if (bd == sB)
            sp->key = keyB;
        else if (bd == sC)
            sp->key = keyBad;
        else
            sp->key = keyA;
    };
    g.speciesName = [](QString* sret, const void* spPtr) {
        const auto* sp = static_cast<const FakeAuSpecies*>(spPtr);
        QString n = QStringLiteral("Terran");
        if (sp->key == keyB)
            n = QStringLiteral("Kestrel");
        else if (sp->key == keyBad)
            n = QStringLiteral("UnknownBio");
        new (sret) QString(n);
    };
    g.speciesDestroy = [](void* spPtr) {
        static_cast<FakeAuSpecies*>(spPtr)->~FakeAuSpecies();
    };

    game::WorldNav nav;
    nav.setGameForTest(g);
    nav.setFrameContext(&t, person);
    nav.refreshWorldLive(world, person, 1.0);

    OsmCityInfo ci = {};
    ci.size = sizeof(ci);
    CHECK(nav.cityInfo(&ci) == 1);
    CHECK(std::strcmp(ci.resident_species, "Terran=70;Kestrel=20;UnknownBio=10") == 0);

    QByteArray outDna;
    CHECK(nav.lookupSpeciesDna(QStringLiteral("terran"), &outDna) && outDna == dnaA);
    CHECK(nav.lookupSpeciesDna(QStringLiteral("KESTREL"), &outDna) && outDna == dnaB);
    CHECK(!nav.lookupSpeciesDna(QStringLiteral("UnknownBio"), &outDna));
    CHECK(!nav.lookupSpeciesDna(QStringLiteral("Missing"), &outDna));

    // Leaving world clears cached DhDNA entries.
    nav.refreshWorldLive(nullptr, person, 2.0);
    CHECK(!nav.lookupSpeciesDna(QStringLiteral("terran"), &outDna));
    fake::town = nullptr;
}

TEST(live_fix1_city_population_fallback_and_summary_species)
{
    struct FakeAuSpecies
    {
        quintptr vptr = 0;
        QByteArray key;
    };

    fake::Town t;
    fake::town = &t;
    const Offsets& o = fake::places();
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    fake::Atom* world = fake::make(0, 89, nullptr, id);
    fake::Atom* bCap = fake::building(world, 9000, 0, 0, 50, 123, 0, 40);
    // Transient-only population building: residents == 0, bdPopulation() == 300.
    fake::Atom* bPopOnly = fake::building(world, 9001, 40, 0, 50, 1, 0, 40);
    // Regular residential building: residents == 700, bdPopulation() == 700.
    fake::Atom* bRes = fake::building(world, 9002, 80, 0, 50, 1, 700, 40);
    const double stand[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 51, 1};
    fake::Atom* person = fake::make(4, 10, world, stand);

    static QByteArray keyFly, keyChud;
    keyFly = QByteArray("\x00\x00\x00\x18", 4) + QByteArray(24, '\x31');
    keyChud = QByteArray("\x00\x00\x00\x18", 4) + QByteArray(24, '\x32');
    static const void* sCap = bCap;
    static const void* sPopOnly = bPopOnly;
    static const void* sRes = bRes;
    static bool zeroAllPop = false;
    zeroAllPop = false;

    game::WorldNav::Game g = fake::game();
    g.bdPopulation = [](const void* bd) -> uint32_t {
        if (zeroAllPop)
            return 0u;
        if (bd == sPopOnly)
            return 300u;
        if (bd == sRes)
            return 700u;
        return 0u;
    };
    g.bdResidentSpecies = [](void* sret, const void* bd) {
        auto* sp = new (sret) FakeAuSpecies();
        sp->key = (bd == sPopOnly) ? keyChud : keyFly;
    };
    g.speciesName = [](QString* sret, const void* spPtr) {
        const auto* sp = static_cast<const FakeAuSpecies*>(spPtr);
        new (sret) QString(sp->key == keyChud ? QStringLiteral("Chudlet") : QStringLiteral("Flycanthrope"));
    };
    g.speciesDestroy = [](void* spPtr) {
        static_cast<FakeAuSpecies*>(spPtr)->~FakeAuSpecies();
    };

    // 1. Building with residents == 0 but bdPopulation() == 300 contributes weight 300 -> 70/30 mix and appears in summary().
    {
        game::WorldNav nav;
        nav.setGameForTest(g);
        nav.setFrameContext(&t, person);
        nav.refreshWorldLive(world, person, 1.0);
        OsmCityInfo ci = {};
        ci.size = sizeof(ci);
        CHECK(nav.cityInfo(&ci) == 1);
        CHECK(std::strcmp(ci.resident_species, "Flycanthrope=70;Chudlet=30") == 0);
        CHECK(nav.summary().endsWith(QStringLiteral("(Flycanthrope=70;Chudlet=30)")));
    }

    // 2. When all buildings have residents == 0 and population == 0, fallback samples all non-under-construction
    //    city buildings (weight 1 each) and skips under-construction buildings and street furniture.
    bRes->at<quint16>(o.bdResidents) = 0;
    zeroAllPop = true;
    // Add an under-construction building and a street light that must NOT skew the fallback mix.
    fake::Atom* bUnder = fake::building(world, 9003, 120, 0, 50, 1, 0, 40);
    bUnder->at<const void*>(o.bdConstructPtr) = sCap;
    fake::building(world, 9004, 140, 0, 50, 13, 0, 12); // street light
    {
        game::WorldNav nav;
        nav.setGameForTest(g);
        nav.setFrameContext(&t, person);
        nav.refreshWorldLive(world, person, 1.0);
        OsmCityInfo ci = {};
        ci.size = sizeof(ci);
        CHECK(nav.cityInfo(&ci) == 1);
        // 3 active non-furniture buildings: bCap (Fly), bRes (Fly), bPopOnly (Chud) -> 67/33.
        CHECK(std::strcmp(ci.resident_species, "Flycanthrope=67;Chudlet=33") == 0);
        CHECK(nav.summary().endsWith(QStringLiteral("(Flycanthrope=67;Chudlet=33)")));
    }

    // 3. Unnamed species: AuSpecies::Name() returns "", while AuSpecies::NameOrDesc() returns description
    //    (e.g. "Aerial Omnivorous Reptilian") and caches its exact 24-byte DhDNA.
    bRes->at<quint16>(o.bdResidents) = 12506;
    bPopOnly->at<quint16>(o.bdResidents) = 20200;
    zeroAllPop = false;
    g.bdPopulation = [](const void* bd) -> uint32_t {
        if (bd == sPopOnly)
            return 20200u;
        if (bd == sRes)
            return 12506u;
        return 0u;
    };
    g.speciesName = [](QString* sret, const void* sp) {
        const auto* fs = static_cast<const FakeAuSpecies*>(sp);
        new (sret) QString(fs->key == keyFly ? QStringLiteral("Flycanthrope") : QString());
    };
    g.speciesNameOrDesc = [](QString* sret, const void* sp) {
        const auto* fs = static_cast<const FakeAuSpecies*>(sp);
        new (sret) QString(fs->key == keyFly ? QStringLiteral("Flycanthrope")
                                             : QStringLiteral("Aerial Omnivorous Reptilian"));
    };
    {
        game::WorldNav nav;
        nav.setGameForTest(g);
        nav.setFrameContext(&t, person);
        nav.refreshWorldLive(world, person, 2.0);
        OsmCityInfo ci = {};
        ci.size = sizeof(ci);
        CHECK(nav.cityInfo(&ci) == 1);
        CHECK(std::strcmp(ci.resident_species, "Aerial Omnivorous Reptilian=62;Flycanthrope=38") == 0);
        QByteArray dnaOut;
        CHECK(nav.lookupSpeciesDna(QStringLiteral("Aerial Omnivorous Reptilian"), &dnaOut));
        CHECK(dnaOut.size() == 24 && dnaOut[0] == '\x32');
    }

    fake::town = nullptr;
}

TEST(live_fix2_ship_crew_species_dhdna_and_host_dominant_species)
{
    // 1. Pure helper applyCrewSpeciesToRoster populates species_key and computes weighted dominantSpecies.
    {
        QVector<OsmRosterEntry> roster(2);
        roster[0] = {};
        roster[0].berth_id = 1u;
        roster[0].occ_id = 501u;
        roster[1] = {};
        roster[1].berth_id = 2u;
        roster[1].occ_id = 502u;
        const QString dom = game::WorldNav::applyCrewSpeciesToRoster(&roster, {
            {501u, QStringLiteral("Flycanthrope")},
            {502u, QStringLiteral("Chudlet")},
            {503u, QStringLiteral("Flycanthrope")},
        });
        CHECK(std::strcmp(roster[0].species_key, "Flycanthrope") == 0);
        CHECK(std::strcmp(roster[1].species_key, "Chudlet") == 0);
        CHECK(dom == QStringLiteral("Flycanthrope=67;Chudlet=33"));
    }

    // 2. Full refreshShipLive path: DaNpc subatoms -> roster species_key, shipDominantSpecies, 24-byte DhDNA cache,
    //    Host::shipState fallback, and space refreshWorldLive(nullptr) preservation.
    struct FakeAuSpecies
    {
        quintptr vptr = 0;
        QByteArray key;
    };
    struct FakeRosterEntry
    {
        quintptr vptr = 0;
        uint32_t berthId = 0;
        uint32_t occId = 0;
        QString occName;
        int type = 0;
        uint32_t pad = 0;
    };
    struct FakeListData
    {
        int ref = 1;
        int alloc = 4;
        int begin = 0;
        int end = 2;
        void* array[2] = {};
    };

    fake::Town t;
    fake::town = &t;
    const Offsets& o = fake::places();
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    fake::Atom* ship = fake::make(4, 700, nullptr, id);

    FakeRosterEntry re0{0, 10u, 801u, QStringLiteral("Pilot A"), 2, 0};
    FakeRosterEntry re1{0, 11u, 802u, QStringLiteral("Eng B"), 3, 0};
    FakeListData ld;
    ld.array[0] = &re0;
    ld.array[1] = &re1;
    ship->at<FakeListData*>(o.vesselRoster + 0x08) = &ld;

    static quintptr npcTable = 0;
    fake::Atom npc1, npc2, npc3, nonNpc;
    npc1.at<quintptr>(0) = quintptr(&npcTable);
    npc1.at<uint32_t>(o.atomId) = 801u;
    npc2.at<quintptr>(0) = quintptr(&npcTable);
    npc2.at<uint32_t>(o.atomId) = 802u;
    npc3.at<quintptr>(0) = quintptr(&npcTable);
    npc3.at<uint32_t>(o.atomId) = 803u;
    nonNpc.at<quintptr>(0) = quintptr(&fake::tables[3]); // building vtable, ignored
    t.children = {&npc1, &npc2, &npc3, &nonNpc};

    static QByteArray dnaFly(24, '\x41');
    static QByteArray dnaChud(24, '\x42');
    static QByteArray keyFly, keyChud;
    keyFly = QByteArray("\x00\x00\x00\x18", 4) + dnaFly;
    keyChud = QByteArray("\x00\x00\x00\x18", 4) + dnaChud;
    static const void* sNpc2 = &npc2;
    static QHash<quint16, const void*> parts;
    static int designLockCount = 0;
    static int fullRebuildCount = 0;
    designLockCount = 0;
    fullRebuildCount = 0;

    game::WorldNav::Game g = fake::game();
    g.npcVtbl = quintptr(&npcTable);
    g.scLockDesign = [](const void*) -> const void* { ++designLockCount; return fake::town; };
    g.scUnlockDesign = [](const void*) {};
    g.scDesignId = [](const void*) -> uint32_t { return 0u; }; // also tests Fix 4 designId == 0 cache hit!
    g.scDesignParts = [](const void*) -> const void* { return &parts; };
    g.scPartsOldPlan = [](const void*) -> const void* { ++fullRebuildCount; return nullptr; };
    g.creatureSpecies = [](void* sret, const void* creature) {
        auto* sp = new (sret) FakeAuSpecies();
        sp->key = (creature == sNpc2) ? keyChud : keyFly;
    };
    g.speciesName = [](QString* sret, const void* spPtr) {
        const auto* sp = static_cast<const FakeAuSpecies*>(spPtr);
        new (sret) QString(sp->key == keyChud ? QStringLiteral("Chudlet") : QStringLiteral("Flycanthrope"));
    };
    g.speciesDestroy = [](void* spPtr) {
        static_cast<FakeAuSpecies*>(spPtr)->~FakeAuSpecies();
    };

    game::WorldNav nav;
    nav.setGameForTest(g);
    nav.setFrameContext(&t, ship);
    nav.refreshShipLive(55u, ship, true, 10u, 1.0);

    OsmRosterEntry roOut[4] = {};
    CHECK(nav.shipRoster(55u, roOut, sizeof(OsmRosterEntry), 4) == 2u);
    CHECK(std::strcmp(roOut[0].species_key, "Flycanthrope") == 0);
    CHECK(std::strcmp(roOut[1].species_key, "Chudlet") == 0);
    CHECK(nav.shipDominantSpecies(55u) == QStringLiteral("Flycanthrope=67;Chudlet=33"));

    QByteArray outDna;
    CHECK(nav.lookupSpeciesDna(QStringLiteral("Flycanthrope"), &outDna) && outDna == dnaFly);
    CHECK(nav.lookupSpeciesDna(QStringLiteral("chudlet"), &outDna) && outDna == dnaChud);

    // Space frame refreshWorldLive(nullptr) MUST NOT wipe ship crew DhDNA cache!
    nav.refreshWorldLive(nullptr, ship, 1.1);
    CHECK(nav.lookupSpeciesDna(QStringLiteral("Flycanthrope"), &outDna) && outDna == dnaFly);

    // Cache hit at t = 1.5 and t = 2.0 (designId == 0, within 2.0s of lastRosterSec) skips full rebuild and preserves species.
    CHECK(fullRebuildCount == 1);
    nav.refreshShipLive(55u, ship, true, 10u, 1.5);
    CHECK(fullRebuildCount == 1);
    CHECK(nav.shipDominantSpecies(55u) == QStringLiteral("Flycanthrope=67;Chudlet=33"));
    nav.refreshShipLive(55u, ship, true, 10u, 2.0);
    CHECK(fullRebuildCount == 1);
    CHECK(nav.shipDominantSpecies(55u) == QStringLiteral("Flycanthrope=67;Chudlet=33"));

    // Host::Calls::shipState populates dominant_species & OSM_HAS_CREW_META from WorldNav when Ships left it empty.
    Binding noGame;
    ship::Ships ships(noGame);
    ship::ShipCopy sc;
    sc.aboard = true;
    sc.state.size = sizeof(OsmShipState);
    sc.state.has = OSM_HAS_NAME;
    std::strcpy(sc.state.name, "SS CrewTest");
    ships.setSnapshotForTest(55u, sc);

    mods::Manifest mf;
    mf.id = QStringLiteral("crew-species-mod");
    mf.uses = mods::UseShip;
    mods::Host::Needs needs;
    needs.ships = &ships;
    needs.worldNav = &nav;
    mods::Host host(mf, std::move(needs));
    OsmShipState st = {};
    st.size = sizeof(st);
    CHECK(host.table()->ship_state(host.table()->self, 55u, &st) == 1);
    CHECK(std::strcmp(st.dominant_species, "Flycanthrope=67;Chudlet=33") == 0);
    CHECK((st.has & OSM_HAS_CREW_META) != 0u);

    // clearShipAboard clears aboard state without touching game locks, gating off foreign ship species/roster.
    const int locksBefore = designLockCount;
    nav.clearShipAboard(55u);
    CHECK(designLockCount == locksBefore);
    CHECK(nav.shipDominantSpecies(55u).isEmpty());
    CHECK(nav.shipRoster(55u, roOut, sizeof(OsmRosterEntry), 4) == 0u);

    fake::town = nullptr;
}

TEST(live_fix3_elevated_and_buried_hull_entrances)
{
    fake::Town t;
    fake::town = &t;
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    fake::Atom* world = fake::make(0, 91, nullptr, id);
    fake::Atom* bd = fake::building(world, 9100, 0, 0, 50, 123, 25, 420);
    // Simulate AEC building with deep underground gameplay-volume hullMin.z = -120 ft.
    bd->at<fake::Point>(0xa18 + 0x68) = {-30, -30, -120};
    const double stand[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 51, 1};
    fake::Atom* person = fake::make(4, 11, world, stand);

    static int probeIndex = 0;
    static bool sawGroundLevelTrue = false;
    static bool sawNonZeroProbeZ = false;
    probeIndex = 0;
    sawGroundLevelTrue = false;
    sawNonZeroProbeZ = false;

    game::WorldNav::Game g = fake::game();
    g.bdDesignClosestEntrance = [](const void* design, void* entrance, quint16*, quint16*, const void* loc,
                                   bool useGroundLevel, bool, const void*, const void*) -> const void* {
        if (useGroundLevel)
            sawGroundLevelTrue = true;
        if (static_cast<const fake::Point*>(loc)->z != 0.0)
            sawNonZeroProbeZ = true;
        static const fake::Point kCandidates[] = {
            {0.0, -30.0, -8.0},   // too deep -> rejected
            {5.0, -30.0, -5.5},   // sunken entry -> accepted
            {10.0, -30.0, 0.0},   // ground door -> accepted
            {15.0, -30.0, 14.0},  // elevated stairs/ramp -> accepted
            {20.0, -30.0, 24.0},  // upper balcony limit -> accepted
            {25.0, -30.0, 25.0},  // above limit -> rejected
            {30.0, -30.0, 400.0}, // rooftop hatch -> rejected
        };
        const int idx = probeIndex++;
        if (idx >= int(sizeof(kCandidates) / sizeof(kCandidates[0])))
            return nullptr;
        *static_cast<fake::Point*>(entrance) = kCandidates[idx];
        return design;
    };

    game::WorldNav nav;
    nav.setGameForTest(g);
    nav.setFrameContext(&t, person);
    nav.refreshWorldLive(world, person, 1.0);

    CHECK(!sawGroundLevelTrue);
    CHECK(!sawNonZeroProbeZ);

    OsmBuildingInfo out[2] = {};
    CHECK(nav.cityBuildings(out, sizeof(OsmBuildingInfo), 2) == 1u);
    CHECK(out[0].design_loaded == 1u);
    CHECK(out[0].entrance_count == 4u);
    // Building sits at z = 50 ft MSL, so planet-local entrance Z = 50 + local Z.
    if (out[0].entrance_count == 4u) {
        CHECK(nearF(out[0].entrances[0][2], 44.5f));
        CHECK(nearF(out[0].entrances[1][2], 50.0f));
        CHECK(nearF(out[0].entrances[2][2], 64.0f));
        CHECK(nearF(out[0].entrances[3][2], 74.0f));
    }
    fake::town = nullptr;
}