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
constexpr uint32_t kMaxPendingBanter = 8u;
constexpr float kShipOrderDurationS = 600.0f;
constexpr float kPostEventDurationS = 240.0f;
constexpr float kDoorwayExitCooldownS = 2.5f;
constexpr float kInteriorDemoteTimeoutS = 2.0f;
constexpr float kIndoorsHiddenTickIntervalS = 5.0f;
constexpr float kOffGridCommuteIntervalS = 1.0f;

float vecDist3(float ax, float ay, float az, float bx, float by, float bz) {
    const float dx = ax - bx;
    const float dy = ay - by;
    const float dz = az - bz;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool isPointInGrid(const DomainGrid& g, float x, float y) {
    if (g.width <= 0 || g.height <= 0 || g.cells.empty()) return false;
    const int32_t gx = g.worldToGridX(x);
    const int32_t gy = g.worldToGridY(y);
    return g.inBounds(gx, gy);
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
    const uint32_t h = static_cast<uint32_t>(cx) * 73856093u ^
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
        if (ShipNav::roomAllowsAmbient(nav, r.room_id) && r.room_id != avoid_room_id && r.air >= 0.25f) {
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
        if (ShipNav::roomAllowsAmbient(nav, r.room_id) && r.room_class == rc) return r.room_id;
    }
    return 0u;
}

bool isPatrolRole(NpcRole role) {
    return role == NpcRole::Security ||
           role == NpcRole::ServiceDroid ||
           role == NpcRole::MooredVisitor ||
           role == NpcRole::Worker;
}

bool isTechRole(NpcRole role) {
    return role == NpcRole::Engineer ||
           role == NpcRole::HangarTech ||
           role == NpcRole::RepairTech;
}

float traitSubtaskScale(Trait t) {
    if (t == Trait::Methodical) return 1.25f;
    if (t == Trait::Chatty) return 0.75f;
    return 1.0f;
}

float nextSubtaskDuration(NpcRole role, Trait t, uint32_t seed) {
    if (role == NpcRole::Security || role == NpcRole::ServiceDroid) {
        return (18.0f + static_cast<float>(seed % 19u)) * traitSubtaskScale(t);
    }
    return (45.0f + static_cast<float>(seed % 66u)) * traitSubtaskScale(t);
}

uint8_t currentWatchIndex(const LocalClock& clk) {
    const float h = SimClock::wrapHour24(clk.hour_24);
    return static_cast<uint8_t>(static_cast<uint32_t>(std::floor(h / 8.0f)) % 3u);
}

bool holdsSeatSpot(const ShipNavData& nav, uint32_t spot_idx) {
    if (spot_idx >= nav.spots.size()) return false;
    const uint32_t kind = nav.spots[spot_idx].spot_kind;
    return kind == kSpotSeat || kind == kSpotGameTable;
}

bool containsCaseInsensitive(const std::string& hay, const char* needle) {
    if (!needle || !*needle) return false;
    const size_t nlen = std::strlen(needle);
    if (hay.size() < nlen) return false;
    for (size_t i = 0; i + nlen <= hay.size(); ++i) {
        bool ok = true;
        for (size_t j = 0; j < nlen; ++j) {
            unsigned char a = static_cast<unsigned char>(hay[i + j]);
            unsigned char b = static_cast<unsigned char>(needle[j]);
            if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
            if (a != b) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

uint32_t pickInteriorExitRoom(const ShipNavData& inav) {
    if (inav.rooms.empty()) return UINT32_MAX;
    uint32_t best_pref = UINT32_MAX;
    int best_pref_rank = -1;
    float best_pref_z = 1.0e30f;

    uint32_t best_any = UINT32_MAX;
    float best_any_z = 1.0e30f;

    for (uint32_t i = 0; i < static_cast<uint32_t>(inav.rooms.size()); ++i) {
        const ShipRoomNode& r = inav.rooms[i];
        if (!ShipNav::roomAllowsAmbient(inav, r.room_id)) continue;
        const float rz = r.bbox_min[2];
        if (best_any == UINT32_MAX || rz < best_any_z - 0.1f) {
            best_any = i;
            best_any_z = rz;
        }
        int rank = -1;
        if (r.room_class == RoomClass::Airlock) {
            rank = 3;
        } else if (containsCaseInsensitive(r.name, "lobby") ||
                   containsCaseInsensitive(r.name, "entry") ||
                   containsCaseInsensitive(r.name, "entrance") ||
                   containsCaseInsensitive(r.name, "foyer")) {
            rank = 2;
        } else if (r.room_class == RoomClass::Corridor || containsCaseInsensitive(r.name, "hall")) {
            rank = 1;
        }
        if (rank >= 0) {
            if (best_pref == UINT32_MAX ||
                rz < best_pref_z - 0.5f ||
                (std::fabs(rz - best_pref_z) <= 0.5f && rank > best_pref_rank)) {
                best_pref = i;
                best_pref_rank = rank;
                best_pref_z = rz;
            }
        }
    }
    if (best_pref != UINT32_MAX) return best_pref;
    if (best_any != UINT32_MAX) return best_any;
    return 0u;
}

void releaseSpotReservation(std::unordered_map<uint32_t, uint32_t>& table,
                            CrowdSoA& s, uint32_t idx) {
    if (idx >= s.reserved_spot.size()) return;
    const uint32_t sp = s.reserved_spot[idx];
    if (sp != UINT32_MAX) {
        auto it = table.find(sp);
        if (it != table.end() && it->second == s.actor_id[idx]) {
            table.erase(it);
        }
        s.reserved_spot[idx] = UINT32_MAX;
    }
    if (idx < s.reserved_spot_id.size()) {
        s.reserved_spot_id[idx] = 0u;
    }
    s.spot_idx[idx] = UINT32_MAX;
}

bool tryReserveSpot(std::unordered_map<uint32_t, uint32_t>& table,
                    CrowdSoA& s, uint32_t idx, uint32_t spot_idx,
                    uint32_t spot_id) {
    if (spot_idx == UINT32_MAX || idx >= s.reserved_spot.size()) return false;
    const auto it = table.find(spot_idx);
    if (it != table.end() && it->second != s.actor_id[idx]) {
        return false;
    }
    if (s.reserved_spot[idx] != UINT32_MAX && s.reserved_spot[idx] != spot_idx) {
        releaseSpotReservation(table, s, idx);
    }
    table[spot_idx] = s.actor_id[idx];
    s.reserved_spot[idx] = spot_idx;
    if (idx < s.reserved_spot_id.size()) {
        s.reserved_spot_id[idx] = spot_id;
    }
    s.spot_idx[idx] = spot_idx;
    return true;
}

bool isSpotReservedByOther(const std::unordered_map<uint32_t, uint32_t>& table,
                           uint32_t spot_idx, uint32_t actor_id) {
    const auto it = table.find(spot_idx);
    return it != table.end() && it->second != actor_id;
}

void updateActorProp(const PropCache* cache, CrowdSoA& s, uint32_t idx) {
    if (!cache) {
        s.prop_mesh[idx] = 0u;
        return;
    }
    const PackageKind pkg = static_cast<PackageKind>(s.active_package[idx]);
    const NpcRole role = static_cast<NpcRole>(s.role[idx]);
    const NpcState st = static_cast<NpcState>(s.state[idx]);
    s.prop_mesh[idx] = cache->meshFor(PropCache::propKindFor(pkg, role, st));
}

NpcState stateForShipSpot(const ShipSpotNode& sp, NpcRole role, RoomClass rclass, uint32_t seed) {
    if (sp.spot_kind == kSpotBerth) {
        return NpcState::Sleep;
    }
    if (sp.spot_kind == kSpotSeat || sp.spot_kind == kSpotGameTable) {
        if (sp.activity == "eat" || ((rclass == RoomClass::Mess || rclass == RoomClass::Bar) && (seed & 1u) != 0u)) {
            return NpcState::Eat;
        }
        return NpcState::Sit;
    }
    if (sp.spot_kind == kSpotWork) {
        if (sp.posture == 2u || sp.activity == "kneel" || sp.activity == "repair") {
            return NpcState::WorkKneel;
        }
        if (sp.activity.empty() && isTechRole(role)) {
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

NpcState stateForPackageFallback(PackageKind pkg, NpcRole role, uint32_t seed,
                                 bool has_berth, bool has_seat = false) {
    switch (pkg) {
        case PackageKind::Sleep:
            if (has_berth) return NpcState::Sleep;
            return has_seat ? NpcState::Sit : NpcState::Idle;
        case PackageKind::Meal:
            if (has_seat) {
                return ((seed & 1u) != 0u) ? NpcState::Eat : NpcState::Sit;
            }
            return ((seed % 3u) == 0u) ? NpcState::TalkNod
                                       : (((seed % 3u) == 1u) ? NpcState::TalkGesture : NpcState::Idle);
        case PackageKind::Leisure:
            if (has_seat) {
                return ((seed % 3u) == 0u) ? NpcState::Sit : NpcState::Idle;
            }
            return ((seed % 3u) == 0u) ? NpcState::TalkGesture
                                       : (((seed % 3u) == 1u) ? NpcState::TalkNod : NpcState::Idle);
        case PackageKind::Work:
        case PackageKind::Charging:
            if (isTechRole(role)) {
                return ((seed & 1u) != 0u) ? NpcState::WorkKneel : NpcState::WorkConsole;
            }
            if (role == NpcRole::Officer || role == NpcRole::Crew || role == NpcRole::Shopkeeper) {
                return NpcState::WorkConsole;
            }
            if (role == NpcRole::Worker) {
                return ((seed & 1u) != 0u) ? NpcState::WorkKneel : NpcState::WorkConsole;
            }
            return NpcState::Idle;
        case PackageKind::PostEventRecovery:
            if (isTechRole(role) || role == NpcRole::Security) {
                return ((seed & 1u) != 0u) ? NpcState::WorkKneel : NpcState::WorkConsole;
            }
            if (has_seat) {
                return ((seed & 1u) != 0u) ? NpcState::Sit : NpcState::TalkGesture;
            }
            return ((seed & 1u) != 0u) ? NpcState::TalkNod : NpcState::TalkGesture;
        case PackageKind::Errand:
            return ((seed & 1u) != 0u) ? NpcState::Idle : NpcState::WorkConsole;
        case PackageKind::DirectInteraction:
            return NpcState::Idle;
        case PackageKind::Emergency:
            return NpcState::Brace;
        case PackageKind::FallbackIdle:
        default:
            return NpcState::Idle;
    }
}

NpcState variedFallbackState(NpcRole role, uint32_t seed) {
    switch (role) {
        case NpcRole::Officer:
        case NpcRole::Crew:
        case NpcRole::Shopkeeper: {
            static constexpr NpcState kSeq[4] = {
                NpcState::WorkConsole, NpcState::Idle, NpcState::WorkConsole, NpcState::TalkNod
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
                NpcState::Idle, NpcState::TalkGesture, NpcState::TalkNod, NpcState::Idle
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
            if (sp.spot_kind == kSpotSeat || sp.spot_kind == kSpotGameTable || sp.spot_kind == kSpotWaypoint) score += 30;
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

const CityBuildingState* findBuildingState(const std::vector<CityBuildingState>& buildings,
                                           const std::unordered_map<OsmBuilding, uint32_t>& idx_map,
                                           OsmBuilding handle) {
    if (handle == 0u) return nullptr;
    const auto it = idx_map.find(handle);
    if (it == idx_map.end() || it->second >= buildings.size()) return nullptr;
    return &buildings[it->second];
}

void buildingCenterXY(const CityBuildingState& b, float& cx, float& cy) {
    cx = b.info.transform[3];
    cy = b.info.transform[7];
}

std::string buildingLabelFor(const OsmBuildingInfo* b, bool is_home) {
    if (!b) return is_home ? "Quarters" : "Town Square";
    switch (b->industry_type) {
        case 1u:   return "Town Square";
        case 18u:
        case 27u:  return "Barracks";
        case 20u:  return "Residence";
        case 21u:  return "Hotel";
        case 22u:  return "Apartment";
        case 40u:  return "Bakery";
        case 100u: return "Bank";
        case 101u: return "Exchange";
        case 102u: return "Casino";
        case 103u: return "Market";
        case 104u: return "Retail Store";
        case 105u: return "Cantina";
        case 111u: return "Starport Terminal";
        case 112u: return "Arena";
        case 114u: return "Park";
        case 121u: return "Hospital";
        case 123u: return "Capitol";
        case 124u: return "Precinct";
        case 125u: return "Academy";
        case 126u: return "Hangar";
        default: break;
    }
    switch (CityNav::classifyBuildingIndustry(*b)) {
        case CityBuildingCategory::Home:            return "Residence";
        case CityBuildingCategory::TavernLeisure:   return "Cantina";
        case CityBuildingCategory::CivicCommercial: return "Civic Hall";
        case CityBuildingCategory::Industrial:      return "Industrial Works";
        case CityBuildingCategory::Military:        return "Garrison";
        case CityBuildingCategory::Infrastructure:
        default:                                    return is_home ? "Quarters" : "Town Square";
    }
}

uint32_t prefOutfitForShipRole(NpcRole role) {
    switch (role) {
        case NpcRole::Officer:
        case NpcRole::Crew:          return OSM_OUTFIT_UNIFORM;
        case NpcRole::Engineer:
        case NpcRole::HangarTech:
        case NpcRole::RepairTech:
        case NpcRole::Worker:
        case NpcRole::ServiceDroid:  return OSM_OUTFIT_WORKWEAR;
        case NpcRole::Security:
        case NpcRole::Garrison:      return OSM_OUTFIT_ARMOR;
        case NpcRole::Shopkeeper:
        case NpcRole::Passenger:
        case NpcRole::MooredVisitor:
        case NpcRole::Civilian:
        case NpcRole::OutpostTech:
        default:                     return OSM_OUTFIT_CIVILIAN;
    }
}

struct SelectedRoomSpot {
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float facing[3] = { 0.0f, 1.0f, 0.0f };
    NpcState state = NpcState::Idle;
    uint32_t spot_idx = UINT32_MAX;
    bool has_berth = false;
};

// Stage B spot selector inside a target ShipNavData room (used by ships and loaded building interiors).
// Exclusively reserves fixed spots, biases Meal/Leisure toward social ties, falls back to Stage B
// open-floor rings / perimeter work spots, and never air-sits without a real seat spot.
bool selectSpotInNavRoom(const ShipNavData& nav,
                         OsmShip snap_ship,
                         std::unordered_map<uint32_t, uint32_t>& reservations,
                         const CrowdSoA& soa,
                         const SocialGraph* social,
                         uint32_t actor_idx,
                         uint32_t room_id,
                         PackageKind pkg,
                         const RoutineProfile* prof,
                         uint32_t seed,
                         uint32_t avoid_spot_idx,
                         std::vector<float>& scratch_occupied_xyz,
                         SelectedRoomSpot& out) {
    const uint32_t ridx = findRoomIndex(nav, room_id);
    if (ridx == UINT32_MAX) return false;
    const ShipRoomNode& room = nav.rooms[ridx];
    const uint32_t actor_id = soa.actor_id[actor_idx];
    const NpcRole role = static_cast<NpcRole>(soa.role[actor_idx]);

    // Locate any tied peer already in this room for Meal/Leisure meetup bias.
    float tie_pos[3] = { 0.0f, 0.0f, 0.0f };
    bool has_tie_pos = false;
    if (social && (pkg == PackageKind::Meal || pkg == PackageKind::Leisure || pkg == PackageKind::PostEventRecovery)) {
        const SocialTies& ties = social->tiesFor(soa.slot_idx[actor_idx]);
        for (uint32_t t = 0; t < ties.count && !has_tie_pos; ++t) {
            const uint32_t pslot = ties.peer_slot[t];
            if (pslot < soa.size() && soa.slot_idx[pslot] == pslot &&
                pslot != actor_idx && soa.room_id[pslot] == room_id &&
                soa.lift_phase[pslot] != 2u) {
                tie_pos[0] = soa.px[pslot];
                tie_pos[1] = soa.py[pslot];
                tie_pos[2] = soa.pz[pslot];
                has_tie_pos = true;
            }
        }
    }

    auto tryClaimFixed = [&](uint32_t si, NpcState forced_state, bool is_berth) -> bool {
        if (si >= nav.spots.size() || si == avoid_spot_idx) return false;
        const ShipSpotNode& sp = nav.spots[si];
        if (sp.room_id != room_id || sp.spot_kind == kSpotStation || sp.occupied) return false;
        if (isSpotReservedByOther(reservations, si, actor_id)) return false;
        out.pos[0] = sp.pos[0]; out.pos[1] = sp.pos[1]; out.pos[2] = sp.pos[2];
        if (snap_ship != 0u) {
            ShipNav::snapToShipFloor(snap_ship, out.pos, sp.gravity_up, 2.5f, 8.0f);
        }
        out.facing[0] = sp.facing[0]; out.facing[1] = sp.facing[1]; out.facing[2] = sp.facing[2];
        out.state = forced_state;
        out.spot_idx = si;
        out.has_berth = is_berth;
        return true;
    };

    // 1. Honor anchor spot first when matching the active package.
    if (prof) {
        if (pkg == PackageKind::Sleep && prof->home_spot_idx != UINT32_MAX &&
            prof->home_spot_idx < nav.spots.size() &&
            nav.spots[prof->home_spot_idx].spot_kind == kSpotBerth) {
            if (tryClaimFixed(prof->home_spot_idx, NpcState::Sleep, true)) return true;
        }
        if ((pkg == PackageKind::Work || pkg == PackageKind::PostEventRecovery) &&
            prof->work_spot_idx != UINT32_MAX && prof->work_spot_idx < nav.spots.size()) {
            const ShipSpotNode& wsp = nav.spots[prof->work_spot_idx];
            const NpcState wst = stateForShipSpot(wsp, role, room.room_class, seed);
            if (tryClaimFixed(prof->work_spot_idx, wst, false)) return true;
        }
    }

    // 2. Scan fixed spots in target room matching the active package.
    uint32_t best_si = UINT32_MAX;
    int best_score = -1000000;
    bool best_is_berth = false;
    for (uint32_t si = 0; si < static_cast<uint32_t>(nav.spots.size()); ++si) {
        if (si == avoid_spot_idx) continue;
        const ShipSpotNode& sp = nav.spots[si];
        if (sp.room_id != room_id || sp.spot_kind == kSpotStation || sp.occupied) continue;
        if (isSpotReservedByOther(reservations, si, actor_id)) continue;

        bool match = false;
        bool is_berth = false;
        int sc = static_cast<int>(((si * 2654435761u) ^ (seed * 73856093u)) % 19u);

        if (pkg == PackageKind::Sleep) {
            if (sp.spot_kind == kSpotBerth) {
                match = true;
                is_berth = true;
                sc += 100;
            } else if (sp.spot_kind == kSpotSeat) {
                // Berth-less fallback prefers a free seat (NpcState::Sit).
                match = true;
                sc += 20;
            }
        } else if (pkg == PackageKind::Meal || pkg == PackageKind::Leisure ||
                   (pkg == PackageKind::PostEventRecovery && !isTechRole(role) && role != NpcRole::Security)) {
            if (sp.spot_kind == kSpotSeat || sp.spot_kind == kSpotGameTable) {
                match = true;
                sc += 60;
            } else if (ShipNav::isCitizenPostKind(sp.spot_kind)) {
                match = true;
                sc += 25;
            }
            if (match && has_tie_pos) {
                const float d = vecDist3(sp.pos[0], sp.pos[1], sp.pos[2], tie_pos[0], tie_pos[1], tie_pos[2]);
                if (d <= 10.0f) sc += 80;
            }
        } else {
            // Work / PostEventRecovery (tech/security) / Errand / Charging
            if (sp.spot_kind == kSpotWork || ShipNav::isParkingSpotKind(sp.spot_kind) ||
                ShipNav::isCitizenPostKind(sp.spot_kind) || ShipNav::isTroopPostKind(sp.spot_kind) ||
                ShipNav::isStationDesignerKind(sp.spot_kind)) {
                match = true;
                sc += 70;
            } else if (sp.spot_kind == kSpotWaypoint) {
                match = true;
                sc += 25;
            }
        }

        if (match && sc > best_score) {
            best_score = sc;
            best_si = si;
            best_is_berth = is_berth;
        }
    }

    if (best_si != UINT32_MAX) {
        const ShipSpotNode& sp = nav.spots[best_si];
        const bool is_seat = holdsSeatSpot(nav, best_si);
        NpcState st = stateForShipSpot(sp, role, room.room_class, seed);
        if (pkg == PackageKind::Sleep) {
            st = best_is_berth ? NpcState::Sleep : (is_seat ? NpcState::Sit : NpcState::Idle);
        } else if (pkg == PackageKind::Meal) {
            st = is_seat ? (((seed & 1u) != 0u) ? NpcState::Eat : NpcState::Sit)
                         : (((seed & 1u) != 0u) ? NpcState::TalkNod : NpcState::Idle);
        } else if (pkg == PackageKind::Leisure) {
            st = is_seat ? (((seed % 3u) == 0u) ? NpcState::Sit : NpcState::Idle)
                         : (((seed & 1u) != 0u) ? NpcState::TalkGesture : NpcState::Idle);
        } else if (pkg == PackageKind::PostEventRecovery && !isTechRole(role) && role != NpcRole::Security) {
            st = is_seat ? (((seed & 1u) != 0u) ? NpcState::Sit : NpcState::TalkGesture)
                         : (((seed & 1u) != 0u) ? NpcState::TalkNod : NpcState::TalkGesture);
        }
        if (tryClaimFixed(best_si, st, best_is_berth)) return true;
    }

    // 3. No free fixed spot -> Stage B open-floor gather ring/browser or work perimeter sampler.
    // Include both current positions in `room_id` AND reserved destinations of peers heading into `room_id`
    // so two NPCs walking into the same room never converge on the same open-floor coordinates.
    scratch_occupied_xyz.clear();
    for (size_t j = 0; j < soa.size(); ++j) {
        if (j == actor_idx || soa.lift_phase[j] == 2u) continue;
        if (soa.room_id[j] == room_id) {
            scratch_occupied_xyz.push_back(soa.px[j]);
            scratch_occupied_xyz.push_back(soa.py[j]);
            scratch_occupied_xyz.push_back(soa.pz[j]);
        }
        if (soa.target_room_id[j] == room_id) {
            const float dtx = soa.tx[j] - soa.px[j];
            const float dty = soa.ty[j] - soa.py[j];
            const float dtz = soa.tz[j] - soa.pz[j];
            if (soa.room_id[j] != room_id || (dtx * dtx + dty * dty + dtz * dtz) > 1.0f) {
                scratch_occupied_xyz.push_back(soa.tx[j]);
                scratch_occupied_xyz.push_back(soa.ty[j]);
                scratch_occupied_xyz.push_back(soa.tz[j]);
            }
        }
    }

    OpenFloorSpot ofs;
    bool got_stage_b = false;
    if (pkg == PackageKind::Work || pkg == PackageKind::Charging ||
        (pkg == PackageKind::PostEventRecovery && (isTechRole(role) || role == NpcRole::Security))) {
        got_stage_b = ShipNav::sampleWorkPerimeterSpot(nav, room_id, seed, scratch_occupied_xyz, ofs);
    } else {
        got_stage_b = ShipNav::sampleOpenFloorGatherSpot(nav, room_id, seed, scratch_occupied_xyz,
                                                         has_tie_pos ? tie_pos : nullptr, ofs);
    }

    if (got_stage_b) {
        out.pos[0] = ofs.pos[0]; out.pos[1] = ofs.pos[1]; out.pos[2] = ofs.pos[2];
        out.facing[0] = ofs.facing[0]; out.facing[1] = ofs.facing[1]; out.facing[2] = ofs.facing[2];
    } else {
        float wp[3] = { 0.0f, 0.0f, 0.0f };
        const float cur_p[3] = { soa.px[actor_idx], soa.py[actor_idx], soa.pz[actor_idx] };
        const bool avoid_cur = (soa.room_id[actor_idx] == room_id);
        if (ShipNav::pickWalkablePointInRoom(nav, room_id, seed, avoid_cur ? cur_p : nullptr, 4.0f, wp)) {
            out.pos[0] = wp[0]; out.pos[1] = wp[1]; out.pos[2] = wp[2];
        } else {
            float anchor[3] = { 0.0f, 0.0f, 0.0f };
            ShipNav::roomFloorAnchor(room, anchor);
            const float half_x = std::max(0.5f, 0.5f * (room.bbox_max[0] - room.bbox_min[0]) - 1.0f);
            const float half_y = std::max(0.5f, 0.5f * (room.bbox_max[1] - room.bbox_min[1]) - 1.0f);
            const float angle = static_cast<float>(seed % 360u) * 0.01745329f;
            const float rfrac = 0.25f + 0.45f * static_cast<float>((seed / 17u) % 10u) / 10.0f;
            out.pos[0] = std::max(room.bbox_min[0] + 0.8f, std::min(room.bbox_max[0] - 0.8f, anchor[0] + std::cos(angle) * half_x * rfrac));
            out.pos[1] = std::max(room.bbox_min[1] + 0.8f, std::min(room.bbox_max[1] - 0.8f, anchor[1] + std::sin(angle) * half_y * rfrac));
            out.pos[2] = anchor[2];
        }
        out.facing[0] = std::cos(static_cast<float>(seed % 360u) * 0.01745329f);
        out.facing[1] = std::sin(static_cast<float>(seed % 360u) * 0.01745329f);
        out.facing[2] = 0.0f;
    }

    if (snap_ship != 0u) {
        ShipNav::snapToShipFloor(snap_ship, out.pos, room.gravity_up, 2.5f, 8.0f);
    }
    out.spot_idx = UINT32_MAX;
    out.has_berth = false;
    out.state = stateForPackageFallback(pkg, role, seed, false);
    return true;
}

void assignPathFromShipWaypoints(CrowdSoA& s, uint32_t idx, const std::vector<ShipWaypoint>& wps) {
    auto& p = s.paths[idx];
    p.clear();
    p.reserve(wps.size());
    for (const auto& w : wps) {
        p.push_back({ w.room_id, w.pos[0], w.pos[1], w.pos[2],
                      w.gravity_up[0], w.gravity_up[1], w.gravity_up[2],
                      w.edge_kind, w.transit_kind });
    }
    s.path_cursor[idx] = 0u;
}

void assignPathFromCityWaypoints(CrowdSoA& s, uint32_t idx, const std::vector<CityWaypoint>& wps) {
    auto& p = s.paths[idx];
    p.clear();
    p.reserve(wps.size());
    for (const auto& w : wps) {
        p.push_back({ 0u, w.pos[0], w.pos[1], w.pos[2],
                      w.up[0], w.up[1], w.up[2], 0u, 0u });
    }
    s.path_cursor[idx] = 0u;
}

void buildRoomOccupancyMap(const CrowdSoA& s, std::unordered_map<uint32_t, uint32_t>& out,
                           bool interior_only = false, OsmBuilding bld = 0u) {
    out.clear();
    for (size_t i = 0; i < s.size(); ++i) {
        if (interior_only) {
            if (s.city_loc[i] != static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding) ||
                s.bound_building[i] != bld) continue;
        }
        if (s.room_id[i] != 0u) {
            ++out[s.room_id[i]];
        }
    }
}

uint32_t findTieRoomOnShip(const CrowdSoA& s, const SocialGraph& social, uint32_t idx,
                           const ShipNavData& nav) {
    const SocialTies& ties = social.tiesFor(s.slot_idx[idx]);
    for (uint32_t t = 0; t < ties.count; ++t) {
        const uint32_t peer = ties.peer_slot[t];
        if (peer < s.size() && peer != idx && s.room_id[peer] != 0u &&
            ShipNav::roomAllowsAmbient(nav, s.room_id[peer])) {
            const PackageKind ppkg = static_cast<PackageKind>(s.active_package[peer]);
            if (ppkg != PackageKind::Meal && ppkg != PackageKind::Leisure &&
                ppkg != PackageKind::PostEventRecovery) {
                continue;
            }
            const uint32_t pridx = findRoomIndex(nav, s.room_id[peer]);
            if (pridx != UINT32_MAX && nav.rooms[pridx].room_class == RoomClass::Corridor) {
                continue;
            }
            return s.room_id[peer];
        }
    }
    return 0u;
}

bool roomExistsAndAllowsAmbient(const ShipNavData& nav, uint32_t room_id) {
    return room_id != 0u && findRoomIndex(nav, room_id) != UINT32_MAX &&
           ShipNav::roomAllowsAmbient(nav, room_id);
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
    subtask_timer.reserve(cap); reserved_spot.reserve(cap); reserved_spot_id.reserve(cap);
    dialogue_paused_state.reserve(cap); order_timer.reserve(cap);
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
    reserved_spot_id.resize(n, 0u);
    dialogue_paused_state.resize(n, 0xFFu);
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

float CrowdSim::phaseRate(NpcState st, float move_speed_ft_s) {
    return clipPhaseRate(st, move_speed_ft_s);
}

std::string CrowdSim::buildingLabel(const OsmBuildingInfo* b, bool is_home) {
    return buildingLabelFor(b, is_home);
}

// ---------------------------------------------------------------- Config & Setters

void CrowdSim::setPlayerView(const OsmPlayerView& view) {
    m_player = view;
    m_hasPlayer = true;
}

void CrowdSim::setPropCache(const PropCache* cache) {
    m_propCache = cache;
    for (auto& kv : m_ships) {
        CrowdSoA& s = kv.second.soa;
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            updateActorProp(m_propCache, s, i);
        }
    }
    if (m_world.initialized) {
        CrowdSoA& s = m_world.soa;
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            updateActorProp(m_propCache, s, i);
        }
    }
}

void CrowdSim::setShipClock(OsmShip ship, const LocalClock& clock) {
    ShipBatch& batch = m_ships[ship];
    batch.ship = ship;
    batch.clock = clock;
    batch.has_clock = true;
}

void CrowdSim::setCityClock(const LocalClock& clock) {
    m_world.clock = clock;
    m_world.has_clock = true;
}

void CrowdSim::setDialogueActiveActor(uint32_t actor_id) {
    m_dialogueActiveActor = actor_id;
}

// ---------------------------------------------------------------- Ship Population & Reconciliation

void CrowdSim::populateShipActors(ShipBatch& batch,
                                  const std::vector<OsmRosterEntry>& roster,
                                  const IdentityStore& ids,
                                  uint32_t target_count,
                                  bool nav_rebuilt,
                                  bool allow_trim_in_view,
                                  bool ready_rooms_only) {
    CrowdSoA& s = batch.soa;
    const uint32_t old_count = static_cast<uint32_t>(s.size());

    if (batch.nav.rooms.empty() || (target_count == 0u && (allow_trim_in_view || old_count == 0u))) {
        batch.spot_reservations.clear();
        s.clear();
        batch.routines.clear();
        batch.traits.clear();
        batch.social.clear();
        batch.clusters.clear();
        return;
    }

    // Never trim actors currently in view during a late nav rebuild.
    if (target_count < old_count && !allow_trim_in_view &&
        m_hasPlayer && m_player.parent_kind == OSM_FRAME_SHIP && m_player.parent_handle == batch.ship) {
        const uint32_t player_room = ShipNav::findContainingRoom(batch.nav, m_player.pos, 2.0f);
        uint32_t keep_end = target_count;
        for (uint32_t i = target_count; i < old_count; ++i) {
            const float d = vecDist3(s.px[i], s.py[i], s.pz[i], m_player.pos[0], m_player.pos[1], m_player.pos[2]);
            if (d < kNearShipFt || (player_room != 0u && s.room_id[i] == player_room)) {
                keep_end = i + 1u;
            }
        }
        target_count = std::max(target_count, keep_end);
    }

    if (target_count == 0u) {
        batch.spot_reservations.clear();
        s.clear();
        batch.routines.clear();
        batch.traits.clear();
        batch.social.clear();
        batch.clusters.clear();
        return;
    }

    // Release exclusive reservations for any trimmed tail slots [target_count..old_count).
    if (target_count < old_count) {
        for (uint32_t i = target_count; i < old_count; ++i) {
            releaseSpotReservation(batch.spot_reservations, s, i);
        }
        s.resize(target_count);
        batch.routines.resize(target_count);
        batch.traits.resize(target_count);
    }

    const uint64_t entity_id = batch.nav.design_id ? batch.nav.design_id : static_cast<uint64_t>(batch.ship);
    const bool is_stn = ShipNav::isStation(batch.nav, batch.state);
    const bool has_moored = batch.nearby_moored > 0u ||
                            (batch.state.on & OSM_MOORED) != 0u ||
                            (batch.state.ship_flags & OSM_SHIP_DOCKED_IN_BAY) != 0u;

    // Collect station specialized spots (never kSpotStation / occupied / private / transporter).
    std::vector<uint32_t> citizen_spots, troop_spots, park_spots;
    for (uint32_t i = 0; i < static_cast<uint32_t>(batch.nav.spots.size()); ++i) {
        const auto& sp = batch.nav.spots[i];
        if (sp.spot_kind == kSpotStation || sp.occupied) continue;
        if (!ShipNav::roomAllowsAmbient(batch.nav, sp.room_id)) continue;
        if (ShipNav::isCitizenPostKind(sp.spot_kind)) citizen_spots.push_back(i);
        else if (ShipNav::isTroopPostKind(sp.spot_kind)) troop_spots.push_back(i);
        else if (ShipNav::isParkingSpotKind(sp.spot_kind)) park_spots.push_back(i);
    }

    // Deterministic index-stable role + dedicated-spot table up to target_count.
    std::vector<NpcRole> roles(target_count, is_stn ? NpcRole::Passenger : NpcRole::Crew);
    std::vector<uint32_t> dedicated_spots(target_count, UINT32_MAX);
    if (is_stn) {
        uint32_t cursor = 0;
        for (uint32_t i = 0; i < citizen_spots.size() && cursor < target_count; ++i, ++cursor) {
            roles[cursor] = NpcRole::Shopkeeper;
            dedicated_spots[cursor] = citizen_spots[i];
        }
        for (uint32_t i = 0; i < troop_spots.size() && cursor < target_count; ++i, ++cursor) {
            roles[cursor] = NpcRole::Security;
            dedicated_spots[cursor] = troop_spots[i];
        }
        for (uint32_t i = 0; i < park_spots.size() && cursor < target_count; ++i, ++cursor) {
            roles[cursor] = NpcRole::HangarTech;
            dedicated_spots[cursor] = park_spots[i];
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
        if (target_count >= 5u && cursor < target_count) {
            roles[cursor++] = NpcRole::ServiceDroid;
        }
        for (; cursor < target_count; ++cursor) {
            roles[cursor] = (cursor % 5u == 0u) ? NpcRole::MooredVisitor :
                            (cursor % 5u == 1u) ? NpcRole::HangarTech :
                            (cursor % 5u == 2u) ? NpcRole::Shopkeeper : NpcRole::Passenger;
        }
    } else {
        for (uint32_t i = 0; i < target_count; ++i) {
            if (i == 0u) {
                roles[i] = NpcRole::Officer;
            } else if (i == 1u) {
                roles[i] = NpcRole::Engineer;
            } else if (i == 2u) {
                roles[i] = NpcRole::Crew;
            } else if (i == 3u) {
                roles[i] = NpcRole::Passenger;
            } else if (i == 4u) {
                roles[i] = NpcRole::ServiceDroid;
            } else {
                static constexpr NpcRole kShipCycle[5] = {
                    NpcRole::Security, NpcRole::Officer, NpcRole::Engineer,
                    NpcRole::Crew, NpcRole::Passenger
                };
                roles[i] = kShipCycle[(i - 5u) % 5u];
            }
        }
    }

    // Track berth-watch claims and per-role ordinals across surviving slots so newly appended slots
    // stratify watches evenly and respect hot-bunking claims already held by surviving crew.
    std::unordered_map<uint64_t, uint32_t> berth_watch_claims;
    uint32_t role_ordinals[16] = {};
    const uint32_t surviving = std::min(old_count, target_count);
    bool any_anchor_rebound = false;

    // Rebuild spot_reservations for surviving actors validating spot_id (prevents vector-index drift
    // aliasing kSpotStation or another spot after nav.spots changes across nav_revision).
    batch.spot_reservations.clear();
    for (uint32_t i = 0; i < surviving; ++i) {
        if (nav_rebuilt) {
            // Keep surviving people in place: re-resolve their room by position and clear stale paths.
            const float cur_pos[3] = { s.px[i], s.py[i], s.pz[i] };
            uint32_t rid = ShipNav::findContainingRoom(batch.nav, cur_pos, 4.0f);
            if (rid == 0u) {
                float best_d2 = 1.0e30f;
                for (const auto& r : batch.nav.rooms) {
                    if (r.is_lift_room) continue;
                    const float dx = r.center[0] - cur_pos[0];
                    const float dy = r.center[1] - cur_pos[1];
                    const float dz = r.center[2] - cur_pos[2];
                    const float d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 < best_d2) {
                        best_d2 = d2;
                        rid = r.room_id;
                    }
                }
            }
            if (rid == 0u && !batch.nav.rooms.empty()) rid = batch.nav.rooms[0].room_id;
            s.room_id[i] = rid;
            s.target_room_id[i] = rid;
            const uint32_t ridx = findRoomIndex(batch.nav, rid);
            if (ridx != UINT32_MAX) {
                s.ux[i] = batch.nav.rooms[ridx].gravity_up[0];
                s.uy[i] = batch.nav.rooms[ridx].gravity_up[1];
                s.uz[i] = batch.nav.rooms[ridx].gravity_up[2];
            }
            s.paths[i].clear();
            s.path_cursor[i] = 0u;
            s.tx[i] = s.px[i];
            s.ty[i] = s.py[i];
            s.tz[i] = s.pz[i];
            s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
            if (isMovingState(static_cast<NpcState>(s.state[i]))) {
                s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                s.clip_a[i] = OSM_CLIP_IDLE;
            }
        }
        const uint8_t r_u8 = s.role[i];
        const uint32_t ord = (r_u8 < 16u) ? role_ordinals[r_u8]++ : 0u;
        // Re-bind anchor in place ONLY if an anchored room or anchored spot disappeared on nav revision update.
        bool anchor_invalid = (i >= batch.routines.size());
        if (!anchor_invalid) {
            const RoutineProfile& rp = batch.routines[i];
            if ((rp.home_room_id != 0u && !roomExistsAndAllowsAmbient(batch.nav, rp.home_room_id)) ||
                (rp.work_room_id != 0u && !roomExistsAndAllowsAmbient(batch.nav, rp.work_room_id)) ||
                (rp.meal_room_id != 0u && !roomExistsAndAllowsAmbient(batch.nav, rp.meal_room_id)) ||
                (rp.leisure_room_id != 0u && !roomExistsAndAllowsAmbient(batch.nav, rp.leisure_room_id)) ||
                (rp.home_spot_idx != UINT32_MAX &&
                 (rp.home_spot_idx >= batch.nav.spots.size() ||
                  batch.nav.spots[rp.home_spot_idx].spot_kind != kSpotBerth ||
                  batch.nav.spots[rp.home_spot_idx].room_id != rp.home_room_id)) ||
                (rp.work_spot_idx != UINT32_MAX &&
                 (rp.work_spot_idx >= batch.nav.spots.size() ||
                  batch.nav.spots[rp.work_spot_idx].spot_kind == kSpotStation ||
                  batch.nav.spots[rp.work_spot_idx].room_id != rp.work_room_id))) {
                anchor_invalid = true;
            }
        }
        if (anchor_invalid) {
            if (batch.routines.size() <= i) batch.routines.resize(i + 1u);
            batch.routines[i] = RoutinePlanner::assignShipProfile(
                entity_id, i, static_cast<NpcRole>(r_u8), ord, batch.nav, berth_watch_claims);
            any_anchor_rebound = true;
        } else {
            const RoutineProfile& rp = batch.routines[i];
            if (rp.home_spot_idx != UINT32_MAX && rp.home_spot_idx < batch.nav.spots.size() &&
                batch.nav.spots[rp.home_spot_idx].spot_kind == kSpotBerth) {
                const uint64_t claim_key = (static_cast<uint64_t>(rp.home_spot_idx) << 8) | rp.watch_idx;
                berth_watch_claims[claim_key] = i;
            }
        }
        const uint32_t old_sp = s.reserved_spot[i];
        const uint32_t old_sp_id = s.reserved_spot_id[i];
        s.reserved_spot[i] = UINT32_MAX;
        s.reserved_spot_id[i] = 0u;
        s.spot_idx[i] = UINT32_MAX;
        if (old_sp != UINT32_MAX) {
            bool rebound = false;
            if (old_sp < batch.nav.spots.size()) {
                const ShipSpotNode& sp = batch.nav.spots[old_sp];
                if (sp.spot_kind != kSpotStation && !sp.occupied &&
                    (old_sp_id == 0u || sp.spot_id == old_sp_id)) {
                    rebound = tryReserveSpot(batch.spot_reservations, s, i, old_sp, sp.spot_id);
                }
            }
            if (!rebound && old_sp_id != 0u) {
                for (uint32_t si = 0; si < static_cast<uint32_t>(batch.nav.spots.size()); ++si) {
                    const ShipSpotNode& sp = batch.nav.spots[si];
                    if (sp.spot_id == old_sp_id && sp.spot_kind != kSpotStation && !sp.occupied) {
                        rebound = tryReserveSpot(batch.spot_reservations, s, i, si, sp.spot_id);
                        break;
                    }
                }
            }
            if (!rebound) {
                const NpcState cur_st = static_cast<NpcState>(s.state[i]);
                if (cur_st == NpcState::Sit || cur_st == NpcState::Eat || cur_st == NpcState::Sleep) {
                    s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                    s.duty_state[i] = static_cast<uint8_t>(NpcState::Idle);
                    s.clip_a[i] = OSM_CLIP_IDLE;
                }
            }
        }
    }

    // Append ONLY newly added slots [old_count..target_count) in two passes:
    // Pass 1 assigns deterministic roles, identities, and RoutineProfiles, then rebuilds
    // SocialGraph so Pass 2 instant off-screen catch-up already honors social meetup bias.
    if (target_count > old_count) {
        s.resize(target_count);
        batch.routines.resize(target_count);
        batch.traits.resize(target_count, static_cast<uint8_t>(Trait::Stoic));

        for (uint32_t i = old_count; i < target_count; ++i) {
            const NpcRole role = roles[i];
            const uint8_t r_u8 = static_cast<uint8_t>(role);
            const uint32_t ord = (r_u8 < 16u) ? role_ordinals[r_u8]++ : 0u;
            const char* rname = (i < roster.size() && roster[i].occ_name[0]) ? roster[i].occ_name : nullptr;
            const uint32_t pref_outfit = prefOutfitForShipRole(role);

            const NpcIdentity id = ids.generate(entity_id, i, rname,
                                                batch.state.dominant_species, pref_outfit);
            s.actor_id[i] = makeShipActorId(batch.ship, i);
            s.slot_idx[i] = i;
            s.frame_kind[i] = OSM_FRAME_SHIP;
            s.frame_handle[i] = batch.ship;
            s.outfit[i] = pref_outfit;
            s.base_outfit[i] = pref_outfit;
            s.tint_rgba[i] = id.accent_primary_rgba;
            s.scale[i] = (role == NpcRole::ServiceDroid) ? 0.72f : id.scale;
            s.role[i] = r_u8;
            s.is_droid[i] = (role == NpcRole::ServiceDroid) ? 1u : 0u;
            s.base_speed[i] = (role == NpcRole::ServiceDroid) ? 3.8f : id.walk_speed;
            s.stride_phase[i] = id.stride_phase;
            s.phase_a[i] = id.stride_phase;
            s.tick_accum[i] = static_cast<float>(i % 5u) * 0.01f;
            s.flags[i] = static_cast<uint32_t>(OSM_ACTOR_INTERACTABLE) |
                         (m_shadowsEnabled ? static_cast<uint32_t>(OSM_ACTOR_CAST_SHADOW) : 0u);
            batch.traits[i] = static_cast<uint8_t>(id.trait);

            RoutineProfile prof = RoutinePlanner::assignShipProfile(
                entity_id, i, role, ord, batch.nav, berth_watch_claims);
            if (dedicated_spots[i] != UINT32_MAX && dedicated_spots[i] < batch.nav.spots.size()) {
                prof.work_spot_idx = dedicated_spots[i];
                prof.work_room_id = batch.nav.spots[dedicated_spots[i]].room_id;
            }
            batch.routines[i] = prof;
        }

        // Build deterministic symmetric SocialGraph before placing new slots.
        std::vector<SocialMemberSeed> members;
        members.reserve(target_count);
        for (uint32_t i = 0; i < target_count; ++i) {
            SocialMemberSeed ms;
            ms.slot_idx = s.slot_idx[i];
            if (i < batch.routines.size()) {
                ms.watch_idx = batch.routines[i].watch_idx;
                ms.shift = batch.routines[i].shift;
                ms.home_anchor = batch.routines[i].home_room_id;
                ms.work_anchor = batch.routines[i].work_room_id;
            }
            ms.is_droid = (s.is_droid[i] != 0u);
            members.push_back(ms);
        }
        batch.social.build(entity_id, members);

        buildRoomOccupancyMap(s, m_scratchRoomOcc);

        for (uint32_t i = old_count; i < target_count; ++i) {
            const NpcRole role = static_cast<NpcRole>(s.role[i]);
            const Trait tr = static_cast<Trait>(batch.traits[i]);
            const RoutineProfile& prof = batch.routines[i];

            RoutineInputs rin;
            rin.clock = batch.clock;
            rin.emergency_active = false;
            rin.dialogue_open = (m_dialogueActiveActor != 0u && s.actor_id[i] == m_dialogueActiveActor);
            rin.ship_order = ShipOrder::CarryOn;
            rin.post_event_active = (batch.post_event_timer > 0.0f);
            rin.post_event_note = batch.post_event_note.empty() ? nullptr : batch.post_event_note.c_str();
            rin.role = role;
            rin.is_city = false;

            const RoutineEval eval = RoutinePlanner::evaluate(prof, rin);
            s.active_package[i] = static_cast<uint8_t>(eval.package);

            uint32_t tie_room = 0u;
            if (eval.package == PackageKind::Meal || eval.package == PackageKind::Leisure ||
                eval.package == PackageKind::PostEventRecovery) {
                tie_room = findTieRoomOnShip(s, batch.social, i, batch.nav);
            }
            uint32_t target_room = eval.target_room_id;
            auto roomReadyOk = [&](uint32_t rid) -> bool {
                return roomExistsAndAllowsAmbient(batch.nav, rid) &&
                       (!ready_rooms_only || ShipNav::isRoomGridReady(batch.nav, rid));
            };
            if (!roomReadyOk(target_room) || tie_room != 0u) {
                const uint32_t best_r = ShipNav::pickBestRoomForGoal(
                    batch.nav, eval.space_goal, i * 37u + 13u, &m_scratchRoomOcc, tie_room, 0u);
                if (roomReadyOk(best_r)) {
                    target_room = best_r;
                }
            }
            if (!roomReadyOk(target_room)) {
                if (ready_rooms_only) {
                    std::vector<uint32_t> ready_rooms;
                    for (const auto& r : batch.nav.rooms) {
                        if (roomReadyOk(r.room_id)) ready_rooms.push_back(r.room_id);
                    }
                    if (!ready_rooms.empty()) {
                        target_room = ready_rooms[i % ready_rooms.size()];
                    }
                }
                if (!roomReadyOk(target_room)) {
                    target_room = pickNonPrivateRoom(batch.nav, i);
                }
            }

            SelectedRoomSpot chosen;
            const uint32_t seed = i * 53u + 17u;
            bool placed_in_commute = false;

            // Instant catch-up: if within the 8-minute commute window between two rooms, spawn partway along path.
            if (batch.has_clock && eval.in_commute_window &&
                roomReadyOk(eval.prev_room_id) &&
                target_room != 0u && eval.prev_room_id != target_room) {
                const float frac = RoutinePlanner::commuteWindowFraction(prof, batch.clock.hour_24, false);
                if (frac >= 0.0f && frac <= 1.0f &&
                    selectSpotInNavRoom(batch.nav, batch.ship, batch.spot_reservations, s, &batch.social,
                                        i, target_room, eval.package, &prof, seed, UINT32_MAX,
                                        m_scratchOccupiedXyz, chosen)) {
                    const uint32_t prev_ridx = findRoomIndex(batch.nav, eval.prev_room_id);
                    float prev_pos[3] = { 0.0f, 0.0f, 0.0f };
                    if (prev_ridx != UINT32_MAX) {
                        ShipNav::roomFloorAnchor(batch.nav.rooms[prev_ridx], prev_pos);
                        ShipNav::snapToShipFloor(batch.ship, prev_pos, batch.nav.rooms[prev_ridx].gravity_up, 2.5f, 8.0f);
                    }
                    std::vector<ShipWaypoint> wps;
                    if (ShipNav::findPath(batch.nav, eval.prev_room_id, prev_pos, target_room, chosen.pos, wps, true) &&
                        wps.size() >= 2u) {
                        float total_len = 0.0f;
                        for (size_t k = 1; k < wps.size(); ++k) {
                            if (wps[k].transit_kind == 2u) continue;
                            total_len += vecDist3(wps[k - 1].pos[0], wps[k - 1].pos[1], wps[k - 1].pos[2],
                                                  wps[k].pos[0], wps[k].pos[1], wps[k].pos[2]);
                        }
                        const float want_d = std::max(0.1f, std::min(0.85f, frac)) * total_len;
                        float acc = 0.0f;
                        size_t cur_wp = 1u;
                        float sx = wps[0].pos[0], sy = wps[0].pos[1], sz = wps[0].pos[2];
                        uint32_t cur_room = wps[0].room_id;
                        for (size_t k = 1; k < wps.size(); ++k) {
                            if (wps[k].transit_kind == 2u) continue;
                            const float seg = vecDist3(wps[k - 1].pos[0], wps[k - 1].pos[1], wps[k - 1].pos[2],
                                                       wps[k].pos[0], wps[k].pos[1], wps[k].pos[2]);
                            if (acc + seg >= want_d && seg > 1.0e-4f) {
                                const float t = (want_d - acc) / seg;
                                sx = wps[k - 1].pos[0] + (wps[k].pos[0] - wps[k - 1].pos[0]) * t;
                                sy = wps[k - 1].pos[1] + (wps[k].pos[1] - wps[k - 1].pos[1]) * t;
                                sz = wps[k - 1].pos[2] + (wps[k].pos[2] - wps[k - 1].pos[2]) * t;
                                cur_room = wps[k - 1].room_id;
                                cur_wp = k;
                                break;
                            }
                            acc += seg;
                        }
                        const uint32_t cridx = findRoomIndex(batch.nav, cur_room);
                        float sup[3] = { 0.0f, 0.0f, 1.0f };
                        if (cridx != UINT32_MAX) {
                            sup[0] = batch.nav.rooms[cridx].gravity_up[0];
                            sup[1] = batch.nav.rooms[cridx].gravity_up[1];
                            sup[2] = batch.nav.rooms[cridx].gravity_up[2];
                            s.in_zero_g[i] = (batch.nav.rooms[cridx].gravity_type == static_cast<uint32_t>(GravityType::Zero)) ? 1u : 0u;
                        }
                        float spos[3] = { sx, sy, sz };
                        ShipNav::snapToShipFloor(batch.ship, spos, sup, 2.5f, 8.0f);
                        if (chosen.spot_idx != UINT32_MAX && chosen.spot_idx < batch.nav.spots.size()) {
                            tryReserveSpot(batch.spot_reservations, s, i, chosen.spot_idx,
                                           batch.nav.spots[chosen.spot_idx].spot_id);
                        }
                        s.room_id[i] = cur_room;
                        s.target_room_id[i] = target_room;
                        s.home_room_id[i] = (prof.home_room_id != 0u) ? prof.home_room_id : target_room;
                        s.px[i] = spos[0]; s.py[i] = spos[1]; s.pz[i] = spos[2];
                        s.tx[i] = chosen.pos[0]; s.ty[i] = chosen.pos[1]; s.tz[i] = chosen.pos[2];
                        s.home_x[i] = spos[0]; s.home_y[i] = spos[1]; s.home_z[i] = spos[2];
                        s.last_prog_x[i] = spos[0]; s.last_prog_y[i] = spos[1]; s.last_prog_z[i] = spos[2];
                        s.ux[i] = sup[0]; s.uy[i] = sup[1]; s.uz[i] = sup[2];
                        s.fx[i] = chosen.facing[0]; s.fy[i] = chosen.facing[1]; s.fz[i] = chosen.facing[2];
                        s.arrival_state[i] = static_cast<uint8_t>(chosen.state);
                        s.arrival_fx[i] = chosen.facing[0]; s.arrival_fy[i] = chosen.facing[1]; s.arrival_fz[i] = chosen.facing[2];
                        s.arrival_dwell[i] = nextSubtaskDuration(role, tr, seed);
                        assignPathFromShipWaypoints(s, i, wps);
                        s.path_cursor[i] = static_cast<uint32_t>(cur_wp);
                        s.state[i] = static_cast<uint8_t>(NpcState::Walk);
                        s.duty_state[i] = static_cast<uint8_t>(chosen.state);
                        s.clip_a[i] = OSM_CLIP_WALK;
                        s.clip_b[i] = OSM_CLIP_WALK;
                        s.subtask_timer[i] = s.arrival_dwell[i];
                        s.state_timer[i] = s.arrival_dwell[i];
                        ++m_scratchRoomOcc[target_room];
                        placed_in_commute = true;
                    }
                }
            }

            if (!placed_in_commute) {
                if (!selectSpotInNavRoom(batch.nav, batch.ship, batch.spot_reservations, s, &batch.social,
                                         i, target_room, eval.package, &prof, seed, UINT32_MAX,
                                         m_scratchOccupiedXyz, chosen)) {
                    const uint32_t ridx = findRoomIndex(batch.nav, target_room);
                    if (ridx != UINT32_MAX) {
                        ShipNav::roomFloorAnchor(batch.nav.rooms[ridx], chosen.pos);
                    }
                    chosen.state = stateForPackageFallback(eval.package, role, seed, false);
                }
                if (chosen.spot_idx != UINT32_MAX && chosen.spot_idx < batch.nav.spots.size()) {
                    tryReserveSpot(batch.spot_reservations, s, i, chosen.spot_idx,
                                   batch.nav.spots[chosen.spot_idx].spot_id);
                }
                const uint32_t ridx = findRoomIndex(batch.nav, target_room);
                if (ridx != UINT32_MAX) {
                    const auto& r = batch.nav.rooms[ridx];
                    s.ux[i] = r.gravity_up[0];
                    s.uy[i] = r.gravity_up[1];
                    s.uz[i] = r.gravity_up[2];
                    s.in_zero_g[i] = (r.gravity_type == static_cast<uint32_t>(GravityType::Zero)) ? 1u : 0u;
                }
                // Stagger initial awake subtask_timer so a few crew start moving right away while
                // the majority stay settled at their posts during the first 15 s.
                const float init_subtask = isPatrolRole(role)
                    ? (6.0f + static_cast<float>((i * 5u) % 11u))
                    : (11.0f + static_cast<float>((i * 7u + 3u) % 23u));
                s.room_id[i] = target_room;
                s.target_room_id[i] = target_room;
                s.home_room_id[i] = (prof.home_room_id != 0u) ? prof.home_room_id : target_room;
                s.px[i] = chosen.pos[0]; s.py[i] = chosen.pos[1]; s.pz[i] = chosen.pos[2];
                s.tx[i] = chosen.pos[0]; s.ty[i] = chosen.pos[1]; s.tz[i] = chosen.pos[2];
                s.home_x[i] = chosen.pos[0]; s.home_y[i] = chosen.pos[1]; s.home_z[i] = chosen.pos[2];
                s.last_prog_x[i] = chosen.pos[0]; s.last_prog_y[i] = chosen.pos[1]; s.last_prog_z[i] = chosen.pos[2];
                s.fx[i] = chosen.facing[0]; s.fy[i] = chosen.facing[1]; s.fz[i] = chosen.facing[2];
                s.state[i] = static_cast<uint8_t>(chosen.state);
                s.duty_state[i] = static_cast<uint8_t>(chosen.state);
                s.clip_a[i] = clipForState(chosen.state);
                s.clip_b[i] = s.clip_a[i];
                s.arrival_state[i] = static_cast<uint8_t>(chosen.state);
                s.arrival_fx[i] = chosen.facing[0]; s.arrival_fy[i] = chosen.facing[1]; s.arrival_fz[i] = chosen.facing[2];
                s.arrival_dwell[i] = init_subtask;
                s.state_timer[i] = init_subtask;
                s.subtask_timer[i] = init_subtask;
                s.activity_timer[i] = 10.0f + static_cast<float>((i * 11u + 3u) % 13u);
                ++m_scratchRoomOcc[target_room];
            }

            updateActorProp(m_propCache, s, i);

            // Dedicated roaming roles (ServiceDroid, Security) begin patrolling immediately unless sleeping.
            if (!placed_in_commute &&
                (role == NpcRole::ServiceDroid || role == NpcRole::Security) &&
                eval.package != PackageKind::Sleep &&
                eval.package != PackageKind::Charging) {
                assignShipNextTask(batch, s, i, i * 53u + 7u);
            }
        }
        batch.cluster_refresh_timer = 4.0f;
        rebuildClusters(batch.soa, batch.clusters, OSM_FRAME_SHIP, batch.ship,
                        !ShipNav::isCloaked(batch.state), &batch.nav);
    } else if (target_count < old_count || any_anchor_rebound) {
        // Rebuild deterministic symmetric SocialGraph after trimming tail slots or rebinding anchors on nav_changed.
        std::vector<SocialMemberSeed> members;
        members.reserve(target_count);
        for (uint32_t i = 0; i < target_count; ++i) {
            SocialMemberSeed ms;
            ms.slot_idx = s.slot_idx[i];
            if (i < batch.routines.size()) {
                ms.watch_idx = batch.routines[i].watch_idx;
                ms.shift = batch.routines[i].shift;
                ms.home_anchor = batch.routines[i].home_room_id;
                ms.work_anchor = batch.routines[i].work_room_id;
            }
            ms.is_droid = (s.is_droid[i] != 0u);
            members.push_back(ms);
        }
        batch.social.build(entity_id, members);
        batch.cluster_refresh_timer = 4.0f;
        rebuildClusters(batch.soa, batch.clusters, OSM_FRAME_SHIP, batch.ship,
                        !ShipNav::isCloaked(batch.state), &batch.nav);
    }
}

void CrowdSim::assignShipEvacuationTarget(ShipBatch& batch, uint32_t idx, uint32_t avoid_room_id) {
    CrowdSoA& s = batch.soa;
    releaseSpotReservation(batch.spot_reservations, s, idx);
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
        assignPathFromShipWaypoints(s, idx, wps);
        s.state[idx] = static_cast<uint8_t>(NpcState::Run);
        s.clip_a[idx] = OSM_CLIP_RUN;
    } else {
        s.paths[idx].clear();
        s.path_cursor[idx] = 0u;
        s.state[idx] = static_cast<uint8_t>(NpcState::Cower);
        s.clip_a[idx] = OSM_CLIP_COWER;
    }
    updateActorProp(m_propCache, s, idx);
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

    auto ship_it = m_ships.find(batch.ship);
    ShipBatch* mut_batch = (ship_it != m_ships.end()) ? &ship_it->second : nullptr;
    if (mut_batch) {
        releaseSpotReservation(mut_batch->spot_reservations, s, idx);
    } else {
        s.spot_idx[idx] = UINT32_MAX;
        s.reserved_spot[idx] = UINT32_MAX;
    }

    struct Cand { uint32_t spot; int score; };
    std::vector<Cand> cands;
    cands.reserve(batch.nav.spots.size());

    for (uint32_t si = 0; si < static_cast<uint32_t>(batch.nav.spots.size()); ++si) {
        if (si == prev_spot) continue;
        const ShipSpotNode& sp = batch.nav.spots[si];
        if (sp.spot_kind == kSpotStation || sp.occupied) continue;
        if (sp.spot_kind == kSpotBerth &&
            static_cast<PackageKind>(s.active_package[idx]) != PackageKind::Sleep) continue;
        if (same_room_only && sp.room_id != cur_rid) continue;
        if (!ShipNav::roomAllowsAmbient(batch.nav, sp.room_id)) continue;
        const uint32_t sp_ridx = findRoomIndex(batch.nav, sp.room_id);
        if (sp_ridx == UINT32_MAX || batch.nav.rooms[sp_ridx].air < 0.25f) continue;
        if (vecDist3(s.px[idx], s.py[idx], s.pz[idx], sp.pos[0], sp.pos[1], sp.pos[2]) < 3.5f) continue;
        if (isSpotReservedByOther(batch.spot_reservations, si, s.actor_id[idx])) continue;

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
        const Trait tr = (idx < batch.traits.size()) ? static_cast<Trait>(batch.traits[idx]) : Trait::Stoic;
        const float dwell = dwellForSpotAndRole(&sp, role, seed + s.task_seq[idx]) * traitSubtaskScale(tr);
        const bool carry_crate = ((role == NpcRole::Worker || role == NpcRole::Engineer ||
                                   role == NpcRole::Crew || role == NpcRole::HangarTech) &&
                                  static_cast<PackageKind>(s.active_package[idx]) == PackageKind::Work &&
                                  (s.task_seq[idx] % 3u) == 0u);
        const NpcState move_st = carry_crate ? NpcState::Carry : NpcState::Walk;

        if (mut_batch) {
            tryReserveSpot(mut_batch->spot_reservations, s, idx, si, sp.spot_id);
        } else {
            s.spot_idx[idx] = si;
        }
        s.target_room_id[idx] = sp.room_id;
        s.tx[idx] = dst_pos[0]; s.ty[idx] = dst_pos[1]; s.tz[idx] = dst_pos[2];
        s.arrival_state[idx] = static_cast<uint8_t>(arr_st);
        s.arrival_fx[idx] = sp.facing[0]; s.arrival_fy[idx] = sp.facing[1]; s.arrival_fz[idx] = sp.facing[2];
        s.arrival_dwell[idx] = dwell;

        assignPathFromShipWaypoints(s, idx, wps);
        s.state[idx] = static_cast<uint8_t>(move_st);
        s.duty_state[idx] = static_cast<uint8_t>(move_st);
        s.clip_a[idx] = clipForState(move_st);
        s.state_timer[idx] = dwell;
        s.subtask_timer[idx] = dwell;
        updateActorProp(m_propCache, s, idx);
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
            const float half_x = std::max(0.5f, 0.5f * (dst.bbox_max[0] - dst.bbox_min[0]) - 1.0f);
            const float half_y = std::max(0.5f, 0.5f * (dst.bbox_max[1] - dst.bbox_min[1]) - 1.0f);
            const float sx = (s.px[idx] >= anchor[0]) ? -1.0f : 1.0f;
            const float sy = (s.py[idx] >= anchor[1]) ? -1.0f : 1.0f;
            const float frac_x = 0.55f + 0.35f * static_cast<float>(seed % 3u) * 0.5f;
            const float frac_y = 0.55f + 0.35f * static_cast<float>((seed / 3u) % 3u) * 0.5f;
            anchor[0] = std::max(dst.bbox_min[0] + 0.75f, std::min(dst.bbox_max[0] - 0.75f, dst.center[0] + sx * half_x * frac_x));
            anchor[1] = std::max(dst.bbox_min[1] + 0.75f, std::min(dst.bbox_max[1] - 0.75f, dst.center[1] + sy * half_y * frac_y));
        } else {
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
    const Trait tr = (idx < batch.traits.size()) ? static_cast<Trait>(batch.traits[idx]) : Trait::Stoic;
    const float dwell = dwellForSpotAndRole(nullptr, role, seed) * traitSubtaskScale(tr);
    const NpcState move_st = (role == NpcRole::Worker && (s.task_seq[idx] & 1u) == 0u) ? NpcState::Carry : NpcState::Walk;
    s.arrival_state[idx] = static_cast<uint8_t>(arr_st);
    s.arrival_fx[idx] = 0.0f; s.arrival_fy[idx] = 0.0f; s.arrival_fz[idx] = 0.0f;
    s.arrival_dwell[idx] = dwell;
    s.target_room_id[idx] = dst_rid;
    s.tx[idx] = anchor[0]; s.ty[idx] = anchor[1]; s.tz[idx] = anchor[2];
    const float start[3] = { s.px[idx], s.py[idx], s.pz[idx] };
    std::vector<ShipWaypoint> wps;
    if (ShipNav::findPath(batch.nav, cur_rid, start, dst_rid, anchor, wps, true)) {
        assignPathFromShipWaypoints(s, idx, wps);
        s.state[idx] = static_cast<uint8_t>(move_st);
        s.duty_state[idx] = static_cast<uint8_t>(move_st);
        s.clip_a[idx] = clipForState(move_st);
    }
    s.state_timer[idx] = dwell;
    s.subtask_timer[idx] = dwell;
    updateActorProp(m_propCache, s, idx);
}

void CrowdSim::updateShipReactivity(ShipBatch& batch) {
    CrowdSoA& s = batch.soa;
    const OsmShipState& st = batch.state;
    const bool cloaked = ShipNav::isCloaked(st);
    const bool red_alert = (st.has & OSM_HAS_ALERT) != 0u && st.alert == OSM_RED;
    const bool ftl_brace = (st.has & OSM_HAS_FTL) != 0u &&
                           (st.ftl_state == OSM_FTL_CHARGING || st.ftl_state == OSM_FTL_ENGAGED);
    const bool power_off_in_space = (st.has & OSM_HAS_ON) != 0u &&
                                    (st.fitted & OSM_POWER_PLANT) != 0u &&
                                    (st.on & OSM_POWER_PLANT) == 0u &&
                                    (st.on & OSM_LANDED) == 0u;
    const bool landed = (st.has & OSM_HAS_ON) != 0u && (st.on & OSM_LANDED) != 0u;
    const uint32_t airlock_room = landed ? findRoomByClass(batch.nav, RoomClass::Airlock) : 0u;
    const uint32_t quarters_room = m_shipNightOverride ? findRoomByClass(batch.nav, RoomClass::Quarters) : 0u;

    batch.speed_scale = cloaked ? 0.45f : (red_alert ? 1.25f : 1.0f);

    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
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

        float room_air = room ? room->air : 1.0f;
        const auto oit = batch.room_air_override.find(rid);
        if (oit != batch.room_air_override.end()) room_air = std::min(room_air, oit->second);

        // Tier 1 Emergency: Decompression (< 0.25; Preview encodes 100% air as 0.50) ->
        // unconditionally release spot reservation + vacsuit swap & evacuate for organics.
        const bool depressurized = (room_air < 0.25f);
        if (depressurized) {
            s.active_package[i] = static_cast<uint8_t>(PackageKind::Emergency);
            s.dialogue_paused_state[i] = 0xFFu;
            releaseSpotReservation(batch.spot_reservations, s, i);
            if (!s.is_droid[i]) {
                s.outfit[i] = OSM_OUTFIT_VACSUIT;
                if (s.target_room_id[i] == rid || s.paths[i].empty()) {
                    assignShipEvacuationTarget(batch, i, rid);
                }
            }
            updateActorProp(m_propCache, s, i);
            continue;
        } else if (!s.is_droid[i] && s.outfit[i] == OSM_OUTFIT_VACSUIT &&
                   s.base_outfit[i] != OSM_OUTFIT_VACSUIT) {
            s.outfit[i] = s.base_outfit[i];
        }

        // Tier 1 Emergency: Active fire in room -> cower or evacuate!
        auto fit = batch.room_fire_timer.find(rid);
        if (fit != batch.room_fire_timer.end() && fit->second > 0.0f) {
            s.active_package[i] = static_cast<uint8_t>(PackageKind::Emergency);
            s.dialogue_paused_state[i] = 0xFFu;
            releaseSpotReservation(batch.spot_reservations, s, i);
            if (i % 2u == 0u) {
                s.state[i] = static_cast<uint8_t>(NpcState::Cower);
                s.clip_a[i] = OSM_CLIP_COWER;
                s.flags[i] &= ~OSM_ACTOR_TALKING;
            } else if (s.target_room_id[i] == rid || s.paths[i].empty()) {
                assignShipEvacuationTarget(batch, i, rid);
            }
            updateActorProp(m_propCache, s, i);
            continue;
        }

        // Tier 1 Emergency: Red alert / FTL brace / combat hit / power loss in space -> Emergency + Brace!
        if (red_alert || ftl_brace || batch.combat_brace_timer > 0.0f || power_off_in_space) {
            s.active_package[i] = static_cast<uint8_t>(PackageKind::Emergency);
            s.dialogue_paused_state[i] = 0xFFu;
            releaseSpotReservation(batch.spot_reservations, s, i);
            s.state[i] = static_cast<uint8_t>(NpcState::Brace);
            s.clip_a[i] = OSM_CLIP_BRACE;
            s.flags[i] &= ~OSM_ACTOR_TALKING;
            updateActorProp(m_propCache, s, i);
            continue;
        }

        // Calm zero-G room on green alert: visually brace in zero-G without overwriting active_package to Emergency.
        if (room_zero_g) {
            if (s.active_package[i] == static_cast<uint8_t>(PackageKind::Emergency)) {
                if (i < batch.routines.size()) {
                    RoutineInputs rin;
                    rin.clock = batch.clock;
                    rin.role = static_cast<NpcRole>(s.role[i]);
                    rin.is_city = false;
                    s.active_package[i] = static_cast<uint8_t>(RoutinePlanner::evaluate(batch.routines[i], rin).package);
                } else {
                    s.active_package[i] = static_cast<uint8_t>(PackageKind::FallbackIdle);
                }
            }
            s.state[i] = static_cast<uint8_t>(NpcState::Brace);
            s.clip_a[i] = OSM_CLIP_BRACE;
            s.flags[i] &= ~OSM_ACTOR_TALKING;
            updateActorProp(m_propCache, s, i);
            continue;
        }

        // Recover cleanly from emergency back into post-event recovery or duty state.
        if (s.state[i] == static_cast<uint8_t>(NpcState::Brace) ||
            s.state[i] == static_cast<uint8_t>(NpcState::Cower) ||
            s.active_package[i] == static_cast<uint8_t>(PackageKind::Emergency)) {
            const NpcRole role = static_cast<NpcRole>(s.role[i]);
            if (batch.post_event_timer > 0.0f && i < batch.routines.size()) {
                s.active_package[i] = static_cast<uint8_t>(PackageKind::PostEventRecovery);
                const NpcState rec_st = stateForPackageFallback(
                    PackageKind::PostEventRecovery, role, i * 17u + 3u, false,
                    holdsSeatSpot(batch.nav, s.reserved_spot[i]));
                s.state[i] = static_cast<uint8_t>(rec_st);
                s.duty_state[i] = static_cast<uint8_t>(rec_st);
                s.clip_a[i] = clipForState(rec_st);
            } else {
                NpcState restored = static_cast<NpcState>(s.duty_state[i]);
                if (isMovingState(restored) &&
                    (s.paths[i].empty() || s.path_cursor[i] >= s.paths[i].size())) {
                    restored = NpcState::Idle;
                }
                if ((restored == NpcState::Sit || restored == NpcState::Eat) &&
                    !holdsSeatSpot(batch.nav, s.reserved_spot[i])) {
                    restored = NpcState::Idle;
                }
                if (restored == NpcState::Sleep) {
                    const bool holds_berth = (s.reserved_spot[i] != UINT32_MAX &&
                                              s.reserved_spot[i] < batch.nav.spots.size() &&
                                              batch.nav.spots[s.reserved_spot[i]].spot_kind == kSpotBerth);
                    if (!holds_berth) {
                        restored = holdsSeatSpot(batch.nav, s.reserved_spot[i]) ? NpcState::Sit : NpcState::Idle;
                    }
                }
                s.state[i] = static_cast<uint8_t>(restored);
                s.clip_a[i] = clipForState(restored);
                if (i < batch.routines.size()) {
                    RoutineInputs rin;
                    rin.clock = batch.clock;
                    rin.role = role;
                    rin.is_city = false;
                    s.active_package[i] = static_cast<uint8_t>(RoutinePlanner::evaluate(batch.routines[i], rin).package);
                } else {
                    s.active_package[i] = static_cast<uint8_t>(PackageKind::FallbackIdle);
                }
            }
            updateActorProp(m_propCache, s, i);
            // Re-issue patrol tasks or re-claim released berths after emergency recovery so nobody stays frozen.
            const PackageKind rec_pkg = static_cast<PackageKind>(s.active_package[i]);
            if (rec_pkg == PackageKind::Sleep && s.state[i] != static_cast<uint8_t>(NpcState::Sleep) &&
                i < batch.routines.size()) {
                const uint32_t hsp = batch.routines[i].home_spot_idx;
                if (hsp != UINT32_MAX && hsp < batch.nav.spots.size() &&
                    batch.nav.spots[hsp].spot_kind == kSpotBerth &&
                    !batch.nav.spots[hsp].occupied &&
                    batch.nav.spots[hsp].room_id == s.room_id[i] &&
                    !isSpotReservedByOther(batch.spot_reservations, hsp, s.actor_id[i]) &&
                    vecDist3(s.px[i], s.py[i], s.pz[i],
                             batch.nav.spots[hsp].pos[0], batch.nav.spots[hsp].pos[1], batch.nav.spots[hsp].pos[2]) <= 2.5f) {
                    if (tryReserveSpot(batch.spot_reservations, s, i, hsp, batch.nav.spots[hsp].spot_id)) {
                        s.state[i] = static_cast<uint8_t>(NpcState::Sleep);
                        s.duty_state[i] = static_cast<uint8_t>(NpcState::Sleep);
                        s.clip_a[i] = OSM_CLIP_SLEEP;
                    }
                } else {
                    s.subtask_timer[i] = std::min(s.subtask_timer[i], 14.0f + static_cast<float>((i * 5u + 3u) % 13u));
                }
            }
            if (isPatrolRole(role) && !isMovingState(static_cast<NpcState>(s.state[i])) &&
                rec_pkg != PackageKind::Sleep && rec_pkg != PackageKind::Charging) {
                assignShipNextTask(batch, s, i, s.slot_idx[i] * 53u + s.task_seq[i] * 17u + 11u);
            }
        }

        // Tier 2 DirectInteraction: ShipOrder ClearRoom / StandAtEase.
        if (s.ship_order[i] == static_cast<uint32_t>(ShipOrder::ClearRoom) &&
            s.order_room_id[i] == rid) {
            s.active_package[i] = static_cast<uint8_t>(PackageKind::DirectInteraction);
            if (s.target_room_id[i] == rid || s.paths[i].empty()) {
                assignShipEvacuationTarget(batch, i, rid);
            }
            continue;
        }
        if (s.ship_order[i] == static_cast<uint32_t>(ShipOrder::StandAtEase)) {
            s.active_package[i] = static_cast<uint8_t>(PackageKind::DirectInteraction);
            s.state[i] = static_cast<uint8_t>(NpcState::Idle);
            s.clip_a[i] = OSM_CLIP_IDLE;
            updateActorProp(m_propCache, s, i);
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

        // Legacy night override: respect berth-less sleep -> seat-gated Sit or calm Idle.
        if (m_shipNightOverride && quarters_room != 0u &&
            s.role[i] == static_cast<uint8_t>(NpcRole::Passenger) && rid == quarters_room) {
            const bool holds_berth = (s.reserved_spot[i] != UINT32_MAX &&
                                      s.reserved_spot[i] < batch.nav.spots.size() &&
                                      batch.nav.spots[s.reserved_spot[i]].spot_kind == kSpotBerth);
            const bool holds_seat = holdsSeatSpot(batch.nav, s.reserved_spot[i]);
            const NpcState nst = holds_berth ? NpcState::Sleep : (holds_seat ? NpcState::Sit : NpcState::Idle);
            s.state[i] = static_cast<uint8_t>(nst);
            s.clip_a[i] = clipForState(nst);
            updateActorProp(m_propCache, s, i);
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
                releaseSpotReservation(batch.spot_reservations, s, i);
                s.target_room_id[i] = airlock_room;
                s.tx[i] = anchor[0]; s.ty[i] = anchor[1]; s.tz[i] = anchor[2];
                const float start[3] = { s.px[i], s.py[i], s.pz[i] };
                std::vector<ShipWaypoint> wps;
                if (ShipNav::findPath(batch.nav, rid, start, airlock_room, anchor, wps, true)) {
                    assignPathFromShipWaypoints(s, i, wps);
                    s.lift_phase[i] = 0u;
                    s.lift_timer[i] = 0.0f;
                    s.lift_hold_retries[i] = 0u;
                    s.state[i] = static_cast<uint8_t>(NpcState::Walk);
                    s.clip_a[i] = OSM_CLIP_WALK;
                    updateActorProp(m_propCache, s, i);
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
                        uint32_t nearby_moored_or_docked,
                        int32_t crew_override) {
    ShipBatch& batch = m_ships[ship];
    const bool design_changed = (batch.initialized && batch.nav.design_id != nav.design_id);
    const bool nav_changed = (!batch.initialized || design_changed || batch.nav_revision != nav.revision);
    batch.ship = ship;

    // Detect Red Alert (-> Yellow) -> Green and OSM_LANDED transitions for PostEventRecovery.
    const uint32_t cur_alert = (state.has & OSM_HAS_ALERT) ? state.alert : static_cast<uint32_t>(OSM_GREEN);
    const bool cur_landed = (state.has & OSM_HAS_ON) != 0u && (state.on & OSM_LANDED) != 0u;
    if (batch.initialized && !design_changed) {
        if (cur_alert == OSM_RED) {
            batch.was_red_alert = true;
        } else if (cur_alert == OSM_GREEN && (batch.prev_alert == OSM_RED || batch.was_red_alert)) {
            batch.post_event_timer = kPostEventDurationS;
            batch.post_event_note = "red alert just stood down";
            batch.was_red_alert = false;
        } else if (cur_landed != batch.was_landed) {
            batch.post_event_timer = kPostEventDurationS;
            batch.post_event_note = cur_landed ? "ship just touched down" : "ship just lifted off";
        }
    } else {
        batch.was_red_alert = (cur_alert == OSM_RED);
    }
    batch.prev_alert = cur_alert;
    batch.was_landed = cur_landed;

    auto reconcileAirOverrides = [&](const ShipAirOverrideKey& ov_key) {
        auto& rev_table = overrideAirRevTable();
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
            if (cur_rev != saved_rev && ridx != UINT32_MAX && batch.nav.rooms[ridx].air >= 0.25f) {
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
        for (const auto& ov : batch.room_air_override) {
            const uint32_t ridx = findRoomIndex(batch.nav, ov.first);
            if (ridx != UINT32_MAX) {
                batch.nav.rooms[ridx].air = std::min(batch.nav.rooms[ridx].air, ov.second);
            }
        }
    };

    if (nav_changed) {
        const bool air_changed = (!batch.initialized || design_changed || batch.air_revision != nav.air_revision);
        batch.nav = nav;
        batch.nav_revision = nav.revision;
        batch.air_revision = nav.air_revision;
        const ShipAirOverrideKey ov_key{ this, ship };
        if (!batch.initialized || design_changed) {
            batch.room_air_override.clear();
            batch.room_fire_timer.clear();
            batch.spot_reservations.clear();
            overrideAirRevTable().erase(ov_key);
        } else if (air_changed) {
            reconcileAirOverrides(ov_key);
        } else {
            for (const auto& ov : batch.room_air_override) {
                const uint32_t ridx = findRoomIndex(batch.nav, ov.first);
                if (ridx != UINT32_MAX) {
                    batch.nav.rooms[ridx].air = std::min(batch.nav.rooms[ridx].air, ov.second);
                }
            }
        }
    } else if (batch.initialized && !design_changed && batch.air_revision != nav.air_revision) {
        // Live room condition update (air, gravity, lights) without full nav topology rebuild.
        for (const auto& src_r : nav.rooms) {
            const uint32_t ridx = findRoomIndex(batch.nav, src_r.room_id);
            if (ridx == UINT32_MAX) continue;
            ShipRoomNode& dst_r = batch.nav.rooms[ridx];
            dst_r.air = src_r.air;
            dst_r.gravity_type = src_r.gravity_type;
            dst_r.gravity_up[0] = src_r.gravity_up[0];
            dst_r.gravity_up[1] = src_r.gravity_up[1];
            dst_r.gravity_up[2] = src_r.gravity_up[2];
            dst_r.light_state = src_r.light_state;
        }
        batch.air_revision = nav.air_revision;
        reconcileAirOverrides(ShipAirOverrideKey{ this, ship });
    }
    batch.state = state;
    batch.nearby_moored = nearby_moored_or_docked;

    uint32_t target = (crew_override >= 0)
                          ? static_cast<uint32_t>(std::min<int32_t>(crew_override, 120))
                          : ShipNav::computeTargetNpcCount(
                                batch.nav, state, static_cast<uint32_t>(roster.size()), density, nearby_moored_or_docked);

    bool ready_rooms_only = false;
    if (batch.nav.budgeted_grids && target > 0u && !batch.nav.rooms.empty()) {
        uint32_t total_pub = 0u;
        uint32_t ready_pub = 0u;
        for (const auto& r : batch.nav.rooms) {
            if (r.is_private || r.is_lift_room || r.is_transporter_room) continue;
            ++total_pub;
            if (ShipNav::isRoomGridReady(batch.nav, r.room_id)) ++ready_pub;
        }
        if (total_pub > 0u && ready_pub < total_pub) {
            ready_rooms_only = true;
            if (ready_pub == 0u) {
                target = static_cast<uint32_t>(batch.soa.size());
            } else {
                const uint32_t scaled = (target * ready_pub + total_pub - 1u) / total_pub;
                target = std::min(target, std::max<uint32_t>(scaled, static_cast<uint32_t>(batch.soa.size())));
            }
        }
    }

    if (design_changed) {
        batch.soa.clear();
        batch.routines.clear();
        batch.traits.clear();
        batch.spot_reservations.clear();
        batch.social.clear();
        batch.clusters.clear();
    }

    const bool was_init = batch.initialized;
    const bool late_rebuild = was_init && !design_changed && nav_changed;
    const bool allow_trim_in_view = !late_rebuild || crew_override >= 0;
    if (!batch.initialized || design_changed || batch.soa.size() != target || nav_changed) {
        populateShipActors(batch, roster, ids, target, late_rebuild, allow_trim_in_view, ready_rooms_only);
        batch.initialized = true;
    }
    updateShipReactivity(batch);
}

void CrowdSim::removeShip(OsmShip ship) {
    overrideAirRevTable().erase(ShipAirOverrideKey{ this, ship });
    m_ships.erase(ship);
}

// ---------------------------------------------------------------- World Population & Reconciliation

void CrowdSim::populateWorldActors(WorldBatch& batch,
                                   const CityNav& city_nav,
                                   const IdentityStore& ids,
                                   uint32_t target_count) {
    CrowdSoA& s = batch.soa;
    const uint32_t old_count = static_cast<uint32_t>(s.size());
    const std::vector<NavDomainKey> old_keys = batch.domain_keys;

    // Refresh cached domain grids, bounds, and building metadata without wiping surviving actors.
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
    batch.cached_buildings = city_nav.buildings();
    batch.building_idx_by_handle.clear();
    batch.building_idx_by_handle.reserve(batch.cached_buildings.size());

    const auto& domains = batch.grids;
    for (const auto& d : domains) {
        batch.domain_keys.push_back(d.key);
        batch.domain_bounds_min_x.push_back(d.origin_x + 4.0f);
        batch.domain_bounds_max_x.push_back(d.origin_x + static_cast<float>(d.width) * d.cell_size - 4.0f);
        batch.domain_bounds_min_y.push_back(d.origin_y + 4.0f);
        batch.domain_bounds_max_y.push_back(d.origin_y + static_cast<float>(d.height) * d.cell_size - 4.0f);
        batch.domain_ref_z.push_back(d.ref_alt_msl);
    }

    for (uint32_t bi = 0; bi < static_cast<uint32_t>(batch.cached_buildings.size()); ++bi) {
        const auto& b = batch.cached_buildings[bi];
        batch.building_idx_by_handle[b.info.handle] = bi;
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

    // Demote active loaded building interior immediately if its handle vanished from cached_buildings.
    if (m_activeInteriorBuilding != 0u &&
        batch.building_idx_by_handle.find(m_activeInteriorBuilding) == batch.building_idx_by_handle.end()) {
        setActiveBuildingInterior(0u, nullptr, m_activeInteriorLastSeenS);
    }

    if (target_count == 0u || domains.empty()) {
        for (uint32_t i = 0; i < old_count; ++i) {
            releaseSpotReservation(batch.spot_reservations, s, i);
            releaseSpotReservation(m_interiorSpotReservations, s, i);
        }
        s.clear();
        batch.routines.clear();
        batch.traits.clear();
        batch.needs_path.clear();
        batch.social.clear();
        batch.clusters.clear();
        batch.repath_cursor = 0u;
        return;
    }

    // Release reservations for trimmed tail slots [target_count..old_count).
    if (target_count < old_count) {
        for (uint32_t i = target_count; i < old_count; ++i) {
            releaseSpotReservation(batch.spot_reservations, s, i);
            releaseSpotReservation(m_interiorSpotReservations, s, i);
        }
        s.resize(target_count);
        batch.routines.resize(target_count);
        batch.traits.resize(target_count);
        batch.needs_path.resize(target_count);
    }

    // Precompute ranked plazas once per domain for anchor assignment.
    std::vector<std::vector<CityPlazaCandidate>> domain_plazas(domains.size());
    for (size_t di = 0; di < domains.size(); ++di) {
        domain_plazas[di] = city_nav.rankCityPlazas(domains[di].key);
    }

    const uint64_t city_entity_id = 0xC1710000ull + static_cast<uint64_t>(batch.city.capitol_id);
    const uint32_t surviving = std::min(old_count, target_count);
    bool any_anchor_rebound = false;

    // Reconcile surviving slots in place (preserve actor_id, position, path, routine unless anchor vanished).
    for (uint32_t i = 0; i < surviving; ++i) {
        uint32_t di = s.domain_idx[i];
        bool domain_found = false;
        if (di < old_keys.size()) {
            for (uint32_t k = 0; k < static_cast<uint32_t>(batch.domain_keys.size()); ++k) {
                if (batch.domain_keys[k] == old_keys[di]) {
                    s.domain_idx[i] = k;
                    di = k;
                    domain_found = true;
                    break;
                }
            }
        }
        if (!domain_found) {
            di = i % static_cast<uint32_t>(domains.size());
            s.domain_idx[i] = di;
        }

        bool rebind_routine = (i >= batch.routines.size()) || !domain_found;
        if (!rebind_routine) {
            const RoutineProfile& rp = batch.routines[i];
            if ((rp.home_building != 0u && !findBuildingState(batch.cached_buildings, batch.building_idx_by_handle, rp.home_building)) ||
                (rp.work_building != 0u && !findBuildingState(batch.cached_buildings, batch.building_idx_by_handle, rp.work_building)) ||
                (rp.hangout_building != 0u && !findBuildingState(batch.cached_buildings, batch.building_idx_by_handle, rp.hangout_building)) ||
                (rp.home_building == 0u && !batch.cached_buildings.empty())) {
                rebind_routine = true;
            }
        }
        if (rebind_routine) {
            if (batch.routines.size() <= i) batch.routines.resize(i + 1u);
            batch.routines[i] = RoutinePlanner::assignCityProfile(
                city_entity_id, i, static_cast<NpcRole>(s.role[i]),
                domains[di].key, batch.cached_buildings, domain_plazas[di]);
            any_anchor_rebound = true;
            if (s.bound_building[i] != 0u &&
                !findBuildingState(batch.cached_buildings, batch.building_idx_by_handle, s.bound_building[i])) {
                if (s.city_loc[i] == static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding)) {
                    releaseSpotReservation(m_interiorSpotReservations, s, i);
                }
                s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::Outdoors);
                s.bound_building[i] = 0u;
                if (i < batch.needs_path.size()) batch.needs_path[i] = 1u;
            }
        }
    }

    // Initialize only newly appended slots [old_count..target_count).
    if (target_count > old_count) {
        const uint32_t skind = CityNav::classifySettlement(batch.city, batch.cached_buildings);
        const bool airless = (batch.city.has_air == 0u);
        size_t raw_sp_len = 0;
        while (raw_sp_len < sizeof(batch.city.resident_species) &&
               batch.city.resident_species[raw_sp_len] != '\0') {
            ++raw_sp_len;
        }
        const std::vector<WeightedSpecies> city_species_pool =
            parseWeightedSpecies(std::string(batch.city.resident_species, raw_sp_len));
        s.resize(target_count);
        batch.routines.resize(target_count);
        batch.traits.resize(target_count, static_cast<uint8_t>(Trait::Stoic));
        batch.needs_path.resize(target_count, 1u);

        uint32_t active_interior_count = 0u;
        if (m_activeInteriorBuilding != 0u) {
            for (uint32_t k = 0; k < old_count; ++k) {
                if (s.city_loc[k] == static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding) &&
                    s.bound_building[k] == m_activeInteriorBuilding) {
                    ++active_interior_count;
                }
            }
        }

        for (uint32_t i = old_count; i < target_count; ++i) {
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
                    (i % 12u == 0u) ? NpcRole::Security :
                    (i % 9u == 4u) ? NpcRole::Shopkeeper : NpcRole::Civilian;
                outfit = airless ? OSM_OUTFIT_VACSUIT :
                         (r == NpcRole::Worker ? OSM_OUTFIT_WORKWEAR :
                          (r == NpcRole::Security ? OSM_OUTFIT_ARMOR : OSM_OUTFIT_CIVILIAN));
            }

            const std::string picked_sp = pickWeightedSpecies(city_species_pool, city_entity_id ^ static_cast<uint64_t>(i));
            const NpcIdentity id = ids.generate(city_entity_id, i, nullptr,
                                                picked_sp.empty() ? nullptr : picked_sp.c_str(), outfit);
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
            s.ux[i] = 0.0f; s.uy[i] = 0.0f; s.uz[i] = 1.0f;
            s.flags[i] = static_cast<uint32_t>(OSM_ACTOR_INTERACTABLE) |
                         (m_shadowsEnabled ? static_cast<uint32_t>(OSM_ACTOR_CAST_SHADOW) : 0u);
            batch.traits[i] = static_cast<uint8_t>(id.trait);

            RoutineProfile prof = RoutinePlanner::assignCityProfile(
                city_entity_id, i, r, dom.key, batch.cached_buildings, domain_plazas[di]);
            batch.routines[i] = prof;

            RoutineInputs rin;
            rin.clock = batch.clock;
            rin.emergency_active = false;
            rin.dialogue_open = (m_dialogueActiveActor != 0u && s.actor_id[i] == m_dialogueActiveActor);
            rin.post_event_active = (batch.post_event_timer > 0.0f);
            rin.post_event_note = batch.post_event_note.empty() ? nullptr : batch.post_event_note.c_str();
            rin.role = r;
            rin.is_city = true;

            const RoutineEval eval = RoutinePlanner::evaluate(prof, rin);
            s.active_package[i] = static_cast<uint8_t>(eval.package);
            s.subtask_timer[i] = nextSubtaskDuration(r, id.trait, i * 41u + 13u);

            // Radiant instant catch-up when a city clock has been attached.
            if (batch.has_clock) {
                const CityBuildingState* tgt_bld = findBuildingState(
                    batch.cached_buildings, batch.building_idx_by_handle, eval.target_building);
                const CityBuildingState* prev_bld = findBuildingState(
                    batch.cached_buildings, batch.building_idx_by_handle, eval.prev_building);

                if (eval.prefer_indoors && tgt_bld) {
                    const float frac = eval.in_commute_window
                        ? RoutinePlanner::commuteWindowFraction(prof, batch.clock.hour_24, true)
                        : -1.0f;
                    if (frac >= 0.0f && frac <= 1.0f && prev_bld &&
                        eval.prev_building != eval.target_building) {
                        // Spawn partway along commute between prev_building and target_building.
                        const float t = std::max(0.1f, std::min(0.85f, frac));
                        float sx = prev_bld->entrance_xyz[0] + (tgt_bld->entrance_xyz[0] - prev_bld->entrance_xyz[0]) * t;
                        float sy = prev_bld->entrance_xyz[1] + (tgt_bld->entrance_xyz[1] - prev_bld->entrance_xyz[1]) * t;
                        float sz = prev_bld->entrance_xyz[2] + (tgt_bld->entrance_xyz[2] - prev_bld->entrance_xyz[2]) * t;
                        s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::Outdoors);
                        s.bound_building[i] = eval.target_building;
                        s.tx[i] = tgt_bld->entrance_xyz[0];
                        s.ty[i] = tgt_bld->entrance_xyz[1];
                        s.tz[i] = tgt_bld->entrance_xyz[2];
                        if (isPointInGrid(dom, sx, sy)) {
                            nudgeToWalkableGrid(dom, sx, sy, sx, sy, sz);
                            s.offgrid_commute[i] = 0u;
                            batch.needs_path[i] = 1u;
                        } else {
                            s.offgrid_commute[i] = 1u;
                            s.virtual_accum[i] = static_cast<float>(i % 10u) * 0.1f;
                            batch.needs_path[i] = 0u;
                        }
                        s.px[i] = sx; s.py[i] = sy; s.pz[i] = sz;
                        s.home_x[i] = sx; s.home_y[i] = sy; s.home_z[i] = sz;
                        s.last_prog_x[i] = sx; s.last_prog_y[i] = sy; s.last_prog_z[i] = sz;
                        s.state[i] = static_cast<uint8_t>(NpcState::Walk);
                        s.duty_state[i] = static_cast<uint8_t>(NpcState::Walk);
                        s.clip_a[i] = OSM_CLIP_WALK;
                        s.clip_b[i] = OSM_CLIP_WALK;
                    } else if (eval.target_building == m_activeInteriorBuilding &&
                               m_activeInteriorNav && !m_activeInteriorNav->rooms.empty() &&
                               active_interior_count < kMaxInteriorActorsPerBuilding) {
                        // Spawn directly inside the player's currently loaded building interior.
                        s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::IndoorsHidden);
                        s.bound_building[i] = eval.target_building;
                        s.px[i] = tgt_bld->entrance_xyz[0];
                        s.py[i] = tgt_bld->entrance_xyz[1];
                        s.pz[i] = tgt_bld->entrance_xyz[2];
                        s.tx[i] = s.px[i]; s.ty[i] = s.py[i]; s.tz[i] = s.pz[i];
                        batch.needs_path[i] = 0u;
                        // Promote immediately right below via common interior helper.
                        buildRoomOccupancyMap(s, m_scratchRoomOcc, true, m_activeInteriorBuilding);
                        uint32_t iroom = ShipNav::pickBestRoomForGoal(
                            *m_activeInteriorNav, eval.space_goal, i * 37u + 11u, &m_scratchRoomOcc, 0u, 0u);
                        if (!roomExistsAndAllowsAmbient(*m_activeInteriorNav, iroom)) {
                            iroom = pickNonPrivateRoom(*m_activeInteriorNav, i);
                        }
                        if (iroom == 0u && !m_activeInteriorNav->rooms.empty()) {
                            iroom = m_activeInteriorNav->rooms[0].room_id;
                        }
                        SelectedRoomSpot ispot;
                        selectSpotInNavRoom(*m_activeInteriorNav, 0u, m_interiorSpotReservations, s,
                                            &batch.social, i, iroom, eval.package, nullptr,
                                            i * 43u + 7u, UINT32_MAX, m_scratchOccupiedXyz, ispot);
                        if (ispot.spot_idx != UINT32_MAX && ispot.spot_idx < m_activeInteriorNav->spots.size()) {
                            tryReserveSpot(m_interiorSpotReservations, s, i, ispot.spot_idx,
                                           m_activeInteriorNav->spots[ispot.spot_idx].spot_id);
                        }
                        const uint32_t iridx = findRoomIndex(*m_activeInteriorNav, iroom);
                        if (iridx != UINT32_MAX) {
                            s.ux[i] = m_activeInteriorNav->rooms[iridx].gravity_up[0];
                            s.uy[i] = m_activeInteriorNav->rooms[iridx].gravity_up[1];
                            s.uz[i] = m_activeInteriorNav->rooms[iridx].gravity_up[2];
                        }
                        s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding);
                        s.room_id[i] = iroom;
                        s.target_room_id[i] = iroom;
                        s.px[i] = ispot.pos[0]; s.py[i] = ispot.pos[1]; s.pz[i] = ispot.pos[2];
                        s.tx[i] = ispot.pos[0]; s.ty[i] = ispot.pos[1]; s.tz[i] = ispot.pos[2];
                        s.fx[i] = ispot.facing[0]; s.fy[i] = ispot.facing[1]; s.fz[i] = ispot.facing[2];
                        s.last_prog_x[i] = ispot.pos[0]; s.last_prog_y[i] = ispot.pos[1]; s.last_prog_z[i] = ispot.pos[2];
                        s.state[i] = static_cast<uint8_t>(ispot.state);
                        s.duty_state[i] = static_cast<uint8_t>(ispot.state);
                        s.clip_a[i] = clipForState(ispot.state);
                        s.clip_b[i] = s.clip_a[i];
                        ++active_interior_count;
                    } else {
                        // Unloaded building -> spawn IndoorsHidden (0.2 Hz tick, omitted from world instances).
                        s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::IndoorsHidden);
                        s.bound_building[i] = eval.target_building;
                        s.px[i] = tgt_bld->entrance_xyz[0];
                        s.py[i] = tgt_bld->entrance_xyz[1];
                        s.pz[i] = tgt_bld->entrance_xyz[2];
                        s.tx[i] = s.px[i]; s.ty[i] = s.py[i]; s.tz[i] = s.pz[i];
                        s.home_x[i] = s.px[i]; s.home_y[i] = s.py[i]; s.home_z[i] = s.pz[i];
                        s.last_prog_x[i] = s.px[i]; s.last_prog_y[i] = s.py[i]; s.last_prog_z[i] = s.pz[i];
                        s.virtual_accum[i] = static_cast<float>(i % 25u) * 0.2f;
                        s.offgrid_commute[i] = 0u;
                        batch.needs_path[i] = 0u;
                        const NpcState hst = stateForPackageFallback(eval.package, r, i, false);
                        s.state[i] = static_cast<uint8_t>(hst);
                        s.duty_state[i] = static_cast<uint8_t>(hst);
                        s.clip_a[i] = clipForState(hst);
                        s.clip_b[i] = s.clip_a[i];
                    }
                } else {
                    // Outdoor package (plaza / errand / leisure / fallback).
                    float sx = 0.0f, sy = 0.0f, sz = dom.ref_alt_msl;
                    if (prof.has_plaza) {
                        const float ang = static_cast<float>((i * 137u) % 360u) * 0.01745329f;
                        const float rad = 3.5f + static_cast<float>(i % 5u) * 2.2f;
                        sx = prof.plaza_pos[0] + std::cos(ang) * rad;
                        sy = prof.plaza_pos[1] + std::sin(ang) * rad;
                        sz = prof.plaza_pos[2];
                    } else if (tgt_bld) {
                        sx = tgt_bld->entrance_xyz[0];
                        sy = tgt_bld->entrance_xyz[1];
                        sz = tgt_bld->entrance_xyz[2];
                    } else {
                        const float min_x = batch.domain_bounds_min_x[di];
                        const float max_x = batch.domain_bounds_max_x[di];
                        const float min_y = batch.domain_bounds_min_y[di];
                        const float max_y = batch.domain_bounds_max_y[di];
                        const float u = static_cast<float>((i * 73u + 17u) % 97u) / 97.0f;
                        const float v = static_cast<float>((i * 41u + 31u) % 89u) / 89.0f;
                        sx = min_x + u * std::max(1.0f, max_x - min_x);
                        sy = min_y + v * std::max(1.0f, max_y - min_y);
                    }
                    s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::Outdoors);
                    s.bound_building[i] = 0u;
                    if (isPointInGrid(dom, sx, sy)) {
                        nudgeToWalkableGrid(dom, sx, sy, sx, sy, sz);
                        s.offgrid_commute[i] = 0u;
                        batch.needs_path[i] = 0u;
                    } else {
                        s.offgrid_commute[i] = 1u;
                        s.virtual_accum[i] = static_cast<float>(i % 10u) * 0.1f;
                        batch.needs_path[i] = 0u;
                    }
                    s.px[i] = sx; s.py[i] = sy; s.pz[i] = sz;
                    s.tx[i] = sx; s.ty[i] = sy; s.tz[i] = sz;
                    s.home_x[i] = sx; s.home_y[i] = sy; s.home_z[i] = sz;
                    s.last_prog_x[i] = sx; s.last_prog_y[i] = sy; s.last_prog_z[i] = sz;
                    const NpcState ost = (eval.package == PackageKind::Leisure || eval.package == PackageKind::Meal)
                        ? ((i % 3u == 0u) ? NpcState::Idle : NpcState::Walk)
                        : NpcState::Idle;
                    s.state[i] = static_cast<uint8_t>(ost);
                    s.duty_state[i] = static_cast<uint8_t>(NpcState::Walk);
                    s.clip_a[i] = clipForState(ost);
                    s.clip_b[i] = s.clip_a[i];
                }
            } else {
                // Legacy headless callers without setCityClock: spread all actors outdoors on the grid.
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

                s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::Outdoors);
                s.bound_building[i] = 0u;
                s.offgrid_commute[i] = 0u;
                s.px[i] = sx; s.py[i] = sy; s.pz[i] = sz;
                s.tx[i] = gx; s.ty[i] = gy; s.tz[i] = gz;
                s.home_x[i] = sx; s.home_y[i] = sy; s.home_z[i] = sz;
                s.last_prog_x[i] = sx; s.last_prog_y[i] = sy; s.last_prog_z[i] = sz;
                s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                s.duty_state[i] = static_cast<uint8_t>(NpcState::Walk);
                s.clip_a[i] = OSM_CLIP_IDLE;
                s.clip_b[i] = OSM_CLIP_IDLE;
                batch.needs_path[i] = 1u;
            }

            updateActorProp(m_propCache, s, i);
        }
    }

    // Rebuild deterministic symmetric SocialGraph when slot count changes or any anchor was rebound.
    if (target_count != old_count || any_anchor_rebound) {
        std::vector<SocialMemberSeed> members;
        members.reserve(target_count);
        for (uint32_t i = 0; i < target_count; ++i) {
            SocialMemberSeed ms;
            ms.slot_idx = s.slot_idx[i];
            if (i < batch.routines.size()) {
                ms.watch_idx = batch.routines[i].watch_idx;
                ms.shift = batch.routines[i].shift;
                ms.home_anchor = batch.routines[i].home_building;
                ms.work_anchor = batch.routines[i].work_building;
            }
            ms.is_droid = (s.is_droid[i] != 0u);
            members.push_back(ms);
        }
        batch.social.build(city_entity_id, members);
        rebuildClusters(batch.soa, batch.clusters, OSM_FRAME_WORLD, 0u,
                        !CityNav::isWeatherHazard(batch.city));
    }
}

void CrowdSim::updateWorldReactivity(WorldBatch& batch, const CityNav& city_nav) {
    const bool new_hazard = CityNav::isWeatherHazard(batch.city);
    const bool hazard_changed = (batch.hazard_active != new_hazard);
    batch.hazard_active = new_hazard;
    batch.is_night = batch.has_clock ? batch.clock.is_night : CityNav::isNight(batch.city);
    batch.morale = batch.city.has_morale ? batch.city.morale_x100 : 75.0f;

    CrowdSoA& s = batch.soa;
    if (batch.hazard_active) {
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            // Actors already indoors are safely sheltered.
            if (s.city_loc[i] != static_cast<uint8_t>(CityLocationMode::Outdoors)) {
                s.sheltered[i] = 1u;
                continue;
            }
            const uint32_t di = s.domain_idx[i];
            if (hazard_changed && !s.is_droid[i]) {
                s.paths[i].clear();
                s.path_cursor[i] = 0u;
                s.doorway_timer[i] = 0.0f;
            }
            if (di >= batch.domain_keys.size()) continue;
            const float cur[3] = { s.px[i], s.py[i], s.pz[i] };
            OsmBuilding sb = 0;
            float shelter_pos[3] = {};
            if (city_nav.findNearestEnclosedShelter(batch.domain_keys[di], cur, sb, shelter_pos)) {
                s.tx[i] = shelter_pos[0];
                s.ty[i] = shelter_pos[1];
                s.tz[i] = shelter_pos[2];
                s.active_package[i] = static_cast<uint8_t>(PackageKind::Emergency);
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
                            assignPathFromCityWaypoints(s, i, wps);
                            s.state[i] = static_cast<uint8_t>(NpcState::Run);
                            s.clip_a[i] = OSM_CLIP_RUN;
                        } else {
                            s.sheltered[i] = 1u;
                            s.state[i] = static_cast<uint8_t>(NpcState::Cower);
                            s.clip_a[i] = OSM_CLIP_COWER;
                        }
                    } else {
                        s.state[i] = static_cast<uint8_t>(NpcState::Run);
                        s.clip_a[i] = OSM_CLIP_RUN;
                    }
                }
            } else {
                s.active_package[i] = static_cast<uint8_t>(PackageKind::Emergency);
                s.sheltered[i] = 1u;
                s.state[i] = static_cast<uint8_t>(NpcState::Cower);
                s.clip_a[i] = OSM_CLIP_COWER;
            }
            updateActorProp(m_propCache, s, i);
        }
    } else {
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            if (s.city_loc[i] != static_cast<uint8_t>(CityLocationMode::Outdoors)) {
                s.sheltered[i] = 0u;
                if (s.active_package[i] == static_cast<uint8_t>(PackageKind::Emergency)) {
                    if (batch.has_clock && i < batch.routines.size()) {
                        RoutineInputs rin;
                        rin.clock = batch.clock;
                        rin.role = static_cast<NpcRole>(s.role[i]);
                        rin.is_city = true;
                        s.active_package[i] = static_cast<uint8_t>(RoutinePlanner::evaluate(batch.routines[i], rin).package);
                    } else {
                        s.active_package[i] = static_cast<uint8_t>(PackageKind::FallbackIdle);
                    }
                    updateActorProp(m_propCache, s, i);
                }
                continue;
            }
            if (hazard_changed) {
                s.paths[i].clear();
                s.path_cursor[i] = 0u;
            }
            if (s.sheltered[i] ||
                s.state[i] == static_cast<uint8_t>(NpcState::Cower) ||
                s.active_package[i] == static_cast<uint8_t>(PackageKind::Emergency) ||
                (hazard_changed && s.state[i] == static_cast<uint8_t>(NpcState::Run))) {
                s.sheltered[i] = 0u;
                if (s.active_package[i] == static_cast<uint8_t>(PackageKind::Emergency)) {
                    if (batch.has_clock && i < batch.routines.size()) {
                        RoutineInputs rin;
                        rin.clock = batch.clock;
                        rin.role = static_cast<NpcRole>(s.role[i]);
                        rin.is_city = true;
                        s.active_package[i] = static_cast<uint8_t>(RoutinePlanner::evaluate(batch.routines[i], rin).package);
                    } else {
                        s.active_package[i] = static_cast<uint8_t>(PackageKind::FallbackIdle);
                    }
                }
                if (s.duty_state[i] == static_cast<uint8_t>(NpcState::Walk) && s.paths[i].empty()) {
                    s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                    s.clip_a[i] = OSM_CLIP_IDLE;
                    if (i < batch.needs_path.size()) batch.needs_path[i] = 1u;
                } else {
                    s.state[i] = s.duty_state[i];
                    s.clip_a[i] = clipForState(static_cast<NpcState>(s.state[i]));
                }
                updateActorProp(m_propCache, s, i);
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
    const bool rev_changed = (!m_world.initialized || m_world.nav_revision != city_nav.revision());
    const bool size_changed = (!m_world.initialized || m_world.soa.size() != target ||
                               m_world.domain_keys.size() != city_nav.domains().size());

    if (size_changed || rev_changed) {
        populateWorldActors(m_world, city_nav, ids, target);
        if (m_world.initialized && rev_changed) {
            const bool hazard_now = CityNav::isWeatherHazard(city_info);
            for (size_t i = 0; i < m_world.soa.size(); ++i) {
                if (m_world.soa.city_loc[i] != static_cast<uint8_t>(CityLocationMode::Outdoors)) continue;
                if (m_world.soa.offgrid_commute[i] != 0u) continue;
                m_world.soa.paths[i].clear();
                m_world.soa.path_cursor[i] = 0u;
                if (i < m_world.needs_path.size()) m_world.needs_path[i] = 1u;
                if (!hazard_now && m_world.soa.state[i] != static_cast<uint8_t>(NpcState::Cower)) {
                    m_world.soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                    m_world.soa.clip_a[i] = OSM_CLIP_IDLE;
                }
            }
        }
        m_world.nav_revision = city_nav.revision();
        m_world.initialized = true;
    }
    updateWorldReactivity(m_world, city_nav);
}

void CrowdSim::clearWorld() {
    m_interiorSpotReservations.clear();
    m_activeInteriorBuilding = 0u;
    m_activeInteriorNav.reset();
    m_activeInteriorLastSeenS = 0.0;
    m_activeInteriorStaleTimer = 0.0f;
    m_world = WorldBatch{};
}

// ---------------------------------------------------------------- Active Building Interiors

void CrowdSim::setActiveBuildingInterior(OsmBuilding building, const ShipNavData* interior_nav, double now_s) {
    auto demoteCurrent = [&]() {
        if (m_activeInteriorBuilding == 0u || !m_world.initialized) {
            m_interiorSpotReservations.clear();
            m_activeInteriorBuilding = 0u;
            m_activeInteriorNav.reset();
            m_activeInteriorStaleTimer = 0.0f;
            return;
        }
        CrowdSoA& s = m_world.soa;
        const CityBuildingState* bld = findBuildingState(
            m_world.cached_buildings, m_world.building_idx_by_handle, m_activeInteriorBuilding);
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            if (s.city_loc[i] == static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding) &&
                s.bound_building[i] == m_activeInteriorBuilding) {
                releaseSpotReservation(m_interiorSpotReservations, s, i);
                s.dialogue_paused_state[i] = 0xFFu;
                s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::IndoorsHidden);
                s.paths[i].clear();
                s.path_cursor[i] = 0u;
                s.room_id[i] = 0u;
                s.target_room_id[i] = 0u;
                s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
                s.ux[i] = 0.0f; s.uy[i] = 0.0f; s.uz[i] = 1.0f;
                if (bld) {
                    s.px[i] = bld->entrance_xyz[0];
                    s.py[i] = bld->entrance_xyz[1];
                    s.pz[i] = bld->entrance_xyz[2];
                    s.tx[i] = s.px[i]; s.ty[i] = s.py[i]; s.tz[i] = s.pz[i];
                }
            }
        }
        m_interiorSpotReservations.clear();
        m_activeInteriorBuilding = 0u;
        m_activeInteriorNav.reset();
        m_activeInteriorStaleTimer = 0.0f;
    };

    if (building == 0u || interior_nav == nullptr || interior_nav->rooms.empty()) {
        demoteCurrent();
        m_activeInteriorLastSeenS = now_s;
        return;
    }

    if (m_activeInteriorBuilding != 0u && m_activeInteriorBuilding != building) {
        demoteCurrent();
    }

    const bool same_building_rebuild = (m_activeInteriorBuilding == building && m_activeInteriorNav != nullptr);
    const bool need_copy = (m_activeInteriorNav.get() != interior_nav) &&
                           (!m_activeInteriorNav ||
                            m_activeInteriorBuilding != building ||
                            m_activeInteriorNav->design_id != interior_nav->design_id ||
                            m_activeInteriorNav->revision != interior_nav->revision ||
                            m_activeInteriorNav->rooms.size() != interior_nav->rooms.size() ||
                            m_activeInteriorNav->spots.size() != interior_nav->spots.size());
    if (need_copy) {
        m_activeInteriorNav = std::make_shared<ShipNavData>(*interior_nav);
        if (same_building_rebuild && m_world.initialized && m_activeInteriorNav) {
            // Preserve existing interior actors in place on late interior nav rebuild.
            const ShipNavData& nnav = *m_activeInteriorNav;
            CrowdSoA& s = m_world.soa;
            m_interiorSpotReservations.clear();
            for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
                if (s.city_loc[i] != static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding) ||
                    s.bound_building[i] != building) continue;
                const float cur_pos[3] = { s.px[i], s.py[i], s.pz[i] };
                uint32_t rid = ShipNav::findContainingRoom(nnav, cur_pos, 4.0f);
                if (rid == 0u && !nnav.rooms.empty()) rid = nnav.rooms[0].room_id;
                s.room_id[i] = rid;
                s.target_room_id[i] = rid;
                s.paths[i].clear();
                s.path_cursor[i] = 0u;
                s.reserved_spot[i] = UINT32_MAX;
                s.reserved_spot_id[i] = 0u;
                s.tx[i] = s.px[i]; s.ty[i] = s.py[i]; s.tz[i] = s.pz[i];
                s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
                if (isMovingState(static_cast<NpcState>(s.state[i]))) {
                    s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                    s.clip_a[i] = OSM_CLIP_IDLE;
                }
            }
        }
    }
    m_activeInteriorBuilding = building;
    m_activeInteriorLastSeenS = now_s;
    m_activeInteriorStaleTimer = 0.0f;

    if (!m_world.initialized || !m_activeInteriorNav) return;
    const ShipNavData& owned_nav = *m_activeInteriorNav;

    CrowdSoA& s = m_world.soa;
    uint32_t inside_count = 0u;
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
        if (s.city_loc[i] == static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding) &&
            s.bound_building[i] == building) {
            ++inside_count;
        }
    }
    if (inside_count >= kMaxInteriorActorsPerBuilding) return;

    buildRoomOccupancyMap(s, m_scratchRoomOcc, true, building);

    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()) && inside_count < kMaxInteriorActorsPerBuilding; ++i) {
        if (s.city_loc[i] != static_cast<uint8_t>(CityLocationMode::IndoorsHidden)) continue;
        if (s.bound_building[i] != building) continue;

        PackageKind pkg = static_cast<PackageKind>(s.active_package[i]);
        SpaceGoal goal = SpaceGoal::Gather;
        if (i < m_world.routines.size()) {
            RoutineInputs rin;
            rin.clock = m_world.clock;
            rin.role = static_cast<NpcRole>(s.role[i]);
            rin.is_city = true;
            const RoutineEval ev = RoutinePlanner::evaluate(m_world.routines[i], rin);
            pkg = ev.package;
            goal = ev.space_goal;
            s.active_package[i] = static_cast<uint8_t>(pkg);
        }

        const uint32_t seed = s.slot_idx[i] * 47u + 13u;
        uint32_t iroom = ShipNav::pickBestRoomForGoal(owned_nav, goal, seed, &m_scratchRoomOcc, 0u, 0u);
        if (!roomExistsAndAllowsAmbient(owned_nav, iroom)) {
            iroom = pickNonPrivateRoom(owned_nav, i);
        }
        if (iroom == 0u && !owned_nav.rooms.empty()) {
            iroom = owned_nav.rooms[0].room_id;
        }

        SelectedRoomSpot ispot;
        if (!selectSpotInNavRoom(owned_nav, 0u, m_interiorSpotReservations, s,
                                 &m_world.social, i, iroom, pkg, nullptr, seed, UINT32_MAX,
                                 m_scratchOccupiedXyz, ispot)) {
            const uint32_t ridx = findRoomIndex(owned_nav, iroom);
            if (ridx != UINT32_MAX) {
                ShipNav::roomFloorAnchor(owned_nav.rooms[ridx], ispot.pos);
            }
            ispot.state = stateForPackageFallback(pkg, static_cast<NpcRole>(s.role[i]), seed, false);
        }
        if (ispot.spot_idx != UINT32_MAX && ispot.spot_idx < owned_nav.spots.size()) {
            tryReserveSpot(m_interiorSpotReservations, s, i, ispot.spot_idx,
                           owned_nav.spots[ispot.spot_idx].spot_id);
        }

        const uint32_t iridx = findRoomIndex(owned_nav, iroom);
        if (iridx != UINT32_MAX) {
            s.ux[i] = owned_nav.rooms[iridx].gravity_up[0];
            s.uy[i] = owned_nav.rooms[iridx].gravity_up[1];
            s.uz[i] = owned_nav.rooms[iridx].gravity_up[2];
        } else {
            s.ux[i] = 0.0f; s.uy[i] = 0.0f; s.uz[i] = 1.0f;
        }

        s.city_loc[i] = static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding);
        s.room_id[i] = iroom;
        s.target_room_id[i] = iroom;
        s.px[i] = ispot.pos[0]; s.py[i] = ispot.pos[1]; s.pz[i] = ispot.pos[2];
        s.tx[i] = ispot.pos[0]; s.ty[i] = ispot.pos[1]; s.tz[i] = ispot.pos[2];
        s.fx[i] = ispot.facing[0]; s.fy[i] = ispot.facing[1]; s.fz[i] = ispot.facing[2];
        s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
        s.last_prog_x[i] = ispot.pos[0]; s.last_prog_y[i] = ispot.pos[1]; s.last_prog_z[i] = ispot.pos[2];
        s.paths[i].clear();
        s.path_cursor[i] = 0u;
        s.state[i] = static_cast<uint8_t>(ispot.state);
        s.duty_state[i] = static_cast<uint8_t>(ispot.state);
        s.arrival_state[i] = static_cast<uint8_t>(ispot.state);
        s.arrival_fx[i] = ispot.facing[0]; s.arrival_fy[i] = ispot.facing[1]; s.arrival_fz[i] = ispot.facing[2];
        s.clip_a[i] = clipForState(ispot.state);
        s.clip_b[i] = s.clip_a[i];
        s.lod[i] = 0u;
        const Trait tr = (i < m_world.traits.size()) ? static_cast<Trait>(m_world.traits[i]) : Trait::Stoic;
        s.subtask_timer[i] = nextSubtaskDuration(static_cast<NpcRole>(s.role[i]), tr, seed);
        updateActorProp(m_propCache, s, i);

        ++m_scratchRoomOcc[iroom];
        ++inside_count;
    }
}

void CrowdSim::spawnLiveInteriorActor(const IdentityStore& ids, bool from_door, uint32_t seed_salt) {
    LiveInteriorState& li = m_liveInterior;
    if (!li.nav || li.nav->rooms.empty() || li.soa.size() >= kMaxInteriorActorsPerBuilding) return;
    const ShipNavData& inav = *li.nav;
    const uint32_t idx = static_cast<uint32_t>(li.soa.size());
    const uint32_t slot = static_cast<uint32_t>(
        IdentityStore::hashPair(li.city_entity_id ^ (static_cast<uint64_t>(li.building) << 16), seed_salt) % 0x7FFFFFFFull);

    li.soa.resize(idx + 1u);
    li.traits.resize(idx + 1u, static_cast<uint8_t>(Trait::Stoic));
    li.stay_timer.resize(idx + 1u, 90.0f);

    CrowdSoA& s = li.soa;
    const uint32_t outfit = (li.city.has_air != 0u) ? static_cast<uint32_t>(OSM_OUTFIT_CIVILIAN)
                                                    : static_cast<uint32_t>(OSM_OUTFIT_CIVILIAN);
    size_t raw_sp_len = 0;
    while (raw_sp_len < sizeof(li.city.resident_species) &&
           li.city.resident_species[raw_sp_len] != '\0') {
        ++raw_sp_len;
    }
    const std::string picked_sp = pickWeightedSpecies(
        parseWeightedSpecies(std::string(li.city.resident_species, raw_sp_len)),
        li.city_entity_id ^ static_cast<uint64_t>(slot));
    const NpcIdentity id = ids.generate(li.city_entity_id, slot, nullptr,
                                        picked_sp.empty() ? nullptr : picked_sp.c_str(),
                                        outfit);
    s.actor_id[idx] = 0x59000000u + (++li.serial & 0x00FFFFFFu);
    s.slot_idx[idx] = slot;
    s.frame_kind[idx] = OSM_FRAME_BUILDING;
    s.frame_handle[idx] = li.building;
    s.outfit[idx] = outfit;
    s.base_outfit[idx] = outfit;
    s.tint_rgba[idx] = id.accent_primary_rgba;
    s.scale[idx] = id.scale;
    s.role[idx] = static_cast<uint8_t>(NpcRole::Civilian);
    s.is_droid[idx] = 0u;
    s.base_speed[idx] = id.walk_speed;
    s.stride_phase[idx] = id.stride_phase;
    s.phase_a[idx] = id.stride_phase;
    s.flags[idx] = static_cast<uint32_t>(OSM_ACTOR_INTERACTABLE | OSM_ACTOR_LOD_NEAR) |
                   (m_shadowsEnabled ? static_cast<uint32_t>(OSM_ACTOR_CAST_SHADOW) : 0u);
    s.city_loc[idx] = static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding);
    s.bound_building[idx] = li.building;
    s.active_package[idx] = static_cast<uint8_t>(PackageKind::Leisure);
    s.dialogue_paused_state[idx] = 0xFFu;
    s.reserved_spot[idx] = UINT32_MAX;
    s.reserved_spot_id[idx] = 0u;
    li.traits[idx] = static_cast<uint8_t>(id.trait);
    li.stay_timer[idx] = 45.0f + static_cast<float>((slot * 17u) % 105u);

    buildRoomOccupancyMap(s, m_scratchRoomOcc, true, li.building);
    const uint32_t seed = slot * 47u + 13u;
    uint32_t dest_room = ShipNav::pickBestRoomForGoal(inav, SpaceGoal::Gather, seed, &m_scratchRoomOcc, 0u, 0u);
    if (!roomExistsAndAllowsAmbient(inav, dest_room)) dest_room = pickNonPrivateRoom(inav, idx);
    if (dest_room == 0u) dest_room = inav.rooms[0].room_id;

    SelectedRoomSpot ispot;
    if (!selectSpotInNavRoom(inav, 0u, li.spot_reservations, s, nullptr, idx, dest_room,
                             PackageKind::Leisure, nullptr, seed, UINT32_MAX, m_scratchOccupiedXyz, ispot)) {
        const uint32_t ridx = findRoomIndex(inav, dest_room);
        if (ridx != UINT32_MAX) ShipNav::roomFloorAnchor(inav.rooms[ridx], ispot.pos);
        ispot.state = NpcState::Idle;
    }
    if (ispot.spot_idx != UINT32_MAX && ispot.spot_idx < inav.spots.size()) {
        tryReserveSpot(li.spot_reservations, s, idx, ispot.spot_idx, inav.spots[ispot.spot_idx].spot_id);
    }

    const uint32_t dest_ridx = findRoomIndex(inav, dest_room);
    if (dest_ridx != UINT32_MAX) {
        s.ux[idx] = inav.rooms[dest_ridx].gravity_up[0];
        s.uy[idx] = inav.rooms[dest_ridx].gravity_up[1];
        s.uz[idx] = inav.rooms[dest_ridx].gravity_up[2];
    } else {
        s.ux[idx] = 0.0f; s.uy[idx] = 0.0f; s.uz[idx] = 1.0f;
    }

    if (from_door) {
        const uint32_t exit_ridx = pickInteriorExitRoom(inav);
        const ShipRoomNode& er = (exit_ridx != UINT32_MAX) ? inav.rooms[exit_ridx] : inav.rooms[0];
        float start_pos[3] = { 0.0f, 0.0f, 0.0f };
        ShipNav::roomFloorAnchor(er, start_pos);
        s.room_id[idx] = er.room_id;
        s.target_room_id[idx] = dest_room;
        s.px[idx] = start_pos[0]; s.py[idx] = start_pos[1]; s.pz[idx] = start_pos[2];
        s.tx[idx] = ispot.pos[0]; s.ty[idx] = ispot.pos[1]; s.tz[idx] = ispot.pos[2];
        s.fx[idx] = ispot.facing[0]; s.fy[idx] = ispot.facing[1]; s.fz[idx] = ispot.facing[2];
        s.arrival_state[idx] = static_cast<uint8_t>(ispot.state);
        s.arrival_fx[idx] = ispot.facing[0]; s.arrival_fy[idx] = ispot.facing[1]; s.arrival_fz[idx] = ispot.facing[2];
        std::vector<ShipWaypoint> wps;
        if (ShipNav::findPath(inav, er.room_id, start_pos, dest_room, ispot.pos, wps, true)) {
            assignPathFromShipWaypoints(s, idx, wps);
            s.state[idx] = static_cast<uint8_t>(NpcState::Walk);
            s.clip_a[idx] = OSM_CLIP_WALK;
        } else {
            s.room_id[idx] = dest_room;
            s.px[idx] = ispot.pos[0]; s.py[idx] = ispot.pos[1]; s.pz[idx] = ispot.pos[2];
            s.state[idx] = static_cast<uint8_t>(ispot.state);
            s.clip_a[idx] = clipForState(ispot.state);
        }
    } else {
        s.room_id[idx] = dest_room;
        s.target_room_id[idx] = dest_room;
        s.px[idx] = ispot.pos[0]; s.py[idx] = ispot.pos[1]; s.pz[idx] = ispot.pos[2];
        s.tx[idx] = ispot.pos[0]; s.ty[idx] = ispot.pos[1]; s.tz[idx] = ispot.pos[2];
        s.fx[idx] = ispot.facing[0]; s.fy[idx] = ispot.facing[1]; s.fz[idx] = ispot.facing[2];
        s.state[idx] = static_cast<uint8_t>(ispot.state);
        s.duty_state[idx] = static_cast<uint8_t>(ispot.state);
        s.arrival_state[idx] = static_cast<uint8_t>(ispot.state);
        s.arrival_fx[idx] = ispot.facing[0]; s.arrival_fy[idx] = ispot.facing[1]; s.arrival_fz[idx] = ispot.facing[2];
        s.clip_a[idx] = clipForState(ispot.state);
    }
    s.clip_b[idx] = s.clip_a[idx];
    s.last_prog_x[idx] = s.px[idx]; s.last_prog_y[idx] = s.py[idx]; s.last_prog_z[idx] = s.pz[idx];
    s.subtask_timer[idx] = nextSubtaskDuration(NpcRole::Civilian, id.trait, seed);
    updateActorProp(m_propCache, s, idx);
}

void CrowdSim::removeLiveInteriorActor(uint32_t idx) {
    LiveInteriorState& li = m_liveInterior;
    CrowdSoA& s = li.soa;
    const uint32_t n = static_cast<uint32_t>(s.size());
    if (idx >= n) return;
    releaseSpotReservation(li.spot_reservations, s, idx);
    const uint32_t last = n - 1u;
    if (idx != last) {
        // Swap-erase last into idx and re-point its spot reservation.
        const uint32_t last_sp = s.reserved_spot[last];
        const uint32_t last_sp_id = s.reserved_spot_id[last];
        releaseSpotReservation(li.spot_reservations, s, last);

        s.actor_id[idx] = s.actor_id[last];
        s.slot_idx[idx] = s.slot_idx[last];
        s.frame_kind[idx] = s.frame_kind[last];
        s.frame_handle[idx] = s.frame_handle[last];
        s.domain_idx[idx] = s.domain_idx[last];
        s.room_id[idx] = s.room_id[last];
        s.target_room_id[idx] = s.target_room_id[last];
        s.archetype[idx] = s.archetype[last];
        s.outfit[idx] = s.outfit[last];
        s.base_outfit[idx] = s.base_outfit[last];
        s.tint_rgba[idx] = s.tint_rgba[last];
        s.scale[idx] = s.scale[last];
        s.role[idx] = s.role[last];
        s.is_droid[idx] = s.is_droid[last];
        s.in_zero_g[idx] = s.in_zero_g[last];
        s.evading_player[idx] = s.evading_player[last];
        s.ghost_pass[idx] = s.ghost_pass[last];
        s.sheltered[idx] = s.sheltered[last];
        s.forced_blocked[idx] = s.forced_blocked[last];
        s.lod[idx] = s.lod[last];
        s.px[idx] = s.px[last]; s.py[idx] = s.py[last]; s.pz[idx] = s.pz[last];
        s.vx[idx] = s.vx[last]; s.vy[idx] = s.vy[last]; s.vz[idx] = s.vz[last];
        s.fx[idx] = s.fx[last]; s.fy[idx] = s.fy[last]; s.fz[idx] = s.fz[last];
        s.ux[idx] = s.ux[last]; s.uy[idx] = s.uy[last]; s.uz[idx] = s.uz[last];
        s.tx[idx] = s.tx[last]; s.ty[idx] = s.ty[last]; s.tz[idx] = s.tz[last];
        s.base_speed[idx] = s.base_speed[last];
        s.stride_phase[idx] = s.stride_phase[last];
        s.last_prog_x[idx] = s.last_prog_x[last]; s.last_prog_y[idx] = s.last_prog_y[last]; s.last_prog_z[idx] = s.last_prog_z[last];
        s.state[idx] = s.state[last];
        s.duty_state[idx] = s.duty_state[last];
        s.clip_a[idx] = s.clip_a[last]; s.clip_b[idx] = s.clip_b[last];
        s.phase_a[idx] = s.phase_a[last]; s.phase_b[idx] = s.phase_b[last];
        s.blend[idx] = s.blend[last];
        s.head_yaw[idx] = s.head_yaw[last]; s.head_pitch[idx] = s.head_pitch[last];
        s.spot_idx[idx] = s.spot_idx[last];
        s.arrival_state[idx] = s.arrival_state[last];
        s.arrival_fx[idx] = s.arrival_fx[last]; s.arrival_fy[idx] = s.arrival_fy[last]; s.arrival_fz[idx] = s.arrival_fz[last];
        s.task_seq[idx] = s.task_seq[last];
        s.prop_mesh[idx] = s.prop_mesh[last];
        s.flags[idx] = s.flags[last];
        s.paths[idx] = std::move(s.paths[last]);
        s.path_cursor[idx] = s.path_cursor[last];
        s.active_package[idx] = s.active_package[last];
        s.city_loc[idx] = s.city_loc[last];
        s.bound_building[idx] = s.bound_building[last];
        s.subtask_timer[idx] = s.subtask_timer[last];
        s.dialogue_paused_state[idx] = s.dialogue_paused_state[last];
        li.traits[idx] = li.traits[last];
        li.stay_timer[idx] = li.stay_timer[last];
        if (last_sp != UINT32_MAX && li.nav && last_sp < li.nav->spots.size()) {
            tryReserveSpot(li.spot_reservations, s, idx, last_sp, last_sp_id);
        }
    }
    s.resize(last);
    li.traits.resize(last);
    li.stay_timer.resize(last);
}

void CrowdSim::syncLiveBuildingInterior(OsmBuilding building,
                                        const ShipNavData* interior_nav,
                                        const OsmCityInfo& city,
                                        uint64_t city_entity_id,
                                        const LocalClock& clock,
                                        const IdentityStore& ids,
                                        Density density,
                                        uint32_t arrivals,
                                        double now_s) {
    LiveInteriorState& li = m_liveInterior;
    if (building == 0u || interior_nav == nullptr || interior_nav->rooms.empty()) {
        li.building = 0u;
        li.nav.reset();
        li.soa.clear();
        li.traits.clear();
        li.stay_timer.clear();
        li.spot_reservations.clear();
        li.stale_timer = 0.0f;
        li.last_seen_s = now_s;
        return;
    }

    li.city = city;
    li.city_entity_id = city_entity_id;
    li.clock = clock;
    li.danger = CityNav::isWeatherHazard(city);
    li.last_seen_s = now_s;
    li.stale_timer = 0.0f;

    if (li.building != building) {
        li.building = building;
        li.nav = std::make_shared<ShipNavData>(*interior_nav);
        li.soa.clear();
        li.traits.clear();
        li.stay_timer.clear();
        li.spot_reservations.clear();

        uint32_t public_rooms = 0u;
        for (const auto& r : li.nav->rooms) {
            if (!r.is_private && !r.is_lift_room && !r.is_transporter_room) ++public_rooms;
        }
        if (public_rooms > 0u) {
            float mult = 1.0f;
            if (density == Density::Low) mult = 0.55f;
            else if (density == Density::High) mult = 1.35f;
            else if (density == Density::Crowded) mult = 1.7f;
            const uint32_t base = std::min<uint32_t>(10u, public_rooms * 2u + static_cast<uint32_t>(li.nav->spots.size()) / 2u);
            const uint32_t init_n = std::min<uint32_t>(
                kMaxInteriorActorsPerBuilding,
                std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(static_cast<float>(base) * mult))));
            for (uint32_t i = 0; i < init_n; ++i) {
                spawnLiveInteriorActor(ids, false, i + 1u);
            }
        }
    } else if (!li.nav || li.nav->revision != interior_nav->revision ||
               li.nav->rooms.size() != interior_nav->rooms.size() ||
               li.nav->spots.size() != interior_nav->spots.size()) {
        li.nav = std::make_shared<ShipNavData>(*interior_nav);
        const ShipNavData& nnav = *li.nav;
        CrowdSoA& s = li.soa;
        li.spot_reservations.clear();
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            const float cur_pos[3] = { s.px[i], s.py[i], s.pz[i] };
            uint32_t rid = ShipNav::findContainingRoom(nnav, cur_pos, 4.0f);
            if (rid == 0u && !nnav.rooms.empty()) rid = nnav.rooms[0].room_id;
            s.room_id[i] = rid;
            s.target_room_id[i] = rid;
            s.paths[i].clear();
            s.path_cursor[i] = 0u;
            s.reserved_spot[i] = UINT32_MAX;
            s.reserved_spot_id[i] = 0u;
            s.tx[i] = s.px[i]; s.ty[i] = s.py[i]; s.tz[i] = s.pz[i];
            s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
            if (isMovingState(static_cast<NpcState>(s.state[i]))) {
                s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                s.clip_a[i] = OSM_CLIP_IDLE;
            }
        }
    }

    for (uint32_t a = 0; a < arrivals && li.soa.size() < kMaxInteriorActorsPerBuilding; ++a) {
        spawnLiveInteriorActor(ids, true, li.serial + a + 100u);
    }
}

uint32_t CrowdSim::takeLiveInteriorDepartures() {
    const uint32_t d = m_liveInterior.departures;
    m_liveInterior.departures = 0u;
    return d;
}

void CrowdSim::stepLiveInterior(float clamped) {
    LiveInteriorState& li = m_liveInterior;
    if (li.building == 0u) return;
    li.stale_timer += clamped;
    if (li.stale_timer > kInteriorDemoteTimeoutS || !li.nav || li.nav->rooms.empty()) {
        li.building = 0u;
        li.nav.reset();
        li.soa.clear();
        li.traits.clear();
        li.stay_timer.clear();
        li.spot_reservations.clear();
        li.stale_timer = 0.0f;
        return;
    }

    const ShipNavData& inav = *li.nav;
    CrowdSoA& s = li.soa;
    const bool player_in_bld = m_hasPlayer &&
                               m_player.parent_kind == OSM_FRAME_BUILDING &&
                               m_player.parent_handle == li.building;
    const uint32_t exit_ridx = pickInteriorExitRoom(inav);
    const uint32_t exit_room_id = (exit_ridx != UINT32_MAX) ? inav.rooms[exit_ridx].room_id : inav.rooms[0].room_id;
    float exit_pos[3] = { 0.0f, 0.0f, 0.0f };
    ShipNav::roomFloorAnchor((exit_ridx != UINT32_MAX) ? inav.rooms[exit_ridx] : inav.rooms[0], exit_pos);

    std::vector<uint32_t> departed;
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
        const float ux = s.ux[i], uy = s.uy[i], uz = s.uz[i];
        float pd = 9999.0f;
        if (player_in_bld) {
            pd = vecDist3(s.px[i], s.py[i], s.pz[i], m_player.pos[0], m_player.pos[1], m_player.pos[2]);
            s.lod[i] = (pd < kNearShipFt) ? 0u : ((pd < kMidShipFt) ? 1u : 2u);
        } else {
            s.lod[i] = 0u;
        }
        s.flags[i] = (s.flags[i] & ~(OSM_ACTOR_LOD_NEAR | OSM_ACTOR_LOD_MID | OSM_ACTOR_LOD_FAR)) | lodFlag(s.lod[i]);

        if (m_dialogueActiveActor != 0u && s.actor_id[i] == m_dialogueActiveActor) {
            if (s.dialogue_paused_state[i] == 0xFFu) s.dialogue_paused_state[i] = s.state[i];
            s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
            if (isMovingState(static_cast<NpcState>(s.state[i]))) s.state[i] = static_cast<uint8_t>(NpcState::Idle);
            if (player_in_bld) {
                turnTowardTangent(s.fx[i], s.fy[i], s.fz[i],
                                  m_player.pos[0] - s.px[i], m_player.pos[1] - s.py[i], m_player.pos[2] - s.pz[i],
                                  ux, uy, uz, 6.0f * clamped);
            }
            const uint32_t dclip = clipForState(static_cast<NpcState>(s.state[i]));
            if (dclip != s.clip_a[i]) {
                s.clip_b[i] = s.clip_a[i]; s.phase_b[i] = s.phase_a[i];
                s.clip_a[i] = dclip; s.blend[i] = 1.0f;
            }
            updateActorProp(m_propCache, s, i);
            advanceAnimPhase(s, i, clamped);
            continue;
        } else if (s.dialogue_paused_state[i] != 0xFFu) {
            const uint8_t saved = s.dialogue_paused_state[i];
            s.dialogue_paused_state[i] = 0xFFu;
            if (isMovingState(static_cast<NpcState>(saved)) &&
                (!s.paths[i].empty() || vecDist3(s.px[i], s.py[i], s.pz[i], s.tx[i], s.ty[i], s.tz[i]) > 0.6f)) {
                s.state[i] = saved;
                s.clip_a[i] = clipForState(static_cast<NpcState>(saved));
                updateActorProp(m_propCache, s, i);
            }
        }

        li.stay_timer[i] -= clamped;
        const bool wants_exit = (!li.danger && li.stay_timer[i] <= 0.0f && s.size() > 1u);
        if (wants_exit) {
            const float d_exit = vecDist3(s.px[i], s.py[i], s.pz[i], exit_pos[0], exit_pos[1], exit_pos[2]);
            if (s.room_id[i] == exit_room_id && d_exit <= 2.5f) {
                departed.push_back(i);
                continue;
            }
            if (!isMovingState(static_cast<NpcState>(s.state[i])) || s.target_room_id[i] != exit_room_id) {
                releaseSpotReservation(li.spot_reservations, s, i);
                const float start[3] = { s.px[i], s.py[i], s.pz[i] };
                std::vector<ShipWaypoint> wps;
                if (ShipNav::findPath(inav, s.room_id[i], start, exit_room_id, exit_pos, wps, true)) {
                    assignPathFromShipWaypoints(s, i, wps);
                    s.target_room_id[i] = exit_room_id;
                    s.tx[i] = exit_pos[0]; s.ty[i] = exit_pos[1]; s.tz[i] = exit_pos[2];
                    s.state[i] = static_cast<uint8_t>(NpcState::Walk);
                    s.clip_a[i] = OSM_CLIP_WALK;
                    updateActorProp(m_propCache, s, i);
                } else {
                    departed.push_back(i);
                    continue;
                }
            }
        }

        float gx = s.tx[i], gy = s.ty[i], gz = s.tz[i];
        if (!s.paths[i].empty() && s.path_cursor[i] < s.paths[i].size()) {
            const PathNode& pn = s.paths[i][s.path_cursor[i]];
            gx = pn.x; gy = pn.y; gz = pn.z;
            if (vecDist3(s.px[i], s.py[i], s.pz[i], gx, gy, gz) < 1.5f) {
                s.room_id[i] = pn.room_id;
                s.ux[i] = pn.ux; s.uy[i] = pn.uy; s.uz[i] = pn.uz;
                ++s.path_cursor[i];
                if (s.path_cursor[i] >= s.paths[i].size()) {
                    s.paths[i].clear();
                    s.path_cursor[i] = 0u;
                } else {
                    const PathNode& np = s.paths[i][s.path_cursor[i]];
                    gx = np.x; gy = np.y; gz = np.z;
                }
            }
        }

        const NpcState ist = static_cast<NpcState>(s.state[i]);
        if (isMovingState(ist)) {
            float tdx = gx - s.px[i], tdy = gy - s.py[i], tdz = gz - s.pz[i];
            projectTangent(tdx, tdy, tdz, ux, uy, uz, tdx, tdy, tdz);
            const float d = std::sqrt(tdx * tdx + tdy * tdy + tdz * tdz);
            if (d > 0.6f) {
                const float step_len = std::min(d, s.base_speed[i] * clamped);
                float cx = s.px[i] + (tdx / d) * step_len;
                float cy = s.py[i] + (tdy / d) * step_len;
                float cz = s.pz[i] + (tdz / d) * step_len;
                const uint32_t ridx = findRoomIndex(inav, s.room_id[i]);
                if (ridx != UINT32_MAX && s.paths[i].empty()) {
                    const ShipRoomNode& r = inav.rooms[ridx];
                    cx = std::max(r.bbox_min[0] + 0.35f, std::min(r.bbox_max[0] - 0.35f, cx));
                    cy = std::max(r.bbox_min[1] + 0.35f, std::min(r.bbox_max[1] - 0.35f, cy));
                    cz = std::max(r.bbox_min[2], std::min(r.bbox_max[2], cz));
                }
                s.vx[i] = (cx - s.px[i]) / clamped;
                s.vy[i] = (cy - s.py[i]) / clamped;
                s.vz[i] = (cz - s.pz[i]) / clamped;
                s.px[i] = cx; s.py[i] = cy; s.pz[i] = cz;
                turnTowardTangent(s.fx[i], s.fy[i], s.fz[i], tdx, tdy, tdz, ux, uy, uz, 5.0f * clamped);
            } else if (!wants_exit) {
                NpcState arr = static_cast<NpcState>(s.arrival_state[i]);
                const bool holds_seat = holdsSeatSpot(inav, s.reserved_spot[i]);
                if ((arr == NpcState::Sit || arr == NpcState::Eat) && !holds_seat) arr = NpcState::Idle;
                s.state[i] = static_cast<uint8_t>(arr);
                s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
                updateActorProp(m_propCache, s, i);
            }
        } else if (!wants_exit) {
            s.subtask_timer[i] -= clamped;
            if (s.subtask_timer[i] <= 0.0f) {
                ++s.task_seq[i];
                const uint32_t seed = s.slot_idx[i] * 53u + s.task_seq[i] * 31u + 9u;
                const Trait tr = (i < li.traits.size()) ? static_cast<Trait>(li.traits[i]) : Trait::Stoic;
                s.subtask_timer[i] = nextSubtaskDuration(NpcRole::Civilian, tr, seed);
                const uint32_t prev_sp = s.reserved_spot[i];
                SelectedRoomSpot nsp;
                if (selectSpotInNavRoom(inav, 0u, li.spot_reservations, s, nullptr, i, s.room_id[i],
                                        PackageKind::Leisure, nullptr, seed, prev_sp, m_scratchOccupiedXyz, nsp)) {
                    const float start[3] = { s.px[i], s.py[i], s.pz[i] };
                    std::vector<ShipWaypoint> wps;
                    if (ShipNav::findPath(inav, s.room_id[i], start, s.room_id[i], nsp.pos, wps, true)) {
                        releaseSpotReservation(li.spot_reservations, s, i);
                        if (nsp.spot_idx != UINT32_MAX && nsp.spot_idx < inav.spots.size()) {
                            tryReserveSpot(li.spot_reservations, s, i, nsp.spot_idx, inav.spots[nsp.spot_idx].spot_id);
                        }
                        assignPathFromShipWaypoints(s, i, wps);
                        s.tx[i] = nsp.pos[0]; s.ty[i] = nsp.pos[1]; s.tz[i] = nsp.pos[2];
                        s.arrival_state[i] = static_cast<uint8_t>(nsp.state);
                        s.arrival_fx[i] = nsp.facing[0]; s.arrival_fy[i] = nsp.facing[1]; s.arrival_fz[i] = nsp.facing[2];
                        s.state[i] = static_cast<uint8_t>(NpcState::Walk);
                        updateActorProp(m_propCache, s, i);
                    }
                }
            }
        }

        if (player_in_bld && s.lod[i] == 0u && pd < 18.0f && pd > 0.5f) {
            const float dx = m_player.pos[0] - s.px[i];
            const float dy = m_player.pos[1] - s.py[i];
            const float dz = m_player.pos[2] - s.pz[i];
            const float dot_f = dx * s.fx[i] + dy * s.fy[i] + dz * s.fz[i];
            if (dot_f > 0.1f) {
                const float side_x = s.fy[i] * uz - s.fz[i] * uy;
                const float side_y = s.fz[i] * ux - s.fx[i] * uz;
                const float side_z = s.fx[i] * uy - s.fy[i] * ux;
                const float dot_r = dx * side_x + dy * side_y + dz * side_z;
                const float target = std::max(-0.65f, std::min(0.65f, std::atan2(-dot_r, dot_f)));
                s.head_yaw[i] += (target - s.head_yaw[i]) * std::min(1.0f, clamped * 8.0f);
            } else {
                s.head_yaw[i] *= 0.85f;
            }
        } else {
            s.head_yaw[i] *= 0.85f;
        }

        const uint32_t new_clip = clipForState(static_cast<NpcState>(s.state[i]));
        if (new_clip != s.clip_a[i]) {
            s.clip_b[i] = s.clip_a[i]; s.phase_b[i] = s.phase_a[i];
            s.clip_a[i] = new_clip; s.blend[i] = 1.0f;
            updateActorProp(m_propCache, s, i);
        }
        advanceAnimPhase(s, i, clamped);
    }

    for (size_t k = departed.size(); k-- > 0;) {
        removeLiveInteriorActor(departed[k]);
        ++li.departures;
    }
}

void CrowdSim::buildBuildingInstances(OsmBuilding building, std::vector<OsmActorInstance>& out) const {
    out.clear();
    if (building == 0u) return;
    if (m_liveInterior.building == building) {
        buildInstances(m_liveInterior.soa, true, out);
        return;
    }
    if (!m_world.initialized || building != m_activeInteriorBuilding) return;
    const CrowdSoA& soa = m_world.soa;
    out.reserve(kMaxInteriorActorsPerBuilding);
    for (size_t i = 0; i < soa.size() && out.size() < kMaxInteriorActorsPerBuilding; ++i) {
        if (soa.city_loc[i] != static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding)) continue;
        if (soa.bound_building[i] != building) continue;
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
        inst.flags = soa.flags[i];
    }
}

uint32_t CrowdSim::buildingActorCount(OsmBuilding building) const {
    if (building == 0u) return 0u;
    if (m_liveInterior.building == building) return static_cast<uint32_t>(m_liveInterior.soa.size());
    if (!m_world.initialized || building != m_activeInteriorBuilding) return 0u;
    const CrowdSoA& soa = m_world.soa;
    uint32_t count = 0u;
    for (size_t i = 0; i < soa.size(); ++i) {
        if (soa.city_loc[i] == static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding) &&
            soa.bound_building[i] == building) {
            ++count;
        }
    }
    return count;
}

bool CrowdSim::debugGetBuildingActorById(OsmBuilding building, uint32_t actor_id, ActorDebugState& out) const {
    if (building == 0u) return false;
    if (m_liveInterior.building == building) {
        const CrowdSoA& s = m_liveInterior.soa;
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            if (s.actor_id[i] == actor_id) {
                fillDebugState(s, i, out);
                return true;
            }
        }
        return false;
    }
    if (!m_world.initialized || building != m_activeInteriorBuilding) return false;
    const CrowdSoA& s = m_world.soa;
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
        if (s.actor_id[i] == actor_id &&
            s.city_loc[i] == static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding) &&
            s.bound_building[i] == building) {
            fillDebugState(s, i, out);
            if (i < m_world.routines.size()) out.watch_idx = m_world.routines[i].watch_idx;
            return true;
        }
    }
    return false;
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
        const uint32_t new_alert = static_cast<uint32_t>(ev.value);
        if (new_alert == OSM_RED) {
            b.was_red_alert = true;
        } else if (new_alert == OSM_GREEN && (b.prev_alert == OSM_RED || b.was_red_alert)) {
            b.post_event_timer = kPostEventDurationS;
            b.post_event_note = "red alert just stood down";
            b.was_red_alert = false;
        }
        b.prev_alert = new_alert;
        b.state.has |= OSM_HAS_ALERT;
        b.state.alert = new_alert;
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_LANDED) {
        if (!b.was_landed) {
            b.post_event_timer = kPostEventDurationS;
            b.post_event_note = "ship just touched down";
            b.was_landed = true;
        }
        b.state.has |= OSM_HAS_ON;
        b.state.on |= OSM_LANDED;
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_TOOK_OFF) {
        if (b.was_landed) {
            b.post_event_timer = kPostEventDurationS;
            b.post_event_note = "ship just lifted off";
            b.was_landed = false;
        }
        b.state.on &= ~OSM_LANDED;
        updateShipReactivity(b);
    } else if (ev.kind == OSM_EVENT_POWER_LOST) {
        b.state.has |= OSM_HAS_ON;
        b.state.fitted |= OSM_POWER_PLANT;
        b.state.on &= ~OSM_POWER_PLANT;
        updateShipReactivity(b);
    }
}

void CrowdSim::applyShipOrder(OsmShip ship, uint32_t slot_idx, ShipOrder order, uint32_t room_id) {
    auto it = m_ships.find(ship);
    if (it == m_ships.end()) return;
    ShipBatch& b = it->second;
    CrowdSoA& s = b.soa;
    const uint8_t cur_watch = currentWatchIndex(b.clock);
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
        if (s.slot_idx[i] != slot_idx) continue;
        s.ship_order[i] = static_cast<uint32_t>(order);
        s.order_room_id[i] = room_id;
        if (order == ShipOrder::ClearRoom || order == ShipOrder::StandAtEase) {
            s.order_timer[i] = kShipOrderDurationS;
            s.order_start_watch[i] = b.has_clock ? cur_watch : 0xFFu;
            s.active_package[i] = static_cast<uint8_t>(PackageKind::DirectInteraction);
            releaseSpotReservation(b.spot_reservations, s, i);
        } else {
            s.order_timer[i] = 0.0f;
            s.order_start_watch[i] = 0xFFu;
        }
        if (s.lift_phase[i] == 2u) break;
        if (order == ShipOrder::ClearRoom) {
            assignShipEvacuationTarget(b, i, room_id);
        } else if (order == ShipOrder::StandAtEase) {
            s.state[i] = static_cast<uint8_t>(NpcState::Idle);
            s.clip_a[i] = OSM_CLIP_IDLE;
            updateActorProp(m_propCache, s, i);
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
        if (!soa.city_loc.empty() && soa.city_loc[i] != static_cast<uint8_t>(CityLocationMode::Outdoors)) continue;
        if (!soa.offgrid_commute.empty() && soa.offgrid_commute[i] != 0u) continue;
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

    auto canClusterState = [](NpcState st) -> bool {
        return st == NpcState::Idle || st == NpcState::TalkGesture ||
               st == NpcState::TalkNod || st == NpcState::Sit || st == NpcState::Eat;
    };

    uint32_t next_id = 1u;
    std::vector<uint8_t> used(soa.size(), 0u);
    for (size_t i = 0; i < soa.size(); ++i) {
        if (used[i] || soa.is_droid[i] || soa.in_zero_g[i]) continue;
        if (!soa.lift_phase.empty() && soa.lift_phase[i] != 0u) continue;
        if (frame_kind == OSM_FRAME_WORLD &&
            soa.city_loc[i] != static_cast<uint8_t>(CityLocationMode::Outdoors)) continue;
        if (frame_kind == OSM_FRAME_SHIP && ship_nav && !ShipNav::roomAllowsAmbient(*ship_nav, soa.room_id[i])) continue;
        if (soa.active_package[i] == static_cast<uint8_t>(PackageKind::Sleep) ||
            soa.active_package[i] == static_cast<uint8_t>(PackageKind::Emergency)) continue;
        const NpcState st = static_cast<NpcState>(soa.state[i]);
        if (!canClusterState(st)) continue;

        SocialCluster cl;
        cl.id = next_id;
        cl.frame_kind = frame_kind;
        cl.frame_handle = frame_handle;
        cl.room_or_domain = (frame_kind == OSM_FRAME_SHIP) ? soa.room_id[i] : soa.domain_idx[i];
        cl.member_indices.push_back(static_cast<uint32_t>(i));
        for (size_t j = i + 1; j < soa.size() && cl.member_indices.size() < 3u; ++j) {
            if (used[j] || soa.is_droid[j] || soa.in_zero_g[j]) continue;
            if (!soa.lift_phase.empty() && soa.lift_phase[j] != 0u) continue;
            if (frame_kind == OSM_FRAME_WORLD &&
                soa.city_loc[j] != static_cast<uint8_t>(CityLocationMode::Outdoors)) continue;
            if (soa.active_package[j] == static_cast<uint8_t>(PackageKind::Sleep) ||
                soa.active_package[j] == static_cast<uint8_t>(PackageKind::Emergency)) continue;
            const NpcState stj = static_cast<NpcState>(soa.state[j]);
            if (!canClusterState(stj)) continue;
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

    ShipBatch* mut_ship = nullptr;
    if (is_ship && ship_ctx) {
        auto sit = m_ships.find(ship_ctx->ship);
        if (sit != m_ships.end()) mut_ship = &sit->second;
    }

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

    // Amortized city pathfinding (capped per tick to protect the <= 0.25 ms/tick budget).
    // Supports off-grid destination handoff via CityNav::nearestBoundaryCell!
    if (!is_ship && world_ctx && !world_ctx->grids.empty() && world_ctx->needs_path.size() == n) {
        uint32_t built = 0;
        for (size_t k = 0; k < n && built < kMaxCityRepathsPerTick; ++k) {
            const size_t idx = (world_ctx->repath_cursor + k) % n;
            if (!world_ctx->needs_path[idx]) continue;
            world_ctx->needs_path[idx] = 0u;
            if (soa.city_loc[idx] != static_cast<uint8_t>(CityLocationMode::Outdoors) ||
                soa.offgrid_commute[idx] != 0u) {
                continue;
            }
            const uint32_t di = soa.domain_idx[idx];
            if (di >= world_ctx->grids.size()) continue;
            const DomainGrid& g = world_ctx->grids[di];
            const float cur[3] = { soa.px[idx], soa.py[idx], soa.pz[idx] };
            float dst[3] = { soa.tx[idx], soa.ty[idx], soa.tz[idx] };
            if (!isPointInGrid(g, dst[0], dst[1])) {
                float portal[3] = {};
                if (CityNav::nearestBoundaryCell(g, cur, dst, portal)) {
                    dst[0] = portal[0]; dst[1] = portal[1]; dst[2] = portal[2];
                } else {
                    soa.offgrid_commute[idx] = 1u;
                    soa.virtual_accum[idx] = 0.0f;
                    soa.state[idx] = static_cast<uint8_t>(NpcState::Walk);
                    soa.clip_a[idx] = OSM_CLIP_WALK;
                    ++built;
                    continue;
                }
            }
            std::vector<CityWaypoint> wps;
            if (CityNav::findPathInGrid(g, cur, dst, wps) && !wps.empty()) {
                assignPathFromCityWaypoints(soa, static_cast<uint32_t>(idx), wps);
                if (!world_ctx->hazard_active) {
                    soa.state[idx] = static_cast<uint8_t>(NpcState::Walk);
                    soa.clip_a[idx] = OSM_CLIP_WALK;
                }
            } else {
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

    // Advance social cluster speaker rotation and queue named banter when tied peers converse.
    if (!cloaked) {
        const SocialGraph* social = is_ship ? (ship_ctx ? &ship_ctx->social : nullptr)
                                            : (world_ctx ? &world_ctx->social : nullptr);
        const std::vector<RoutineProfile>* routines = is_ship ? (ship_ctx ? &ship_ctx->routines : nullptr)
                                                              : (world_ctx ? &world_ctx->routines : nullptr);
        const float pe_timer = is_ship ? (ship_ctx ? ship_ctx->post_event_timer : 0.0f)
                                       : (world_ctx ? world_ctx->post_event_timer : 0.0f);
        const std::string* pe_note = is_ship ? (ship_ctx ? &ship_ctx->post_event_note : nullptr)
                                             : (world_ctx ? &world_ctx->post_event_note : nullptr);

        for (auto& cl : clusters) {
            cl.turn_timer -= dt_s;
            if (cl.turn_timer <= 0.0f && !cl.member_indices.empty()) {
                cl.speaker_member = (cl.speaker_member + 1u) % static_cast<uint32_t>(cl.member_indices.size());
                cl.turn_timer = 3.5f;

                if (social && m_pendingBanter.size() < kMaxPendingBanter && cl.member_indices.size() >= 2u) {
                    const uint32_t spk = cl.member_indices[cl.speaker_member];
                    if (spk < n) {
                        for (uint32_t m : cl.member_indices) {
                            if (m == spk || m >= n) continue;
                            TieKind tk = TieKind::None;
                            if (social->areTied(soa.slot_idx[spk], soa.slot_idx[m], &tk)) {
                                BanterEvent ev;
                                ev.speaker_actor_id = soa.actor_id[spk];
                                ev.partner_actor_id = soa.actor_id[m];
                                ev.partner_slot_idx = soa.slot_idx[m];
                                ev.tie_kind = tk;
                                ev.active_package = static_cast<PackageKind>(soa.active_package[spk]);
                                ev.watch_idx = (routines && spk < routines->size()) ? (*routines)[spk].watch_idx : 0u;
                                ev.room_or_domain = cl.room_or_domain;
                                if (pe_timer > 0.0f && pe_note) ev.recent_event_note = *pe_note;
                                ev.pos[0] = soa.px[spk]; ev.pos[1] = soa.py[spk]; ev.pos[2] = soa.pz[spk];
                                ev.frame_kind = cl.frame_kind;
                                ev.frame_handle = cl.frame_handle;
                                m_pendingBanter.push_back(std::move(ev));
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        // City indoor modes: IndoorsHidden ticks at 0.2 Hz; InsideLoadedBuilding ticks in active-interior pass.
        if (!is_ship && world_ctx) {
            const CityLocationMode loc = static_cast<CityLocationMode>(soa.city_loc[i]);
            if (loc == CityLocationMode::InsideLoadedBuilding) {
                continue;
            }
            if (loc == CityLocationMode::IndoorsHidden) {
                soa.virtual_accum[i] += dt_s;
                if (soa.virtual_accum[i] < kIndoorsHiddenTickIntervalS) {
                    continue;
                }
                soa.virtual_accum[i] = (soa.virtual_accum[i] > 10.0f) ? 0.0f : (soa.virtual_accum[i] - kIndoorsHiddenTickIntervalS);
                if (world_ctx->hazard_active || !world_ctx->has_clock || i >= world_ctx->routines.size()) {
                    continue;
                }
                RoutineInputs rin;
                rin.clock = world_ctx->clock;
                rin.emergency_active = false;
                rin.post_event_active = (world_ctx->post_event_timer > 0.0f);
                rin.post_event_note = world_ctx->post_event_note.empty() ? nullptr : world_ctx->post_event_note.c_str();
                rin.role = static_cast<NpcRole>(soa.role[i]);
                rin.is_city = true;
                const RoutineEval eval = RoutinePlanner::evaluate(world_ctx->routines[i], rin);
                soa.active_package[i] = static_cast<uint8_t>(eval.package);

                const OsmBuilding cur_bld = soa.bound_building[i];
                const bool wants_exit = !eval.prefer_indoors ||
                                        (eval.target_building != 0u && eval.target_building != cur_bld);
                if (!wants_exit) {
                    continue;
                }
                // Enforce per-building 2.5s doorway exit stagger.
                const auto cd_it = world_ctx->doorway_exit_cooldown.find(cur_bld);
                if (cd_it != world_ctx->doorway_exit_cooldown.end() && cd_it->second > 0.0f) {
                    // Retry quickly once cooldown elapses instead of waiting a full 5s cycle.
                    soa.virtual_accum[i] = kIndoorsHiddenTickIntervalS - 0.5f;
                    continue;
                }
                world_ctx->doorway_exit_cooldown[cur_bld] = kDoorwayExitCooldownS;

                const CityBuildingState* exit_bld = findBuildingState(
                    world_ctx->cached_buildings, world_ctx->building_idx_by_handle, cur_bld);
                float sx = soa.px[i], sy = soa.py[i], sz = soa.pz[i];
                float ofx = 0.0f, ofy = 1.0f, ofz = 0.0f;
                if (exit_bld) {
                    sx = exit_bld->entrance_xyz[0];
                    sy = exit_bld->entrance_xyz[1];
                    sz = exit_bld->entrance_xyz[2];
                    float bcx = sx, bcy = sy;
                    buildingCenterXY(*exit_bld, bcx, bcy);
                    ofx = sx - bcx;
                    ofy = sy - bcy;
                    if (!normalize3(ofx, ofy, ofz)) { ofx = 0.0f; ofy = 1.0f; ofz = 0.0f; }
                }

                // Resolve destination (target building entrance or outdoor plaza).
                float dx = sx, dy = sy, dz = sz;
                OsmBuilding next_bld_h = 0u;
                if (eval.prefer_indoors && eval.target_building != 0u) {
                    const CityBuildingState* tb = findBuildingState(
                        world_ctx->cached_buildings, world_ctx->building_idx_by_handle, eval.target_building);
                    if (tb) {
                        dx = tb->entrance_xyz[0];
                        dy = tb->entrance_xyz[1];
                        dz = tb->entrance_xyz[2];
                        next_bld_h = eval.target_building;
                    }
                } else if (world_ctx->routines[i].has_plaza) {
                    const float ang = static_cast<float>((i * 137u) % 360u) * 0.01745329f;
                    const float rad = 3.5f + static_cast<float>(i % 5u) * 2.2f;
                    dx = world_ctx->routines[i].plaza_pos[0] + std::cos(ang) * rad;
                    dy = world_ctx->routines[i].plaza_pos[1] + std::sin(ang) * rad;
                    dz = world_ctx->routines[i].plaza_pos[2];
                } else if (eval.target_building != 0u) {
                    const CityBuildingState* tb = findBuildingState(
                        world_ctx->cached_buildings, world_ctx->building_idx_by_handle, eval.target_building);
                    if (tb) {
                        dx = tb->entrance_xyz[0];
                        dy = tb->entrance_xyz[1];
                        dz = tb->entrance_xyz[2];
                    }
                }

                soa.city_loc[i] = static_cast<uint8_t>(CityLocationMode::Outdoors);
                soa.bound_building[i] = next_bld_h;
                soa.doorway_timer[i] = 0.0f;
                soa.fx[i] = ofx; soa.fy[i] = ofy; soa.fz[i] = ofz;
                soa.tx[i] = dx; soa.ty[i] = dy; soa.tz[i] = dz;
                soa.paths[i].clear();
                soa.path_cursor[i] = 0u;

                const uint32_t di = soa.domain_idx[i];
                if (di < world_ctx->grids.size() && isPointInGrid(world_ctx->grids[di], sx, sy)) {
                    nudgeToWalkableGrid(world_ctx->grids[di], sx, sy, sx, sy, sz);
                    soa.offgrid_commute[i] = 0u;
                    if (i < world_ctx->needs_path.size()) world_ctx->needs_path[i] = 1u;
                } else {
                    soa.offgrid_commute[i] = 1u;
                    soa.virtual_accum[i] = 0.0f;
                    if (i < world_ctx->needs_path.size()) world_ctx->needs_path[i] = 0u;
                }
                soa.px[i] = sx; soa.py[i] = sy; soa.pz[i] = sz;
                soa.last_prog_x[i] = sx; soa.last_prog_y[i] = sy; soa.last_prog_z[i] = sz;
                soa.stuck_timer[i] = 0.0f;
                soa.state[i] = static_cast<uint8_t>(NpcState::Walk);
                soa.clip_a[i] = OSM_CLIP_WALK;
                updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
                continue;
            }

            // Off-grid 1 Hz virtual commute along chord toward target building/plaza.
            if (soa.offgrid_commute[i] != 0u) {
                soa.lod[i] = 2u;
                soa.flags[i] = (soa.flags[i] & ~(OSM_ACTOR_LOD_NEAR | OSM_ACTOR_LOD_MID | OSM_ACTOR_LOD_FAR)) | OSM_ACTOR_LOD_FAR;
                soa.virtual_accum[i] += dt_s;
                if (soa.virtual_accum[i] < kOffGridCommuteIntervalS) {
                    continue;
                }
                const float vdt = soa.virtual_accum[i];
                soa.virtual_accum[i] = 0.0f;

                if (world_ctx->has_clock && !world_ctx->hazard_active && i < world_ctx->routines.size()) {
                    RoutineInputs rin;
                    rin.clock = world_ctx->clock;
                    rin.role = static_cast<NpcRole>(soa.role[i]);
                    rin.is_city = true;
                    const RoutineEval eval = RoutinePlanner::evaluate(world_ctx->routines[i], rin);
                    if (eval.package != static_cast<PackageKind>(soa.active_package[i]) ||
                        (eval.prefer_indoors && eval.target_building != soa.bound_building[i])) {
                        soa.active_package[i] = static_cast<uint8_t>(eval.package);
                        if (eval.prefer_indoors && eval.target_building != 0u) {
                            const CityBuildingState* tb = findBuildingState(
                                world_ctx->cached_buildings, world_ctx->building_idx_by_handle, eval.target_building);
                            if (tb) {
                                soa.bound_building[i] = eval.target_building;
                                soa.tx[i] = tb->entrance_xyz[0];
                                soa.ty[i] = tb->entrance_xyz[1];
                                soa.tz[i] = tb->entrance_xyz[2];
                            }
                        } else if (world_ctx->routines[i].has_plaza) {
                            soa.bound_building[i] = 0u;
                            soa.tx[i] = world_ctx->routines[i].plaza_pos[0];
                            soa.ty[i] = world_ctx->routines[i].plaza_pos[1];
                            soa.tz[i] = world_ctx->routines[i].plaza_pos[2];
                        }
                    }
                }

                const float prev_p[3] = { soa.px[i], soa.py[i], soa.pz[i] };
                const float dx = soa.tx[i] - soa.px[i];
                const float dy = soa.ty[i] - soa.py[i];
                const float dz = soa.tz[i] - soa.pz[i];
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                const float step = std::min(dist, soa.base_speed[i] * speed_scale * vdt);
                if (dist > 1.0e-3f) {
                    const float inv = 1.0f / dist;
                    soa.px[i] += dx * inv * step;
                    soa.py[i] += dy * inv * step;
                    soa.pz[i] += dz * inv * step;
                    soa.fx[i] = dx * inv;
                    soa.fy[i] = dy * inv;
                    soa.fz[i] = 0.0f;
                    normalize3(soa.fx[i], soa.fy[i], soa.fz[i]);
                }
                const float rem = vecDist3(soa.px[i], soa.py[i], soa.pz[i], soa.tx[i], soa.ty[i], soa.tz[i]);
                if (soa.bound_building[i] != 0u && rem <= 6.0f) {
                    soa.offgrid_commute[i] = 0u;
                    soa.city_loc[i] = static_cast<uint8_t>(CityLocationMode::IndoorsHidden);
                    soa.virtual_accum[i] = 0.0f;
                    soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                    continue;
                }
                if (soa.bound_building[i] == 0u && rem <= 1.0f) {
                    soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                    soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                    soa.clip_a[i] = OSM_CLIP_IDLE;
                    updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
                    continue;
                }
                const uint32_t di = soa.domain_idx[i];
                if (di < world_ctx->grids.size() && isPointInGrid(world_ctx->grids[di], soa.px[i], soa.py[i])) {
                    const float cur_p[3] = { soa.px[i], soa.py[i], soa.pz[i] };
                    float snapped[3] = { soa.px[i], soa.py[i], soa.pz[i] };
                    if (!CityNav::nearestBoundaryCell(world_ctx->grids[di], cur_p, prev_p, snapped)) {
                        nudgeToWalkableGrid(world_ctx->grids[di], soa.px[i], soa.py[i],
                                            snapped[0], snapped[1], snapped[2]);
                    }
                    soa.px[i] = snapped[0]; soa.py[i] = snapped[1]; soa.pz[i] = snapped[2];
                    soa.last_prog_x[i] = snapped[0]; soa.last_prog_y[i] = snapped[1]; soa.last_prog_z[i] = snapped[2];
                    soa.offgrid_commute[i] = 0u;
                    soa.paths[i].clear();
                    soa.path_cursor[i] = 0u;
                    if (i < world_ctx->needs_path.size()) world_ctx->needs_path[i] = 1u;
                }
                continue;
            }
        }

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
                                                 (ship_ctx->state.fitted & OSM_POWER_PLANT) != 0u &&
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
                    updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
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
                    // Complete lift boarding after the brief vestibule call wait — never cancel
                    // cross-deck lift rides just because the player is standing nearby on the deck.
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

        // Tier 2 DirectInteraction: dialogue card open with this actor -> pause walk & turn smoothly toward player
        // WITHOUT overwriting active_package so closing the card never evicts or drops a paused walk!
        const bool in_emergency_st = (static_cast<NpcState>(soa.state[i]) == NpcState::Brace ||
                                      static_cast<NpcState>(soa.state[i]) == NpcState::Cower ||
                                      soa.active_package[i] == static_cast<uint8_t>(PackageKind::Emergency));
        if (m_dialogueActiveActor != 0u && soa.actor_id[i] == m_dialogueActiveActor && !in_emergency_st) {
            if (soa.dialogue_paused_state[i] == 0xFFu) {
                soa.dialogue_paused_state[i] = soa.state[i];
            }
            soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
            if (isMovingState(static_cast<NpcState>(soa.state[i]))) {
                soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
            }
            if (player_same_frame) {
                turnTowardTangent(soa.fx[i], soa.fy[i], soa.fz[i],
                                  m_player.pos[0] - soa.px[i],
                                  m_player.pos[1] - soa.py[i],
                                  m_player.pos[2] - soa.pz[i],
                                  ux, uy, uz, 6.0f * step_dt);
            }
            const uint32_t dclip = clipForState(static_cast<NpcState>(soa.state[i]));
            if (dclip != soa.clip_a[i]) {
                soa.clip_b[i] = soa.clip_a[i];
                soa.phase_b[i] = soa.phase_a[i];
                soa.clip_a[i] = dclip;
                soa.blend[i] = 1.0f;
            }
            updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
            advanceAnimPhase(soa, i, dt_s);
            continue;
        } else if (soa.dialogue_paused_state[i] != 0xFFu) {
            const uint8_t saved = soa.dialogue_paused_state[i];
            soa.dialogue_paused_state[i] = 0xFFu;
            if (!in_emergency_st && isMovingState(static_cast<NpcState>(saved)) &&
                (!soa.paths[i].empty() ||
                 vecDist3(soa.px[i], soa.py[i], soa.pz[i], soa.tx[i], soa.ty[i], soa.tz[i]) > 0.6f)) {
                soa.state[i] = saved;
                soa.clip_a[i] = clipForState(static_cast<NpcState>(saved));
                updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
            }
        }

        // City doorway entrance pause (0.8..1.4s facing building entrance -> enter building).
        if (!is_ship && world_ctx && soa.doorway_timer[i] > 0.0f) {
            soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
            soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
            soa.doorway_timer[i] -= step_dt;
            const CityBuildingState* bld = findBuildingState(
                world_ctx->cached_buildings, world_ctx->building_idx_by_handle, soa.bound_building[i]);
            if (bld) {
                float bcx = soa.px[i], bcy = soa.py[i];
                buildingCenterXY(*bld, bcx, bcy);
                turnTowardTangent(soa.fx[i], soa.fy[i], soa.fz[i],
                                  bcx - soa.px[i], bcy - soa.py[i], 0.0f,
                                  ux, uy, uz, 6.0f * step_dt);
            }
            if (soa.doorway_timer[i] <= 0.0f) {
                soa.doorway_timer[i] = 0.0f;
                const OsmBuilding tb = soa.bound_building[i];
                if (tb != 0u && tb == m_activeInteriorBuilding && m_activeInteriorNav &&
                    !m_activeInteriorNav->rooms.empty() &&
                    buildingActorCount(tb) < kMaxInteriorActorsPerBuilding) {
                    // Enter active loaded building interior directly without resetting external draw staleness.
                    const float prev_stale = m_activeInteriorStaleTimer;
                    soa.city_loc[i] = static_cast<uint8_t>(CityLocationMode::IndoorsHidden);
                    setActiveBuildingInterior(tb, m_activeInteriorNav.get(), m_activeInteriorLastSeenS);
                    m_activeInteriorStaleTimer = prev_stale;
                } else if (tb != 0u) {
                    soa.city_loc[i] = static_cast<uint8_t>(CityLocationMode::IndoorsHidden);
                    soa.virtual_accum[i] = 0.0f;
                    soa.paths[i].clear();
                    soa.path_cursor[i] = 0u;
                }
                continue;
            }
            const uint32_t dclip = clipForState(static_cast<NpcState>(soa.state[i]));
            if (dclip != soa.clip_a[i]) {
                soa.clip_b[i] = soa.clip_a[i];
                soa.phase_b[i] = soa.phase_a[i];
                soa.clip_a[i] = dclip;
                soa.blend[i] = 1.0f;
            }
            advanceAnimPhase(soa, i, dt_s);
            continue;
        }

        // Radiant schedule evaluation on LOD tick (ships & clock-driven outdoor city NPCs).
        if (is_ship && mut_ship && !in_emergency_st &&
            soa.ship_order[i] == static_cast<uint32_t>(ShipOrder::CarryOn) &&
            i < mut_ship->routines.size()) {
            RoutineInputs rin;
            rin.clock = mut_ship->clock;
            rin.emergency_active = false;
            rin.dialogue_open = false;
            rin.ship_order = ShipOrder::CarryOn;
            rin.post_event_active = (mut_ship->post_event_timer > 0.0f);
            rin.post_event_note = mut_ship->post_event_note.empty() ? nullptr : mut_ship->post_event_note.c_str();
            rin.role = static_cast<NpcRole>(soa.role[i]);
            rin.is_city = false;

            const RoutineEval eval = RoutinePlanner::evaluate(mut_ship->routines[i], rin);
            const PackageKind prev_pkg = static_cast<PackageKind>(soa.active_package[i]);
            const bool pkg_changed = (eval.package != prev_pkg);
            uint32_t wanted_room = eval.target_room_id;

            if (pkg_changed || (mut_ship->has_clock && wanted_room != 0u &&
                                wanted_room != soa.target_room_id[i] &&
                                wanted_room != soa.room_id[i] &&
                                !isMovingState(static_cast<NpcState>(soa.state[i])))) {
                soa.active_package[i] = static_cast<uint8_t>(eval.package);

                // Social meetup bias & soft-capacity selection for Meal / Leisure / PostEventRecovery.
                buildRoomOccupancyMap(soa, m_scratchRoomOcc);
                uint32_t tie_room = 0u;
                if (eval.package == PackageKind::Meal || eval.package == PackageKind::Leisure ||
                    eval.package == PackageKind::PostEventRecovery) {
                    tie_room = findTieRoomOnShip(soa, mut_ship->social, static_cast<uint32_t>(i), mut_ship->nav);
                }
                const uint32_t seed = soa.slot_idx[i] * 59u + soa.task_seq[i] * 31u + 23u;
                if (!roomExistsAndAllowsAmbient(mut_ship->nav, wanted_room) || tie_room != 0u) {
                    const uint32_t best_r = ShipNav::pickBestRoomForGoal(
                        mut_ship->nav, eval.space_goal, seed, &m_scratchRoomOcc, tie_room, 0u);
                    if (roomExistsAndAllowsAmbient(mut_ship->nav, best_r)) {
                        wanted_room = best_r;
                    }
                }
                if (!roomExistsAndAllowsAmbient(mut_ship->nav, wanted_room)) {
                    wanted_room = pickNonPrivateRoom(mut_ship->nav, seed);
                }

                if (wanted_room != 0u) {
                    releaseSpotReservation(mut_ship->spot_reservations, soa, static_cast<uint32_t>(i));
                    SelectedRoomSpot dst_spot;
                    if (selectSpotInNavRoom(mut_ship->nav, mut_ship->ship, mut_ship->spot_reservations,
                                            soa, &mut_ship->social, static_cast<uint32_t>(i), wanted_room,
                                            eval.package, &mut_ship->routines[i], seed, UINT32_MAX,
                                            m_scratchOccupiedXyz, dst_spot)) {
                        const Trait tr = (i < mut_ship->traits.size()) ? static_cast<Trait>(mut_ship->traits[i]) : Trait::Stoic;
                        const float dwell = nextSubtaskDuration(static_cast<NpcRole>(soa.role[i]), tr, seed);
                        soa.arrival_state[i] = static_cast<uint8_t>(dst_spot.state);
                        soa.arrival_fx[i] = dst_spot.facing[0];
                        soa.arrival_fy[i] = dst_spot.facing[1];
                        soa.arrival_fz[i] = dst_spot.facing[2];
                        soa.arrival_dwell[i] = dwell;
                        soa.subtask_timer[i] = dwell;
                        soa.state_timer[i] = dwell;
                        soa.target_room_id[i] = wanted_room;
                        soa.tx[i] = dst_spot.pos[0]; soa.ty[i] = dst_spot.pos[1]; soa.tz[i] = dst_spot.pos[2];

                        const float d_to_dst = vecDist3(soa.px[i], soa.py[i], soa.pz[i],
                                                        dst_spot.pos[0], dst_spot.pos[1], dst_spot.pos[2]);
                        if (wanted_room == soa.room_id[i] && d_to_dst <= 1.5f) {
                            if (dst_spot.spot_idx != UINT32_MAX && dst_spot.spot_idx < mut_ship->nav.spots.size()) {
                                tryReserveSpot(mut_ship->spot_reservations, soa, static_cast<uint32_t>(i),
                                               dst_spot.spot_idx, mut_ship->nav.spots[dst_spot.spot_idx].spot_id);
                            }
                            soa.paths[i].clear();
                            soa.path_cursor[i] = 0u;
                            soa.state[i] = static_cast<uint8_t>(dst_spot.state);
                            soa.duty_state[i] = static_cast<uint8_t>(dst_spot.state);
                        } else {
                            // Never teleport active NPCs on schedule rollover — walk via ShipNav::findPath!
                            const float start[3] = { soa.px[i], soa.py[i], soa.pz[i] };
                            std::vector<ShipWaypoint> wps;
                            if (ShipNav::findPath(mut_ship->nav, soa.room_id[i], start, wanted_room, dst_spot.pos, wps, true)) {
                                if (dst_spot.spot_idx != UINT32_MAX && dst_spot.spot_idx < mut_ship->nav.spots.size()) {
                                    tryReserveSpot(mut_ship->spot_reservations, soa, static_cast<uint32_t>(i),
                                                   dst_spot.spot_idx, mut_ship->nav.spots[dst_spot.spot_idx].spot_id);
                                }
                                assignPathFromShipWaypoints(soa, static_cast<uint32_t>(i), wps);
                                soa.lift_phase[i] = 0u;
                                soa.lift_timer[i] = 0.0f;
                                soa.lift_hold_retries[i] = 0u;
                                soa.state[i] = static_cast<uint8_t>(NpcState::Walk);
                            } else {
                                // Unreachable room: settle in place without teleporting or leaking a spot reservation.
                                soa.paths[i].clear();
                                soa.path_cursor[i] = 0u;
                                soa.target_room_id[i] = soa.room_id[i];
                                soa.tx[i] = soa.px[i]; soa.ty[i] = soa.py[i]; soa.tz[i] = soa.pz[i];
                                const NpcState fb = stateForPackageFallback(eval.package, static_cast<NpcRole>(soa.role[i]), seed, false);
                                soa.state[i] = static_cast<uint8_t>(fb);
                                soa.duty_state[i] = static_cast<uint8_t>(fb);
                            }
                        }
                        updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
                    }
                }
            }
        } else if (!is_ship && world_ctx && world_ctx->has_clock && !world_ctx->hazard_active &&
                   i < world_ctx->routines.size()) {
            RoutineInputs rin;
            rin.clock = world_ctx->clock;
            rin.post_event_active = (world_ctx->post_event_timer > 0.0f);
            rin.post_event_note = world_ctx->post_event_note.empty() ? nullptr : world_ctx->post_event_note.c_str();
            rin.role = static_cast<NpcRole>(soa.role[i]);
            rin.is_city = true;
            const RoutineEval eval = RoutinePlanner::evaluate(world_ctx->routines[i], rin);
            const PackageKind prev_pkg = static_cast<PackageKind>(soa.active_package[i]);
            const bool need_retarget = (eval.package != prev_pkg) ||
                                       (eval.prefer_indoors && eval.target_building != 0u &&
                                        soa.bound_building[i] != eval.target_building);
            if (need_retarget) {
                soa.active_package[i] = static_cast<uint8_t>(eval.package);
                if (eval.prefer_indoors && eval.target_building != 0u) {
                    const CityBuildingState* tb = findBuildingState(
                        world_ctx->cached_buildings, world_ctx->building_idx_by_handle, eval.target_building);
                    if (tb) {
                        soa.bound_building[i] = eval.target_building;
                        soa.tx[i] = tb->entrance_xyz[0];
                        soa.ty[i] = tb->entrance_xyz[1];
                        soa.tz[i] = tb->entrance_xyz[2];
                        soa.paths[i].clear();
                        soa.path_cursor[i] = 0u;
                        if (i < world_ctx->needs_path.size()) world_ctx->needs_path[i] = 1u;
                    }
                } else {
                    soa.bound_building[i] = 0u;
                    if (world_ctx->routines[i].has_plaza) {
                        const float ang = static_cast<float>((i * 137u + soa.task_seq[i] * 29u) % 360u) * 0.01745329f;
                        const float rad = 3.5f + static_cast<float>(i % 5u) * 2.2f;
                        soa.tx[i] = world_ctx->routines[i].plaza_pos[0] + std::cos(ang) * rad;
                        soa.ty[i] = world_ctx->routines[i].plaza_pos[1] + std::sin(ang) * rad;
                        soa.tz[i] = world_ctx->routines[i].plaza_pos[2];
                        soa.paths[i].clear();
                        soa.path_cursor[i] = 0u;
                        if (i < world_ctx->needs_path.size()) world_ctx->needs_path[i] = 1u;
                    }
                }
                updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
            }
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
                soa.lift_timer[i] = is_evac ? 0.4f : (1.2f + static_cast<float>(soa.actor_id[i] % 3u) * 0.35f);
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
                    // On-grid city actor reached DomainGrid boundary heading to an off-grid target -> hand off!
                    if (!is_ship && world_ctx && soa.domain_idx[i] < world_ctx->grids.size() &&
                        !isPointInGrid(world_ctx->grids[soa.domain_idx[i]], soa.tx[i], soa.ty[i])) {
                        soa.offgrid_commute[i] = 1u;
                        soa.virtual_accum[i] = 0.0f;
                        continue;
                    }
                } else {
                    const PathNode& next_pn = soa.paths[i][soa.path_cursor[i]];
                    goal_x = next_pn.x; goal_y = next_pn.y; goal_z = next_pn.z;
                    vertical_step = (next_pn.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Ladder) ||
                                     (next_pn.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Lift) && next_pn.transit_kind == 0u));
                }
            }
        }

        // Check city building entrance arrival (<= 6.0 ft -> pause 0.8..1.4s facing entrance).
        if (!is_ship && world_ctx && world_ctx->has_clock && !world_ctx->hazard_active &&
            soa.bound_building[i] != 0u) {
            const float ent_d = vecDist3(soa.px[i], soa.py[i], soa.pz[i], soa.tx[i], soa.ty[i], soa.tz[i]);
            if (ent_d <= 6.0f) {
                soa.doorway_timer[i] = 0.8f + static_cast<float>((soa.slot_idx[i] * 37u + soa.task_seq[i] * 13u) % 61u) * 0.01f;
                soa.paths[i].clear();
                soa.path_cursor[i] = 0u;
                soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                soa.clip_a[i] = OSM_CLIP_IDLE;
                updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
                advanceAnimPhase(soa, i, dt_s);
                continue;
            }
        }

        NpcState st = static_cast<NpcState>(soa.state[i]);
        const bool is_moving = isMovingState(st);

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

            float sep_x = 0.0f, sep_y = 0.0f, sep_z = 0.0f;
            float nearest_peer_sq = 1.0e9f;
            const int32_t bcx = static_cast<int32_t>(std::floor(soa.px[i] * inv_cell));
            const int32_t bcy = static_cast<int32_t>(std::floor(soa.py[i] * inv_cell));
            const int32_t bcz = static_cast<int32_t>(std::floor(soa.pz[i] * inv_cell));
            int checked = 0;
            for (int32_t oz = -1; oz <= 1 && checked < 8; ++oz) {
                for (int32_t oy = -1; oy <= 1 && checked < 8; ++oy) {
                    for (int32_t ox = -1; ox <= 1 && checked < 8; ++ox) {
                        const int32_t b = hashCellKey(bcx + ox, bcy + oy, bcz + oz);
                        for (int32_t j = m_hashHead[static_cast<size_t>(b)]; j >= 0 && checked < 8; j = m_hashNext[static_cast<size_t>(j)]) {
                            const size_t ju = static_cast<size_t>(j);
                            if (ju == i || soa.lift_phase[ju] == 2u) continue;
                            if (is_ship && soa.room_id[ju] != soa.room_id[i]) continue;
                            const float rx = soa.px[i] - soa.px[ju];
                            const float ry = soa.py[i] - soa.py[ju];
                            const float rz = soa.pz[i] - soa.pz[ju];
                            const float dsq = rx * rx + ry * ry + rz * rz;
                            if (dsq < 3.4f * 3.4f) {
                                if (dsq < nearest_peer_sq) nearest_peer_sq = dsq;
                                float nx = rx, ny = ry, nz = rz;
                                float d = 0.0f;
                                if (dsq < 1.0e-4f) {
                                    const float a = static_cast<float>(i) * 2.3999632f;
                                    const float sgn = (i < ju) ? 1.0f : -1.0f;
                                    nx = std::cos(a) * sgn;
                                    ny = std::sin(a) * sgn;
                                    nz = 0.0f;
                                } else {
                                    d = std::sqrt(dsq);
                                    const float inv_d = 1.0f / d;
                                    nx *= inv_d; ny *= inv_d; nz *= inv_d;
                                }
                                // Stronger repulsion inside personal space (< 2.4 ft) + right-hand passing bias.
                                const float w = (d < 2.4f) ? ((2.4f - d) * 0.95f + 0.45f) : ((3.4f - d) * 0.45f);
                                sep_x += nx * w;
                                sep_y += ny * w;
                                sep_z += nz * w;
                                if (!use_3d_steer && d < 2.8f) {
                                    const float side_x = dir_y * uz - dir_z * uy;
                                    const float side_y = dir_z * ux - dir_x * uz;
                                    const float side_z = dir_x * uy - dir_y * ux;
                                    const float sgn = (i < ju) ? 1.0f : -1.0f;
                                    const float lat_w = (2.8f - d) * 0.35f;
                                    sep_x += side_x * sgn * lat_w;
                                    sep_y += side_y * sgn * lat_w;
                                    sep_z += side_z * sgn * lat_w;
                                }
                                ++checked;
                            }
                        }
                    }
                }
            }
            const float sep_cap = (nearest_peer_sq < 2.4f * 2.4f) ? 1.65f : 0.85f;
            const float sep_len = std::sqrt(sep_x * sep_x + sep_y * sep_y + sep_z * sep_z);
            if (sep_len > sep_cap) {
                const float inv = sep_cap / sep_len;
                sep_x *= inv; sep_y *= inv; sep_z *= inv;
            }

            // Early player-yielding steering & doorway ghost-pass.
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
                        const float ugx = goal_x - soa.px[i];
                        const float ugy = goal_y - soa.py[i];
                        const float ugz = goal_z - soa.pz[i];
                        const float ugd = std::sqrt(ugx * ugx + ugy * ugy + ugz * ugz);
                        const float ustep = (ugd > 1.0e-4f) ? (std::min(1.25f, ugd * 0.35f) / ugd) : 0.0f;
                        float rx = soa.px[i] + ugx * ustep;
                        float ry = soa.py[i] + ugy * ustep;
                        float rz = soa.pz[i] + ugz * ustep;
                        if (is_ship && ship_ctx) {
                            const bool has_grid = ShipNav::roomHasFloorGrid(ship_ctx->nav, soa.room_id[i]);
                            if (has_grid) {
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
                if (world_ctx->has_clock && soa.bound_building[i] != 0u) {
                    soa.doorway_timer[i] = 0.8f + static_cast<float>((soa.slot_idx[i] * 37u + soa.task_seq[i] * 13u) % 61u) * 0.01f;
                    soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                    soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                } else if (world_ctx->has_clock && i < world_ctx->routines.size()) {
                    const Trait tr = (i < world_ctx->traits.size()) ? static_cast<Trait>(world_ctx->traits[i]) : Trait::Stoic;
                    const uint32_t seed = soa.slot_idx[i] * 37u + soa.task_seq[i] * 19u + 7u;
                    const NpcState arr = stateForPackageFallback(
                        static_cast<PackageKind>(soa.active_package[i]), static_cast<NpcRole>(soa.role[i]), seed, false);
                    soa.state[i] = static_cast<uint8_t>(arr);
                    soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                    soa.subtask_timer[i] = nextSubtaskDuration(static_cast<NpcRole>(soa.role[i]), tr, seed);
                } else {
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
                }
            } else if (is_ship && ship_ctx) {
                NpcState arr = static_cast<NpcState>(soa.arrival_state[i]);
                const bool holds_seat = holdsSeatSpot(ship_ctx->nav, soa.reserved_spot[i]);
                // Enforce berth-less sleep and seat-gated Sit/Eat invariants on arrival.
                if (arr == NpcState::Sleep) {
                    const bool holds_berth = (soa.reserved_spot[i] != UINT32_MAX &&
                                              soa.reserved_spot[i] < ship_ctx->nav.spots.size() &&
                                              ship_ctx->nav.spots[soa.reserved_spot[i]].spot_kind == kSpotBerth);
                    if (!holds_berth) arr = holds_seat ? NpcState::Sit : NpcState::Idle;
                } else if ((arr == NpcState::Sit || arr == NpcState::Eat) && !holds_seat) {
                    arr = NpcState::Idle;
                }
                soa.state[i] = static_cast<uint8_t>(arr);
                soa.duty_state[i] = static_cast<uint8_t>(arr);
                soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
                soa.state_timer[i] = std::max(2.5f, soa.arrival_dwell[i]);
                soa.subtask_timer[i] = std::max(10.0f, soa.arrival_dwell[i]);
                const float afx = soa.arrival_fx[i], afy = soa.arrival_fy[i], afz = soa.arrival_fz[i];
                if (afx * afx + afy * afy + afz * afz > 1.0e-6f) {
                    turnTowardTangent(soa.fx[i], soa.fy[i], soa.fz[i], afx, afy, afz, ux, uy, uz, 4.5f * step_dt);
                }
            } else {
                soa.state[i] = static_cast<uint8_t>(NpcState::Idle);
                soa.vx[i] = soa.vy[i] = soa.vz[i] = 0.0f;
            }
            updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
        } else if (is_ship && mut_ship && !is_moving &&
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

            // Hold steady only when actually sleeping in a claimed berth or resting in a claimed seat;
            // berth-less standing NPCs during a Sleep block still gently stir/roam instead of freezing like statues.
            const PackageKind pkg = static_cast<PackageKind>(soa.active_package[i]);
            const bool resting_seated_or_berthed =
                (pkg == PackageKind::Sleep) &&
                (st == NpcState::Sleep || holdsSeatSpot(mut_ship->nav, soa.reserved_spot[i]));
            if (!resting_seated_or_berthed) {
                soa.subtask_timer[i] -= step_dt;
                soa.state_timer[i] -= step_dt;
                if (soa.subtask_timer[i] > 3.0f && soa.cluster_id[i] == 0u) {
                    soa.activity_timer[i] -= step_dt;
                    if (soa.activity_timer[i] <= 0.0f) {
                        const uint32_t aseed = soa.slot_idx[i] * 67u + soa.task_seq[i] * 29u +
                                               static_cast<uint32_t>(soa.subtask_timer[i] * 13.0f) + 5u;
                        soa.activity_timer[i] = 12.0f + static_cast<float>(aseed % 13u);
                        const NpcRole role = static_cast<NpcRole>(soa.role[i]);
                        if (pkg == PackageKind::Meal || pkg == PackageKind::Leisure ||
                            (pkg == PackageKind::PostEventRecovery && !isTechRole(role) && role != NpcRole::Security)) {
                            if (holdsSeatSpot(mut_ship->nav, soa.reserved_spot[i])) {
                                static constexpr NpcState kSocSeq[3] = { NpcState::Eat, NpcState::Sit, NpcState::TalkGesture };
                                soa.state[i] = static_cast<uint8_t>(kSocSeq[(static_cast<size_t>(st) + aseed) % 3u]);
                            } else {
                                static constexpr NpcState kStandSocSeq[3] = { NpcState::Idle, NpcState::TalkGesture, NpcState::TalkNod };
                                soa.state[i] = static_cast<uint8_t>(kStandSocSeq[(static_cast<size_t>(st) + aseed) % 3u]);
                            }
                        } else if (isTechRole(role) || role == NpcRole::Worker) {
                            static constexpr NpcState kEngSeq[3] = { NpcState::WorkConsole, NpcState::WorkKneel, NpcState::Idle };
                            soa.state[i] = static_cast<uint8_t>(kEngSeq[(static_cast<size_t>(st) + aseed) % 3u]);
                        } else if (role == NpcRole::Officer || role == NpcRole::Crew || role == NpcRole::Shopkeeper) {
                            soa.state[i] = static_cast<uint8_t>((st == NpcState::WorkConsole) ? NpcState::Idle : NpcState::WorkConsole);
                        }
                        updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
                    }
                }
                if (soa.subtask_timer[i] <= 0.0f && !cloaked) {
                    const uint32_t seed = soa.slot_idx[i] * 53u + soa.task_seq[i] * 31u +
                                          soa.unstuck_count[i] * 17u +
                                          static_cast<uint32_t>(soa.phase_a[i] * 313.0f) + 7u;
                    const NpcRole role = static_cast<NpcRole>(soa.role[i]);
                    const Trait tr = (i < mut_ship->traits.size()) ? static_cast<Trait>(mut_ship->traits[i]) : Trait::Stoic;
                    const float next_dur = nextSubtaskDuration(role, tr, seed);

                    // Within-package micro-variety:
                    // - Security/ServiceDroid patrol across ship rooms.
                    // - Engineer/Crew/HangarTech/Worker during Work occasionally carry a prop_crate to Cargo/Hangar.
                    // - Otherwise rotate spots inside the active package's room (never breaking package discipline).
                    if (role == NpcRole::Security || role == NpcRole::ServiceDroid) {
                        assignShipNextTask(*mut_ship, soa, static_cast<uint32_t>(i), seed, false);
                    } else {
                        ++soa.task_seq[i];
                        uint32_t sub_room = soa.room_id[i];
                        bool do_crate_run = false;
                        if (pkg == PackageKind::Work &&
                            (role == NpcRole::Engineer || role == NpcRole::Crew ||
                             role == NpcRole::HangarTech || role == NpcRole::Worker) &&
                            (soa.task_seq[i] % 3u == 0u)) {
                            uint32_t cargo = findRoomByClass(mut_ship->nav, RoomClass::Cargo);
                            if (cargo == 0u) cargo = findRoomByClass(mut_ship->nav, RoomClass::Hangar);
                            if (cargo == 0u && i < mut_ship->routines.size()) cargo = mut_ship->routines[i].work_secondary_room_id;
                            if (cargo != 0u && cargo != soa.room_id[i] &&
                                ShipNav::roomAllowsAmbient(mut_ship->nav, cargo)) {
                                sub_room = cargo;
                                do_crate_run = true;
                            }
                        } else if (pkg == PackageKind::Work && i < mut_ship->routines.size() &&
                                   mut_ship->routines[i].work_room_id != 0u &&
                                   soa.room_id[i] != mut_ship->routines[i].work_room_id &&
                                   ShipNav::roomAllowsAmbient(mut_ship->nav, mut_ship->routines[i].work_room_id)) {
                            sub_room = mut_ship->routines[i].work_room_id;
                            do_crate_run = (role == NpcRole::Engineer || role == NpcRole::Crew ||
                                            role == NpcRole::HangarTech || role == NpcRole::Worker);
                        } else if (pkg != PackageKind::Sleep && (seed % 3u) == 0u) {
                            // Periodically move between decks/rooms (including via lifts) on multi-room ships
                            // so crew & visitors actively circulate across all decks instead of staying on one floor.
                            uint32_t alt_room = 0u;
                            if (i < mut_ship->routines.size()) {
                                const RoutineProfile& rp = mut_ship->routines[i];
                                const uint32_t cands[4] = {
                                    rp.work_secondary_room_id, rp.leisure_room_id, rp.meal_room_id, rp.work_room_id
                                };
                                for (uint32_t ci = 0; ci < 4u; ++ci) {
                                    const uint32_t cr = cands[(ci + seed) % 4u];
                                    if (cr != 0u && cr != soa.room_id[i] &&
                                        ShipNav::roomAllowsAmbient(mut_ship->nav, cr)) {
                                        alt_room = cr;
                                        break;
                                    }
                                }
                            }
                            if (alt_room == 0u) {
                                alt_room = pickNonPrivateRoom(mut_ship->nav, seed, soa.room_id[i]);
                            }
                            if (alt_room != 0u && alt_room != soa.room_id[i] &&
                                ShipNav::roomAllowsAmbient(mut_ship->nav, alt_room)) {
                                sub_room = alt_room;
                            }
                        }

                        const uint32_t prev_spot = soa.reserved_spot[i];
                        SelectedRoomSpot next_sp;
                        const RoutineProfile* prof_ptr = (i < mut_ship->routines.size()) ? &mut_ship->routines[i] : nullptr;
                        if (selectSpotInNavRoom(mut_ship->nav, mut_ship->ship, mut_ship->spot_reservations,
                                                soa, &mut_ship->social, static_cast<uint32_t>(i),
                                                sub_room, pkg, prof_ptr, seed, prev_spot,
                                                m_scratchOccupiedXyz, next_sp)) {
                            const float start[3] = { soa.px[i], soa.py[i], soa.pz[i] };
                            std::vector<ShipWaypoint> wps;
                            if (ShipNav::findPath(mut_ship->nav, soa.room_id[i], start, sub_room, next_sp.pos, wps, true)) {
                                releaseSpotReservation(mut_ship->spot_reservations, soa, static_cast<uint32_t>(i));
                                if (next_sp.spot_idx != UINT32_MAX && next_sp.spot_idx < mut_ship->nav.spots.size()) {
                                    tryReserveSpot(mut_ship->spot_reservations, soa, static_cast<uint32_t>(i),
                                                   next_sp.spot_idx, mut_ship->nav.spots[next_sp.spot_idx].spot_id);
                                }
                                assignPathFromShipWaypoints(soa, static_cast<uint32_t>(i), wps);
                                soa.target_room_id[i] = sub_room;
                                soa.tx[i] = next_sp.pos[0]; soa.ty[i] = next_sp.pos[1]; soa.tz[i] = next_sp.pos[2];
                                soa.arrival_state[i] = static_cast<uint8_t>(next_sp.state);
                                soa.arrival_fx[i] = next_sp.facing[0];
                                soa.arrival_fy[i] = next_sp.facing[1];
                                soa.arrival_fz[i] = next_sp.facing[2];
                                soa.arrival_dwell[i] = next_dur;
                                const NpcState move_st = do_crate_run ? NpcState::Carry : NpcState::Walk;
                                soa.state[i] = static_cast<uint8_t>(move_st);
                                soa.duty_state[i] = static_cast<uint8_t>(move_st);
                                soa.clip_a[i] = clipForState(move_st);
                                soa.subtask_timer[i] = next_dur;
                                soa.state_timer[i] = next_dur;
                                updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
                            } else {
                                soa.subtask_timer[i] = next_dur;
                                soa.state_timer[i] = next_dur;
                            }
                        } else {
                            assignShipNextTask(*mut_ship, soa, static_cast<uint32_t>(i), seed, true);
                        }
                    }
                }
            }
        } else if (!is_ship && world_ctx && world_ctx->has_clock && !world_ctx->hazard_active &&
                   !is_moving && st != NpcState::Cower && soa.bound_building[i] == 0u) {
            // Outdoor city leisure/errand gentle strolling around plaza.
            soa.subtask_timer[i] -= step_dt;
            if (soa.subtask_timer[i] <= 0.0f && i < world_ctx->routines.size()) {
                ++soa.task_seq[i];
                const uint32_t seed = soa.slot_idx[i] * 47u + soa.task_seq[i] * 29u + 11u;
                const Trait tr = (i < world_ctx->traits.size()) ? static_cast<Trait>(world_ctx->traits[i]) : Trait::Stoic;
                soa.subtask_timer[i] = nextSubtaskDuration(static_cast<NpcRole>(soa.role[i]), tr, seed);
                const uint32_t di = soa.domain_idx[i];
                if (world_ctx->routines[i].has_plaza && di < world_ctx->grids.size()) {
                    const float ang = static_cast<float>(seed % 360u) * 0.01745329f;
                    const float rad = 4.0f + static_cast<float>((seed / 7u) % 12u);
                    float gx = world_ctx->routines[i].plaza_pos[0] + std::cos(ang) * rad;
                    float gy = world_ctx->routines[i].plaza_pos[1] + std::sin(ang) * rad;
                    float gz = world_ctx->routines[i].plaza_pos[2];
                    nudgeToWalkableGrid(world_ctx->grids[di], gx, gy, gx, gy, gz);
                    soa.tx[i] = gx; soa.ty[i] = gy; soa.tz[i] = gz;
                    if (i < world_ctx->needs_path.size()) world_ctx->needs_path[i] = 1u;
                }
            }
        }

        // Continuous personal-space separation so NPCs (stationary or passing) never stand inside each other.
        // Anchored seat/berth occupants stay planted while unseated neighbors yield around them.
        const bool self_seated_anchor = is_ship && ship_ctx &&
                                        (st == NpcState::Sit || st == NpcState::Eat || st == NpcState::Sleep) &&
                                        holdsSeatSpot(ship_ctx->nav, soa.reserved_spot[i]);
        if (st != NpcState::Sleep && !self_seated_anchor && soa.lift_phase[i] != 2u &&
            ((is_ship && ship_ctx) || (!is_ship && world_ctx))) {
            constexpr float kPersonalSpaceFt = 2.8f;
            float idle_sx = 0.0f, idle_sy = 0.0f, idle_sz = 0.0f;
            const int32_t bcx = static_cast<int32_t>(std::floor(soa.px[i] * inv_cell));
            const int32_t bcy = static_cast<int32_t>(std::floor(soa.py[i] * inv_cell));
            const int32_t bcz = static_cast<int32_t>(std::floor(soa.pz[i] * inv_cell));
            int checked = 0;
            for (int32_t oz = -1; oz <= 1 && checked < 8; ++oz) {
                for (int32_t oy = -1; oy <= 1 && checked < 8; ++oy) {
                    for (int32_t ox = -1; ox <= 1 && checked < 8; ++ox) {
                        const int32_t b = hashCellKey(bcx + ox, bcy + oy, bcz + oz);
                        for (int32_t j = m_hashHead[static_cast<size_t>(b)]; j >= 0 && checked < 8; j = m_hashNext[static_cast<size_t>(j)]) {
                            const size_t ju = static_cast<size_t>(j);
                            if (ju == i || soa.lift_phase[ju] == 2u) continue;
                            if (is_ship && soa.room_id[ju] != soa.room_id[i]) continue;
                            if (!is_ship && soa.domain_idx[ju] != soa.domain_idx[i]) continue;
                            const float rx = soa.px[i] - soa.px[ju];
                            const float ry = soa.py[i] - soa.py[ju];
                            const float rz = soa.pz[i] - soa.pz[ju];
                            const float dsq = rx * rx + ry * ry + rz * rz;
                            const float min_r = is_moving ? 2.1f : kPersonalSpaceFt;
                            if (dsq < min_r * min_r) {
                                float nx = rx, ny = ry, nz = rz;
                                float d = 0.0f;
                                if (dsq < 1.0e-4f) {
                                    const float a = static_cast<float>(i) * 2.3999632f;
                                    const float sgn = (i < ju) ? 1.0f : -1.0f;
                                    nx = std::cos(a) * sgn;
                                    ny = std::sin(a) * sgn;
                                    nz = 0.0f;
                                } else {
                                    d = std::sqrt(dsq);
                                    const float inv_d = 1.0f / d;
                                    nx *= inv_d; ny *= inv_d; nz *= inv_d;
                                }
                                const bool peer_seated = is_ship && ship_ctx &&
                                    (static_cast<NpcState>(soa.state[ju]) == NpcState::Sit ||
                                     static_cast<NpcState>(soa.state[ju]) == NpcState::Eat ||
                                     static_cast<NpcState>(soa.state[ju]) == NpcState::Sleep) &&
                                    holdsSeatSpot(ship_ctx->nav, soa.reserved_spot[ju]);
                                const float share = peer_seated ? 1.0f : 0.6f;
                                const float push = (min_r - d) * share;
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
                const float max_nudge = std::min(plen, 4.2f * step_dt);
                if (plen > 1.0e-4f && max_nudge > 0.0f) {
                    const float dx0 = idle_sx / plen;
                    const float dy0 = idle_sy / plen;
                    const float dz0 = idle_sz / plen;
                    // Also prepare +/-90-deg tangent slide directions so NPCs near a wall slide apart instead of stalling overlapped.
                    const float tx0 = dy0 * uz - dz0 * uy;
                    const float ty0 = dz0 * ux - dx0 * uz;
                    const float tz0 = dx0 * uy - dy0 * ux;
                    const float tries[3][3] = {
                        { dx0, dy0, dz0 },
                        { tx0, ty0, tz0 },
                        { -tx0, -ty0, -tz0 }
                    };
                    if (is_ship && ship_ctx) {
                        const bool has_grid = ShipNav::roomHasFloorGrid(ship_ctx->nav, soa.room_id[i]);
                        const float nudge_up[3] = { ux, uy, uz };
                        for (int ti = 0; ti < 3; ++ti) {
                            float npx = soa.px[i] + tries[ti][0] * max_nudge;
                            float npy = soa.py[i] + tries[ti][1] * max_nudge;
                            float npz = soa.pz[i] + tries[ti][2] * max_nudge;
                            if (has_grid) {
                                float nudge_pos[3] = { npx, npy, npz };
                                uint32_t hit_rid = 0u;
                                if (ShipNav::snapToShipFloor(ship_ctx->ship, nudge_pos, nudge_up, 1.5f, 2.2f, &hit_rid) &&
                                    hit_rid == soa.room_id[i] &&
                                    ShipNav::isPointWalkableInRoom(ship_ctx->nav, soa.room_id[i], nudge_pos, 3.0f)) {
                                    soa.px[i] = nudge_pos[0]; soa.py[i] = nudge_pos[1]; soa.pz[i] = nudge_pos[2];
                                    break;
                                }
                            } else {
                                if (soa.paths[i].empty()) {
                                    const uint32_t ridx = findRoomIndex(ship_ctx->nav, soa.room_id[i]);
                                    if (ridx != UINT32_MAX) {
                                        const ShipRoomNode& r = ship_ctx->nav.rooms[ridx];
                                        npx = std::max(r.bbox_min[0] + 0.5f, std::min(r.bbox_max[0] - 0.5f, npx));
                                        npy = std::max(r.bbox_min[1] + 0.5f, std::min(r.bbox_max[1] - 0.5f, npy));
                                        npz = std::max(r.bbox_min[2], std::min(r.bbox_max[2], npz));
                                    }
                                }
                                float nudge_pos[3] = { npx, npy, npz };
                                if (ShipNav::snapToShipFloor(ship_ctx->ship, nudge_pos, nudge_up, 1.5f, 2.5f)) {
                                    soa.px[i] = nudge_pos[0]; soa.py[i] = nudge_pos[1]; soa.pz[i] = nudge_pos[2];
                                } else {
                                    soa.px[i] = npx; soa.py[i] = npy; soa.pz[i] = npz;
                                }
                                break;
                            }
                        }
                    } else if (!is_ship && world_ctx) {
                        const uint32_t di = soa.domain_idx[i];
                        if (di < world_ctx->grids.size()) {
                            float gx = soa.px[i] + dx0 * max_nudge;
                            float gy = soa.py[i] + dy0 * max_nudge;
                            float gz = soa.pz[i];
                            if (nudgeToWalkableGrid(world_ctx->grids[di], gx, gy, gx, gy, gz)) {
                                soa.px[i] = gx; soa.py[i] = gy; soa.pz[i] = gz;
                            }
                        }
                    }
                }
            }
        }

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
                if (st != NpcState::Sit) {
                    soa.state[i] = static_cast<uint8_t>(is_speaker ? NpcState::TalkGesture : NpcState::TalkNod);
                }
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
            updateActorProp(m_propCache, soa, static_cast<uint32_t>(i));
        }
        advanceAnimPhase(soa, i, dt_s);
    }
}

void CrowdSim::tick(float dt_s) {
    if (dt_s <= 0.0f || !std::isfinite(dt_s)) return;
    const float clamped = std::min(kFarIntervalS, dt_s);

    // 1. Step all active ship/station batches.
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
                b.post_event_timer = kPostEventDurationS;
                b.post_event_note = "fire just extinguished";
                expired = true;
            } else {
                ++fit;
            }
        }
        if (b.post_event_timer > 0.0f) {
            b.post_event_timer = std::max(0.0f, b.post_event_timer - clamped);
            if (b.post_event_timer == 0.0f) {
                b.post_event_note.clear();
            }
        }

        // Auto-revert ShipOrder (ClearRoom / StandAtEase) after 600s or watch rollover.
        const uint8_t cur_watch = currentWatchIndex(b.clock);
        CrowdSoA& s = b.soa;
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            if (s.ship_order[i] == static_cast<uint32_t>(ShipOrder::CarryOn)) continue;
            if (b.has_clock && s.order_start_watch[i] == 0xFFu) {
                s.order_start_watch[i] = cur_watch;
            }
            s.order_timer[i] = std::max(0.0f, s.order_timer[i] - clamped);
            if (s.order_timer[i] <= 0.0f ||
                (b.has_clock && s.order_start_watch[i] != 0xFFu && cur_watch != s.order_start_watch[i])) {
                s.ship_order[i] = static_cast<uint32_t>(ShipOrder::CarryOn);
                s.order_room_id[i] = 0u;
                s.order_timer[i] = 0.0f;
                s.order_start_watch[i] = 0xFFu;
                expired = true;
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

    // 2. Step world batch (outdoor + IndoorsHidden 0.2 Hz + off-grid 1 Hz virtual commute).
    if (m_world.initialized) {
        for (auto dit = m_world.doorway_exit_cooldown.begin(); dit != m_world.doorway_exit_cooldown.end(); ) {
            dit->second -= clamped;
            if (dit->second <= 0.0f) dit = m_world.doorway_exit_cooldown.erase(dit);
            else ++dit;
        }
        if (m_world.post_event_timer > 0.0f) {
            m_world.post_event_timer = std::max(0.0f, m_world.post_event_timer - clamped);
            if (m_world.post_event_timer == 0.0f) m_world.post_event_note.clear();
        }
        stepBatch(m_world.soa, m_world.clusters, nullptr, &m_world, clamped, false);

        // 3. Step active loaded building interior actors (<= 16) or demote if stale > 2.0s.
        if (m_activeInteriorBuilding != 0u) {
            m_activeInteriorStaleTimer += clamped;
            if (m_activeInteriorStaleTimer > kInteriorDemoteTimeoutS || !m_activeInteriorNav ||
                m_activeInteriorNav->rooms.empty()) {
                setActiveBuildingInterior(0u, nullptr, m_activeInteriorLastSeenS);
            } else {
                const ShipNavData& inav = *m_activeInteriorNav;
                CrowdSoA& s = m_world.soa;
                const bool player_in_bld = m_hasPlayer &&
                                           m_player.parent_kind == OSM_FRAME_BUILDING &&
                                           m_player.parent_handle == m_activeInteriorBuilding;
                const uint32_t exit_ridx = pickInteriorExitRoom(inav);
                const uint32_t exit_room_id = (exit_ridx != UINT32_MAX) ? inav.rooms[exit_ridx].room_id : inav.rooms[0].room_id;
                float exit_pos[3] = { 0.0f, 0.0f, 0.0f };
                ShipNav::roomFloorAnchor((exit_ridx != UINT32_MAX) ? inav.rooms[exit_ridx] : inav.rooms[0], exit_pos);

                auto transitionInteriorActorOutdoors = [&](uint32_t idx, const RoutineEval& ev) {
                    releaseSpotReservation(m_interiorSpotReservations, s, idx);
                    s.dialogue_paused_state[idx] = 0xFFu;
                    const CityBuildingState* bld = findBuildingState(
                        m_world.cached_buildings, m_world.building_idx_by_handle, m_activeInteriorBuilding);
                    float ex = 0.0f, ey = 0.0f, ez = 0.0f;
                    if (bld) {
                        ex = bld->entrance_xyz[0]; ey = bld->entrance_xyz[1]; ez = bld->entrance_xyz[2];
                    }
                    s.city_loc[idx] = static_cast<uint8_t>(CityLocationMode::Outdoors);
                    s.bound_building[idx] = ev.prefer_indoors ? ev.target_building : 0u;
                    s.room_id[idx] = 0u; s.target_room_id[idx] = 0u;
                    s.ux[idx] = 0.0f; s.uy[idx] = 0.0f; s.uz[idx] = 1.0f;
                    s.px[idx] = ex; s.py[idx] = ey; s.pz[idx] = ez;
                    s.last_prog_x[idx] = ex; s.last_prog_y[idx] = ey; s.last_prog_z[idx] = ez;
                    s.paths[idx].clear(); s.path_cursor[idx] = 0u;
                    if (ev.prefer_indoors && ev.target_building != 0u) {
                        const CityBuildingState* tb = findBuildingState(
                            m_world.cached_buildings, m_world.building_idx_by_handle, ev.target_building);
                        if (tb) {
                            s.tx[idx] = tb->entrance_xyz[0]; s.ty[idx] = tb->entrance_xyz[1]; s.tz[idx] = tb->entrance_xyz[2];
                        }
                    } else if (idx < m_world.routines.size() && m_world.routines[idx].has_plaza) {
                        s.tx[idx] = m_world.routines[idx].plaza_pos[0];
                        s.ty[idx] = m_world.routines[idx].plaza_pos[1];
                        s.tz[idx] = m_world.routines[idx].plaza_pos[2];
                    }
                    const uint32_t di = s.domain_idx[idx];
                    if (di < m_world.grids.size() && isPointInGrid(m_world.grids[di], ex, ey)) {
                        s.offgrid_commute[idx] = 0u;
                        if (idx < m_world.needs_path.size()) m_world.needs_path[idx] = 1u;
                    } else {
                        s.offgrid_commute[idx] = 1u;
                        s.virtual_accum[idx] = 0.0f;
                    }
                    s.state[idx] = static_cast<uint8_t>(NpcState::Walk);
                    s.clip_a[idx] = OSM_CLIP_WALK;
                    updateActorProp(m_propCache, s, idx);
                };

                for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
                    if (s.city_loc[i] != static_cast<uint8_t>(CityLocationMode::InsideLoadedBuilding)) continue;
                    if (s.bound_building[i] != m_activeInteriorBuilding) continue;

                    const float ux = s.ux[i], uy = s.uy[i], uz = s.uz[i];
                    float pd = 9999.0f;
                    if (player_in_bld) {
                        pd = vecDist3(s.px[i], s.py[i], s.pz[i], m_player.pos[0], m_player.pos[1], m_player.pos[2]);
                        s.lod[i] = (pd < kNearShipFt) ? 0u : ((pd < kMidShipFt) ? 1u : 2u);
                    } else {
                        s.lod[i] = 0u;
                    }
                    s.flags[i] = (s.flags[i] & ~(OSM_ACTOR_LOD_NEAR | OSM_ACTOR_LOD_MID | OSM_ACTOR_LOD_FAR)) | lodFlag(s.lod[i]);

                    // Tier 2 DirectInteraction: dialogue open with this interior actor -> pause without overwriting active_package.
                    if (m_dialogueActiveActor != 0u && s.actor_id[i] == m_dialogueActiveActor) {
                        if (s.dialogue_paused_state[i] == 0xFFu) {
                            s.dialogue_paused_state[i] = s.state[i];
                        }
                        s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
                        if (isMovingState(static_cast<NpcState>(s.state[i]))) {
                            s.state[i] = static_cast<uint8_t>(NpcState::Idle);
                        }
                        if (player_in_bld) {
                            turnTowardTangent(s.fx[i], s.fy[i], s.fz[i],
                                              m_player.pos[0] - s.px[i],
                                              m_player.pos[1] - s.py[i],
                                              m_player.pos[2] - s.pz[i],
                                              ux, uy, uz, 6.0f * clamped);
                        }
                        const uint32_t dclip = clipForState(static_cast<NpcState>(s.state[i]));
                        if (dclip != s.clip_a[i]) {
                            s.clip_b[i] = s.clip_a[i]; s.phase_b[i] = s.phase_a[i];
                            s.clip_a[i] = dclip; s.blend[i] = 1.0f;
                        }
                        updateActorProp(m_propCache, s, i);
                        advanceAnimPhase(s, i, clamped);
                        continue;
                    } else if (s.dialogue_paused_state[i] != 0xFFu) {
                        const uint8_t saved = s.dialogue_paused_state[i];
                        s.dialogue_paused_state[i] = 0xFFu;
                        if (isMovingState(static_cast<NpcState>(saved)) &&
                            (!s.paths[i].empty() ||
                             vecDist3(s.px[i], s.py[i], s.pz[i], s.tx[i], s.ty[i], s.tz[i]) > 0.6f)) {
                            s.state[i] = saved;
                            s.clip_a[i] = clipForState(static_cast<NpcState>(saved));
                            updateActorProp(m_propCache, s, i);
                        }
                    }

                    // Check if schedule shifted outdoors or to another building.
                    bool wants_exit = false;
                    RoutineEval eval;
                    if (m_world.has_clock && !m_world.hazard_active && i < m_world.routines.size()) {
                        RoutineInputs rin;
                        rin.clock = m_world.clock;
                        rin.role = static_cast<NpcRole>(s.role[i]);
                        rin.is_city = true;
                        eval = RoutinePlanner::evaluate(m_world.routines[i], rin);
                        s.active_package[i] = static_cast<uint8_t>(eval.package);
                        wants_exit = !eval.prefer_indoors ||
                                     (eval.target_building != 0u && eval.target_building != m_activeInteriorBuilding);
                    }

                    if (wants_exit) {
                        const float d_exit = vecDist3(s.px[i], s.py[i], s.pz[i], exit_pos[0], exit_pos[1], exit_pos[2]);
                        if (s.room_id[i] == exit_room_id && d_exit <= 2.5f) {
                            transitionInteriorActorOutdoors(i, eval);
                            continue;
                        }
                        if (!isMovingState(static_cast<NpcState>(s.state[i])) || s.target_room_id[i] != exit_room_id) {
                            releaseSpotReservation(m_interiorSpotReservations, s, i);
                            const float start[3] = { s.px[i], s.py[i], s.pz[i] };
                            std::vector<ShipWaypoint> wps;
                            if (ShipNav::findPath(inav, s.room_id[i], start, exit_room_id, exit_pos, wps, true)) {
                                assignPathFromShipWaypoints(s, i, wps);
                                s.target_room_id[i] = exit_room_id;
                                s.tx[i] = exit_pos[0]; s.ty[i] = exit_pos[1]; s.tz[i] = exit_pos[2];
                                s.state[i] = static_cast<uint8_t>(NpcState::Walk);
                                s.clip_a[i] = OSM_CLIP_WALK;
                                updateActorProp(m_propCache, s, i);
                            } else {
                                // Unreachable exit room: transition cleanly outdoors at entrance_xyz instead of trapping!
                                transitionInteriorActorOutdoors(i, eval);
                                continue;
                            }
                        }
                    }

                    // Step interior path & room-clamped locomotion.
                    float gx = s.tx[i], gy = s.ty[i], gz = s.tz[i];
                    if (!s.paths[i].empty() && s.path_cursor[i] < s.paths[i].size()) {
                        const PathNode& pn = s.paths[i][s.path_cursor[i]];
                        gx = pn.x; gy = pn.y; gz = pn.z;
                        if (vecDist3(s.px[i], s.py[i], s.pz[i], gx, gy, gz) < 1.5f) {
                            s.room_id[i] = pn.room_id;
                            s.ux[i] = pn.ux; s.uy[i] = pn.uy; s.uz[i] = pn.uz;
                            ++s.path_cursor[i];
                            if (s.path_cursor[i] >= s.paths[i].size()) {
                                s.paths[i].clear();
                                s.path_cursor[i] = 0u;
                            } else {
                                const PathNode& np = s.paths[i][s.path_cursor[i]];
                                gx = np.x; gy = np.y; gz = np.z;
                            }
                        }
                    }

                    const NpcState ist = static_cast<NpcState>(s.state[i]);
                    if (isMovingState(ist)) {
                        float tdx = gx - s.px[i], tdy = gy - s.py[i], tdz = gz - s.pz[i];
                        projectTangent(tdx, tdy, tdz, ux, uy, uz, tdx, tdy, tdz);
                        const float d = std::sqrt(tdx * tdx + tdy * tdy + tdz * tdz);
                        if (d > 0.6f) {
                            const float step_len = std::min(d, s.base_speed[i] * clamped);
                            float cx = s.px[i] + (tdx / d) * step_len;
                            float cy = s.py[i] + (tdy / d) * step_len;
                            float cz = s.pz[i] + (tdz / d) * step_len;
                            const uint32_t ridx = findRoomIndex(inav, s.room_id[i]);
                            if (ridx != UINT32_MAX && s.paths[i].empty()) {
                                const ShipRoomNode& r = inav.rooms[ridx];
                                cx = std::max(r.bbox_min[0] + 0.35f, std::min(r.bbox_max[0] - 0.35f, cx));
                                cy = std::max(r.bbox_min[1] + 0.35f, std::min(r.bbox_max[1] - 0.35f, cy));
                                cz = std::max(r.bbox_min[2], std::min(r.bbox_max[2], cz));
                            }
                            s.vx[i] = (cx - s.px[i]) / clamped;
                            s.vy[i] = (cy - s.py[i]) / clamped;
                            s.vz[i] = (cz - s.pz[i]) / clamped;
                            s.px[i] = cx; s.py[i] = cy; s.pz[i] = cz;
                            turnTowardTangent(s.fx[i], s.fy[i], s.fz[i], tdx, tdy, tdz, ux, uy, uz, 5.0f * clamped);
                        } else if (!wants_exit) {
                            NpcState arr = static_cast<NpcState>(s.arrival_state[i]);
                            const bool holds_seat = holdsSeatSpot(inav, s.reserved_spot[i]);
                            if (arr == NpcState::Sleep) {
                                const bool holds_berth = (s.reserved_spot[i] != UINT32_MAX &&
                                                          s.reserved_spot[i] < inav.spots.size() &&
                                                          inav.spots[s.reserved_spot[i]].spot_kind == kSpotBerth);
                                if (!holds_berth) arr = holds_seat ? NpcState::Sit : NpcState::Idle;
                            } else if ((arr == NpcState::Sit || arr == NpcState::Eat) && !holds_seat) {
                                arr = NpcState::Idle;
                            }
                            s.state[i] = static_cast<uint8_t>(arr);
                            s.vx[i] = s.vy[i] = s.vz[i] = 0.0f;
                            updateActorProp(m_propCache, s, i);
                        }
                    } else if (!wants_exit && static_cast<PackageKind>(s.active_package[i]) != PackageKind::Sleep) {
                        // Interior micro-variety.
                        s.subtask_timer[i] -= clamped;
                        if (s.subtask_timer[i] <= 0.0f) {
                            ++s.task_seq[i];
                            const uint32_t seed = s.slot_idx[i] * 53u + s.task_seq[i] * 31u + 9u;
                            const Trait tr = (i < m_world.traits.size()) ? static_cast<Trait>(m_world.traits[i]) : Trait::Stoic;
                            s.subtask_timer[i] = nextSubtaskDuration(static_cast<NpcRole>(s.role[i]), tr, seed);
                            const uint32_t prev_sp = s.reserved_spot[i];
                            SelectedRoomSpot nsp;
                            if (selectSpotInNavRoom(inav, 0u, m_interiorSpotReservations, s, &m_world.social,
                                                    i, s.room_id[i], static_cast<PackageKind>(s.active_package[i]),
                                                    nullptr, seed, prev_sp, m_scratchOccupiedXyz, nsp)) {
                                const float start[3] = { s.px[i], s.py[i], s.pz[i] };
                                std::vector<ShipWaypoint> wps;
                                if (ShipNav::findPath(inav, s.room_id[i], start, s.room_id[i], nsp.pos, wps, true)) {
                                    releaseSpotReservation(m_interiorSpotReservations, s, i);
                                    if (nsp.spot_idx != UINT32_MAX && nsp.spot_idx < inav.spots.size()) {
                                        tryReserveSpot(m_interiorSpotReservations, s, i, nsp.spot_idx,
                                                       inav.spots[nsp.spot_idx].spot_id);
                                    }
                                    assignPathFromShipWaypoints(s, i, wps);
                                    s.tx[i] = nsp.pos[0]; s.ty[i] = nsp.pos[1]; s.tz[i] = nsp.pos[2];
                                    s.arrival_state[i] = static_cast<uint8_t>(nsp.state);
                                    s.arrival_fx[i] = nsp.facing[0]; s.arrival_fy[i] = nsp.facing[1]; s.arrival_fz[i] = nsp.facing[2];
                                    s.state[i] = static_cast<uint8_t>(NpcState::Walk);
                                    updateActorProp(m_propCache, s, i);
                                }
                            }
                        }
                    }

                    // Head look toward player inside building.
                    if (player_in_bld && s.lod[i] == 0u && pd < 18.0f && pd > 0.5f) {
                        const float dx = m_player.pos[0] - s.px[i];
                        const float dy = m_player.pos[1] - s.py[i];
                        const float dz = m_player.pos[2] - s.pz[i];
                        const float dot_f = dx * s.fx[i] + dy * s.fy[i] + dz * s.fz[i];
                        if (dot_f > 0.1f) {
                            const float side_x = s.fy[i] * uz - s.fz[i] * uy;
                            const float side_y = s.fz[i] * ux - s.fx[i] * uz;
                            const float side_z = s.fx[i] * uy - s.fy[i] * ux;
                            const float dot_r = dx * side_x + dy * side_y + dz * side_z;
                            const float target = std::max(-0.65f, std::min(0.65f, std::atan2(-dot_r, dot_f)));
                            s.head_yaw[i] += (target - s.head_yaw[i]) * std::min(1.0f, clamped * 8.0f);
                        } else {
                            s.head_yaw[i] *= 0.85f;
                        }
                    } else {
                        s.head_yaw[i] *= 0.85f;
                    }

                    const uint32_t new_clip = clipForState(static_cast<NpcState>(s.state[i]));
                    if (new_clip != s.clip_a[i]) {
                        s.clip_b[i] = s.clip_a[i]; s.phase_b[i] = s.phase_a[i];
                        s.clip_a[i] = new_clip; s.blend[i] = 1.0f;
                        updateActorProp(m_propCache, s, i);
                    }
                    advanceAnimPhase(s, i, clamped);
                }
            }
        }
    }

    if (m_liveInterior.building != 0u) {
        stepLiveInterior(clamped);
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
    const CrowdSoA& soa = m_world.soa;
    const size_t n = soa.size();
    out.clear();
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (soa.city_loc[i] != static_cast<uint8_t>(CityLocationMode::Outdoors)) continue;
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
        inst.flags = soa.flags[i];
    }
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

// ---------------------------------------------------------------- Routine Snapshots & Banter

bool CrowdSim::getShipActorRoutine(OsmShip ship, uint32_t actor_id, ActorRoutineSnapshot& out) const {
    out = ActorRoutineSnapshot{};
    const auto it = m_ships.find(ship);
    if (it == m_ships.end()) return false;
    const ShipBatch& b = it->second;
    const CrowdSoA& s = b.soa;
    uint32_t idx = UINT32_MAX;
    const uint32_t hint = actor_id & 0x0FFFu;
    if (hint < s.size() && s.actor_id[hint] == actor_id) {
        idx = hint;
    } else {
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            if (s.actor_id[i] == actor_id) {
                idx = i;
                break;
            }
        }
    }
    if (idx == UINT32_MAX) return false;

    out.active_package = static_cast<PackageKind>(s.active_package[idx]);
    out.local_hour_24 = b.clock.hour_24;
    out.city_loc = CityLocationMode::Outdoors;
    out.bound_building = 0u;
    if (idx < b.routines.size()) {
        const RoutineProfile& rp = b.routines[idx];
        out.watch_idx = rp.watch_idx;
        const uint32_t hridx = findRoomIndex(b.nav, rp.home_room_id);
        out.home_label = (hridx != UINT32_MAX && !b.nav.rooms[hridx].name.empty())
                             ? b.nav.rooms[hridx].name : "Quarters";
        const uint32_t wridx = findRoomIndex(b.nav, rp.work_room_id);
        out.work_label = (wridx != UINT32_MAX && !b.nav.rooms[wridx].name.empty())
                             ? b.nav.rooms[wridx].name : "Duty Station";
    }
    const char* lbl = RoutinePlanner::packageActivityLabel(out.active_package, out.watch_idx, false);
    out.activity_label = lbl ? lbl : "";
    if (b.post_event_timer > 0.0f) {
        out.recent_event_note = b.post_event_note;
    }

    // Check active social cluster or nearby tied peer in same room.
    if (s.cluster_id[idx] != 0u) {
        for (const auto& cl : b.clusters) {
            if (cl.id != s.cluster_id[idx]) continue;
            for (uint32_t m : cl.member_indices) {
                if (m == idx || m >= s.size()) continue;
                TieKind tk = TieKind::None;
                if (b.social.areTied(s.slot_idx[idx], s.slot_idx[m], &tk)) {
                    out.companion_slot = s.slot_idx[m];
                    out.companion_tie = tk;
                    break;
                }
            }
            break;
        }
    }
    if (out.companion_slot == UINT32_MAX) {
        const SocialTies& ties = b.social.tiesFor(s.slot_idx[idx]);
        for (uint32_t t = 0; t < ties.count; ++t) {
            const uint32_t ps = ties.peer_slot[t];
            if (ps < s.size() && ps != idx && s.room_id[ps] == s.room_id[idx] &&
                vecDist3(s.px[idx], s.py[idx], s.pz[idx], s.px[ps], s.py[ps], s.pz[ps]) <= 12.0f) {
                out.companion_slot = s.slot_idx[ps];
                out.companion_tie = ties.kind[t];
                break;
            }
        }
    }
    return true;
}

bool CrowdSim::getWorldActorRoutine(uint32_t actor_id, ActorRoutineSnapshot& out) const {
    out = ActorRoutineSnapshot{};
    if (m_liveInterior.building != 0u) {
        const CrowdSoA& ls = m_liveInterior.soa;
        for (uint32_t i = 0; i < static_cast<uint32_t>(ls.size()); ++i) {
            if (ls.actor_id[i] == actor_id) {
                out.active_package = static_cast<PackageKind>(ls.active_package[i]);
                out.local_hour_24 = m_liveInterior.clock.hour_24;
                out.city_loc = CityLocationMode::InsideLoadedBuilding;
                out.bound_building = m_liveInterior.building;
                const char* lbl = RoutinePlanner::packageActivityLabel(out.active_package, 0u, true);
                out.activity_label = lbl ? lbl : "";
                out.home_label = "Residence";
                out.work_label = "District";
                return true;
            }
        }
    }
    if (!m_world.initialized) return false;
    const CrowdSoA& s = m_world.soa;
    uint32_t idx = UINT32_MAX;
    if (actor_id >= kWorldActorBase) {
        const uint32_t hint = actor_id - kWorldActorBase;
        if (hint < s.size() && s.actor_id[hint] == actor_id) idx = hint;
    }
    if (idx == UINT32_MAX) {
        for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
            if (s.actor_id[i] == actor_id) {
                idx = i;
                break;
            }
        }
    }
    if (idx == UINT32_MAX) return false;

    out.active_package = static_cast<PackageKind>(s.active_package[idx]);
    out.local_hour_24 = m_world.clock.hour_24;
    out.city_loc = static_cast<CityLocationMode>(s.city_loc[idx]);
    out.bound_building = s.bound_building[idx];
    if (idx < m_world.routines.size()) {
        const RoutineProfile& rp = m_world.routines[idx];
        out.watch_idx = rp.watch_idx;
        const CityBuildingState* hb = findBuildingState(
            m_world.cached_buildings, m_world.building_idx_by_handle, rp.home_building);
        const CityBuildingState* wb = findBuildingState(
            m_world.cached_buildings, m_world.building_idx_by_handle, rp.work_building);
        out.home_label = buildingLabelFor(hb ? &hb->info : nullptr, true);
        out.work_label = buildingLabelFor(wb ? &wb->info : nullptr, false);
    }
    const char* lbl = RoutinePlanner::packageActivityLabel(out.active_package, out.watch_idx, true);
    out.activity_label = lbl ? lbl : "";
    if (m_world.post_event_timer > 0.0f) {
        out.recent_event_note = m_world.post_event_note;
    }

    if (s.cluster_id[idx] != 0u) {
        for (const auto& cl : m_world.clusters) {
            if (cl.id != s.cluster_id[idx]) continue;
            for (uint32_t m : cl.member_indices) {
                if (m == idx || m >= s.size()) continue;
                TieKind tk = TieKind::None;
                if (m_world.social.areTied(s.slot_idx[idx], s.slot_idx[m], &tk)) {
                    out.companion_slot = s.slot_idx[m];
                    out.companion_tie = tk;
                    break;
                }
            }
            break;
        }
    }
    if (out.companion_slot == UINT32_MAX) {
        const SocialTies& ties = m_world.social.tiesFor(s.slot_idx[idx]);
        for (uint32_t t = 0; t < ties.count; ++t) {
            const uint32_t ps = ties.peer_slot[t];
            if (ps < s.size() && ps != idx &&
                s.city_loc[ps] == s.city_loc[idx] &&
                s.bound_building[ps] == s.bound_building[idx] &&
                vecDist3(s.px[idx], s.py[idx], s.pz[idx], s.px[ps], s.py[ps], s.pz[ps]) <= 12.0f) {
                out.companion_slot = s.slot_idx[ps];
                out.companion_tie = ties.kind[t];
                break;
            }
        }
    }
    return true;
}

bool CrowdSim::popPendingBanter(BanterEvent& out) {
    if (m_pendingBanter.empty()) {
        out = BanterEvent{};
        return false;
    }
    out = std::move(m_pendingBanter.front());
    m_pendingBanter.erase(m_pendingBanter.begin());
    return true;
}

bool CrowdSim::popPendingBanterForFrame(uint32_t frame_kind, uint32_t frame_handle, BanterEvent& out) {
    for (auto it = m_pendingBanter.begin(); it != m_pendingBanter.end(); ++it) {
        if (it->frame_kind == frame_kind && it->frame_handle == frame_handle) {
            out = std::move(*it);
            m_pendingBanter.erase(it);
            return true;
        }
    }
    out = BanterEvent{};
    return false;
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
    out.active_package = soa.active_package.empty() ? PackageKind::FallbackIdle : static_cast<PackageKind>(soa.active_package[idx]);
    out.city_loc = soa.city_loc.empty() ? CityLocationMode::Outdoors : static_cast<CityLocationMode>(soa.city_loc[idx]);
    out.bound_building = soa.bound_building.empty() ? 0u : soa.bound_building[idx];
    out.prop_mesh = soa.prop_mesh.empty() ? 0u : soa.prop_mesh[idx];
    out.watch_idx = 0u;
}

bool CrowdSim::debugGetShipActor(OsmShip ship, uint32_t idx, ActorDebugState& out) const {
    const auto it = m_ships.find(ship);
    if (it == m_ships.end() || idx >= it->second.soa.size()) return false;
    fillDebugState(it->second.soa, idx, out);
    if (idx < it->second.routines.size()) out.watch_idx = it->second.routines[idx].watch_idx;
    return true;
}

bool CrowdSim::debugGetShipActorById(OsmShip ship, uint32_t actor_id, ActorDebugState& out) const {
    const auto it = m_ships.find(ship);
    if (it == m_ships.end()) return false;
    const CrowdSoA& s = it->second.soa;
    const uint32_t hint = actor_id & 0x0FFFu;
    if (hint < s.size() && s.actor_id[hint] == actor_id) {
        fillDebugState(s, hint, out);
        if (hint < it->second.routines.size()) out.watch_idx = it->second.routines[hint].watch_idx;
        return true;
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
        if (s.actor_id[i] == actor_id) {
            fillDebugState(s, i, out);
            if (i < it->second.routines.size()) out.watch_idx = it->second.routines[i].watch_idx;
            return true;
        }
    }
    return false;
}

bool CrowdSim::debugGetWorldActor(uint32_t idx, ActorDebugState& out) const {
    if (!m_world.initialized || idx >= m_world.soa.size()) return false;
    fillDebugState(m_world.soa, idx, out);
    if (idx < m_world.routines.size()) out.watch_idx = m_world.routines[idx].watch_idx;
    return true;
}

bool CrowdSim::debugGetWorldActorById(uint32_t actor_id, ActorDebugState& out) const {
    if (!m_world.initialized) return false;
    const CrowdSoA& s = m_world.soa;
    if (actor_id >= kWorldActorBase) {
        const uint32_t hint = actor_id - kWorldActorBase;
        if (hint < s.size() && s.actor_id[hint] == actor_id) {
            fillDebugState(s, hint, out);
            if (hint < m_world.routines.size()) out.watch_idx = m_world.routines[hint].watch_idx;
            return true;
        }
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.size()); ++i) {
        if (s.actor_id[i] == actor_id) {
            fillDebugState(s, i, out);
            if (i < m_world.routines.size()) out.watch_idx = m_world.routines[i].watch_idx;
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
    releaseSpotReservation(it->second.spot_reservations, s, idx);
    s.px[idx] = px; s.py[idx] = py; s.pz[idx] = pz;
    s.tx[idx] = tx; s.ty[idx] = ty; s.tz[idx] = tz;
    const float ppos[3] = { px, py, pz };
    const uint32_t found_rid = ShipNav::findContainingRoom(it->second.nav, ppos, 0.5f);
    if (found_rid != 0u) {
        s.room_id[idx] = found_rid;
        s.target_room_id[idx] = found_rid;
    }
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
    releaseSpotReservation(it->second.spot_reservations, s, idx);
    s.room_id[idx] = room_id;
    s.target_room_id[idx] = room_id;
    s.px[idx] = px; s.py[idx] = py; s.pz[idx] = pz;
    s.tx[idx] = px; s.ty[idx] = py; s.tz[idx] = pz;
    s.last_prog_x[idx] = px; s.last_prog_y[idx] = py; s.last_prog_z[idx] = pz;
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

} // namespace npc
