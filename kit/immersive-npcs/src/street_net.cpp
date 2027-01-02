// SPDX-License-Identifier: MIT
#include "street_net.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace npc {

namespace {

constexpr uint32_t kBuckets = 4096u; // power of two
constexpr float kBucketFt = 32.0f;
constexpr float kWeldFt = 5.0f;
constexpr float kPersonTallFt = 6.0f;
constexpr float kDeckStepFt = 72.0f;
constexpr double kPollEveryS = 0.34;

float dist2(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z;
}

float dist(const float a[3], const float b[3]) { return std::sqrt(dist2(a, b)); }

float dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

void cross(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

int32_t cellOf(float v) { return static_cast<int32_t>(std::floor(v / kBucketFt)); }

uint32_t bucketOf(int32_t x, int32_t y, int32_t z) {
    return (static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^
            static_cast<uint32_t>(z) * 83492791u) & (kBuckets - 1u);
}

uint64_t hashBytes(const void* data, size_t bytes) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint64_t h = 1469598103934665603ull ^ bytes;
    for (; bytes >= 8; bytes -= 8, p += 8) {
        uint64_t w;
        std::memcpy(&w, p, 8);
        h = (h ^ w) * 1099511628211ull;
        h ^= h >> 29;
    }
    for (; bytes; --bytes, ++p) h = (h ^ *p) * 1099511628211ull;
    return h;
}

bool isPlatform(uint32_t industry) { return industry >= 36u && industry <= 38u; }
bool isSquare(uint32_t industry) { return industry == 1u || industry == 113u || industry == 114u; }

bool hasValidBounds(const float lo[3], const float hi[3]) {
    return std::isfinite(lo[0]) && std::isfinite(lo[1]) && std::isfinite(lo[2]) &&
           std::isfinite(hi[0]) && std::isfinite(hi[1]) && std::isfinite(hi[2]) &&
           (hi[0] > lo[0] + 0.1f || hi[1] > lo[1] + 0.1f);
}

bool buildingBoundsOrTransformChanged(const OsmBuildingInfo& a, const OsmBuildingInfo& b) {
    return std::memcmp(a.transform, b.transform, sizeof(a.transform)) != 0 ||
           std::memcmp(a.site_min, b.site_min, sizeof(a.site_min)) != 0 ||
           std::memcmp(a.site_max, b.site_max, sizeof(a.site_max)) != 0 ||
           std::memcmp(a.hull_min, b.hull_min, sizeof(a.hull_min)) != 0 ||
           std::memcmp(a.hull_max, b.hull_max, sizeof(a.hull_max)) != 0;
}

bool buildingGeometryChanged(const OsmBuildingInfo& a, const OsmBuildingInfo& b) {
    return a.industry_type != b.industry_type ||
           a.platform_id != b.platform_id ||
           a.is_undersea != b.is_undersea ||
           a.design_loaded != b.design_loaded ||
           a.under_construction != b.under_construction ||
           buildingBoundsOrTransformChanged(a, b);
}

bool isSolid(const OsmBuildingInfo& b, const float lo[3], const float hi[3], float ground_z) {
    if (hi[2] - ground_z <= 4.5f) return false;
    switch (b.industry_type) {
        case 2u: case 10u: case 13u: case 36u: case 37u: case 38u: case 129u: case 131u: case 132u: case 133u:
            return false; // roads, flags, lights, platforms, domes, fences, bridges, tunnels
        case 1u: case 113u: case 114u:
            return false; // squares, zoos and parks are walked on
        case 5u: // landscaping: a rock or a hedge is in the way, a garden isn't
            return (hi[2] - lo[2]) > 4.0f && std::max(hi[0] - lo[0], hi[1] - lo[1]) < 60.0f;
        default:
            return true;
    }
}

// Local deck floor Z of a platform block: lowest non-deck, non-dome building on it (so wall-top turrets never hijack it).
float platformDeckZ(const StreetNet::Block& k, const std::vector<StreetNet::Block>& blocks, uint32_t* bld_count_out = nullptr) {
    uint32_t bld_count = 0u;
    bool found_z = false;
    float lowest_z = k.hi[2];
    if (k.info.platform_id != 0u) {
        for (const StreetNet::Block& o : blocks) {
            if (o.deck || o.dome || o.info.platform_id != k.info.platform_id) continue;
            ++bld_count;
            const float at[3] = { o.info.transform[3], o.info.transform[7], o.info.transform[11] };
            float l[3];
            StreetNet::toLocal(k.info.transform, at, l);
            if (l[2] > k.lo[2] - 5.0f && l[2] < k.hi[2] + 5.0f) {
                if (!found_z || l[2] < lowest_z) {
                    lowest_z = l[2];
                    found_z = true;
                }
            }
        }
    }
    if (bld_count_out) *bld_count_out = bld_count;
    return found_z ? lowest_z : (bld_count > 0u ? k.ground_z : k.hi[2]);
}

// Segment against a box that is `half` wider to the sides and reaches from a person's height below it to its top.
bool hitsBox(const StreetNet::Block& k, const float a[3], const float b[3], float half) {
    float la[3], lb[3];
    StreetNet::toLocal(k.info.transform, a, la);
    StreetNet::toLocal(k.info.transform, b, lb);
    const float lo[3] = { k.lo[0] - half, k.lo[1] - half, k.lo[2] - kPersonTallFt };
    const float hi[3] = { k.hi[0] + half, k.hi[1] + half, k.hi[2] - 0.5f };
    float t0 = 0.0f, t1 = 1.0f;
    for (int c = 0; c < 3; ++c) {
        const float d = lb[c] - la[c];
        if (std::fabs(d) < 1.0e-5f) {
            if (la[c] < lo[c] || la[c] > hi[c]) return false;
            continue;
        }
        float u = (lo[c] - la[c]) / d, v = (hi[c] - la[c]) / d;
        if (u > v) std::swap(u, v);
        t0 = std::max(t0, u);
        t1 = std::min(t1, v);
        if (t0 > t1) return false;
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------- Frames and keys

void StreetNet::toLocal(const float m[12], const float p[3], float out[3]) {
    const float d[3] = { p[0] - m[3], p[1] - m[7], p[2] - m[11] };
    for (int c = 0; c < 3; ++c) out[c] = m[c] * d[0] + m[4 + c] * d[1] + m[8 + c] * d[2];
}

void StreetNet::toWorld(const float m[12], const float l[3], float out[3]) {
    for (int r = 0; r < 3; ++r) out[r] = m[r * 4] * l[0] + m[r * 4 + 1] * l[1] + m[r * 4 + 2] * l[2] + m[r * 4 + 3];
}

float StreetNet::blockGroundZ(const OsmBuildingInfo& b) {
    if (std::isfinite(b.site_min[2]) && std::isfinite(b.site_max[2]) &&
        std::fabs(b.site_max[2] - b.site_min[2]) <= 6.0f &&
        std::fabs(b.site_max[2]) <= 6.0f) {
        return b.site_max[2];
    }
    return 0.0f;
}

uint64_t StreetNet::placeKey(const float p[3]) {
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (int a = 0; a < 3; ++a) {
        h ^= static_cast<uint64_t>(static_cast<int64_t>(std::floor(p[a] * 0.5f + 0.5f)));
        h *= 0xbf58476d1ce4e5b9ull;
        h ^= h >> 31;
    }
    return h ? h : 1ull;
}

// ---------------------------------------------------------------- Lookups

void StreetNet::clear() {
    *this = StreetNet{};
}

uint32_t StreetNet::find(uint64_t key) const {
    const auto it = std::lower_bound(m_byKey.begin(), m_byKey.end(), std::make_pair(key, 0u));
    return (it != m_byKey.end() && it->first == key) ? it->second : kNone;
}

uint32_t StreetNet::findDoor(uint64_t key) const {
    for (uint32_t i = 0; i < m_doors.size(); ++i) {
        if (m_doors[i].key == key) return i;
    }
    return kNone;
}

const StreetNet::Block* StreetNet::findBlock(OsmBuilding b) const {
    if (b == 0u) return nullptr;
    for (const Block& k : m_blocks) {
        if (k.info.handle == b) return &k;
    }
    return nullptr;
}

uint32_t StreetNet::nearestGood(const WorldShape& shape, const float p[3], float most_ft) const {
    uint32_t best = kNone;
    float best_d = most_ft * most_ft;
    for (uint32_t i = 0; i < m_vertices.size(); ++i) {
        const Vertex& v = m_vertices[i];
        if (v.ground != Ground::Good) continue;
        const float d = dist2(v.p, p);
        if (d >= best_d) continue;
        if (!clear(shape, p, v.p, 0.5f)) continue;
        best_d = d;
        best = i;
    }
    return best;
}

bool StreetNet::usable(uint32_t from, const Link& l) const {
    const Vertex& a = m_vertices[from];
    const Vertex& b = m_vertices[l.to];
    if (a.ground != Ground::Good || b.ground != Ground::Good) return false;
    const bool gate_bridge = a.is_gate || b.is_gate;
    if (!l.road && !gate_bridge &&
        a.ground_platform_id != b.ground_platform_id &&
        (isWalledPlatform(a.ground_platform_id) || isWalledPlatform(b.ground_platform_id))) {
        return false;
    }
    const float dz = std::fabs(a.alt - b.alt);
    if (l.road) return dz <= 0.7f * l.len + 1.5f;
    if (a.place == Place::Apron || b.place == Place::Apron) return dz <= 1.2f * l.len + 8.5f && dz <= 18.0f;
    return dz <= 0.55f * l.len + 1.5f && dz <= 18.0f;
}

bool StreetNet::insideAny(const std::vector<Block>& blocks, const float p[3], float margin) {
    for (const Block& k : blocks) {
        if (!k.solid) continue;
        const float r = k.reach + margin;
        if (dist2(k.center, p) > r * r) continue;
        float l[3];
        toLocal(k.info.transform, p, l);
        if (l[0] > k.lo[0] - margin && l[0] < k.hi[0] + margin &&
            l[1] > k.lo[1] - margin && l[1] < k.hi[1] + margin &&
            l[2] > k.lo[2] - kPersonTallFt && l[2] < k.hi[2] - 0.5f) {
            return true;
        }
    }
    return false;
}

bool StreetNet::clearOf(const WorldShape& shape, const std::vector<Block>& blocks, const std::vector<Fence>& fences,
                        const float a[3], const float b[3], float half) {
    const float mid[3] = { 0.5f * (a[0] + b[0]), 0.5f * (a[1] + b[1]), 0.5f * (a[2] + b[2]) };
    const float reach = 0.5f * dist(a, b) + half + kPersonTallFt;
    for (const Block& k : blocks) {
        if (!k.solid) continue;
        const float r = k.reach + reach;
        if (dist2(k.center, mid) > r * r) continue;
        if (hitsBox(k, a, b, half)) return false;
    }
    if (fences.empty()) return true;
    float e[3], n[3], u[3];
    shape.compass(mid, e, n, u);
    auto side = [](float ax, float ay, float bx, float by, float px, float py) {
        return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    };
    for (const Fence& f : fences) {
        const float r = f.reach + reach;
        if (dist2(f.mid, mid) > r * r) continue;
        float q[4][2], h[4];
        const float* pts[4] = { a, b, f.a, f.b };
        for (int i = 0; i < 4; ++i) {
            const float d[3] = { pts[i][0] - mid[0], pts[i][1] - mid[1], pts[i][2] - mid[2] };
            q[i][0] = dot(d, e);
            q[i][1] = dot(d, n);
            h[i] = dot(d, u);
        }
        if (std::fabs(0.5f * (h[2] + h[3]) - 0.5f * (h[0] + h[1])) > 12.0f) continue;
        const float s1 = side(q[0][0], q[0][1], q[1][0], q[1][1], q[2][0], q[2][1]);
        const float s2 = side(q[0][0], q[0][1], q[1][0], q[1][1], q[3][0], q[3][1]);
        const float s3 = side(q[2][0], q[2][1], q[3][0], q[3][1], q[0][0], q[0][1]);
        const float s4 = side(q[2][0], q[2][1], q[3][0], q[3][1], q[1][0], q[1][1]);
        if (((s1 > 0.0f) != (s2 > 0.0f)) && ((s3 > 0.0f) != (s4 > 0.0f))) return false;
    }
    return true;
}

bool StreetNet::insideInJob(const Job& j, const float p[3], float margin) {
    for (const SolidRef& sr : j.solid_blocks) {
        const float r = sr.reach + margin;
        if (dist2(sr.c, p) > r * r) continue;
        const Block& k = j.blocks[sr.idx];
        float l[3];
        toLocal(k.info.transform, p, l);
        if (l[0] > k.lo[0] - margin && l[0] < k.hi[0] + margin &&
            l[1] > k.lo[1] - margin && l[1] < k.hi[1] + margin &&
            l[2] > k.lo[2] - kPersonTallFt && l[2] < k.hi[2] - 0.5f) {
            return true;
        }
    }
    return false;
}

bool StreetNet::clearInJob(const WorldShape& shape, const Job& j, const float a[3], const float b[3], float half) {
    const float mid[3] = { 0.5f * (a[0] + b[0]), 0.5f * (a[1] + b[1]), 0.5f * (a[2] + b[2]) };
    const float reach = 0.5f * dist(a, b) + half + kPersonTallFt;
    for (const SolidRef& sr : j.solid_blocks) {
        const float r = sr.reach + reach;
        if (dist2(sr.c, mid) > r * r) continue;
        if (hitsBox(j.blocks[sr.idx], a, b, half)) return false;
    }
    if (j.fences.empty()) return true;
    return clearOf(shape, {}, j.fences, a, b, half);
}

bool StreetNet::clear(const WorldShape& shape, const float a[3], const float b[3], float half) const {
    return clearOf(shape, m_blocks, m_fences, a, b, half);
}

namespace {

void gatherPoint(const WorldShape& shape, const StreetNet::Vertex& v, uint8_t k, float off, float out[3]) {
    float e[3], n[3], u[3];
    shape.compass(v.p, e, n, u);
    const float a = static_cast<float>(k) * 0.78539816f;
    for (int c = 0; c < 3; ++c) out[c] = v.p[c] + (e[c] * std::cos(a) + n[c] * std::sin(a)) * off;
}

float gatherOffset(StreetNet::Place p) { return p == StreetNet::Place::Plaza ? 5.0f : 8.0f; }

} // namespace

bool StreetNet::gatherCenter(const WorldShape& shape, uint32_t vertex, float out[3]) const {
    if (vertex >= m_vertices.size() || m_vertices[vertex].gather == 0xFFu) return false;
    gatherPoint(shape, m_vertices[vertex], m_vertices[vertex].gather, gatherOffset(m_vertices[vertex].place), out);
    return true;
}

// ---------------------------------------------------------------- Host lists

void StreetNet::poll(double now_s) {
    if (now_s < m_nextPollS && m_nextPollS - now_s < 10.0) return;
    m_nextPollS = now_s + (m_polledAll ? kPollEveryS : 0.0);

    uint64_t h = 0;
    if (m_pollTurn == 0u) {
        std::vector<OsmBuildingInfo> prev;
        prev.swap(m_rawBuildings);
        const uint32_t n = std::min<uint32_t>(osm_city_buildings(nullptr, sizeof(OsmBuildingInfo), 0), CityNav::kMaxBuildings);
        m_rawBuildings.assign(n, OsmBuildingInfo{});
        if (n) m_rawBuildings.resize(std::min<uint32_t>(n, osm_city_buildings(m_rawBuildings.data(), sizeof(OsmBuildingInfo), n)));
        h = hashBytes(m_rawBuildings.data(), m_rawBuildings.size() * sizeof(OsmBuildingInfo));
        if (h != m_rawHash[0] && !m_groundKnown.empty()) {
            auto addDirtyZone = [&](const OsmBuildingInfo& b) {
                float lo[3] = { 0.0f, 0.0f, 0.0f };
                float hi[3] = { 0.0f, 0.0f, 0.0f };
                const bool has_hull = hasValidBounds(b.hull_min, b.hull_max);
                const bool has_site = hasValidBounds(b.site_min, b.site_max);
                if (has_hull && has_site) {
                    for (int c = 0; c < 3; ++c) {
                        lo[c] = std::min(b.hull_min[c], b.site_min[c]);
                        hi[c] = std::max(b.hull_max[c], b.site_max[c]);
                    }
                } else if (has_hull) {
                    std::memcpy(lo, b.hull_min, sizeof(lo));
                    std::memcpy(hi, b.hull_max, sizeof(hi));
                } else if (has_site) {
                    std::memcpy(lo, b.site_min, sizeof(lo));
                    std::memcpy(hi, b.site_max, sizeof(hi));
                }
                const float mid[3] = { 0.5f * (lo[0] + hi[0]), 0.5f * (lo[1] + hi[1]), 0.5f * (lo[2] + hi[2]) };
                DirtyZone z;
                toWorld(b.transform, mid, z.center);
                const float reach = 0.5f * dist(lo, hi);
                if (!std::isfinite(reach) || !std::isfinite(z.center[0]) ||
                    !std::isfinite(z.center[1]) || !std::isfinite(z.center[2])) {
                    return;
                }
                const float r = reach + 40.0f;
                z.r2 = r * r;
                m_dirtyZones.push_back(z);
            };
            std::vector<std::pair<OsmBuilding, size_t>> old_ord, new_ord;
            old_ord.reserve(prev.size());
            for (size_t i = 0; i < prev.size(); ++i) {
                if (prev[i].handle != 0u) old_ord.push_back({ prev[i].handle, i });
            }
            new_ord.reserve(m_rawBuildings.size());
            for (size_t i = 0; i < m_rawBuildings.size(); ++i) {
                if (m_rawBuildings[i].handle != 0u) new_ord.push_back({ m_rawBuildings[i].handle, i });
            }
            std::sort(old_ord.begin(), old_ord.end());
            std::sort(new_ord.begin(), new_ord.end());
            size_t oi = 0, ni = 0;
            while (oi < old_ord.size() && ni < new_ord.size()) {
                if (old_ord[oi].first < new_ord[ni].first) {
                    addDirtyZone(prev[old_ord[oi].second]);
                    ++oi;
                } else if (new_ord[ni].first < old_ord[oi].first) {
                    addDirtyZone(m_rawBuildings[new_ord[ni].second]);
                    ++ni;
                } else {
                    const OsmBuildingInfo& ob = prev[old_ord[oi].second];
                    const OsmBuildingInfo& nb = m_rawBuildings[new_ord[ni].second];
                    if (buildingGeometryChanged(ob, nb)) {
                        addDirtyZone(nb);
                        if (buildingBoundsOrTransformChanged(ob, nb)) addDirtyZone(ob);
                    }
                    ++oi;
                    ++ni;
                }
            }
            for (; oi < old_ord.size(); ++oi) addDirtyZone(prev[old_ord[oi].second]);
            for (; ni < new_ord.size(); ++ni) addDirtyZone(m_rawBuildings[new_ord[ni].second]);
        }
    } else if (m_pollTurn == 1u) {
        const uint32_t n = std::min<uint32_t>(osm_world_roads(nullptr, sizeof(OsmRoadSegment), 0), CityNav::kMaxRoads);
        m_rawRoads.assign(n, OsmRoadSegment{});
        if (n) m_rawRoads.resize(std::min<uint32_t>(n, osm_world_roads(m_rawRoads.data(), sizeof(OsmRoadSegment), n)));
        h = hashBytes(m_rawRoads.data(), m_rawRoads.size() * sizeof(OsmRoadSegment));
        if (h != m_rawHash[1] && !m_groundKnown.empty()) {
            m_dirtyAllGround = true;
        }
    } else {
        const uint32_t n = std::min<uint32_t>(osm_city_fences(nullptr, sizeof(OsmFenceSegment), 0), CityNav::kMaxFences);
        m_rawFences.assign(n, OsmFenceSegment{});
        if (n) m_rawFences.resize(std::min<uint32_t>(n, osm_city_fences(m_rawFences.data(), sizeof(OsmFenceSegment), n)));
        h = hashBytes(m_rawFences.data(), m_rawFences.size() * sizeof(OsmFenceSegment));
    }
    if (h != m_rawHash[m_pollTurn]) {
        m_rawHash[m_pollTurn] = h;
        m_rawChanged = true;
    }
    if (m_pollTurn == 2u) m_polledAll = true;
    m_pollTurn = (m_pollTurn + 1u) % 3u;
}

// ---------------------------------------------------------------- Building the net

uint32_t StreetNet::addVertex(Job& j, const float p[3], Place place, bool weld) {
    const int32_t c[3] = { cellOf(p[0]), cellOf(p[1]), cellOf(p[2]) };
    if (weld) {
        uint32_t found = kNone;
        float best = kWeldFt * kWeldFt;
        eachNear(j, p, [&](uint32_t i) {
            const float d = dist2(j.vertices[i].p, p);
            if (d < best && j.vertices[i].place == Place::Road) {
                best = d;
                found = i;
            }
        });
        if (found != kNone) return found;
    }
    Vertex v;
    std::memcpy(v.p, p, sizeof(v.p));
    v.key = placeKey(p) ^ (static_cast<uint64_t>(place) << 60);
    v.place = place;
    for (uint32_t b = 0; b < j.blocks.size(); ++b) {
        const Block& k = j.blocks[b];
        if (!k.dome || dist2(k.center, p) > k.reach * k.reach) continue;
        float l[3];
        toLocal(k.info.transform, p, l);
        if (l[0] > k.lo[0] && l[0] < k.hi[0] && l[1] > k.lo[1] && l[1] < k.hi[1] && l[2] > k.lo[2] - 8.0f && l[2] < k.hi[2]) {
            v.enclosure = static_cast<uint16_t>(b + 1u);
            v.in_enclosure = true;
            break;
        }
    }
    const uint32_t idx = static_cast<uint32_t>(j.vertices.size());
    const uint32_t b = bucketOf(c[0], c[1], c[2]);
    j.vertices.push_back(v);
    j.vertex_block.push_back(kNone);
    j.next.push_back(j.head[b]);
    j.head[b] = static_cast<int32_t>(idx);
    return idx;
}

// Every place in the 27 cells around p, so all within 32 ft and some beyond.
template <typename F>
void StreetNet::eachNear(const Job& j, const float p[3], F&& f) const {
    const int32_t c[3] = { cellOf(p[0]), cellOf(p[1]), cellOf(p[2]) };
    uint32_t seen[27];
    int n = 0;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            for (int z = -1; z <= 1; ++z) {
                const uint32_t b = bucketOf(c[0] + x, c[1] + y, c[2] + z);
                bool again = false;
                for (int i = 0; i < n; ++i) again = again || seen[i] == b;
                if (again) continue;
                seen[n++] = b;
                for (int32_t i = j.head[b]; i >= 0; i = j.next[static_cast<size_t>(i)]) f(static_cast<uint32_t>(i));
            }
        }
    }
}

void StreetNet::addLink(Job& j, uint32_t a, uint32_t b, float half, bool road) {
    if (a == b || a == kNone || b == kNone) return;
    if (j.vertices[a].enclosure != j.vertices[b].enclosure) return;
    j.raw.push_back({ a, b, half, road });
}

// A way across open ground, with places in between so that the ground under it is looked up.
void StreetNet::addPath(const WorldShape& shape, Job& j, uint32_t a, uint32_t b) {
    const float pa[3] = { j.vertices[a].p[0], j.vertices[a].p[1], j.vertices[a].p[2] };
    const float pb[3] = { j.vertices[b].p[0], j.vertices[b].p[1], j.vertices[b].p[2] };
    const int n = std::max(1, static_cast<int>(std::ceil(dist(pa, pb) / 56.0f)));
    if (n <= 1) {
        addLink(j, a, b, 2.5f, false);
        return;
    }
    const bool both_enclosed = j.vertices[a].in_enclosure && j.vertices[b].in_enclosure;
    const uint32_t shared_plat = (j.vertices[a].platform_id == j.vertices[b].platform_id) ? j.vertices[a].platform_id : 0u;
    std::vector<std::array<float, 3>> pts(static_cast<size_t>(n + 1));
    for (int s = 0; s <= n; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(n);
        for (int c = 0; c < 3; ++c) pts[static_cast<size_t>(s)][c] = pa[c] + (pb[c] - pa[c]) * t;
    }
    const float mid[3] = { 0.5f * (pa[0] + pb[0]), 0.5f * (pa[1] + pb[1]), 0.5f * (pa[2] + pb[2]) };
    float u[3], perp[3];
    shape.up(mid, u);
    const float dir[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
    cross(dir, u, perp);
    const float pl = std::sqrt(dot(perp, perp));
    if (pl > 1.0e-4f) {
        for (int c = 0; c < 3; ++c) perp[c] /= pl;
        const uint64_t h = j.vertices[a].key ^ (j.vertices[b].key * 0x9e3779b97f4a7c15ull);
        const float mag = 3.0f + static_cast<float>((h >> 8) % 401ull) * 0.01f; // 3.0..7.0 ft
        const float curve = ((h & 1ull) ? 1.0f : -1.0f) * mag;
        for (int s = 1; s < n; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(n);
            const float off = curve * std::sin(3.14159265f * t);
            float cand[3];
            for (int c = 0; c < 3; ++c) cand[c] = pts[static_cast<size_t>(s)][c] + perp[c] * off;
            if (!insideInJob(j, cand, 1.5f) &&
                clearInJob(shape, j, pts[static_cast<size_t>(s - 1)].data(), cand, 1.5f) &&
                clearInJob(shape, j, cand, pts[static_cast<size_t>(s + 1)].data(), 1.5f)) {
                pts[static_cast<size_t>(s)] = { cand[0], cand[1], cand[2] };
            }
        }
    }
    uint32_t prev = a;
    for (int s = 1; s < n; ++s) {
        const uint32_t v = addVertex(j, pts[static_cast<size_t>(s)].data(), Place::Path, false);
        j.vertices[v].platform_id = shared_plat;
        if (both_enclosed) j.vertices[v].in_enclosure = true;
        addLink(j, prev, v, 2.5f, false);
        prev = v;
    }
    addLink(j, prev, b, 2.5f, false);
}

// Where no street passes, people walk round the building: a place at each corner, tied to the door.
void StreetNet::addYard(const WorldShape& shape, Job& j, const Block& k, uint32_t apron) {
    for (const Vertex& v : j.vertices) {
        if (v.place == Place::Road && dist(v.p, k.center) < 220.0f + k.reach) return;
    }
    const float door_p[3] = { j.vertices[apron].p[0], j.vertices[apron].p[1], j.vertices[apron].p[2] };
    float l[3];
    toLocal(k.info.transform, door_p, l);
    uint32_t at[4];
    for (int c = 0; c < 4; ++c) {
        const float q[3] = { (c == 1 || c == 2) ? k.hi[0] + 6.0f : k.lo[0] - 6.0f, c >= 2 ? k.hi[1] + 6.0f : k.lo[1] - 6.0f, l[2] };
        float p[3];
        toWorld(k.info.transform, q, p);
        at[c] = addVertex(j, p, Place::Yard, false);
        j.vertices[at[c]].platform_id = k.info.platform_id;
        if (k.info.enclosure_id != 0u) j.vertices[at[c]].in_enclosure = true;
        j.yard_anchors.push_back(at[c]);
    }
    for (int c = 0; c < 4; ++c) {
        const uint32_t a = at[c], b = at[(c + 1) % 4];
        if (clearInJob(shape, j, j.vertices[a].p, j.vertices[b].p, 1.5f)) addPath(shape, j, a, b);
        if (clearInJob(shape, j, j.vertices[a].p, door_p, 1.5f)) addPath(shape, j, a, apron);
    }
}

void StreetNet::startJob(const float focus[3]) {
    Job& j = m_job;
    j.stage = Stage::Blocks;
    j.i = j.sub = 0;
    std::memcpy(j.focus, focus, sizeof(j.focus));
    j.vertices.clear();
    j.raw.clear();
    j.links.clear();
    j.doors.clear();
    j.blocks.clear();
    j.solid_blocks.clear();
    j.walled_platforms.clear();
    j.fences.clear();
    j.square_anchors.clear();
    j.gate_anchors.clear();
    j.yard_anchors.clear();
    j.frontage_verts.clear();
    j.vertex_block.clear();
    j.head.assign(kBuckets, -1);
    j.next.clear();
    j.gather_centers.clear();
    j.crossings_end = 0;
    j.lanes_end = 0;
    j.has_roads = false;
    m_rawChanged = false;
}

bool StreetNet::stepJob(const WorldShape& shape, WorkBudget& budget) {
    Job& j = m_job;
    auto nextStage = [&](Stage s) { j.stage = s; j.i = 0; j.sub = 0; };

    while (true) {
        switch (j.stage) {
        case Stage::Idle:
            return false;

        case Stage::Blocks:
            for (; j.i < m_rawBuildings.size(); ++j.i) {
                if (!budget.spend(3u)) return false;
                const OsmBuildingInfo& b = m_rawBuildings[j.i];
                if (b.handle == 0u || b.is_undersea != 0u) continue;
                Block k;
                k.info = b;
                const bool has_hull = b.hull_max[0] > b.hull_min[0] + 0.1f && b.hull_max[1] > b.hull_min[1] + 0.1f;
                std::memcpy(k.lo, has_hull ? b.hull_min : b.site_min, sizeof(k.lo));
                std::memcpy(k.hi, has_hull ? b.hull_max : b.site_max, sizeof(k.hi));
                k.ground_z = blockGroundZ(b);
                if (!has_hull && k.hi[2] < k.ground_z + 8.0f) k.hi[2] = k.ground_z + 12.0f;
                const float mid[3] = { 0.5f * (k.lo[0] + k.hi[0]), 0.5f * (k.lo[1] + k.hi[1]), 0.5f * (k.lo[2] + k.hi[2]) };
                toWorld(b.transform, mid, k.center);
                k.reach = 0.5f * dist(k.lo, k.hi);
                if (!std::isfinite(k.reach) || dist(k.center, j.focus) - k.reach > kRadiusFt) continue;
                k.category = CityNav::classifyBuildingIndustry(b);
                k.deck = isPlatform(b.industry_type);
                k.dome = b.industry_type == 129u;
                k.square = isSquare(b.industry_type);
                k.solid = isSolid(b, k.lo, k.hi, k.ground_z);
                j.blocks.push_back(k);
            }
            for (uint32_t bi = 0; bi < j.blocks.size(); ++bi) {
                Block& k = j.blocks[bi];
                if (k.solid) {
                    j.solid_blocks.push_back({ { k.center[0], k.center[1], k.center[2] }, k.reach, bi });
                }
                if (!k.deck || k.info.platform_id == 0u) continue;
                uint32_t bld_count = 0u;
                const float deck_z = platformDeckZ(k, j.blocks, &bld_count);
                k.building_count = bld_count;
                k.has_buildings = bld_count > 0u;
                k.deck_z = deck_z;
                k.walled = (k.hi[2] - deck_z > 6.0f) || (k.info.entrance_count > 0u);
                if (k.walled) j.walled_platforms.push_back(k.info.platform_id);
                const float lp[3] = { 0.5f * (k.lo[0] + k.hi[0]), 0.5f * (k.lo[1] + k.hi[1]), deck_z };
                float wp[3];
                toWorld(k.info.transform, lp, wp);
                k.deck_alt = static_cast<float>(shape.altitude(wp));
                k.has_deck_alt = true;
            }
            nextStage(Stage::Fences);
            break;

        case Stage::Fences:
            for (; j.i < m_rawFences.size(); ++j.i) {
                if (!budget.spend(1u)) return false;
                const OsmFenceSegment& s = m_rawFences[j.i];
                Fence f;
                for (int a = 0; a < 3; ++a) {
                    f.a[a] = s.start_xyz[a];
                    f.b[a] = s.end_xyz[a];
                    f.mid[a] = 0.5f * (f.a[a] + f.b[a]);
                }
                f.reach = 0.5f * dist(f.a, f.b);
                if (dist(f.mid, j.focus) - f.reach <= kRadiusFt) j.fences.push_back(f);
            }
            nextStage(Stage::Roads);
            break;

        case Stage::Roads:
            for (; j.i < m_rawRoads.size(); ++j.i) {
                if (!budget.spend(20u)) return false;
                const OsmRoadSegment& r = m_rawRoads[j.i];
                if ((r.flags & (2u | 8u)) != 0u) continue; // tunnels, and roads still being built
                const float len = dist(r.start_xyz, r.end_xyz);
                if (!(len > 1.0f) || len > 20000.0f) continue;
                const int n = std::max(1, static_cast<int>(std::ceil(len / kVertexSpacingFt)));
                const float half = std::max(2.5f, std::min(18.0f, 0.5f * r.width_ft - 2.0f));
                uint32_t prev = kNone;
                for (int s = 0; s <= n; ++s) {
                    const float t = static_cast<float>(s) / static_cast<float>(n);
                    float p[3];
                    for (int a = 0; a < 3; ++a) p[a] = r.start_xyz[a] + (r.end_xyz[a] - r.start_xyz[a]) * t;
                    if (dist2(p, j.focus) > kRadiusFt * kRadiusFt) {
                        prev = kNone;
                        continue;
                    }
                    const uint32_t v = addVertex(j, p, Place::Road, true);
                    if (j.vertices[v].platform_id == 0u) {
                        const float alt = static_cast<float>(shape.altitude(p));
                        for (Block& k : j.blocks) {
                            if (!k.deck || k.info.platform_id == 0u || !k.has_deck_alt) continue;
                            const float kr = k.reach + 20.0f;
                            if (dist2(k.center, p) > kr * kr) continue;
                            if (std::fabs(alt - k.deck_alt) > 18.0f) continue;
                            float l[3];
                            toLocal(k.info.transform, p, l);
                            if (l[0] >= k.lo[0] && l[0] <= k.hi[0] && l[1] >= k.lo[1] && l[1] <= k.hi[1]) {
                                j.vertices[v].platform_id = k.info.platform_id;
                                k.has_roads = true;
                                break;
                            }
                        }
                    }
                    j.has_roads = true;
                    addLink(j, prev, v, half, true);
                    prev = v;
                }
            }
            nextStage(Stage::Doors);
            break;

        case Stage::Doors:
            for (; j.i < j.blocks.size(); ++j.i) {
                if (!budget.spend(20u)) return false;
                const Block& k = j.blocks[j.i];
                const OsmBuildingInfo& b = k.info;
                if (k.square) {
                    // A square: nine places across it. Where a tree or a fountain stands the ground lookup rules it out.
                    float sx0 = k.lo[0], sx1 = k.hi[0], sy0 = k.lo[1], sy1 = k.hi[1];
                    const bool has_site_xy = std::isfinite(b.site_min[0]) && std::isfinite(b.site_max[0]) &&
                                             std::isfinite(b.site_min[1]) && std::isfinite(b.site_max[1]) &&
                                             b.site_max[0] > b.site_min[0] + 0.1f && b.site_max[1] > b.site_min[1] + 0.1f;
                    if (has_site_xy &&
                        ((b.site_max[0] - b.site_min[0]) > (k.hi[0] - k.lo[0]) + 0.1f ||
                         (b.site_max[1] - b.site_min[1]) > (k.hi[1] - k.lo[1]) + 0.1f)) {
                        sx0 = b.site_min[0];
                        sx1 = b.site_max[0];
                        sy0 = b.site_min[1];
                        sy1 = b.site_max[1];
                    }
                    uint32_t at[9];
                    const float z = k.ground_z;
                    for (int c = 0; c < 9; ++c) {
                        const float fx = 0.15f + 0.35f * static_cast<float>(c % 3);
                        const float fy = 0.15f + 0.35f * static_cast<float>(c / 3);
                        const float l[3] = { sx0 + (sx1 - sx0) * fx, sy0 + (sy1 - sy0) * fy, z };
                        float p[3];
                        toWorld(b.transform, l, p);
                        at[c] = addVertex(j, p, Place::Plaza, false);
                        j.vertices[at[c]].platform_id = b.platform_id;
                        if (b.enclosure_id != 0u) j.vertices[at[c]].in_enclosure = true;
                    }
                    for (int c = 0; c < 9; ++c) {
                        if (c % 3 < 2) addPath(shape, j, at[c], at[c + 1]);
                        if (c / 3 < 2) addPath(shape, j, at[c], at[c + 3]);
                    }
                    for (int idx : { 1, 3, 5, 7 }) {
                        j.square_anchors.push_back(at[idx]);
                    }
                }
                if (k.deck && b.under_construction == 0u && b.design_loaded != 0u && b.entrance_count > 0u) {
                    const uint32_t gn = std::min<uint32_t>(b.entrance_count, static_cast<uint32_t>(OSM_BUILDING_MAX_ENTRANCES));
                    const float cx = 0.5f * (k.lo[0] + k.hi[0]);
                    const float cy = 0.5f * (k.lo[1] + k.hi[1]);
                    for (uint32_t d = 0; d < gn; ++d) {
                        float l[3];
                        toLocal(b.transform, b.entrances[d], l);
                        float dx = l[0] - cx;
                        float dy = l[1] - cy;
                        const float dl = std::sqrt(dx * dx + dy * dy);
                        if (dl > 1.0e-4f) {
                            dx /= dl;
                            dy /= dl;
                        } else {
                            dx = 0.0f;
                            dy = 1.0f;
                        }
                        const float lg[3] = { l[0], l[1], k.ground_z };
                        const float li[3] = { l[0] - dx * 14.0f, l[1] - dy * 14.0f, k.ground_z };
                        const float lo[3] = { l[0] + dx * 24.0f, l[1] + dy * 24.0f, k.ground_z };
                        float pg[3], pi[3], po[3];
                        toWorld(b.transform, lg, pg);
                        toWorld(b.transform, li, pi);
                        toWorld(b.transform, lo, po);
                        const uint32_t vg = addVertex(j, pg, Place::Path, false);
                        const uint32_t vi = addVertex(j, pi, Place::Path, false);
                        const uint32_t vo = addVertex(j, po, Place::Path, false);
                        j.vertices[vg].is_gate = true;
                        j.vertices[vi].is_gate = true;
                        j.vertices[vo].is_gate = true;
                        j.vertices[vg].platform_id = b.platform_id;
                        j.vertices[vi].platform_id = b.platform_id;
                        j.vertices[vo].platform_id = 0u;
                        if (b.enclosure_id != 0u) {
                            j.vertices[vg].in_enclosure = true;
                            j.vertices[vi].in_enclosure = true;
                            j.vertices[vo].in_enclosure = true;
                        }
                        addLink(j, vi, vg, 1.5f, false);
                        addLink(j, vg, vo, 1.5f, false);
                        j.gate_anchors.push_back(vi);
                        j.gate_anchors.push_back(vo);
                    }
                }
                if (k.category == CityBuildingCategory::Infrastructure || b.under_construction != 0u) continue;
                const uint32_t n = (b.design_loaded != 0u) ? std::min<uint32_t>(b.entrance_count, static_cast<uint32_t>(OSM_BUILDING_MAX_ENTRANCES)) : 0u;
                int primary_side = 3; // local +Y (k.hi[1]) fallback
                uint32_t face_aprons[OSM_BUILDING_MAX_ENTRANCES];
                int face_apron_sides[OSM_BUILDING_MAX_ENTRANCES];
                uint32_t face_apron_count = 0u;
                for (uint32_t d = 0; d < std::max<uint32_t>(n, 1u); ++d) {
                    float l[3] = { 0.5f * (k.lo[0] + k.hi[0]), k.hi[1], k.ground_z };
                    if (n > 0u) toLocal(b.transform, b.entrances[d], l);
                    const float gap[4] = { l[0] - k.lo[0], k.hi[0] - l[0], l[1] - k.lo[1], k.hi[1] - l[1] };
                    int side = 0;
                    for (int s = 1; s < 4; ++s) {
                        if (gap[s] < gap[side]) side = s;
                    }
                    if (d == 0u) primary_side = (n > 0u) ? side : 3;
                    const int axis = side / 2;
                    const float out = (side % 2) ? 1.0f : -1.0f;
                    float lo[3] = { l[0], l[1], k.ground_z }, li[3] = { l[0], l[1], l[2] };
                    const float base_push = std::max(0.0f, gap[side]) + 4.0f;
                    float push = base_push;
                    if (l[2] > k.ground_z + 1.5f) {
                        const float ramp_run = std::max(0.0f, l[2] - k.ground_z) * 1.6f;
                        const float want_push = std::max(base_push, ramp_run + 4.0f);
                        if (want_push > base_push + 0.1f) {
                            const Block* plat_blk = nullptr;
                            if (b.platform_id != 0u) {
                                for (const Block& pb : j.blocks) {
                                    if (pb.deck && pb.walled && pb.info.platform_id == b.platform_id) {
                                        plat_blk = &pb;
                                        break;
                                    }
                                }
                            }
                            auto pointOk = [&](float cand_push) -> bool {
                                float cl[3] = { l[0], l[1], k.ground_z };
                                cl[axis] = l[axis] + out * cand_push;
                                float cp[3];
                                toWorld(b.transform, cl, cp);
                                if (insideInJob(j, cp, 1.0f)) return false;
                                if (plat_blk) {
                                    float pl[3];
                                    toLocal(plat_blk->info.transform, cp, pl);
                                    constexpr float kWallMargin = 22.0f;
                                    if (pl[0] < plat_blk->lo[0] + kWallMargin || pl[0] > plat_blk->hi[0] - kWallMargin ||
                                        pl[1] < plat_blk->lo[1] + kWallMargin || pl[1] > plat_blk->hi[1] - kWallMargin) {
                                        return false;
                                    }
                                }
                                return true;
                            };
                            if (pointOk(want_push)) {
                                push = want_push;
                            } else {
                                float best = base_push;
                                for (int step = 1; step <= 8; ++step) {
                                    const float t = static_cast<float>(step) / 8.0f;
                                    const float cand = base_push + (want_push - base_push) * t;
                                    if (pointOk(cand)) best = cand;
                                    else break;
                                }
                                push = best;
                            }
                        }
                    }
                    lo[axis] = l[axis] + out * push;
                    li[axis] = l[axis] - out * 2.5f;
                    Door door;
                    door.building = b.handle;
                    door.block = j.i;
                    door.enclosure_id = b.enclosure_id;
                    door.category = k.category;
                    toWorld(b.transform, li, door.inside);
                    if (n > 0u) {
                        toWorld(b.transform, l, door.threshold);
                        door.has_threshold = (l[2] > k.ground_z + 1.5f) || (dist(lo, l) > 5.0f);
                    }
                    float p[3];
                    toWorld(b.transform, lo, p);
                    door.key = placeKey(p);
                    door.apron = addVertex(j, p, Place::Apron, false);
                    j.vertices[door.apron].platform_id = b.platform_id;
                    if (b.enclosure_id != 0u) j.vertices[door.apron].in_enclosure = true;
                    j.vertices[door.apron].door = static_cast<uint32_t>(j.doors.size());
                    j.doors.push_back(door);
                    if (face_apron_count < static_cast<uint32_t>(OSM_BUILDING_MAX_ENTRANCES)) {
                        face_aprons[face_apron_count] = door.apron;
                        face_apron_sides[face_apron_count] = side;
                        ++face_apron_count;
                    }
                    if (d == 0u && k.solid && j.blocks.size() <= 8u) addYard(shape, j, k, door.apron);
                }
                if (k.solid) {
                    const int faxis = primary_side / 2;
                    const int saxis = 1 - faxis;
                    const float fpos = (primary_side % 2) ? (k.hi[faxis] + 5.0f) : (k.lo[faxis] - 5.0f);
                    const float span = k.hi[saxis] - k.lo[saxis];
                    if (span > 1.0f) {
                        const int segs = std::max(1, static_cast<int>(std::ceil(span / kVertexSpacingFt)));
                        std::vector<uint32_t> fverts;
                        fverts.reserve(static_cast<size_t>(segs + 1));
                        for (int s = 0; s <= segs; ++s) {
                            const float t = static_cast<float>(s) / static_cast<float>(segs);
                            float fl[3] = { 0.0f, 0.0f, k.ground_z };
                            fl[faxis] = fpos;
                            fl[saxis] = k.lo[saxis] + span * t;
                            float fp[3];
                            toWorld(b.transform, fl, fp);
                            if (dist2(fp, j.focus) > kRadiusFt * kRadiusFt || insideInJob(j, fp, 1.0f)) {
                                fverts.push_back(kNone);
                                continue;
                            }
                            const uint32_t fv = addVertex(j, fp, Place::Frontage, false);
                            j.vertices[fv].platform_id = b.platform_id;
                            if (b.enclosure_id != 0u) j.vertices[fv].in_enclosure = true;
                            j.vertex_block[fv] = j.i;
                            j.frontage_verts.push_back(fv);
                            fverts.push_back(fv);
                        }
                        for (size_t s = 1; s < fverts.size(); ++s) {
                            if (fverts[s - 1] != kNone && fverts[s] != kNone &&
                                clearInJob(shape, j, j.vertices[fverts[s - 1]].p, j.vertices[fverts[s]].p, 1.2f)) {
                                addLink(j, fverts[s - 1], fverts[s], 3.5f, false);
                            }
                        }
                        for (uint32_t a = 0; a < face_apron_count; ++a) {
                            if (face_apron_sides[a] != primary_side) continue;
                            const uint32_t ap = face_aprons[a];
                            bool linked = false;
                            uint32_t nearest_fv = kNone;
                            float nearest_d2 = 1.0e30f;
                            for (uint32_t fv : fverts) {
                                if (fv == kNone) continue;
                                const float d2 = dist2(j.vertices[ap].p, j.vertices[fv].p);
                                if (d2 <= (kVertexSpacingFt + 8.0f) * (kVertexSpacingFt + 8.0f)) {
                                    if (clearInJob(shape, j, j.vertices[ap].p, j.vertices[fv].p, 1.2f)) {
                                        addLink(j, ap, fv, 3.5f, false);
                                        linked = true;
                                    }
                                } else if (d2 < nearest_d2) {
                                    nearest_d2 = d2;
                                    nearest_fv = fv;
                                }
                            }
                            if (!linked && nearest_fv != kNone &&
                                clearInJob(shape, j, j.vertices[ap].p, j.vertices[nearest_fv].p, 1.2f)) {
                                addLink(j, ap, nearest_fv, 3.5f, false);
                            }
                        }
                    }
                }
            }
            nextStage(Stage::Decks);
            break;

        case Stage::Decks:
            for (; j.i < j.blocks.size(); ++j.i) {
                const Block& k = j.blocks[j.i];
                if (!k.deck) continue;
                if (!budget.spend(200u)) return false;
                // The deck lies where the lowest building on it stands, or at the top of an empty platform.
                const float z = k.has_buildings ? k.deck_z : k.hi[2];
                const bool open_deck = !k.has_roads && k.building_count < 3u;
                const float w = k.hi[0] - k.lo[0] - 12.0f, h = k.hi[1] - k.lo[1] - 12.0f;
                if (w < 8.0f || h < 8.0f) continue;
                const int nx = std::min(24, 1 + static_cast<int>(std::ceil(w / kDeckStepFt)));
                const int ny = std::min(24, 1 + static_cast<int>(std::ceil(h / kDeckStepFt)));
                std::vector<uint32_t> at(static_cast<size_t>(nx * ny), kNone);
                for (int y = 0; y < ny; ++y) {
                    for (int x = 0; x < nx; ++x) {
                        const float l[3] = { k.lo[0] + 6.0f + w * static_cast<float>(x) / static_cast<float>(nx - 1),
                                             k.lo[1] + 6.0f + h * static_cast<float>(y) / static_cast<float>(ny - 1), z };
                        float p[3];
                        toWorld(k.info.transform, l, p);
                        if (dist2(p, j.focus) > kRadiusFt * kRadiusFt || insideInJob(j, p, 3.0f)) continue;
                        const uint32_t v = addVertex(j, p, Place::Deck, false);
                        j.vertices[v].platform_id = k.info.platform_id;
                        j.vertices[v].on_empty_deck = open_deck;
                        if (k.info.enclosure_id != 0u) j.vertices[v].in_enclosure = true;
                        at[static_cast<size_t>(y * nx + x)] = v;
                        const uint32_t left = x ? at[static_cast<size_t>(y * nx + x - 1)] : kNone;
                        const uint32_t down = y ? at[static_cast<size_t>((y - 1) * nx + x)] : kNone;
                        const uint32_t dl = (x && y) ? at[static_cast<size_t>((y - 1) * nx + x - 1)] : kNone;
                        const uint32_t dr = (x + 1 < nx && y) ? at[static_cast<size_t>((y - 1) * nx + x + 1)] : kNone;
                        if (left != kNone && clearInJob(shape, j, j.vertices[left].p, p, 2.0f)) addLink(j, left, v, 4.0f, false);
                        if (down != kNone && clearInJob(shape, j, j.vertices[down].p, p, 2.0f)) addLink(j, down, v, 4.0f, false);
                        if (dl != kNone && clearInJob(shape, j, j.vertices[dl].p, p, 2.0f)) addLink(j, dl, v, 4.0f, false);
                        if (dr != kNone && clearInJob(shape, j, j.vertices[dr].p, p, 2.0f)) addLink(j, dr, v, 4.0f, false);
                    }
                }
            }
            j.crossings_end = static_cast<uint32_t>(j.vertices.size());
            for (uint32_t vi = 0; vi < j.crossings_end; ++vi) {
                j.vertices[vi].alt = static_cast<float>(shape.altitude(j.vertices[vi].p));
            }
            nextStage(Stage::Crossings);
            break;

        case Stage::Crossings: {
            // Streets that cross or end beside each other, plus adjacent building frontages along a row.
            auto isWalledPlat = [&](uint32_t plat_id) -> bool {
                if (plat_id == 0u) return false;
                for (uint32_t wp : j.walled_platforms) {
                    if (wp == plat_id) return true;
                }
                return false;
            };
            for (; j.i < j.crossings_end; ++j.i) {
                const Vertex v = j.vertices[j.i];
                if (v.place == Place::Apron || v.place == Place::Path) continue;
                if (v.place == Place::Frontage) {
                    if (!budget.spend(4u)) return false;
                    const float alt = v.alt;
                    const uint32_t my_blk = j.vertex_block[j.i];
                    struct Near { float d; uint32_t i; };
                    Near near[8];
                    int n = 0;
                    for (uint32_t o : j.frontage_verts) {
                        if (o == j.i || j.vertex_block[o] == my_blk) continue;
                        const Vertex& w = j.vertices[o];
                        const float dx = w.p[0] - v.p[0];
                        if (dx > 90.0f || dx < -90.0f) continue;
                        const float dy = w.p[1] - v.p[1];
                        if (dy > 90.0f || dy < -90.0f) continue;
                        if (w.platform_id != v.platform_id || w.enclosure != v.enclosure) continue;
                        const float dz = w.p[2] - v.p[2];
                        const float d = dx * dx + dy * dy + dz * dz;
                        if (d > 90.0f * 90.0f || (n == 8 && d >= near[7].d)) continue;
                        if (std::fabs(w.alt - alt) > 6.0f) continue;
                        int s = std::min(n, 7);
                        for (; s > 0 && near[s - 1].d > d; --s) near[s] = near[s - 1];
                        near[s] = { d, o };
                        n = std::min(n + 1, 8);
                    }
                    int added = 0;
                    for (int s = 0; s < n && added < 2; ++s) {
                        if (!clearInJob(shape, j, v.p, j.vertices[near[s].i].p, 1.5f)) continue;
                        addLink(j, j.i, near[s].i, 3.5f, false);
                        ++added;
                    }
                    continue;
                }
                const uint32_t cross_cost = (v.place == Place::Road && v.platform_id != 0u) ? 12u : 4u;
                if (!budget.spend(cross_cost)) return false;
                uint32_t pick[3] = { kNone, kNone, kNone };
                float pd[3] = { 30.0f * 30.0f, 30.0f * 30.0f, 30.0f * 30.0f };
                const bool v_walled = isWalledPlat(v.platform_id);
                eachNear(j, v.p, [&](uint32_t o) {
                    if (o <= j.i) return;
                    const Vertex& w = j.vertices[o];
                    if (w.place == Place::Apron || w.place == Place::Path || w.place == Place::Frontage) return;
                    if (v.place != Place::Road && w.place != Place::Road && v.platform_id != w.platform_id) return;
                    if (!(v.place == Place::Road && w.place == Place::Road) &&
                        (v_walled || isWalledPlat(w.platform_id)) && v.platform_id != w.platform_id) return;
                    const float d = dist2(w.p, v.p);
                    for (int s = 0; s < 3; ++s) {
                        if (d >= pd[s]) continue;
                        for (int m = 2; m > s; --m) { pd[m] = pd[m - 1]; pick[m] = pick[m - 1]; }
                        pd[s] = d;
                        pick[s] = o;
                        break;
                    }
                });
                bool has_non_road = false;
                for (uint32_t o : pick) {
                    if (o == kNone) continue;
                    if (std::fabs(j.vertices[o].alt - v.alt) > 5.0f) continue;
                    if (!clearInJob(shape, j, v.p, j.vertices[o].p, 1.5f)) continue;
                    addLink(j, j.i, o, 2.5f, false);
                    if (j.vertices[o].place != Place::Road) has_non_road = true;
                }
                if (v.place == Place::Road && v.platform_id != 0u && !has_non_road) {
                    struct Near { float d; uint32_t i; };
                    Near near[6];
                    int n = 0;
                    for (uint32_t o = 0; o < j.crossings_end; ++o) {
                        if (o == j.i) continue;
                        const Vertex& w = j.vertices[o];
                        if (w.place != Place::Deck && w.place != Place::Frontage &&
                            w.place != Place::Apron && w.place != Place::Plaza) continue;
                        if (w.platform_id != v.platform_id || w.enclosure != v.enclosure) continue;
                        const float dx = w.p[0] - v.p[0];
                        if (dx > 95.0f || dx < -95.0f) continue;
                        const float dy = w.p[1] - v.p[1];
                        if (dy > 95.0f || dy < -95.0f) continue;
                        const float dz = w.p[2] - v.p[2];
                        const float d = dx * dx + dy * dy + dz * dz;
                        if (d > 95.0f * 95.0f || (n == 6 && d >= near[5].d)) continue;
                        if (std::fabs(w.alt - v.alt) > 8.0f) continue;
                        int s = std::min(n, 5);
                        for (; s > 0 && near[s - 1].d > d; --s) near[s] = near[s - 1];
                        near[s] = { d, o };
                        n = std::min(n + 1, 6);
                    }
                    int added = 0;
                    for (int s = 0; s < n && added < 2; ++s) {
                        if (!clearInJob(shape, j, v.p, j.vertices[near[s].i].p, 1.5f)) continue;
                        addLink(j, j.i, near[s].i, 3.5f, false);
                        ++added;
                    }
                }
            }
            nextStage(Stage::DoorLinks);
            break;
        }

        case Stage::DoorLinks: {
            const uint32_t n_doors = static_cast<uint32_t>(j.doors.size());
            const uint32_t n_squares = static_cast<uint32_t>(j.square_anchors.size());
            const uint32_t n_gates = static_cast<uint32_t>(j.gate_anchors.size());
            const uint32_t n_yards = static_cast<uint32_t>(j.yard_anchors.size());
            const uint32_t total = n_doors + n_squares + n_gates + n_yards;
            auto isGateAnchor = [&](uint32_t idx) {
                for (uint32_t g : j.gate_anchors) {
                    if (g == idx) return true;
                }
                return false;
            };
            auto isWalledPlat = [&](uint32_t plat_id) -> bool {
                if (plat_id == 0u) return false;
                for (uint32_t wp : j.walled_platforms) {
                    if (wp == plat_id) return true;
                }
                return false;
            };
            const uint32_t link_cost = std::max<uint32_t>(4u, static_cast<uint32_t>(j.crossings_end / 120u) + 4u);
            for (; j.i < total; ++j.i) {
                uint32_t from = kNone;
                if (j.i < n_doors) {
                    from = j.doors[j.i].apron;
                } else if (j.i < n_doors + n_squares) {
                    from = j.square_anchors[j.i - n_doors];
                } else if (j.i < n_doors + n_squares + n_gates) {
                    from = j.gate_anchors[j.i - n_doors - n_squares];
                } else {
                    from = j.yard_anchors[j.i - n_doors - n_squares - n_gates];
                }
                if (!budget.spend(link_cost)) return false;

                const Vertex v = j.vertices[from];
                const bool v_walled = isWalledPlat(v.platform_id);
                const float alt = v.alt;
                const uint32_t own_block = (v.door != kNone) ? j.doors[v.door].block : kNone;
                const float max_most = v.is_gate ? 480.0f : 340.0f;
                const float max_most2 = max_most * max_most;
                float east[3], north[3], up_v[3];
                shape.compass(v.p, east, north, up_v);
                auto sectorOf = [&](float dx, float dy, float dz) -> int {
                    const float x = dx * east[0] + dy * east[1] + dz * east[2];
                    const float y = dx * north[0] + dy * north[1] + dz * north[2];
                    constexpr float kTan60 = 1.73205081f;
                    if (y >= 0.0f) {
                        if (x >= 0.0f) return (y < kTan60 * x) ? 0 : 1;
                        return (y >= -kTan60 * x) ? 1 : 2;
                    }
                    if (x < 0.0f) return (-y < -kTan60 * x) ? 3 : 4;
                    return (-y >= kTan60 * x) ? 4 : 5;
                };

                struct Cand { float d; uint32_t i; int sec; };
                struct SecList {
                    Cand item[3];
                    int count = 0;
                    void push(float d, uint32_t idx, int sec) {
                        if (count == 3 && d >= item[2].d) return;
                        int s = std::min(count, 2);
                        for (; s > 0 && item[s - 1].d > d; --s) item[s] = item[s - 1];
                        item[s] = { d, idx, sec };
                        count = std::min(count + 1, 3);
                    }
                };
                SecList road_sec[6], bld_sec[6], deck_sec[6];

                for (uint32_t o = 0; o < j.crossings_end; ++o) {
                    if (o == from) continue;
                    const Vertex& w = j.vertices[o];
                    const float dx = w.p[0] - v.p[0];
                    if (dx > max_most || dx < -max_most) continue;
                    const float dy = w.p[1] - v.p[1];
                    if (dy > max_most || dy < -max_most) continue;
                    const float dz0 = w.p[2] - v.p[2];
                    if (dz0 > max_most || dz0 < -max_most) continue;
                    const float d = dx * dx + dy * dy + dz0 * dz0;
                    if (d > max_most2) continue;
                    if (w.enclosure != v.enclosure) continue;

                    int cat = -1;
                    float most = 0.0f;
                    if (w.place == Place::Road) {
                        if (!v.is_gate && (v_walled || isWalledPlat(w.platform_id)) && w.platform_id != v.platform_id) continue;
                        cat = 0;
                        most = 260.0f;
                    } else if (w.place == Place::Apron || w.place == Place::Frontage || w.place == Place::Plaza ||
                               w.place == Place::Yard || (w.place == Place::Path && w.is_gate && isGateAnchor(o))) {
                        if (w.platform_id != v.platform_id) continue;
                        if (v.place == Place::Plaza && w.place == Place::Plaza) continue;
                        if (own_block != kNone) {
                            if (w.door != kNone && j.doors[w.door].block == own_block) continue;
                            if (w.place == Place::Frontage && j.vertex_block[o] == own_block) continue;
                        }
                        cat = 1;
                        most = max_most;
                    } else if (w.place == Place::Deck) {
                        if (w.platform_id != v.platform_id) continue;
                        cat = 2;
                        most = 170.0f;
                    } else {
                        continue;
                    }

                    if (d > most * most) continue;
                    const float dz = std::fabs(w.alt - alt);
                    const float max_dz = (cat != 0 && v.platform_id != 0u) ? 18.0f : (6.0f + 0.35f * std::sqrt(d));
                    if (dz > max_dz) continue;

                    const int sec = sectorOf(dx, dy, dz0);
                    if (cat == 0) road_sec[sec].push(d, o, sec);
                    else if (cat == 1) bld_sec[sec].push(d, o, sec);
                    else deck_sec[sec].push(d, o, sec);
                }

                auto connectBest = [&](const SecList secs[6], int limit, bool distinct_only) -> int {
                    Cand flat[18];
                    int fn = 0;
                    for (int s = 0; s < 6; ++s) {
                        for (int c = 0; c < secs[s].count; ++c) flat[fn++] = secs[s].item[c];
                    }
                    std::sort(flat, flat + fn, [](const Cand& a, const Cand& b) { return a.d < b.d; });
                    bool used[6] = {};
                    bool picked[18] = {};
                    int added = 0;
                    for (int k = 0; k < fn && added < limit; ++k) {
                        if (used[flat[k].sec]) continue;
                        if (!clearInJob(shape, j, v.p, j.vertices[flat[k].i].p, 1.5f)) continue;
                        addPath(shape, j, from, flat[k].i);
                        used[flat[k].sec] = true;
                        picked[k] = true;
                        ++added;
                    }
                    if (!distinct_only && added < limit) {
                        for (int k = 0; k < fn && added < limit; ++k) {
                            if (picked[k]) continue;
                            if (!clearInJob(shape, j, v.p, j.vertices[flat[k].i].p, 1.5f)) continue;
                            addPath(shape, j, from, flat[k].i);
                            ++added;
                        }
                    }
                    return added;
                };

                const int roads_added = connectBest(road_sec, 2, true);
                const int blds_added = connectBest(bld_sec, 3, true);
                if (roads_added + blds_added == 0) {
                    connectBest(deck_sec, 2, false);
                } else if (v.platform_id != 0u && (roads_added == 0 || v.is_gate)) {
                    Cand flat[18];
                    int fn = 0;
                    for (int s = 0; s < 6; ++s) {
                        for (int c = 0; c < deck_sec[s].count; ++c) flat[fn++] = deck_sec[s].item[c];
                    }
                    std::sort(flat, flat + fn, [](const Cand& a, const Cand& b) { return a.d < b.d; });
                    const float max_d2 = v.is_gate ? (140.0f * 140.0f) : (110.0f * 110.0f);
                    const int deck_limit = v.is_gate ? 2 : 1;
                    bool used[6] = {};
                    int deck_added = 0;
                    for (int k = 0; k < fn && deck_added < deck_limit; ++k) {
                        if (flat[k].d > max_d2) break;
                        if (used[flat[k].sec]) continue;
                        if (!clearInJob(shape, j, v.p, j.vertices[flat[k].i].p, 1.5f)) continue;
                        addLink(j, from, flat[k].i, v.is_gate ? 1.5f : 4.0f, false);
                        used[flat[k].sec] = true;
                        ++deck_added;
                    }
                }
            }
            j.lanes_end = static_cast<uint32_t>(j.raw.size());
            nextStage(Stage::Lanes);
            break;
        }

        case Stage::Lanes:
            // How far to the side of a street or open path people may walk before a building or fence is in the way.
            for (; j.i < j.lanes_end; ++j.i) {
                RawLink& l = j.raw[j.i];
                const Vertex& a = j.vertices[l.a];
                const Vertex& b = j.vertices[l.b];
                const float d[3] = { b.p[0] - a.p[0], b.p[1] - a.p[1], b.p[2] - a.p[2] };
                const float len2 = dot(d, d);
                const bool gate_link = a.is_gate || b.is_gate;
                if (!l.road && (len2 < 16.0f * 16.0f || a.place == Place::Apron || b.place == Place::Apron)) {
                    if (!budget.spend(1u)) return false;
                    l.half = std::min(l.half, gate_link ? 1.5f : 2.5f);
                    continue;
                }
                if (!budget.spend(l.road ? 20u : 4u)) return false;
                float u[3], s[3];
                shape.up(a.p, u);
                cross(d, u, s);
                const float sl = std::sqrt(dot(s, s));
                if (sl < 1.0e-4f) continue;

                // Gather nearby solid blocks once per link using the compact L1-resident sphere list.
                const float mid[3] = { 0.5f * (a.p[0] + b.p[0]), 0.5f * (a.p[1] + b.p[1]), 0.5f * (a.p[2] + b.p[2]) };
                const float max_probe = l.road ? (2.0f * l.half + 1.0f) : 11.0f;
                const float cull_r = 0.5f * std::sqrt(len2) + max_probe + kPersonTallFt;
                const Block* near_b[32];
                size_t near_n = 0u;
                bool overflow = false;
                for (const SolidRef& sr : j.solid_blocks) {
                    const float rr = sr.reach + cull_r;
                    if (dist2(sr.c, mid) > rr * rr) continue;
                    if (near_n < 32u) near_b[near_n++] = &j.blocks[sr.idx];
                    else { overflow = true; break; }
                }
                auto clearBlocks = [&](const float pa[3], const float pb[3], float half) -> bool {
                    if (overflow) {
                        const float pmid[3] = { 0.5f * (pa[0] + pb[0]), 0.5f * (pa[1] + pb[1]), 0.5f * (pa[2] + pb[2]) };
                        const float preach = 0.5f * dist(pa, pb) + half + kPersonTallFt;
                        for (const SolidRef& sr : j.solid_blocks) {
                            const float r = sr.reach + preach;
                            if (dist2(sr.c, pmid) > r * r) continue;
                            if (hitsBox(j.blocks[sr.idx], pa, pb, half)) return false;
                        }
                        return true;
                    }
                    for (size_t bi = 0u; bi < near_n; ++bi) {
                        if (hitsBox(*near_b[bi], pa, pb, half)) return false;
                    }
                    return true;
                };

                if (l.road) {
                    const float want = l.half;
                    l.half = 1.0f;
                    for (const float f : { 1.0f, 0.6f, 0.3f }) {
                        bool ok = true;
                        for (const float sign : { 1.0f, -1.0f }) {
                            float pa[3], pb[3];
                            for (int c = 0; c < 3; ++c) {
                                pa[c] = a.p[c] + s[c] / sl * want * f * sign;
                                pb[c] = b.p[c] + s[c] / sl * want * f * sign;
                            }
                            ok = ok && clearBlocks(pa, pb, 0.6f);
                        }
                        if (ok) {
                            l.half = std::max(1.0f, want * f);
                            break;
                        }
                    }
                } else {
                    const float cands_open[3] = { 10.0f, 5.0f, 2.0f };
                    const float cands_gate[2] = { 1.5f, 1.0f };
                    const float* cands = gate_link ? cands_gate : cands_open;
                    const int ncands = gate_link ? 2 : 3;
                    l.half = gate_link ? 1.0f : 1.5f;
                    for (int ci = 0; ci < ncands; ++ci) {
                        const float cand = cands[ci];
                        bool ok = clearBlocks(a.p, b.p, cand + 0.6f);
                        if (ok && !j.fences.empty()) {
                            ok = clearOf(shape, {}, j.fences, a.p, b.p, cand + 0.6f);
                            for (const float sign : { 1.0f, -1.0f }) {
                                if (!ok) break;
                                float pa[3], pb[3];
                                for (int c = 0; c < 3; ++c) {
                                    pa[c] = a.p[c] + s[c] / sl * cand * sign;
                                    pb[c] = b.p[c] + s[c] / sl * cand * sign;
                                }
                                ok = ok && clearOf(shape, {}, j.fences, pa, pb, 0.0f);
                            }
                        }
                        if (ok) {
                            l.half = cand;
                            break;
                        }
                    }
                }
            }
            nextStage(Stage::Gather);
            break;

        case Stage::Gather:
            for (; j.i < j.vertices.size(); ++j.i) {
                Vertex& v = j.vertices[j.i];
                if (v.is_gate) continue;
                const bool may = v.place == Place::Apron || v.place == Place::Frontage ||
                                 v.place == Place::Plaza || v.place == Place::Deck ||
                                 (v.place == Place::Road && (v.key >> 9) % 3ull == 0ull);
                if (!may) continue;
                if (!budget.spend(8u)) return false;
                const float off = gatherOffset(v.place);
                const float min_v_sep = 18.0f - off;
                bool v_crowded = false;
                for (const auto& gc : j.gather_centers) {
                    if (dist2(gc.data(), v.p) < min_v_sep * min_v_sep) {
                        v_crowded = true;
                        break;
                    }
                }
                if (v_crowded) continue;
                const uint8_t start = static_cast<uint8_t>((v.key >> 20) % 8ull);
                for (uint8_t t = 0; t < 8u && v.gather == 0xFFu; ++t) {
                    const uint8_t k = static_cast<uint8_t>((start + t * 3u) % 8u);
                    float c[3];
                    gatherPoint(shape, v, k, off, c);
                    bool crowded = false;
                    for (const auto& gc : j.gather_centers) {
                        if (dist2(gc.data(), c) < 18.0f * 18.0f) {
                            crowded = true;
                            break;
                        }
                    }
                    if (crowded) continue;
                    if (insideInJob(j, c, 4.4f) || !clearInJob(shape, j, v.p, c, 1.0f)) continue;
                    if (v.place == Place::Deck) {
                        bool on = false;
                        for (const Block& d : j.blocks) {
                            if (!d.deck || dist2(d.center, c) > d.reach * d.reach) continue;
                            float l[3];
                            toLocal(d.info.transform, c, l);
                            on = on || (l[0] > d.lo[0] + 4.2f && l[0] < d.hi[0] - 4.2f && l[1] > d.lo[1] + 4.2f && l[1] < d.hi[1] - 4.2f);
                        }
                        if (!on) continue;
                    }
                    v.gather = k;
                    j.gather_centers.push_back({ c[0], c[1], c[2] });
                }
            }
            nextStage(Stage::Sort);
            break;

        case Stage::Sort: {
            if (!budget.spend(static_cast<uint32_t>(j.vertices.size() / 2u) + 1u)) {
                // One piece of work; begin it on a fresh tick.
                if (j.sub == 0u) { j.sub = 1u; return false; }
            }
            for (const RawLink& l : j.raw) {
                ++j.vertices[l.a].count;
                ++j.vertices[l.b].count;
            }
            uint32_t at = 0;
            for (Vertex& v : j.vertices) {
                v.first = at;
                at += v.count;
                v.count = 0;
            }
            j.links.resize(at);
            auto put = [&](uint32_t a, uint32_t b, float half, bool road) {
                Vertex& v = j.vertices[a];
                for (uint32_t i = v.first; i < v.first + v.count; ++i) {
                    if (j.links[i].to == b) {
                        if (road) j.links[i].road = true;
                        if (half > j.links[i].half) j.links[i].half = half;
                        return;
                    }
                }
                j.links[v.first + v.count++] = { b, dist(v.p, j.vertices[b].p), half, road };
            };
            for (const RawLink& l : j.raw) {
                put(l.a, l.b, l.half, l.road);
                put(l.b, l.a, l.half, l.road);
            }
            nextStage(Stage::Publish);
            return false;
        }

        case Stage::Publish:
            publish();
            nextStage(Stage::Idle);
            return true;
        }
    }
}

void StreetNet::publish() {
    Job& j = m_job;
    m_vertices.swap(j.vertices);
    m_links.swap(j.links);
    m_doors.swap(j.doors);
    m_blocks.swap(j.blocks);
    m_fences.swap(j.fences);
    std::memcpy(m_builtFocus, j.focus, sizeof(m_builtFocus));

    m_byKey.resize(m_vertices.size());
    for (uint32_t i = 0; i < m_vertices.size(); ++i) m_byKey[i] = { m_vertices[i].key, i };
    std::sort(m_byKey.begin(), m_byKey.end());

    if (m_dirtyAllGround || m_groundKnown.size() > 30000u) {
        m_groundKnown.clear();
        m_dirtyZones.clear();
        m_dirtyAllGround = false;
    } else if (!m_dirtyZones.empty()) {
        for (auto it = m_groundKnown.begin(); it != m_groundKnown.end(); ) {
            bool dirty = false;
            for (const DirtyZone& z : m_dirtyZones) {
                if (dist2(it->second.p, z.center) <= z.r2) {
                    dirty = true;
                    break;
                }
            }
            if (dirty) it = m_groundKnown.erase(it);
            else ++it;
        }
        m_dirtyZones.clear();
    }

    // Nearest first, in sixteen rings: a full sort isn't worth its time.
    m_order.clear();
    m_order.reserve(m_vertices.size());
    uint32_t count[17] = {};
    m_scratch.resize(m_vertices.size());
    for (uint32_t i = 0; i < m_vertices.size(); ++i) {
        const uint32_t ring = std::min<uint32_t>(15u, static_cast<uint32_t>(dist(m_vertices[i].p, j.focus) / (kRadiusFt / 16.0f)));
        m_scratch[i] = ring;
        ++count[ring + 1u];
    }
    for (int r = 1; r < 17; ++r) count[r] += count[r - 1];
    m_order.resize(m_vertices.size());
    for (uint32_t i = 0; i < m_vertices.size(); ++i) m_order[count[m_scratch[i]]++] = i;

    m_groundCursor = 0;
    m_groundNew = true;
    m_waysLeft = 0;
    m_lastWaysS = -1.0e30;
    m_published = true;
    m_hasRoads = j.has_roads;
    m_hasDomes = false;
    m_walledPlatforms.clear();
    for (const Block& k : m_blocks) {
        if (k.dome) m_hasDomes = true;
        if (k.deck && k.walled && k.info.platform_id != 0u && !isWalledPlatform(k.info.platform_id)) {
            m_walledPlatforms.push_back(k.info.platform_id);
        }
    }
    ++m_generation;
}

// ---------------------------------------------------------------- The ground

void StreetNet::lookUpGround(const WorldShape& shape, WorkBudget& budget) {
    while (m_groundCursor < m_order.size()) {
        Vertex& v = m_vertices[m_order[m_groundCursor]];
        const bool parapet_place = (v.place == Place::Path || v.place == Place::Frontage || v.place == Place::Deck) && !v.is_gate;
        auto isParapetAlt = [&](float sample_alt, uint32_t sample_plat_id) -> bool {
            for (const Block& k : m_blocks) {
                if (!k.deck || !k.has_deck_alt) continue;
                const bool match = (v.platform_id != 0u && k.info.platform_id == v.platform_id) ||
                                   (sample_plat_id != 0u && k.info.platform_id == sample_plat_id);
                if (match && sample_alt > k.deck_alt + 6.0f) return true;
            }
            return false;
        };
        GroundSample sample;
        const auto it = m_groundKnown.find(v.key);
        if (it != m_groundKnown.end()) {
            if (!budget.spend(1u)) return;
            sample = it->second;
        } else {
            if (!budget.spend(60u)) return;
            const float ref = static_cast<float>(shape.altitude(v.p));
            OsmSurfaceSample ss = {};
            ++m_lookups;
            const bool found = osm_world_surface_sample(v.p, ref, 0u, &ss) != 0u && ss.has_surface != 0u && std::isfinite(ss.alt_msl);
            const bool dry = ss.surface_kind == OSM_SURFACE_BRIDGE || ss.surface_kind == OSM_SURFACE_PLATFORM ||
                             ss.surface_kind == OSM_SURFACE_ROAD_NET ||
                             (ss.surface_kind != OSM_SURFACE_SEA_FLOOR && ss.sea_depth_ft <= 0.5f);
            const float off = found ? std::fabs(ss.alt_msl - ref) : 0.0f;
            const float most = v.place == Place::Plaza ? 3.5f
                             : v.place == Place::Apron ? 20.0f
                             : v.place == Place::Frontage ? 14.0f
                             : v.place == Place::Deck ? 12.0f
                             : 60.0f;
            if (found && dry && off <= most) {
                sample.alt = ss.alt_msl;
                sample.surface_kind = static_cast<uint8_t>(ss.surface_kind);
                sample.platform_id = ss.platform_id;
            }
            std::memcpy(sample.p, v.p, sizeof(sample.p));
            m_groundKnown[v.key] = sample;
        }
        float alt = sample.alt;
        if (std::isfinite(alt)) {
            const bool deck_ok =
                (sample.surface_kind == OSM_SURFACE_PLATFORM &&
                 (sample.platform_id == 0u || sample.platform_id == v.platform_id)) ||
                (sample.surface_kind == OSM_SURFACE_ROAD_NET &&
                 sample.platform_id != 0u && sample.platform_id == v.platform_id);
            if (v.place == Place::Deck && v.platform_id != 0u && !deck_ok) {
                alt = std::numeric_limits<float>::quiet_NaN();
            } else if (parapet_place && sample.surface_kind == OSM_SURFACE_PLATFORM &&
                       isParapetAlt(sample.alt, sample.platform_id)) {
                alt = std::numeric_limits<float>::quiet_NaN();
            }
        }
        if (std::isfinite(alt)) {
            float p[3];
            shape.atAltitude(v.p, alt, p);
            std::memcpy(v.p, p, sizeof(v.p));
            v.alt = alt;
            if (sample.platform_id != 0u) {
                v.ground_platform_id = sample.platform_id;
            } else if (v.place == Place::Apron || v.place == Place::Frontage ||
                       v.place == Place::Plaza || v.place == Place::Yard) {
                v.ground_platform_id = v.platform_id;
            } else {
                v.ground_platform_id = 0u;
            }
            v.ground = Ground::Good;
        } else {
            v.ground_platform_id = 0u;
            v.ground = Ground::Bad;
        }
        m_groundNew = true;
        ++m_groundCursor;
    }
}

StreetNet::DoorKind StreetNet::doorKind(CityBuildingCategory c) {
    if (c == CityBuildingCategory::Home) return Home;
    return c == CityBuildingCategory::TavernLeisure ? Leisure : Work;
}

// Every place learns its way to a door of one kind.
void StreetNet::findDoorWays(uint8_t kind) {
    m_scratch.clear();
    for (uint32_t i = 0; i < m_vertices.size(); ++i) {
        Vertex& v = m_vertices[i];
        v.to_door[kind] = kNone;
        v.door_ft[kind] = 1.0e30f;
        if (v.door == kNone || v.ground != Ground::Good) continue;
        if (kind != AnyDoor && doorKind(m_doors[v.door].category) != kind) continue;
        v.door_ft[kind] = 0.0f;
        m_scratch.push_back(i);
    }
    // Places are about evenly spaced, so a plain queue finds ways that are near enough to the shortest.
    for (size_t q = 0; q < m_scratch.size(); ++q) {
        const uint32_t i = m_scratch[q];
        const Vertex& v = m_vertices[i];
        for (uint32_t l = v.first; l < v.first + v.count; ++l) {
            Vertex& o = m_vertices[m_links[l].to];
            if (o.door_ft[kind] < 1.0e29f || !usable(i, m_links[l])) continue;
            o.door_ft[kind] = v.door_ft[kind] + m_links[l].len;
            o.to_door[kind] = i;
            m_scratch.push_back(m_links[l].to);
        }
    }
}

bool StreetNet::advance(const WorldShape& shape, const float focus[3], double now_s, WorkBudget& budget) {
    m_nowS = now_s;
    poll(now_s);
    bool replaced = false;
    if (m_polledAll) {
        const bool moved = m_published && dist2(focus, m_builtFocus) > kRebuildMoveFt * kRebuildMoveFt;
        if (m_job.stage == Stage::Idle && (!m_published || moved || m_rawChanged)) startJob(focus);
        // Standing ground first: a new net is of little use while the old one still has gaps.
        if (m_published) lookUpGround(shape, budget);
        replaced = stepJob(shape, budget);
        if (replaced) lookUpGround(shape, budget);
    }
    if (m_published && m_groundNew && m_waysLeft == 0u &&
        (now_s - m_lastWaysS > 0.4 || now_s < m_lastWaysS || m_groundCursor >= m_order.size())) {
        m_groundNew = false;
        m_lastWaysS = now_s;
        m_waysLeft = 4u;
    }
    if (m_published && m_waysLeft > 0u) findDoorWays(static_cast<uint8_t>(--m_waysLeft));
    return replaced;
}

} // namespace npc
