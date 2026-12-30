// SPDX-License-Identifier: MIT
// Canonical NPC role/state enums, persistent routine anchors, 3-watch ship & city shift
// schedules, 5-level priority package stack, and off-screen catch-up solver (OSM API 1.3).
#pragma once

#include "identity.h"
#include "nav_city.h"
#include "nav_ship.h"
#include "osm.h"
#include "sim_clock.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace npc {

enum class NpcRole : uint8_t {
    Crew = 0,
    Officer = 1,
    Engineer = 2,
    Security = 3,
    Passenger = 4,
    Shopkeeper = 5,
    HangarTech = 6,
    RepairTech = 7,
    MooredVisitor = 8,
    ServiceDroid = 9,
    Civilian = 10,
    Worker = 11,
    Garrison = 12,
    OutpostTech = 13
};

enum class NpcState : uint8_t {
    Idle = 0,
    Walk = 1,
    Run = 2,
    Sit = 3,
    Eat = 4,
    WorkConsole = 5,
    WorkKneel = 6,
    TalkGesture = 7,
    TalkNod = 8,
    Salute = 9,
    Brace = 10,
    Sleep = 11,
    Carry = 12,
    Cower = 13
};

enum class PackageKind : uint8_t {
    Sleep = 0,
    Meal = 1,
    Work = 2,
    Errand = 3,
    Leisure = 4,
    Charging = 5,
    PostEventRecovery = 6,
    DirectInteraction = 7,
    Emergency = 8,
    FallbackIdle = 9
};

enum class ShiftKind : uint8_t {
    WatchAlpha = 0,
    WatchBeta = 1,
    WatchGamma = 2,
    DayShift = 3,
    EveningShift = 4,
    NightShift = 5,
    DroidCycle = 6,
    PassengerCycle = 7
};

enum class CityLocationMode : uint8_t {
    Outdoors = 0,
    InsideLoadedBuilding = 1,
    IndoorsHidden = 2
};

struct RoutineProfile {
    uint8_t watch_idx = 0;
    ShiftKind shift = ShiftKind::WatchAlpha;
    float stagger_hours = 0.0f;

    // Ship / station anchors
    uint32_t home_room_id = 0;
    uint32_t home_spot_idx = UINT32_MAX;
    uint32_t work_room_id = 0;
    uint32_t work_spot_idx = UINT32_MAX;
    uint32_t work_secondary_room_id = 0;
    uint32_t meal_room_id = 0;
    uint32_t leisure_room_id = 0;

    // City anchors (city-wide per NavDomainKey)
    NavDomainKey domain;
    OsmBuilding home_building = 0;
    OsmBuilding work_building = 0;
    OsmBuilding hangout_building = 0;
    float plaza_pos[3] = { 0.0f, 0.0f, 0.0f };
    bool has_plaza = false;
};

struct RoutineEval {
    PackageKind package = PackageKind::FallbackIdle;
    uint8_t priority_tier = 5;
    uint32_t target_room_id = 0;
    OsmBuilding target_building = 0;
    SpaceGoal space_goal = SpaceGoal::Gather;
    bool prefer_indoors = false;
    bool in_commute_window = false;
    PackageKind prev_package = PackageKind::FallbackIdle;
    uint32_t prev_room_id = 0;
    OsmBuilding prev_building = 0;
    const char* activity_label = "";
};

struct RoutineInputs {
    LocalClock clock;
    bool emergency_active = false;
    bool dialogue_open = false;
    ShipOrder ship_order = ShipOrder::CarryOn;
    uint32_t order_room_id = 0;
    bool post_event_active = false;
    const char* post_event_note = nullptr;
    NpcRole role = NpcRole::Crew;
    bool is_city = false;
};

class RoutinePlanner {
public:
    static RoutineProfile assignShipProfile(uint64_t entity_id,
                                            uint32_t slot_idx,
                                            NpcRole role,
                                            uint32_t role_ordinal,
                                            const ShipNavData& nav,
                                            std::unordered_map<uint64_t, uint32_t>& berth_watch_claims);

    static RoutineProfile assignCityProfile(uint64_t city_entity_id,
                                            uint32_t slot_idx,
                                            NpcRole role,
                                            const NavDomainKey& domain,
                                            const std::vector<CityBuildingState>& buildings,
                                            const std::vector<CityPlazaCandidate>& plazas);

    static RoutineEval evaluate(const RoutineProfile& prof, const RoutineInputs& in);
    static float commuteWindowFraction(const RoutineProfile& prof, float local_hour_24, bool is_city);
    static const char* watchName(uint8_t watch_idx);
    static const char* packageActivityLabel(PackageKind pkg, uint8_t watch_idx, bool is_city);
};

} // namespace npc
