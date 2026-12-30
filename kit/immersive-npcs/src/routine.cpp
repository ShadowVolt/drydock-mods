// SPDX-License-Identifier: MIT
#include "routine.h"

namespace npc {

RoutineProfile RoutinePlanner::assignShipProfile(
    uint64_t entity_id,
    uint32_t slot_idx,
    NpcRole role,
    uint32_t role_ordinal,
    const ShipNavData& nav,
    std::unordered_map<uint64_t, uint32_t>& berth_watch_claims) {
    // TODO(Writer A)
    (void)entity_id;
    (void)slot_idx;
    (void)role;
    (void)role_ordinal;
    (void)nav;
    (void)berth_watch_claims;
    return RoutineProfile{};
}

RoutineProfile RoutinePlanner::assignCityProfile(
    uint64_t city_entity_id,
    uint32_t slot_idx,
    NpcRole role,
    const NavDomainKey& domain,
    const std::vector<CityBuildingState>& buildings,
    const std::vector<CityPlazaCandidate>& plazas) {
    // TODO(Writer A)
    (void)city_entity_id;
    (void)slot_idx;
    (void)role;
    (void)domain;
    (void)buildings;
    (void)plazas;
    RoutineProfile prof;
    prof.domain = domain;
    return prof;
}

RoutineEval RoutinePlanner::evaluate(const RoutineProfile& prof, const RoutineInputs& in) {
    // TODO(Writer A)
    (void)prof;
    (void)in;
    return RoutineEval{};
}

float RoutinePlanner::commuteWindowFraction(const RoutineProfile& prof,
                                            float local_hour_24,
                                            bool is_city) {
    // TODO(Writer A)
    (void)prof;
    (void)local_hour_24;
    (void)is_city;
    return -1.0f;
}

const char* RoutinePlanner::watchName(uint8_t watch_idx) {
    // TODO(Writer A)
    (void)watch_idx;
    return "Alpha Watch";
}

const char* RoutinePlanner::packageActivityLabel(PackageKind pkg, uint8_t watch_idx, bool is_city) {
    // TODO(Writer A)
    (void)pkg;
    (void)watch_idx;
    (void)is_city;
    return "on duty";
}

} // namespace npc
