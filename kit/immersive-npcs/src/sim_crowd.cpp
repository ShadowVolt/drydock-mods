// SPDX-License-Identifier: MIT
#include "sim_crowd.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace npc {

uint32_t getRoomAirRevision(uint64_t design_id, uint32_t room_id);

namespace {

struct ShipAirOverrideKey {
    const CrowdSim* sim = nullptr;
    OsmShip ship = 0;

    bool operator==(const ShipAirOverrideKey& o) const {
        return sim == o.sim && ship == o.ship;
    }
};

struct ShipAirOverrideKeyHash {
    size_t operator()(const ShipAirOverrideKey& k) const {
        const size_t h1 = std::hash<const CrowdSim*>{}(k.sim);
        const size_t h2 = std::hash<OsmShip>{}(k.ship);
        return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
    }
};

std::unordered_map<ShipAirOverrideKey, std::unordered_map<uint32_t, uint32_t>, ShipAirOverrideKeyHash>&
overrideAirRevTable() {
    static std::unordered_map<ShipAirOverrideKey, std::unordered_map<uint32_t, uint32_t>, ShipAirOverrideKeyHash> table;
    return table;
}

constexpr uint32_t kShipActorBase = 0x10000000u;
constexpr uint32_t kWorldActorBase = 0x50000000u;
constexpr uint32_t kMaxCityRepathsPerTick = 4u;

float vecDist3(float ax, float ay, float az, float bx, float by, float bz) {
    const float dx = ax - bx;
    const float dy = ay - by;
    const float dz = az - bz;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool nudgeToWalkableGrid(const DomainGrid& g, float x, float y,
                         float& out_x, float& out_y, float& out_z) {
    if (g.width <= 0 || g.height <= 0 || g.cells.empty()) return false;
    const int32_t gx0 = std::max(0, std::min(g.width - 1, g.worldToGridX(x)));
    const int32_t gy0 = std::max(0, std::min(g.height - 1, g.worldToGridY(y)));
    const size_t i0 = static_cast<size_t>(gy0 * g.width + gx0);
    if (!DomainGrid::isBlocked(g.cells[i0])) {
        out_x = x;
        out_y = y;
        out_z = g.heights[i0];
        return true;
    }
    for (int32_t r = 1; r <= 6; ++r) {
        for (int32_t oy = -r; oy <= r; ++oy) {
            for (int32_t ox = -r; ox <= r; ++ox) {
                if (std::abs(ox) != r && std::abs(oy) != r) continue;
                const int32_t nx = gx0 + ox;
                const int32_t ny = gy0 + oy;
                if (!g.inBounds(nx, ny)) continue;
                const size_t idx = static_cast<size_t>(ny * g.width + nx);
                if (!DomainGrid::isBlocked(g.cells[idx])) {
                    out_x = g.gridToWorldX(nx);
                    out_y = g.gridToWorldY(ny);
                    out_z = g.heights[idx];
                    return true;
                }
            }
        }
    }
    return false;
}

int32_t hashCellKey(int32_t cx, int32_t cy, int32_t cz) {
    uint32_t h = static_cast<uint32_t>(cx) * 73856093u ^
                 static_cast<uint32_t>(cy) * 19349663u ^
                 static_cast<uint32_t>(cz) * 83492791u;
    return static_cast<int32_t>(h & (CrowdSim::kHashBuckets - 1u));
}

float lodInterval(uint8_t lod, bool is_ship) {
    if (lod == 0u) return CrowdSim::kNearIntervalS;
    if (lod == 1u) return is_ship ? 0.05f : CrowdSim::kMidIntervalS;
    return CrowdSim::kFarIntervalS;
}

// Match .osma authored stride lengths (walk: 4.2 ft, carry: 3.2 ft, run: 8.5 ft with 6.5 ft active ground travel)
// so legs never slide behind body displacement.
float clipPhaseRate(NpcState st, float move_speed_ft_s) {
    switch (st) {
        case NpcState::Walk:
            return (move_speed_ft_s < 0.15f) ? 0.0f
                : std::max(0.35f, std::min(1.50f, move_speed_ft_s / 4.2f));
        case NpcState::Carry:
            return (move_speed_ft_s < 0.15f) ? 0.0f
                : std::max(0.35f, std::min(1.40f, move_speed_ft_s / 3.4f));
        case NpcState::Run:
            return (move_speed_ft_s < 0.15f) ? 0.0f
                : std::max(0.60f, std::min(1.65f, move_speed_ft_s / 6.5f));
        case NpcState::Idle:        return 0.26f;
        case NpcState::Sit:         return 0.26f;
        case NpcState::Eat:         return 0.32f;
        case NpcState::WorkConsole: return 0.38f;
        case NpcState::WorkKneel:   return 0.36f;
        case NpcState::TalkGesture: return 0.36f;
        case NpcState::TalkNod:     return 0.30f;
        case NpcState::Salute:      return 0.85f;
        case NpcState::Brace:       return 0.45f;
        case NpcState::Sleep:       return 0.22f;
        case NpcState::Cower:       return 0.50f;
    }
    return 0.26f;
}

void advanceAnimPhase(CrowdSoA& soa, size_t i, float dt) {
    if (soa.blend[i] > 0.0f) {
        soa.blend[i] = std::max(0.0f, soa.blend[i] - dt * 5.0f);
    }
    const NpcState st = static_cast<NpcState>(soa.state[i]);
    const float spd = std::sqrt(soa.vx[i] * soa.vx[i] + soa.vy[i] * soa.vy[i] + soa.vz[i] * soa.vz[i]);
    const float rate = clipPhaseRate(st, spd);
    if (st == NpcState::Salute) {
        soa.phase_a[i] = std::min(1.0f, soa.phase_a[i] + dt * rate);
    } else {
        soa.phase_a[i] = std::fmod(soa.phase_a[i] + dt * rate, 1.0f);
    }
}

uint32_t lodFlag(uint8_t lod) {
    if (lod == 0u) return OSM_ACTOR_LOD_NEAR;
    if (lod == 1u) return OSM_ACTOR_LOD_MID;
    return OSM_ACTOR_LOD_FAR;
}

bool isMovingState(NpcState st) {
    return st == NpcState::Walk || st == NpcState::Run || st == NpcState::Carry;
}

uint32_t makeShipActorId(OsmShip ship, uint32_t slot) {
    return kShipActorBase ^ ((ship & 0x0FFFu) << 12) ^ (slot & 0x0FFFu);
}

uint32_t makeWorldActorId(uint32_t slot) {
    return kWorldActorBase + slot;
}

void projectTangent(float vx, float vy, float vz,
                    float ux, float uy, float uz,
                    float& ox, float& oy, float& oz) {
    const float d = vx * ux + vy * uy + vz * uz;
    ox = vx - ux * d;
    oy = vy - uy * d;
    oz = vz - uz * d;
}

bool normalize3(float& x, float& y, float& z) {
    const float lsq = x * x + y * y + z * z;
    if (lsq <= 1.0e-8f) return false;
    const float inv = 1.0f / std::sqrt(lsq);
    x *= inv;
    y *= inv;
    z *= inv;
    return true;
}

void turnTowardTangent(float& fx, float& fy, float& fz,
                       float tx, float ty, float tz,
                       float ux, float uy, float uz,
                       float max_rad) {
    float tfx = tx, tfy = ty, tfz = tz;
    projectTangent(tfx, tfy, tfz, ux, uy, uz, tfx, tfy, tfz);
    if (!normalize3(tfx, tfy, tfz)) return;

    float cfx = fx, cfy = fy, cfz = fz;
    projectTangent(cfx, cfy, cfz, ux, uy, uz, cfx, cfy, cfz);
    if (!normalize3(cfx, cfy, cfz)) {
        fx = tfx; fy = tfy; fz = tfz;
        return;
    }

    const float lx = uy * cfz - uz * cfy;
    const float ly = uz * cfx - ux * cfz;
    const float lz = ux * cfy - uy * cfx;
    const float dot_f = cfx * tfx + cfy * tfy + cfz * tfz;
    const float dot_l = lx * tfx + ly * tfy + lz * tfz;
    const float delta = std::atan2(dot_l, dot_f);
    const float step = std::max(-max_rad, std::min(max_rad, delta));
    const float c = std::cos(step);
    const float s = std::sin(step);
    float nfx = cfx * c + lx * s;
    float nfy = cfy * c + ly * s;
    float nfz = cfz * c + lz * s;
    if (normalize3(nfx, nfy, nfz)) {
        fx = nfx; fy = nfy; fz = nfz;
    }
}

uint32_t findRoomIndex(const ShipNavData& nav, uint32_t room_id) {
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return UINT32_MAX;
    return it->second;
}

uint32_t pickNonPrivateRoom(const ShipNavData& nav, uint32_t seed, uint32_t avoid_room_id = 0u, bool require_air = false) {
    if (nav.rooms.empty()) return 0u;
    std::vector<uint32_t> candidates;
    candidates.reserve(nav.rooms.size());
    for (const auto& r : nav.rooms) {
        if (ShipNav::roomAllowsAmbient(nav, r.room_id) && r.room_id != avoid_room_id && r.air >= 0.35f) {
            candidates.push_back(r.room_id);
        }
    }
    if (candidates.empty() && require_air) return 0u;
    if (candidates.empty()) {
        for (const auto& r : nav.rooms) {
            if (ShipNav::roomAllowsAmbient(nav, r.room_id) && r.room_id != avoid_room_id) candidates.push_back(r.room_id);
        }
    }
    if (candidates.empty()) {
        if (avoid_room_id != 0u && ShipNav::roomAllowsAmbient(nav, avoid_room_id)) {
            return avoid_room_id;
        }
        for (const auto& r : nav.rooms) {
            if (ShipNav::roomAllowsAmbient(nav, r.room_id)) return r.room_id;
        }
        return 0u;
    }
    return candidates[seed % candidates.size()];
}

uint32_t findRoomByClass(const ShipNavData& nav, RoomClass rc) {
    for (const auto& r : nav.rooms) {
        if (!r.is_private && r.room_class == rc) return r.room_id;
    }
    return 0u;
}

bool isPatrolRole(NpcRole role) {
    return role == NpcRole::Security ||
           role == NpcRole::ServiceDroid ||
           role == NpcRole::MooredVisitor ||
           role == NpcRole::Worker;
}

NpcState stateForShipSpot(const ShipSpotNode& sp, NpcRole role, RoomClass rclass, uint32_t seed) {
    if (sp.spot_kind == kSpotSeat || sp.posture == 1u) {
        if (sp.activity == "eat" || ((rclass == RoomClass::Mess || rclass == RoomClass::Bar) && (seed & 1u) != 0u)) {
            return NpcState::Eat;
        }
        return NpcState::Sit;
    }
    if (sp.spot_kind == kSpotWork) {
        if (sp.posture == 2u || sp.activity == "kneel" || sp.activity == "repair") {
            return NpcState::WorkKneel;
        }
        if (sp.activity.empty() &&
            (role == NpcRole::Engineer || role == NpcRole::RepairTech || role == NpcRole::HangarTech)) {
            return ((seed & 1u) != 0u) ? NpcState::WorkKneel : NpcState::WorkConsole;
        }
        return NpcState::WorkConsole;
    }
    if (ShipNav::isCitizenPostKind(sp.spot_kind) ||
        ShipNav::isStationDesignerKind(sp.spot_kind)) {
        return NpcState::WorkConsole;
    }
    if (ShipNav::isParkingSpotKind(sp.spot_kind)) {
        return ((seed & 1u) != 0u) ? NpcState::WorkKneel : NpcState::WorkConsole;
    }
    if (role == NpcRole::Engineer && (seed % 3u == 0u)) {
        return NpcState::WorkConsole;
    }
    return NpcState::Idle;
}

NpcState variedFallbackState(NpcRole role, uint32_t seed) {
    switch (role) {
        case NpcRole::Officer:
        case NpcRole::Crew:
        case NpcRole::Shopkeeper: {
            static constexpr NpcState kSeq[4] = {
                NpcState::WorkConsole, NpcState::Idle, NpcState::WorkConsole, NpcState::Sit
            };
            return kSeq[seed % 4u];
        }
        case NpcRole::Engineer:
        case NpcRole::HangarTech:
        case NpcRole::RepairTech: {
            static constexpr NpcState kSeq[3] = {
                NpcState::WorkKneel, NpcState::WorkConsole, NpcState::Idle
            };
            return kSeq[seed % 3u];
        }
        case NpcRole::Worker: {
            static constexpr NpcState kSeq[3] = {
                NpcState::WorkKneel, NpcState::Idle, NpcState::WorkConsole
            };
            return kSeq[seed % 3u];
        }
        case NpcRole::Passenger:
        case NpcRole::MooredVisitor: {
            static constexpr NpcState kSeq[4] = {
                NpcState::Idle, NpcState::Sit, NpcState::Eat, NpcState::Idle
            };
            return kSeq[seed % 4u];
        }
        case NpcRole::Security:
        case NpcRole::Garrison:
        case NpcRole::ServiceDroid:
        default: {
            static constexpr NpcState kSeq[3] = {
                NpcState::Idle, NpcState::WorkConsole, NpcState::Idle
            };
            return kSeq[seed % 3u];
        }
    }
}

float dwellForSpotAndRole(const ShipSpotNode* sp, NpcRole role, uint32_t seed) {
    if (isPatrolRole(role)) {
        return 18.0f + static_cast<float>(seed % 5u) * 4.5f; // 18..36 s
    }
    if (sp && sp->from_marker && sp->dwell_s > 0.5f) {
        return std::max(15.0f, std::min(180.0f, sp->dwell_s));
    }
    if (role == NpcRole::Passenger) {
        return 35.0f + static_cast<float>(seed % 6u) * 10.0f; // 35..85 s
    }
    return 45.0f + static_cast<float>(seed % 7u) * 10.0f; // 45..105 s
}

int scoreSpotForRole(const ShipSpotNode& sp, RoomClass rclass, NpcRole role,
                     uint32_t cur_room_id, uint32_t home_room_id, uint32_t task_seq, uint32_t seed) {
    int score = 0;
    if (isPatrolRole(role)) {
        if (sp.room_id != cur_room_id) score += 20;
    } else if ((task_seq % 4u) != 0u) {
        if (sp.room_id == cur_room_id) score += 22;
        if (sp.room_id == home_room_id) score += 10;
    } else {
        if (sp.room_id != cur_room_id) score += 15;
        if (cur_room_id != home_room_id && sp.room_id == home_room_id) score += 18;
    }
    switch (role) {
        case NpcRole::Engineer:
        case NpcRole::HangarTech:
        case NpcRole::RepairTech:
        case NpcRole::Worker:
            if (sp.spot_kind == kSpotWork || ShipNav::isParkingSpotKind(sp.spot_kind)) score += 35;
            if (rclass == RoomClass::Engineering || rclass == RoomClass::Hangar || rclass == RoomClass::Cargo) score += 15;
            break;
        case NpcRole::Passenger:
        case NpcRole::MooredVisitor:
            if (sp.spot_kind == kSpotSeat || sp.spot_kind == kSpotWaypoint) score += 30;
            if (rclass == RoomClass::Lounge || rclass == RoomClass::Mess || rclass == RoomClass::Bar) score += 20;
            break;
        case NpcRole::Officer:
        case NpcRole::Crew:
        case NpcRole::Shopkeeper:
            if (sp.spot_kind == kSpotWork || ShipNav::isCitizenPostKind(sp.spot_kind)) score += 30;
            else if (sp.spot_kind == kSpotSeat || sp.spot_kind == kSpotWaypoint) score += 18;
            if (rclass == RoomClass::Bridge || rclass == RoomClass::Ops || rclass == RoomClass::Bar) score += 10;
            break;
        case NpcRole::Security:
        case NpcRole::Garrison:
        case NpcRole::ServiceDroid:
        default:
            if (sp.spot_kind == kSpotWaypoint || ShipNav::isTroopPostKind(sp.spot_kind)) score += 30;
            break;
    }
    const uint32_t h = (sp.spot_id * 2654435761u) ^ (seed * 73856093u);
    score += static_cast<int>(h % 29u);
    return score;
}

} // namespace

// ---------------------------------------------------------------- CrowdSoA

void CrowdSoA::clear() {
    resize(0);
}

void CrowdSoA::reserve(size_t cap) {
    actor_id.reserve(cap); slot_idx.reserve(cap); frame_kind.reserve(cap); frame_handle.reserve(cap);
    domain_idx.reserve(cap); room_id.reserve(cap); target_room_id.reserve(cap); archetype.reserve(cap);
    outfit.reserve(cap); base_outfit.reserve(cap); tint_rgba.reserve(cap); scale.reserve(cap);
    role.reserve(cap); is_droid.reserve(cap); in_zero_g.reserve(cap); evading_player.reserve(cap);
    ghost_pass.reserve(cap); sheltered.reserve(cap); forced_blocked.reserve(cap); lod.reserve(cap);
    px.reserve(cap); py.reserve(cap); pz.reserve(cap);
    vx.reserve(cap); vy.reserve(cap); vz.reserve(cap);
    fx.reserve(cap); fy.reserve(cap); fz.reserve(cap);
    ux.reserve(cap); uy.reserve(cap); uz.reserve(cap);
    tx.reserve(cap); ty.reserve(cap); tz.reserve(cap);
    home_x.reserve(cap); home_y.reserve(cap); home_z.reserve(cap); home_room_id.reserve(cap);
    base_speed.reserve(cap); stride_phase.reserve(cap); stuck_timer.reserve(cap);
    last_prog_x.reserve(cap); last_prog_y.reserve(cap); last_prog_z.reserve(cap);
    unstuck_count.reserve(cap); tick_accum.reserve(cap);
    state.reserve(cap); duty_state.reserve(cap); clip_a.reserve(cap); clip_b.reserve(cap);
    phase_a.reserve(cap); phase_b.reserve(cap); blend.reserve(cap);
    head_yaw.reserve(cap); head_pitch.reserve(cap); state_timer.reserve(cap);
    activity_timer.reserve(cap); spot_idx.reserve(cap); arrival_state.reserve(cap);
    arrival_fx.reserve(cap); arrival_fy.reserve(cap); arrival_fz.reserve(cap);
    arrival_dwell.reserve(cap); task_seq.reserve(cap);
    prop_mesh.reserve(cap); cluster_id.reserve(cap); flags.reserve(cap);
    ship_order.reserve(cap); order_room_id.reserve(cap);
    paths.reserve(cap); path_cursor.reserve(cap);
    lift_phase.reserve(cap); lift_timer.reserve(cap); lift_hold_retries.reserve(cap);
    active_package.reserve(cap); city_loc.reserve(cap); bound_building.reserve(cap);
    doorway_timer.reserve(cap); offgrid_commute.reserve(cap); virtual_accum.reserve(cap);
    subtask_timer.reserve(cap); reserved_spot.reserve(cap); order_timer.reserve(cap);
    order_start_watch.reserve(cap);
}

void CrowdSoA::resize(size_t n) {
    actor_id.resize(n, 0); slot_idx.resize(n, 0); frame_kind.resize(n, 0); frame_handle.resize(n, 0);
    domain_idx.resize(n, UINT32_MAX); room_id.resize(n, 0); target_room_id.resize(n, 0); archetype.resize(n, 0);
    outfit.resize(n, OSM_OUTFIT_CIVILIAN); base_outfit.resize(n, OSM_OUTFIT_CIVILIAN);
    tint_rgba.resize(n, 0xFFFFFFFFu); scale.resize(n, 1.0f);
    role.resize(n, 0); is_droid.resize(n, 0); in_zero_g.resize(n, 0); evading_player.resize(n, 0);
    ghost_pass.resize(n, 0); sheltered.resize(n, 0); forced_blocked.resize(n, 0); lod.resize(n, 0);
    px.resize(n, 0.0f); py.resize(n, 0.0f); pz.resize(n, 0.0f);
    vx.resize(n, 0.0f); vy.resize(n, 0.0f); vz.resize(n, 0.0f);
    fx.resize(n, 0.0f); fy.resize(n, 1.0f); fz.resize(n, 0.0f);
    ux.resize(n, 0.0f); uy.resize(n, 0.0f); uz.resize(n, 1.0f);
    tx.resize(n, 0.0f); ty.resize(n, 0.0f); tz.resize(n, 0.0f);
    home_x.resize(n, 0.0f); home_y.resize(n, 0.0f); home_z.resize(n, 0.0f); home_room_id.resize(n, 0);
    base_speed.resize(n, 4.6f); stride_phase.resize(n, 0.0f); stuck_timer.resize(n, 0.0f);
    last_prog_x.resize(n, 0.0f); last_prog_y.resize(n, 0.0f); last_prog_z.resize(n, 0.0f);
    unstuck_count.resize(n, 0); tick_accum.resize(n, 0.0f);
    state.resize(n, static_cast<uint8_t>(NpcState::Idle));
    duty_state.resize(n, static_cast<uint8_t>(NpcState::Idle));
    clip_a.resize(n, OSM_CLIP_IDLE); clip_b.resize(n, OSM_CLIP_IDLE);
    phase_a.resize(n, 0.0f); phase_b.resize(n, 0.0f); blend.resize(n, 0.0f);
    head_yaw.resize(n, 0.0f); head_pitch.resize(n, 0.0f); state_timer.resize(n, 0.0f);
    activity_timer.resize(n, 14.0f); spot_idx.resize(n, UINT32_MAX);
    arrival_state.resize(n, static_cast<uint8_t>(NpcState::Idle));
    arrival_fx.resize(n, 0.0f); arrival_fy.resize(n, 1.0f); arrival_fz.resize(n, 0.0f);
    arrival_dwell.resize(n, 8.0f); task_seq.resize(n, 0u);
    prop_mesh.resize(n, 0); cluster_id.resize(n, 0); flags.resize(n, OSM_ACTOR_INTERACTABLE);
    ship_order.resize(n, static_cast<uint32_t>(ShipOrder::CarryOn)); order_room_id.resize(n, 0);
    paths.resize(n); path_cursor.resize(n, 0);
    lift_phase.resize(n, 0u); lift_timer.resize(n, 0.0f); lift_hold_retries.resize(n, 0u);
    active_package.resize(n, static_cast<uint8_t>(PackageKind::FallbackIdle));
    city_loc.resize(n, static_cast<uint8_t>(CityLocationMode::Outdoors));
    bound_building.resize(n, 0u);
    doorway_timer.resize(n, 0.0f);
    offgrid_commute.resize(n, 0u);
    virtual_accum.resize(n, 0.0f);
    subtask_timer.resize(n, 0.0f);
    reserved_spot.resize(n, UINT32_MAX);
    order_timer.resize(n, 0.0f);
    order_start_watch.resize(n, 0u);
}

// ---------------------------------------------------------------- Clip mapping

uint32_t CrowdSim::clipForState(NpcState st) {
    switch (st) {
        case NpcState::Idle:        return OSM_CLIP_IDLE;
        case NpcState::Walk:        return OSM_CLIP_WALK;
        case NpcState::Run:         return OSM_CLIP_RUN;
        case NpcState::Sit:         return OSM_CLIP_SIT;
        case NpcState::Eat:         return OSM_CLIP_SIT_EAT;
        case NpcState::WorkConsole: return OSM_CLIP_WORK_CONSOLE;
        case NpcState::WorkKneel:   return OSM_CLIP_WORK_KNEEL;
        case NpcState::TalkGesture: return OSM_CLIP_TALK_GESTURE;
        case NpcState::TalkNod:     return OSM_CLIP_TALK_NOD;
        case NpcState::Salute:      return OSM_CLIP_SALUTE;
        case NpcState::Brace:       return OSM_CLIP_BRACE;
        case NpcState::Sleep:       return OSM_CLIP_SLEEP;
        case NpcState::Carry:       return OSM_CLIP_CARRY;
        case NpcState::Cower:       return OSM_CLIP_COWER;
    }
    return OSM_CLIP_IDLE;
}

NpcState CrowdSim::representativeStateForClip(uint32_t clip_id) {
    if (clip_id <= OSM_CLIP_COWER) {
        return static_cast<NpcState>(clip_id);
    }
    return NpcState::Idle;
}

// ---------------------------------------------------------------- Config & Sync

void CrowdSim::setPlayerView(const OsmPlayerView& view) {
    m_player = view;
    m_hasPlayer = true;
}

void CrowdSim::populateShipActors(ShipBatch& batch,
                                  const std::vector<OsmRosterEntry>& roster,
                                  const IdentityStore& ids,
                                  uint32_t target_count) {
    CrowdSoA& s = batch.soa;
    s.clear();
    batch.clusters.clear();
    if (target_count == 0u || batch.nav.rooms.empty()) return;

    s.resize(target_count);
    const bool is_stn = ShipNav::isStation(batch.nav, batch.state);
    const bool has_moored = batch.nearby_moored > 0u ||
                            (batch.state.on & OSM_MOORED) != 0u ||
                            (batch.state.ship_flags & OSM_SHIP_DOCKED_IN_BAY) != 0u;

    // Gather specialized spot indices for station/ship role anchoring.
    std::vector<uint32_t> citizen_spots, troop_spots, park_spots, berth_spots, seat_spots, work_spots;
    for (uint32_t i = 0; i < batch.nav.spots.size(); ++i) {
        const auto& sp = batch.nav.spots[i];
        if (sp.spot_kind == kSpotStation || sp.occupied) continue;
        if (!ShipNav::roomAllowsAmbient(batch.nav, sp.room_id)) continue;
        if (ShipNav::isCitizenPostKind(sp.spot_kind)) citizen_spots.push_back(i);
        else if (ShipNav::isTroopPostKind(sp.spot_kind)) troop_spots.push_back(i);
        else if (ShipNav::isParkingSpotKind(sp.spot_kind)) park_spots.push_back(i);
        else if (sp.spot_kind == kSpotBerth) berth_spots.push_back(i);
        else if (sp.spot_kind == kSpotSeat) seat_spots.push_back(i);
        else if (sp.spot_kind == kSpotWork) work_spots.push_back(i);
    }

    // Reserve dedicated role slots deterministically and track spot usage to prevent stacking.
    std::vector<NpcRole> roles(target_count, is_stn ? NpcRole::Passenger : NpcRole::Crew);
    std::vector<uint32_t> spot_assign(target_count, UINT32_MAX);
    std::unordered_map<uint32_t, uint32_t> spot_use_count;
    uint32_t cursor = 0;

    if (is_stn) {
        for (uint32_t i = 0; i < citizen_spots.size() && cursor < target_count; ++i, ++cursor) {
            roles[cursor] = NpcRole::Shopkeeper;
            spot_assign[cursor] = citizen_spots[i];
        }
        for (uint32_t i = 0; i < troop_spots.size() && cursor < target_count; ++i, ++cursor) {
            roles[cursor] = NpcRole::Security;
            spot_assign[cursor] = troop_spots[i];
        }
        for (uint32_t i = 0; i < park_spots.size() && cursor < target_count; ++i, ++cursor) {
            roles[cursor] = NpcRole::HangarTech;
            spot_assign[cursor] = park_spots[i];
        }
        if (batch.state.park_spacecraft > 0u && park_spots.empty() && cursor < target_count) {
            roles[cursor++] = NpcRole::HangarTech;
        }
        if (batch.state.repair_secs > 0.0f && cursor < target_count) {
            roles[cursor++] = NpcRole::RepairTech;
        }
        if (has_moored && cursor < target_count) {
            roles[cursor++] = NpcRole::MooredVisitor;
        }
        if (batch.state.cargo_used > 1.0f && cursor < target_count) {
            roles[cursor++] = NpcRole::Worker;
        }
    } else if (cursor < target_count) {
        roles[cursor++] = NpcRole::Officer;
    }

    // Ensure a service droid on mid/large ships & stations.
    if (target_count >= 5u && cursor < target_count) {
        roles[cursor++] = NpcRole::ServiceDroid;
    }
    for (; cursor < target_count; ++cursor) {
        if (!is_stn) {
            roles[cursor] = (cursor % 4u == 1u) ? NpcRole::Engineer :
                            (cursor % 4u == 2u) ? NpcRole::Crew :
                            (cursor % 4u == 3u) ? NpcRole::Passenger : NpcRole::Security;
        } else {
            roles[cursor] = (cursor % 5u == 0u) ? NpcRole::MooredVisitor :
                            (cursor % 5u == 1u) ? NpcRole::HangarTech :
                            (cursor % 5u == 2u) ? NpcRole::Shopkeeper : NpcRole::Passenger;
        }
    }

    for (uint32_t i = 0; i < target_count; ++i) {
        const char* rname = (i < roster.size() && roster[i].occ_name[0]) ? roster[i].occ_name : nullptr;
        uint32_t pref_outfit = OSM_OUTFIT_UNIFORM;
        NpcState init_state = NpcState::Idle;
        switch (roles[i]) {
            case NpcRole::Officer:
            case NpcRole::Crew:          pref_outfit = OSM_OUTFIT_UNIFORM; init_state = NpcState::WorkConsole; break;
            case NpcRole::Engineer:
            case NpcRole::HangarTech:
            case NpcRole::RepairTech:    pref_outfit = OSM_OUTFIT_WORKWEAR; init_state = NpcState::WorkKneel; break;
            case NpcRole::Worker:        pref_outfit = OSM_OUTFIT_WORKWEAR; init_state = NpcState::Carry; break;
            case NpcRole::Security:
            case NpcRole::Garrison:      pref_outfit = OSM_OUTFIT_ARMOR; init_state = NpcState::Walk; break;
            case NpcRole::Shopkeeper:    pref_outfit = OSM_OUTFIT_CIVILIAN; init_state = NpcState::WorkConsole; break;
            case NpcRole::Passenger:
            case NpcRole::MooredVisitor: pref_outfit = OSM_OUTFIT_CIVILIAN; init_state = (i % 2u == 0u) ? NpcState::Sit : NpcState::Idle; break;
            case NpcRole::ServiceDroid:  pref_outfit = OSM_OUTFIT_WORKWEAR; init_state = NpcState::Walk; break;
            default:                     pref_outfit = OSM_OUTFIT_CIVILIAN; init_state = NpcState::Idle; break;
        }

        const NpcIdentity id = ids.generate(batch.nav.design_id ? batch.nav.design_id : batch.ship,
                                            i, rname, batch.state.dominant_species, pref_outfit);
        s.actor_id[i] = makeShipActorId(batch.ship, i);
        s.slot_idx[i] = i;
        s.frame_kind[i] = OSM_FRAME_SHIP;
        s.frame_handle[i] = batch.ship;
        s.outfit[i] = pref_outfit;
        s.base_outfit[i] = pref_outfit;
        s.tint_rgba[i] = id.accent_primary_rgba;
        s.scale[i] = (roles[i] == NpcRole::ServiceDroid) ? 0.72f : id.scale;
        s.role[i] = static_cast<uint8_t>(roles[i]);
        s.is_droid[i] = (roles[i] == NpcRole::ServiceDroid) ? 1u : 0u;
        s.base_speed[i] = (roles[i] == NpcRole::ServiceDroid) ? 3.8f : id.walk_speed;
        s.stride_phase[i] = id.stride_phase;
        s.phase_a[i] = id.stride_phase;
        s.state[i] = static_cast<uint8_t>(init_state);
        s.duty_state[i] = static_cast<uint8_t>(init_state);
        s.clip_a[i] = clipForState(init_state);
        s.clip_b[i] = s.clip_a[i];
        s.tick_accum[i] = static_cast<float>(i % 5u) * 0.01f;

        uint32_t room_id = 0;
        float sx = 0.0f, sy = 0.0f, sz = 0.0f;
        float fx = 0.0f, fy = 1.0f, fz = 0.0f;
        uint32_t chosen_spot = UINT32_MAX;

        if (spot_assign[i] != UINT32_MAX) {
            chosen_spot = spot_assign[i];
        } else if (!seat_spots.empty() && roles[i] == NpcRole::Passenger) {
            chosen_spot = seat_spots[i % seat_spots.size()];
        } else if (!work_spots.empty() && (roles[i] == NpcRole::Engineer || roles[i] == NpcRole::Crew)) {
            chosen_spot = work_spots[i % work_spots.size()];
        }

        if (chosen_spot != UINT32_MAX) {
            const auto& sp = batch.nav.spots[chosen_spot];
            room_id = sp.room_id;
            sx = sp.pos[0]; sy = sp.pos[1]; sz = sp.pos[2];
            fx = sp.facing[0]; fy = sp.facing[1]; fz = sp.facing[2];
            const uint32_t reuse = spot_use_count[chosen_spot]++;
            if (reuse == 0u) {
                s.spot_idx[i] = chosen_spot;
                const uint32_t sp_ridx = findRoomIndex(batch.nav, room_id);
                const RoomClass rclass = (sp_ridx != UINT32_MAX) ? batch.nav.rooms[sp_ridx].room_class : RoomClass::Unknown;
                init_state = stateForShipSpot(sp, roles[i], rclass, i);
                if (roles[i] == NpcRole::Worker && init_state == NpcState::Carry) init_state = NpcState::WorkKneel;
            } else {
                const float angle = static_cast<float>(reuse - 1u) * 2.3999632f; // golden-angle spread
                const float radius = 2.6f * (1.0f + 0.35f * static_cast<float>((reuse - 1u) / 6u));
                float cand[3] = { sx + std::cos(angle) * radius, sy + std::sin(angle) * radius, sz };
                const uint32_t sp_ridx = findRoomIndex(batch.nav, room_id);
                if (sp_ridx != UINT32_MAX) {
                    const auto& r = batch.nav.rooms[sp_ridx];
                    cand[0] = std::max(r.bbox_min[0] + 0.8f, std::min(r.bbox_max[0] - 0.8f, cand[0]));
                    cand[1] = std::max(r.bbox_min[1] + 0.8f, std::min(r.bbox_max[1] - 0.8f, cand[1]));
                }
                if (ShipNav::roomHasFloorGrid(batch.nav, room_id)) {
                    float near_p[3];
                    if (ShipNav::isPointWalkableInRoom(batch.nav, room_id, cand, 4.0f)) {
                        sx = cand[0]; sy = cand[1]; sz = cand[2];
                    } else if (ShipNav::nearestWalkablePointInRoom(batch.nav, room_id, cand, near_p, 4)) {
                        sx = near_p[0]; sy = near_p[1]; sz = near_p[2];
                    }
                } else {
                    sx = cand[0]; sy = cand[1]; sz = cand[2];
                }
            }
        } else {
            room_id = pickNonPrivateRoom(batch.nav, i);
            const uint32_t ridx = findRoomIndex(batch.nav, room_id);
            if (ridx != UINT32_MAX) {
                float wp[3];
                if (ShipNav::pickWalkablePointInRoom(batch.nav, room_id, i * 37u + 13u, nullptr, 0.0f, wp)) {
                    sx = wp[0]; sy = wp[1]; sz = wp[2];
                } else {
                    const auto& r = batch.nav.rooms[ridx];
                    float anchor[3];
                    ShipNav::roomFloorAnchor(r, anchor);
                    const float ox = static_cast<float>(static_cast<int>(i % 5u) - 2) * 2.0f;
                    const float oy = static_cast<float>(static_cast<int>((i / 5u) % 5u) - 2) * 2.0f;
                    sx = std::max(r.bbox_min[0] + 1.0f, std::min(r.bbox_max[0] - 1.0f, anchor[0] + ox));
                    sy = std::max(r.bbox_min[1] + 1.0f, std::min(r.bbox_max[1] - 1.0f, anchor[1] + oy));
                    sz = anchor[2];
                }
            }
        }

        float spawn_up[3] = { 0.0f, 0.0f, 1.0f };
        const uint32_t ridx = findRoomIndex(batch.nav, room_id);
        if (ridx != UINT32_MAX) {
            const auto& r = batch.nav.rooms[ridx];
            spawn_up[0] = r.gravity_up[0];
            spawn_up[1] = r.gravity_up[1];
            spawn_up[2] = r.gravity_up[2];
            s.ux[i] = spawn_up[0];
            s.uy[i] = spawn_up[1];
            s.uz[i] = spawn_up[2];
            s.in_zero_g[i] = (r.gravity_type == static_cast<uint32_t>(GravityType::Zero)) ? 1u : 0u;
        }
        float spawn_pos[3] = { sx, sy, sz };
        ShipNav::snapToShipFloor(batch.ship, spawn_pos, spawn_up, 2.5f, 8.0f);
        sx = spawn_pos[0]; sy = spawn_pos[1]; sz = spawn_pos[2];

        const float init_dwell = isPatrolRole(roles[i])
                                     ? (10.0f + static_cast<float>((i * 7u) % 13u))
                                     : (30.0f + static_cast<float>((i * 19u + 7u) % 66u));
        s.state[i] = static_cast<uint8_t>(init_state);
        s.duty_state[i] = static_cast<uint8_t>(init_state);
        s.clip_a[i] = clipForState(init_state);
        s.clip_b[i] = s.clip_a[i];
        s.state_timer[i] = init_dwell;
        s.activity_timer[i] = 10.0f + static_cast<float>((i * 11u + 3u) % 13u);
        s.arrival_state[i] = static_cast<uint8_t>(init_state);
        s.arrival_fx[i] = fx; s.arrival_fy[i] = fy; s.arrival_fz[i] = fz;
        s.arrival_dwell[i] = init_dwell;
        s.room_id[i] = room_id;
        s.target_room_id[i] = room_id;
        s.home_room_id[i] = room_id;
        s.px[i] = sx; s.py[i] = sy; s.pz[i] = sz;
        s.tx[i] = sx; s.ty[i] = sy; s.tz[i] = sz;
        s.home_x[i] = sx; s.home_y[i] = sy; s.home_z[i] = sz;
        s.last_prog_x[i] = sx; s.last_prog_y[i] = sy; s.last_prog_z[i] = sz;
        s.fx[i] = fx; s.fy[i] = fy; s.fz[i] = fz;
        s.flags[i] = static_cast<uint32_t>(OSM_ACTOR_INTERACTABLE) |
                     (m_shadowsEnabled ? static_cast<uint32_t>(OSM_ACTOR_CAST_SHADOW) : 0u);
    }
    // Only dedicated roaming roles (ServiceDroid, Security) begin patrolling immediately on spawn;
    // stationed crew and passengers settle at their posts first.
    for (uint32_t i = 0; i < target_count; ++i) {
        if (s.role[i] == static_cast<uint8_t>(NpcRole::ServiceDroid) ||
            s.role[i] == static_cast<uint8_t>(NpcRole::Security)) {
            assignShipNextTask(batch, s, i, i * 53u + 7u);
        }
    }
    batch.cluster_refresh_timer = 4.0f;
    rebuildClusters(batch.soa, batch.clusters, OSM_FRAME_SHIP, batch.ship, !ShipNav::isCloaked(batch.state), &batch.nav);
}

void CrowdSim::assignShipEvacuationTarget(ShipBatch& batch, uint32_t idx, uint32_t avoid_room_id) {
    CrowdSoA& s = batch.soa;
    const uint32_t safe_room = pickNonPrivateRoom(batch.nav, idx + 1u, avoid_room_id, true);
    if (safe_room == 0u || safe_room == avoid_room_id) {
        s.target_room_id[idx] = avoid_room_id;
        s.paths[idx].clear();
        s.path_cursor[idx] = 0u;
        s.tx[idx] = s.px[idx];
        s.ty[idx] = s.py[idx];
        s.tz[idx] = s.pz[idx];
        return;
    }
    const uint32_t ridx = findRoomIndex(batch.nav, safe_room);
    if (ridx == UINT32_MAX) return;
    const ShipRoomNode& dst = batch.nav.rooms[ridx];
    float anchor[3];
    if (!ShipNav::pickWalkablePointInRoom(batch.nav, safe_room, idx * 31u + 5u, nullptr, 0.0f, anchor)) {
        ShipNav::roomFloorAnchor(dst, anchor);
    }
    s.target_room_id[idx] = safe_room;
    s.tx[idx] = anchor[0];
    s.ty[idx] = anchor[1];
    s.tz[idx] = anchor[2];

    const float start[3] = { s.px[idx], s.py[idx], s.pz[idx] };
    std::vector<ShipWaypoint> wps;
    s.lift_phase[idx] = 0u;
    s.lift_timer[idx] = 0.0f;
    s.lift_hold_retries[idx] = 0u;
    if (ShipNav::findPath(batch.nav, s.room_id[idx], start, safe_room, anchor, wps, true)) {
        auto& p = s.paths[idx];
        p.clear();
        p.reserve(wps.size());
        for (const auto& w : wps) {
            p.push_back({ w.room_id, w.pos[0], w.pos[1], w.pos[2],
                          w.gravity_up[0], w.gravity_up[1], w.gravity_up[2], w.edge_kind, w.transit_kind });
        }
        s.path_cursor[idx] = 0u;
        s.state[idx] = static_cast<uint8_t>(NpcState::Run);
        s.clip_a[idx] = OSM_CLIP_RUN;
    } else {
        s.paths[idx].clear();
        s.path_cursor[idx] = 0u;
        s.state[idx] = static_cast<uint8_t>(NpcState::Cower);
        s.clip_a[idx] = OSM_CLIP_COWER;
    }
}

void CrowdSim::assignShipNextTask(const ShipBatch& batch, CrowdSoA& s, uint32_t idx, uint32_t seed,
                                  bool same_room_only) {
    if (batch.nav.rooms.empty()) return;
    ++s.task_seq[idx];
    s.cluster_id[idx] = 0u;
    s.lift_phase[idx] = 0u;
    s.lift_timer[idx] = 0.0f;
    s.lift_hold_retries[idx] = 0u;
    const uint32_t cur_rid = s.room_id[idx];
    const NpcRole role = static_cast<NpcRole>(s.role[idx]);
    const uint32_t prev_spot = s.spot_idx[idx];

    struct Cand { uint32_t spot; int score; };
    std::vector<Cand> cands;
    cands.reserve(batch.nav.spots.size());

    for (uint32_t si = 0; si < static_cast<uint32_t>(batch.nav.spots.size()); ++si) {
        if (si == prev_spot) continue;
        const ShipSpotNode& sp = batch.nav.spots[si];
        if (sp.spot_kind == kSpotStation || sp.occupied) continue;
        if (same_room_only && sp.room_id != cur_rid) continue;
        if (!ShipNav::roomAllowsAmbient(batch.nav, sp.room_id)) continue;
        const uint32_t sp_ridx = findRoomIndex(batch.nav, sp.room_id);
        if (sp_ridx == UINT32_MAX || batch.nav.rooms[sp_ridx].air < 0.35f) continue;
        if (vecDist3(s.px[idx], s.py[idx], s.pz[idx], sp.pos[0], sp.pos[1], sp.pos[2]) < 3.5f) continue;

        bool claimed = false;
        for (size_t j = 0; j < s.size(); ++j) {
            if (static_cast<uint32_t>(j) != idx && s.spot_idx[j] == si) {
                claimed = true;
                break;
            }
        }
        if (claimed) continue;

        cands.push_back({ si, scoreSpotForRole(sp, batch.nav.rooms[sp_ridx].room_class, role, cur_rid,
                                               s.home_room_id[idx], s.task_seq[idx], seed + s.task_seq[idx] * 17u) });
    }

    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        return a.score > b.score;
    });

    const float start[3] = { s.px[idx], s.py[idx], s.pz[idx] };
    const size_t tries = std::min<size_t>(cands.size(), 6u);
    std::vector<ShipWaypoint> wps;
    for (size_t t = 0; t < tries; ++t) {
        const uint32_t si = cands[t].spot;
        const ShipSpotNode& sp = batch.nav.spots[si];
        float dst_pos[3] = { sp.pos[0], sp.pos[1], sp.pos[2] };
        ShipNav::snapToShipFloor(batch.ship, dst_pos, sp.gravity_up, 2.5f, 8.0f);
        wps.clear();
        if (!ShipNav::findPath(batch.nav, cur_rid, start, sp.room_id, dst_pos, wps, true)) continue;

        const uint32_t sp_ridx = findRoomIndex(batch.nav, sp.room_id);
        const RoomClass rclass = (sp_ridx != UINT32_MAX) ? batch.nav.rooms[sp_ridx].room_class : RoomClass::Unknown;
        const NpcState arr_st = stateForShipSpot(sp, role, rclass, seed + s.task_seq[idx]);
        const float dwell = dwellForSpotAndRole(&sp, role, seed + s.task_seq[idx]);
        const NpcState move_st = (role == NpcRole::Worker && (s.task_seq[idx] & 1u) == 0u) ? NpcState::Carry : NpcState::Walk;

        s.spot_idx[idx] = si;
        s.target_room_id[idx] = sp.room_id;
        s.tx[idx] = dst_pos[0]; s.ty[idx] = dst_pos[1]; s.tz[idx] = dst_pos[2];
        s.arrival_state[idx] = static_cast<uint8_t>(arr_st);
        s.arrival_fx[idx] = sp.facing[0]; s.arrival_fy[idx] = sp.facing[1]; s.arrival_fz[idx] = sp.facing[2];
        s.arrival_dwell[idx] = dwell;

        auto& p = s.paths[idx];
        p.clear();
        p.reserve(wps.size());
        for (const auto& w : wps) {
            p.push_back({ w.room_id, w.pos[0], w.pos[1], w.pos[2],
                          w.gravity_up[0], w.gravity_up[1], w.gravity_up[2], w.edge_kind, w.transit_kind });
        }
        s.path_cursor[idx] = 0u;
        s.state[idx] = static_cast<uint8_t>(move_st);
        s.clip_a[idx] = clipForState(move_st);
        s.state_timer[idx] = dwell;
        return;
    }

    s.spot_idx[idx] = UINT32_MAX;
    assignShipRoamTarget(batch, s, idx, seed + s.task_seq[idx], same_room_only);
}

void CrowdSim::assignShipRoamTarget(const ShipBatch& batch, CrowdSoA& s, uint32_t idx, uint32_t seed,
                                    bool same_room_only) {
    if (batch.nav.rooms.empty()) return;
    s.lift_phase[idx] = 0u;
    s.lift_timer[idx] = 0.0f;
    s.lift_hold_retries[idx] = 0u;
    const uint32_t cur_rid = s.room_id[idx];
    const NpcRole role = static_cast<NpcRole>(s.role[idx]);
    const bool stay_local = same_room_only || (!isPatrolRole(role) && (s.task_seq[idx] % 4u) != 0u);
    uint32_t dst_rid = stay_local ? cur_rid : pickNonPrivateRoom(batch.nav, seed, cur_rid);
    if (dst_rid == 0u) dst_rid = cur_rid;
    const uint32_t ridx = findRoomIndex(batch.nav, dst_rid);
    if (ridx == UINT32_MAX) return;
    const ShipRoomNode& dst = batch.nav.rooms[ridx];
    const float cur_pos[3] = { s.px[idx], s.py[idx], s.pz[idx] };
    float anchor[3];
    if (!ShipNav::pickWalkablePointInRoom(batch.nav, dst_rid, seed ^ (idx * 2654435761u),
                                          (dst_rid == cur_rid) ? cur_pos : nullptr, 6.0f, anchor)) {
        ShipNav::roomFloorAnchor(dst, anchor);
        if (dst_rid == cur_rid) {
            // Pick a point in the opposite quadrant so same-room roaming always moves clearly.
            const float half_x = std::max(0.5f, 0.5f * (dst.bbox_max[0] - dst.bbox_min[0]) - 1.0f);
            const float half_y = std::max(0.5f, 0.5f * (dst.bbox_max[1] - dst.bbox_min[1]) - 1.0f);
            const float sx = (s.px[idx] >= anchor[0]) ? -1.0f : 1.0f;
            const float sy = (s.py[idx] >= anchor[1]) ? -1.0f : 1.0f;
            const float frac_x = 0.55f + 0.35f * static_cast<float>(seed % 3u) * 0.5f;
            const float frac_y = 0.55f + 0.35f * static_cast<float>((seed / 3u) % 3u) * 0.5f;
            anchor[0] = std::max(dst.bbox_min[0] + 0.75f, std::min(dst.bbox_max[0] - 0.75f, dst.center[0] + sx * half_x * frac_x));
            anchor[1] = std::max(dst.bbox_min[1] + 0.75f, std::min(dst.bbox_max[1] - 0.75f, dst.center[1] + sy * half_y * frac_y));
        } else {
            // Spread roaming destinations across the room so NPCs never pile onto one exact anchor.
            const float safe_hx = std::max(0.0f, 0.5f * (dst.bbox_max[0] - dst.bbox_min[0]) - 1.0f);
            const float safe_hy = std::max(0.0f, 0.5f * (dst.bbox_max[1] - dst.bbox_min[1]) - 1.0f);
            const uint32_t mix = seed ^ (idx * 2654435761u);
            const float ox = (static_cast<float>(mix % 101u) / 50.0f - 1.0f) * 0.35f * safe_hx;
            const float oy = (static_cast<float>((mix / 101u) % 101u) / 50.0f - 1.0f) * 0.35f * safe_hy;
            anchor[0] = std::max(dst.bbox_min[0] + 1.0f, std::min(dst.bbox_max[0] - 1.0f, anchor[0] + ox));
            anchor[1] = std::max(dst.bbox_min[1] + 1.0f, std::min(dst.bbox_max[1] - 1.0f, anchor[1] + oy));
        }
        ShipNav::snapToShipFloor(batch.ship, anchor, dst.gravity_up, 2.5f, 8.0f);
    }
    const NpcState arr_st = variedFallbackState(role, seed);
    const float dwell = dwellForSpotAndRole(nullptr, role, seed);
    const NpcState move_st = (role == NpcRole::Worker && (s.task_seq[idx] & 1u) == 0u) ? NpcState::Carry : NpcState::Walk;
    s.arrival_state[idx] = static_cast<uint8_t>(arr_st);
    s.arrival_fx[idx] = 0.0f; s.arrival_fy[idx] = 0.0f; s.arrival_fz[idx] = 0.0f;
    s.arrival_dwell[idx] = dwell;
    s.target_room_id[idx] = dst_rid;
    s.tx[idx] = anchor[0]; s.ty[idx] = anchor[1]; s.tz[idx] = anchor[2];
    const float start[3] = { s.px[idx], s.py[idx], s.pz[idx] };
    std::vector<ShipWaypoint> wps;
    if (ShipNav::findPath(batch.nav, cur_rid, start, dst_rid, anchor, wps, true)) {
        auto& p = s.paths[idx];
        p.clear();
        p.reserve(wps.size());
        for (const auto& w : wps) {
            p.push_back({ w.room_id, w.pos[0], w.pos[1], w.pos[2],
                          w.gravity_up[0], w.gravity_up[1], w.gravity_up[2], w.edge_kind, w.transit_kind });
        }
        s.path_cursor[idx] = 0u;
        s.state[idx] = static_cast<uint8_t>(move_st);
        s.clip_a[idx] = clipForState(move_st);
    }
    s.state_timer[idx] = dwell;
}

void CrowdSim::updateShipReactivity(ShipBatch& batch) {
    CrowdSoA& s = batch.soa;
    const OsmShipState& st = batch.state;
    const bool cloaked = ShipNav::isCloaked(st);
    const bool red_alert = (st.has & OSM_HAS_ALERT) != 0u && st.alert == OSM_RED;
    const bool ftl_brace = (st.has & OSM_HAS_FTL) != 0u &&
                           (st.ftl_state == OSM_FTL_CHARGING || st.ftl_state == OSM_FTL_ENGAGED);
    const bool power_off_in_space = (st.has & OSM_HAS_ON) != 0u &&
                                    (st.on & OSM_POWER_PLANT) == 0u &&
                                    (st.on & OSM_LANDED) == 0u;
    const bool landed = (st.has & OSM_HAS_ON) != 0u && (st.on & OSM_LANDED) != 0u;
    const uint32_t airlock_room = landed ? findRoomByClass(batch.nav, RoomClass::Airlock) : 0u;
    const uint32_t quarters_room = m_shipNightOverride ? findRoomByClass(batch.nav, RoomClass::Quarters) : 0u;

    batch.speed_scale = cloaked ? 0.45f : (red_alert ? 1.25f : 1.0f);

    for (uint32_t i = 0; i < s.size(); ++i) {
        // Never overwrite actors currently hidden inside teleporter-lift transit.
        if (s.lift_phase[i] == 2u) continue;
        const uint32_t rid = s.room_id[i];
        const uint32_t ridx = findRoomIndex(batch.nav, rid);
        const ShipRoomNode* room = (ridx != UINT32_MAX) ? &batch.nav.rooms[ridx] : nullptr;

        if (room) {
            s.ux[i] = room->gravity_up[0];
            s.uy[i] = room->gravity_up[1];
            s.uz[i] = room->gravity_up[2];
        }

        const bool room_zero_g = (room && room->gravity_type == static_cast<uint32_t>(GravityType::Zero)) ||
                                 power_off_in_space;
        s.in_zero_g[i] = room_zero_g ? 1u : 0u;

        // Effective room air honors live OSM_EVENT_AIR_LOST overrides as well as cached nav air.
        float room_air = room ? room->air : 1.0f;
        const auto oit = batch.room_air_override.find(rid);
        if (oit != batch.room_air_override.end()) room_air = std::min(room_air, oit->second);

        // Decompression -> human vacsuit swap + evacuate (without clobbering active evac path!).
        const bool depressurized = (room_air < 0.35f);
        if (depressurized) {
            if (!s.is_droid[i]) {
                s.outfit[i] = OSM_OUTFIT_VACSUIT;
                if (s.target_room_id[i] == rid || s.paths[i].empty()) {
                    assignShipEvacuationTarget(batch, i, rid);
                }
            }
            continue;
        } else if (!s.is_droid[i] && s.outfit[i] == OSM_OUTFIT_VACSUIT &&
                   s.base_outfit[i] != OSM_OUTFIT_VACSUIT) {
            s.outfit[i] = s.base_outfit[i];
        }

        // Active fire in room -> cower or evacuate!
        auto fit = batch.room_fire_timer.find(rid);
        if (fit != batch.room_fire_timer.end() && fit->second > 0.0f) {
            if (i % 2u == 0u) {
                s.state[i] = static_cast<uint8_t>(NpcState::Cower);
                s.clip_a[i] = OSM_CLIP_COWER;
                s.flags[i] &= ~OSM_ACTOR_TALKING;
            } else if (s.target_room_id[i] == rid || s.paths[i].empty()) {
                assignShipEvacuationTarget(batch, i, rid);
            }
            continue;
        }

        // Red alert / FTL brace / combat hit / Zero-G -> brace!
        if (red_alert || ftl_brace || batch.combat_brace_timer > 0.0f || room_zero_g) {
            s.state[i] = static_cast<uint8_t>(NpcState::Brace);
            s.clip_a[i] = OSM_CLIP_BRACE;
            s.flags[i] &= ~OSM_ACTOR_TALKING;
            continue;
        }

        // Recover cleanly back to duty state once emergency conditions clear.
        if (s.state[i] == static_cast<uint8_t>(NpcState::Brace) ||
            s.state[i] == static_cast<uint8_t>(NpcState::Cower)) {
            s.state[i] = s.duty_state[i];
            s.clip_a[i] = clipForState(static_cast<NpcState>(s.state[i]));
        }

        // Ship order ClearRoom overrides casual behavior.
        if (s.ship_order[i] == static_cast<uint32_t>(ShipOrder::ClearRoom) &&
            s.order_room_id[i] == rid) {
            if (s.target_room_id[i] == rid || s.paths[i].empty()) {
                assignShipEvacuationTarget(batch, i, rid);
            }
            continue;
        }
        if (s.ship_order[i] == static_cast<uint32_t>(ShipOrder::StandAtEase)) {
            s.state[i] = static_cast<uint8_t>(NpcState::Idle);
            s.clip_a[i] = OSM_CLIP_IDLE;
            continue;
        }

        // Cloak hush suppresses talking and drops bustle.
        if (cloaked) {
            s.flags[i] &= ~OSM_ACTOR_TALKING;
            if (s.state[i] == static_cast<uint8_t>(NpcState::TalkGesture) ||
                s.state[i] == static_cast<uint8_t>(NpcState::TalkNod)) {
                s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                s.clip_a[i] = OSM_CLIP_IDLE;
            }
            continue;
        }

        // Night watch sends off-duty crew to quarters/sleep.
        if (m_shipNightOverride && quarters_room != 0u &&
            s.role[i] == static_cast<uint8_t>(NpcRole::Passenger) && rid == quarters_room) {
            s.state[i] = static_cast<uint8_t>(NpcState::Sleep);
            s.clip_a[i] = OSM_CLIP_SLEEP;
            continue;
        }

        // Landed ships gather a couple NPCs at the airlock via ShipNav::findPath.
        if (landed && airlock_room != 0u && i < 2u && rid != airlock_room &&
            s.target_room_id[i] != airlock_room) {
            const uint32_t ar = findRoomIndex(batch.nav, airlock_room);
            if (ar != UINT32_MAX) {
                float anchor[3];
                if (!ShipNav::pickWalkablePointInRoom(batch.nav, airlock_room, i * 29u + 3u, nullptr, 0.0f, anchor)) {
                    ShipNav::roomFloorAnchor(batch.nav.rooms[ar], anchor);
                }
                s.target_room_id[i] = airlock_room;
                s.tx[i] = anchor[0]; s.ty[i] = anchor[1]; s.tz[i] = anchor[2];
                const float start[3] = { s.px[i], s.py[i], s.pz[i] };
                std::vector<ShipWaypoint> wps;
                if (ShipNav::findPath(batch.nav, rid, start, airlock_room, anchor, wps, true)) {
                    auto& p = s.paths[i];
                    p.clear();
                    p.reserve(wps.size());
                    for (const auto& w : wps) {
                        p.push_back({ w.room_id, w.pos[0], w.pos[1], w.pos[2],
                                      w.gravity_up[0], w.gravity_up[1], w.gravity_up[2], w.edge_kind, w.transit_kind });
                    }
                    s.lift_phase[i] = 0u;
                    s.lift_timer[i] = 0.0f;
                    s.lift_hold_retries[i] = 0u;
                    s.path_cursor[i] = 0u;
                    s.state[i] = static_cast<uint8_t>(NpcState::Walk);
                    s.clip_a[i] = OSM_CLIP_WALK;
                }
            }
        }
    }
}

void CrowdSim::syncShip(OsmShip ship,
                        const ShipNavData& nav,
                        const OsmShipState& state,
                        const std::vector<OsmRosterEntry>& roster,
                        const IdentityStore& ids,
                        Density density,
                        uint32_t nearby_moored_or_docked) {
    ShipBatch& batch = m_ships[ship];
    const bool design_changed = (batch.initialized && batch.nav.design_id != nav.design_id);
    const bool nav_changed = (!batch.initialized || design_changed || batch.nav_revision != nav.revision);
    batch.ship = ship;
    if (nav_changed) {
        const bool air_changed = (!batch.initialized || design_changed || batch.air_revision != nav.air_revision);
        batch.nav = nav;
        batch.nav_revision = nav.revision;
        batch.air_revision = nav.air_revision;
        auto& rev_table = overrideAirRevTable();
        const ShipAirOverrideKey ov_key{ this, ship };
        if (!batch.initialized || design_changed) {
            batch.room_air_override.clear();
            batch.room_fire_timer.clear();
            rev_table.erase(ov_key);
        } else if (air_changed) {
            // Clear a room's local air override only when that specific room's air revision
            // bumped (e.g., updateRoomAir on that room) and its new air is >= 0.35f, so
            // updating room_a never clears room_b's active decompression override.
            auto rit_map = rev_table.find(ov_key);
            for (auto it = batch.room_air_override.begin(); it != batch.room_air_override.end(); ) {
                const uint32_t room_id = it->first;
                const uint32_t cur_rev = getRoomAirRevision(batch.nav.design_id, room_id);
                uint32_t saved_rev = 0u;
                if (rit_map != rev_table.end()) {
                    const auto sit = rit_map->second.find(room_id);
                    if (sit != rit_map->second.end()) saved_rev = sit->second;
                }
                const uint32_t ridx = findRoomIndex(batch.nav, room_id);
                if (cur_rev != saved_rev && ridx != UINT32_MAX && batch.nav.rooms[ridx].air >= 0.35f) {
                    if (rit_map != rev_table.end()) rit_map->second.erase(room_id);
                    it = batch.room_air_override.erase(it);
                } else {
                    if (cur_rev != saved_rev && rit_map != rev_table.end()) {
                        rit_map->second[room_id] = cur_rev;
                    }
                    ++it;
                }
            }
            if (rit_map != rev_table.end() && rit_map->second.empty()) {
                rev_table.erase(rit_map);
            }
        }
        // Keep surviving local decompression overrides reflected in batch.nav.rooms air so
        // evacuation target selection continues avoiding still-depressurized rooms.
        for (const auto& ov : batch.room_air_override) {
            const uint32_t ridx = findRoomIndex(batch.nav, ov.first);
            if (ridx != UINT32_MAX) {
                batch.nav.rooms[ridx].air = std::min(batch.nav.rooms[ridx].air, ov.second);
            }
        }
    }
    batch.state = state;
    batch.nearby_moored = nearby_moored_or_docked;

    const uint32_t target = ShipNav::computeTargetNpcCount(
        batch.nav, state, static_cast<uint32_t>(roster.size()), density, nearby_moored_or_docked);

    if (!batch.initialized || design_changed || batch.soa.size() != target) {
        populateShipActors(batch, roster, ids, target);
        batch.initialized = true;
    }
    updateShipReactivity(batch);
}

void CrowdSim::removeShip(OsmShip ship) {
    overrideAirRevTable().erase(ShipAirOverrideKey{ this, ship });
    m_ships.erase(ship);
}

void CrowdSim::populateWorldActors(WorldBatch& batch,
                                   const CityNav& city_nav,
                                   const IdentityStore& ids,
                                   uint32_t target_count) {
    CrowdSoA& s = batch.soa;
    s.clear();
    batch.clusters.clear();
    batch.grids = city_nav.domains();
    batch.domain_keys.clear();
    batch.domain_bounds_min_x.clear();
    batch.domain_bounds_max_x.clear();
    batch.domain_bounds_min_y.clear();
    batch.domain_bounds_max_y.clear();
    batch.domain_ref_z.clear();
    batch.building_ent_x.clear();
    batch.building_ent_y.clear();
    batch.building_ent_z.clear();
    batch.building_dom_idx.clear();
    batch.needs_path.clear();
    batch.repath_cursor = 0u;

    const auto& domains = city_nav.domains();
    for (const auto& d : domains) {
        batch.domain_keys.push_back(d.key);
        batch.domain_bounds_min_x.push_back(d.origin_x + 4.0f);
        batch.domain_bounds_max_x.push_back(d.origin_x + static_cast<float>(d.width) * d.cell_size - 4.0f);
        batch.domain_bounds_min_y.push_back(d.origin_y + 4.0f);
        batch.domain_bounds_max_y.push_back(d.origin_y + static_cast<float>(d.height) * d.cell_size - 4.0f);
        batch.domain_ref_z.push_back(d.ref_alt_msl);
    }

    for (const auto& b : city_nav.buildings()) {
        uint32_t di = 0;
        for (uint32_t k = 0; k < batch.domain_keys.size(); ++k) {
            if (batch.domain_keys[k] == b.domain) {
                di = k;
                break;
            }
        }
        batch.building_ent_x.push_back(b.entrance_xyz[0]);
        batch.building_ent_y.push_back(b.entrance_xyz[1]);
        batch.building_ent_z.push_back(b.entrance_xyz[2]);
        batch.building_dom_idx.push_back(di);
    }

    if (target_count == 0u || domains.empty()) return;

    const uint32_t skind = CityNav::classifySettlement(batch.city, city_nav.buildings());
    const bool airless = (batch.city.has_air == 0u);
    s.resize(target_count);
    batch.needs_path.assign(target_count, 1u);

    for (uint32_t i = 0; i < target_count; ++i) {
        const uint32_t di = i % static_cast<uint32_t>(domains.size());
        const DomainGrid& dom = domains[di];
        NpcRole r = NpcRole::Civilian;
        uint32_t outfit = OSM_OUTFIT_CIVILIAN;
        if (skind == OSM_SETTLEMENT_MILITARY_BASE) {
            r = NpcRole::Garrison;
            outfit = (i % 2u == 0u) ? OSM_OUTFIT_ARMOR : OSM_OUTFIT_UNIFORM;
        } else if (skind == OSM_SETTLEMENT_OUTPOST) {
            r = NpcRole::OutpostTech;
            outfit = airless ? OSM_OUTFIT_VACSUIT :
                     ((i % 3u == 0u) ? OSM_OUTFIT_CIVILIAN : OSM_OUTFIT_WORKWEAR);
        } else {
            r = (i % 6u == 0u) ? NpcRole::Worker :
                (i % 12u == 0u) ? NpcRole::Security : NpcRole::Civilian;
            outfit = airless ? OSM_OUTFIT_VACSUIT :
                     (r == NpcRole::Worker ? OSM_OUTFIT_WORKWEAR :
                      (r == NpcRole::Security ? OSM_OUTFIT_ARMOR : OSM_OUTFIT_CIVILIAN));
        }

        const NpcIdentity id = ids.generate(0xC1710000ull + batch.city.capitol_id,
                                            i, nullptr, batch.city.resident_species, outfit);
        s.actor_id[i] = makeWorldActorId(i);
        s.slot_idx[i] = i;
        s.frame_kind[i] = OSM_FRAME_WORLD;
        s.frame_handle[i] = 0u;
        s.domain_idx[i] = di;
        s.outfit[i] = outfit;
        s.base_outfit[i] = outfit;
        s.tint_rgba[i] = id.accent_primary_rgba;
        s.scale[i] = id.scale;
        s.role[i] = static_cast<uint8_t>(r);
        s.base_speed[i] = id.walk_speed;
        s.stride_phase[i] = id.stride_phase;
        s.phase_a[i] = id.stride_phase;
        s.tick_accum[i] = static_cast<float>(i % 20u) * 0.005f;

        // Deterministic spread across the domain bounds.
        const float min_x = batch.domain_bounds_min_x[di];
        const float max_x = batch.domain_bounds_max_x[di];
        const float min_y = batch.domain_bounds_min_y[di];
        const float max_y = batch.domain_bounds_max_y[di];
        const float u = static_cast<float>((i * 73u + 17u) % 97u) / 97.0f;
        const float v = static_cast<float>((i * 41u + 31u) % 89u) / 89.0f;
        const float tu = static_cast<float>((i * 29u + 53u) % 97u) / 97.0f;
        const float tv = static_cast<float>((i * 61u + 11u) % 89u) / 89.0f;

        float sx = min_x + u * std::max(1.0f, max_x - min_x);
        float sy = min_y + v * std::max(1.0f, max_y - min_y);
        float gx = min_x + tu * std::max(1.0f, max_x - min_x);
        float gy = min_y + tv * std::max(1.0f, max_y - min_y);
        float sz = dom.ref_alt_msl;
        float gz = dom.ref_alt_msl;
        nudgeToWalkableGrid(dom, sx, sy, sx, sy, sz);
        nudgeToWalkableGrid(dom, gx, gy, gx, gy, gz);

        s.px[i] = sx; s.py[i] = sy; s.pz[i] = sz;
        s.tx[i] = gx; s.ty[i] = gy; s.tz[i] = gz;
        s.home_x[i] = sx; s.home_y[i] = sy; s.home_z[i] = sz;
        s.last_prog_x[i] = sx; s.last_prog_y[i] = sy; s.last_prog_z[i] = sz;
        s.ux[i] = 0.0f; s.uy[i] = 0.0f; s.uz[i] = 1.0f;
        // Start Idle until the amortized CityNav A* path is assigned (never walks straight into walls).
        s.state[i] = static_cast<uint8_t>(NpcState::Idle);
        s.duty_state[i] = static_cast<uint8_t>(NpcState::Walk);
        s.clip_a[i] = OSM_CLIP_IDLE;
        s.clip_b[i] = OSM_CLIP_IDLE;
        s.flags[i] = static_cast<uint32_t>(OSM_ACTOR_INTERACTABLE) |
                     (m_shadowsEnabled ? static_cast<uint32_t>(OSM_ACTOR_CAST_SHADOW) : 0u);
    }
    rebuildClusters(batch.soa, batch.clusters, OSM_FRAME_WORLD, 0u,
                    !CityNav::isWeatherHazard(batch.city));
}

void CrowdSim::updateWorldReactivity(WorldBatch& batch, const CityNav& city_nav) {
    const bool new_hazard = CityNav::isWeatherHazard(batch.city);
    const bool hazard_changed = (batch.hazard_active != new_hazard);
    batch.hazard_active = new_hazard;
    batch.is_night = CityNav::isNight(batch.city);
    batch.morale = batch.city.has_morale ? batch.city.morale_x100 : 75.0f;

    CrowdSoA& s = batch.soa;
    if (batch.hazard_active) {
        for (uint32_t i = 0; i < s.size(); ++i) {
            const uint32_t di = s.domain_idx[i];
            if (hazard_changed && !s.is_droid[i]) {
                s.paths[i].clear();
                s.path_cursor[i] = 0u;
            }
            if (di >= batch.domain_keys.size()) continue;
            const float cur[3] = { s.px[i], s.py[i], s.pz[i] };
            OsmBuilding sb = 0;
            float shelter_pos[3] = {};
            if (city_nav.findNearestEnclosedShelter(batch.domain_keys[di], cur, sb, shelter_pos)) {
                s.tx[i] = shelter_pos[0];
                s.ty[i] = shelter_pos[1];
                s.tz[i] = shelter_pos[2];
                const float d = vecDist3(cur[0], cur[1], cur[2], shelter_pos[0], shelter_pos[1], shelter_pos[2]);
                if (d <= 6.0f) {
                    s.sheltered[i] = 1u;
                    s.paths[i].clear();
                    s.path_cursor[i] = 0u;
                    s.state[i] = static_cast<uint8_t>(NpcState::Cower);
                    s.clip_a[i] = OSM_CLIP_COWER;
                } else {
                    s.sheltered[i] = 0u;
                    if (s.paths[i].empty()) {
                        std::vector<CityWaypoint> wps;
                        if (city_nav.findPath(batch.domain_keys[di], cur, batch.domain_keys[di], shelter_pos, wps)) {
                            s.paths[i].reserve(wps.size());
                            for (const auto& w : wps) {
                                s.paths[i].push_back({ 0u, w.pos[0], w.pos[1], w.pos[2], w.up[0], w.up[1], w.up[2], 0u });
                            }
                            s.path_cursor[i] = 0u;
                            s.state[i] = static_cast<uint8_t>(NpcState::Run);
                            s.clip_a[i] = OSM_CLIP_RUN;
                        } else {
                            // Never straight-line Run through blocked fences/walls when no path exists.
                            s.sheltered[i] = 1u; // ensure hazard-clear restores duty_state!
                            s.state[i] = static_cast<uint8_t>(NpcState::Cower);
                            s.clip_a[i] = OSM_CLIP_COWER;
                        }
                    } else {
                        s.state[i] = static_cast<uint8_t>(NpcState::Run);
                        s.clip_a[i] = OSM_CLIP_RUN;
                    }
                }
            } else {
                s.sheltered[i] = 1u; // ensure hazard-clear restores duty_state!
                s.state[i] = static_cast<uint8_t>(NpcState::Cower);
                s.clip_a[i] = OSM_CLIP_COWER;
            }
        }
    } else {
        for (uint32_t i = 0; i < s.size(); ++i) {
            if (hazard_changed) {
                s.paths[i].clear();
                s.path_cursor[i] = 0u;
            }
            if (s.sheltered[i] ||
                s.state[i] == static_cast<uint8_t>(NpcState::Cower) ||
                (hazard_changed && s.state[i] == static_cast<uint8_t>(NpcState::Run))) {
                s.sheltered[i] = 0u;
                if (s.duty_state[i] == static_cast<uint8_t>(NpcState::Walk) && s.paths[i].empty()) {
                    s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                    s.clip_a[i] = OSM_CLIP_IDLE;
                    if (i < batch.needs_path.size()) batch.needs_path[i] = 1u;
                } else {
                    s.state[i] = s.duty_state[i];
                    s.clip_a[i] = clipForState(static_cast<NpcState>(s.state[i]));
                }
            }
        }
    }
}

void CrowdSim::syncWorld(const CityNav& city_nav,
                         const OsmCityInfo& city_info,
                         const IdentityStore& ids,
                         Density density) {
    m_world.city = city_info;
    const uint32_t target = CityNav::computeTargetCityNpcCount(city_info, city_nav.buildings(), density);
    if (!m_world.initialized || m_world.soa.size() != target ||
        m_world.domain_keys.size() != city_nav.domains().size()) {
        populateWorldActors(m_world, city_nav, ids, target);
        m_world.nav_revision = city_nav.revision();
        m_world.initialized = true;
    } else if (m_world.nav_revision != city_nav.revision()) {
        // Refresh cached domain grids & bounds without wiping existing actor positions.
        const std::vector<NavDomainKey> old_keys = m_world.domain_keys;
        m_world.grids = city_nav.domains();
        m_world.domain_keys.clear();
        m_world.domain_bounds_min_x.clear();
        m_world.domain_bounds_max_x.clear();
        m_world.domain_bounds_min_y.clear();
        m_world.domain_bounds_max_y.clear();
        m_world.domain_ref_z.clear();
        m_world.building_ent_x.clear();
        m_world.building_ent_y.clear();
        m_world.building_ent_z.clear();
        m_world.building_dom_idx.clear();
        for (const auto& d : m_world.grids) {
            m_world.domain_keys.push_back(d.key);
            m_world.domain_bounds_min_x.push_back(d.origin_x + 4.0f);
            m_world.domain_bounds_max_x.push_back(d.origin_x + static_cast<float>(d.width) * d.cell_size - 4.0f);
            m_world.domain_bounds_min_y.push_back(d.origin_y + 4.0f);
            m_world.domain_bounds_max_y.push_back(d.origin_y + static_cast<float>(d.height) * d.cell_size - 4.0f);
            m_world.domain_ref_z.push_back(d.ref_alt_msl);
        }
        for (const auto& b : city_nav.buildings()) {
            uint32_t di = 0;
            for (uint32_t k = 0; k < m_world.domain_keys.size(); ++k) {
                if (m_world.domain_keys[k] == b.domain) {
                    di = k;
                    break;
                }
            }
            m_world.building_ent_x.push_back(b.entrance_xyz[0]);
            m_world.building_ent_y.push_back(b.entrance_xyz[1]);
            m_world.building_ent_z.push_back(b.entrance_xyz[2]);
            m_world.building_dom_idx.push_back(di);
        }
        m_world.nav_revision = city_nav.revision();
        const bool hazard_now = CityNav::isWeatherHazard(city_info);
        for (size_t i = 0; i < m_world.soa.size(); ++i) {
            // Remap domain index if domains reordered at the same count.
            const uint32_t old_di = m_world.soa.domain_idx[i];
            if (old_di < old_keys.size()) {
                for (uint32_t k = 0; k < m_world.domain_keys.size(); ++k) {
                    if (m_world.domain_keys[k] == old_keys[old_di]) {
                        m_world.soa.domain_idx[i] = k;
                        break;
                    }
                }
            }
            m_world.soa.paths[i].clear();
            m_world.soa.path_cursor[i] = 0u;
            if (i < m_world.needs_path.size()) m_world.needs_path[i] = 1u;
            if (!hazard_now && m_world.soa.state[i] != static_cast<uint8_t>(NpcState::Cower)) {
                m_world.soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                m_world.soa.clip_a[i] = OSM_CLIP_IDLE;
            }
        }
    }
    updateWorldReactivity(m_world, city_nav);
}

void CrowdSim::clearWorld() {
    m_world = WorldBatch{};
}

// ---------------------------------------------------------------- Events & Orders

void CrowdSim::onShipEvent(OsmShip ship, const OsmEvent& ev) {
    auto it = m_ships.find(ship);
    if (it == m_ships.end()) return;
    ShipBatch& b = it->second;

    if (ev.kind == OSM_EVENT_FIRE) {
        uint32_t rid = 0;
        if (ev.flags & OSM_HIT_HAS_AT) {
            rid = ShipNav::findContainingRoom(b.nav, ev.at, 4.0f);
        }
        if (rid == 0 && !b.nav.rooms.empty()) {
            rid = b.nav.rooms[0].room_id;
        }
        b.room_fire_timer[rid] = 15.0f;
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_HIT || ev.kind == OSM_EVENT_UNDER_FIRE) {
        b.combat_brace_timer = 4.0f;
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_AIR_LOST) {
        uint32_t rid = (ev.flags & OSM_HIT_HAS_AT) ?
                       ShipNav::findContainingRoom(b.nav, ev.at, 4.0f) : 0u;
        if (rid != 0u) {
            b.room_air_override[rid] = 0.0f;
            overrideAirRevTable()[ShipAirOverrideKey{ this, ship }][rid] =
                getRoomAirRevision(b.nav.design_id, rid);
            const uint32_t ridx = findRoomIndex(b.nav, rid);
            if (ridx != UINT32_MAX) b.nav.rooms[ridx].air = 0.0f;
        }
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_ALERT) {
        b.state.has |= OSM_HAS_ALERT;
        b.state.alert = static_cast<uint32_t>(ev.value);
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_LANDED) {
        b.state.has |= OSM_HAS_ON;
        b.state.on |= OSM_LANDED;
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_TOOK_OFF) {
        b.state.on &= ~OSM_LANDED;
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_POWER_LOST) {
        b.state.has |= OSM_HAS_ON;
        b.state.on &= ~OSM_POWER_PLANT;
        updateShipReactivity(b);
    }
}

void CrowdSim::applyShipOrder(OsmShip ship, uint32_t slot_idx, ShipOrder order, uint32_t room_id) {
    auto it = m_ships.find(ship);
    if (it == m_ships.end()) return;
    ShipBatch& b = it->second;
    CrowdSoA& s = b.soa;
    for (uint32_t i = 0; i < s.size(); ++i) {
        if (s.slot_idx[i] != slot_idx) continue;
        s.ship_order[i] = static_cast<uint32_t>(order);
        s.order_room_id[i] = room_id;
        if (s.lift_phase[i] == 2u) break;
        if (order == ShipOrder::ClearRoom) {
            assignShipEvacuationTarget(b, i, room_id);
        } else if (order == ShipOrder::StandAtEase) {
            s.state[i] = static_cast<uint8_t>(NpcState::Idle);
            s.clip_a[i] = OSM_CLIP_IDLE;
        } else {
            updateShipReactivity(b);
        }
        break;
    }
}

// ---------------------------------------------------------------- Spatial hash & clusters

void CrowdSim::computeSpatialHash(const CrowdSoA& soa) {
    if (m_hashHead.size() != kHashBuckets) m_hashHead.assign(kHashBuckets, -1);
    else std::fill(m_hashHead.begin(), m_hashHead.end(), -1);
    m_hashNext.resize(soa.size());
    const float inv_cell = 1.0f / kHashCellFt;
    for (size_t i = 0; i < soa.size(); ++i) {
        if (!soa.lift_phase.empty() && soa.lift_phase[i] == 2u) continue;
        const int32_t cx = static_cast<int32_t>(std::floor(soa.px[i] * inv_cell));
        const int32_t cy = static_cast<int32_t>(std::floor(soa.py[i] * inv_cell));
        const int32_t cz = static_cast<int32_t>(std::floor(soa.pz[i] * inv_cell));
        const int32_t bucket = hashCellKey(cx, cy, cz);
        m_hashNext[i] = m_hashHead[static_cast<size_t>(bucket)];
        m_hashHead[static_cast<size_t>(bucket)] = static_cast<int32_t>(i);
    }
}

void CrowdSim::rebuildClusters(CrowdSoA& soa, std::vector<SocialCluster>& clusters,
                               uint32_t frame_kind, uint32_t frame_handle, bool allow_social,
                               const ShipNavData* ship_nav) {
    clusters.clear();
    std::fill(soa.cluster_id.begin(), soa.cluster_id.end(), 0u);
    if (!allow_social || soa.size() < 2u) return;

    uint32_t next_id = 1u;
    std::vector<uint8_t> used(soa.size(), 0u);
    for (size_t i = 0; i < soa.size(); ++i) {
        if (used[i] || soa.is_droid[i] || soa.in_zero_g[i]) continue;
        if (!soa.lift_phase.empty() && soa.lift_phase[i] != 0u) continue;
        if (frame_kind == OSM_FRAME_SHIP && ship_nav && !ShipNav::roomAllowsAmbient(*ship_nav, soa.room_id[i])) continue;
        const NpcState st = static_cast<NpcState>(soa.state[i]);
        if (st != NpcState::Idle && st != NpcState::TalkGesture && st != NpcState::TalkNod) continue;

        SocialCluster cl;
        cl.id = next_id;
        cl.frame_kind = frame_kind;
        cl.frame_handle = frame_handle;
        cl.room_or_domain = (frame_kind == OSM_FRAME_SHIP) ? soa.room_id[i] : soa.domain_idx[i];
        cl.member_indices.push_back(static_cast<uint32_t>(i));
        for (size_t j = i + 1; j < soa.size() && cl.member_indices.size() < 3u; ++j) {
            if (used[j] || soa.is_droid[j] || soa.in_zero_g[j]) continue;
            if (!soa.lift_phase.empty() && soa.lift_phase[j] != 0u) continue;
            const NpcState stj = static_cast<NpcState>(soa.state[j]);
            if (stj != NpcState::Idle && stj != NpcState::TalkGesture && stj != NpcState::TalkNod) continue;
            const uint32_t key_j = (frame_kind == OSM_FRAME_SHIP) ? soa.room_id[j] : soa.domain_idx[j];
            if (key_j != cl.room_or_domain) continue;
            if (vecDist3(soa.px[i], soa.py[i], soa.pz[i], soa.px[j], soa.py[j], soa.pz[j]) > 8.5f) continue;
            cl.member_indices.push_back(static_cast<uint32_t>(j));
        }
        if (cl.member_indices.size() >= 2u) {
            float sx = 0, sy = 0, sz = 0;
            for (uint32_t m : cl.member_indices) {
                sx += soa.px[m]; sy += soa.py[m]; sz += soa.pz[m];
                used[m] = 1u;
                soa.cluster_id[m] = cl.id;
            }
            const float inv = 1.0f / static_cast<float>(cl.member_indices.size());
            cl.cx = sx * inv; cl.cy = sy * inv; cl.cz = sz * inv;
            cl.ux = soa.ux[i]; cl.uy = soa.uy[i]; cl.uz = soa.uz[i];
            cl.turn_timer = 3.5f;
            clusters.push_back(std::move(cl));
            ++next_id;
        }
    }
}

// ---------------------------------------------------------------- Tick

void CrowdSim::stepBatch(CrowdSoA& soa,
                         std::vector<SocialCluster>& clusters,
                         const ShipBatch* ship_ctx,
                         WorldBatch* world_ctx,
                         float dt_s,
                         bool is_ship) {
    const size_t n = soa.size();
    if (n == 0) return;

    const bool cloaked = is_ship && ship_ctx && ShipNav::isCloaked(ship_ctx->state);
    const float speed_scale = is_ship ? ship_ctx->speed_scale :
                              (world_ctx ? (world_ctx->hazard_active ? 1.2f : (0.85f + 0.25f * std::min(1.0f, world_ctx->morale / 100.0f))) : 1.0f);
    const float near_ft = is_ship ? kNearShipFt : kNearCityFt;
    const float mid_ft = is_ship ? kMidShipFt : kMidCityFt;
    const bool player_same_frame = m_hasPlayer &&
                                   ((is_ship && m_player.parent_kind == OSM_FRAME_SHIP && ship_ctx && m_player.parent_handle == ship_ctx->ship) ||
                                    (!is_ship && m_player.parent_kind == OSM_FRAME_WORLD));

    computeSpatialHash(soa);
    const float inv_cell = 1.0f / kHashCellFt;

    // Amortized city pathfinding (capped per tick to protect the <= 1.5 ms/tick budget).
    if (!is_ship && world_ctx && !world_ctx->grids.empty() && world_ctx->needs_path.size() == n) {
        uint32_t built = 0;
        for (size_t k = 0; k < n && built < kMaxCityRepathsPerTick; ++k) {
            const size_t idx = (world_ctx->repath_cursor + k) % n;
            if (!world_ctx->needs_path[idx]) continue;
            world_ctx->needs_path[idx] = 0u;
            const uint32_t di = soa.domain_idx[idx];
            if (di >= world_ctx->grids.size()) continue;
            const float cur[3] = { soa.px[idx], soa.py[idx], soa.pz[idx] };
            const float dst[3] = { soa.tx[idx], soa.ty[idx], soa.tz[idx] };
            std::vector<CityWaypoint> wps;
            if (CityNav::findPathInGrid(world_ctx->grids[di], cur, dst, wps) && !wps.empty()) {
                auto& p = soa.paths[idx];
                p.clear();
                p.reserve(wps.size());
                for (const auto& w : wps) {
                    p.push_back({ 0u, w.pos[0], w.pos[1], w.pos[2], w.up[0], w.up[1], w.up[2], 0u });
                }
                soa.path_cursor[idx] = 0u;
                if (!world_ctx->hazard_active) {
                    soa.state[idx] = static_cast<uint8_t>(NpcState::Walk);
                    soa.clip_a[idx] = OSM_CLIP_WALK;
                }
            } else {
                // Idle cleanly rather than walking straight into blocked geometry.
                soa.paths[idx].clear();
                soa.path_cursor[idx] = 0u;
                if (!world_ctx->hazard_active) {
                    soa.state[idx] = static_cast<uint8_t>(NpcState::Idle);
                    soa.clip_a[idx] = OSM_CLIP_IDLE;
                }
            }
            ++built;
        }
        world_ctx->repath_cursor = static_cast<uint32_t>((world_ctx->repath_cursor + 1u) % n);
    }

    // Advance social cluster speaker rotation.
    if (!cloaked) {
        for (auto& cl : clusters) {
            cl.turn_timer -= dt_s;
            if (cl.turn_timer <= 0.0f && !cl.member_indices.empty()) {
                cl.speaker_member = (cl.speaker_member + 1u) % static_cast<uint32_t>(cl.member_indices.size());
                cl.turn_timer = 3.5f;
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        // Update LOD bucket based on distance from player.
        uint8_t lod = 0u;
        float pd = 9999.0f;
        if (player_same_frame) {
            pd = vecDist3(soa.px[i], soa.py[i], soa.pz[i],
                          m_player.pos[0], m_player.pos[1], m_player.pos[2]);
            lod = (pd < near_ft) ? 0u : ((pd < mid_ft) ? 1u : 2u);
        } else {
            lod = 1u;
        }
        soa.lod[i] = lod;
        soa.flags[i] = (soa.flags[i] & ~(OSM_ACTOR_LOD_NEAR | OSM_ACTOR_LOD_MID | OSM_ACTOR_LOD_FAR)) | lodFlag(lod);

        soa.tick_accum[i] += dt_s;
        const float interval = lodInterval(lod, is_ship);
        if (soa.tick_accum[i] < interval) {
            if (!is_ship || soa.lift_phase[i] != 2u) {
                advanceAnimPhase(soa, i, dt_s);
            }
            continue;
        }
        // Clamp at >= kFarIntervalS so far-LOD actors maintain true 1.0x speed.
        const float step_dt = std::min(kFarIntervalS, soa.tick_accum[i]);
        soa.tick_accum[i] = 0.0f;

        const float ux = soa.ux[i];
        const float uy = soa.uy[i];
        const float uz = soa.uz[i];

        auto isPlayerWatchingPoint = [&](float wx, float wy, float wz, float max_dist_ft, float min_dot) -> bool {
            if (!player_same_frame) return false;
            const float dx = wx - m_player.pos[0];
            const float dy = wy - m_player.pos[1];
            const float dz = wz - m_player.pos[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (dist < 8.0f) return true;
            if (dist > max_dist_ft) return false;
            float ldx = m_player.look[0], ldy = m_player.look[1], ldz = m_player.look[2];
            if (!normalize3(ldx, ldy, ldz)) return false;
            const float inv = 1.0f / std::max(1.0e-4f, dist);
            const float look_dot = (dx * inv) * ldx + (dy * inv) * ldy + (dz * inv) * ldz;
            return look_dot > min_dot;
        };

        // Teleporter-style lift transit (WaitingAtVestibule / InTransitHidden).
        if (is_ship && ship_ctx) {
            if (soa.lift_phase[i] == 2u) {
                soa.lift_timer[i] -= step_dt;
                if (soa.lift_timer[i] <= 0.0f) {
                    if (soa.paths[i].empty() || soa.path_cursor[i] >= soa.paths[i].size()) {
                        soa.lift_phase[i] = 0u;
                        soa.lift_hold_retries[i] = 0u;
                        continue;
                    }
                    const PathNode& dst = soa.paths[i][soa.path_cursor[i]];
                    const bool is_evac = (static_cast<NpcState>(soa.state[i]) == NpcState::Run ||
                                          soa.ship_order[i] == static_cast<uint32_t>(ShipOrder::ClearRoom));
                    if (!is_evac && soa.lift_hold_retries[i] < 3u &&
                        isPlayerWatchingPoint(dst.x, dst.y, dst.z, 12.0f, 0.35f)) {
                        soa.lift_timer[i] = 0.8f;
                        ++soa.lift_hold_retries[i];
                        continue;
                    }
                    float dpos[3] = { dst.x, dst.y, dst.z };
                    float dup[3] = { dst.ux, dst.uy, dst.uz };
                    ShipNav::snapToShipFloor(ship_ctx->ship, dpos, dup, 2.5f, 8.0f);
                    soa.px[i] = dpos[0]; soa.py[i] = dpos[1]; soa.pz[i] = dpos[2];
                    soa.room_id[i] = dst.room_id;
                    soa.ux[i] = dup[0]; soa.uy[i] = dup[1]; soa.uz[i] = dup[2];
                    soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                    soa.last_prog_x[i] = dpos[0]; soa.last_prog_y[i] = dpos[1]; soa.last_prog_z[i] = dpos[2];
                    soa.stuck_timer[i] = 0.0f;
                    ++soa.path_cursor[i];
                    if (soa.path_cursor[i] >= soa.paths[i].size()) {
                        soa.paths[i].clear();
                        soa.path_cursor[i] = 0u;
                    }
                    soa.lift_phase[i] = 0u;
                    soa.lift_hold_retries[i] = 0u;
                    soa.ghost_pass[i] = 0u;
                    soa.flags[i] &= ~OSM_ACTOR_NO_COLLIDE;
                    const uint32_t dridx = findRoomIndex(ship_ctx->nav, dst.room_id);
                    const bool power_off_space = (ship_ctx->state.has & OSM_HAS_ON) != 0u &&
                                                 (ship_ctx->state.on & OSM_POWER_PLANT) == 0u &&
                                                 (ship_ctx->state.on & OSM_LANDED) == 0u;
                    soa.in_zero_g[i] = ((dridx != UINT32_MAX &&
                                         ship_ctx->nav.rooms[dridx].gravity_type == static_cast<uint32_t>(GravityType::Zero)) ||
                                        power_off_space) ? 1u : 0u;
                    const NpcRole role = static_cast<NpcRole>(soa.role[i]);
                    const NpcState resume_st = is_evac ? NpcState::Run :
                        ((role == NpcRole::Worker && (soa.task_seq[i] & 1u) == 0u) ? NpcState::Carry : NpcState::Walk);
                    soa.state[i] = static_cast<uint8_t>(resume_st);
                    soa.clip_a[i] = clipForState(resume_st);
                }
                continue;
            }
            if (soa.lift_phase[i] == 1u) {
                soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                soa.ghost_pass[i] = 1u;
                soa.flags[i] |= OSM_ACTOR_NO_COLLIDE;
                const bool is_evac = (static_cast<NpcState>(soa.state[i]) == NpcState::Run ||
                                      soa.ship_order[i] == static_cast<uint32_t>(ShipOrder::ClearRoom));
                if (!is_evac) {
                    soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                }
                soa.lift_timer[i] -= step_dt;
                if (soa.lift_timer[i] <= 0.0f) {
                    if (!is_evac && isPlayerWatchingPoint(soa.px[i], soa.py[i], soa.pz[i], 22.0f, 0.25f)) {
                        soa.lift_phase[i] = 0u;
                        soa.lift_timer[i] = 0.0f;
                        soa.lift_hold_retries[i] = 0u;
                        soa.ghost_pass[i] = 0u;
                        soa.flags[i] &= ~OSM_ACTOR_NO_COLLIDE;
                        soa.paths[i].clear();
                        soa.path_cursor[i] = 0u;
                        soa.spot_idx[i] = UINT32_MAX;
                        const uint32_t seed = soa.slot_idx[i] * 53u + soa.task_seq[i] * 31u +
                                              soa.unstuck_count[i] * 17u +
                                              static_cast<uint32_t>(soa.phase_a[i] * 313.0f) + 11u;
                        assignShipNextTask(*ship_ctx, soa, static_cast<uint32_t>(i), seed, true);
                        continue;
                    }
                    soa.lift_phase[i] = 2u;
                    soa.lift_hold_retries[i] = 0u;
                    soa.lift_timer[i] = is_evac ? 0.6f : (1.8f + static_cast<float>(soa.actor_id[i] % 4u) * 0.45f);
                    continue;
                }
                const uint32_t wait_clip = clipForState(static_cast<NpcState>(soa.state[i]));
                if (wait_clip != soa.clip_a[i]) {
                    soa.clip_b[i] = soa.clip_a[i];
                    soa.phase_b[i] = soa.phase_a[i];
                    soa.clip_a[i] = wait_clip;
                    soa.blend[i] = 1.0f;
                    if (wait_clip == OSM_CLIP_SALUTE) soa.phase_a[i] = 0.0f;
                }
                soa.head_yaw[i] *= 0.85f;
                advanceAnimPhase(soa, i, dt_s);
                continue;
            }
        }

        // Zero-G float/brace handling: gentle damped drift, never snaps to floor!
        if (soa.in_zero_g[i]) {
            soa.state[i] = static_cast<uint8_t>(NpcState::Brace);
            if (soa.clip_a[i] != OSM_CLIP_BRACE) {
                soa.clip_b[i] = soa.clip_a[i];
                soa.phase_b[i] = soa.phase_a[i];
                soa.clip_a[i] = OSM_CLIP_BRACE;
                soa.blend[i] = 1.0f;
            }
            soa.vx[i] *= 0.9f; soa.vy[i] *= 0.9f; soa.vz[i] *= 0.9f;
            advanceAnimPhase(soa, i, dt_s);
            continue;
        }

        // Advance active path cursor if navigating across ship doors/lifts or city waypoints.
        float goal_x = soa.tx[i], goal_y = soa.ty[i], goal_z = soa.tz[i];
        bool vertical_step = false;
        const bool following_path = (!soa.paths[i].empty() && soa.path_cursor[i] < soa.paths[i].size());
        if (following_path) {
            const PathNode& pn = soa.paths[i][soa.path_cursor[i]];
            goal_x = pn.x; goal_y = pn.y; goal_z = pn.z;
            vertical_step = (pn.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Ladder) ||
                             (pn.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Lift) && pn.transit_kind == 0u));
            const float wp_d = vecDist3(soa.px[i], soa.py[i], soa.pz[i], goal_x, goal_y, goal_z);
            if (is_ship && ship_ctx && pn.transit_kind == 1u && wp_d < 2.0f &&
                soa.path_cursor[i] + 1u < soa.paths[i].size() &&
                soa.paths[i][soa.path_cursor[i] + 1u].transit_kind == 2u) {
                ++soa.path_cursor[i];
                soa.lift_phase[i] = 1u;
                const bool is_evac = (static_cast<NpcState>(soa.state[i]) == NpcState::Run ||
                                      soa.ship_order[i] == static_cast<uint32_t>(ShipOrder::ClearRoom));
                const bool watching = isPlayerWatchingPoint(soa.px[i], soa.py[i], soa.pz[i], 22.0f, 0.25f);
                soa.lift_timer[i] = is_evac ? 0.4f : (watching ? 3.2f : (1.4f + static_cast<float>(soa.actor_id[i] % 3u) * 0.4f));
                soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                soa.ghost_pass[i] = 1u;
                soa.flags[i] |= OSM_ACTOR_NO_COLLIDE;
                if (!is_evac) {
                    soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                }
                continue;
            }
            const float arrive_r = (pn.transit_kind == 0u && pn.edge_kind == 0u &&
                                    soa.path_cursor[i] + 1u < soa.paths[i].size())
                                       ? 2.0f
                                       : 1.5f;
            if (wp_d < arrive_r) {
                if (is_ship) {
                    soa.room_id[i] = pn.room_id;
                }
                soa.ux[i] = pn.ux; soa.uy[i] = pn.uy; soa.uz[i] = pn.uz;
                ++soa.path_cursor[i];
                if (soa.path_cursor[i] >= soa.paths[i].size()) {
                    soa.paths[i].clear();
                    soa.path_cursor[i] = 0u;
                } else {
                    const PathNode& next_pn = soa.paths[i][soa.path_cursor[i]];
                    goal_x = next_pn.x; goal_y = next_pn.y; goal_z = next_pn.z;
                    vertical_step = (next_pn.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Ladder) ||
                                     (next_pn.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Lift) && next_pn.transit_kind == 0u));
                }
            }
        }

        NpcState st = static_cast<NpcState>(soa.state[i]);
        const bool is_moving = isMovingState(st);

        // Compute goal steering vector; use full 3D steering ONLY for ladder segments!
        const float gdx = goal_x - soa.px[i];
        const float gdy = goal_y - soa.py[i];
        const float gdz = goal_z - soa.pz[i];
        const bool use_3d_steer = is_ship && vertical_step;

        float tdx = gdx, tdy = gdy, tdz = gdz;
        if (!use_3d_steer) {
            projectTangent(gdx, gdy, gdz, ux, uy, uz, tdx, tdy, tdz);
        }
        const float dist = std::sqrt(tdx * tdx + tdy * tdy + tdz * tdz);

        soa.evading_player[i] = 0u;
        soa.ghost_pass[i] = 0u;

        if (is_moving && dist > 0.6f) {
            float dir_x = tdx / dist;
            float dir_y = tdy / dist;
            float dir_z = tdz / dist;

            // Spatial-hash local separation including oz = -1..1 for multi-deck/stacked safety.
            // Clamp NPC-vs-NPC separation below goal direction magnitude so crowded rooms never deadlock!
            float sep_x = 0.0f, sep_y = 0.0f, sep_z = 0.0f;
            const int32_t bcx = static_cast<int32_t>(std::floor(soa.px[i] * inv_cell));
            const int32_t bcy = static_cast<int32_t>(std::floor(soa.py[i] * inv_cell));
            const int32_t bcz = static_cast<int32_t>(std::floor(soa.pz[i] * inv_cell));
            int checked = 0;
            for (int32_t oz = -1; oz <= 1 && checked < 8; ++oz) {
                for (int32_t oy = -1; oy <= 1 && checked < 8; ++oy) {
                    for (int32_t ox = -1; ox <= 1 && checked < 8; ++ox) {
                        const int32_t b = hashCellKey(bcx + ox, bcy + oy, bcz + oz);
                        for (int32_t j = m_hashHead[static_cast<size_t>(b)]; j >= 0 && checked < 8; j = m_hashNext[static_cast<size_t>(j)]) {
                            if (static_cast<size_t>(j) == i) continue;
                            const float rx = soa.px[i] - soa.px[static_cast<size_t>(j)];
                            const float ry = soa.py[i] - soa.py[static_cast<size_t>(j)];
                            const float rz = soa.pz[i] - soa.pz[static_cast<size_t>(j)];
                            const float dsq = rx * rx + ry * ry + rz * rz;
                            if (dsq > 1.0e-4f && dsq < 9.0f) {
                                const float inv_d = 1.0f / std::sqrt(dsq);
                                const float w = (3.0f - (1.0f / inv_d)) * 0.35f;
                                sep_x += rx * inv_d * w;
                                sep_y += ry * inv_d * w;
                                sep_z += rz * inv_d * w;
                                ++checked;
                            }
                        }
                    }
                }
            }
            const float sep_len = std::sqrt(sep_x * sep_x + sep_y * sep_y + sep_z * sep_z);
            if (sep_len > 0.70f) {
                const float inv = 0.70f / sep_len;
                sep_x *= inv; sep_y *= inv; sep_z *= inv;
            }

            // Mandatory early player-yielding steering & doorway ghost-pass (kept unclamped).
            if (player_same_frame && pd < 10.0f && !use_3d_steer) {
                const float to_px = m_player.pos[0] - soa.px[i];
                const float to_py = m_player.pos[1] - soa.py[i];
                const float to_pz = m_player.pos[2] - soa.pz[i];
                const float along = to_px * dir_x + to_py * dir_y + to_pz * dir_z;
                if (along > -1.0f && along < 9.5f) {
                    const float side_x = dir_y * uz - dir_z * uy;
                    const float side_y = dir_z * ux - dir_x * uz;
                    const float side_z = dir_x * uy - dir_y * ux;
                    const float lat = to_px * side_x + to_py * side_y + to_pz * side_z;
                    if (std::fabs(lat) < 2.2f) {
                        const float sign = (lat >= 0.0f) ? -1.0f : 1.0f;
                        const float yield_sign = (std::fabs(lat) < 0.05f) ? ((soa.actor_id[i] & 1u) ? 1.0f : -1.0f) : sign;
                        const float strength = (pd < 3.5f) ? 2.4f : 1.4f;
                        sep_x += side_x * yield_sign * strength;
                        sep_y += side_y * yield_sign * strength;
                        sep_z += side_z * yield_sign * strength;
                        soa.evading_player[i] = 1u;
                        if (pd < 2.6f) {
                            soa.ghost_pass[i] = 1u;
                        }
                    }
                }
            }

            float steer_x = dir_x + (use_3d_steer ? 0.0f : sep_x);
            float steer_y = dir_y + (use_3d_steer ? 0.0f : sep_y);
            float steer_z = dir_z + (use_3d_steer ? 0.0f : sep_z);
            if (is_ship && ship_ctx && !use_3d_steer) {
                const uint32_t pn_room = following_path ? soa.paths[i][soa.path_cursor[i]].room_id : soa.room_id[i];
                const uint32_t pn_edge = following_path ? soa.paths[i][soa.path_cursor[i]].edge_kind : 0u;
                const bool crossing_portal = following_path &&
                    (pn_room != soa.room_id[i] ||
                     pn_edge == OSM_EDGE_DOOR ||
                     pn_edge == OSM_EDGE_AIRLOCK ||
                     pn_edge == OSM_EDGE_STAIR ||
                     pn_edge == OSM_EDGE_WALK);
                if (!crossing_portal) {
                    const float cur_pos[3] = { soa.px[i], soa.py[i], soa.pz[i] };
                    float wall_push[3] = { 0.0f, 0.0f, 0.0f };
                    if (ShipNav::roomWallClearancePush(ship_ctx->nav, soa.room_id[i], cur_pos, wall_push)) {
                        const float along = wall_push[0] * dir_x + wall_push[1] * dir_y + wall_push[2] * dir_z;
                        if (along > -0.5f) {
                            steer_x += wall_push[0] * 0.22f;
                            steer_y += wall_push[1] * 0.22f;
                            steer_z += wall_push[2] * 0.22f;
                        }
                    }
                }
            }
            if (!use_3d_steer) {
                projectTangent(steer_x, steer_y, steer_z, ux, uy, uz, steer_x, steer_y, steer_z);
            }
            if (!normalize3(steer_x, steer_y, steer_z)) {
                steer_x = dir_x; steer_y = dir_y; steer_z = dir_z;
            }

            const float spd = soa.base_speed[i] * speed_scale *
                              ((st == NpcState::Run) ? 1.55f : ((st == NpcState::Carry) ? 0.78f : 1.0f)) *
                              (soa.forced_blocked[i] ? 0.0f : 1.0f);

            const float step_len = std::min(dist, spd * step_dt);
            const float nx = soa.px[i] + steer_x * step_len;
            const float ny = soa.py[i] + steer_y * step_len;
            const float nz = soa.pz[i] + steer_z * step_len;

            // Clamp smoothly within ship room walls or world domain bounds / heights.
            float cx = nx, cy = ny, cz = nz;
            if (is_ship && ship_ctx) {
                const bool has_grid = ShipNav::roomHasFloorGrid(ship_ctx->nav, soa.room_id[i]);
                const uint32_t ridx = findRoomIndex(ship_ctx->nav, soa.room_id[i]);
                if (!has_grid && ridx != UINT32_MAX && soa.paths[i].empty() && !use_3d_steer) {
                    const ShipRoomNode& r = ship_ctx->nav.rooms[ridx];
                    cx = std::max(r.bbox_min[0] + 0.35f, std::min(r.bbox_max[0] - 0.35f, cx));
                    cy = std::max(r.bbox_min[1] + 0.35f, std::min(r.bbox_max[1] - 0.35f, cy));
                }
                if (!use_3d_steer) {
                    const float walk_up[3] = { ux, uy, uz };
                    if (has_grid) {
                        const uint32_t pn_room = following_path ? soa.paths[i][soa.path_cursor[i]].room_id : soa.room_id[i];
                        const uint32_t pn_edge = following_path ? soa.paths[i][soa.path_cursor[i]].edge_kind : 0u;
                        const bool crossing_portal = following_path &&
                            (pn_room != soa.room_id[i] ||
                             pn_edge == OSM_EDGE_DOOR ||
                             pn_edge == OSM_EDGE_AIRLOCK ||
                             pn_edge == OSM_EDGE_STAIR ||
                             pn_edge == OSM_EDGE_WALK);
                        auto validateStep = [&](float sx, float sy, float sz, float& ox, float& oy, float& oz) -> bool {
                            float cand[3] = { sx, sy, sz };
                            uint32_t hit_rid = 0u;
                            if (ShipNav::snapToShipFloor(ship_ctx->ship, cand, walk_up, 1.5f, 2.2f, &hit_rid)) {
                                if (crossing_portal) {
                                    if (hit_rid == soa.room_id[i] || hit_rid == pn_room) {
                                        ox = cand[0]; oy = cand[1]; oz = cand[2];
                                        return true;
                                    }
                                } else if (hit_rid == soa.room_id[i] &&
                                           ShipNav::isPointWalkableInRoom(ship_ctx->nav, soa.room_id[i], cand, 3.0f)) {
                                    ox = cand[0]; oy = cand[1]; oz = cand[2];
                                    return true;
                                }
                            }
                            if (crossing_portal && vecDist3(sx, sy, sz, goal_x, goal_y, goal_z) <= 2.5f) {
                                const float cur_h = soa.px[i] * ux + soa.py[i] * uy + soa.pz[i] * uz;
                                const float next_h = sx * ux + sy * uy + sz * uz;
                                if (std::fabs(next_h - cur_h) <= 2.2f) {
                                    ox = sx; oy = sy; oz = sz;
                                    return true;
                                }
                            }
                            return false;
                        };
                        if (!validateStep(cx, cy, cz, cx, cy, cz)) {
                            // Try tangent-plane axis slide before stopping at the wall/edge.
                            float r_ax[3], f_ax[3], u_ax[3];
                            buildTangentBasis(walk_up, nullptr, r_ax, f_ax, u_ax);
                            const float dvx = nx - soa.px[i];
                            const float dvy = ny - soa.py[i];
                            const float dvz = nz - soa.pz[i];
                            const float du = dvx * r_ax[0] + dvy * r_ax[1] + dvz * r_ax[2];
                            const float dv = dvx * f_ax[0] + dvy * f_ax[1] + dvz * f_ax[2];
                            const bool u_first = (std::fabs(du) >= std::fabs(dv));
                            const float s1x = soa.px[i] + (u_first ? r_ax[0] * du : f_ax[0] * dv);
                            const float s1y = soa.py[i] + (u_first ? r_ax[1] * du : f_ax[1] * dv);
                            const float s1z = soa.pz[i] + (u_first ? r_ax[2] * du : f_ax[2] * dv);
                            const float s2x = soa.px[i] + (u_first ? f_ax[0] * dv : r_ax[0] * du);
                            const float s2y = soa.py[i] + (u_first ? f_ax[1] * dv : r_ax[1] * du);
                            const float s2z = soa.pz[i] + (u_first ? f_ax[2] * dv : r_ax[2] * du);
                            if (!validateStep(s1x, s1y, s1z, cx, cy, cz) &&
                                !validateStep(s2x, s2y, s2z, cx, cy, cz)) {
                                cx = soa.px[i]; cy = soa.py[i]; cz = soa.pz[i];
                            }
                        }
                    } else {
                        float walk_pos[3] = { cx, cy, cz };
                        if (ShipNav::snapToShipFloor(ship_ctx->ship, walk_pos, walk_up, 1.5f, 2.5f)) {
                            cx = walk_pos[0]; cy = walk_pos[1]; cz = walk_pos[2];
                        }
                    }
                }
            } else if (!is_ship && world_ctx && soa.domain_idx[i] < world_ctx->domain_bounds_min_x.size()) {
                const uint32_t di = soa.domain_idx[i];
                cx = std::max(world_ctx->domain_bounds_min_x[di], std::min(world_ctx->domain_bounds_max_x[di], cx));
                cy = std::max(world_ctx->domain_bounds_min_y[di], std::min(world_ctx->domain_bounds_max_y[di], cy));
                if (di < world_ctx->grids.size()) {
                    const DomainGrid& g = world_ctx->grids[di];
                    const int32_t gx = g.worldToGridX(cx);
                    const int32_t gy = g.worldToGridY(cy);
                    if (g.inBounds(gx, gy)) {
                        const size_t cidx = static_cast<size_t>(gy * g.width + gx);
                        // Walls, fences, and water remain solid even during ghost_pass.
                        if (DomainGrid::isBlocked(g.cells[cidx])) {
                            cx = soa.px[i];
                            cy = soa.py[i];
                            cz = soa.pz[i];
                        } else {
                            cz = g.heights[cidx];
                        }
                    }
                } else {
                    cz = soa.pz[i] + (goal_z - soa.pz[i]) * std::min(1.0f, step_dt * 4.0f);
                }
            }

            soa.vx[i] = (cx - soa.px[i]) / step_dt;
            soa.vy[i] = (cy - soa.py[i]) / step_dt;
            soa.vz[i] = (cz - soa.pz[i]) / step_dt;
            soa.px[i] = cx; soa.py[i] = cy; soa.pz[i] = cz;
            if (!use_3d_steer) {
                float face_x = soa.vx[i], face_y = soa.vy[i], face_z = soa.vz[i];
                projectTangent(face_x, face_y, face_z, ux, uy, uz, face_x, face_y, face_z);
                if (!normalize3(face_x, face_y, face_z)) {
                    face_x = steer_x; face_y = steer_y; face_z = steer_z;
                }
                turnTowardTangent(soa.fx[i], soa.fy[i], soa.fz[i], face_x, face_y, face_z, ux, uy, uz, 5.0f * step_dt);
            }

            // Unstuck recovery (> 3.0 s without net progress).
            const float prog = vecDist3(cx, cy, cz, soa.last_prog_x[i], soa.last_prog_y[i], soa.last_prog_z[i]);
            if (prog > 0.5f) {
                soa.last_prog_x[i] = cx;
                soa.last_prog_y[i] = cy;
                soa.last_prog_z[i] = cz;
                soa.stuck_timer[i] = 0.0f;
            } else {
                soa.stuck_timer[i] += step_dt;
                if (soa.stuck_timer[i] > kUnstuckTimeoutS) {
                    soa.stuck_timer[i] = 0.0f;
                    ++soa.unstuck_count[i];
                    soa.ghost_pass[i] = 1u;
                    const bool player_looking = player_same_frame && pd < 15.0f &&
                        ((soa.px[i] - m_player.pos[0]) * m_player.look[0] +
                         (soa.py[i] - m_player.pos[1]) * m_player.look[1] +
                         (soa.pz[i] - m_player.pos[2]) * m_player.look[2]) > 0.0f;
                    if (!player_looking) {
                        float rx = soa.px[i] + (goal_x - soa.px[i]) * 0.35f;
                        float ry = soa.py[i] + (goal_y - soa.py[i]) * 0.35f;
                        float rz = soa.pz[i] + (goal_z - soa.pz[i]) * 0.35f;
                        if (is_ship && ship_ctx) {
                            const bool has_grid = ShipNav::roomHasFloorGrid(ship_ctx->nav, soa.room_id[i]);
                            if (has_grid) {
                                // Never blindly teleport through walls on ships with floor grids!
                                const float cur_p[3] = { soa.px[i], soa.py[i], soa.pz[i] };
                                float safe_p[3];
                                if (!ShipNav::isPointWalkableInRoom(ship_ctx->nav, soa.room_id[i], cur_p, 3.0f) &&
                                    ShipNav::nearestWalkablePointInRoom(ship_ctx->nav, soa.room_id[i], cur_p, safe_p, 6)) {
                                    soa.px[i] = safe_p[0]; soa.py[i] = safe_p[1]; soa.pz[i] = safe_p[2];
                                }
                                const uint32_t seed = soa.slot_idx[i] * 79u + soa.task_seq[i] * 41u +
                                                      soa.unstuck_count[i] * 19u + 13u;
                                assignShipNextTask(*ship_ctx, soa, static_cast<uint32_t>(i), seed, true);
                            } else {
                                const uint32_t ridx = findRoomIndex(ship_ctx->nav, soa.room_id[i]);
                                if (ridx != UINT32_MAX && soa.paths[i].empty()) {
                                    const ShipRoomNode& r = ship_ctx->nav.rooms[ridx];
                                    rx = std::max(r.bbox_min[0] + 0.35f, std::min(r.bbox_max[0] - 0.35f, rx));
                                    ry = std::max(r.bbox_min[1] + 0.35f, std::min(r.bbox_max[1] - 0.35f, ry));
                                    rz = std::max(r.bbox_min[2], std::min(r.bbox_max[2], rz));
                                }
                                soa.px[i] = rx; soa.py[i] = ry; soa.pz[i] = rz;
                            }
                        } else if (!is_ship && world_ctx && soa.domain_idx[i] < world_ctx->grids.size()) {
                            float wx = rx, wy = ry, wz = rz;
                            if (nudgeToWalkableGrid(world_ctx->grids[soa.domain_idx[i]], rx, ry, wx, wy, wz)) {
                                soa.px[i] = wx; soa.py[i] = wy; soa.pz[i] = wz;
                            }
                        }
                        soa.last_prog_x[i] = soa.px[i];
                        soa.last_prog_y[i] = soa.py[i];
                        soa.last_prog_z[i] = soa.pz[i];
                    }
                }
            }
        } else if (is_moving && dist <= 0.6f) {
            if (!is_ship && world_ctx && world_ctx->hazard_active) {
                soa.sheltered[i] = 1u;
                soa.state[i] = static_cast<uint8_t>(NpcState::Cower);
            } else if (!is_ship && world_ctx) {
                const uint32_t di = soa.domain_idx[i];
                if (di < world_ctx->domain_bounds_min_x.size()) {
                    const uint32_t seed = soa.slot_idx[i] * 37u + soa.unstuck_count[i] * 13u +
                                          static_cast<uint32_t>(soa.phase_a[i] * 997.0f) + 19u;
                    const float u = static_cast<float>(seed % 97u) / 97.0f;
                    const float v = static_cast<float>((seed * 7u + 11u) % 89u) / 89.0f;
                    float gx = world_ctx->domain_bounds_min_x[di] +
                               u * (world_ctx->domain_bounds_max_x[di] - world_ctx->domain_bounds_min_x[di]);
                    float gy = world_ctx->domain_bounds_min_y[di] +
                               v * (world_ctx->domain_bounds_max_y[di] - world_ctx->domain_bounds_min_y[di]);
                    float gz = soa.pz[i];
                    if (di < world_ctx->grids.size()) {
                        nudgeToWalkableGrid(world_ctx->grids[di], gx, gy, gx, gy, gz);
                    }
                    soa.tx[i] = gx; soa.ty[i] = gy; soa.tz[i] = gz;
                    soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                    soa.clip_a[i] = OSM_CLIP_IDLE;
                    if (i < world_ctx->needs_path.size()) world_ctx->needs_path[i] = 1u;
                }
            } else if (is_ship && ship_ctx) {
                const NpcState arr = static_cast<NpcState>(soa.arrival_state[i]);
                soa.state[i] = static_cast<uint8_t>(arr);
                soa.duty_state[i] = static_cast<uint8_t>(arr);
                soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                soa.state_timer[i] = std::max(2.5f, soa.arrival_dwell[i]);
                float afx = soa.arrival_fx[i], afy = soa.arrival_fy[i], afz = soa.arrival_fz[i];
                if (afx * afx + afy * afy + afz * afz > 1.0e-6f) {
                    turnTowardTangent(soa.fx[i], soa.fy[i], soa.fz[i], afx, afy, afz, ux, uy, uz, 4.5f * step_dt);
                }
            } else {
                soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
            }
        } else if (is_ship && ship_ctx && !is_moving &&
                   st != NpcState::Brace && st != NpcState::Cower && st != NpcState::Sleep &&
                   st != NpcState::Salute &&
                   soa.ship_order[i] != static_cast<uint32_t>(ShipOrder::StandAtEase) &&
                   soa.ship_order[i] != static_cast<uint32_t>(ShipOrder::ClearRoom)) {
            if (soa.cluster_id[i] == 0u) {
                const float afx = soa.arrival_fx[i], afy = soa.arrival_fy[i], afz = soa.arrival_fz[i];
                if (afx * afx + afy * afy + afz * afz > 1.0e-6f) {
                    turnTowardTangent(soa.fx[i], soa.fy[i], soa.fz[i], afx, afy, afz, ux, uy, uz, 4.5f * step_dt);
                }
            }
            soa.state_timer[i] -= step_dt;
            if (soa.state_timer[i] > 3.0f && soa.cluster_id[i] == 0u) {
                soa.activity_timer[i] -= step_dt;
                if (soa.activity_timer[i] <= 0.0f) {
                    const uint32_t aseed = soa.slot_idx[i] * 67u + soa.task_seq[i] * 29u +
                                           static_cast<uint32_t>(soa.state_timer[i] * 13.0f) + 5u;
                    soa.activity_timer[i] = 12.0f + static_cast<float>(aseed % 13u);
                    const NpcRole role = static_cast<NpcRole>(soa.role[i]);
                    const uint32_t ridx = findRoomIndex(ship_ctx->nav, soa.room_id[i]);
                    const RoomClass rc = (ridx != UINT32_MAX) ? ship_ctx->nav.rooms[ridx].room_class : RoomClass::Unknown;
                    if (st == NpcState::Sit || st == NpcState::Eat) {
                        if (rc == RoomClass::Mess || rc == RoomClass::Bar) {
                            soa.state[i] = static_cast<uint8_t>((st == NpcState::Sit) ? NpcState::Eat : NpcState::Sit);
                        }
                    } else if (role == NpcRole::Engineer || role == NpcRole::HangarTech || role == NpcRole::RepairTech) {
                        static constexpr NpcState kEngSeq[3] = { NpcState::WorkConsole, NpcState::WorkKneel, NpcState::Idle };
                        soa.state[i] = static_cast<uint8_t>(kEngSeq[(static_cast<size_t>(st) + aseed) % 3u]);
                    } else if (role == NpcRole::Officer || role == NpcRole::Crew || role == NpcRole::Shopkeeper) {
                        soa.state[i] = static_cast<uint8_t>((st == NpcState::WorkConsole) ? NpcState::Idle : NpcState::WorkConsole);
                    }
                }
            }
            if (soa.state_timer[i] <= 0.0f && !cloaked) {
                const uint32_t seed = soa.slot_idx[i] * 53u + soa.task_seq[i] * 31u +
                                      soa.unstuck_count[i] * 17u +
                                      static_cast<uint32_t>(soa.phase_a[i] * 313.0f) + 7u;
                assignShipNextTask(*ship_ctx, soa, static_cast<uint32_t>(i), seed);
            }
        }

        // Gentle idle separation on ships so stationary NPCs in the same room never stack inside each other.
        if (is_ship && ship_ctx && !is_moving && st != NpcState::Sleep) {
            float idle_sx = 0.0f, idle_sy = 0.0f, idle_sz = 0.0f;
            const int32_t bcx = static_cast<int32_t>(std::floor(soa.px[i] * inv_cell));
            const int32_t bcy = static_cast<int32_t>(std::floor(soa.py[i] * inv_cell));
            const int32_t bcz = static_cast<int32_t>(std::floor(soa.pz[i] * inv_cell));
            int checked = 0;
            for (int32_t oz = -1; oz <= 1 && checked < 6; ++oz) {
                for (int32_t oy = -1; oy <= 1 && checked < 6; ++oy) {
                    for (int32_t ox = -1; ox <= 1 && checked < 6; ++ox) {
                        const int32_t b = hashCellKey(bcx + ox, bcy + oy, bcz + oz);
                        for (int32_t j = m_hashHead[static_cast<size_t>(b)]; j >= 0 && checked < 6; j = m_hashNext[static_cast<size_t>(j)]) {
                            const size_t ju = static_cast<size_t>(j);
                            if (ju == i || soa.room_id[ju] != soa.room_id[i]) continue;
                            const float rx = soa.px[i] - soa.px[ju];
                            const float ry = soa.py[i] - soa.py[ju];
                            const float rz = soa.pz[i] - soa.pz[ju];
                            const float dsq = rx * rx + ry * ry + rz * rz;
                            if (dsq < 1.8f * 1.8f) {
                                float nx = rx, ny = ry, nz = rz;
                                if (dsq < 1.0e-4f) {
                                    const float a = static_cast<float>(i) * 2.3999632f;
                                    const float sgn = (i < ju) ? 1.0f : -1.0f;
                                    nx = std::cos(a) * sgn;
                                    ny = std::sin(a) * sgn;
                                    nz = 0.0f;
                                } else {
                                    const float inv_d = 1.0f / std::sqrt(dsq);
                                    nx *= inv_d; ny *= inv_d; nz *= inv_d;
                                }
                                const float push = (1.8f - std::sqrt(std::max(0.0f, dsq))) * 0.5f;
                                idle_sx += nx * push;
                                idle_sy += ny * push;
                                idle_sz += nz * push;
                                ++checked;
                            }
                        }
                    }
                }
            }
            if (checked > 0) {
                projectTangent(idle_sx, idle_sy, idle_sz, ux, uy, uz, idle_sx, idle_sy, idle_sz);
                const float plen = std::sqrt(idle_sx * idle_sx + idle_sy * idle_sy + idle_sz * idle_sz);
                const float max_nudge = std::min(plen, 2.5f * step_dt);
                if (plen > 1.0e-4f && max_nudge > 0.0f) {
                    const float k = max_nudge / plen;
                    float npx = soa.px[i] + idle_sx * k;
                    float npy = soa.py[i] + idle_sy * k;
                    float npz = soa.pz[i] + idle_sz * k;
                    const bool has_grid = ShipNav::roomHasFloorGrid(ship_ctx->nav, soa.room_id[i]);
                    if (has_grid) {
                        float nudge_pos[3] = { npx, npy, npz };
                        const float nudge_up[3] = { ux, uy, uz };
                        uint32_t hit_rid = 0u;
                        if (ShipNav::snapToShipFloor(ship_ctx->ship, nudge_pos, nudge_up, 1.5f, 2.2f, &hit_rid) &&
                            hit_rid == soa.room_id[i] &&
                            ShipNav::isPointWalkableInRoom(ship_ctx->nav, soa.room_id[i], nudge_pos, 3.0f)) {
                            soa.px[i] = nudge_pos[0]; soa.py[i] = nudge_pos[1]; soa.pz[i] = nudge_pos[2];
                        }
                    } else {
                        const uint32_t ridx = findRoomIndex(ship_ctx->nav, soa.room_id[i]);
                        if (ridx != UINT32_MAX) {
                            const ShipRoomNode& r = ship_ctx->nav.rooms[ridx];
                            npx = std::max(r.bbox_min[0] + 0.5f, std::min(r.bbox_max[0] - 0.5f, npx));
                            npy = std::max(r.bbox_min[1] + 0.5f, std::min(r.bbox_max[1] - 0.5f, npy));
                            npz = std::max(r.bbox_min[2], std::min(r.bbox_max[2], npz));
                        }
                        soa.px[i] = npx; soa.py[i] = npy; soa.pz[i] = npz;
                        float nudge_pos[3] = { soa.px[i], soa.py[i], soa.pz[i] };
                        const float nudge_up[3] = { ux, uy, uz };
                        if (ShipNav::snapToShipFloor(ship_ctx->ship, nudge_pos, nudge_up, 1.5f, 2.5f)) {
                            soa.px[i] = nudge_pos[0]; soa.py[i] = nudge_pos[1]; soa.pz[i] = nudge_pos[2];
                        }
                    }
                }
            }
        }

        // Refresh local state after movement updates before checking social/salute guards.
        st = static_cast<NpcState>(soa.state[i]);
        const bool is_emergency = (st == NpcState::Brace || st == NpcState::Cower || st == NpcState::Sleep);
        const bool is_busy_task = (st == NpcState::WorkConsole || st == NpcState::WorkKneel || st == NpcState::Eat);

        // Social cluster facing/talking updates (never overrides emergency or busy tasks!).
        if (soa.cluster_id[i] != 0u && !cloaked && !is_moving && !is_emergency && !is_busy_task) {
            for (const auto& cl : clusters) {
                if (cl.id != soa.cluster_id[i]) continue;
                float to_cx, to_cy, to_cz;
                projectTangent(cl.cx - soa.px[i], cl.cy - soa.py[i], cl.cz - soa.pz[i],
                               ux, uy, uz, to_cx, to_cy, to_cz);
                if (normalize3(to_cx, to_cy, to_cz)) {
                    turnTowardTangent(soa.fx[i], soa.fy[i], soa.fz[i], to_cx, to_cy, to_cz, ux, uy, uz, 4.5f * step_dt);
                }
                const bool is_speaker = (cl.speaker_member < cl.member_indices.size() &&
                                         cl.member_indices[cl.speaker_member] == static_cast<uint32_t>(i));
                soa.state[i] = static_cast<uint8_t>(is_speaker ? NpcState::TalkGesture : NpcState::TalkNod);
                if (is_speaker) soa.flags[i] |= OSM_ACTOR_TALKING;
                else soa.flags[i] &= ~OSM_ACTOR_TALKING;
                break;
            }
        } else if (cloaked || is_emergency) {
            soa.flags[i] &= ~OSM_ACTOR_TALKING;
        }

        if (soa.ghost_pass[i]) soa.flags[i] |= OSM_ACTOR_NO_COLLIDE;
        else soa.flags[i] &= ~OSM_ACTOR_NO_COLLIDE;

        // Officer/garrison salute when player walks close (never overrides emergency!).
        if (player_same_frame && pd < 10.0f && !cloaked && !is_moving && !is_emergency &&
            (soa.role[i] == static_cast<uint8_t>(NpcRole::Officer) ||
             soa.role[i] == static_cast<uint8_t>(NpcRole::Garrison))) {
            soa.state[i] = static_cast<uint8_t>(NpcState::Salute);
        } else if (st == NpcState::Salute) {
            soa.state[i] = soa.duty_state[i];
        }

        // Subtle head look toward player in near LOD using full 3D dot products (arbitrary gravity_up!).
        // Positive head_yaw turns LEFT (-X) matching rotZ(+yaw) in mod-actors.ts, actors.cpp, and DpBody::m_RenderedHeadTurn.
        if (player_same_frame && lod == 0u && pd < 18.0f && pd > 0.5f) {
            const float dx = m_player.pos[0] - soa.px[i];
            const float dy = m_player.pos[1] - soa.py[i];
            const float dz = m_player.pos[2] - soa.pz[i];
            const float dot_f = dx * soa.fx[i] + dy * soa.fy[i] + dz * soa.fz[i];
            if (dot_f > 0.1f) {
                const float side_x = soa.fy[i] * uz - soa.fz[i] * uy;
                const float side_y = soa.fz[i] * ux - soa.fx[i] * uz;
                const float side_z = soa.fx[i] * uy - soa.fy[i] * ux;
                const float dot_r = dx * side_x + dy * side_y + dz * side_z;
                const float target = std::max(-0.65f, std::min(0.65f, std::atan2(-dot_r, dot_f)));
                const float alpha = std::min(1.0f, step_dt * 8.0f);
                soa.head_yaw[i] += (target - soa.head_yaw[i]) * alpha;
            } else {
                soa.head_yaw[i] *= 0.85f;
            }
        } else {
            soa.head_yaw[i] *= 0.85f;
        }

        const uint32_t new_clip = clipForState(static_cast<NpcState>(soa.state[i]));
        if (new_clip != soa.clip_a[i]) {
            soa.clip_b[i] = soa.clip_a[i];
            soa.phase_b[i] = soa.phase_a[i];
            soa.clip_a[i] = new_clip;
            soa.blend[i] = 1.0f;
            if (new_clip == OSM_CLIP_SALUTE) soa.phase_a[i] = 0.0f;
        }
        advanceAnimPhase(soa, i, dt_s);
    }
}

void CrowdSim::tick(float dt_s) {
    if (dt_s <= 0.0f || !std::isfinite(dt_s)) return;
    const float clamped = std::min(kFarIntervalS, dt_s);
    for (auto& kv : m_ships) {
        ShipBatch& b = kv.second;
        bool expired = false;
        if (b.combat_brace_timer > 0.0f) {
            b.combat_brace_timer = std::max(0.0f, b.combat_brace_timer - clamped);
            if (b.combat_brace_timer == 0.0f) expired = true;
        }
        for (auto fit = b.room_fire_timer.begin(); fit != b.room_fire_timer.end(); ) {
            fit->second -= clamped;
            if (fit->second <= 0.0f) {
                fit = b.room_fire_timer.erase(fit);
                expired = true;
            } else {
                ++fit;
            }
        }
        if (expired) {
            updateShipReactivity(b);
        }
        b.cluster_refresh_timer -= clamped;
        if (b.cluster_refresh_timer <= 0.0f) {
            b.cluster_refresh_timer = 4.0f;
            rebuildClusters(b.soa, b.clusters, OSM_FRAME_SHIP, b.ship, !ShipNav::isCloaked(b.state), &b.nav);
        }
        stepBatch(b.soa, b.clusters, &b, nullptr, clamped, true);
    }
    if (m_world.initialized) {
        stepBatch(m_world.soa, m_world.clusters, nullptr, &m_world, clamped, false);
    }
}

// ---------------------------------------------------------------- Instance export

void CrowdSim::buildInstances(const CrowdSoA& soa, bool allow_talking,
                              std::vector<OsmActorInstance>& out) const {
    const size_t n = soa.size();
    out.clear();
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (!soa.lift_phase.empty() && soa.lift_phase[i] == 2u) continue;
        out.emplace_back();
        OsmActorInstance& inst = out.back();
        inst.actor_id = soa.actor_id[i];
        inst.archetype = soa.archetype[i];
        const float pos[3] = { soa.px[i], soa.py[i], soa.pz[i] };
        const float fwd[3] = { soa.fx[i], soa.fy[i], soa.fz[i] };
        const float up[3] = { soa.ux[i], soa.uy[i], soa.uz[i] };
        composeActorXform(pos, fwd, up, soa.scale[i], inst.xform);
        inst.clip_a = soa.clip_a[i];
        inst.clip_b = soa.clip_b[i];
        inst.phase_a = soa.phase_a[i];
        inst.phase_b = soa.phase_b[i];
        inst.blend = soa.blend[i];
        inst.head_yaw = soa.head_yaw[i];
        inst.head_pitch = soa.head_pitch[i];
        inst.tint_rgba = soa.tint_rgba[i];
        inst.light[0] = 1.0f; inst.light[1] = 1.0f; inst.light[2] = 1.0f; inst.light[3] = -1.0f;
        inst.prop_mesh = (soa.lod[i] == 0u) ? soa.prop_mesh[i] : 0u;
        inst.flags = allow_talking ? soa.flags[i] : (soa.flags[i] & ~OSM_ACTOR_TALKING);
    }
}

void CrowdSim::buildShipInstances(OsmShip ship, std::vector<OsmActorInstance>& out) const {
    const auto it = m_ships.find(ship);
    if (it == m_ships.end()) {
        out.clear();
        return;
    }
    buildInstances(it->second.soa, !ShipNav::isCloaked(it->second.state), out);
}

void CrowdSim::buildWorldInstances(std::vector<OsmActorInstance>& out) const {
    if (!m_world.initialized) {
        out.clear();
        return;
    }
    buildInstances(m_world.soa, true, out);
}

uint32_t CrowdSim::shipActorCount(OsmShip ship) const {
    const auto it = m_ships.find(ship);
    return (it == m_ships.end()) ? 0u : static_cast<uint32_t>(it->second.soa.size());
}

uint32_t CrowdSim::worldActorCount() const {
    return m_world.initialized ? static_cast<uint32_t>(m_world.soa.size()) : 0u;
}

float CrowdSim::shipSpeedScale(OsmShip ship) const {
    const auto it = m_ships.find(ship);
    return (it == m_ships.end()) ? 1.0f : it->second.speed_scale;
}

// ---------------------------------------------------------------- Debug helpers

void CrowdSim::fillDebugState(const CrowdSoA& soa, uint32_t idx, ActorDebugState& out) {
    out.actor_id = soa.actor_id[idx];
    out.slot_idx = soa.slot_idx[idx];
    out.role = static_cast<NpcRole>(soa.role[idx]);
    out.state = static_cast<NpcState>(soa.state[idx]);
    out.outfit = soa.outfit[idx];
    out.room_id = soa.room_id[idx];
    out.target_room_id = soa.target_room_id[idx];
    out.clip_a = soa.clip_a[idx];
    out.px = soa.px[idx]; out.py = soa.py[idx]; out.pz = soa.pz[idx];
    out.fx = soa.fx[idx]; out.fy = soa.fy[idx]; out.fz = soa.fz[idx];
    out.ux = soa.ux[idx]; out.uy = soa.uy[idx]; out.uz = soa.uz[idx];
    out.is_droid = (soa.is_droid[idx] != 0u);
    out.in_zero_g = (soa.in_zero_g[idx] != 0u);
    out.evading_player = (soa.evading_player[idx] != 0u);
    out.ghost_pass = (soa.ghost_pass[idx] != 0u);
    out.sheltered = (soa.sheltered[idx] != 0u);
    out.unstuck_count = soa.unstuck_count[idx];
    out.lift_phase = soa.lift_phase.empty() ? 0u : soa.lift_phase[idx];
    out.lod = soa.lod[idx];
}

bool CrowdSim::debugGetShipActor(OsmShip ship, uint32_t idx, ActorDebugState& out) const {
    const auto it = m_ships.find(ship);
    if (it == m_ships.end() || idx >= it->second.soa.size()) return false;
    fillDebugState(it->second.soa, idx, out);
    return true;
}

bool CrowdSim::debugGetShipActorById(OsmShip ship, uint32_t actor_id, ActorDebugState& out) const {
    const auto it = m_ships.find(ship);
    if (it == m_ships.end()) return false;
    const CrowdSoA& s = it->second.soa;
    const uint32_t hint = actor_id & 0x0FFFu;
    if (hint < s.size() && s.actor_id[hint] == actor_id) {
        fillDebugState(s, hint, out);
        return true;
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
        if (s.actor_id[i] == actor_id) {
            fillDebugState(s, i, out);
            return true;
        }
    }
    return false;
}

bool CrowdSim::debugGetWorldActor(uint32_t idx, ActorDebugState& out) const {
    if (!m_world.initialized || idx >= m_world.soa.size()) return false;
    fillDebugState(m_world.soa, idx, out);
    return true;
}

bool CrowdSim::debugGetWorldActorById(uint32_t actor_id, ActorDebugState& out) const {
    if (!m_world.initialized) return false;
    const CrowdSoA& s = m_world.soa;
    if (actor_id >= kWorldActorBase) {
        const uint32_t hint = actor_id - kWorldActorBase;
        if (hint < s.size() && s.actor_id[hint] == actor_id) {
            fillDebugState(s, hint, out);
            return true;
        }
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
        if (s.actor_id[i] == actor_id) {
            fillDebugState(s, i, out);
            return true;
        }
    }
    return false;
}

void CrowdSim::debugPlaceShipActor(OsmShip ship, uint32_t idx,
                                   float px, float py, float pz,
                                   float tx, float ty, float tz) {
    auto it = m_ships.find(ship);
    if (it == m_ships.end() || idx >= it->second.soa.size()) return;
    CrowdSoA& s = it->second.soa;
    s.px[idx] = px; s.py[idx] = py; s.pz[idx] = pz;
    s.tx[idx] = tx; s.ty[idx] = ty; s.tz[idx] = tz;
    s.last_prog_x[idx] = px; s.last_prog_y[idx] = py; s.last_prog_z[idx] = pz;
    s.paths[idx].clear();
    s.path_cursor[idx] = 0u;
    s.lift_phase[idx] = 0u;
    s.lift_timer[idx] = 0.0f;
    s.lift_hold_retries[idx] = 0u;
    s.state[idx] = static_cast<uint8_t>(NpcState::Walk);
    s.clip_a[idx] = OSM_CLIP_WALK;
    s.stuck_timer[idx] = 0.0f;
}

void CrowdSim::debugPlaceShipActorInRoom(OsmShip ship, uint32_t idx, uint32_t room_id,
                                         float px, float py, float pz) {
    auto it = m_ships.find(ship);
    if (it == m_ships.end() || idx >= it->second.soa.size()) return;
    CrowdSoA& s = it->second.soa;
    s.room_id[idx] = room_id;
    s.target_room_id[idx] = room_id;
    s.px[idx] = px; s.py[idx] = py; s.pz[idx] = pz;
    s.tx[idx] = px; s.ty[idx] = py; s.tz[idx] = pz;
    s.paths[idx].clear();
    s.path_cursor[idx] = 0u;
    s.lift_phase[idx] = 0u;
    s.lift_timer[idx] = 0.0f;
    s.lift_hold_retries[idx] = 0u;
    const uint32_t ridx = findRoomIndex(it->second.nav, room_id);
    if (ridx != UINT32_MAX) {
        const auto& r = it->second.nav.rooms[ridx];
        s.ux[idx] = r.gravity_up[0];
        s.uy[idx] = r.gravity_up[1];
        s.uz[idx] = r.gravity_up[2];
        s.in_zero_g[idx] = (r.gravity_type == static_cast<uint32_t>(GravityType::Zero)) ? 1u : 0u;
        if (s.in_zero_g[idx]) {
            s.state[idx] = static_cast<uint8_t>(NpcState::Brace);
            s.clip_a[idx] = OSM_CLIP_BRACE;
        }
    }
}

void CrowdSim::debugForceBlocked(OsmShip ship, uint32_t idx, bool blocked) {
    auto it = m_ships.find(ship);
    if (it == m_ships.end() || idx >= it->second.soa.size()) return;
    it->second.soa.forced_blocked[idx] = blocked ? 1u : 0u;
    if (blocked) {
        it->second.soa.state[idx] = static_cast<uint8_t>(NpcState::Walk);
        it->second.soa.clip_a[idx] = OSM_CLIP_WALK;
        it->second.soa.tx[idx] = it->second.soa.px[idx] + 20.0f;
    }
}

void CrowdSim::debugSetWorldActorCount(const CityNav& city_nav,
                                       const OsmCityInfo& city_info,
                                       const IdentityStore& ids,
                                       uint32_t count) {
    m_world.city = city_info;
    populateWorldActors(m_world, city_nav, ids, count);
    m_world.nav_revision = city_nav.revision();
    m_world.initialized = true;
    updateWorldReactivity(m_world, city_nav);
}

bool CrowdSim::debugGetWorldBounds(uint32_t domain_idx, float& min_x, float& max_x,
                                   float& min_y, float& max_y) const {
    if (!m_world.initialized || domain_idx >= m_world.domain_bounds_min_x.size()) return false;
    min_x = m_world.domain_bounds_min_x[domain_idx];
    max_x = m_world.domain_bounds_max_x[domain_idx];
    min_y = m_world.domain_bounds_min_y[domain_idx];
    max_y = m_world.domain_bounds_max_y[domain_idx];
    return true;
}

uint8_t CrowdSim::debugWorldCellAt(uint32_t domain_idx, float x, float y) const {
    if (!m_world.initialized || domain_idx >= m_world.grids.size()) return kCellWater;
    const DomainGrid& g = m_world.grids[domain_idx];
    const int32_t gx = g.worldToGridX(x);
    const int32_t gy = g.worldToGridY(y);
    if (!g.inBounds(gx, gy)) return kCellWater;
    return g.cells[static_cast<size_t>(gy * g.width + gx)];
}

void CrowdSim::setPropCache(const PropCache* cache) {
    // TODO(Writer C)
    m_propCache = cache;
}

void CrowdSim::setShipClock(OsmShip ship, const LocalClock& clock) {
    // TODO(Writer C)
    ShipBatch& batch = m_ships[ship];
    batch.ship = ship;
    batch.clock = clock;
    batch.has_clock = true;
}

void CrowdSim::setCityClock(const LocalClock& clock) {
    // TODO(Writer C)
    m_world.clock = clock;
    m_world.has_clock = true;
}

void CrowdSim::setDialogueActiveActor(uint32_t actor_id) {
    // TODO(Writer C)
    m_dialogueActiveActor = actor_id;
}

bool CrowdSim::getShipActorRoutine(OsmShip ship, uint32_t actor_id, ActorRoutineSnapshot& out) const {
    // TODO(Writer C)
    (void)ship;
    (void)actor_id;
    out = ActorRoutineSnapshot{};
    return false;
}

bool CrowdSim::getWorldActorRoutine(uint32_t actor_id, ActorRoutineSnapshot& out) const {
    // TODO(Writer C)
    (void)actor_id;
    out = ActorRoutineSnapshot{};
    return false;
}

bool CrowdSim::popPendingBanter(BanterEvent& out) {
    // TODO(Writer C)
    if (m_pendingBanter.empty()) {
        out = BanterEvent{};
        return false;
    }
    out = m_pendingBanter.front();
    m_pendingBanter.erase(m_pendingBanter.begin());
    return true;
}

void CrowdSim::setActiveBuildingInterior(OsmBuilding building, const ShipNavData* interior_nav, double now_s) {
    // TODO(Writer C)
    m_activeInteriorBuilding = building;
    m_activeInteriorNav = interior_nav;
    m_activeInteriorLastSeenS = now_s;
    m_activeInteriorStaleTimer = 0.0f;
}

void CrowdSim::buildBuildingInstances(OsmBuilding building, std::vector<OsmActorInstance>& out) const {
    // TODO(Writer C)
    (void)building;
    out.clear();
}

uint32_t CrowdSim::buildingActorCount(OsmBuilding building) const {
    // TODO(Writer C)
    (void)building;
    return 0u;
}

bool CrowdSim::debugGetBuildingActorById(OsmBuilding building, uint32_t actor_id, ActorDebugState& out) const {
    // TODO(Writer C)
    (void)building;
    (void)actor_id;
    out = ActorDebugState{};
    return false;
}

} // namespace npc
