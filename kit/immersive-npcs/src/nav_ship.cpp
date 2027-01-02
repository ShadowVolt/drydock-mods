// SPDX-License-Identifier: MIT
#include "nav_ship.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <queue>

namespace npc {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kMaxCoordFt = 1.0e5f;

bool isFiniteVec3(const float v[3]) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) &&
           std::fabs(v[0]) <= kMaxCoordFt && std::fabs(v[1]) <= kMaxCoordFt &&
           std::fabs(v[2]) <= kMaxCoordFt;
}

float vecLenSq(const float v[3]) {
    return v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
}

float vecDist(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void crossVec(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

float dotVec(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

std::string fixedText(const char* buf, size_t cap) {
    if (!buf || cap == 0) return {};
    const char* end = std::find(buf, buf + cap, '\0');
    return std::string(buf, static_cast<size_t>(end - buf));
}

uint32_t fnv1a32(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

std::string toLowerAscii(const char* s) {
    std::string out;
    if (!s) return out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        out.push_back(static_cast<char>(std::tolower(*p)));
    }
    return out;
}

bool containsAny(const std::string& hay, const char* const* needles, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (hay.find(needles[i]) != std::string::npos) return true;
    }
    return false;
}

float densityMultiplier(Density d) {
    switch (d) {
        case Density::Low:     return 0.55f;
        case Density::Medium:  return 1.00f;
        case Density::High:    return 1.45f;
        case Density::Crowded: return 1.85f;
    }
    return 1.0f;
}

bool parseUintPrefix(const char* s, uint32_t& out) {
    if (!s || !std::isdigit(static_cast<unsigned char>(*s))) return false;
    uint32_t val = 0;
    while (*s && std::isdigit(static_cast<unsigned char>(*s))) {
        val = val * 10u + static_cast<uint32_t>(*s - '0');
        if (val > 100000u) val = 100000u;
        ++s;
    }
    out = val;
    return true;
}

struct ParsedMarker {
    enum Kind : uint8_t { None = 0, Seat, Work, Waypoint, Zone, CrewCount } kind = None;
    float facing_deg = 0.0f;
    std::string posture = "sit";
    uint32_t priority = 5u;
    std::string activity = "console";
    std::string stance = "stand";
    std::string wp_role = "any";
    float dwell_s = 15.0f;
    ZoneRule zone_rule = ZoneRule::Private;
    float radius_ft = 12.0f;
    uint32_t crew_count = 0u;
    bool has_crew_count = false;
};

bool parseMarkerGroup(const char* group, ParsedMarker& out) {
    if (!group) return false;
    const char* hit = std::strstr(group, kNpcMarkerPrefix);
    if (!hit) return false;
    const char* tail = hit + std::strlen(kNpcMarkerPrefix);

    std::string token;
    while (*tail && *tail != ' ' && *tail != '\t') {
        token.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*tail))));
        ++tail;
    }

    auto startsWith = [&](const char* p) {
        const size_t n = std::strlen(p);
        return token.size() >= n && token.compare(0, n, p) == 0;
    };

    std::string rest;
    if (startsWith("seat")) {
        out.kind = ParsedMarker::Seat;
        rest = token.substr(4);
    } else if (startsWith("work")) {
        out.kind = ParsedMarker::Work;
        rest = token.substr(4);
    } else if (startsWith("wp")) {
        out.kind = ParsedMarker::Waypoint;
        rest = token.substr(2);
    } else if (startsWith("zone")) {
        out.kind = ParsedMarker::Zone;
        rest = token.substr(4);
    } else if (startsWith("crew")) {
        out.kind = ParsedMarker::CrewCount;
        rest = token.substr(4);
    } else {
        return false;
    }

    // Split optional "-<key><value>" segments.
    size_t i = 0;
    while (i < rest.size()) {
        if (rest[i] == '-') {
            ++i;
            continue;
        }
        const size_t next = rest.find('-', i);
        const std::string seg = rest.substr(i, next == std::string::npos ? std::string::npos : next - i);
        i = (next == std::string::npos) ? rest.size() : next + 1;
        if (seg.empty()) continue;

        uint32_t num = 0;
        if (out.kind == ParsedMarker::CrewCount) {
            // Canonical "#osm1-x-immersive-npcs-crew-n{count}", also accepts hand-typed "-crew-{count}".
            if (seg.size() >= 2 && seg[0] == 'n' && parseUintPrefix(seg.c_str() + 1, num)) {
                out.crew_count = std::min<uint32_t>(num, 120u);
                out.has_crew_count = true;
            } else if (parseUintPrefix(seg.c_str(), num)) {
                out.crew_count = std::min<uint32_t>(num, 120u);
                out.has_crew_count = true;
            }
            continue;
        }
        if (seg.size() < 2) continue;

        const char key = seg[0];
        const std::string val = seg.substr(1);
        switch (out.kind) {
            case ParsedMarker::Seat:
                if (key == 'f' && parseUintPrefix(val.c_str(), num)) {
                    out.facing_deg = static_cast<float>(num % 360u);
                } else if (key == 'p') {
                    out.posture = val;
                } else if (key == 'r' && parseUintPrefix(val.c_str(), num)) {
                    out.priority = std::min<uint32_t>(num, 99u);
                }
                break;
            case ParsedMarker::Work:
                if (key == 'f' && parseUintPrefix(val.c_str(), num)) {
                    out.facing_deg = static_cast<float>(num % 360u);
                } else if (key == 'a') {
                    out.activity = val;
                } else if (key == 's') {
                    out.stance = val;
                }
                break;
            case ParsedMarker::Waypoint:
                if (key == 'r') {
                    out.wp_role = val;
                } else if (key == 'd' && parseUintPrefix(val.c_str(), num)) {
                    out.dwell_s = static_cast<float>(std::min<uint32_t>(num, 300u));
                }
                break;
            case ParsedMarker::Zone:
                if (key == 'k') {
                    if (val == "private") out.zone_rule = ZoneRule::Private;
                    else if (val == "crew") out.zone_rule = ZoneRule::CrewOnly;
                    else if (val == "busy") out.zone_rule = ZoneRule::Busy;
                    else if (val == "quiet") out.zone_rule = ZoneRule::Quiet;
                    else if (val == "gather") out.zone_rule = ZoneRule::Gather;
                    else if (val == "meal") out.zone_rule = ZoneRule::Meal;
                    else if (val == "sleep") out.zone_rule = ZoneRule::Sleep;
                } else if (key == 'r' && parseUintPrefix(val.c_str(), num)) {
                    out.radius_ft = static_cast<float>(std::max<uint32_t>(2u, std::min<uint32_t>(num, 64u)));
                }
                break;
            default:
                break;
        }
    }
    return true;
}

bool sphereIntersectsBox(const float center[3], float radius,
                         const float bmin[3], const float bmax[3]) {
    float dist_sq = 0.0f;
    for (int a = 0; a < 3; ++a) {
        if (center[a] < bmin[a]) {
            const float d = bmin[a] - center[a];
            dist_sq += d * d;
        } else if (center[a] > bmax[a]) {
            const float d = center[a] - bmax[a];
            dist_sq += d * d;
        }
    }
    return dist_sq <= radius * radius;
}

void boundedWalkRooms(OsmShip ship, std::vector<OsmWalkRoom>& out) {
    out.clear();
    if (!ship) return;
    const uint32_t reported = osm_ship_walk_rooms(ship, nullptr, sizeof(OsmWalkRoom), 0);
    const uint32_t count = std::min<uint32_t>(reported, ShipNav::kMaxRooms);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_ship_walk_rooms(ship, out.data(), sizeof(OsmWalkRoom), count);
    out.resize(std::min<uint32_t>(got, count));
}

void boundedWalkEdges(OsmShip ship, std::vector<OsmWalkEdge>& out) {
    out.clear();
    if (!ship) return;
    const uint32_t reported = osm_ship_walk_edges(ship, nullptr, sizeof(OsmWalkEdge), 0);
    const uint32_t count = std::min<uint32_t>(reported, ShipNav::kMaxEdges);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_ship_walk_edges(ship, out.data(), sizeof(OsmWalkEdge), count);
    out.resize(std::min<uint32_t>(got, count));
}

void boundedWalkSpots(OsmShip ship, std::vector<OsmWalkSpot>& out) {
    out.clear();
    if (!ship) return;
    const uint32_t reported = osm_ship_walk_spots(ship, nullptr, sizeof(OsmWalkSpot), 0);
    const uint32_t count = std::min<uint32_t>(reported, ShipNav::kMaxSpots);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_ship_walk_spots(ship, out.data(), sizeof(OsmWalkSpot), count);
    out.resize(std::min<uint32_t>(got, count));
}

void boundedTaggedParts(OsmShip ship, std::vector<OsmTaggedPart>& out) {
    out.clear();
    if (!ship) return;
    const uint32_t reported = osm_parts_tagged(ship, kNpcMarkerPrefix, nullptr, sizeof(OsmTaggedPart), 0);
    const uint32_t count = std::min<uint32_t>(reported, ShipNav::kMaxTagged);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_parts_tagged(ship, kNpcMarkerPrefix, out.data(), sizeof(OsmTaggedPart), count);
    out.resize(std::min<uint32_t>(got, count));
}

} // namespace

// ---------------------------------------------------------------- Tangent frame math

void normalizeOrFallback(const float v[3], const float fallback[3], float out[3]) {
    if (v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2])) {
        const float lsq = vecLenSq(v);
        if (lsq > 1.0e-8f) {
            const float inv = 1.0f / std::sqrt(lsq);
            out[0] = v[0] * inv;
            out[1] = v[1] * inv;
            out[2] = v[2] * inv;
            return;
        }
    }
    out[0] = fallback[0];
    out[1] = fallback[1];
    out[2] = fallback[2];
}

void buildTangentBasis(const float up[3], const float forward_hint[3],
                       float right_out[3], float forward_out[3], float up_out[3]) {
    static constexpr float kDefaultUp[3] = { 0.0f, 0.0f, 1.0f };
    normalizeOrFallback(up, kDefaultUp, up_out);

    float hint[3] = { 0.0f, 1.0f, 0.0f };
    if (forward_hint && vecLenSq(forward_hint) > 1.0e-8f) {
        normalizeOrFallback(forward_hint, hint, hint);
    }

    // Project forward hint onto tangent plane perpendicular to up_out.
    float d = dotVec(hint, up_out);
    float proj[3] = {
        hint[0] - up_out[0] * d,
        hint[1] - up_out[1] * d,
        hint[2] - up_out[2] * d
    };
    if (vecLenSq(proj) <= 1.0e-6f) {
        // Choose a non-collinear axis relative to up_out.
        static constexpr float kAltY[3] = { 0.0f, 1.0f, 0.0f };
        static constexpr float kAltX[3] = { 1.0f, 0.0f, 0.0f };
        const float* alt = (std::fabs(up_out[1]) < 0.9f) ? kAltY : kAltX;
        d = dotVec(alt, up_out);
        proj[0] = alt[0] - up_out[0] * d;
        proj[1] = alt[1] - up_out[1] * d;
        proj[2] = alt[2] - up_out[2] * d;
    }
    const float fb_fwd[3] = { 0.0f, 1.0f, 0.0f };
    normalizeOrFallback(proj, fb_fwd, forward_out);
    crossVec(forward_out, up_out, right_out);
    const float fb_right[3] = { 1.0f, 0.0f, 0.0f };
    normalizeOrFallback(right_out, fb_right, right_out);
    // Re-orthogonalize forward = up x right for strict handedness.
    crossVec(up_out, right_out, forward_out);
}

void composeActorXform(const float pos[3], const float forward[3], const float up[3],
                       float scale, float xform_out[12]) {
    float r[3], f[3], u[3];
    buildTangentBasis(up, forward, r, f, u);
    const float s = (scale > 0.05f && std::isfinite(scale)) ? scale : 1.0f;
    // Row-major 3x4 affine: columns are [right*s, forward*s, up*s, translation].
    xform_out[0] = r[0] * s;  xform_out[1] = f[0] * s;  xform_out[2] = u[0] * s;  xform_out[3] = pos[0];
    xform_out[4] = r[1] * s;  xform_out[5] = f[1] * s;  xform_out[6] = u[1] * s;  xform_out[7] = pos[1];
    xform_out[8] = r[2] * s;  xform_out[9] = f[2] * s;  xform_out[10] = u[2] * s; xform_out[11] = pos[2];
}

// ---------------------------------------------------------------- Room classification

bool ShipNav::isParkingSpotKind(uint32_t spot_kind) {
    return spot_kind == kSpotParkingSpot ||
           spot_kind == kSpotVehicleBay ||
           spot_kind == kPartSpacecraftParkingSpot ||
           spot_kind == kPartVehicleBay ||
           spot_kind == kPartVehiclePark ||
           spot_kind == kPartVehicleLaunch ||
           spot_kind == kPartVehicleLand ||
           spot_kind == kPartRocketPark;
}

bool ShipNav::isCitizenPostKind(uint32_t spot_kind) {
    return spot_kind == kSpotCitizenPost || spot_kind == kPartCitizenPost;
}

bool ShipNav::isTroopPostKind(uint32_t spot_kind) {
    return spot_kind == kSpotTroopPost || spot_kind == kPartTroopPost;
}

bool ShipNav::isStationDesignerKind(uint32_t spot_kind) {
    return spot_kind == kSpotStationDesigner || spot_kind == kPartStationDesigner;
}

RoomClass ShipNav::classifyRoom(const char* name, uint32_t /*room_type*/,
                                bool has_bar_spot, bool has_parking_spot) {
    const std::string low = toLowerAscii(name);

    static const char* const kBridge[] = { "bridge", "cockpit", "helm", "command" };
    static const char* const kOps[] = { "ops", "cic", "tactical", "comms", "sensor", "nav" };
    static const char* const kMed[] = { "med", "sickbay", "infirm", "clinic", "surgery", "hospital" };
    static const char* const kBar[] = { "bar", "cantina", "pub", "taproom", "tavern" };
    static const char* const kMess[] = { "mess", "galley", "dining", "cafeteria", "pantry", "kitchen" };
    static const char* const kLounge[] = { "lounge", "rec", "atrium", "concourse", "plaza", "common", "club" };
    static const char* const kEng[] = { "engine", "reactor", "warp", "ftl", "power", "machinery", "generator" };
    static const char* const kHangar[] = { "hangar", "shuttle", "dock", "landing", "launch", "vehicle", "bay" };
    static const char* const kTransporter[] = { "transporter", "teleport" };
    static const char* const kAirlock[] = { "airlock", "vestibule", "hatch" };
    static const char* const kQuarters[] = { "quarter", "cabin", "bunk", "berth", "stateroom", "barracks", "sleep", "crew" };
    static const char* const kCargo[] = { "cargo", "hold", "storage", "warehouse", "freight" };
    static const char* const kCorridor[] = { "corridor", "hall", "passage", "lift", "shaft", "stair", "ladder", "gangway", "conduit", "tube" };

    if (containsAny(low, kBridge, sizeof(kBridge) / sizeof(kBridge[0]))) return RoomClass::Bridge;
    if (containsAny(low, kOps, sizeof(kOps) / sizeof(kOps[0]))) return RoomClass::Ops;
    if (containsAny(low, kMed, sizeof(kMed) / sizeof(kMed[0]))) return RoomClass::Medical;
    if (containsAny(low, kBar, sizeof(kBar) / sizeof(kBar[0])) || has_bar_spot) return RoomClass::Bar;
    if (containsAny(low, kMess, sizeof(kMess) / sizeof(kMess[0]))) return RoomClass::Mess;
    if (containsAny(low, kLounge, sizeof(kLounge) / sizeof(kLounge[0]))) return RoomClass::Lounge;
    if (containsAny(low, kEng, sizeof(kEng) / sizeof(kEng[0]))) return RoomClass::Engineering;
    if (containsAny(low, kTransporter, sizeof(kTransporter) / sizeof(kTransporter[0]))) return RoomClass::Transporter;
    if (containsAny(low, kAirlock, sizeof(kAirlock) / sizeof(kAirlock[0]))) return RoomClass::Airlock;
    if (containsAny(low, kQuarters, sizeof(kQuarters) / sizeof(kQuarters[0]))) return RoomClass::Quarters;
    if (containsAny(low, kCargo, sizeof(kCargo) / sizeof(kCargo[0]))) return RoomClass::Cargo;
    if (containsAny(low, kHangar, sizeof(kHangar) / sizeof(kHangar[0])) || has_parking_spot) return RoomClass::Hangar;
    if (containsAny(low, kCorridor, sizeof(kCorridor) / sizeof(kCorridor[0]))) return RoomClass::Corridor;
    return RoomClass::Unknown;
}

bool ShipNav::isRoomHit(const ShipRoomNode& room, const float pos[3], float margin_ft) {
    return pos[0] >= room.bbox_min[0] - margin_ft && pos[0] <= room.bbox_max[0] + margin_ft &&
           pos[1] >= room.bbox_min[1] - margin_ft && pos[1] <= room.bbox_max[1] + margin_ft &&
           pos[2] >= room.bbox_min[2] - margin_ft && pos[2] <= room.bbox_max[2] + margin_ft;
}

void ShipNav::roomFloorAnchor(const ShipRoomNode& room, float out_pos[3]) {
    out_pos[0] = room.center[0];
    out_pos[1] = room.center[1];
    out_pos[2] = room.center[2];
    const float ux = room.gravity_up[0];
    const float uy = room.gravity_up[1];
    const float uz = room.gravity_up[2];
    const float ax = std::fabs(ux), ay = std::fabs(uy), az = std::fabs(uz);
    if (az >= ax && az >= ay) {
        out_pos[2] = (uz < 0.0f) ? room.bbox_max[2] : room.bbox_min[2];
    } else if (ax >= ay) {
        out_pos[0] = (ux < 0.0f) ? room.bbox_max[0] : room.bbox_min[0];
    } else {
        out_pos[1] = (uy < 0.0f) ? room.bbox_max[1] : room.bbox_min[1];
    }
}

uint32_t ShipNav::findContainingRoom(const ShipNavData& nav, const float pos[3], float margin_ft) {
    // 1. When a live ship floor sampler is available, ask the exact room void first so nested rooms
    //    (e.g. a transporter room inside the center hole of a ring promenade) never bleed into the outer AABB.
    if (nav.ship != 0u) {
#if !defined(__wasm__)
        if (osm_host && osm_host->ship_floor_sample)
#endif
        {
            static constexpr float kUp[3] = { 0.0f, 0.0f, 1.0f };
            float probe[3] = { pos[0], pos[1], pos[2] };
            uint32_t hit_rid = 0u;
            if (snapToShipFloor(nav.ship, probe, kUp, 1.5f, 4.0f, &hit_rid) && hit_rid != 0u) {
                const auto it = nav.room_index_by_id.find(hit_rid);
                if (it != nav.room_index_by_id.end() &&
                    isRoomHit(nav.rooms[it->second], pos, std::max(0.5f, margin_ft))) {
                    return hit_rid;
                }
            }
        }
    }

    // 2. Otherwise pick the smallest-volume containing room (exact hit first, then margin hit),
    //    preferring non-lift rooms on volume ties.
    auto pickSmallest = [&](float m) -> uint32_t {
        uint32_t best_id = 0u;
        double best_vol = std::numeric_limits<double>::max();
        bool best_is_lift = true;
        for (const auto& r : nav.rooms) {
            if (!isRoomHit(r, pos, m)) continue;
            const double vol =
                static_cast<double>(std::max(0.1f, r.bbox_max[0] - r.bbox_min[0])) *
                static_cast<double>(std::max(0.1f, r.bbox_max[1] - r.bbox_min[1])) *
                static_cast<double>(std::max(0.1f, r.bbox_max[2] - r.bbox_min[2]));
            if (best_id == 0u ||
                vol < best_vol * 0.999 ||
                (std::fabs(vol - best_vol) <= best_vol * 0.001 && best_is_lift && !r.is_lift_room)) {
                best_id = r.room_id;
                best_vol = vol;
                best_is_lift = r.is_lift_room;
            }
        }
        return best_id;
    };

    const uint32_t exact = pickSmallest(0.0f);
    if (exact != 0u) return exact;
    if (margin_ft > 0.0f) return pickSmallest(margin_ft);
    return 0u;
}

bool ShipNav::roomAllowsAmbient(const ShipNavData& nav, uint32_t room_id) {
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const ShipRoomNode& r = nav.rooms[it->second];
    return !r.is_private && !r.is_lift_room && !r.is_transporter_room;
}

bool ShipNav::isCloaked(const OsmShipState& state) {
    return (state.has & OSM_HAS_ON) != 0u && (state.on & OSM_CLOAK) != 0u;
}

bool ShipNav::isStation(const ShipNavData& /*nav*/, const OsmShipState& state) {
    return state.ship_structure == static_cast<uint32_t>(ShipStructure::Station) ||
           (state.ship_flags & OSM_SHIP_IS_STATION) != 0u;
}

bool ShipNav::snapToShipFloor(OsmShip ship, float pos[3], const float up[3],
                              float probe_up_ft, float max_delta_ft,
                              uint32_t* out_room_id) {
    if (!ship || !pos || !up) return false;
#if !defined(__wasm__)
    if (!osm_host || !osm_host->ship_floor_sample) return false;
#endif
    static constexpr float kDefaultUp[3] = { 0.0f, 0.0f, 1.0f };
    float u[3];
    normalizeOrFallback(up, kDefaultUp, u);
    const float lift = std::max(0.25f, std::min(3.0f, probe_up_ft));
    const float probe[3] = {
        pos[0] + u[0] * lift,
        pos[1] + u[1] * lift,
        pos[2] + u[2] * lift
    };
    OsmFloorSample fs = {};
    fs.size = sizeof(OsmFloorSample);
    if (!osm_ship_floor_sample(ship, probe, u, &fs) || !fs.has_floor || !std::isfinite(fs.floor_z)) {
        return false;
    }
    const float cur_h = pos[0] * u[0] + pos[1] * u[1] + pos[2] * u[2];
    const float dh = fs.floor_z - cur_h;
    if (!std::isfinite(dh) || std::fabs(dh) > max_delta_ft) return false;
    pos[0] += u[0] * dh;
    pos[1] += u[1] * dh;
    pos[2] += u[2] * dh;
    if (out_room_id) *out_room_id = fs.room_id;
    return true;
}

namespace {

void gridPosOf(const ShipRoomGrid& g, float u, float v, float h, float out[3]) {
    out[0] = g.right[0] * u + g.forward[0] * v + g.up[0] * h;
    out[1] = g.right[1] * u + g.forward[1] * v + g.up[1] * h;
    out[2] = g.right[2] * u + g.forward[2] * v + g.up[2] * h;
}

void gridCellCenter(const ShipRoomGrid& g, int32_t gx, int32_t gy, float& u, float& v) {
    u = g.origin_u + (static_cast<float>(gx) + 0.5f) * g.cell_size;
    v = g.origin_v + (static_cast<float>(gy) + 0.5f) * g.cell_size;
}

int32_t gridWorldToX(const ShipRoomGrid& g, const float pos[3]) {
    const float u = dotVec(pos, g.right);
    return static_cast<int32_t>(std::floor((u - g.origin_u) / g.cell_size));
}

int32_t gridWorldToY(const ShipRoomGrid& g, const float pos[3]) {
    const float v = dotVec(pos, g.forward);
    return static_cast<int32_t>(std::floor((v - g.origin_v) / g.cell_size));
}

bool gridInBounds(const ShipRoomGrid& g, int32_t gx, int32_t gy) {
    return gx >= 0 && gy >= 0 && gx < g.width && gy < g.height;
}

bool gridSampleFloorForRoom(OsmShip ship, uint32_t room_id, const ShipRoomGrid& g,
                            float u, float v, float ref_h, float max_delta, float& out_h) {
    const float lifts[2] = { 2.0f, 0.5f };
    for (float lift : lifts) {
        float probe[3];
        gridPosOf(g, u, v, ref_h + lift, probe);
        OsmFloorSample fs = {};
        fs.size = sizeof(OsmFloorSample);
        if (!osm_ship_floor_sample(ship, probe, g.up, &fs) || !fs.has_floor || !std::isfinite(fs.floor_z)) {
            continue;
        }
        if (fs.room_id != room_id) continue;
        if (std::fabs(fs.floor_z - ref_h) > max_delta) continue;
        out_h = fs.floor_z;
        return true;
    }
    return false;
}

bool gridNearestCell(const ShipRoomGrid& g, int32_t gx0, int32_t gy0, int32_t max_r,
                     int32_t& out_x, int32_t& out_y) {
    const int32_t sx = std::max(0, std::min(g.width - 1, gx0));
    const int32_t sy = std::max(0, std::min(g.height - 1, gy0));
    if (gridInBounds(g, gx0, gy0) && g.walkable[static_cast<size_t>(gy0 * g.width + gx0)] != 0u) {
        out_x = gx0; out_y = gy0;
        return true;
    }
    for (int32_t r = 0; r <= max_r; ++r) {
        float best_d2 = 1.0e30f;
        bool found = false;
        for (int32_t oy = -r; oy <= r; ++oy) {
            for (int32_t ox = -r; ox <= r; ++ox) {
                if (r > 0 && std::abs(ox) != r && std::abs(oy) != r) continue;
                const int32_t nx = sx + ox;
                const int32_t ny = sy + oy;
                if (!gridInBounds(g, nx, ny)) continue;
                if (g.walkable[static_cast<size_t>(ny * g.width + nx)] == 0u) continue;
                const float dx = static_cast<float>(nx - gx0);
                const float dy = static_cast<float>(ny - gy0);
                const float d2 = dx * dx + dy * dy;
                if (d2 < best_d2) {
                    best_d2 = d2;
                    out_x = nx; out_y = ny;
                    found = true;
                }
            }
        }
        if (found) return true;
    }
    return false;
}

bool gridLineClear(const ShipRoomGrid& g, int32_t ax, int32_t ay, int32_t bx, int32_t by,
                   uint8_t min_wall_dist = 1u) {
    float au, av, bu, bv;
    gridCellCenter(g, ax, ay, au, av);
    gridCellCenter(g, bx, by, bu, bv);
    const float du = bu - au;
    const float dv = bv - av;
    const float dist = std::sqrt(du * du + dv * dv);
    if (dist <= 1.0e-4f) return true;
    const float step = std::max(0.5f, g.cell_size * 0.4f);
    const int steps = std::max(1, static_cast<int>(std::ceil(dist / step)));
    float prev_h = g.floor_h[static_cast<size_t>(ay * g.width + ax)];
    const bool has_wd = (g.wall_dist.size() == g.walkable.size());
    for (int s = 1; s <= steps; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(steps);
        const float cu = au + du * t;
        const float cv = av + dv * t;
        const int32_t gx = static_cast<int32_t>(std::floor((cu - g.origin_u) / g.cell_size));
        const int32_t gy = static_cast<int32_t>(std::floor((cv - g.origin_v) / g.cell_size));
        if (!gridInBounds(g, gx, gy)) return false;
        const size_t idx = static_cast<size_t>(gy * g.width + gx);
        if (g.walkable[idx] == 0u) return false;
        if (min_wall_dist > 1u && has_wd && (gx != ax || gy != ay) && (gx != bx || gy != by) &&
            g.wall_dist[idx] < min_wall_dist) {
            return false;
        }
        const float h = g.floor_h[idx];
        if (std::fabs(h - prev_h) > g.max_step_dh) return false;
        prev_h = h;
    }
    return true;
}

} // namespace

const ShipRoomGrid* ShipNav::stepRoomGrid(const ShipNavData& nav, uint32_t room_idx, WorkBudget* budget) {
    if (!nav.room_grids || room_idx >= nav.room_grids->size() || room_idx >= nav.rooms.size()) {
        return nullptr;
    }
    ShipRoomGrid& g = (*nav.room_grids)[room_idx];
    if (g.stage == ShipRoomGrid::GridStage::Ready) {
        g.built = true;
        return &g;
    }

    const ShipRoomNode& r = nav.rooms[room_idx];
    auto finishEmpty = [&]() -> const ShipRoomGrid* {
        g.built = true;
        g.has_floor_data = false;
        g.stage = ShipRoomGrid::GridStage::Ready;
        std::vector<std::pair<int32_t, int32_t>>().swap(g.bfs_queue);
        g.bfs_head = 0;
        g.bfs_dir = 0;
        return &g;
    };

    if (r.is_lift_room || nav.ship == 0u) return finishEmpty();
#if !defined(__wasm__)
    if (!osm_host || !osm_host->ship_floor_sample) return finishEmpty();
#endif

    if (g.stage == ShipRoomGrid::GridStage::Unstarted) {
        buildTangentBasis(r.gravity_up, nullptr, g.right, g.forward, g.up);
        float u_min = std::numeric_limits<float>::infinity();
        float u_max = -std::numeric_limits<float>::infinity();
        float v_min = std::numeric_limits<float>::infinity();
        float v_max = -std::numeric_limits<float>::infinity();
        float h_min = std::numeric_limits<float>::infinity();
        float h_max = -std::numeric_limits<float>::infinity();
        for (int ix = 0; ix < 2; ++ix) {
            for (int iy = 0; iy < 2; ++iy) {
                for (int iz = 0; iz < 2; ++iz) {
                    const float c[3] = {
                        ix ? r.bbox_max[0] : r.bbox_min[0],
                        iy ? r.bbox_max[1] : r.bbox_min[1],
                        iz ? r.bbox_max[2] : r.bbox_min[2]
                    };
                    u_min = std::min(u_min, dotVec(c, g.right));
                    u_max = std::max(u_max, dotVec(c, g.right));
                    v_min = std::min(v_min, dotVec(c, g.forward));
                    v_max = std::max(v_max, dotVec(c, g.forward));
                    h_min = std::min(h_min, dotVec(c, g.up));
                    h_max = std::max(h_max, dotVec(c, g.up));
                }
            }
        }
        if (!std::isfinite(u_min) || !std::isfinite(v_min) || !std::isfinite(h_min)) return finishEmpty();

        const float span_u = std::max(1.0f, u_max - u_min);
        const float span_v = std::max(1.0f, v_max - v_min);
        g.cell_size = std::max(2.5f, std::max(span_u, span_v) / 64.0f);
        g.width = std::max<int32_t>(1, std::min<int32_t>(64, static_cast<int32_t>(std::ceil(span_u / g.cell_size))));
        g.height = std::max<int32_t>(1, std::min<int32_t>(64, static_cast<int32_t>(std::ceil(span_v / g.cell_size))));
        g.origin_u = u_min;
        g.origin_v = v_min;
        g.max_step_dh = std::max(2.2f, std::min(4.0f, g.cell_size * 1.05f));
        g.h_min = h_min;
        g.h_max = h_max;

        const size_t total = static_cast<size_t>(g.width * g.height);
        g.walkable.assign(total, 0u);
        g.floor_h.assign(total, 0.0f);
        g.bfs_queue.clear();
        g.bfs_head = 0;
        g.bfs_dir = 0;
        g.seed_phase = 0;
        g.seed_cursor = 0;
        g.fallback_has_best = false;
        g.fallback_bx = 0;
        g.fallback_by = 0;
        g.fallback_bh = 0.0f;
        g.stage = ShipRoomGrid::GridStage::Seeding;
    }

    auto trySeed = [&](const float pt[3], float max_delta) -> bool {
        const int32_t gx = gridWorldToX(g, pt);
        const int32_t gy = gridWorldToY(g, pt);
        if (!gridInBounds(g, gx, gy)) return true;
        const size_t idx = static_cast<size_t>(gy * g.width + gx);
        if (g.walkable[idx] != 0u) return true;
        if (budget && !budget->spend(60u)) return false;
        float cu, cv, fh = 0.0f;
        gridCellCenter(g, gx, gy, cu, cv);
        const float h = dotVec(pt, g.up);
        if (gridSampleFloorForRoom(nav.ship, r.room_id, g, cu, cv, h, max_delta, fh)) {
            g.walkable[idx] = 1u;
            g.floor_h[idx] = fh;
            g.bfs_queue.push_back({ gx, gy });
        }
        return true;
    };

    if (g.stage == ShipRoomGrid::GridStage::Seeding) {
        if (g.seed_phase == 0u) {
            while (g.seed_cursor < nav.spots.size()) {
                const auto& sp = nav.spots[g.seed_cursor];
                if (sp.room_id == r.room_id) {
                    if (!trySeed(sp.pos, 8.0f)) return nullptr;
                }
                ++g.seed_cursor;
            }
            g.seed_phase = 1u;
            g.seed_cursor = 0u;
        }
        if (g.seed_phase == 1u) {
            while (g.seed_cursor < nav.edges.size() * 2u) {
                const auto& e = nav.edges[g.seed_cursor / 2u];
                const bool is_from = ((g.seed_cursor & 1u) == 0u);
                if (is_from && e.from_room == r.room_id) {
                    if (!trySeed(e.p0, 8.0f)) return nullptr;
                } else if (!is_from && e.to_room == r.room_id) {
                    if (!trySeed(e.p1, 8.0f)) return nullptr;
                }
                ++g.seed_cursor;
            }
            if (!g.bfs_queue.empty()) {
                g.stage = ShipRoomGrid::GridStage::Flooding;
            } else {
                g.seed_phase = 2u;
                g.seed_cursor = 0u;
            }
        }
        if (g.stage == ShipRoomGrid::GridStage::Seeding && g.seed_phase == 2u) {
            const float span_h = std::max(1.0f, g.h_max - g.h_min);
            const float bands[2] = { g.h_min + span_h * 0.15f, g.h_min + span_h * 0.5f };
            while (g.seed_cursor < 162u) {
                if (budget && !budget->spend(60u)) return nullptr;
                const uint32_t band = g.seed_cursor / 81u;
                const uint32_t rem = g.seed_cursor % 81u;
                const int iy = static_cast<int>(rem / 9u);
                const int ix = static_cast<int>(rem % 9u);
                const int32_t gy = (iy * std::max(0, g.height - 1)) / 8;
                const int32_t gx = (ix * std::max(0, g.width - 1)) / 8;
                float cu, cv, fh = 0.0f;
                gridCellCenter(g, gx, gy, cu, cv);
                if (gridSampleFloorForRoom(nav.ship, r.room_id, g, cu, cv, bands[band], span_h, fh)) {
                    if (!g.fallback_has_best || fh < g.fallback_bh) {
                        g.fallback_has_best = true;
                        g.fallback_bx = gx;
                        g.fallback_by = gy;
                        g.fallback_bh = fh;
                    }
                }
                ++g.seed_cursor;
            }
            if (g.fallback_has_best) {
                const size_t idx = static_cast<size_t>(g.fallback_by * g.width + g.fallback_bx);
                g.walkable[idx] = 1u;
                g.floor_h[idx] = g.fallback_bh;
                g.bfs_queue.push_back({ g.fallback_bx, g.fallback_by });
                g.stage = ShipRoomGrid::GridStage::Flooding;
            } else {
                return finishEmpty();
            }
        }
    }

    if (g.stage == ShipRoomGrid::GridStage::Flooding) {
        static constexpr int32_t kDx[4] = { 1, -1, 0, 0 };
        static constexpr int32_t kDy[4] = { 0, 0, 1, -1 };
        while (g.bfs_head < g.bfs_queue.size()) {
            const int32_t cx = g.bfs_queue[g.bfs_head].first;
            const int32_t cy = g.bfs_queue[g.bfs_head].second;
            const float cur_h = g.floor_h[static_cast<size_t>(cy * g.width + cx)];
            for (; g.bfs_dir < 4u; ++g.bfs_dir) {
                const int32_t nx = cx + kDx[g.bfs_dir];
                const int32_t ny = cy + kDy[g.bfs_dir];
                if (!gridInBounds(g, nx, ny)) continue;
                const size_t nidx = static_cast<size_t>(ny * g.width + nx);
                if (g.walkable[nidx] != 0u) continue;
                if (budget && !budget->spend(60u)) return nullptr;
                float nu, nv, nh = 0.0f;
                gridCellCenter(g, nx, ny, nu, nv);
                if (gridSampleFloorForRoom(nav.ship, r.room_id, g, nu, nv, cur_h, g.max_step_dh, nh)) {
                    g.walkable[nidx] = 1u;
                    g.floor_h[nidx] = nh;
                    g.bfs_queue.push_back({ nx, ny });
                }
            }
            g.bfs_dir = 0u;
            ++g.bfs_head;
        }
    }

    const size_t total = static_cast<size_t>(g.width * g.height);
    // Compute 8-neighbor wall clearance bands:
    // 0 = blocked/OOB, 1 = 8-adj to blocked/OOB, 2 = 8-adj to 1, 3 = deep interior (>= 2 cells from walls).
    static constexpr int32_t kDx8[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
    static constexpr int32_t kDy8[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };
    g.wall_dist.assign(total, 0u);
    for (int32_t y = 0; y < g.height; ++y) {
        for (int32_t x = 0; x < g.width; ++x) {
            const size_t idx = static_cast<size_t>(y * g.width + x);
            if (g.walkable[idx] == 0u) continue;
            bool edge = false;
            for (int d = 0; d < 8; ++d) {
                const int32_t nx = x + kDx8[d];
                const int32_t ny = y + kDy8[d];
                if (!gridInBounds(g, nx, ny) || g.walkable[static_cast<size_t>(ny * g.width + nx)] == 0u) {
                    edge = true;
                    break;
                }
            }
            if (edge) {
                g.walkable[idx] = 2u;
                g.wall_dist[idx] = 1u;
            } else {
                g.walkable[idx] = 1u;
                g.wall_dist[idx] = 3u;
            }
        }
    }
    for (int32_t y = 0; y < g.height; ++y) {
        for (int32_t x = 0; x < g.width; ++x) {
            const size_t idx = static_cast<size_t>(y * g.width + x);
            if (g.wall_dist[idx] != 3u) continue;
            for (int d = 0; d < 8; ++d) {
                const int32_t nx = x + kDx8[d];
                const int32_t ny = y + kDy8[d];
                if (gridInBounds(g, nx, ny) && g.wall_dist[static_cast<size_t>(ny * g.width + nx)] == 1u) {
                    g.wall_dist[idx] = 2u;
                    break;
                }
            }
        }
    }

    // Compute transit-only no-dwell mask:
    // 1 for any walkable cell within 5.0 ft of any edge endpoint touching this room,
    // or any 1-cell-wide walkable bottleneck whose opposite orthogonal neighbors are both blocked.
    g.no_dwell.assign(total, 0u);
    std::vector<float> edge_pts;
    for (const auto& e : nav.edges) {
        if (e.from_room == r.room_id) {
            edge_pts.push_back(e.p0[0]);
            edge_pts.push_back(e.p0[1]);
            edge_pts.push_back(e.p0[2]);
        }
        if (e.to_room == r.room_id) {
            edge_pts.push_back(e.p1[0]);
            edge_pts.push_back(e.p1[1]);
            edge_pts.push_back(e.p1[2]);
        }
    }
    auto isBlockedCell = [&](int32_t cx, int32_t cy) -> bool {
        return !gridInBounds(g, cx, cy) || g.walkable[static_cast<size_t>(cy * g.width + cx)] == 0u;
    };
    const size_t ep_count = edge_pts.size() / 3u;
    for (int32_t y = 0; y < g.height; ++y) {
        for (int32_t x = 0; x < g.width; ++x) {
            const size_t idx = static_cast<size_t>(y * g.width + x);
            if (g.walkable[idx] == 0u) continue;

            if ((isBlockedCell(x - 1, y) && isBlockedCell(x + 1, y)) ||
                (isBlockedCell(x, y - 1) && isBlockedCell(x, y + 1))) {
                g.no_dwell[idx] = 1u;
                continue;
            }

            if (ep_count == 0u) continue;
            float cu = 0.0f, cv = 0.0f;
            gridCellCenter(g, x, y, cu, cv);
            const float ch = g.floor_h[idx];
            for (size_t k = 0; k < ep_count; ++k) {
                const float ep[3] = { edge_pts[k * 3u], edge_pts[k * 3u + 1u], edge_pts[k * 3u + 2u] };
                const float eu = dotVec(ep, g.right);
                const float ev = dotVec(ep, g.forward);
                const float eh = dotVec(ep, g.up);
                const float du = cu - eu;
                const float dv = cv - ev;
                if (std::fabs(ch - eh) <= 6.0f && (du * du + dv * dv) <= 25.0f) {
                    g.no_dwell[idx] = 1u;
                    break;
                }
            }
        }
    }

    std::vector<std::pair<int32_t, int32_t>>().swap(g.bfs_queue);
    g.bfs_head = 0;
    g.bfs_dir = 0;
    g.has_floor_data = true;
    g.built = true;
    g.stage = ShipRoomGrid::GridStage::Ready;
    return &g;
}

const ShipRoomGrid* ShipNav::ensureRoomGrid(const ShipNavData& nav, uint32_t room_idx) {
    if (!nav.room_grids || room_idx >= nav.room_grids->size() || room_idx >= nav.rooms.size()) {
        return nullptr;
    }
    const ShipRoomGrid& g = (*nav.room_grids)[room_idx];
    if (g.built || g.stage == ShipRoomGrid::GridStage::Ready) return &g;
    if (nav.budgeted_grids) return nullptr;
    return stepRoomGrid(nav, room_idx, nullptr);
}

bool ShipNav::advanceRoomGrids(const ShipNavData& nav, const float* focus_pos, WorkBudget& budget) {
    if (!nav.room_grids || nav.room_grids->size() != nav.rooms.size()) return true;
    std::vector<std::pair<float, uint32_t>> pending;
    pending.reserve(nav.rooms.size());
    for (uint32_t i = 0; i < nav.rooms.size(); ++i) {
        const ShipRoomGrid& g = (*nav.room_grids)[i];
        if (g.built || g.stage == ShipRoomGrid::GridStage::Ready) continue;
        float d2 = static_cast<float>(i);
        if (focus_pos) {
            const ShipRoomNode& r = nav.rooms[i];
            d2 = 0.0f;
            for (int a = 0; a < 3; ++a) {
                if (focus_pos[a] < r.bbox_min[a]) {
                    const float d = r.bbox_min[a] - focus_pos[a];
                    d2 += d * d;
                } else if (focus_pos[a] > r.bbox_max[a]) {
                    const float d = focus_pos[a] - r.bbox_max[a];
                    d2 += d * d;
                }
            }
        }
        pending.push_back({ d2, i });
    }
    if (pending.empty()) return true;
    if (focus_pos) {
        std::sort(pending.begin(), pending.end(), [](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first < b.first;
            return a.second < b.second;
        });
    }
    bool all_done = true;
    for (const auto& item : pending) {
        if (budget.exhausted()) {
            all_done = false;
            break;
        }
        if (stepRoomGrid(nav, item.second, &budget) == nullptr) {
            all_done = false;
            break;
        }
    }
    return all_done;
}

bool ShipNav::isRoomGridReady(const ShipNavData& nav, uint32_t room_id) {
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    if (!nav.room_grids || it->second >= nav.room_grids->size()) return true;
    const ShipRoomGrid& g = (*nav.room_grids)[it->second];
    return g.built || g.stage == ShipRoomGrid::GridStage::Ready;
}

bool ShipNav::roomHasFloorGrid(const ShipNavData& nav, uint32_t room_id) {
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const ShipRoomGrid* g = ensureRoomGrid(nav, it->second);
    return g && g->has_floor_data;
}

bool ShipNav::isPointWalkableInRoom(const ShipNavData& nav, uint32_t room_id,
                                    const float pos[3], float max_dh_ft) {
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const ShipRoomGrid* g = ensureRoomGrid(nav, it->second);
    if (!g || !g->has_floor_data) return true;
    const int32_t gx = gridWorldToX(*g, pos);
    const int32_t gy = gridWorldToY(*g, pos);
    if (!gridInBounds(*g, gx, gy)) return false;
    const size_t idx = static_cast<size_t>(gy * g->width + gx);
    if (g->walkable[idx] == 0u) return false;
    const float h = dotVec(pos, g->up);
    return std::fabs(h - g->floor_h[idx]) <= max_dh_ft;
}

bool ShipNav::nearestWalkablePointInRoom(const ShipNavData& nav, uint32_t room_id,
                                         const float pos[3], float out_pos[3],
                                         int32_t max_radius_cells) {
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const ShipRoomGrid* g = ensureRoomGrid(nav, it->second);
    if (!g || !g->has_floor_data) return false;
    int32_t nx = 0, ny = 0;
    if (!gridNearestCell(*g, gridWorldToX(*g, pos), gridWorldToY(*g, pos), max_radius_cells, nx, ny)) {
        return false;
    }
    float u, v;
    gridCellCenter(*g, nx, ny, u, v);
    gridPosOf(*g, u, v, g->floor_h[static_cast<size_t>(ny * g->width + nx)], out_pos);
    return true;
}

bool ShipNav::pickWalkablePointInRoom(const ShipNavData& nav, uint32_t room_id,
                                      uint32_t seed, const float* avoid_near,
                                      float min_dist_ft, float out_pos[3]) {
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const ShipRoomGrid* g = ensureRoomGrid(nav, it->second);
    if (!g || !g->has_floor_data) return false;

    auto farFromStations = [&](const float p[3]) -> bool {
        for (const auto& sp : nav.spots) {
            if (sp.room_id != room_id || sp.spot_kind != kSpotStation) continue;
            if (vecDist(p, sp.pos) < 4.0f) return false;
        }
        return true;
    };

    std::vector<uint32_t> tier[6]; // 0: deep+far+clear, 1: mid+far+clear, 2: deep+clear, 3: mid+clear, 4: any+far+clear, 5: any
    const bool has_wd = (g->wall_dist.size() == g->walkable.size());
    for (int32_t y = 0; y < g->height; ++y) {
        for (int32_t x = 0; x < g->width; ++x) {
            const uint32_t idx = static_cast<uint32_t>(y * g->width + x);
            const uint8_t w = g->walkable[idx];
            if (w == 0u) continue;
            const uint8_t wd = has_wd ? g->wall_dist[idx] : (w == 1u ? 3u : 1u);
            float u, v, p[3];
            gridCellCenter(*g, x, y, u, v);
            gridPosOf(*g, u, v, g->floor_h[idx], p);
            const bool station_ok = farFromStations(p);
            const bool far_ok = (!avoid_near || vecDist(p, avoid_near) >= min_dist_ft);
            if (wd >= 3u && far_ok && station_ok) tier[0].push_back(idx);
            else if (wd >= 2u && far_ok && station_ok) tier[1].push_back(idx);
            else if (wd >= 3u && station_ok) tier[2].push_back(idx);
            else if (wd >= 2u && station_ok) tier[3].push_back(idx);
            else if (far_ok && station_ok) tier[4].push_back(idx);
            tier[5].push_back(idx);
        }
    }
    for (int t = 0; t < 6; ++t) {
        if (tier[t].empty()) continue;
        const uint32_t pick = tier[t][seed % tier[t].size()];
        const int32_t px = static_cast<int32_t>(pick % static_cast<uint32_t>(g->width));
        const int32_t py = static_cast<int32_t>(pick / static_cast<uint32_t>(g->width));
        float u, v;
        gridCellCenter(*g, px, py, u, v);
        gridPosOf(*g, u, v, g->floor_h[pick], out_pos);
        snapToShipFloor(nav.ship, out_pos, g->up, 2.0f, 3.0f);
        return true;
    }
    return false;
}

bool ShipNav::roomWallClearancePush(const ShipNavData& nav, uint32_t room_id,
                                    const float pos[3], float out_push[3]) {
    out_push[0] = out_push[1] = out_push[2] = 0.0f;
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const ShipRoomGrid* g = ensureRoomGrid(nav, it->second);
    if (!g || !g->has_floor_data || g->wall_dist.size() != g->walkable.size()) return false;
    const int32_t gx = gridWorldToX(*g, pos);
    const int32_t gy = gridWorldToY(*g, pos);
    if (!gridInBounds(*g, gx, gy)) return false;
    const size_t idx = static_cast<size_t>(gy * g->width + gx);
    if (g->wall_dist[idx] != 1u) return false;

    static constexpr int32_t kDx8[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
    static constexpr int32_t kDy8[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };
    float pu = 0.0f, pv = 0.0f;
    for (int d = 0; d < 8; ++d) {
        const int32_t nx = gx + kDx8[d];
        const int32_t ny = gy + kDy8[d];
        if (!gridInBounds(*g, nx, ny)) continue;
        const size_t nidx = static_cast<size_t>(ny * g->width + nx);
        const uint8_t nwd = g->wall_dist[nidx];
        if (nwd > 1u) {
            const float w = (nwd >= 3u) ? 1.5f : 1.0f;
            const float len = (d >= 4) ? 1.41421356f : 1.0f;
            pu += (static_cast<float>(kDx8[d]) / len) * w;
            pv += (static_cast<float>(kDy8[d]) / len) * w;
        }
    }
    const float plen = std::sqrt(pu * pu + pv * pv);
    if (plen <= 1.0e-4f) return false;
    pu /= plen;
    pv /= plen;
    out_push[0] = g->right[0] * pu + g->forward[0] * pv;
    out_push[1] = g->right[1] * pu + g->forward[1] * pv;
    out_push[2] = g->right[2] * pu + g->forward[2] * pv;
    return true;
}

// ---------------------------------------------------------------- OldPlan synthesis

bool ShipNav::synthesizeOldPlan(OsmShip ship,
                                const float bounds_hint[6],
                                std::vector<OsmWalkRoom>& out_rooms,
                                std::vector<OsmWalkEdge>& out_edges,
                                std::vector<OsmWalkSpot>& out_spots) {
    out_rooms.clear();
    out_edges.clear();
    out_spots.clear();
    if (!ship) return false;

    static constexpr float kUp[3] = { 0.0f, 0.0f, 1.0f };
    static constexpr float kStep = 8.0f;
    static constexpr float kHalfStep = 4.0f;

    const float min_x = bounds_hint ? bounds_hint[0] : -48.0f;
    const float min_y = bounds_hint ? bounds_hint[1] : -48.0f;
    const float max_x = bounds_hint ? bounds_hint[3] :  48.0f;
    const float max_y = bounds_hint ? bounds_hint[4] :  48.0f;

    std::vector<float> z_bands;
    if (bounds_hint && bounds_hint[5] > bounds_hint[2] + 4.0f) {
        for (float z = bounds_hint[2]; z <= bounds_hint[5]; z += 12.0f) z_bands.push_back(z);
    } else {
        z_bands = { 0.0f, 12.0f, -12.0f };
    }

    std::unordered_map<uint64_t, uint32_t> group_to_rid;
    std::unordered_map<uint32_t, size_t> room_map;
    struct SampleCell { uint32_t room_id; float x, y, z; float up[3]; };
    std::vector<SampleCell> cells;

    uint32_t next_synthetic_id = kOldPlanRoomIdBase;
    for (float pz : z_bands) {
        for (float y = min_y; y <= max_y; y += kStep) {
            for (float x = min_x; x <= max_x; x += kStep) {
                const float probe[3] = { x, y, pz };
                OsmFloorSample fs = {};
                if (!osm_ship_floor_sample(ship, probe, kUp, &fs) || !fs.has_floor) continue;

                // Deduplicate identical floor hits returned across different Z probe bands.
                bool dup = false;
                for (const auto& existing : cells) {
                    if (std::fabs(existing.x - x) < 1.0f &&
                        std::fabs(existing.y - y) < 1.0f &&
                        std::fabs(existing.z - fs.floor_z) < 2.0f) {
                        dup = true;
                        break;
                    }
                }
                if (dup) continue;

                float up[3];
                normalizeOrFallback(fs.normal, kUp, up);
                uint32_t rid = fs.room_id;
                if (rid < kOldPlanRoomIdBase) {
                    const std::string fname = fixedText(fs.room_name, sizeof(fs.room_name));
                    const uint32_t z_bucket = static_cast<uint32_t>(static_cast<int32_t>(std::lround(fs.floor_z * 0.5f)) + 1024);
                    const uint32_t n_bucket =
                        (static_cast<uint32_t>(static_cast<int32_t>(std::lround(up[0] * 4.0f)) + 8) & 0xFu) |
                        ((static_cast<uint32_t>(static_cast<int32_t>(std::lround(up[1] * 4.0f)) + 8) & 0xFu) << 4) |
                        ((static_cast<uint32_t>(static_cast<int32_t>(std::lround(up[2] * 4.0f)) + 8) & 0xFu) << 8);
                    const uint64_t key = (static_cast<uint64_t>(fnv1a32(fname)) << 32) ^
                                         (static_cast<uint64_t>(z_bucket) << 12) ^ n_bucket;
                    const auto git = group_to_rid.find(key);
                    if (git == group_to_rid.end()) {
                        rid = next_synthetic_id++;
                        group_to_rid[key] = rid;
                    } else {
                        rid = git->second;
                    }
                }

                auto it = room_map.find(rid);
                if (it == room_map.end()) {
                    OsmWalkRoom r = {};
                    r.room_id = rid;
                    if (fs.room_name[0] != '\0') {
                        std::memcpy(r.name, fs.room_name, sizeof(r.name));
                    } else {
                        const char* fallback = "Deck";
                        std::memcpy(r.name, fallback, std::strlen(fallback));
                    }
                    r.gravity_type = fs.in_gravity_well ?
                        static_cast<uint32_t>(GravityType::Artificial) :
                        static_cast<uint32_t>(GravityType::Zero);
                    std::memcpy(r.gravity_up, up, sizeof(r.gravity_up));
                    r.air = 1.0f;
                    r.light_state = 1u;
                    r.bbox_min[0] = x - kHalfStep; r.bbox_min[1] = y - kHalfStep; r.bbox_min[2] = fs.floor_z;
                    r.bbox_max[0] = x + kHalfStep; r.bbox_max[1] = y + kHalfStep;
                    r.bbox_max[2] = (fs.ceiling_z > fs.floor_z + 2.0f) ? fs.ceiling_z : (fs.floor_z + 9.0f);
                    room_map[rid] = out_rooms.size();
                    out_rooms.push_back(r);
                } else {
                    OsmWalkRoom& r = out_rooms[it->second];
                    r.bbox_min[0] = std::min(r.bbox_min[0], x - kHalfStep);
                    r.bbox_min[1] = std::min(r.bbox_min[1], y - kHalfStep);
                    r.bbox_min[2] = std::min(r.bbox_min[2], fs.floor_z);
                    r.bbox_max[0] = std::max(r.bbox_max[0], x + kHalfStep);
                    r.bbox_max[1] = std::max(r.bbox_max[1], y + kHalfStep);
                    r.bbox_max[2] = std::max(r.bbox_max[2], (fs.ceiling_z > fs.floor_z + 2.0f) ? fs.ceiling_z : (fs.floor_z + 9.0f));
                }
                cells.push_back({ rid, x, y, fs.floor_z, { up[0], up[1], up[2] } });
            }
        }
    }

    if (out_rooms.empty()) return false;

    // Build synthetic waypoint spots at each room center.
    uint32_t next_spot = 1u;
    for (const auto& r : out_rooms) {
        OsmWalkSpot sp = {};
        sp.spot_id = next_spot++;
        sp.spot_kind = kSpotWaypoint;
        sp.room_id = r.room_id;
        sp.pos[0] = 0.5f * (r.bbox_min[0] + r.bbox_max[0]);
        sp.pos[1] = 0.5f * (r.bbox_min[1] + r.bbox_max[1]);
        sp.pos[2] = (r.gravity_up[2] < -0.5f) ? r.bbox_max[2] : r.bbox_min[2];
        sp.facing[1] = 1.0f;
        std::memcpy(sp.gravity_up, r.gravity_up, sizeof(sp.gravity_up));
        out_spots.push_back(sp);
    }

    // Connect rooms that share adjacent floor cells (preserving gravity_up).
    uint32_t next_edge = 1u;
    std::unordered_map<uint64_t, bool> connected;
    for (size_t i = 0; i < cells.size(); ++i) {
        for (size_t j = i + 1; j < cells.size(); ++j) {
            if (cells[i].room_id == cells[j].room_id) continue;
            const float dx = cells[i].x - cells[j].x;
            const float dy = cells[i].y - cells[j].y;
            const float dz = cells[i].z - cells[j].z;
            if (dx * dx + dy * dy > (kStep * 1.15f) * (kStep * 1.15f) || std::fabs(dz) > 4.0f) continue;
            const uint32_t a = std::min(cells[i].room_id, cells[j].room_id);
            const uint32_t b = std::max(cells[i].room_id, cells[j].room_id);
            const uint64_t pair = (static_cast<uint64_t>(a) << 32) | b;
            if (connected.count(pair)) continue;
            connected[pair] = true;
            OsmWalkEdge e = {};
            e.edge_id = next_edge++;
            e.edge_kind = static_cast<uint32_t>(WalkEdgeKind::Walk);
            e.from_room = cells[i].room_id;
            e.to_room = cells[j].room_id;
            e.p0[0] = cells[i].x; e.p0[1] = cells[i].y; e.p0[2] = cells[i].z;
            e.p1[0] = cells[j].x; e.p1[1] = cells[j].y; e.p1[2] = cells[j].z;
            e.open = 1u;
            e.locked = 0u;
            std::memcpy(e.gravity_up, cells[j].up, sizeof(e.gravity_up));
            out_edges.push_back(e);
        }
    }
    return true;
}

// ---------------------------------------------------------------- Graph building

void ShipNav::rebuildAdjacency(ShipNavData& data) {
    data.room_index_by_id.clear();
    for (uint32_t i = 0; i < data.rooms.size(); ++i) {
        data.room_index_by_id[data.rooms[i].room_id] = i;
    }
    data.adj_edges.assign(data.rooms.size(), {});
    for (uint32_t ei = 0; ei < data.edges.size(); ++ei) {
        const ShipEdgeNode& e = data.edges[ei];
        const auto itA = data.room_index_by_id.find(e.from_room);
        const auto itB = data.room_index_by_id.find(e.to_room);
        if (itA != data.room_index_by_id.end()) data.adj_edges[itA->second].push_back(ei);
        if (itB != data.room_index_by_id.end() && itB->second != itA->second) {
            data.adj_edges[itB->second].push_back(ei);
        }
    }
}

void ShipNav::applyTaggedMarkers(ShipNavData& data, const std::vector<OsmTaggedPart>& tagged) {
    uint32_t next_spot_id = 0x80000000u;
    for (const auto& tp : tagged) {
        ParsedMarker pm;
        if (!parseMarkerGroup(tp.group, pm)) continue;

        if (pm.kind == ParsedMarker::CrewCount) {
            if (pm.has_crew_count && !data.has_crew_count_tag) {
                data.has_crew_count_tag = true;
                data.crew_count_tag = pm.crew_count;
            }
            continue;
        }

        const float mid[3] = {
            0.5f * (tp.min[0] + tp.max[0]),
            0.5f * (tp.min[1] + tp.max[1]),
            0.5f * (tp.min[2] + tp.max[2])
        };
        if (!isFiniteVec3(mid)) {
            ++data.skipped_stale_markers;
            continue;
        }

        const uint32_t rid = findContainingRoom(data, mid, 1.5f);
        if (!data.rooms.empty() && rid == 0u) {
            // Stale / deleted-room marker: skip cleanly without stalling nav.
            ++data.skipped_stale_markers;
            continue;
        }

        float room_up[3] = { 0.0f, 0.0f, 1.0f };
        const auto itR = data.room_index_by_id.find(rid);
        if (itR != data.room_index_by_id.end()) {
            std::memcpy(room_up, data.rooms[itR->second].gravity_up, sizeof(room_up));
        }

        // Project marker box center onto its floor face along room gravity_up so feet rest flush on the deck.
        const float half_ext[3] = {
            0.5f * std::fabs(tp.max[0] - tp.min[0]),
            0.5f * std::fabs(tp.max[1] - tp.min[1]),
            0.5f * std::fabs(tp.max[2] - tp.min[2])
        };
        const float floor_drop = std::fabs(room_up[0]) * half_ext[0] +
                                 std::fabs(room_up[1]) * half_ext[1] +
                                 std::fabs(room_up[2]) * half_ext[2];
        const float floor_pos[3] = {
            mid[0] - room_up[0] * floor_drop,
            mid[1] - room_up[1] * floor_drop,
            mid[2] - room_up[2] * floor_drop
        };

        if (pm.kind == ParsedMarker::Zone) {
            const uint32_t zone_rid = findContainingRoom(data, mid, 0.0f);
            ShipZoneMarker zm;
            zm.part_id = tp.part;
            zm.rule = pm.zone_rule;
            zm.pos[0] = floor_pos[0]; zm.pos[1] = floor_pos[1]; zm.pos[2] = floor_pos[2];
            zm.radius_ft = pm.radius_ft;
            zm.room_id = (zone_rid != 0u) ? zone_rid : rid;
            data.zones.push_back(zm);

            // Any zone marker placed inside a room scopes strictly to that room so rules never
            // bleed across bulkheads into neighboring rooms; only markers outside all rooms fall
            // back to radius matching.
            const bool strict_room = (pm.zone_rule == ZoneRule::Private || pm.zone_rule == ZoneRule::CrewOnly);
            for (auto& room : data.rooms) {
                bool applies = false;
                if (zone_rid != 0u) {
                    applies = (room.room_id == zone_rid);
                } else if (strict_room) {
                    applies = (vecDist(floor_pos, room.center) <= pm.radius_ft);
                } else {
                    applies = sphereIntersectsBox(floor_pos, pm.radius_ft, room.bbox_min, room.bbox_max);
                }
                if (!applies) continue;
                if (pm.zone_rule == ZoneRule::Private) room.is_private = true;
                else if (pm.zone_rule == ZoneRule::CrewOnly) room.is_crew_only = true;
                else if (pm.zone_rule == ZoneRule::Busy) room.is_busy = true;
                else if (pm.zone_rule == ZoneRule::Quiet) room.is_quiet = true;
                else if (pm.zone_rule == ZoneRule::Gather) room.is_gather_zone = true;
                else if (pm.zone_rule == ZoneRule::Meal) room.is_meal_zone = true;
                else if (pm.zone_rule == ZoneRule::Sleep) room.is_sleep_zone = true;
            }
            continue;
        }

        ShipSpotNode sp;
        sp.spot_id = next_spot_id++;
        sp.part_id = tp.part;
        sp.room_id = rid;
        sp.pos[0] = floor_pos[0]; sp.pos[1] = floor_pos[1]; sp.pos[2] = floor_pos[2];
        sp.from_marker = true;
        std::memcpy(sp.gravity_up, room_up, sizeof(sp.gravity_up));

        const float rad = pm.facing_deg * (kPi / 180.0f);
        const float hint[3] = { std::sin(rad), std::cos(rad), 0.0f };
        float right[3], fwd[3], up[3];
        buildTangentBasis(room_up, hint, right, fwd, up);
        std::memcpy(sp.facing, fwd, sizeof(sp.facing));

        if (pm.kind == ParsedMarker::Seat) {
            sp.spot_kind = kSpotSeat;
            sp.activity = pm.posture;
            sp.priority = pm.priority;
            sp.posture = 1u;
        } else if (pm.kind == ParsedMarker::Work) {
            sp.spot_kind = kSpotWork;
            sp.activity = pm.activity;
            sp.posture = (pm.stance == "kneel") ? 2u : 0u;
        } else if (pm.kind == ParsedMarker::Waypoint) {
            sp.spot_kind = kSpotWaypoint;
            sp.activity = "wp";
            sp.wp_role = pm.wp_role;
            sp.dwell_s = pm.dwell_s;
        }
        if (data.ship != 0u) {
            snapToShipFloor(data.ship, sp.pos, sp.gravity_up, 2.5f, 8.0f);
        }
        data.spots.push_back(std::move(sp));
    }
}

ShipNavData ShipNav::buildFromRaw(
    uint64_t design_id,
    OsmShip ship,
    const std::vector<OsmWalkRoom>& raw_rooms,
    const std::vector<OsmWalkEdge>& raw_edges,
    const std::vector<OsmWalkSpot>& raw_spots,
    const std::vector<OsmTaggedPart>& raw_tagged) {
    ShipNavData data;
    data.design_id = design_id;
    data.ship = ship;

    static constexpr float kDefaultUp[3] = { 0.0f, 0.0f, 1.0f };
    static constexpr float kDefaultFwd[3] = { 0.0f, 1.0f, 0.0f };

    data.rooms.reserve(raw_rooms.size());
    for (const auto& rr : raw_rooms) {
        ShipRoomNode r;
        r.room_id = rr.room_id;
        r.name = fixedText(rr.name, sizeof(rr.name));
        r.room_type = rr.room_type;
        r.access = rr.access;
        r.gravity_type = rr.gravity_type;
        normalizeOrFallback(rr.gravity_up, kDefaultUp, r.gravity_up);
        r.air = std::isfinite(rr.air) ? rr.air : 1.0f;
        r.light_state = rr.light_state;
        r.sunlit = rr.sunlit;
        std::memcpy(r.bbox_min, rr.bbox_min, sizeof(r.bbox_min));
        std::memcpy(r.bbox_max, rr.bbox_max, sizeof(r.bbox_max));
        for (int a = 0; a < 3; ++a) {
            r.center[a] = 0.5f * (r.bbox_min[a] + r.bbox_max[a]);
        }
        r.is_synthetic_old_plan = (rr.room_id >= kOldPlanRoomIdBase);
        if (r.is_synthetic_old_plan) data.is_old_plan = true;
        r.is_lift_room = (r.room_type == kPartLift);
        r.room_class = classifyRoom(r.name.c_str(), r.room_type, false, false);
        r.is_transporter_room = (r.room_class == RoomClass::Transporter);
        if (r.room_class == RoomClass::Bar) data.has_bar_room = true;
        data.rooms.push_back(std::move(r));
    }

    data.room_index_by_id.clear();
    for (uint32_t i = 0; i < data.rooms.size(); ++i) {
        data.room_index_by_id[data.rooms[i].room_id] = i;
    }

    data.edges.reserve(raw_edges.size());
    for (const auto& re : raw_edges) {
        ShipEdgeNode e;
        e.edge_id = re.edge_id;
        e.edge_kind = re.edge_kind;
        e.from_room = re.from_room;
        e.to_room = re.to_room;
        e.part_id = re.part_id;
        std::memcpy(e.p0, re.p0, sizeof(e.p0));
        std::memcpy(e.p1, re.p1, sizeof(e.p1));
        e.access = re.access;
        e.open = (re.open != 0u);
        e.locked = (re.locked != 0u);
        e.lift_id = re.lift_id;
        e.stop_index = re.stop_index;
        e.stop_name = fixedText(re.stop_name, sizeof(re.stop_name));
        normalizeOrFallback(re.gravity_up, kDefaultUp, e.gravity_up);
        std::memcpy(e.from_gravity_up, e.gravity_up, sizeof(e.from_gravity_up));
        e.length = vecDist(e.p0, e.p1);
        data.edges.push_back(std::move(e));
    }

    // Chain lift-stop edges sharing lift_id != 0 into direct deck-to-deck virtual lift links
    // so NPCs never path into room_type == LIFT rooms themselves.
    struct LiftAnchor {
        uint32_t deck_room = 0;
        float pos[3] = { 0.0f, 0.0f, 0.0f };
        float up[3] = { 0.0f, 0.0f, 1.0f };
        uint32_t stop_index = 0;
        bool open = true;
        bool locked = false;
    };
    auto isLiftRoomId = [&](uint32_t rid) -> bool {
        const auto it = data.room_index_by_id.find(rid);
        return it != data.room_index_by_id.end() && data.rooms[it->second].is_lift_room;
    };
    auto isNonLiftRoomId = [&](uint32_t rid) -> bool {
        const auto it = data.room_index_by_id.find(rid);
        return it != data.room_index_by_id.end() && !data.rooms[it->second].is_lift_room;
    };

    std::unordered_map<uint32_t, std::vector<LiftAnchor>> lift_anchors;
    for (const ShipEdgeNode& e : data.edges) {
        if (e.lift_id == 0u || e.edge_kind != static_cast<uint32_t>(WalkEdgeKind::Lift)) continue;
        LiftAnchor a;
        a.stop_index = e.stop_index;
        a.open = e.open;
        a.locked = e.locked;
        std::memcpy(a.up, e.gravity_up, sizeof(a.up));
        if (isLiftRoomId(e.from_room) && isNonLiftRoomId(e.to_room)) {
            a.deck_room = e.to_room;
            std::memcpy(a.pos, e.p1, sizeof(a.pos));
            lift_anchors[e.lift_id].push_back(a);
        } else if (isLiftRoomId(e.to_room) && isNonLiftRoomId(e.from_room)) {
            a.deck_room = e.from_room;
            std::memcpy(a.pos, e.p0, sizeof(a.pos));
            lift_anchors[e.lift_id].push_back(a);
        } else if (e.from_room != 0u && e.from_room == e.to_room && isNonLiftRoomId(e.from_room)) {
            a.deck_room = e.from_room;
            std::memcpy(a.pos, e.p0, sizeof(a.pos));
            lift_anchors[e.lift_id].push_back(a);
        }
    }

    uint32_t next_virtual_id = 0x70000000u;
    for (auto& kv : lift_anchors) {
        auto& anchors = kv.second;
        if (anchors.size() < 2u) continue;
        std::sort(anchors.begin(), anchors.end(), [](const LiftAnchor& x, const LiftAnchor& y) {
            return x.stop_index < y.stop_index;
        });
        const bool dedupe_by_room_pair = (anchors.size() > 16u);
        for (size_t a = 0; a < anchors.size(); ++a) {
            for (size_t b = a + 1; b < anchors.size(); ++b) {
                const LiftAnchor& ea = anchors[a];
                const LiftAnchor& eb = anchors[b];
                if (ea.deck_room == eb.deck_room) continue;
                bool exists = false;
                for (const ShipEdgeNode& ex : data.edges) {
                    if (ex.from_room == ea.deck_room && ex.to_room == eb.deck_room) {
                        if (dedupe_by_room_pair ||
                            (vecDist(ex.p0, ea.pos) < 1.0f && vecDist(ex.p1, eb.pos) < 1.0f)) {
                            exists = true;
                            break;
                        }
                    } else if (ex.from_room == eb.deck_room && ex.to_room == ea.deck_room) {
                        if (dedupe_by_room_pair ||
                            (vecDist(ex.p0, eb.pos) < 1.0f && vecDist(ex.p1, ea.pos) < 1.0f)) {
                            exists = true;
                            break;
                        }
                    }
                }
                if (exists) continue;
                ShipEdgeNode link;
                link.edge_id = next_virtual_id++;
                link.edge_kind = static_cast<uint32_t>(WalkEdgeKind::Lift);
                link.from_room = ea.deck_room;
                link.to_room = eb.deck_room;
                std::memcpy(link.p0, ea.pos, sizeof(link.p0));
                std::memcpy(link.p1, eb.pos, sizeof(link.p1));
                link.open = ea.open && eb.open;
                link.locked = ea.locked || eb.locked;
                link.lift_id = kv.first;
                link.stop_index = eb.stop_index;
                std::memcpy(link.from_gravity_up, ea.up, sizeof(link.from_gravity_up));
                std::memcpy(link.gravity_up, eb.up, sizeof(link.gravity_up));
                if (ship != 0u) {
                    snapToShipFloor(ship, link.p0, link.from_gravity_up, 2.5f, 8.0f);
                    snapToShipFloor(ship, link.p1, link.gravity_up, 2.5f, 8.0f);
                }
                link.length = vecDist(link.p0, link.p1);
                data.edges.push_back(std::move(link));
            }
        }
    }

    rebuildAdjacency(data);
    data.room_grids = std::make_shared<std::vector<ShipRoomGrid>>(data.rooms.size());

    data.spots.reserve(raw_spots.size());
    for (const auto& rs : raw_spots) {
        ShipSpotNode sp;
        sp.spot_id = rs.spot_id;
        sp.spot_kind = rs.spot_kind;
        sp.room_id = rs.room_id;
        sp.part_id = rs.part_id;
        std::memcpy(sp.pos, rs.pos, sizeof(sp.pos));
        normalizeOrFallback(rs.facing, kDefaultFwd, sp.facing);
        normalizeOrFallback(rs.gravity_up, kDefaultUp, sp.gravity_up);
        if (ship != 0u) {
            snapToShipFloor(ship, sp.pos, sp.gravity_up, 2.5f, 8.0f);
        }
        sp.posture = rs.posture;
        sp.occupied = (rs.occupied != 0u);
        sp.berth_type = rs.berth_type;
        sp.flags = rs.flags;
        if (sp.spot_kind == kSpotBerth) ++data.berth_count;
        else if (isCitizenPostKind(sp.spot_kind)) ++data.citizen_post_count;
        else if (isTroopPostKind(sp.spot_kind)) ++data.troop_post_count;
        else if (isParkingSpotKind(sp.spot_kind)) ++data.parking_spot_count;
        data.spots.push_back(std::move(sp));
    }

    // Refine room classification with spot anchors.
    for (const auto& sp : data.spots) {
        const auto it = data.room_index_by_id.find(sp.room_id);
        if (it == data.room_index_by_id.end()) continue;
        ShipRoomNode& r = data.rooms[it->second];
        if (isParkingSpotKind(sp.spot_kind) && r.room_class == RoomClass::Unknown) {
            r.room_class = RoomClass::Hangar;
        }
    }

    applyTaggedMarkers(data, raw_tagged);
    computeRoomSuitability(data, 0u, nullptr, nullptr);
    return data;
}

namespace {

std::unordered_map<uint64_t, std::unordered_map<uint32_t, uint32_t>>& roomAirRevTable() {
    static std::unordered_map<uint64_t, std::unordered_map<uint32_t, uint32_t>> table;
    return table;
}

uint32_t nextRoomAirRev() {
    static uint32_t counter = 1u;
    return ++counter;
}

void recordRoomAirDiffs(uint64_t design_id, const ShipNavData& prev, const ShipNavData& next) {
    auto& table = roomAirRevTable();
    for (const auto& r : next.rooms) {
        const auto oit = prev.room_index_by_id.find(r.room_id);
        if (oit != prev.room_index_by_id.end() &&
            std::fabs(prev.rooms[oit->second].air - r.air) > 1e-4f) {
            table[design_id][r.room_id] = nextRoomAirRev();
        }
    }
}

} // namespace

uint32_t getRoomAirRevision(uint64_t design_id, uint32_t room_id) {
    const auto& table = roomAirRevTable();
    const auto dit = table.find(design_id);
    if (dit == table.end()) return 0u;
    const auto rit = dit->second.find(room_id);
    return (rit == dit->second.end()) ? 0u : rit->second;
}

const ShipNavData* ShipNav::getOrBuild(OsmShip ship, uint64_t design_id,
                                       bool force_rebuild, const float bounds_hint[6],
                                       double now_s) {
    if (design_id != 0 && !force_rebuild) {
        const auto it = m_cache.find(design_id);
        if (it != m_cache.end()) {
            const bool empty_or_old = it->second.rooms.empty() || it->second.is_old_plan;
            CacheMeta& meta = m_cacheMeta[design_id];
            const bool time_due = (now_s >= 0.0)
                                      ? (now_s < meta.last_probe_s || (now_s - meta.last_probe_s) >= 1.0)
                                      : empty_or_old;
            if (!time_due || ship == 0u) {
                return &it->second;
            }
            if (now_s >= 0.0) meta.last_probe_s = now_s;
            const uint32_t rc = std::min<uint32_t>(osm_ship_walk_rooms(ship, nullptr, sizeof(OsmWalkRoom), 0), kMaxRooms);
            const uint32_t ec = std::min<uint32_t>(osm_ship_walk_edges(ship, nullptr, sizeof(OsmWalkEdge), 0), kMaxEdges);
            const uint32_t sc = std::min<uint32_t>(osm_ship_walk_spots(ship, nullptr, sizeof(OsmWalkSpot), 0), kMaxSpots);
            const uint32_t tc = std::min<uint32_t>(osm_parts_tagged(ship, kNpcMarkerPrefix, nullptr, sizeof(OsmTaggedPart), 0), kMaxTagged);
            if (rc == meta.raw_rooms && ec == meta.raw_edges && sc == meta.raw_spots && tc == meta.raw_tagged) {
                if (!it->second.rooms.empty()) {
                    return &it->second;
                }
                // Still empty from walk rooms: re-try OldPlan synthesis only if floor sampler exists.
                std::vector<OsmWalkRoom> synth_rooms;
                std::vector<OsmWalkEdge> synth_edges;
                std::vector<OsmWalkSpot> synth_spots;
                if (!synthesizeOldPlan(ship, bounds_hint, synth_rooms, synth_edges, synth_spots)) {
                    return &it->second;
                }
            }
        }
    }

    std::vector<OsmWalkRoom> raw_rooms;
    std::vector<OsmWalkEdge> raw_edges;
    std::vector<OsmWalkSpot> raw_spots;
    std::vector<OsmTaggedPart> raw_tagged;

    boundedWalkRooms(ship, raw_rooms);
    boundedWalkEdges(ship, raw_edges);
    boundedWalkSpots(ship, raw_spots);
    boundedTaggedParts(ship, raw_tagged);

    const uint32_t host_room_count = static_cast<uint32_t>(raw_rooms.size());
    const uint32_t host_edge_count = static_cast<uint32_t>(raw_edges.size());
    const uint32_t host_spot_count = static_cast<uint32_t>(raw_spots.size());
    const uint32_t host_tag_count = static_cast<uint32_t>(raw_tagged.size());

    bool synthesized = false;
    if (raw_rooms.empty()) {
        synthesized = synthesizeOldPlan(ship, bounds_hint, raw_rooms, raw_edges, raw_spots);
    }

    ShipNavData built = buildFromRaw(design_id, ship, raw_rooms, raw_edges, raw_spots, raw_tagged);
    if (synthesized) built.is_old_plan = true;
    built.budgeted_grids = m_budgetedGrids;

    if (ship != 0u) {
        uint32_t ship_flags = 0u;
        std::vector<OsmStation> raw_stations;
        std::vector<OsmSystem> raw_systems;
#if !defined(__wasm__)
        if (osm_host && osm_host->ship_state)
#endif
        {
            OsmShipState st = {};
            if (osm_ship_state(ship, &st) && (st.has & OSM_HAS_CREW_META) != 0u) {
                ship_flags = st.ship_flags;
            }
        }
#if !defined(__wasm__)
        if (osm_host && osm_host->stations)
#endif
        {
            const uint32_t rep = osm_stations(ship, nullptr, sizeof(OsmStation), 0);
            const uint32_t cnt = std::min<uint32_t>(rep, 256u);
            if (cnt > 0u) {
                raw_stations.resize(cnt);
                const uint32_t got = osm_stations(ship, raw_stations.data(), sizeof(OsmStation), cnt);
                raw_stations.resize(std::min<uint32_t>(got, cnt));
            }
        }
#if !defined(__wasm__)
        if (osm_host && osm_host->systems)
#endif
        {
            const uint32_t rep = osm_systems(ship, nullptr, sizeof(OsmSystem), 0);
            const uint32_t cnt = std::min<uint32_t>(rep, 256u);
            if (cnt > 0u) {
                raw_systems.resize(cnt);
                const uint32_t got = osm_systems(ship, raw_systems.data(), sizeof(OsmSystem), cnt);
                raw_systems.resize(std::min<uint32_t>(got, cnt));
            }
        }
        if (ship_flags != 0u || !raw_stations.empty() || !raw_systems.empty()) {
            computeRoomSuitability(built, ship_flags,
                                   raw_stations.empty() ? nullptr : &raw_stations,
                                   raw_systems.empty() ? nullptr : &raw_systems);
        }
    }

    if (design_id == 0) {
        built.revision = m_transient.revision + 1u;
        built.air_revision = m_transient.air_revision + 1u;
        recordRoomAirDiffs(0u, m_transient, built);
        m_transient = std::move(built);
        return &m_transient;
    }
    const auto old_it = m_cache.find(design_id);
    if (old_it != m_cache.end()) {
        built.revision = old_it->second.revision + 1u;
        built.air_revision = old_it->second.air_revision + 1u;
        built.budgeted_grids = old_it->second.budgeted_grids;
        recordRoomAirDiffs(design_id, old_it->second, built);
    }
    CacheMeta& meta = m_cacheMeta[design_id];
    meta.last_probe_s = (now_s >= 0.0) ? now_s : 0.0;
    meta.raw_rooms = host_room_count;
    meta.raw_edges = host_edge_count;
    meta.raw_spots = host_spot_count;
    meta.raw_tagged = host_tag_count;
    auto res = m_cache.insert_or_assign(design_id, std::move(built));
    return &res.first->second;
}

bool ShipNav::updateRoomAir(uint64_t design_id, uint32_t room_id, float air) {
    const auto it = m_cache.find(design_id);
    if (it == m_cache.end()) return false;
    const auto rit = it->second.room_index_by_id.find(room_id);
    if (rit == it->second.room_index_by_id.end()) return false;
    it->second.rooms[rit->second].air = std::max(0.0f, std::min(2.0f, air));
    ++it->second.revision;
    ++it->second.air_revision;
    roomAirRevTable()[design_id][room_id] = nextRoomAirRev();
    return true;
}

bool ShipNav::refreshLiveRoomConditions(OsmShip ship, uint64_t design_id) {
    if (!ship) return false;
    ShipNavData* data = nullptr;
    if (design_id == 0u) {
        if (m_transient.rooms.empty()) return false;
        data = &m_transient;
    } else {
        const auto it = m_cache.find(design_id);
        if (it == m_cache.end()) return false;
        data = &it->second;
    }
#if !defined(__wasm__)
    if (!osm_host || !osm_host->ship_walk_rooms) return false;
#endif
    std::vector<OsmWalkRoom> raw_rooms;
    boundedWalkRooms(ship, raw_rooms);
    if (raw_rooms.empty()) return false;

    static constexpr float kDefaultUp[3] = { 0.0f, 0.0f, 1.0f };
    bool any_changed = false;
    for (const auto& rr : raw_rooms) {
        const auto rit = data->room_index_by_id.find(rr.room_id);
        if (rit == data->room_index_by_id.end() || rit->second >= data->rooms.size()) continue;
        ShipRoomNode& room = data->rooms[rit->second];

        const float next_air = std::isfinite(rr.air)
            ? std::max(0.0f, std::min(2.0f, rr.air))
            : room.air;
        float next_up[3];
        normalizeOrFallback(rr.gravity_up, kDefaultUp, next_up);

        const bool air_changed = (std::fabs(room.air - next_air) > 0.01f);
        const bool grav_type_changed = (room.gravity_type != rr.gravity_type);
        const bool light_changed = (room.light_state != rr.light_state);
        const bool grav_up_changed =
            (std::fabs(room.gravity_up[0] - next_up[0]) > 0.01f) ||
            (std::fabs(room.gravity_up[1] - next_up[1]) > 0.01f) ||
            (std::fabs(room.gravity_up[2] - next_up[2]) > 0.01f);

        if (air_changed || grav_type_changed || light_changed || grav_up_changed) {
            room.air = next_air;
            room.gravity_type = rr.gravity_type;
            room.light_state = rr.light_state;
            std::memcpy(room.gravity_up, next_up, sizeof(room.gravity_up));
            if (air_changed) {
                roomAirRevTable()[design_id][rr.room_id] = nextRoomAirRev();
            }
            any_changed = true;
        }
    }
    if (any_changed) {
        ++data->air_revision;
    }
    return any_changed;
}

bool ShipNav::updateEdgeState(uint64_t design_id, uint32_t edge_id, bool open, bool locked) {
    const auto it = m_cache.find(design_id);
    if (it == m_cache.end()) return false;
    for (auto& e : it->second.edges) {
        if (e.edge_id == edge_id) {
            e.open = open;
            e.locked = locked;
            ++it->second.revision;
            return true;
        }
    }
    return false;
}

void ShipNav::invalidate(uint64_t design_id) {
    m_cache.erase(design_id);
    m_cacheMeta.erase(design_id);
    roomAirRevTable().erase(design_id);
}

void ShipNav::clear() {
    m_cache.clear();
    m_cacheMeta.clear();
    roomAirRevTable().clear();
}

// ---------------------------------------------------------------- Quiet-space scaling

uint32_t ShipNav::computeTargetNpcCount(const ShipNavData& nav,
                                        const OsmShipState& state,
                                        uint32_t roster_count,
                                        Density density,
                                        uint32_t nearby_moored_or_docked) {
    uint32_t public_rooms = 0;
    uint32_t busy_rooms = 0;
    uint32_t quiet_rooms = 0;
    for (const auto& r : nav.rooms) {
        if (r.is_private || r.is_lift_room || r.is_transporter_room) continue;
        ++public_rooms;
        if (r.is_busy) ++busy_rooms;
        if (r.is_quiet) ++quiet_rooms;
    }
    if (!nav.rooms.empty() && public_rooms == 0) {
        return 0u;
    }

    const bool has_on = (state.has & OSM_HAS_ON) != 0u;
    const bool has_meta = (state.has & OSM_HAS_CREW_META) != 0u;
    const bool powered = !has_on || (state.on & OSM_POWER_PLANT) != 0u;
    const uint32_t st = has_meta ? state.ship_structure : static_cast<uint32_t>(ShipStructure::Spaceship);
    const uint32_t crew_cap = has_meta ? state.crew_capacity : 0u;
    const uint32_t ship_flags = has_meta ? state.ship_flags : 0u;
    const uint32_t park_sc = has_meta ? state.park_spacecraft : 0u;
    const float cargo_used = has_meta ? state.cargo_used : 0.0f;
    const float repair_secs = has_meta ? state.repair_secs : 0.0f;

    // Derelict or powerless SC_Hull stays strictly empty.
    if (has_meta && st == static_cast<uint32_t>(ShipStructure::Hull)) {
        if (!powered || (crew_cap == 0u && roster_count == 0u && nav.berth_count == 0u)) {
            return 0u;
        }
    }

    const float mult = densityMultiplier(density);

    if (has_meta && isStation(nav, state)) {
        const bool has_bar = (ship_flags & OSM_SHIP_HAS_BAR) != 0u || nav.has_bar_room;
        const float base = 4.0f +
                           static_cast<float>(std::min<uint32_t>(public_rooms, 20u)) * 1.1f +
                           static_cast<float>(nav.citizen_post_count) * 1.5f +
                           static_cast<float>(nav.troop_post_count) * 1.2f +
                           static_cast<float>(nav.parking_spot_count) * 1.5f +
                           static_cast<float>(park_sc) * 1.0f +
                           (has_bar ? 4.0f : 0.0f) +
                           std::min(12.0f, cargo_used * 0.04f) +
                           ((repair_secs > 0.0f) ? 3.0f : 0.0f) +
                           static_cast<float>(nearby_moored_or_docked) * 3.0f +
                           static_cast<float>(busy_rooms) * 2.0f -
                           static_cast<float>(quiet_rooms) * 1.0f;
        const int scaled = static_cast<int>(std::lround(std::max(4.0f, base) * mult));
        return static_cast<uint32_t>(std::max(1, std::min(160, scaled)));
    }

    const uint32_t crew_basis = std::max(crew_cap, std::max(roster_count, nav.berth_count));
    if (crew_basis == 0u && nav.citizen_post_count == 0u && nav.troop_post_count == 0u) {
        return 0u;
    }

    // Small shuttle / 1-2 berth craft stays intimate (1..3 NPCs).
    if (crew_basis <= 2u && nav.berth_count <= 2u && public_rooms <= 4u) {
        switch (density) {
            case Density::Low:     return 1u;
            case Density::Medium:  return 2u;
            case Density::High:    return 2u;
            case Density::Crowded: return 3u;
        }
    }

    float base = static_cast<float>(crew_basis) * 0.85f +
                 static_cast<float>(public_rooms) * 0.7f +
                 static_cast<float>(busy_rooms) * 1.5f -
                 static_cast<float>(quiet_rooms) * 0.8f;
    if (base < 2.0f) base = 2.0f;
    const int scaled = static_cast<int>(std::lround(base * mult));
    return static_cast<uint32_t>(std::max(1, std::min(120, scaled)));
}

// ---------------------------------------------------------------- Hierarchical A*

namespace {

bool appendIntraRoomPath(const ShipNavData& nav,
                         uint32_t room_idx,
                         const float start_pos[3],
                         const float goal_pos[3],
                         const ShipWaypoint& goal_wp,
                         bool allow_portal_miss,
                         std::vector<ShipWaypoint>& out_path) {
    const ShipRoomGrid* g = ShipNav::ensureRoomGrid(nav, room_idx);
    if (!g || !g->has_floor_data) {
        out_path.push_back(goal_wp);
        return true;
    }

    int32_t sx = 0, sy = 0, gx = 0, gy = 0;
    const bool has_s = gridNearestCell(*g, gridWorldToX(*g, start_pos), gridWorldToY(*g, start_pos), 6, sx, sy);
    const bool has_g = gridNearestCell(*g, gridWorldToX(*g, goal_pos), gridWorldToY(*g, goal_pos), 6, gx, gy);
    if (!has_s || !has_g) {
        if (allow_portal_miss && vecDist(start_pos, goal_pos) < 4.5f) {
            out_path.push_back(goal_wp);
            return true;
        }
        return false;
    }

    if ((sx == gx && sy == gy) || gridLineClear(*g, sx, sy, gx, gy, 2u)) {
        ShipWaypoint wp = goal_wp;
        if (!allow_portal_miss) {
            const float dh = g->floor_h[static_cast<size_t>(gy * g->width + gx)] - dotVec(goal_pos, g->up);
            if (std::fabs(dh) <= 4.0f) {
                wp.pos[0] += g->up[0] * dh;
                wp.pos[1] += g->up[1] * dh;
                wp.pos[2] += g->up[2] * dh;
            }
        }
        out_path.push_back(wp);
        return true;
    }

    const int32_t w = g->width;
    const int32_t h = g->height;
    const size_t total = static_cast<size_t>(w * h);
    constexpr float kInf = 1.0e30f;
    std::vector<float> gscore(total, kInf);
    std::vector<int32_t> parent(total, -1);
    std::vector<uint8_t> closed(total, 0u);

    struct Node {
        float f;
        int32_t idx;
        bool operator>(const Node& o) const { return f > o.f; }
    };
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;

    auto heur = [&](int32_t x, int32_t y) -> float {
        const float dx = static_cast<float>(x - gx);
        const float dy = static_cast<float>(y - gy);
        return std::sqrt(dx * dx + dy * dy) * g->cell_size;
    };

    const int32_t sidx = sy * w + sx;
    const int32_t gidx = gy * w + gx;
    gscore[static_cast<size_t>(sidx)] = 0.0f;
    open.push({ heur(sx, sy), sidx });

    static constexpr int32_t kDx[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
    static constexpr int32_t kDy[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };
    static constexpr float kStepScale[8] = {
        1.0f, 1.0f, 1.0f, 1.0f,
        1.41421356f, 1.41421356f, 1.41421356f, 1.41421356f
    };

    while (!open.empty()) {
        const Node cur = open.top();
        open.pop();
        if (closed[static_cast<size_t>(cur.idx)]) continue;
        if (cur.idx == gidx) break;
        closed[static_cast<size_t>(cur.idx)] = 1u;

        const int32_t cx = cur.idx % w;
        const int32_t cy = cur.idx / w;
        const float ch = g->floor_h[static_cast<size_t>(cur.idx)];
        for (int d = 0; d < 8; ++d) {
            const int32_t nx = cx + kDx[d];
            const int32_t ny = cy + kDy[d];
            if (!gridInBounds(*g, nx, ny)) continue;
            const int32_t nidx = ny * w + nx;
            if (closed[static_cast<size_t>(nidx)] || g->walkable[static_cast<size_t>(nidx)] == 0u) continue;
            if (d >= 4) {
                // Prevent cutting corners diagonally through blocked cells.
                if (g->walkable[static_cast<size_t>(cy * w + nx)] == 0u ||
                    g->walkable[static_cast<size_t>(ny * w + cx)] == 0u) {
                    continue;
                }
            }
            const float nh = g->floor_h[static_cast<size_t>(nidx)];
            if (std::fabs(nh - ch) > g->max_step_dh) continue;
            float wall_pen = 0.0f;
            if (g->wall_dist.size() == g->walkable.size()) {
                const uint8_t wd = g->wall_dist[static_cast<size_t>(nidx)];
                if (wd == 1u) wall_pen = 2.5f * g->cell_size;
                else if (wd == 2u) wall_pen = 0.45f * g->cell_size;
            } else if (g->walkable[static_cast<size_t>(nidx)] == 2u) {
                wall_pen = 2.5f * g->cell_size;
            }
            const float ng = gscore[static_cast<size_t>(cur.idx)] + kStepScale[d] * g->cell_size + wall_pen;
            if (ng < gscore[static_cast<size_t>(nidx)]) {
                gscore[static_cast<size_t>(nidx)] = ng;
                parent[static_cast<size_t>(nidx)] = cur.idx;
                open.push({ ng + heur(nx, ny), nidx });
            }
        }
    }

    if (parent[static_cast<size_t>(gidx)] < 0) return false;

    std::vector<std::pair<int32_t, int32_t>> raw;
    for (int32_t idx = gidx; idx != -1; idx = parent[static_cast<size_t>(idx)]) {
        raw.push_back({ idx % w, idx / w });
    }
    std::reverse(raw.begin(), raw.end());

    // String-pull waypoints using gridLineClear (min_wall_dist = 2) so paths curve cleanly around walls & pillars.
    size_t anchor = 0;
    while (anchor + 1 < raw.size()) {
        size_t farthest = anchor + 1;
        for (size_t cand = raw.size() - 1; cand > anchor + 1; --cand) {
            if (gridLineClear(*g, raw[anchor].first, raw[anchor].second, raw[cand].first, raw[cand].second, 2u)) {
                farthest = cand;
                break;
            }
        }
        if (farthest + 1 < raw.size()) {
            const int32_t wx = raw[farthest].first;
            const int32_t wy = raw[farthest].second;
            float u, v;
            gridCellCenter(*g, wx, wy, u, v);
            ShipWaypoint mid;
            mid.room_id = nav.rooms[room_idx].room_id;
            gridPosOf(*g, u, v, g->floor_h[static_cast<size_t>(wy * w + wx)], mid.pos);
            std::memcpy(mid.gravity_up, g->up, sizeof(mid.gravity_up));
            out_path.push_back(mid);
        }
        anchor = farthest;
    }

    ShipWaypoint wp = goal_wp;
    if (!allow_portal_miss) {
        const float dh = g->floor_h[static_cast<size_t>(gidx)] - dotVec(goal_pos, g->up);
        if (std::fabs(dh) <= 4.0f) {
            wp.pos[0] += g->up[0] * dh;
            wp.pos[1] += g->up[1] * dh;
            wp.pos[2] += g->up[2] * dh;
        }
    }
    out_path.push_back(wp);
    return true;
}

} // namespace

bool ShipNav::findPath(const ShipNavData& nav,
                       uint32_t start_room_id, const float start_pos[3],
                       uint32_t goal_room_id, const float goal_pos[3],
                       std::vector<ShipWaypoint>& out_path,
                       bool respect_private) {
    out_path.clear();
    const auto itStart = nav.room_index_by_id.find(start_room_id);
    const auto itGoal = nav.room_index_by_id.find(goal_room_id);
    if (itStart == nav.room_index_by_id.end() || itGoal == nav.room_index_by_id.end()) {
        return false;
    }
    const uint32_t start_idx = itStart->second;
    const uint32_t goal_idx = itGoal->second;

    if (start_idx == goal_idx) {
        ShipWaypoint wp;
        wp.room_id = goal_room_id;
        std::memcpy(wp.pos, goal_pos, sizeof(wp.pos));
        std::memcpy(wp.gravity_up, nav.rooms[goal_idx].gravity_up, sizeof(wp.gravity_up));
        return appendIntraRoomPath(nav, goal_idx, start_pos, goal_pos, wp, false, out_path);
    }

    const size_t n = nav.rooms.size();
    constexpr float kInf = 1.0e30f;
    std::vector<float> g_score(n, kInf);
    std::vector<int32_t> parent_room(n, -1);
    std::vector<int32_t> parent_edge(n, -1);
    std::vector<uint8_t> closed(n, 0);

    struct PQItem {
        float f;
        uint32_t room_idx;
        bool operator>(const PQItem& o) const { return f > o.f; }
    };
    std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> open;

    g_score[start_idx] = 0.0f;
    open.push({ 0.02f * vecDist(start_pos, goal_pos), start_idx });

    while (!open.empty()) {
        const PQItem cur = open.top();
        open.pop();
        if (closed[cur.room_idx]) continue;
        if (cur.room_idx == goal_idx) break;
        closed[cur.room_idx] = 1u;

        const uint32_t cur_rid = nav.rooms[cur.room_idx].room_id;
        for (uint32_t ei : nav.adj_edges[cur.room_idx]) {
            const ShipEdgeNode& e = nav.edges[ei];
            if (e.locked) continue;

            uint32_t next_rid = (e.from_room == cur_rid) ? e.to_room : e.from_room;
            const auto itNext = nav.room_index_by_id.find(next_rid);
            if (itNext == nav.room_index_by_id.end()) continue;
            const uint32_t next_idx = itNext->second;
            if (closed[next_idx]) continue;
            if (nav.rooms[next_idx].is_lift_room) continue;
            if (respect_private && nav.rooms[next_idx].is_private && next_idx != goal_idx) continue;

            float step = 0.0f;
            if (e.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Lift)) {
                step = 4.0f + 0.05f * std::min(e.length, 100.0f);
            } else {
                float kind_penalty = 0.0f;
                if (e.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Stair)) kind_penalty = 0.5f;
                else if (e.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Ladder)) kind_penalty = 2.0f;
                step = std::max(0.5f, e.length) + kind_penalty +
                       0.25f * vecDist(nav.rooms[cur.room_idx].center, nav.rooms[next_idx].center);
            }
            const float ng = g_score[cur.room_idx] + step;
            if (ng < g_score[next_idx]) {
                g_score[next_idx] = ng;
                parent_room[next_idx] = static_cast<int32_t>(cur.room_idx);
                parent_edge[next_idx] = static_cast<int32_t>(ei);
                const float h = 0.02f * vecDist(nav.rooms[next_idx].center, goal_pos);
                open.push({ ng + h, next_idx });
            }
        }
    }

    if (parent_room[goal_idx] < 0) return false;

    std::vector<uint32_t> rev_edges;
    std::vector<uint32_t> rev_rooms;
    for (int32_t r = static_cast<int32_t>(goal_idx); r != static_cast<int32_t>(start_idx); r = parent_room[r]) {
        rev_rooms.push_back(static_cast<uint32_t>(r));
        rev_edges.push_back(static_cast<uint32_t>(parent_edge[r]));
    }
    std::reverse(rev_rooms.begin(), rev_rooms.end());
    std::reverse(rev_edges.begin(), rev_edges.end());

    uint32_t prev_rid = start_room_id;
    uint32_t prev_idx = start_idx;
    float cur_pos[3] = { start_pos[0], start_pos[1], start_pos[2] };
    for (size_t i = 0; i < rev_edges.size(); ++i) {
        const ShipEdgeNode& e = nav.edges[rev_edges[i]];
        const ShipRoomNode& next_room = nav.rooms[rev_rooms[i]];
        const bool forward = (e.from_room == prev_rid);
        const float* enter_p = forward ? e.p0 : e.p1;
        const float* exit_p = forward ? e.p1 : e.p0;

        ShipWaypoint w0;
        w0.room_id = prev_rid;
        std::memcpy(w0.pos, enter_p, sizeof(w0.pos));
        if (e.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Lift)) {
            std::memcpy(w0.gravity_up, forward ? e.from_gravity_up : e.gravity_up, sizeof(w0.gravity_up));
            w0.transit_kind = 1u; // LiftEnter
        } else {
            std::memcpy(w0.gravity_up, nav.rooms[prev_idx].gravity_up, sizeof(w0.gravity_up));
        }
        w0.edge_id = e.edge_id;
        w0.edge_kind = e.edge_kind;
        w0.lift_id = e.lift_id;
        w0.stop_index = e.stop_index;
        appendIntraRoomPath(nav, prev_idx, cur_pos, enter_p, w0, true, out_path);

        ShipWaypoint w1;
        w1.room_id = next_room.room_id;
        std::memcpy(w1.pos, exit_p, sizeof(w1.pos));
        if (e.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Lift) || e.lift_id != 0u) {
            std::memcpy(w1.gravity_up, forward ? e.gravity_up : e.from_gravity_up, sizeof(w1.gravity_up));
            if (e.edge_kind == static_cast<uint32_t>(WalkEdgeKind::Lift)) {
                w1.transit_kind = 2u; // LiftExit
            }
        } else {
            std::memcpy(w1.gravity_up, next_room.gravity_up, sizeof(w1.gravity_up));
        }
        w1.edge_id = e.edge_id;
        w1.edge_kind = e.edge_kind;
        w1.lift_id = e.lift_id;
        w1.stop_index = e.stop_index;
        out_path.push_back(w1);

        prev_rid = next_room.room_id;
        prev_idx = rev_rooms[i];
        cur_pos[0] = exit_p[0]; cur_pos[1] = exit_p[1]; cur_pos[2] = exit_p[2];
    }

    ShipWaypoint end_wp;
    end_wp.room_id = goal_room_id;
    std::memcpy(end_wp.pos, goal_pos, sizeof(end_wp.pos));
    std::memcpy(end_wp.gravity_up, nav.rooms[goal_idx].gravity_up, sizeof(end_wp.gravity_up));
    appendIntraRoomPath(nav, goal_idx, cur_pos, goal_pos, end_wp, true, out_path);
    return true;
}

namespace {

uint32_t mixSeed32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float minDistToOccupiedList(const float p[3], const std::vector<float>& occupied_xyz) {
    float best = 1.0e30f;
    const size_t n = occupied_xyz.size() / 3u;
    for (size_t i = 0; i < n; ++i) {
        const float q[3] = {
            occupied_xyz[i * 3u],
            occupied_xyz[i * 3u + 1u],
            occupied_xyz[i * 3u + 2u]
        };
        const float d = vecDist(p, q);
        if (d < best) best = d;
    }
    return best;
}

void computeRoomTangentBounds(const ShipRoomNode& r,
                              const float right[3],
                              const float fwd[3],
                              const float up[3],
                              float& u_min, float& u_max,
                              float& v_min, float& v_max,
                              float& h_min, float& h_max) {
    u_min = v_min = h_min = 1.0e30f;
    u_max = v_max = h_max = -1.0e30f;
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int iz = 0; iz < 2; ++iz) {
                const float c[3] = {
                    ix ? r.bbox_max[0] : r.bbox_min[0],
                    iy ? r.bbox_max[1] : r.bbox_min[1],
                    iz ? r.bbox_max[2] : r.bbox_min[2]
                };
                if (!isFiniteVec3(c)) continue;
                const float u = dotVec(c, right);
                const float v = dotVec(c, fwd);
                const float h = dotVec(c, up);
                u_min = std::min(u_min, u); u_max = std::max(u_max, u);
                v_min = std::min(v_min, v); v_max = std::max(v_max, v);
                h_min = std::min(h_min, h); h_max = std::max(h_max, h);
            }
        }
    }
    if (u_min > u_max) { u_min = u_max = 0.0f; }
    if (v_min > v_max) { v_min = v_max = 0.0f; }
    if (h_min > h_max) { h_min = h_max = 0.0f; }
}

bool isNearRoomEdgeEndpoint(const ShipNavData& nav, uint32_t room_id,
                            const float right[3], const float fwd[3], const float up[3],
                            const float pos[3], float radius_ft) {
    const float r2 = radius_ft * radius_ft;
    const float pu = dotVec(pos, right);
    const float pv = dotVec(pos, fwd);
    const float ph = dotVec(pos, up);
    for (const auto& e : nav.edges) {
        if (e.from_room == room_id) {
            const float du = pu - dotVec(e.p0, right);
            const float dv = pv - dotVec(e.p0, fwd);
            const float dh = std::fabs(ph - dotVec(e.p0, up));
            if (dh <= 6.0f && (du * du + dv * dv) <= r2) return true;
        }
        if (e.to_room == room_id) {
            const float du = pu - dotVec(e.p1, right);
            const float dv = pv - dotVec(e.p1, fwd);
            const float dh = std::fabs(ph - dotVec(e.p1, up));
            if (dh <= 6.0f && (du * du + dv * dv) <= r2) return true;
        }
    }
    return false;
}

void projectToTangentDir(const float delta[3], const float up[3],
                         const float fallback[3], float out[3]) {
    const float d = dotVec(delta, up);
    const float proj[3] = {
        delta[0] - up[0] * d,
        delta[1] - up[1] * d,
        delta[2] - up[2] * d
    };
    normalizeOrFallback(proj, fallback, out);
}

bool isWorkStationKind(uint32_t kind) {
    switch (kind) {
        case OSM_STATION_COMMAND:
        case OSM_STATION_HELM:
        case OSM_STATION_NAVIGATION:
        case OSM_STATION_SENSORS:
        case OSM_STATION_SHIELDS:
        case OSM_STATION_FIRE_CONTROL:
        case OSM_STATION_ENGINEER:
        case OSM_STATION_POWER_RELAY:
        case OSM_STATION_SURGERY:
        case OSM_STATION_TURRET:
            return true;
        default:
            return false;
    }
}

bool isWorkSystemKind(uint32_t kind) {
    switch (kind) {
        case OSM_SYSTEM_CONSOLE:
        case OSM_SYSTEM_DRIVE:
        case OSM_SYSTEM_VEHICLE_LAUNCH:
        case OSM_SYSTEM_LIFE_SUPPORT:
        case OSM_SYSTEM_POWER_PLANT:
        case OSM_SYSTEM_SENSORS:
        case OSM_SYSTEM_SHIELDS:
        case OSM_SYSTEM_SURGERY:
        case OSM_SYSTEM_TURRET:
        case OSM_SYSTEM_WEAPON:
        case OSM_SYSTEM_FTL:
        case OSM_SYSTEM_CAPACITOR:
        case OSM_SYSTEM_VEHICLE_LANDING:
            return true;
        default:
            return false;
    }
}

} // namespace

void ShipNav::computeRoomSuitability(ShipNavData& nav,
                                     uint32_t ship_flags,
                                     const std::vector<OsmStation>* stations,
                                     const std::vector<OsmSystem>* systems) {
    const size_t n = nav.rooms.size();
    nav.room_suitability.assign(n, RoomSuitability{});
    if (n == 0u) return;

    struct SpotTally {
        uint32_t marker_seats = 0;
        uint32_t vanilla_seats = 0;
        uint32_t marker_works = 0;
        uint32_t vanilla_works = 0;
        uint32_t berths = 0;
        uint32_t game_tables = 0;
        uint32_t citizen_posts = 0;
        uint32_t item_spots = 0;
        uint32_t station_spots = 0;
        uint32_t vehicle_bays = 0;
    };
    std::vector<SpotTally> tallies(n);

    for (const auto& sp : nav.spots) {
        const auto it = nav.room_index_by_id.find(sp.room_id);
        if (it == nav.room_index_by_id.end()) continue;
        SpotTally& t = tallies[it->second];
        if (sp.spot_kind == kSpotSeat) {
            if (sp.from_marker) ++t.marker_seats;
            else ++t.vanilla_seats;
        } else if (sp.spot_kind == kSpotWork) {
            if (sp.from_marker) ++t.marker_works;
            else ++t.vanilla_works;
        } else if (sp.spot_kind == kSpotBerth) {
            ++t.berths;
        } else if (sp.spot_kind == kSpotGameTable || sp.spot_kind == kPartGameTable) {
            ++t.game_tables;
        } else if (isCitizenPostKind(sp.spot_kind)) {
            ++t.citizen_posts;
        } else if (sp.spot_kind == kSpotItem) {
            ++t.item_spots;
        } else if (sp.spot_kind == kSpotStation) {
            ++t.station_spots;
        } else if (sp.spot_kind == kSpotVehicleBay || sp.spot_kind == kPartVehicleBay) {
            ++t.vehicle_bays;
        }
    }

    for (size_t i = 0; i < n; ++i) {
        ShipRoomNode& r = nav.rooms[i];
        RoomSuitability& s = nav.room_suitability[i];
        const SpotTally& t = tallies[i];

        s.room_id = r.room_id;
        s.berth_count = t.berths;
        s.seat_count = t.marker_seats + t.vanilla_seats;
        s.work_spot_count = t.marker_works + t.vanilla_works;

        // Tier 3 geometry measurements (arbitrary gravity_up tangent plane).
        float right[3], fwd[3], up[3];
        buildTangentBasis(r.gravity_up, nullptr, right, fwd, up);
        float u_min = 0.0f, u_max = 0.0f, v_min = 0.0f, v_max = 0.0f, h_min = 0.0f, h_max = 0.0f;
        computeRoomTangentBounds(r, right, fwd, up, u_min, u_max, v_min, v_max, h_min, h_max);
        const float span_u = std::max(0.0f, u_max - u_min);
        const float span_v = std::max(0.0f, v_max - v_min);
        const float min_dim = std::min(span_u, span_v);
        const float max_dim = std::max(span_u, span_v);
        const float aspect = (min_dim > 0.1f) ? (max_dim / min_dim) : 1.0f;

        bool has_grid = false;
        uint8_t max_wall_dist = 0u;
        if (nav.room_grids && i < nav.room_grids->size()) {
            const ShipRoomGrid& g = (*nav.room_grids)[i];
            if (g.built && g.has_floor_data && !g.walkable.empty()) {
                has_grid = true;
                uint32_t walk_cells = 0u;
                const bool has_wd = (g.wall_dist.size() == g.walkable.size());
                for (size_t k = 0; k < g.walkable.size(); ++k) {
                    if (g.walkable[k] == 0u) continue;
                    ++walk_cells;
                    if (has_wd && g.wall_dist[k] > max_wall_dist) {
                        max_wall_dist = g.wall_dist[k];
                    }
                }
                s.walkable_sqft = static_cast<float>(walk_cells) * g.cell_size * g.cell_size;
            }
        }
        if (!has_grid) {
            // Tier 3 intentionally uses bbox dimensions lazily before ShipRoomGrid is built
            // to preserve zero-stall ship load times (room grids populate on demand).
            s.walkable_sqft = span_u * span_v;
        }
        if (!std::isfinite(s.walkable_sqft) || s.walkable_sqft < 0.0f) {
            s.walkable_sqft = 0.0f;
        }

        const int32_t area_cap = static_cast<int32_t>(std::lround(s.walkable_sqft / 40.0f));
        const uint32_t clamped_cap = static_cast<uint32_t>(std::max<int32_t>(2, std::min<int32_t>(16, area_cap)));
        s.soft_capacity = clamped_cap + s.seat_count;

        const uint32_t degree = (i < nav.adj_edges.size()) ? static_cast<uint32_t>(nav.adj_edges[i].size()) : 0u;

        // Tier 1: Explicit author markers.
        if (r.is_private) {
            s.transit_only = true;
            s.gather_score = -10000.0f;
            s.meal_score = -10000.0f;
            s.sleep_score = -10000.0f;
            s.work_score = -10000.0f;
            continue;
        }

        const bool has_t1_override = r.is_gather_zone || r.is_meal_zone || r.is_sleep_zone ||
                                     r.is_busy || t.marker_seats > 0u || t.marker_works > 0u;
        if (r.is_gather_zone || r.is_busy) s.gather_score += 100.0f;
        if (r.is_meal_zone) s.meal_score += 100.0f;
        if (r.is_sleep_zone) s.sleep_score += 100.0f;
        if (r.is_quiet) {
            s.gather_score -= 50.0f;
            s.sleep_score += 20.0f;
        }
        if (t.marker_seats > 0u) {
            const float boost = 40.0f * static_cast<float>(t.marker_seats);
            s.meal_score += boost;
            s.gather_score += boost;
        }
        if (t.vanilla_seats > 0u) {
            const float boost = 20.0f * static_cast<float>(t.vanilla_seats);
            s.meal_score += boost;
            s.gather_score += boost;
        }
        if (t.marker_works > 0u) {
            s.work_score += 40.0f * static_cast<float>(t.marker_works);
        }
        if (t.vanilla_works > 0u) {
            s.work_score += 20.0f * static_cast<float>(t.vanilla_works);
        }

        // Tier 2: Real game furnishings, parts, stations, systems & ship flags.
        const bool has_t2_override = (t.berths > 0u || t.game_tables > 0u);
        if (t.game_tables > 0u) {
            const float boost = 80.0f * static_cast<float>(t.game_tables);
            s.gather_score += boost;
            s.meal_score += boost;
        }
        if (t.citizen_posts > 0u) {
            s.gather_score += 50.0f * static_cast<float>(t.citizen_posts);
        }
        if (t.berths > 0u) {
            s.sleep_score += 60.0f * static_cast<float>(t.berths);
        }
        if (t.item_spots > 0u) {
            const float boost = 25.0f * static_cast<float>(t.item_spots);
            if (s.seat_count > 0u || t.game_tables > 0u) {
                s.meal_score += boost;
            } else {
                s.work_score += boost;
            }
        }
        if ((ship_flags & OSM_SHIP_HAS_BAR) != 0u && r.room_class == RoomClass::Bar) {
            s.gather_score += 25.0f;
            s.meal_score += 25.0f;
        }
        if ((ship_flags & OSM_SHIP_HAS_PANTRY) != 0u &&
            (r.room_class == RoomClass::Mess || r.room_class == RoomClass::Bar)) {
            s.meal_score += 25.0f;
        }

        bool saw_station_or_sys_work = false;
        if (stations != nullptr) {
            for (const auto& st : *stations) {
                if (!isFiniteVec3(st.at)) continue;
                if (findContainingRoom(nav, st.at, 1.0f) != r.room_id) continue;
                if (st.kind == OSM_STATION_TRANSPORTER) {
                    r.is_transporter_room = true;
                    s.transit_only = true;
                } else if (isWorkStationKind(st.kind)) {
                    s.work_score += 45.0f;
                    s.gather_score -= 30.0f;
                    saw_station_or_sys_work = true;
                }
            }
        }
        if (systems != nullptr) {
            for (const auto& sys : *systems) {
                if (sys.placed == 0u || !isFiniteVec3(sys.at)) continue;
                if (findContainingRoom(nav, sys.at, 1.0f) != r.room_id) continue;
                if (sys.kind == OSM_SYSTEM_TRANSPORTER) {
                    r.is_transporter_room = true;
                    s.transit_only = true;
                } else if (isWorkSystemKind(sys.kind)) {
                    s.work_score += 45.0f;
                    s.gather_score -= 30.0f;
                    saw_station_or_sys_work = true;
                }
            }
        }
        if (!saw_station_or_sys_work) {
            if (t.station_spots > 0u) {
                s.work_score += 45.0f * static_cast<float>(t.station_spots);
                s.gather_score -= 30.0f * static_cast<float>(t.station_spots);
            }
            if (t.vehicle_bays > 0u) {
                s.work_score += 45.0f * static_cast<float>(t.vehicle_bays);
                s.gather_score -= 30.0f * static_cast<float>(t.vehicle_bays);
            }
        }

        if (r.is_transporter_room || r.is_lift_room) {
            s.transit_only = true;
        }

        // Tier 3: Geometry, corridor/transit detection, openness & centrality.
        // Intentionally uses bbox dimensions lazily before ShipRoomGrid is built to preserve zero-stall ship load times.
        const bool is_narrow = has_grid ? (max_wall_dist <= 2u) : (min_dim < 8.0f);
        const bool is_elongated = (aspect > 3.2f && degree >= 2u);
        if (!s.transit_only && (is_narrow || is_elongated) && !has_t1_override && !has_t2_override) {
            s.transit_only = true;
        }

        if (!s.transit_only && s.walkable_sqft >= 150.0f) {
            s.gather_score += 40.0f;
            if (r.light_state != 0u) s.gather_score += 15.0f;
            if (r.sunlit != 0u) s.gather_score += 15.0f;
            s.gather_score += static_cast<float>(std::min<uint32_t>(20u, degree * 5u));
        }

        // Tier 4: RoomClass keyword refiner (+35).
        switch (r.room_class) {
            case RoomClass::Mess:
                s.meal_score += 35.0f;
                s.gather_score += 35.0f;
                break;
            case RoomClass::Bar:
                s.meal_score += 35.0f;
                s.gather_score += 35.0f;
                break;
            case RoomClass::Lounge:
                s.gather_score += 35.0f;
                break;
            case RoomClass::Quarters:
                s.sleep_score += 35.0f;
                break;
            case RoomClass::Bridge:
            case RoomClass::Ops:
            case RoomClass::Engineering:
            case RoomClass::Cargo:
            case RoomClass::Hangar:
            case RoomClass::Medical:
                s.work_score += 35.0f;
                break;
            default:
                break;
        }
    }
}

uint32_t ShipNav::pickBestRoomForGoal(const ShipNavData& nav,
                                      SpaceGoal goal,
                                      uint32_t seed,
                                      const std::unordered_map<uint32_t, uint32_t>* room_occupancy,
                                      uint32_t tie_room_id,
                                      uint32_t avoid_room_id) {
    const size_t n = nav.rooms.size();
    if (n == 0u) return 0u;

    const bool has_suit = (nav.room_suitability.size() == n);
    auto scoreFor = [&](size_t idx, bool allow_transit, bool allow_avoid, float& out_score) -> bool {
        const ShipRoomNode& r = nav.rooms[idx];
        if (r.is_private || r.is_transporter_room || r.is_lift_room) return false;
        if (!allow_avoid && avoid_room_id != 0u && r.room_id == avoid_room_id) return false;

        RoomSuitability fallback_suit;
        fallback_suit.room_id = r.room_id;
        fallback_suit.soft_capacity = 4u;
        const RoomSuitability& s = has_suit ? nav.room_suitability[idx] : fallback_suit;
        if (!allow_transit && s.transit_only) return false;

        float base = 0.0f;
        switch (goal) {
            case SpaceGoal::Gather: base = s.gather_score; break;
            case SpaceGoal::Meal:   base = s.meal_score;   break;
            case SpaceGoal::Sleep:  base = s.sleep_score;  break;
            case SpaceGoal::Work:   base = s.work_score;   break;
        }
        if (!std::isfinite(base)) base = 0.0f;

        uint32_t occ = 0u;
        if (room_occupancy != nullptr) {
            const auto oit = room_occupancy->find(r.room_id);
            if (oit != room_occupancy->end()) occ = oit->second;
        }
        const uint32_t cap = std::max<uint32_t>(1u, s.soft_capacity);

        float score = base;
        if (tie_room_id != 0u && tie_room_id == r.room_id) {
            score += 20.0f;
        }
        if (occ >= 1u && occ <= 4u) {
            score += 8.0f;
        }
        if (occ >= cap) {
            score -= 60.0f * static_cast<float>(occ - cap + 1u);
        }
        // Tiny deterministic tie-breaker so identically scored rooms distribute evenly.
        const float tie_eps = static_cast<float>(mixSeed32(seed ^ (r.room_id * 2654435761u)) % 1000u) * 1.0e-4f;
        out_score = score + tie_eps;
        return std::isfinite(out_score);
    };

    for (int pass = 0; pass < 3; ++pass) {
        const bool allow_transit = (pass == 2);
        const bool allow_avoid = (pass >= 1);
        uint32_t best_rid = 0u;
        float best_score = -1.0e30f;
        for (size_t i = 0; i < n; ++i) {
            float sc = 0.0f;
            if (!scoreFor(i, allow_transit, allow_avoid, sc)) continue;
            if (best_rid == 0u || sc > best_score) {
                best_score = sc;
                best_rid = nav.rooms[i].room_id;
            }
        }
        if (best_rid != 0u) return best_rid;
    }
    return 0u;
}

bool ShipNav::isCellNoDwell(const ShipNavData& nav, uint32_t room_id, const float pos[3]) {
    if (!pos || !isFiniteVec3(pos)) return false;
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const uint32_t room_idx = it->second;
    const ShipRoomNode& r = nav.rooms[room_idx];

    const ShipRoomGrid* g = ensureRoomGrid(nav, room_idx);
    if (g && g->has_floor_data && g->no_dwell.size() == g->walkable.size()) {
        const int32_t gx = gridWorldToX(*g, pos);
        const int32_t gy = gridWorldToY(*g, pos);
        if (gridInBounds(*g, gx, gy)) {
            const size_t idx = static_cast<size_t>(gy * g->width + gx);
            if (g->no_dwell[idx] != 0u) return true;
        }
        return isNearRoomEdgeEndpoint(nav, room_id, g->right, g->forward, g->up, pos, 5.0f);
    }

    float right[3], fwd[3], up[3];
    buildTangentBasis(r.gravity_up, nullptr, right, fwd, up);
    return isNearRoomEdgeEndpoint(nav, room_id, right, fwd, up, pos, 5.0f);
}

bool ShipNav::sampleOpenFloorGatherSpot(const ShipNavData& nav,
                                        uint32_t room_id,
                                        uint32_t seed,
                                        const std::vector<float>& occupied_xyz,
                                        const float* tie_pos,
                                        OpenFloorSpot& out) {
    out = OpenFloorSpot{};
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const uint32_t room_idx = it->second;
    const ShipRoomNode& r = nav.rooms[room_idx];

    const ShipRoomGrid* g = ensureRoomGrid(nav, room_idx);
    const bool has_grid = (g && g->has_floor_data && !g->walkable.empty());

    float right[3], fwd[3], up[3];
    if (has_grid) {
        std::memcpy(right, g->right, sizeof(right));
        std::memcpy(fwd, g->forward, sizeof(fwd));
        std::memcpy(up, g->up, sizeof(up));
    } else {
        buildTangentBasis(r.gravity_up, nullptr, right, fwd, up);
    }

    float u_min = 0.0f, u_max = 0.0f, v_min = 0.0f, v_max = 0.0f, h_min = 0.0f, h_max = 0.0f;
    computeRoomTangentBounds(r, right, fwd, up, u_min, u_max, v_min, v_max, h_min, h_max);
    float floor_anchor[3];
    roomFloorAnchor(r, floor_anchor);
    const float default_h = dotVec(floor_anchor, up);

    auto makePosUV = [&](float u, float v, float& out_h, float pos_out[3], bool require_clear_nodwell) -> bool {
        if (has_grid) {
            const int32_t gx = static_cast<int32_t>(std::floor((u - g->origin_u) / g->cell_size));
            const int32_t gy = static_cast<int32_t>(std::floor((v - g->origin_v) / g->cell_size));
            if (!gridInBounds(*g, gx, gy)) return false;
            const size_t idx = static_cast<size_t>(gy * g->width + gx);
            if (g->walkable[idx] == 0u) return false;
            if (require_clear_nodwell && g->no_dwell.size() == g->walkable.size() && g->no_dwell[idx] != 0u) {
                return false;
            }
            out_h = g->floor_h[idx];
            gridPosOf(*g, u, v, out_h, pos_out);
            if (require_clear_nodwell && isNearRoomEdgeEndpoint(nav, room_id, right, fwd, up, pos_out, 5.0f)) {
                return false;
            }
            return true;
        }
        const float margin = 1.5f;
        if (u < u_min + margin || u > u_max - margin || v < v_min + margin || v > v_max - margin) {
            return false;
        }
        out_h = default_h;
        pos_out[0] = right[0] * u + fwd[0] * v + up[0] * out_h;
        pos_out[1] = right[1] * u + fwd[1] * v + up[1] * out_h;
        pos_out[2] = right[2] * u + fwd[2] * v + up[2] * out_h;
        if (require_clear_nodwell && isNearRoomEdgeEndpoint(nav, room_id, right, fwd, up, pos_out, 5.0f)) {
            return false;
        }
        return true;
    };

    // Gather walkable floor candidates (both deep ring centers and general solo spots).
    struct FloorCand {
        float u = 0.0f;
        float v = 0.0f;
        float h = 0.0f;
        float pos[3] = { 0.0f, 0.0f, 0.0f };
        uint8_t wd = 2u;
        bool no_dwell = false;
    };
    std::vector<FloorCand> cands;
    if (has_grid) {
        const bool has_wd = (g->wall_dist.size() == g->walkable.size());
        const bool has_nd = (g->no_dwell.size() == g->walkable.size());
        for (int32_t y = 0; y < g->height; ++y) {
            for (int32_t x = 0; x < g->width; ++x) {
                const size_t idx = static_cast<size_t>(y * g->width + x);
                if (g->walkable[idx] == 0u) continue;
                FloorCand c;
                gridCellCenter(*g, x, y, c.u, c.v);
                c.h = g->floor_h[idx];
                gridPosOf(*g, c.u, c.v, c.h, c.pos);
                c.wd = has_wd ? g->wall_dist[idx] : (g->walkable[idx] == 1u ? 3u : 1u);
                c.no_dwell = (has_nd && g->no_dwell[idx] != 0u) ||
                             isNearRoomEdgeEndpoint(nav, room_id, right, fwd, up, c.pos, 5.0f);
                cands.push_back(c);
            }
        }
    } else {
        const float span_u = std::max(0.0f, u_max - u_min);
        const float span_v = std::max(0.0f, v_max - v_min);
        const float step = std::max(2.5f, std::max(span_u, span_v) / 20.0f);
        const float inset = std::min(2.0f, 0.2f * std::min(span_u, span_v));
        const int32_t nu = std::max<int32_t>(1, static_cast<int32_t>(std::floor((span_u - 2.0f * inset) / step)) + 1);
        const int32_t nv = std::max<int32_t>(1, static_cast<int32_t>(std::floor((span_v - 2.0f * inset) / step)) + 1);
        for (int32_t iy = 0; iy < nv; ++iy) {
            const float tv = (nv == 1) ? 0.5f : (static_cast<float>(iy) / static_cast<float>(nv - 1));
            const float v = (v_min + inset) + tv * std::max(0.0f, span_v - 2.0f * inset);
            for (int32_t ix = 0; ix < nu; ++ix) {
                const float tu = (nu == 1) ? 0.5f : (static_cast<float>(ix) / static_cast<float>(nu - 1));
                const float u = (u_min + inset) + tu * std::max(0.0f, span_u - 2.0f * inset);
                FloorCand c;
                c.u = u; c.v = v; c.h = default_h;
                c.pos[0] = right[0] * u + fwd[0] * v + up[0] * c.h;
                c.pos[1] = right[1] * u + fwd[1] * v + up[1] * c.h;
                c.pos[2] = right[2] * u + fwd[2] * v + up[2] * c.h;
                const float wall_clear = std::min(std::min(u - u_min, u_max - u),
                                                  std::min(v - v_min, v_max - v));
                c.wd = (wall_clear >= 4.5f) ? 3u : ((wall_clear >= 2.2f) ? 2u : 1u);
                c.no_dwell = isNearRoomEdgeEndpoint(nav, room_id, right, fwd, up, c.pos, 5.0f);
                cands.push_back(c);
            }
        }
    }

    if (cands.empty()) return false;

    // Deterministically choose ring centers on deep walkable cells separated by >= 10.0 ft.
    struct RingCenter {
        float u = 0.0f;
        float v = 0.0f;
        float h = 0.0f;
        float pos[3] = { 0.0f, 0.0f, 0.0f };
        float radius = 3.8f;
        float theta0 = 0.0f;
        uint32_t ring_id = 0u;
    };
    const float center_u = 0.5f * (u_min + u_max);
    const float center_v = 0.5f * (v_min + v_max);
    std::vector<size_t> deep_order;
    for (size_t i = 0; i < cands.size(); ++i) {
        if (cands[i].no_dwell || cands[i].wd < 3u) continue;
        // Keep ring centers at least 8.5 ft from doorways so ring members clear the 5.0 ft mask.
        if (isNearRoomEdgeEndpoint(nav, room_id, right, fwd, up, cands[i].pos, 8.5f)) continue;
        deep_order.push_back(i);
    }
    std::sort(deep_order.begin(), deep_order.end(), [&](size_t a, size_t b) {
        const float da = (cands[a].u - center_u) * (cands[a].u - center_u) +
                         (cands[a].v - center_v) * (cands[a].v - center_v);
        const float db = (cands[b].u - center_u) * (cands[b].u - center_u) +
                         (cands[b].v - center_v) * (cands[b].v - center_v);
        if (std::fabs(da - db) > 0.25f) return da < db;
        return a < b;
    });

    std::vector<RingCenter> rings;
    for (size_t ci : deep_order) {
        const FloorCand& c = cands[ci];
        bool far_enough = true;
        for (const auto& rc : rings) {
            const float du = c.u - rc.u;
            const float dv = c.v - rc.v;
            if (du * du + dv * dv < 100.0f) { // >= 10.0 ft separation
                far_enough = false;
                break;
            }
        }
        if (!far_enough) continue;
        RingCenter rc;
        rc.u = c.u; rc.v = c.v; rc.h = c.h;
        std::memcpy(rc.pos, c.pos, sizeof(rc.pos));
        rc.ring_id = ((room_id & 0xFFFFu) << 8) | static_cast<uint32_t>(rings.size() + 1u);
        if (rc.ring_id == 0u) rc.ring_id = static_cast<uint32_t>(rings.size() + 1u);
        rc.radius = 3.2f + static_cast<float>(mixSeed32(rc.ring_id ^ 0x1357u) % 161u) * 0.01f;
        rc.theta0 = static_cast<float>(mixSeed32(rc.ring_id ^ 0x2468u) % 360u) * (kPi / 180.0f);
        rings.push_back(rc);
        if (rings.size() >= 8u) break;
    }

    auto countRingOccupants = [&](const RingCenter& rc) -> uint32_t {
        uint32_t cnt = 0u;
        const size_t nocc = occupied_xyz.size() / 3u;
        const float max_r = rc.radius + 2.0f;
        for (size_t k = 0; k < nocc; ++k) {
            const float q[3] = { occupied_xyz[k * 3u], occupied_xyz[k * 3u + 1u], occupied_xyz[k * 3u + 2u] };
            if (vecDist(q, rc.pos) <= max_r) ++cnt;
        }
        return cnt;
    };

    int32_t tie_ring_idx = -1;
    if (tie_pos != nullptr && isFiniteVec3(tie_pos)) {
        float best_d = 1.0e30f;
        for (size_t ri = 0; ri < rings.size(); ++ri) {
            const float d = vecDist(tie_pos, rings[ri].pos);
            if (d <= rings[ri].radius + 2.5f && d < best_d && countRingOccupants(rings[ri]) < 4u) {
                best_d = d;
                tie_ring_idx = static_cast<int32_t>(ri);
            }
        }
    }

    // ~70% conversation rings (or joining a social tie's open ring), ~30% solo idlers/browsers.
    const bool want_ring = (tie_ring_idx >= 0) || (((seed * 7u + (seed >> 3)) % 10u) < 7u);
    if (want_ring && !rings.empty()) {
        std::vector<size_t> ring_order;
        if (tie_ring_idx >= 0) {
            ring_order.push_back(static_cast<size_t>(tie_ring_idx));
        }
        // Prefer rings that already have 1..3 members so small 2-4 person clusters form naturally.
        for (size_t ri = 0; ri < rings.size(); ++ri) {
            if (static_cast<int32_t>(ri) == tie_ring_idx) continue;
            const uint32_t occ = countRingOccupants(rings[ri]);
            if (occ >= 1u && occ < 4u) ring_order.push_back(ri);
        }
        for (size_t ri = 0; ri < rings.size(); ++ri) {
            if (static_cast<int32_t>(ri) == tie_ring_idx) continue;
            if (countRingOccupants(rings[ri]) == 0u) ring_order.push_back(ri);
        }

        for (size_t ri : ring_order) {
            const RingCenter& rc = rings[ri];
            if (countRingOccupants(rc) >= 4u) continue;
            const uint32_t slot_start = mixSeed32(seed ^ rc.ring_id) % 4u;
            for (uint32_t s_off = 0; s_off < 4u; ++s_off) {
                const uint32_t slot = (slot_start + s_off) % 4u;
                const float ang = rc.theta0 + static_cast<float>(slot) * (0.5f * kPi);
                const float su = rc.u + rc.radius * std::cos(ang);
                const float sv = rc.v + rc.radius * std::sin(ang);
                float sh = rc.h;
                float spos[3] = { 0.0f, 0.0f, 0.0f };
                if (!makePosUV(su, sv, sh, spos, true)) continue;
                if (minDistToOccupiedList(spos, occupied_xyz) < 2.5f) continue;

                const float to_center[3] = {
                    rc.pos[0] - spos[0],
                    rc.pos[1] - spos[1],
                    rc.pos[2] - spos[2]
                };
                out.pos[0] = spos[0]; out.pos[1] = spos[1]; out.pos[2] = spos[2];
                projectToTangentDir(to_center, up, fwd, out.facing);
                out.is_ring = true;
                out.ring_id = rc.ring_id;
                if (nav.ship != 0u) {
                    snapToShipFloor(nav.ship, out.pos, up, 2.0f, 3.0f);
                }
                return true;
            }
        }
    }

    // Solo idler / browser placement: >= 6.0 ft from occupied_xyz, biased to sunlit/perimeter cells.
    auto pickSoloFrom = [&](float min_sep, bool require_no_dwell, bool prefer_perimeter) -> bool {
        std::vector<size_t> pool;
        for (size_t i = 0; i < cands.size(); ++i) {
            const FloorCand& c = cands[i];
            if (require_no_dwell && c.no_dwell) continue;
            if (prefer_perimeter && c.wd != 2u) continue;
            if (min_sep > 0.0f && minDistToOccupiedList(c.pos, occupied_xyz) < min_sep) continue;
            pool.push_back(i);
        }
        if (pool.empty()) return false;
        const size_t pick = pool[mixSeed32(seed ^ 0x9E3779B9u) % pool.size()];
        const FloorCand& c = cands[pick];
        out.pos[0] = c.pos[0]; out.pos[1] = c.pos[1]; out.pos[2] = c.pos[2];
        const float to_center[3] = {
            r.center[0] - c.pos[0],
            r.center[1] - c.pos[1],
            r.center[2] - c.pos[2]
        };
        projectToTangentDir(to_center, up, fwd, out.facing);
        out.is_ring = false;
        out.ring_id = 0u;
        if (nav.ship != 0u) {
            snapToShipFloor(nav.ship, out.pos, up, 2.0f, 3.0f);
        }
        return true;
    };

    const bool prefer_perim_first = (r.sunlit != 0u) || ((mixSeed32(seed) % 3u) != 0u);
    if (prefer_perim_first && pickSoloFrom(6.0f, true, true)) return true;
    if (pickSoloFrom(6.0f, true, false)) return true;
    if (pickSoloFrom(3.0f, true, false)) return true;
    if (pickSoloFrom(0.0f, true, false)) return true;
    return pickSoloFrom(0.0f, false, false);
}

bool ShipNav::sampleWorkPerimeterSpot(const ShipNavData& nav,
                                      uint32_t room_id,
                                      uint32_t seed,
                                      const std::vector<float>& occupied_xyz,
                                      OpenFloorSpot& out) {
    out = OpenFloorSpot{};
    const auto it = nav.room_index_by_id.find(room_id);
    if (it == nav.room_index_by_id.end()) return false;
    const uint32_t room_idx = it->second;
    const ShipRoomNode& r = nav.rooms[room_idx];

    const ShipRoomGrid* g = ensureRoomGrid(nav, room_idx);
    const bool has_grid = (g && g->has_floor_data && !g->walkable.empty());

    float right[3], fwd[3], up[3];
    if (has_grid) {
        std::memcpy(right, g->right, sizeof(right));
        std::memcpy(fwd, g->forward, sizeof(fwd));
        std::memcpy(up, g->up, sizeof(up));
    } else {
        buildTangentBasis(r.gravity_up, nullptr, right, fwd, up);
    }

    struct WorkCand {
        float pos[3] = { 0.0f, 0.0f, 0.0f };
        float facing[3] = { 0.0f, 1.0f, 0.0f };
        uint8_t tier = 0u; // 0 = wall_dist==2 & !no_dwell, 1 = wall_dist==1 & !no_dwell, 2 = deep & !no_dwell, 3 = any
    };
    std::vector<WorkCand> cands;

    if (has_grid) {
        const bool has_wd = (g->wall_dist.size() == g->walkable.size());
        const bool has_nd = (g->no_dwell.size() == g->walkable.size());
        static constexpr int32_t kDx8[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
        static constexpr int32_t kDy8[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };

        for (int32_t y = 0; y < g->height; ++y) {
            for (int32_t x = 0; x < g->width; ++x) {
                const size_t idx = static_cast<size_t>(y * g->width + x);
                if (g->walkable[idx] == 0u) continue;
                float cu = 0.0f, cv = 0.0f;
                gridCellCenter(*g, x, y, cu, cv);
                WorkCand wc;
                gridPosOf(*g, cu, cv, g->floor_h[idx], wc.pos);
                const uint8_t wd = has_wd ? g->wall_dist[idx] : (g->walkable[idx] == 1u ? 3u : 1u);
                const bool nd = (has_nd && g->no_dwell[idx] != 0u) ||
                                isNearRoomEdgeEndpoint(nav, room_id, right, fwd, up, wc.pos, 5.0f);
                if (nd) wc.tier = 3u;
                else if (wd == 2u) wc.tier = 0u;
                else if (wd == 1u) wc.tier = 1u;
                else wc.tier = 2u;

                // Outward facing toward nearest wall/bulkhead from local wall_dist gradient.
                float gu = 0.0f, gv = 0.0f;
                if (has_wd) {
                    for (int d = 0; d < 8; ++d) {
                        const int32_t nx = x + kDx8[d];
                        const int32_t ny = y + kDy8[d];
                        const uint8_t nwd = gridInBounds(*g, nx, ny)
                            ? g->wall_dist[static_cast<size_t>(ny * g->width + nx)]
                            : 0u;
                        if (nwd < wd) {
                            const float w = static_cast<float>(wd - nwd) / ((d >= 4) ? 1.41421356f : 1.0f);
                            gu += static_cast<float>(kDx8[d]) * w;
                            gv += static_cast<float>(kDy8[d]) * w;
                        }
                    }
                }
                const float glen = std::sqrt(gu * gu + gv * gv);
                if (glen > 1.0e-4f) {
                    const float dir[3] = {
                        right[0] * (gu / glen) + fwd[0] * (gv / glen),
                        right[1] * (gu / glen) + fwd[1] * (gv / glen),
                        right[2] * (gu / glen) + fwd[2] * (gv / glen)
                    };
                    projectToTangentDir(dir, up, fwd, wc.facing);
                } else {
                    const float out_vec[3] = {
                        wc.pos[0] - r.center[0],
                        wc.pos[1] - r.center[1],
                        wc.pos[2] - r.center[2]
                    };
                    projectToTangentDir(out_vec, up, fwd, wc.facing);
                }
                cands.push_back(wc);
            }
        }
    } else {
        float u_min = 0.0f, u_max = 0.0f, v_min = 0.0f, v_max = 0.0f, h_min = 0.0f, h_max = 0.0f;
        computeRoomTangentBounds(r, right, fwd, up, u_min, u_max, v_min, v_max, h_min, h_max);
        float floor_anchor[3];
        roomFloorAnchor(r, floor_anchor);
        const float fh = dotVec(floor_anchor, up);

        const float span_u = std::max(0.0f, u_max - u_min);
        const float span_v = std::max(0.0f, v_max - v_min);
        const float inset = std::min(3.5f, 0.25f * std::min(span_u, span_v));
        const float pu0 = u_min + inset;
        const float pu1 = u_max - inset;
        const float pv0 = v_min + inset;
        const float pv1 = v_max - inset;

        auto addEdge = [&](float ua, float va, float ub, float vb, const float wall_dir[3]) {
            const float len = std::hypot(ub - ua, vb - va);
            const int32_t steps = std::max<int32_t>(1, static_cast<int32_t>(std::floor(len / 2.5f)));
            for (int32_t s = 0; s <= steps; ++s) {
                const float t = (steps == 0) ? 0.5f : (static_cast<float>(s) / static_cast<float>(steps));
                const float u = ua + (ub - ua) * t;
                const float v = va + (vb - va) * t;
                WorkCand wc;
                wc.pos[0] = right[0] * u + fwd[0] * v + up[0] * fh;
                wc.pos[1] = right[1] * u + fwd[1] * v + up[1] * fh;
                wc.pos[2] = right[2] * u + fwd[2] * v + up[2] * fh;
                projectToTangentDir(wall_dir, up, fwd, wc.facing);
                const bool nd = isNearRoomEdgeEndpoint(nav, room_id, right, fwd, up, wc.pos, 5.0f);
                wc.tier = nd ? 3u : 0u;
                cands.push_back(wc);
            }
        };

        const float neg_r[3] = { -right[0], -right[1], -right[2] };
        const float neg_f[3] = { -fwd[0], -fwd[1], -fwd[2] };
        addEdge(pu0, pv0, pu0, pv1, neg_r);
        addEdge(pu1, pv0, pu1, pv1, right);
        addEdge(pu0, pv0, pu1, pv0, neg_f);
        addEdge(pu0, pv1, pu1, pv1, fwd);
    }

    if (cands.empty()) return false;

    auto trySelect = [&](uint8_t max_tier, float min_sep) -> bool {
        std::vector<size_t> pool;
        for (size_t i = 0; i < cands.size(); ++i) {
            if (cands[i].tier > max_tier) continue;
            if (min_sep > 0.0f && minDistToOccupiedList(cands[i].pos, occupied_xyz) < min_sep) continue;
            pool.push_back(i);
        }
        if (pool.empty()) return false;
        const size_t pick = pool[mixSeed32(seed ^ 0xA5A55A5Au) % pool.size()];
        std::memcpy(out.pos, cands[pick].pos, sizeof(out.pos));
        std::memcpy(out.facing, cands[pick].facing, sizeof(out.facing));
        out.is_ring = false;
        out.ring_id = 0u;
        if (nav.ship != 0u) {
            snapToShipFloor(nav.ship, out.pos, up, 2.0f, 3.0f);
        }
        return true;
    };

    // Prefer wall_dist == 2 (tier 0) with >= 6 ft separation before relaxing tier or spacing.
    if (trySelect(0u, 6.0f)) return true;
    if (trySelect(1u, 6.0f)) return true;
    if (trySelect(2u, 6.0f)) return true;
    if (trySelect(0u, 3.0f)) return true;
    if (trySelect(2u, 3.0f)) return true;
    if (trySelect(2u, 0.0f)) return true;
    return trySelect(3u, 0.0f);
}

} // namespace npc
