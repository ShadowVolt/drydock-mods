// SPDX-License-Identifier: MIT
#include "routine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace npc {

namespace {

constexpr float kCommuteWindowHours = 8.0f / 60.0f;

uint64_t splitMix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

uint64_t hashPairLocal(uint64_t a, uint64_t b) {
    return splitMix64(a ^ splitMix64(b + 0x517cc1b727220a95ull));
}

bool isValidAnchorRoom(const ShipRoomNode& r) {
    if (r.room_id == 0u) return false;
    if (r.is_private) return false;
    if (r.isTransitOnly() || r.room_class == RoomClass::Transporter) return false;
    return true;
}

const ShipRoomNode* findRoomById(const ShipNavData& nav, uint32_t room_id) {
    auto it = nav.room_index_by_id.find(room_id);
    if (it != nav.room_index_by_id.end() && it->second < nav.rooms.size()) {
        return &nav.rooms[it->second];
    }
    for (const auto& r : nav.rooms) {
        if (r.room_id == room_id) return &r;
    }
    return nullptr;
}

uint32_t fallbackAnyValidRoom(const ShipNavData& nav, uint64_t seed, uint32_t avoid_room_id = 0u) {
    std::vector<uint32_t> candidates;
    candidates.reserve(nav.rooms.size());
    for (const auto& r : nav.rooms) {
        if (isValidAnchorRoom(r) && r.room_id != avoid_room_id) {
            candidates.push_back(r.room_id);
        }
    }
    if (candidates.empty() && avoid_room_id != 0u) {
        for (const auto& r : nav.rooms) {
            if (isValidAnchorRoom(r)) candidates.push_back(r.room_id);
        }
    }
    if (candidates.empty()) return 0u;
    return candidates[static_cast<size_t>(seed % candidates.size())];
}

uint32_t pickRoomByClasses(const ShipNavData& nav,
                           const RoomClass* classes,
                           size_t class_count,
                           uint64_t seed,
                           uint32_t avoid_room_id = 0u) {
    for (size_t c = 0; c < class_count; ++c) {
        std::vector<uint32_t> matches;
        for (const auto& r : nav.rooms) {
            if (!isValidAnchorRoom(r)) continue;
            if (r.room_id == avoid_room_id) continue;
            if (r.room_class == classes[c]) {
                matches.push_back(r.room_id);
            }
        }
        if (!matches.empty()) {
            return matches[static_cast<size_t>(seed % matches.size())];
        }
    }
    return 0u;
}

uint32_t pickNonStationWorkSpot(const ShipNavData& nav, uint32_t room_id, uint64_t seed) {
    if (room_id == 0u) return UINT32_MAX;
    std::vector<uint32_t> preferred;
    std::vector<uint32_t> fallback;
    for (uint32_t i = 0; i < static_cast<uint32_t>(nav.spots.size()); ++i) {
        const ShipSpotNode& s = nav.spots[i];
        if (s.room_id != room_id) continue;
        if (s.occupied) continue;
        // Hard rule: never assign kSpotStation (vanilla crew console) as an anchor.
        if (s.spot_kind == kSpotStation) continue;
        if (s.spot_kind == kSpotBerth) continue;

        if (s.spot_kind == kSpotWork) {
            preferred.push_back(i);
        } else if (s.spot_kind == kSpotWaypoint ||
                   s.spot_kind == kSpotItem ||
                   s.spot_kind == kSpotVehicleBay ||
                   s.spot_kind == kSpotCitizenPost ||
                   s.spot_kind == kSpotTroopPost ||
                   s.spot_kind == kSpotStationDesigner) {
            fallback.push_back(i);
        }
    }
    if (!preferred.empty()) {
        return preferred[static_cast<size_t>(seed % preferred.size())];
    }
    if (!fallback.empty()) {
        return fallback[static_cast<size_t>(seed % fallback.size())];
    }
    return UINT32_MAX;
}

enum AnchorSlot : uint8_t {
    kAnchorHome = 0,
    kAnchorWork = 1,
    kAnchorWorkSecondary = 2,
    kAnchorMeal = 3,
    kAnchorLeisure = 4,
    kAnchorErrand = 5
};

struct ScheduleBlock {
    float start_h;
    float end_h;
    PackageKind pkg;
    AnchorSlot anchor;
    SpaceGoal goal;
    bool prefer_indoors;
};

// Ship 3-watch schedule relative to W = watch_idx * 8.0h.
const ScheduleBlock kShipWatchBlocks[] = {
    {  0.0f,  4.0f,  PackageKind::Work,         kAnchorWork,          SpaceGoal::Work,   true },
    {  4.0f,  4.75f, PackageKind::Meal,         kAnchorMeal,          SpaceGoal::Meal,   true },
    {  4.75f, 8.0f,  PackageKind::Work,         kAnchorWorkSecondary, SpaceGoal::Work,   true },
    {  8.0f,  9.0f,  PackageKind::Meal,         kAnchorMeal,          SpaceGoal::Meal,   true },
    {  9.0f, 11.0f,  PackageKind::Leisure,      kAnchorLeisure,       SpaceGoal::Gather, true },
    { 11.0f, 12.0f,  PackageKind::Errand,       kAnchorErrand,        SpaceGoal::Gather, true },
    { 12.0f, 14.5f,  PackageKind::Leisure,      kAnchorLeisure,       SpaceGoal::Gather, true },
    { 14.5f, 15.5f,  PackageKind::FallbackIdle, kAnchorHome,          SpaceGoal::Sleep,  true },
    { 15.5f, 23.0f,  PackageKind::Sleep,        kAnchorHome,          SpaceGoal::Sleep,  true },
    { 23.0f, 24.0f,  PackageKind::Meal,         kAnchorMeal,          SpaceGoal::Meal,   true }
};

// ServiceDroid: 2h Charging every 10h, Work otherwise (never Sleep).
// Phase is staggered by (watch_idx % 3u) * 3.0h so multiple droids don't charge simultaneously.
const ScheduleBlock kDroidBlocks[] = {
    {  0.0f,  2.0f, PackageKind::Charging, kAnchorHome,          SpaceGoal::Work, true },
    {  2.0f, 10.0f, PackageKind::Work,     kAnchorWork,          SpaceGoal::Work, true },
    { 10.0f, 12.0f, PackageKind::Charging, kAnchorHome,          SpaceGoal::Work, true },
    { 12.0f, 20.0f, PackageKind::Work,     kAnchorWorkSecondary, SpaceGoal::Work, true },
    { 20.0f, 22.0f, PackageKind::Charging, kAnchorHome,          SpaceGoal::Work, true },
    { 22.0f, 24.0f, PackageKind::Work,     kAnchorWork,          SpaceGoal::Work, true }
};

// Passenger / MooredVisitor daytime ship schedule.
const ScheduleBlock kPassengerBlocks[] = {
    {  0.0f,  7.0f, PackageKind::Sleep,   kAnchorHome,    SpaceGoal::Sleep,  true },
    {  7.0f,  8.0f, PackageKind::Meal,    kAnchorMeal,    SpaceGoal::Meal,   true },
    {  8.0f, 10.0f, PackageKind::Leisure, kAnchorLeisure, SpaceGoal::Gather, true },
    { 10.0f, 12.0f, PackageKind::Errand,  kAnchorErrand,  SpaceGoal::Gather, true },
    { 12.0f, 13.0f, PackageKind::Meal,    kAnchorMeal,    SpaceGoal::Meal,   true },
    { 13.0f, 18.0f, PackageKind::Leisure, kAnchorLeisure, SpaceGoal::Gather, true },
    { 18.0f, 20.0f, PackageKind::Meal,    kAnchorMeal,    SpaceGoal::Meal,   true },
    { 20.0f, 23.0f, PackageKind::Leisure, kAnchorLeisure, SpaceGoal::Gather, true },
    { 23.0f, 24.0f, PackageKind::Sleep,   kAnchorHome,    SpaceGoal::Sleep,  true }
};

// City DayShift (~80%): Sleep 22:30-06:30, Breakfast 06:30-07:30, Work 07:30-12:00,
// Lunch 12:00-13:00, Work 13:00-17:00, Errand 17:00-18:30, Leisure 18:30-21:30, Walk Home 21:30-22:30.
const ScheduleBlock kCityDayBlocks[] = {
    {  0.0f,  6.5f, PackageKind::Sleep,   kAnchorHome,    SpaceGoal::Sleep,  true  },
    {  6.5f,  7.5f, PackageKind::Meal,    kAnchorHome,    SpaceGoal::Meal,   true  },
    {  7.5f, 12.0f, PackageKind::Work,    kAnchorWork,    SpaceGoal::Work,   true  },
    { 12.0f, 13.0f, PackageKind::Meal,    kAnchorLeisure, SpaceGoal::Meal,   false },
    { 13.0f, 17.0f, PackageKind::Work,    kAnchorWork,    SpaceGoal::Work,   true  },
    { 17.0f, 18.5f, PackageKind::Errand,  kAnchorErrand,  SpaceGoal::Gather, false },
    { 18.5f, 21.5f, PackageKind::Leisure, kAnchorLeisure, SpaceGoal::Gather, false },
    { 21.5f, 22.5f, PackageKind::Errand,  kAnchorHome,    SpaceGoal::Sleep,  true  },
    { 22.5f, 24.0f, PackageKind::Sleep,   kAnchorHome,    SpaceGoal::Sleep,  true  }
};

// City EveningShift (~12%): Sleep 02:00-10:00, Morning/Errand 10:00-13:30,
// Work 13:30-22:30, Late Leisure 22:30-01:30, Walk Home 01:30-02:00.
const ScheduleBlock kCityEveningBlocks[] = {
    {  0.0f,  1.5f, PackageKind::Leisure, kAnchorLeisure, SpaceGoal::Gather, false },
    {  1.5f,  2.0f, PackageKind::Errand,  kAnchorHome,    SpaceGoal::Sleep,  true  },
    {  2.0f, 10.0f, PackageKind::Sleep,   kAnchorHome,    SpaceGoal::Sleep,  true  },
    { 10.0f, 11.5f, PackageKind::Meal,    kAnchorHome,    SpaceGoal::Meal,   true  },
    { 11.5f, 13.5f, PackageKind::Errand,  kAnchorErrand,  SpaceGoal::Gather, false },
    { 13.5f, 22.5f, PackageKind::Work,    kAnchorWork,    SpaceGoal::Work,   true  },
    { 22.5f, 24.0f, PackageKind::Leisure, kAnchorLeisure, SpaceGoal::Gather, false }
};

// City NightShift (~8%): Sleep 08:00-16:00, Meal/Errand 16:00-19:00,
// Leisure 19:00-21:30, Work/Patrol 21:30-07:00, Walk Home 07:00-08:00.
const ScheduleBlock kCityNightBlocks[] = {
    {  0.0f,  7.0f, PackageKind::Work,    kAnchorWork,    SpaceGoal::Work,   true  },
    {  7.0f,  8.0f, PackageKind::Errand,  kAnchorHome,    SpaceGoal::Sleep,  true  },
    {  8.0f, 16.0f, PackageKind::Sleep,   kAnchorHome,    SpaceGoal::Sleep,  true  },
    { 16.0f, 17.5f, PackageKind::Meal,    kAnchorHome,    SpaceGoal::Meal,   true  },
    { 17.5f, 19.0f, PackageKind::Errand,  kAnchorErrand,  SpaceGoal::Gather, false },
    { 19.0f, 21.5f, PackageKind::Leisure, kAnchorLeisure, SpaceGoal::Gather, false },
    { 21.5f, 24.0f, PackageKind::Work,    kAnchorWork,    SpaceGoal::Work,   true  }
};

struct BlockSelection {
    const ScheduleBlock* current = nullptr;
    const ScheduleBlock* previous = nullptr;
    float elapsed_in_block = 0.0f;
};

void getScheduleTable(const RoutineProfile& prof,
                      bool is_city,
                      const ScheduleBlock*& out_blocks,
                      size_t& out_count,
                      float& out_phase_shift_h) {
    out_phase_shift_h = 0.0f;
    switch (prof.shift) {
        case ShiftKind::WatchAlpha:
        case ShiftKind::WatchBeta:
        case ShiftKind::WatchGamma:
            if (is_city) {
                out_blocks = kCityDayBlocks;
                out_count = sizeof(kCityDayBlocks) / sizeof(kCityDayBlocks[0]);
            } else {
                out_blocks = kShipWatchBlocks;
                out_count = sizeof(kShipWatchBlocks) / sizeof(kShipWatchBlocks[0]);
                out_phase_shift_h = static_cast<float>(prof.watch_idx % 3u) * 8.0f;
            }
            return;
        case ShiftKind::DroidCycle:
            out_blocks = kDroidBlocks;
            out_count = sizeof(kDroidBlocks) / sizeof(kDroidBlocks[0]);
            out_phase_shift_h = static_cast<float>(prof.watch_idx % 3u) * 3.0f;
            return;
        case ShiftKind::PassengerCycle:
            out_blocks = kPassengerBlocks;
            out_count = sizeof(kPassengerBlocks) / sizeof(kPassengerBlocks[0]);
            // Stagger passengers & station visitors across 3 8-hour phase offsets so
            // ships/stations never have 100% of visitors asleep at the same clock hour.
            out_phase_shift_h = static_cast<float>(prof.watch_idx % 3u) * 8.0f;
            return;
        case ShiftKind::DayShift:
            out_blocks = kCityDayBlocks;
            out_count = sizeof(kCityDayBlocks) / sizeof(kCityDayBlocks[0]);
            return;
        case ShiftKind::EveningShift:
            out_blocks = kCityEveningBlocks;
            out_count = sizeof(kCityEveningBlocks) / sizeof(kCityEveningBlocks[0]);
            return;
        case ShiftKind::NightShift:
            out_blocks = kCityNightBlocks;
            out_count = sizeof(kCityNightBlocks) / sizeof(kCityNightBlocks[0]);
            return;
    }
    out_blocks = is_city ? kCityDayBlocks : kShipWatchBlocks;
    out_count = is_city ? (sizeof(kCityDayBlocks) / sizeof(kCityDayBlocks[0]))
                        : (sizeof(kShipWatchBlocks) / sizeof(kShipWatchBlocks[0]));
}

bool sameLogicalBlock(const ScheduleBlock& a, const ScheduleBlock& b) {
    return a.pkg == b.pkg && a.anchor == b.anchor;
}

BlockSelection selectBlock(const RoutineProfile& prof, float local_hour_24, bool is_city) {
    const ScheduleBlock* blocks = nullptr;
    size_t count = 0;
    float phase_shift_h = 0.0f;
    getScheduleTable(prof, is_city, blocks, count, phase_shift_h);

    const float safe_stagger = std::isfinite(prof.stagger_hours)
                                   ? std::clamp(prof.stagger_hours, -0.35f, 0.35f)
                                   : 0.0f;
    const float rel_h = SimClock::wrapHour24(local_hour_24 + safe_stagger - phase_shift_h);

    size_t idx = count - 1u;
    for (size_t i = 0; i < count; ++i) {
        if (rel_h >= blocks[i].start_h && rel_h < blocks[i].end_h) {
            idx = i;
            break;
        }
    }

    float elapsed = rel_h - blocks[idx].start_h;
    if (elapsed < 0.0f) elapsed = 0.0f;

    // Walk backward across contiguous/midnight-wrapping segments of the same logical block
    // so blocks crossing 24.0 -> 0.0 never produce a false commute window or 1-frame flicker.
    size_t prev_idx = (idx + count - 1u) % count;
    size_t steps = 0;
    while (steps < count && sameLogicalBlock(blocks[prev_idx], blocks[idx])) {
        elapsed += (blocks[prev_idx].end_h - blocks[prev_idx].start_h);
        prev_idx = (prev_idx + count - 1u) % count;
        ++steps;
    }

    BlockSelection sel;
    sel.current = &blocks[idx];
    sel.previous = &blocks[prev_idx];
    sel.elapsed_in_block = elapsed;
    return sel;
}

uint32_t resolveShipRoom(const RoutineProfile& prof, AnchorSlot slot) {
    auto fallback = [&]() -> uint32_t {
        if (prof.leisure_room_id != 0u) return prof.leisure_room_id;
        if (prof.meal_room_id != 0u) return prof.meal_room_id;
        if (prof.work_room_id != 0u) return prof.work_room_id;
        return prof.home_room_id;
    };
    switch (slot) {
        case kAnchorHome:
            return prof.home_room_id ? prof.home_room_id : fallback();
        case kAnchorWork:
            return prof.work_room_id ? prof.work_room_id : fallback();
        case kAnchorWorkSecondary:
            if (prof.work_secondary_room_id != 0u) return prof.work_secondary_room_id;
            return prof.work_room_id ? prof.work_room_id : fallback();
        case kAnchorMeal:
            if (prof.meal_room_id != 0u) return prof.meal_room_id;
            return prof.leisure_room_id ? prof.leisure_room_id : fallback();
        case kAnchorLeisure:
            if (prof.leisure_room_id != 0u) return prof.leisure_room_id;
            return prof.meal_room_id ? prof.meal_room_id : fallback();
        case kAnchorErrand:
            if (prof.work_secondary_room_id != 0u && prof.work_secondary_room_id != prof.leisure_room_id) {
                return prof.work_secondary_room_id;
            }
            if (prof.meal_room_id != 0u && prof.meal_room_id != prof.leisure_room_id) {
                return prof.meal_room_id;
            }
            return fallback();
    }
    return fallback();
}

OsmBuilding resolveCityBuilding(const RoutineProfile& prof, AnchorSlot slot) {
    auto fallback = [&]() -> OsmBuilding {
        if (prof.hangout_building != 0u) return prof.hangout_building;
        if (prof.work_building != 0u) return prof.work_building;
        return prof.home_building;
    };
    switch (slot) {
        case kAnchorHome:
            return prof.home_building ? prof.home_building : fallback();
        case kAnchorWork:
        case kAnchorWorkSecondary:
            return prof.work_building ? prof.work_building : fallback();
        case kAnchorMeal:
        case kAnchorLeisure:
            return prof.hangout_building ? prof.hangout_building : fallback();
        case kAnchorErrand:
            return prof.hangout_building ? prof.hangout_building : fallback();
    }
    return fallback();
}

bool isTechOrSecurityRole(NpcRole role) {
    return role == NpcRole::Engineer ||
           role == NpcRole::RepairTech ||
           role == NpcRole::HangarTech ||
           role == NpcRole::OutpostTech ||
           role == NpcRole::Security ||
           role == NpcRole::Garrison ||
           role == NpcRole::ServiceDroid;
}

OsmBuilding pickWeightedBuilding(const std::vector<const CityBuildingState*>& list,
                                 bool use_residents,
                                 bool hangout_bias,
                                 uint64_t seed) {
    if (list.empty()) return 0u;
    uint64_t total_w = 0;
    std::vector<uint64_t> weights;
    weights.reserve(list.size());
    for (const CityBuildingState* b : list) {
        uint64_t w = 1ull;
        if (use_residents) {
            w = std::max<uint64_t>(1ull, static_cast<uint64_t>(b->info.residents));
        } else if (hangout_bias) {
            const uint32_t ind = b->info.industry_type;
            if (ind == 105u || ind == 114u || ind == 1u || ind == 102u) {
                w = 6ull;
            } else if (ind == 104u || ind == 103u || ind == 40u) {
                w = 3ull;
            } else {
                w = 2ull;
            }
        } else {
            w = std::max<uint64_t>(1ull, static_cast<uint64_t>(b->info.workers));
        }
        weights.push_back(w);
        total_w += w;
    }
    if (total_w == 0ull) return list[0]->info.handle;
    uint64_t pick = seed % total_w;
    for (size_t i = 0; i < list.size(); ++i) {
        if (pick < weights[i]) return list[i]->info.handle;
        pick -= weights[i];
    }
    return list.back()->info.handle;
}

} // namespace

RoutineProfile RoutinePlanner::assignShipProfile(
    uint64_t entity_id,
    uint32_t slot_idx,
    NpcRole role,
    uint32_t role_ordinal,
    const ShipNavData& nav,
    std::unordered_map<uint64_t, uint32_t>& berth_watch_claims) {
    RoutineProfile prof;
    const uint64_t h0 = hashPairLocal(entity_id, slot_idx);
    const uint32_t seed_meal = static_cast<uint32_t>(splitMix64(h0 ^ 0x11111111ull));
    const uint32_t seed_leisure = static_cast<uint32_t>(splitMix64(h0 ^ 0x22222222ull));
    const uint32_t seed_work = static_cast<uint32_t>(splitMix64(h0 ^ 0x33333333ull));
    const uint32_t seed_work2 = static_cast<uint32_t>(splitMix64(h0 ^ 0x44444444ull));
    const uint32_t seed_home = static_cast<uint32_t>(splitMix64(h0 ^ 0x55555555ull));

    // Stratified 3-watch assignment for crew, dedicated cycles for ServiceDroid & Passenger.
    if (role == NpcRole::ServiceDroid) {
        prof.watch_idx = static_cast<uint8_t>(role_ordinal % 3u);
        prof.shift = ShiftKind::DroidCycle;
    } else if (role == NpcRole::Passenger || role == NpcRole::MooredVisitor) {
        prof.watch_idx = static_cast<uint8_t>(role_ordinal % 3u);
        prof.shift = ShiftKind::PassengerCycle;
    } else {
        prof.watch_idx = static_cast<uint8_t>(role_ordinal % 3u);
        prof.shift = (prof.watch_idx == 0u) ? ShiftKind::WatchAlpha
                   : (prof.watch_idx == 1u) ? ShiftKind::WatchBeta
                                            : ShiftKind::WatchGamma;
    }

    prof.stagger_hours = -0.35f + static_cast<float>(h0 % 701ull) * 0.001f;

    // 1. Home room & berth hot-bunking keyed by (spot_idx << 8) | watch_idx.
    // ServiceDroids never sleep or claim crew berths; anchor them to a service/work room.
    if (role == NpcRole::ServiceDroid) {
        prof.home_spot_idx = UINT32_MAX;
        const RoomClass droid_home_order[] = { RoomClass::Engineering, RoomClass::Cargo, RoomClass::Hangar, RoomClass::Ops };
        prof.home_room_id = pickRoomByClasses(nav, droid_home_order, 4u, seed_home);
        if (prof.home_room_id == 0u) {
            prof.home_room_id = ShipNav::pickBestRoomForGoal(nav, SpaceGoal::Work, seed_home);
        }
        if (prof.home_room_id == 0u) {
            prof.home_room_id = fallbackAnyValidRoom(nav, seed_home);
        }
    } else {
        std::vector<uint32_t> quarters_berths;
        std::vector<uint32_t> other_berths;
        for (uint32_t i = 0; i < static_cast<uint32_t>(nav.spots.size()); ++i) {
            const ShipSpotNode& s = nav.spots[i];
            if (s.spot_kind != kSpotBerth || s.occupied) continue;
            const ShipRoomNode* r = findRoomById(nav, s.room_id);
            if (!r || !isValidAnchorRoom(*r)) continue;
            if (r->room_class == RoomClass::Quarters || r->is_sleep_zone) {
                quarters_berths.push_back(i);
            } else {
                other_berths.push_back(i);
            }
        }
        const std::vector<uint32_t>& berth_pool = !quarters_berths.empty() ? quarters_berths : other_berths;
        if (!berth_pool.empty()) {
            const size_t start = static_cast<size_t>(seed_home % berth_pool.size());
            uint32_t chosen_spot = UINT32_MAX;
            for (size_t k = 0; k < berth_pool.size(); ++k) {
                const uint32_t sp = berth_pool[(start + k) % berth_pool.size()];
                const uint64_t claim_key = (static_cast<uint64_t>(sp) << 8) | static_cast<uint64_t>(prof.watch_idx);
                if (berth_watch_claims.find(claim_key) == berth_watch_claims.end()) {
                    chosen_spot = sp;
                    berth_watch_claims[claim_key] = slot_idx;
                    break;
                }
            }
            if (chosen_spot == UINT32_MAX) {
                // All berths already claimed on this watch: deterministic overflow share.
                chosen_spot = berth_pool[start];
            }
            prof.home_spot_idx = chosen_spot;
            prof.home_room_id = nav.spots[chosen_spot].room_id;
        } else {
            prof.home_spot_idx = UINT32_MAX;
            const RoomClass home_order[] = { RoomClass::Quarters, RoomClass::Lounge, RoomClass::Mess, RoomClass::Bar };
            prof.home_room_id = ShipNav::pickBestRoomForGoal(nav, SpaceGoal::Sleep, seed_home);
            if (prof.home_room_id == 0u) {
                prof.home_room_id = pickRoomByClasses(nav, home_order, 4u, seed_home);
            }
            if (prof.home_room_id == 0u) {
                prof.home_room_id = fallbackAnyValidRoom(nav, seed_home);
            }
        }
    }

    // 2. Meal & leisure rooms via 5-tier Space Suitability Scorer.
    prof.meal_room_id = ShipNav::pickBestRoomForGoal(nav, SpaceGoal::Meal, seed_meal);
    if (prof.meal_room_id == 0u) {
        const RoomClass meal_order[] = { RoomClass::Mess, RoomClass::Bar, RoomClass::Lounge };
        prof.meal_room_id = pickRoomByClasses(nav, meal_order, 3u, seed_meal);
    }
    if (prof.meal_room_id == 0u) {
        prof.meal_room_id = fallbackAnyValidRoom(nav, seed_meal);
    }

    prof.leisure_room_id = ShipNav::pickBestRoomForGoal(nav, SpaceGoal::Gather, seed_leisure);
    if (prof.leisure_room_id == 0u) {
        const RoomClass leisure_order[] = { RoomClass::Lounge, RoomClass::Bar, RoomClass::Mess };
        prof.leisure_room_id = pickRoomByClasses(nav, leisure_order, 3u, seed_leisure);
    }
    if (prof.leisure_room_id == 0u) {
        prof.leisure_room_id = fallbackAnyValidRoom(nav, seed_leisure);
    }

    // 3. Role-matched work rooms (never kSpotStation / occupied / Transporter).
    const RoomClass officer_rooms[] = { RoomClass::Bridge, RoomClass::Ops };
    const RoomClass engineer_rooms[] = { RoomClass::Engineering, RoomClass::Cargo, RoomClass::Hangar };
    const RoomClass crew_rooms[] = { RoomClass::Ops, RoomClass::Cargo, RoomClass::Hangar, RoomClass::Engineering, RoomClass::Medical };
    const RoomClass security_rooms[] = { RoomClass::Bridge, RoomClass::Airlock, RoomClass::Cargo, RoomClass::Hangar, RoomClass::Ops, RoomClass::Corridor };
    constexpr size_t kSecurityRoomCount = sizeof(security_rooms) / sizeof(security_rooms[0]);
    RoomClass rotated_security_rooms[kSecurityRoomCount];
    const size_t sec_rot = static_cast<size_t>(role_ordinal) % kSecurityRoomCount;
    for (size_t i = 0; i < kSecurityRoomCount; ++i) {
        rotated_security_rooms[i] = security_rooms[(i + sec_rot) % kSecurityRoomCount];
    }
    const RoomClass shop_rooms[] = { RoomClass::Bar, RoomClass::Mess, RoomClass::Lounge };
    const RoomClass hangar_rooms[] = { RoomClass::Hangar, RoomClass::Engineering, RoomClass::Cargo };
    const RoomClass droid_rooms[] = { RoomClass::Engineering, RoomClass::Cargo, RoomClass::Mess, RoomClass::Lounge, RoomClass::Ops, RoomClass::Hangar };
    const RoomClass passenger_rooms[] = { RoomClass::Lounge, RoomClass::Bar, RoomClass::Mess };

    const RoomClass* pref_classes = crew_rooms;
    size_t pref_count = sizeof(crew_rooms) / sizeof(crew_rooms[0]);
    switch (role) {
        case NpcRole::Officer:
            pref_classes = officer_rooms;
            pref_count = sizeof(officer_rooms) / sizeof(officer_rooms[0]);
            break;
        case NpcRole::Engineer:
            pref_classes = engineer_rooms;
            pref_count = sizeof(engineer_rooms) / sizeof(engineer_rooms[0]);
            break;
        case NpcRole::Security:
        case NpcRole::Garrison:
            pref_classes = rotated_security_rooms;
            pref_count = kSecurityRoomCount;
            break;
        case NpcRole::Shopkeeper:
            pref_classes = shop_rooms;
            pref_count = sizeof(shop_rooms) / sizeof(shop_rooms[0]);
            break;
        case NpcRole::HangarTech:
        case NpcRole::RepairTech:
            pref_classes = hangar_rooms;
            pref_count = sizeof(hangar_rooms) / sizeof(hangar_rooms[0]);
            break;
        case NpcRole::ServiceDroid:
            pref_classes = droid_rooms;
            pref_count = sizeof(droid_rooms) / sizeof(droid_rooms[0]);
            break;
        case NpcRole::Passenger:
        case NpcRole::MooredVisitor:
            pref_classes = passenger_rooms;
            pref_count = sizeof(passenger_rooms) / sizeof(passenger_rooms[0]);
            break;
        default:
            break;
    }

    prof.work_room_id = pickRoomByClasses(nav, pref_classes, pref_count, seed_work);
    if (prof.work_room_id == 0u) {
        prof.work_room_id = ShipNav::pickBestRoomForGoal(nav, SpaceGoal::Work, seed_work);
    }
    if (prof.work_room_id == 0u) {
        prof.work_room_id = fallbackAnyValidRoom(nav, seed_work);
    }

    prof.work_secondary_room_id = pickRoomByClasses(nav, pref_classes, pref_count, seed_work2, prof.work_room_id);
    if (prof.work_secondary_room_id == 0u) {
        prof.work_secondary_room_id = ShipNav::pickBestRoomForGoal(nav, SpaceGoal::Work, seed_work2, nullptr, 0u, prof.work_room_id);
    }
    if (prof.work_secondary_room_id == 0u) {
        prof.work_secondary_room_id = fallbackAnyValidRoom(nav, seed_work2, prof.work_room_id);
    }
    if (prof.work_secondary_room_id == 0u) {
        prof.work_secondary_room_id = prof.work_room_id;
    }

    prof.work_spot_idx = pickNonStationWorkSpot(nav, prof.work_room_id, seed_work);
    return prof;
}

RoutineProfile RoutinePlanner::assignCityProfile(
    uint64_t city_entity_id,
    uint32_t slot_idx,
    NpcRole role,
    const NavDomainKey& domain,
    const std::vector<CityBuildingState>& buildings,
    const std::vector<CityPlazaCandidate>& plazas) {
    RoutineProfile prof;
    prof.domain = domain;

    const uint64_t h0 = hashPairLocal(city_entity_id, slot_idx);
    prof.stagger_hours = -0.35f + static_cast<float>(h0 % 701ull) * 0.001f;

    // Shift distribution (~80% DayShift, ~12% EveningShift, ~8% NightShift, biased by role).
    if (role == NpcRole::ServiceDroid) {
        prof.shift = ShiftKind::DroidCycle;
        prof.watch_idx = static_cast<uint8_t>(h0 % 3ull);
    } else {
        const uint32_t roll = static_cast<uint32_t>(splitMix64(h0 ^ 0x6a09e667f3bcc909ull) % 100ull);
        uint32_t day_cut = 80u;
        uint32_t eve_cut = 92u;
        if (role == NpcRole::Garrison || role == NpcRole::Security) {
            day_cut = 55u;
            eve_cut = 70u; // 30% NightShift
        } else if (role == NpcRole::Shopkeeper) {
            day_cut = 55u;
            eve_cut = 93u; // 38% EveningShift
        } else if (role == NpcRole::Worker || role == NpcRole::OutpostTech ||
                   role == NpcRole::Engineer || role == NpcRole::RepairTech) {
            day_cut = 78u;
            eve_cut = 88u; // 12% NightShift
        }
        if (roll < day_cut) {
            prof.shift = ShiftKind::DayShift;
            prof.watch_idx = 1u;
        } else if (roll < eve_cut) {
            prof.shift = ShiftKind::EveningShift;
            prof.watch_idx = 2u;
        } else {
            prof.shift = ShiftKind::NightShift;
            prof.watch_idx = 0u;
        }
    }

    // Partition domain buildings by category, strictly excluding Infrastructure.
    std::vector<const CityBuildingState*> homes;
    std::vector<const CityBuildingState*> taverns;
    std::vector<const CityBuildingState*> civics;
    std::vector<const CityBuildingState*> industrials;
    std::vector<const CityBuildingState*> militaries;
    std::vector<const CityBuildingState*> all_valid;

    auto collectBuildings = [&](bool allow_under_construction) {
        for (const auto& b : buildings) {
            if (!(b.domain == domain)) continue;
            if (b.info.handle == 0u) continue;
            if (!allow_under_construction && b.info.under_construction != 0u) continue;
            const CityBuildingCategory cat = CityNav::classifyBuildingIndustry(b.info);
            if (cat == CityBuildingCategory::Infrastructure) continue;
            all_valid.push_back(&b);
            switch (cat) {
                case CityBuildingCategory::Home:            homes.push_back(&b); break;
                case CityBuildingCategory::TavernLeisure:   taverns.push_back(&b); break;
                case CityBuildingCategory::CivicCommercial: civics.push_back(&b); break;
                case CityBuildingCategory::Industrial:      industrials.push_back(&b); break;
                case CityBuildingCategory::Military:        militaries.push_back(&b); break;
                case CityBuildingCategory::Infrastructure:  break;
            }
        }
    };
    collectBuildings(false);
    if (all_valid.empty()) {
        collectBuildings(true);
    }

    const uint64_t seed_home = splitMix64(h0 ^ 0x10101010ull);
    const uint64_t seed_work = splitMix64(h0 ^ 0x20202020ull);
    const uint64_t seed_hang = splitMix64(h0 ^ 0x30303030ull);
    const uint64_t seed_plaza = splitMix64(h0 ^ 0x40404040ull);

    // Home anchor weighted by residents.
    if (!homes.empty()) {
        prof.home_building = pickWeightedBuilding(homes, true, false, seed_home);
    } else if (!all_valid.empty()) {
        prof.home_building = pickWeightedBuilding(all_valid, true, false, seed_home);
    }

    // Work anchor matched to role, weighted by workers.
    std::vector<const CityBuildingState*> work_primary;
    switch (role) {
        case NpcRole::Worker:
        case NpcRole::Engineer:
        case NpcRole::HangarTech:
        case NpcRole::RepairTech:
            work_primary = industrials;
            if (work_primary.empty()) work_primary = civics;
            break;
        case NpcRole::Shopkeeper:
            work_primary = taverns;
            work_primary.insert(work_primary.end(), civics.begin(), civics.end());
            break;
        case NpcRole::Garrison:
        case NpcRole::Security:
            work_primary = militaries;
            if (work_primary.empty()) work_primary = civics;
            break;
        case NpcRole::OutpostTech:
            work_primary = industrials;
            work_primary.insert(work_primary.end(), civics.begin(), civics.end());
            if (work_primary.empty()) work_primary = militaries;
            break;
        default:
            work_primary = civics;
            work_primary.insert(work_primary.end(), industrials.begin(), industrials.end());
            work_primary.insert(work_primary.end(), taverns.begin(), taverns.end());
            break;
    }
    if (!work_primary.empty()) {
        prof.work_building = pickWeightedBuilding(work_primary, false, false, seed_work);
    } else if (!all_valid.empty()) {
        prof.work_building = pickWeightedBuilding(all_valid, false, false, seed_work);
    }

    // Hangout anchor preferring TavernLeisure -> CivicCommercial -> any non-infrastructure.
    if (!taverns.empty()) {
        prof.hangout_building = pickWeightedBuilding(taverns, false, true, seed_hang);
    } else if (!civics.empty()) {
        prof.hangout_building = pickWeightedBuilding(civics, false, false, seed_hang);
    } else if (!all_valid.empty()) {
        prof.hangout_building = pickWeightedBuilding(all_valid, false, false, seed_hang);
    }

    // Outdoor plaza fallback from ranked plazas in domain.
    std::vector<const CityPlazaCandidate*> domain_plazas;
    for (const auto& p : plazas) {
        if (p.domain == domain) domain_plazas.push_back(&p);
    }
    if (domain_plazas.empty()) {
        for (const auto& p : plazas) domain_plazas.push_back(&p);
    }
    if (!domain_plazas.empty()) {
        uint64_t total_score = 0;
        for (const auto* p : domain_plazas) {
            const float sc = std::isfinite(p->base_score) ? std::max(1.0f, p->base_score) : 1.0f;
            total_score += static_cast<uint64_t>(sc);
        }
        const CityPlazaCandidate* chosen = domain_plazas[0];
        if (total_score > 0ull) {
            uint64_t pick = seed_plaza % total_score;
            for (const auto* p : domain_plazas) {
                const float sc = std::isfinite(p->base_score) ? std::max(1.0f, p->base_score) : 1.0f;
                const uint64_t w = static_cast<uint64_t>(sc);
                if (pick < w) {
                    chosen = p;
                    break;
                }
                pick -= w;
            }
        }
        prof.plaza_pos[0] = chosen->pos[0];
        prof.plaza_pos[1] = chosen->pos[1];
        prof.plaza_pos[2] = chosen->pos[2];
        prof.has_plaza = true;
    }

    return prof;
}

RoutineEval RoutinePlanner::evaluate(const RoutineProfile& prof, const RoutineInputs& in) {
    RoutineEval out;
    const BlockSelection sel = selectBlock(prof, in.clock.hour_24, in.is_city);
    const ScheduleBlock& cur = *sel.current;
    const ScheduleBlock& prev = *sel.previous;

    out.prev_package = prev.pkg;
    out.prev_room_id = in.is_city ? 0u : resolveShipRoom(prof, prev.anchor);
    out.prev_building = in.is_city ? resolveCityBuilding(prof, prev.anchor) : 0u;

    // Tier 1: Emergency (highest priority).
    if (in.emergency_active) {
        out.package = PackageKind::Emergency;
        out.priority_tier = 1u;
        out.target_room_id = in.is_city ? 0u : resolveShipRoom(prof, kAnchorHome);
        out.target_building = in.is_city ? resolveCityBuilding(prof, kAnchorHome) : 0u;
        out.space_goal = SpaceGoal::Sleep;
        out.prefer_indoors = true;
        out.in_commute_window = false;
        out.activity_label = packageActivityLabel(PackageKind::Emergency, prof.watch_idx, in.is_city);
        return out;
    }

    // Tier 2: DirectInteraction (active dialogue card or player ShipOrder).
    if (in.dialogue_open || in.ship_order != ShipOrder::CarryOn) {
        out.package = PackageKind::DirectInteraction;
        out.priority_tier = 2u;
        if (in.is_city) {
            out.target_room_id = 0u;
            out.target_building = resolveCityBuilding(prof, cur.anchor);
            out.prefer_indoors = false;
        } else if (in.dialogue_open) {
            out.target_room_id = resolveShipRoom(prof, cur.anchor);
            out.prefer_indoors = true;
        } else if (in.ship_order == ShipOrder::ClearRoom) {
            uint32_t alt = prof.leisure_room_id;
            if (alt == 0u || alt == in.order_room_id) alt = prof.meal_room_id;
            if (alt == 0u || alt == in.order_room_id) alt = prof.home_room_id;
            if (alt == 0u || alt == in.order_room_id) alt = prof.work_room_id;
            if (alt == in.order_room_id) alt = prof.work_secondary_room_id;
            out.target_room_id = alt;
            out.prefer_indoors = true;
        } else {
            // StandAtEase: relax in leisure / meal / home.
            out.target_room_id = resolveShipRoom(prof, kAnchorLeisure);
            out.prefer_indoors = true;
        }
        out.space_goal = SpaceGoal::Gather;
        out.in_commute_window = false;
        out.activity_label = packageActivityLabel(PackageKind::DirectInteraction, prof.watch_idx, in.is_city);
        return out;
    }

    // Tier 3: PostEventRecovery (3-5 real min after Red Alert -> Green, fire cleared, landing).
    if (in.post_event_active) {
        out.package = PackageKind::PostEventRecovery;
        out.priority_tier = 3u;
        const bool on_duty_inspector = isTechOrSecurityRole(in.role) &&
                                       (cur.pkg == PackageKind::Work || in.role == NpcRole::ServiceDroid);
        if (on_duty_inspector) {
            out.target_room_id = in.is_city ? 0u : resolveShipRoom(prof, kAnchorWork);
            out.target_building = in.is_city ? resolveCityBuilding(prof, kAnchorWork) : 0u;
            out.space_goal = SpaceGoal::Work;
        } else {
            out.target_room_id = in.is_city ? 0u : resolveShipRoom(prof, kAnchorLeisure);
            out.target_building = in.is_city ? resolveCityBuilding(prof, kAnchorLeisure) : 0u;
            out.space_goal = SpaceGoal::Gather;
        }
        out.prefer_indoors = true;
        out.in_commute_window = false;
        out.activity_label = packageActivityLabel(PackageKind::PostEventRecovery, prof.watch_idx, in.is_city);
        return out;
    }

    // Tier 4: ScheduledPackage.
    out.package = cur.pkg;
    out.priority_tier = 4u;
    out.target_room_id = in.is_city ? 0u : resolveShipRoom(prof, cur.anchor);
    out.target_building = in.is_city ? resolveCityBuilding(prof, cur.anchor) : 0u;
    out.space_goal = cur.goal;
    out.prefer_indoors = cur.prefer_indoors;
    out.in_commute_window = (sel.elapsed_in_block >= 0.0f && sel.elapsed_in_block <= kCommuteWindowHours);
    out.activity_label = packageActivityLabel(out.package, prof.watch_idx, in.is_city);

    // Tier 5: FallbackIdle when no valid target room / building / plaza exists.
    const bool missing_target = in.is_city
                                    ? (out.target_building == 0u && !prof.has_plaza)
                                    : (out.target_room_id == 0u);
    if (missing_target) {
        out.package = PackageKind::FallbackIdle;
        out.priority_tier = 5u;
        out.space_goal = SpaceGoal::Gather;
        out.in_commute_window = false;
        out.activity_label = packageActivityLabel(PackageKind::FallbackIdle, prof.watch_idx, in.is_city);
    }

    return out;
}

float RoutinePlanner::commuteWindowFraction(const RoutineProfile& prof,
                                            float local_hour_24,
                                            bool is_city) {
    const BlockSelection sel = selectBlock(prof, local_hour_24, is_city);
    if (sel.elapsed_in_block < 0.0f || sel.elapsed_in_block > kCommuteWindowHours) {
        return -1.0f;
    }
    return std::clamp(sel.elapsed_in_block / kCommuteWindowHours, 0.0f, 1.0f);
}

const char* RoutinePlanner::watchName(uint8_t watch_idx) {
    switch (watch_idx % 3u) {
        case 0u: return "Alpha Watch";
        case 1u: return "Beta Watch";
        case 2u: return "Gamma Watch";
    }
    return "Alpha Watch";
}

const char* RoutinePlanner::packageActivityLabel(PackageKind pkg, uint8_t watch_idx, bool is_city) {
    switch (pkg) {
        case PackageKind::Sleep:             return "resting";
        case PackageKind::Meal:              return "grabbing a meal";
        case PackageKind::Work:
            if (is_city) return "at work";
            switch (watch_idx % 3u) {
                case 0u: return "on Alpha Watch";
                case 1u: return "on Beta Watch";
                case 2u: return "on Gamma Watch";
            }
            return "on duty";
        case PackageKind::Errand:            return "running an errand";
        case PackageKind::Leisure:           return "off duty";
        case PackageKind::Charging:          return "recharging";
        case PackageKind::PostEventRecovery: return "checking in after the alert";
        case PackageKind::DirectInteraction: return "standing by";
        case PackageKind::Emergency:         return "at emergency stations";
        case PackageKind::FallbackIdle:      return "winding down";
    }
    return "on duty";
}

} // namespace npc
